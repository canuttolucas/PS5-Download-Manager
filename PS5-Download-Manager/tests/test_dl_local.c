#define _GNU_SOURCE
/* The real download engine over the host HTTP client, against a small server written here. The
 * server can refuse ranges, cut connections, limit how many it takes at once, answer slowly, redirect
 * and change the file between runs. */

#include "dl.h"
#include "fs.h"
#include "history.h"
#include "http.h"
#include "json.h"
#include "log.h"
#include "settings.h"
#include "util.h"

#include <netinet/in.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define FILE_SIZE (12LL * 1024 * 1024 + 777)

static int g_checks, g_failures;
static char g_root[256], g_state[300], g_dl_dir[300];
static int g_port;

/* What the server does */
static struct {
    pthread_mutex_t lock;
    int ranges;          /* answer Range requests with 206 */
    int keep_alive;      /* honor Connection: keep-alive on 200/206 responses */
    int max_conns;       /* more at once get 429; 0 for no limit */
    int cut_left;        /* responses still to cut short */
    long long cut_after; /* bytes sent before a cut */
    int slow_us;         /* pause per 8 KB sent */
    int seed;            /* the file's content and ETag */
    int open;            /* connections being answered */
    int tcp_conns;       /* accepted TCP connections */
    int http_reqs;       /* HTTP requests served */
    long long sent;      /* body bytes sent in total */
    int leaked, right;   /* requests to the other host with the login, and as they should be */
    int of[10], most[10];     /* connections open on each /twin/<n>/, and the most at once */
    long long first[10];      /* when it was first asked for */
    int one_site_file;        /* only one /twin/ at a time: another gets 429, as some file hosts do */
    int whole;                /* this /twin/ is only sent whole, without ranges */
    volatile int locked;      /* the links of /twin/ expired: 403, and what is being sent is cut */
    int hold_ms;              /* how long a request waits for its answer */
    int loops;           /* requests to /loop-a and /loop-b, which redirect to each other */
} S = { .lock = PTHREAD_MUTEX_INITIALIZER, .ranges = 1 };

static void check(int ok, const char *what)
{
    g_checks++;
    if (!ok) {
        g_failures++;
        printf("FAIL: %s\n", what);
    }
}

static unsigned char byte_at(long long i, int seed)
{
    return (unsigned char)((i * 131 + (i >> 9) + seed * 7) & 0xFF);
}

static void send_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w <= 0) return;
        p += w;
        n -= (size_t)w;
    }
}

static void *serve_one(void *arg)
{
    int fd = (int)(long)arg;
    pthread_mutex_lock(&S.lock);
    S.tcp_conns++;
    pthread_mutex_unlock(&S.lock);
    for (;;) {
        char req[2048] = "", path[512] = "", hdr[512];
        size_t got = 0;
        while (got < sizeof(req) - 1 && !strstr(req, "\r\n\r\n")) {
            ssize_t r = recv(fd, req + got, sizeof(req) - 1 - got, 0);
            if (r <= 0) break;
            got += (size_t)r;
            req[got] = 0;
        }
        if (!got || !strstr(req, "\r\n\r\n")) break;
        sscanf(req, "GET %511s", path);
        pthread_mutex_lock(&S.lock);
        S.http_reqs++;
        int keep = S.keep_alive && strcasestr(req, "\r\nConnection: keep-alive\r\n") != NULL;
        pthread_mutex_unlock(&S.lock);
        /* /needs wants the login headers; /leak counts requests that carry them where they must not go */
        int logged = strstr(req, "\r\nCookie: s=1; t=2\r\n") && strstr(req, "\r\nAuthorization: Bearer abc\r\n") &&
                     strstr(req, "\r\nUser-Agent: Test/1\r\n") && strstr(req, "\r\nReferer: http://127.0.0.1/page?x=1\r\n");
        int leaks = strstr(req, "Cookie:") || strstr(req, "Authorization:") || strstr(req, "page?x=1");
        pthread_mutex_lock(&S.lock);
        if (!strncmp(path, "/files/leak", 11) && leaks) S.leaked++;
        if (!strncmp(path, "/files/leak", 11) && strstr(req, "\r\nReferer: http://127.0.0.1/\r\n") && strstr(req, "Test/1")) S.right++;
        pthread_mutex_unlock(&S.lock);
        if (!strncmp(path, "/needs", 6) && !logged) {
            const char *m = "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            send_all(fd, m, strlen(m));
            break;
        }
        if (!strncmp(path, "/twin/", 6) && S.locked) {
            const char *m = "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            send_all(fd, m, strlen(m));
            break;
        }
        if (!strncmp(path, "/gone", 5)) {
            const char *m = "HTTP/1.1 410 Gone\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            send_all(fd, m, strlen(m));
            break;
        }
        if (!strncmp(path, "/away", 5)) {
            int k = snprintf(hdr, sizeof(hdr), "HTTP/1.1 302 Found\r\nLocation: http://localhost:%d/files/leak.bin\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", g_port);
            send_all(fd, hdr, (size_t)k);
            break;
        }
        /* A connection the client just closed counts as open until the next write to it fails */
        pthread_mutex_lock(&S.lock);
        for (int i = 0; i < 10 && S.max_conns && S.open >= S.max_conns; i++) {
            pthread_mutex_unlock(&S.lock);
            sleep_ms(5);
            pthread_mutex_lock(&S.lock);
        }
        /* /twin/<n>/ has content of its own, so that bytes of one download in the other's file are seen */
        int twin = !strncmp(path, "/twin/", 6) ? atoi(path + 6) : 0;
        if (twin > 0 && twin < 10) {
            if (S.first[twin] == 0) S.first[twin] = now_ms();
            S.of[twin]++;
            if (S.of[twin] > S.most[twin]) S.most[twin] = S.of[twin];
        }
        int hold_ms = S.hold_ms, seed = S.seed + twin, ranges = S.ranges && !(twin && twin == S.whole), slow = S.slow_us, full = S.max_conns && S.open >= S.max_conns;
        for (int i = 1; twin && S.one_site_file && i < 10; i++)
            if (i != twin && S.of[i] > 0) full = 1;
        long long cut = -1;
        if (!full) {
            S.open++;
            if (S.cut_left > 0) {
                S.cut_left--;
                cut = S.cut_after;
            }
        }
        pthread_mutex_unlock(&S.lock);
        if (hold_ms) sleep_ms(hold_ms);

        if (full) {
            const char *m = "HTTP/1.1 429 Too Many Requests\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            send_all(fd, m, strlen(m));
            pthread_mutex_lock(&S.lock);
            if (twin) S.of[twin]--;
            pthread_mutex_unlock(&S.lock);
            break;
        }
        if (!strncmp(path, "/loop-", 6)) {
            pthread_mutex_lock(&S.lock);
            S.loops++;
            pthread_mutex_unlock(&S.lock);
            int n = snprintf(hdr, sizeof(hdr), "HTTP/1.1 302 Found\r\nLocation: /loop-%c\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                             path[6] == 'a' ? 'b' : 'a');
            send_all(fd, hdr, (size_t)n);
            keep = 0;
        } else if (!strncmp(path, "/redirect", 9)) {
            int n = snprintf(hdr, sizeof(hdr), "HTTP/1.1 302 Found\r\nLocation: /files/game.bin?sig=abc\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            send_all(fd, hdr, (size_t)n);
            keep = 0;
        } else if (!strncmp(path, "/page", 5) || !strncmp(path, "/untyped", 8) || !strncmp(path, "/blocked", 8)) {
            const char *body = "<!DOCTYPE html><html><body>press the button</body></html>";
            int n = snprintf(hdr, sizeof(hdr), "HTTP/1.1 %s\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
                             path[1] == 'b' ? "403 Forbidden" : "200 OK", path[1] == 'u' ? "" : "Content-Type: text/html; charset=utf-8\r\n",
                             strlen(body), body);
            send_all(fd, hdr, (size_t)n);
            keep = 0;
        } else {
            char file[32] = "game.bin";
            if (twin) snprintf(file, sizeof(file), "twin%d.bin", twin);
            const char *type = !strncmp(path, "/script", 7) ? "Content-Type: text/html\r\n" : "";
            long long start = 0, end = FILE_SIZE - 1;
            int partial = 0;
            char *r = strcasestr(req, "\r\nRange: bytes=");
            if (r && ranges) {
                start = strtoll(r + 15, &r, 10);
                if (*r == '-' && r[1] >= '0' && r[1] <= '9') end = strtoll(r + 1, NULL, 10);
                if (end >= FILE_SIZE) end = FILE_SIZE - 1;
                partial = 1;
            }
            int n;
            if (partial)
                n = snprintf(hdr, sizeof(hdr), "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes %lld-%lld/%lld\r\n"
                             "Content-Length: %lld\r\nETag: \"v%d\"\r\nContent-Disposition: attachment; filename=\"%s\"\r\n"
                             "%sConnection: %s\r\n\r\n", start, end, FILE_SIZE, end - start + 1, seed, file, type,
                             keep ? "keep-alive" : "close");
            else
                n = snprintf(hdr, sizeof(hdr), "HTTP/1.1 200 OK\r\nContent-Length: %lld\r\nETag: \"v%d\"\r\n"
                             "Content-Disposition: attachment; filename=\"%s\"\r\n%sConnection: %s\r\n\r\n", FILE_SIZE, seed, file, type,
                             keep ? "keep-alive" : "close");
            send_all(fd, hdr, (size_t)n);
            if (!strncmp(path, "/lag.bin", 8) && start == 0 && end > 0) sleep_ms(750);
            if (!strncmp(path, "/lag-once.bin", 13) && start == 0 && end > 0) {
                static int lagged_once;
                int do_lag = 0;
                pthread_mutex_lock(&S.lock);
                if (!lagged_once) { lagged_once = 1; do_lag = 1; }
                pthread_mutex_unlock(&S.lock);
                if (do_lag) sleep_ms(900);
            }
            char buf[4096];
            long long sent = 0;
            int send_ok = 1;
            for (long long i = start; i <= end;) {
                size_t k = 0;
                while (k < sizeof(buf) && i <= end) buf[k++] = (char)byte_at(i++, seed);
                if ((cut >= 0 && sent + (long long)k > cut) || (twin && S.locked)) { send_ok = 0; break; }
                ssize_t w = send(fd, buf, k, MSG_NOSIGNAL);
                if (w <= 0) { send_ok = 0; break; }
                sent += w;
                if (slow) usleep((useconds_t)slow);
            }
            pthread_mutex_lock(&S.lock);
            S.sent += sent;
            pthread_mutex_unlock(&S.lock);
            if (!send_ok) keep = 0;
        }
        pthread_mutex_lock(&S.lock);
        S.open--;
        if (twin) S.of[twin]--;
        pthread_mutex_unlock(&S.lock);
        if (!keep) break;
    }
    close(fd);
    return NULL;
}

static void *server_main(void *arg)
{
    int ls = (int)(long)arg;
    for (;;) {
        int c = accept(ls, NULL, NULL);
        if (c < 0) continue;
        pthread_t t;
        if (pthread_create(&t, NULL, serve_one, (void *)(long)c) == 0) pthread_detach(t);
        else close(c);
    }
    return NULL;
}

static int start_server(void)
{
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sin;
    socklen_t len = sizeof(sin);
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(ls, (struct sockaddr *)&sin, sizeof(sin)) != 0 || listen(ls, 64) != 0) return 0;
    getsockname(ls, (struct sockaddr *)&sin, &len);
    g_port = ntohs(sin.sin_port);
    pthread_t t;
    return pthread_create(&t, NULL, server_main, (void *)(long)ls) == 0;
}

/* ---- reading the engine through dl_state_json, as the page does ---- */

typedef struct {
    char state[16], name[256], error[192];
    long long done, size;
    int conns, auto_conns, accepted, refused, active, found, page, has_page;
    long long expired;
    int first;
    char waits[8];
} view_t;

static view_t view(int id)
{
    view_t v;
    jb_t b;
    const char *p, *item;
    memset(&v, 0, sizeof(v));
    jb_init(&b);
    jb_printf(&b, "{");
    dl_state_json(&b);
    jb_printf(&b, "}");
    for (p = json_get(b.buf, "downloads"); p && (p = json_next(p, &item)) != NULL;) {
        if (json_num(item, "id", 0) != id) continue;
        v.found = 1;
        json_str(item, "state", v.state, sizeof(v.state));
        json_str(item, "name", v.name, sizeof(v.name));
        json_str(item, "error", v.error, sizeof(v.error));
        v.done = json_num(item, "done", 0);
        v.size = json_num(item, "size", 0);
        v.page = json_bool(item, "page_error", 0);
        v.has_page = json_bool(item, "has_page", 0);
        v.expired = json_num(item, "expired", 0);
        v.first = json_bool(item, "first", 0);
        json_str(item, "waits", v.waits, sizeof(v.waits));
        v.conns = (int)json_num(item, "conns", 0);
        v.auto_conns = json_bool(item, "auto_conns", 0);
        v.accepted = (int)json_num(item, "accepted", 0);
        v.active = (int)json_num(item, "active", 0);
        v.refused = (int)json_num(item, "refused", 0);
    }
    jb_free(&b);
    return v;
}

/* Waits until the download leaves the queued/running states, or reaches `until` bytes */
static view_t wait_for(int id, long long until)
{
    view_t v;
    for (int i = 0; i < 3000; i++) {
        v = view(id);
        if (!v.found) return v;
        if (until > 0 && v.done >= until) return v;
        if (until <= 0 && strcmp(v.state, "queued") && strcmp(v.state, "running")) return v;
        sleep_ms(10);
    }
    printf("timeout waiting for download %d (%s, %lld)\n", id, v.state, v.done);
    return v;
}

static void wait_state(int id, const char *state)
{
    for (int i = 0; i < 1000 && strcmp(view(id).state, state); i++) sleep_ms(10);
}

static int file_matches(const char *name, int seed)
{
    char path[600];
    snprintf(path, sizeof(path), "%s/%s", g_dl_dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    long long i = 0;
    int c, ok = 1;
    while ((c = fgetc(f)) != EOF) {
        if ((unsigned char)c != byte_at(i, seed)) ok = 0;
        i++;
    }
    fclose(f);
    return ok && i == FILE_SIZE;
}

static int exists_in_dl(const char *name)
{
    char path[600];
    struct stat st;
    snprintf(path, sizeof(path), "%s/%s", g_dl_dir, name);
    return stat(path, &st) == 0;
}

static void remove_file(const char *name)
{
    char path[600];
    snprintf(path, sizeof(path), "%s/%s", g_dl_dir, name);
    unlink(path);
}

static void server(int ranges, int max_conns, int cuts, int slow_us)
{
    pthread_mutex_lock(&S.lock);
    S.ranges = ranges;
    S.max_conns = max_conns;
    S.cut_left = cuts;
    S.cut_after = 300 * 1024;
    S.slow_us = slow_us;
    S.sent = 0;
    S.one_site_file = S.whole = S.hold_ms = S.locked = 0;
    memset(S.most, 0, sizeof(S.most));
    memset(S.first, 0, sizeof(S.first));
    pthread_mutex_unlock(&S.lock);
}

static int add(const char *path, int conns)
{
    char url[128], err[192];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d%s", g_port, path);
    int id = dl_add(url, g_dl_dir, "", conns, 0, NULL, err, sizeof(err));
    if (!id) printf("dl_add failed: %s\n", err);
    return id;
}

/* ---- tests ---- */

static void test_dl_ranges_eight_connections_file_matches(void)
{
    /* arrange */
    server(1, 0, 0, 200);
    /* act */
    int id = add("/files/game.bin", 8);
    view_t v = wait_for(id, 0);
    /* assert */
    check(!strcmp(v.state, "done"), "8 connections: done");
    check(!strcmp(v.name, "game.bin") && file_matches("game.bin", 0), "8 connections: name from Content-Disposition, bytes match");
    check(v.accepted == 8, "8 connections: all 8 used at once");
    check(!exists_in_dl("game.bin.part") && !exists_in_dl("game.bin.part.json"), "8 connections: temporary files gone");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_no_ranges_one_connection_file_matches(void)
{
    /* arrange */
    server(0, 0, 0, 0);
    /* act */
    int id = add("/files/game.bin", 8);
    view_t v = wait_for(id, 0);
    /* assert */
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "no ranges: done over one connection");
    check(v.accepted == 1, "no ranges: one connection");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_server_limits_connections_goes_on_with_accepted(void)
{
    /* arrange */
    server(1, 2, 0, 300);
    /* act */
    int id = add("/files/game.bin", 8);
    view_t v = wait_for(id, 0);
    /* assert */
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "limit of 2: done and bytes match");
    check(v.refused > 0 && v.accepted <= 2, "limit of 2: refused connections counted");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_cut_connections_retry_file_matches(void)
{
    /* arrange */
    server(1, 0, 12, 100);
    /* act */
    int id = add("/files/game.bin", 4);
    view_t v = wait_for(id, 0);
    /* assert */
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "cut connections: retried and bytes match");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_redirect_followed_file_matches(void)
{
    /* arrange */
    server(1, 0, 0, 0);
    /* act */
    int id = add("/redirect", 4);
    view_t v = wait_for(id, 0);
    /* assert */
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "redirect: followed, bytes match");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_http_get_redirect_loop_stops_at_first_return(void)
{
    /* arrange */
    char url[128];
    http_info_t info;
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/loop-a", g_port);
    pthread_mutex_lock(&S.lock);
    S.loops = 0;
    pthread_mutex_unlock(&S.lock);
    /* act */
    http_conn_t *c = http_get(url, 0, 0, 0, NULL, url, &info, NULL, 0);
    /* assert */
    check(c == NULL && !strcmp(info.error, "the redirects go round in a loop"), "loop: stopped with its own error");
    check(S.loops == 2, "loop: asked for each address once, not until the hops ran out");
    if (c) http_close(c);
}

static void test_dl_pause_restart_resume_keeps_what_was_done(void)
{
    /* arrange */
    server(1, 0, 0, 4000);
    int id = add("/files/game.bin", 4);
    view_t mid = wait_for(id, FILE_SIZE / 3);
    dl_pause(id);
    wait_state(id, "paused");
    /* act: the payload stops and starts again, then the user resumes */
    dl_stop();
    dl_init(g_state);
    view_t loaded = view(id);
    server(1, 0, 0, 0);
    dl_resume(id);
    view_t v = wait_for(id, 0);
    /* assert */
    check(mid.done >= FILE_SIZE / 3 && !strcmp(loaded.state, "paused") && loaded.done > 0,
          "resume: the paused download came back with its progress");
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "resume: done and bytes match");
    check(S.sent < FILE_SIZE - loaded.done / 2, "resume: what was done was not downloaded again");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_file_changed_on_server_preserves_progress(void)
{
    /* arrange */
    server(1, 0, 0, 4000);
    int id = add("/files/game.bin", 4);
    wait_for(id, FILE_SIZE / 3);
    dl_pause(id);
    wait_state(id, "paused");
    /* act */
    pthread_mutex_lock(&S.lock);
    S.seed = 5;
    pthread_mutex_unlock(&S.lock);
    server(1, 0, 0, 0);
    dl_resume(id);
    view_t v = wait_for(id, 0);
    /* assert */
    check(!strcmp(v.state, "failed") && v.done > 0, "changed file: resume blocked");
    S.seed = 0;
    dl_retry(id, -1);
    v = wait_for(id, 0);
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "original link resumes after a mismatch");
    dl_remove(id);
    remove_file("game.bin");
    S.seed = 0;
}

static void test_dl_cancel_deletes_temporary_files(void)
{
    /* arrange */
    server(1, 0, 0, 4000);
    int id = add("/files/game.bin", 4);
    wait_for(id, 1024 * 1024);
    int part_existed = exists_in_dl("game.bin.part");
    /* act */
    dl_remove(id);
    for (int i = 0; i < 500 && view(id).found; i++) sleep_ms(10);
    /* assert */
    check(part_existed, "cancel: the part file existed while running");
    check(!view(id).found, "cancel: left the list");
    check(!exists_in_dl("game.bin.part") && !exists_in_dl("game.bin.part.json"), "cancel: temporary files deleted");
}

static char g_told[400];
static int g_told_n, g_told_there;

static void told_done(const char *path)
{
    g_told_n++;
    g_told_there = access(path, F_OK) == 0 && !dl_has_file("nothing", 1, 0);   /* asking the queue must not lock up */
    snprintf(g_told, sizeof(g_told), "%s", path);
}

static void test_dl_done_is_told_once_with_the_path_and_a_cancel_is_not(void)
{
    /* arrange */
    char want[400];
    g_told_n = 0;
    dl_set_done(told_done);
    server(1, 0, 0, 4000);
    int stopped = add("/files/game.bin", 4);
    wait_for(stopped, 1024 * 1024);
    /* act */
    dl_remove(stopped);
    for (int i = 0; i < 500 && view(stopped).found; i++) sleep_ms(10);
    int after_cancel = g_told_n;
    server(1, 0, 0, 0);
    int id = add("/files/game.bin", 4);
    for (int i = 0; i < 1500 && !g_told_n; i++) sleep_ms(10);
    sleep_ms(200);
    dl_set_done(NULL);
    /* assert */
    snprintf(want, sizeof(want), "%s/game.bin", g_dl_dir);
    check(!after_cancel, "done: a cancelled download is not told");
    check(g_told_n == 1 && !strcmp(g_told, want) && g_told_there, "done: a finished one is told once, with its file in place");
    dl_remove(id);
    unlink(want);
}

static void hist_state(int id, char *state, char *path)
{
    jb_t b;
    const char *p, *item;
    state[0] = path[0] = 0;
    jb_init(&b);
    history_json(&b);
    for (p = json_get(b.buf, "history"); p && (p = json_next(p, &item)) != NULL;)
        if (json_num(item, "id", 0) == id) {
            json_str(item, "state", state, 16);
            json_str(item, "path", path, 600);
        }
    jb_free(&b);
}

static void test_history_move_delete_cancel_follow_the_file(void)
{
    /* arrange */
    char state[16], path[600], err[192], want[600];
    server(1, 0, 0, 0);
    int id = add("/files/game.bin", 4);
    wait_for(id, 0);
    snprintf(path, sizeof(path), "%s/game.bin", g_dl_dir);
    /* act + assert */
    fs_rename(path, "renamed.bin", err, sizeof(err));
    history_init(g_state);
    hist_state(id, state, path);
    snprintf(want, sizeof(want), "%s/renamed.bin", g_dl_dir);
    check(!strcmp(state, "done") && !strcmp(path, want), "history: follows a rename and survives a restart");
    const char *file[] = { want };
    fs_paste(1, file, 1, g_root, err, sizeof(err));
    sleep_ms(300);
    hist_state(id, state, path);
    snprintf(want, sizeof(want), "%s/renamed.bin", g_root);
    check(!strcmp(state, "done") && !strcmp(path, want), "history: follows a move");
    fs_delete(file, 1, err, sizeof(err));
    sleep_ms(300);
    hist_state(id, state, path);
    check(!strcmp(state, "deleted"), "history: a deleted file is shown as deleted");
    int finished = history_done_count();
    server(1, 0, 0, 4000);
    int id2 = add("/files/game.bin", 2);
    wait_for(id2, 1024 * 1024);
    dl_remove(id2);
    for (int i = 0; i < 500 && view(id2).found; i++) sleep_ms(10);
    hist_state(id2, state, path);
    check(!strcmp(state, "cancelled"), "history: a cancelled download is shown as cancelled");
    check(history_done_count() == finished, "history: a cancelled download is not counted as finished");
    server(1, 0, 0, 0);
    int id3 = add("/files/game.bin", 4);
    wait_for(id3, 0);
    remove_file("game.bin");
    hist_state(id3, state, path);
    check(!strcmp(state, "missing"), "history: a file removed by something else is missing");
    check(history_done_count() == finished + 1, "history: a finished download is counted, whatever became of its file");
    check(history_remove(id3) && !history_remove(id3), "history: a record is dropped once");
    dl_stop();
    history_init(g_state);
    dl_init(g_state);
    hist_state(id3, state, path);
    check(!state[0], "history: a dropped record stays dropped after a restart");
    hist_state(id2, state, path);
    check(!strcmp(state, "cancelled"), "history: the other records are still there after a restart");
    dl_stop();
    snprintf(path, sizeof(path), "%s/history.json", g_state);
    unlink(path);
    history_init(g_state);
    dl_init(g_state);
    hist_state(id3, state, path);
    check(!strcmp(state, "missing"), "history: a queue from before there was a history fills it");
    history_clear();
    hist_state(id3, state, path);
    check(!state[0], "history: cleared");
    dl_stop();
    history_init(g_state);
    dl_init(g_state);
    hist_state(id3, state, path);
    check(!state[0], "history: a cleared one stays empty after a restart");
}

static void test_dl_page_link_refused_keeps_part(void)
{
    /* arrange */
    const char *links[] = { "/page", "/untyped", "/blocked" };
    /* act + assert */
    server(1, 0, 0, 0);
    for (int i = 0; i < 3; i++) {
        int id = add(links[i], 8);
        view_t v = wait_for(id, 0);
        check(!strcmp(v.state, "failed") && v.page, links[i]);
        check(!exists_in_dl("page") && !exists_in_dl("page.part") && !exists_in_dl("untyped.part"), "page: nothing on disk");
        dl_remove(id);
    }
    int ok = add("/script", 4);
    view_t v = wait_for(ok, 0);
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "page: a file sent as HTML by a script still downloads");
    dl_remove(ok);
    remove_file("game.bin");
    /* a paused download given a page's link by mistake, then the right one */
    char url[128], err[192];
    server(1, 0, 0, 4000);
    int id = add("/files/game.bin", 4);
    wait_for(id, FILE_SIZE / 3);
    dl_pause(id);
    wait_state(id, "paused");
    long long had = view(id).done;
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/page", g_port);
    dl_set_url(id, url, NULL, 1, err, sizeof(err));
    v = wait_for(id, 0);
    check(!strcmp(v.state, "failed") && v.page && v.done == had && exists_in_dl("game.bin.part"), "page: what was downloaded is kept");
    server(1, 0, 0, 0);
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/files/game.bin", g_port);
    dl_set_url(id, url, NULL, 1, err, sizeof(err));
    v = wait_for(id, 0);
    check(!strcmp(v.state, "done") && !v.page && file_matches("game.bin", 0) && S.sent < FILE_SIZE - had / 2, "page: the right link goes on from there");
    dl_remove(id);
    remove_file("game.bin");
}

static volatile int g_opened, g_open_count;

static int note_open(int id)
{
    g_opened = id;
    g_open_count++;
    return 1;
}

/* The download shows as failed a moment before its page is opened */
static int opened_times(int count)
{
    for (int i = 0; i < 200 && g_open_count < count; i++) sleep_ms(10);
    return g_open_count == count;
}

static void test_dl_page_link_just_given_is_opened_once(void)
{
    /* arrange: one download runs, slowly */
    char url[128], err[192];
    dl_set_page_opener(note_open);
    server(1, 0, 0, 4000);
    int busy = add("/files/game.bin", 4), busy2 = add("/twin/1/x", 4);
    wait_for(busy, FILE_SIZE / 10);
    wait_for(busy2, 1);
    /* act */
    int id = add("/page", 4);
    view_t v = wait_for(id, 0);
    /* assert */
    check(!strcmp(v.state, "failed") && v.page && opened_times(1) && g_opened == id, "open: a page is opened though every place is taken");
    check(!strcmp(view(busy).state, "running") && !strcmp(view(busy2).state, "running"), "open: which goes on");
    dl_remove(busy);
    dl_remove(busy2);
    for (int i = 0; i < 200 && exists_in_dl("game.bin.part"); i++) sleep_ms(50);
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/page?found", g_port);
    dl_set_url(id, url, NULL, 0, err, sizeof(err));
    v = wait_for(id, 0);
    check(v.page && g_open_count == 1, "open: a link found by the payload itself is not");
    dl_retry(id, -1);
    wait_for(id, 0);
    check(opened_times(2), "open: a retry by the user is");
    dl_set_page_opener(NULL);
    dl_remove(id);
}

static int queue_has(const char *text)
{
    char path[400], *buf = calloc(1, 200000);
    snprintf(path, sizeof(path), "%s/queue.json", g_state);
    FILE *f = fopen(path, "rb");
    size_t n = f ? fread(buf, 1, 199999, f) : 0;
    if (f) fclose(f);
    int found = n > 0 && strstr(buf, text) != NULL;
    free(buf);
    return found;
}

static void test_dl_expired_link_is_told_and_renewed(void)
{
    /* arrange: a download under way, then its link is one that expired */
    char url[256], got[HTTP_URL_MAX], err[192];
    int insecure;
    server(1, 0, 0, 4000);
    int id = add("/files/game.bin", 4);
    wait_for(id, FILE_SIZE / 3);
    dl_pause(id);
    wait_state(id, "paused");
    long long had = view(id).done;
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/needs?X-Amz-Date=20240101T000000Z&X-Amz-Expires=60", g_port);
    dl_set_url(id, url, NULL, 0, err, sizeof(err));
    dl_set_page(id, "https://site.example/file?id=7");
    /* act + assert */
    view_t v = wait_for(id, 0);
    check(!strcmp(v.state, "failed") && v.expired == 1704067260LL && v.has_page && v.done == had, "expired: told, with what was done kept");
    check(dl_get_url(id, got, sizeof(got), &insecure) && !strcmp(got, "https://site.example/file?id=7"), "expired: its page is what opens again");
    dl_stop();
    check(queue_has("site.example/file?id=7"), "expired: the page is remembered on disk");
    dl_init(g_state);
    v = view(id);
    check(v.expired && v.has_page, "expired: and read back after a restart");
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/needs?Expires=99999999999", g_port);
    dl_set_url(id, url, NULL, 0, err, sizeof(err));
    v = wait_for(id, 0);
    check(!strcmp(v.state, "failed") && !v.expired && !v.has_page, "expired: not a link refused before its time, nor the page of another link");
    server(1, 0, 0, 0);
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/files/game.bin?Expires=1700000000", g_port);
    dl_set_url(id, url, NULL, 0, err, sizeof(err));
    v = wait_for(id, 0);
    check(!strcmp(v.state, "done") && !v.expired && file_matches("game.bin", 0) && S.sent < FILE_SIZE - had / 2,
          "expired: a new link goes on from there, and one the server still takes is not expired");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_power_off_while_running_resumes_same_name(void)
{
    /* arrange: a download well under way, then the queue as it was on disk at that moment */
    server(1, 0, 0, 4000);
    int id = add("/files/game.bin", 4);
    view_t mid = wait_for(id, FILE_SIZE / 3);
    sleep_ms(600);
    char path[400];
    snprintf(path, sizeof(path), "%s/queue.json", g_state);
    char *saved = calloc(1, 200000);
    FILE *f = fopen(path, "rb");
    size_t n = f ? fread(saved, 1, 199999, f) : 0;
    if (f) fclose(f);
    char name[256] = "";
    const char *item, *p = json_get(saved, "downloads");
    while (p && (p = json_next(p, &item)) != NULL)
        if (json_num(item, "id", 0) == id) json_str(item, "name", name, sizeof(name));
    int named = !strcmp(name, "game.bin");
    /* act: the PS5 goes off without a pause, so the last save of the queue is the one above */
    dl_stop();
    f = fopen(path, "wb");
    if (f) {
        fwrite(saved, 1, n, f);
        fclose(f);
    }
    server(1, 0, 0, 0);
    dl_init(g_state);
    view_t v = wait_for(id, 0);
    /* assert */
    check(mid.done >= FILE_SIZE / 3 && named, "power off: the queue on disk had the name while it ran");
    check(!strcmp(v.state, "done") && !strcmp(v.name, "game.bin") && file_matches("game.bin", 0),
          "power off: it came back as the same file, done and bytes match");
    check(!exists_in_dl("game (1).bin"), "power off: no second copy named game (1).bin");
    check(S.sent < FILE_SIZE - mid.done / 2, "power off: what was done was not downloaded again");
    free(saved);
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_speed_limit_holds_and_comes_off(void)
{
    /* arrange: 12 MB at 4 MB/s takes 3 s */
    server(1, 0, 0, 0);
    settings_set_limit(4 * 1024 * 1024);
    /* act */
    long long t = now_ms();
    int id = add("/files/game.bin", 8);
    view_t v = wait_for(id, 0);
    t = now_ms() - t;
    /* assert */
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0) && t > 2300 && t < 6000, "limit: the speed is held");
    dl_remove(id);
    remove_file("game.bin");
    settings_set_limit(100 * 1024);
    t = now_ms();
    id = add("/files/game.bin", 8);
    sleep_ms(1500);
    check(dl_is_active() && view(id).done < FILE_SIZE / 2, "limit: a low one is held");
    settings_set_limit(0);
    v = wait_for(id, 0);
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0) && now_ms() - t < 8000, "limit: taken off while running");
    check(!dl_is_active(), "nothing active at the end");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_headers_go_to_own_host_only(void)
{
    /* arrange */
    static http_opts_t o;
    char url[128], err[192];
    snprintf(o.cookie, sizeof(o.cookie), "s=1; t=2");
    snprintf(o.auth, sizeof(o.auth), "Bearer abc");
    snprintf(o.referer, sizeof(o.referer), "http://127.0.0.1/page?x=1");
    snprintf(o.agent, sizeof(o.agent), "Test/1");
    server(1, 0, 0, 4000);
    /* act: a restart in the middle keeps them */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/needs.bin", g_port);
    int id = dl_add(url, g_dl_dir, "", 4, 0, &o, err, sizeof(err));
    wait_for(id, FILE_SIZE / 3);
    dl_pause(id);
    wait_state(id, "paused");
    dl_stop();
    int saved = queue_has("s=1; t=2");
    dl_init(g_state);
    server(1, 0, 0, 0);
    dl_resume(id);
    view_t v = wait_for(id, 0);
    /* assert */
    check(saved && !strcmp(v.state, "done") && file_matches("game.bin", 0), "headers: sent, also after a restart");
    jb_t b;
    jb_init(&b);
    dl_state_json(&b);
    check(!strstr(b.buf, "Bearer") && !strstr(b.buf, "s=1"), "headers: not in the state");
    jb_free(&b);
    dl_stop();
    check(!queue_has("Bearer") && !queue_has("s=1"), "headers: forgotten when the file is complete");
    dl_init(g_state);
    dl_remove(id);
    remove_file("game.bin");
    /* a redirect to another host */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/away", g_port);
    id = dl_add(url, g_dl_dir, "", 4, 0, &o, err, sizeof(err));
    v = wait_for(id, 0);
    check(!strcmp(v.state, "done") && S.leaked == 0 && S.right >= 5, "headers: another host gets no cookie, no login, only the referring site");
    dl_remove(id);
    remove_file("game.bin");
    /* a new link on another host drops them */
    server(1, 0, 0, 4000);
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/needs.bin", g_port);
    id = dl_add(url, g_dl_dir, "", 4, 0, &o, err, sizeof(err));
    wait_for(id, 1024 * 1024);
    dl_pause(id);
    wait_state(id, "paused");
    server(1, 0, 0, 0);
    snprintf(url, sizeof(url), "http://localhost:%d/needs.bin", g_port);
    dl_set_url(id, url, NULL, 1, err, sizeof(err));
    v = wait_for(id, 0);
    check(!strcmp(v.state, "failed"), "headers: a new link on another host does not get them");
    dl_remove(id);
    snprintf(o.cookie, sizeof(o.cookie), "a=1\r\nHost: evil");
    check(!dl_add(url, g_dl_dir, "", 4, 0, &o, err, sizeof(err)), "headers: more than one line is refused");
}

static void test_dl_add_outside_roots_refused(void)
{
    /* arrange */
    char err[192];
    /* act */
    int id = dl_add("http://127.0.0.1/x", "/etc", "", 8, 0, NULL, err, sizeof(err));
    int bad = dl_add("ftp://x/y", g_dl_dir, "", 8, 0, NULL, err, sizeof(err));
    /* assert */
    check(!id && !bad, "folder outside the roots and non-http links refused");
}

static long long part_size(const char *name)
{
    char path[600];
    struct stat st;
    snprintf(path, sizeof(path), "%s/%s", g_dl_dir, name);
    return stat(path, &st) == 0 ? (long long)st.st_size : 0;
}

static void test_dl_in_order_restart_keeps_recycled_chunks(void)
{
    /* arrange */
    setenv("PS5DM_IN_ORDER", "1", 1);
    setenv("PS5DM_CHUNK", "65536", 1);
    server(1, 0, 0, 2000);
    int id = add("/files/game.bin", 4);
    wait_for(id, FILE_SIZE / 3);
    dl_pause(id);
    wait_state(id, "paused");
    long long bytes = part_size("game.bin.part");
    /* act */
    dl_stop();
    dl_init(g_state);
    server(0, 0, 0, 0);
    dl_resume(id);
    view_t v = wait_for(id, 0);
    /* assert */
    check(!strcmp(v.state, "failed") && v.done == bytes && bytes > 0 && bytes < FILE_SIZE &&
          part_size("game.bin.part") == bytes, "missing ranges: sequential progress kept");
    server(1, 0, 0, 0);
    dl_retry(id, -1);
    v = wait_for(id, 0);
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0) && S.sent < FILE_SIZE,
          "sequential restart: original bytes reused and final file matches");
    dl_remove(id);
    remove_file("game.bin");
    unsetenv("PS5DM_CHUNK");
    unsetenv("PS5DM_IN_ORDER");
}

static void test_dl_short_partial_file_blocks_resume(void)
{
    /* arrange */
    char path[600];
    snprintf(path, sizeof(path), "%s/game.bin.part", g_dl_dir);
    server(1, 0, 0, 4000);
    int id = add("/files/game.bin", 4);
    wait_for(id, FILE_SIZE / 3);
    dl_pause(id);
    wait_state(id, "paused");
    /* act */
    check(truncate(path, 1234) == 0, "simulate a short partial file");
    dl_resume(id);
    view_t v = wait_for(id, 0);
    /* assert */
    check(!strcmp(v.state, "failed") && part_size("game.bin.part") == 1234,
          "a short partial file is neither extended nor overwritten");
    dl_remove(id);
}

/* What the drive really has when the PS5 goes off: each file as it was at its last fsync. */
static char g_drive[300];
static volatile int g_drive_on;
static int g_drive_saves;

static void copy_file(const char *from, const char *to)
{
    static char buf[65536];
    int in = open(from, O_RDONLY), out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    ssize_t n;
    while (in >= 0 && out >= 0 && (n = read(in, buf, sizeof(buf))) > 0)
        if (write(out, buf, (size_t)n) != n) break;
    if (in >= 0) close(in);
    if (out >= 0) close(out);
}

int fsync(int fd)
{
    if (!g_drive_on) return 0;
    char link[64], path[600], kept[1000];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, path, sizeof(path) - 1);
    if (n <= 0) return 0;
    path[n] = 0;
    const char *name = strrchr(path, '/') + 1;
    if (strncmp(name, "game.bin.part", 13)) return 0;
    snprintf(kept, sizeof(kept), "%s/%s", g_drive, name);
    copy_file(path, kept);
    if (strstr(name, ".json")) g_drive_saves++;
    return 0;
}

static void write_in_dl(const char *name, const char *text)
{
    char path[600];
    snprintf(path, sizeof(path), "%s/%s", g_dl_dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fputs(text, f);
    fclose(f);
}

static void test_dl_power_cut_keeps_only_what_reached_the_drive(void)
{
    /* arrange: a download saved a few times */
    char from[600], to[600];
    snprintf(g_drive, sizeof(g_drive), "%s/drive", g_root);
    mkdir(g_drive, 0777);
    setenv("PS5DM_SAVE_MS", "400", 1);
    server(1, 0, 0, 4000);
    g_drive_saves = 0;
    g_drive_on = 1;
    int id = add("/files/game.bin", 4);
    for (int i = 0; i < 1000 && g_drive_saves < 4; i++) sleep_ms(10);
    int saves = g_drive_saves;
    g_drive_on = 0;
    /* act: the power goes, and what never got to the drive goes with it */
    dl_stop();
    snprintf(from, sizeof(from), "%s/game.bin.part", g_drive);
    snprintf(to, sizeof(to), "%s/game.bin.part", g_dl_dir);
    copy_file(from, to);
    snprintf(from, sizeof(from), "%s/game.bin.part.json.tmp", g_drive);
    snprintf(to, sizeof(to), "%s/game.bin.part.json", g_dl_dir);
    copy_file(from, to);
    server(1, 0, 0, 0);
    dl_init(g_state);
    view_t v = wait_for(id, 0);
    /* assert */
    check(saves >= 4, "power cut: the progress gets to the drive while it downloads");
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "power cut: it goes on, and the bytes match");
    check(S.sent < FILE_SIZE, "power cut: not from the start");
    dl_remove(id);
    remove_file("game.bin");
    unsetenv("PS5DM_SAVE_MS");
}

static void test_dl_damaged_state_goes_on_from_the_one_before(void)
{
    static const char *const damage[] = { "", "{\"size\":125836", NULL };
    for (int i = 0; i < 3; i++) {
        /* arrange */
        setenv("PS5DM_SAVE_MS", "300", 1);
        server(1, 0, 0, 4000);
        int id = add("/files/game.bin", 4);
        wait_for(id, FILE_SIZE / 2);
        dl_stop();
        check(exists_in_dl("game.bin.part.json.bak"), "damaged state: the one before is kept");
        /* act */
        if (damage[i]) write_in_dl("game.bin.part.json", damage[i]);
        else remove_file("game.bin.part.json");
        server(1, 0, 0, 4000);
        dl_init(g_state);
        /* assert */
        wait_state(id, "running");
        sleep_ms(400);
        dl_stop();
        if (i == 0) write_in_dl("game.bin.part.json", "");
        server(1, 0, 0, 0);
        dl_init(g_state);
        view_t v = wait_for(id, 0);
        check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "damaged state: it goes on, twice, and the bytes match");
        check(S.sent < FILE_SIZE, "damaged state: not from the start");
        check(!exists_in_dl("game.bin.part.json") && !exists_in_dl("game.bin.part.json.bak"), "damaged state: nothing left behind");
        dl_remove(id);
        remove_file("game.bin");
    }
    unsetenv("PS5DM_SAVE_MS");
}

static void test_dl_both_states_damaged_blocks_resume(void)
{
    /* arrange */
    setenv("PS5DM_SAVE_MS", "300", 1);
    server(1, 0, 0, 4000);
    int id = add("/files/game.bin", 4);
    wait_for(id, FILE_SIZE / 2);
    dl_stop();
    long long bytes = part_size("game.bin.part");
    /* act */
    write_in_dl("game.bin.part.json", "");
    write_in_dl("game.bin.part.json.bak", "");
    dl_init(g_state);
    view_t v = wait_for(id, 0);
    /* assert */
    check(!strcmp(v.state, "failed") && part_size("game.bin.part") == bytes, "both damaged: the file is left as it is");
    dl_remove(id);
    for (int i = 0; i < 200 && exists_in_dl("game.bin.part.json.bak"); i++) sleep_ms(10);
    check(!exists_in_dl("game.bin.part") && !exists_in_dl("game.bin.part.json.bak"), "both damaged: a cancel leaves nothing");
    unsetenv("PS5DM_SAVE_MS");
}

static void test_dl_in_order_drive_file_never_runs_ahead(void)
{
    /* arrange */
    server(1, 0, 0, 300);
    setenv("PS5DM_IN_ORDER", "1", 1);
    /* act: with 2 connections the second half would be written 6 MiB ahead */
    int id = add("/files/game.bin", 2);
    int ahead = 0, samples = 0;
    view_t v;
    for (int i = 0; i < 3000; i++) {
        long long on_disk = part_size("game.bin.part");
        v = view(id);
        if (strcmp(v.state, "queued") && strcmp(v.state, "running")) break;
        if (on_disk > v.done + 4 * 1024 * 1024) ahead = 1;  /* one write may be on disk and not yet counted */
        samples++;
        sleep_ms(5);
    }
    v = wait_for(id, 0);
    unsetenv("PS5DM_IN_ORDER");
    /* assert */
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "in order: done, bytes match");
    check(samples > 10 && !ahead, "in order: the part file never grows past what is done");
    check(v.accepted > 1, "in order: several connections at once");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_in_order_more_chunks_than_slots_keeps_every_connection(void)
{
    /* arrange: 16 KiB chunks make the file 768 chunks, past the 256 slots of the list */
    server(1, 0, 0, 2000);
    setenv("PS5DM_IN_ORDER", "1", 1);
    setenv("PS5DM_CHUNK", "16384", 1);
    /* act */
    int id = add("/files/game.bin", 4);
    int late = 0, many = 0;
    view_t v;
    for (int i = 0; i < 3000; i++) {
        v = view(id);
        if (strcmp(v.state, "queued") && strcmp(v.state, "running")) break;
        if (v.done > 300 * 16384 && v.done < FILE_SIZE - 1024 * 1024) {
            late++;
            if (v.active > 1) many++;
        }
        sleep_ms(5);
    }
    v = wait_for(id, 0);
    unsetenv("PS5DM_CHUNK");
    unsetenv("PS5DM_IN_ORDER");
    /* assert */
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "past the slots: done, bytes match");
    check(late > 5 && many * 2 > late, "past the slots: still several connections at once");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_window_delayed_head_bounds_read_ahead(void)
{
    /* arrange */
    setenv("PS5DM_IN_ORDER", "1", 1);
    setenv("PS5DM_CHUNK", "65536", 1);
    server(1, 0, 0, 0);
    /* act */
    int id = add("/lag.bin", 4);
    long long sent = 0;
    for (int i = 0; i < 200 && sent < 7 * 65536; i++) {
        sleep_ms(10);
        pthread_mutex_lock(&S.lock);
        sent = S.sent;
        pthread_mutex_unlock(&S.lock);
    }
    /* assert */
    check(sent >= 7 * 65536 && sent <= 7 * 65536 + 1 && part_size("game.bin.part") == 0,
          "four workers prefetch seven chunks without writing past a delayed first chunk");
    view_t v = wait_for(id, 0);
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "delayed head: bytes match");
    dl_remove(id);
    remove_file("game.bin");
    unsetenv("PS5DM_CHUNK");
    unsetenv("PS5DM_IN_ORDER");
}

static void test_dl_in_order_drive_refused_and_cut_connections_file_matches(void)
{
    /* arrange */
    server(1, 3, 6, 100);
    setenv("PS5DM_IN_ORDER", "1", 1);
    /* act */
    int id = add("/files/game.bin", 8);
    view_t v = wait_for(id, 0);
    unsetenv("PS5DM_IN_ORDER");
    /* assert */
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "in order, refused and cut: done, bytes match");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_auto_in_order_starts_at_eight_and_scales_up(void)
{
    /* arrange: slow per-connection reads make 8 -> 16 give a large useful-speed gain */
    setenv("PS5DM_IN_ORDER", "1", 1);
    setenv("PS5DM_CHUNK", "65536", 1);
    setenv("PS5DM_AUTO_MS", "350", 1);
    server(1, 0, 0, 8000);
    /* act */
    int id = add("/files/game.bin", DL_CONNS_AUTO);
    view_t start_v = view(id);
    view_t v = wait_for(id, 0);
    unsetenv("PS5DM_AUTO_MS");
    unsetenv("PS5DM_CHUNK");
    unsetenv("PS5DM_IN_ORDER");
    /* assert */
    check(start_v.auto_conns == 1 && start_v.conns == 8, "auto: starts with 8 connections");
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "auto scale up: done and bytes match");
    check(v.auto_conns == 1 && v.conns >= 16 && v.accepted >= 16, "auto scale up: grew from 8 to at least 16");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_auto_full_drive_speed_keeps_the_connections(void)
{
    /* arrange: the network is fast, and each 64 KB takes the drive 25 ms */
    setenv("PS5DM_IN_ORDER", "1", 1);
    setenv("PS5DM_CHUNK", "65536", 1);
    setenv("PS5DM_AUTO_MS", "300", 1);
    setenv("PS5DM_WRITE_MS", "25", 1);
    server(1, 0, 0, 0);
    /* act */
    int id = add("/files/game.bin", DL_CONNS_AUTO);
    view_t v = wait_for(id, 0);
    unsetenv("PS5DM_WRITE_MS");
    unsetenv("PS5DM_AUTO_MS");
    unsetenv("PS5DM_CHUNK");
    unsetenv("PS5DM_IN_ORDER");
    /* assert */
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "auto slow drive: done and bytes match");
    check(v.auto_conns == 1 && v.conns == 8, "auto slow drive: a busy drive neither lowers nor raises the connections");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_auto_server_limit_scales_down_and_caps(void)
{
    /* arrange */
    setenv("PS5DM_AUTO_MS", "300", 1);
    server(1, 2, 0, 2000);
    /* act */
    int id = add("/files/game.bin", DL_CONNS_AUTO);
    view_t v = wait_for(id, 0);
    unsetenv("PS5DM_AUTO_MS");
    /* assert */
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "auto limit of 2: done and bytes match");
    check(v.auto_conns == 1 && v.refused > 0 && v.conns <= 2 && v.accepted == 2, "auto limit of 2: capped at server limit");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_auto_manual_option_stays_fixed(void)
{
    /* arrange */
    setenv("PS5DM_IN_ORDER", "1", 1);
    setenv("PS5DM_CHUNK", "65536", 1);
    setenv("PS5DM_AUTO_MS", "300", 1);
    server(1, 0, 0, 6000);
    /* act */
    int id = add("/files/game.bin", 4);
    view_t v = wait_for(id, 0);
    unsetenv("PS5DM_AUTO_MS");
    unsetenv("PS5DM_CHUNK");
    unsetenv("PS5DM_IN_ORDER");
    /* assert */
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "manual with auto env: done and bytes match");
    check(v.auto_conns == 0 && v.conns == 4 && v.accepted <= 4, "manual: stays fixed at 4 connections");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_auto_pause_restart_resume_keeps_mode(void)
{
    /* arrange */
    setenv("PS5DM_AUTO_MS", "300", 1);
    server(1, 0, 0, 4000);
    int id = add("/files/game.bin", DL_CONNS_AUTO);
    wait_for(id, FILE_SIZE / 3);
    dl_pause(id);
    wait_state(id, "paused");
    /* act */
    dl_stop();
    dl_init(g_state);
    view_t loaded = view(id);
    server(1, 0, 0, 0);
    dl_resume(id);
    view_t v = wait_for(id, 0);
    unsetenv("PS5DM_AUTO_MS");
    /* assert */
    check(!strcmp(loaded.state, "paused") && loaded.auto_conns == 1 && loaded.done > 0, "auto resume: mode and progress kept");
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "auto resume: done and bytes match");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_auto_torbox_url_capped_at_four(void)
{
    /* arrange: pause scheduler before adding so no external request is ever made */
    char err[192];
    dl_stop();
    /* act */
    int id = dl_add("https://api.torbox.app/v1/api/torrents/requestdl?torrent_id=1&file_id=0", g_dl_dir, "", DL_CONNS_AUTO, 1, NULL, err, sizeof(err));
    view_t v = view(id);
    dl_remove(id);
    dl_init(g_state);
    /* assert */
    check(id > 0 && v.auto_conns == 1 && v.conns == 4, "auto TorBox URL: capped at 4 connections");
}

static void test_dl_in_order_keep_alive_reuses_sockets(void)
{
    /* arrange: 12 MiB in 256 KiB chunks = 48 requests over 4 workers */
    setenv("PS5DM_IN_ORDER", "1", 1);
    setenv("PS5DM_CHUNK", "262144", 1);
    pthread_mutex_lock(&S.lock);
    S.keep_alive = 1;
    S.tcp_conns = 0;
    S.http_reqs = 0;
    pthread_mutex_unlock(&S.lock);
    server(1, 0, 0, 0);
    /* act */
    int id = add("/files/game.bin", 4);
    view_t v = wait_for(id, 0);
    pthread_mutex_lock(&S.lock);
    int tcp = S.tcp_conns, reqs = S.http_reqs;
    S.keep_alive = 0;
    pthread_mutex_unlock(&S.lock);
    unsetenv("PS5DM_CHUNK");
    unsetenv("PS5DM_IN_ORDER");
    /* assert: far fewer TCP connections than HTTP chunk requests */
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "keep-alive: done and bytes match");
    check(reqs >= 40 && tcp < reqs / 4, "keep-alive: sockets reused across sequential chunks");
    dl_remove(id);
    remove_file("game.bin");
}

static void test_dl_in_order_head_hedge_rescues_slow_chunk(void)
{
    /* arrange: first request to chunk 0 stalls 900 ms; hedge triggers at 150 ms and wins cleanly */
    setenv("PS5DM_IN_ORDER", "1", 1);
    setenv("PS5DM_CHUNK", "65536", 1);
    setenv("PS5DM_HEDGE_MS", "150", 1);
    server(1, 0, 0, 0);
    /* act */
    int id = add("/lag-once.bin", 4);
    view_t v = wait_for(id, 0);
    unsetenv("PS5DM_HEDGE_MS");
    unsetenv("PS5DM_CHUNK");
    unsetenv("PS5DM_IN_ORDER");
    /* assert */
    check(!strcmp(v.state, "done") && file_matches("game.bin", 0), "head hedge: done and bytes match");
    dl_remove(id);
    remove_file("game.bin");
}

/* ---- two at once ---- */

/* The most connections /twin/<n>/ has had at once since server() */
static int most(int n)
{
    pthread_mutex_lock(&S.lock);
    int v = S.most[n];
    pthread_mutex_unlock(&S.lock);
    return v;
}

static int open_now(int n)
{
    pthread_mutex_lock(&S.lock);
    int v = S.of[n];
    pthread_mutex_unlock(&S.lock);
    return v;
}

/* Waits up to 8 s for /twin/<n>/ to have at least that many connections. A download only shows progress after its
 * first 1 MiB on disk, which is late for a file this small. */
static void wait_open(int n, int count)
{
    for (int i = 0; i < 800 && open_now(n) < count; i++) sleep_ms(10);
}

/* Waits up to 8 s for the download to be in state, first or not, with that many connections (0 for any) */
static view_t wait_place(int id, const char *state, int first, int conns)
{
    view_t v = view(id);
    for (int i = 0; i < 800 && (strcmp(v.state, state) || v.first != first || (conns && v.conns != conns)); i++) {
        sleep_ms(10);
        v = view(id);
    }
    return v;
}

static int is_at(view_t v, const char *state, int first, int conns)
{
    return !strcmp(v.state, state) && v.first == first && (!conns || v.conns == conns);
}

/* Both end, and each file has its own bytes. Both leave the list. */
static void finish_twins(const char *what, int a, int b)
{
    char msg[160];
    server(1, 0, 0, 0);
    view_t va = wait_for(a, 0), vb = wait_for(b, 0);
    snprintf(msg, sizeof(msg), "%s: both end (%s, %s)", what, va.state, vb.state);
    check(!strcmp(va.state, "done") && !strcmp(vb.state, "done"), msg);
    snprintf(msg, sizeof(msg), "%s: each file has its own bytes", what);
    check(file_matches("twin1.bin", 1) && file_matches("twin2.bin", 2), msg);
    dl_remove(a);
    dl_remove(b);
    remove_file("twin1.bin");
    remove_file("twin2.bin");
}

static void test_dl_two_at_once_files_match_and_first_has_its_connections(void)
{
    /* arrange */
    server(1, 0, 0, 16000);
    int a = add("/twin/1/x", 8);
    wait_open(1, 8);
    /* act */
    int b = add("/twin/2/x", 8);
    wait_open(2, 2);
    sleep_ms(300);
    /* assert */
    view_t va = view(a), vb = view(b);
    check(is_at(va, "running", 1, 8) && is_at(vb, "running", 0, 2), "two: both run, the first with all its connections");
    check(most(1) >= 8 && most(2) <= 3, "two: the server sees 8 connections and 2");
    wait_for(a, 0);
    check(is_at(wait_place(b, "running", 1, 8), "running", 1, 8), "two: the other gets all of its own when the first ends");
    finish_twins("two", a, b);
}

static void test_dl_two_in_order_files_match(void)
{
    setenv("PS5DM_IN_ORDER", "1", 1);
    setenv("PS5DM_CHUNK", "65536", 1);
    server(1, 0, 0, 4000);
    int a = add("/twin/1/x", 32), b = add("/twin/2/x", 32);
    wait_for(b, 200 * 1024);
    check(is_at(view(a), "running", 1, 32) && is_at(view(b), "running", 0, 4), "two in order: both are written");
    finish_twins("two in order", a, b);
    unsetenv("PS5DM_CHUNK");
    unsetenv("PS5DM_IN_ORDER");
}

static void test_dl_three_links_third_waits(void)
{
    server(1, 0, 0, 16000);
    int a = add("/twin/1/x", 4), b = add("/twin/2/x", 4), c = add("/twin/3/x", 4);
    wait_open(2, 2);
    sleep_ms(600);
    view_t v = view(c);
    check(!strcmp(v.state, "queued") && !v.waits[0] && !strcmp(view(b).state, "running"), "three: the third waits for a place");
    dl_remove(a);
    wait_place(c, "running", 0, 0);
    check(!strcmp(view(c).state, "running") && view(b).first, "three: it takes the place of one that leaves, not its rank");
    dl_remove(b);
    server(1, 0, 0, 0);
    wait_for(c, 0);
    check(file_matches("twin3.bin", 3), "three: its file matches");
    dl_remove(c);
    remove_file("twin3.bin");
}

static void test_dl_first_makes_room_and_the_other_goes_on(void)
{
    /* arrange */
    server(1, 0, 0, 16000);
    int a = add("/twin/1/x", 8), b = add("/twin/2/x", 8);
    wait_for(b, 100 * 1024);  /* the first 1 MiB of one of its connections */
    int c = add("/twin/3/x", 8);
    sleep_ms(300);
    /* act */
    int ok = dl_first(c);
    /* assert */
    view_t vc = wait_place(c, "running", 1, 8), vb = view(b), va = wait_place(a, "running", 0, 2);
    check(ok && is_at(vc, "running", 1, 8), "room: the chosen one runs, and first");
    check(!strcmp(vb.state, "queued") && vb.done > 0, "room: the last to start is back in the queue with what it had");
    check(is_at(va, "running", 0, 2), "room: the one that was first makes way");
    check(!dl_first(9999), "room: no such download");
    server(1, 0, 0, 0);
    wait_for(c, 0);
    check(file_matches("twin3.bin", 3), "room: its file matches");
    dl_remove(c);
    remove_file("twin3.bin");
    finish_twins("room", a, b);
}

/* Each of the two has conns connections when it is the first, and side when it is not */
static void swap_places(const char *what, int conns, int side)
{
    char msg[160];
    server(1, 0, 0, 16000);
    int a = add("/twin/1/x", conns), b = add("/twin/2/x", conns);
    wait_open(1, conns);
    wait_open(2, side);
    dl_first(b);
    view_t vb = wait_place(b, "running", 1, conns), va = wait_place(a, "running", 0, side);
    for (int i = 0; i < 500 && (open_now(1) > side || open_now(2) < conns); i++) sleep_ms(10);
    int left = open_now(1), taken = open_now(2);
    snprintf(msg, sizeof(msg), "%s: the chosen one gets its connections", what);
    check(is_at(vb, "running", 1, conns) && taken >= conns, msg);
    snprintf(msg, sizeof(msg), "%s: the other keeps %d (%d open)", what, side, left);
    check(is_at(va, "running", 0, side) && left <= side && left > 0, msg);
    finish_twins(what, a, b);
}

static void test_dl_first_while_both_run_swaps_the_places(void)
{
    swap_places("swap", 8, 2);
    setenv("PS5DM_IN_ORDER", "1", 1);
    setenv("PS5DM_CHUNK", "65536", 1);
    swap_places("swap in order", 32, 4);
    unsetenv("PS5DM_CHUNK");
    unsetenv("PS5DM_IN_ORDER");
}

static void test_dl_pause_and_cancel_one_leave_the_other_running(void)
{
    server(1, 0, 0, 16000);
    int a = add("/twin/1/x", 8), b = add("/twin/2/x", 8);
    wait_open(2, 2);
    dl_pause(a);
    wait_state(a, "paused");
    check(is_at(wait_place(b, "running", 1, 8), "running", 1, 8) && !strcmp(view(a).state, "paused"), "one paused: the other comes first");
    dl_resume(a);
    dl_pause(a);
    dl_resume(a);
    check(is_at(wait_place(a, "running", 0, 2), "running", 0, 2), "one paused: it comes back behind");
    dl_remove(b);
    for (int i = 0; i < 800 && (view(b).found || exists_in_dl("twin2.bin.part")); i++) sleep_ms(10);
    check(!view(b).found && !exists_in_dl("twin2.bin.part") && !strcmp(view(a).state, "running"), "one cancelled: only its files go");
    b = add("/twin/2/x", 8);
    finish_twins("one paused, one cancelled", a, b);
}

static void test_dl_restart_with_two_running_goes_on_with_both(void)
{
    server(1, 0, 0, 16000);
    int a = add("/twin/1/x", 8), b = add("/twin/2/x", 8);
    wait_for(b, 200 * 1024);
    dl_first(b);
    wait_place(b, "running", 1, 8);
    long long da = view(a).done, db = view(b).done;
    dl_stop();
    check(!strcmp(view(a).state, "queued") && !strcmp(view(b).state, "queued"), "restart: both are kept in the queue");
    dl_init(g_state);
    view_t vb = wait_place(b, "running", 1, 8), va = wait_place(a, "running", 0, 2);
    check(is_at(va, "running", 0, 2) && is_at(vb, "running", 1, 8), "restart: both run, the chosen one still first");
    check(va.done >= da && vb.done >= db, "restart: from where they were");
    finish_twins("restart", a, b);
}

static void test_dl_site_with_one_at_a_time_second_waits(void)
{
    /* arrange */
    server(1, 0, 0, 16000);
    S.one_site_file = 1;
    int a = add("/twin/1/x", 8);
    wait_open(1, 8);
    /* act */
    int b = add("/twin/2/x", 8);
    view_t v = view(b);
    for (int i = 0; i < 800 && strcmp(v.waits, "site"); i++) {
        sleep_ms(10);
        v = view(b);
    }
    /* assert */
    sleep_ms(700);
    check(!strcmp(view(b).state, "queued") && !strcmp(view(b).waits, "site"), "one at a time: the second waits, and says why");
    check(is_at(view(a), "running", 1, 8), "one at a time: the first goes on with all its connections");
    /* act: the user wants the second first */
    dl_first(b);
    v = wait_place(b, "running", 1, 8);
    check(is_at(v, "running", 1, 8) && !strcmp(view(a).state, "queued"), "one at a time: chosen, it takes the turn");
    sleep_ms(700);
    check(!strcmp(view(a).waits, "site") && !strcmp(view(b).state, "running"), "one at a time: and the first waits for it");
    pthread_mutex_lock(&S.lock);
    S.slow_us = 0;
    pthread_mutex_unlock(&S.lock);
    wait_for(b, 0);
    wait_for(a, 0);
    finish_twins("one at a time", a, b);
}

static void test_dl_gone_link_beside_another_fails_at_once(void)
{
    server(1, 0, 0, 16000);
    int a = add("/twin/1/x", 4);
    wait_open(1, 4);
    int b = add("/gone", 4), c = add("/needs?X-Amz-Date=20200101T000000Z&X-Amz-Expires=60", 4);
    view_t vb = wait_for(b, 0), vc = wait_for(c, 0);
    check(!strcmp(vb.state, "failed") && !strcmp(vc.state, "failed") && vc.expired > 0, "gone: told at once, not after the other ends");
    check(!strcmp(view(a).state, "running"), "gone: which goes on");
    dl_remove(b);
    dl_remove(c);
    b = add("/twin/2/x", 4);
    finish_twins("gone", a, b);
}

static void test_dl_two_that_do_not_fit_together_second_waits(void)
{
    char room[32];
    snprintf(room, sizeof(room), "%lld", FILE_SIZE + FILE_SIZE / 2 + 16LL * 1024 * 1024);
    setenv("PS5DM_FREE", room, 1);
    server(1, 0, 0, 16000);
    int a = add("/twin/1/x", 8);
    wait_open(1, 8);
    int b = add("/twin/2/x", 8);
    view_t v = view(b);
    for (int i = 0; i < 300 && strcmp(v.waits, "space"); i++) {
        sleep_ms(10);
        v = view(b);
    }
    check(!strcmp(v.state, "queued") && !strcmp(v.waits, "space") && view(a).first, "no room for both: the second waits, and says why");
    finish_twins("no room for both", a, b);
    unsetenv("PS5DM_FREE");
}

static void set_free(long long bytes)
{
    char room[32];
    snprintf(room, sizeof(room), "%lld", bytes + 16LL * 1024 * 1024);
    setenv("PS5DM_FREE", room, 1);
}

static view_t wait_waits(int id, const char *why)
{
    view_t v = view(id);
    for (int i = 0; i < 800 && strcmp(v.waits, why); i++) {
        sleep_ms(10);
        v = view(id);
    }
    return v;
}

static void test_dl_first_that_waits_for_space_starts_with_a_third_around(void)
{
    /* arrange: one runs, one waits for space, and a third took the second place */
    set_free(FILE_SIZE + FILE_SIZE / 2);
    server(1, 0, 0, 16000);
    int a = add("/twin/1/x", 8);
    wait_open(1, 8);
    int c = add("/twin/3/x", 8);
    check(!strcmp(wait_waits(c, "space").waits, "space"), "first without room: it waits for space");
    set_free(3 * FILE_SIZE);
    int b = add("/twin/2/x", 8);
    wait_open(2, 2);
    /* act */
    dl_first(c);
    /* assert */
    view_t v = wait_place(c, "running", 1, 8), va = view(a), vb = view(b);
    check(is_at(v, "running", 1, 8) && strcmp(va.state, "done") && strcmp(vb.state, "done"),
          "first without room: it starts, with the others out of its way");
    sleep_ms(700);
    check(is_at(view(c), "running", 1, 8), "first without room: and stays");
    server(1, 0, 0, 0);
    wait_for(c, 0);
    check(file_matches("twin3.bin", 3), "first without room: its file matches");
    dl_remove(c);
    remove_file("twin3.bin");
    finish_twins("first without room", a, b);
    unsetenv("PS5DM_FREE");
}

static void test_dl_waits_for_space_tries_again_when_one_ends(void)
{
    /* arrange */
    set_free(FILE_SIZE + FILE_SIZE / 2);
    server(1, 0, 0, 16000);
    int a = add("/twin/1/x", 8);
    wait_open(1, 8);
    int c = add("/twin/3/x", 8);
    wait_waits(c, "space");
    set_free(3 * FILE_SIZE);
    int b = add("/twin/2/x", 8);
    wait_open(2, 2);
    /* act */
    dl_remove(a);
    /* assert */
    wait_place(c, "running", 0, 2);
    check(!strcmp(view(c).state, "running") && !strcmp(view(b).state, "running"), "room again: it starts when one ends, not when all do");
    dl_remove(b);
    server(1, 0, 0, 0);
    wait_for(c, 0);
    dl_remove(c);
    remove_file("twin3.bin");
    unsetenv("PS5DM_FREE");
}

static void test_dl_stopped_while_it_is_looked_at_does_not_wait_in_the_queue(void)
{
    /* arrange: it would wait for space, and its host takes a while to answer */
    set_free(FILE_SIZE + FILE_SIZE / 2);
    server(1, 0, 0, 16000);
    int a = add("/twin/1/x", 8);
    wait_open(1, 8);
    pthread_mutex_lock(&S.lock);
    S.hold_ms = 1200;
    pthread_mutex_unlock(&S.lock);
    int b = add("/twin/2/x", 8), c = add("/twin/3/x", 8);
    wait_place(b, "running", 0, 0);
    /* act */
    dl_pause(b);
    wait_place(c, "running", 0, 0);
    dl_remove(c);
    /* assert */
    for (int i = 0; i < 800 && view(c).found; i++) sleep_ms(10);
    check(!view(c).found, "stopped while looked at: cancelled, it leaves the list");
    check(!strcmp(view(b).state, "paused"), "stopped while looked at: paused, it stays paused");
    unsetenv("PS5DM_FREE");
    dl_resume(b);
    finish_twins("stopped while looked at", a, b);
}

static void test_dl_first_makes_room_without_losing_what_cannot_resume(void)
{
    /* arrange: the last to start is sent whole, so stopping it would throw away what it has */
    server(1, 0, 0, 4000);
    S.whole = 2;
    int a = add("/twin/1/x", 2);
    wait_open(1, 2);
    int b = add("/twin/2/x", 8);
    wait_for(b, 1);
    int c = add("/twin/3/x", 8);
    /* act */
    dl_first(c);
    wait_place(c, "running", 1, 8);
    /* assert */
    check(is_at(view(c), "running", 1, 8) && !strcmp(view(b).state, "running") && !strcmp(view(a).state, "queued"),
          "cannot resume: the one that can goes back to the queue");
    dl_remove(c);
    dl_remove(b);
    b = add("/twin/2/x", 8);
    finish_twins("cannot resume", a, b);
}

static void link_expires_midway(const char *what)
{
    /* arrange */
    char url[160], err[192], msg[160];
    server(1, 0, 0, 8000);
    long long at = (long long)time(NULL) + 2;
    snprintf(url, sizeof(url), "/twin/1/x?Expires=%lld", at);
    int id = add(url, 4);
    wait_for(id, 1);
    while ((long long)time(NULL) <= at) sleep_ms(20);
    /* act */
    long long t = now_ms();
    S.locked = 1;
    view_t v = wait_for(id, 0);
    t = now_ms() - t;
    /* assert */
    snprintf(msg, sizeof(msg), "%s: told in seconds, not after minutes of tries (%lld ms)", what, t);
    check(!strcmp(v.state, "failed") && v.expired > 0 && t < 10000, msg);
    server(1, 0, 0, 0);
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/twin/1/x?Expires=99999999999", g_port);
    long long had = v.done;
    dl_set_url(id, url, NULL, 0, err, sizeof(err));
    v = wait_for(id, 0);
    snprintf(msg, sizeof(msg), "%s: a new link goes on from there", what);
    check(had > 0 && !strcmp(v.state, "done") && file_matches("twin1.bin", 1), msg);
    dl_remove(id);
    remove_file("twin1.bin");
}

static void test_dl_link_that_expires_midway_is_told_at_once(void)
{
    link_expires_midway("expires midway");
    setenv("PS5DM_IN_ORDER", "1", 1);
    setenv("PS5DM_CHUNK", "65536", 1);
    link_expires_midway("expires midway in order");
    unsetenv("PS5DM_CHUNK");
    unsetenv("PS5DM_IN_ORDER");
}

static void test_dl_auto_second_is_tuned_only_when_it_comes_first(void)
{
    setenv("PS5DM_AUTO_MS", "300", 1);
    server(1, 0, 0, 8000);
    int a = add("/twin/1/x", DL_CONNS_AUTO);
    wait_open(1, 8);
    int b = add("/twin/2/x", DL_CONNS_AUTO);
    wait_open(2, 2);
    int top = 0;
    for (int i = 0; i < 1000 && !strcmp(view(a).state, "running"); i++) {
        view_t v = view(b);
        if (!v.first && v.conns > top) top = v.conns;
        sleep_ms(10);
    }
    check(top >= 2 && top <= 4, "auto: the second keeps to a few connections");
    view_t v = view(b);
    for (int i = 0; i < 500 && v.conns < 8 && strcmp(v.state, "done"); i++) {
        sleep_ms(10);
        v = view(b);
    }
    check(v.conns >= 8 && v.auto_conns, "auto: it is tuned once it comes first");
    finish_twins("auto", a, b);
    unsetenv("PS5DM_AUTO_MS");
}

static void (*const tests[])(void) = {
    test_dl_ranges_eight_connections_file_matches,
    test_dl_no_ranges_one_connection_file_matches,
    test_dl_server_limits_connections_goes_on_with_accepted,
    test_dl_cut_connections_retry_file_matches,
    test_dl_in_order_drive_file_never_runs_ahead,
    test_dl_in_order_more_chunks_than_slots_keeps_every_connection,
    test_dl_in_order_drive_refused_and_cut_connections_file_matches,
    test_dl_window_delayed_head_bounds_read_ahead,
    test_dl_auto_in_order_starts_at_eight_and_scales_up,
    test_dl_auto_full_drive_speed_keeps_the_connections,
    test_dl_auto_server_limit_scales_down_and_caps,
    test_dl_auto_manual_option_stays_fixed,
    test_dl_auto_pause_restart_resume_keeps_mode,
    test_dl_auto_torbox_url_capped_at_four,
    test_dl_in_order_keep_alive_reuses_sockets,
    test_dl_in_order_head_hedge_rescues_slow_chunk,
    test_dl_redirect_followed_file_matches,
    test_http_get_redirect_loop_stops_at_first_return,
    test_dl_pause_restart_resume_keeps_what_was_done,
    test_dl_file_changed_on_server_preserves_progress,
    test_dl_in_order_restart_keeps_recycled_chunks,
    test_dl_short_partial_file_blocks_resume,
    test_dl_power_cut_keeps_only_what_reached_the_drive,
    test_dl_damaged_state_goes_on_from_the_one_before,
    test_dl_both_states_damaged_blocks_resume,
    test_dl_cancel_deletes_temporary_files,
    test_history_move_delete_cancel_follow_the_file,
    test_dl_page_link_refused_keeps_part,
    test_dl_page_link_just_given_is_opened_once,
    test_dl_expired_link_is_told_and_renewed,
    test_dl_power_off_while_running_resumes_same_name,
    test_dl_speed_limit_holds_and_comes_off,
    test_dl_headers_go_to_own_host_only,
    test_dl_add_outside_roots_refused,
    test_dl_two_at_once_files_match_and_first_has_its_connections,
    test_dl_two_in_order_files_match,
    test_dl_three_links_third_waits,
    test_dl_first_makes_room_and_the_other_goes_on,
    test_dl_done_is_told_once_with_the_path_and_a_cancel_is_not,
    test_dl_first_while_both_run_swaps_the_places,
    test_dl_pause_and_cancel_one_leave_the_other_running,
    test_dl_restart_with_two_running_goes_on_with_both,
    test_dl_site_with_one_at_a_time_second_waits,
    test_dl_gone_link_beside_another_fails_at_once,
    test_dl_two_that_do_not_fit_together_second_waits,
    test_dl_auto_second_is_tuned_only_when_it_comes_first,
    test_dl_link_that_expires_midway_is_told_at_once,
    test_dl_first_that_waits_for_space_starts_with_a_third_around,
    test_dl_waits_for_space_tries_again_when_one_ends,
    test_dl_stopped_while_it_is_looked_at_does_not_wait_in_the_queue,
    test_dl_first_makes_room_without_losing_what_cannot_resume,
};

int main(int argc, char **argv)
{
    char tmpl[] = "/tmp/ps5dm_dl_XXXXXX";
    if (!mkdtemp(tmpl)) return 1;
    snprintf(g_root, sizeof(g_root), "%s", tmpl);
    snprintf(g_state, sizeof(g_state), "%s/state", g_root);
    snprintf(g_dl_dir, sizeof(g_dl_dir), "%s/dl", g_root);
    mkdir(g_state, 0777);
    mkdir(g_dl_dir, 0777);
    char logp[400];
    snprintf(logp, sizeof(logp), "%s/log.txt", g_root);
    log_init(logp);
    const char *roots[] = { g_root };
    fs_set_roots(roots, 1);
    fs_set_changed(history_path_changed);
    history_init(g_state);
    settings_init(g_state);
    if (!start_server() || !http_init() || !dl_init(g_state)) {
        printf("test_dl_local: setup failed\n");
        return 1;
    }

    /* "test_dl_local 2 4" runs the second quarter of them */
    int part = argc > 2 ? atoi(argv[1]) - 1 : 0, parts = argc > 2 ? atoi(argv[2]) : 1;
    for (int i = 0; i < (int)(sizeof(tests) / sizeof(tests[0])); i++)
        if (i % parts == part) tests[i]();
    dl_stop();

    char cmd[400];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_root);
    if (system(cmd) != 0) printf("cleanup failed\n");
    printf("test_dl_local: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures != 0;
}
