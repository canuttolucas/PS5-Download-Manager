/* Packages: what they say about themselves, the order they are installed in, and the history of
 * extractions, on a temporary folder */
#include "exhistory.h"
#include "fs.h"
#include "pkg.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_checks, g_failures;
static char g_root[256];

static void check(int ok, const char *what)
{
    g_checks++;
    if (!ok) {
        g_failures++;
        printf("FAIL: %s\n", what);
    }
}

static void be32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static void le(unsigned char *p, unsigned v, int n)
{
    for (int i = 0; i < n; i++) p[i] = (unsigned char)(v >> (8 * i));
}

/* A PS4 package with a param.sfo holding TITLE and CATEGORY */
static unsigned g_content;   /* 0 for the usual content ID, or the end of another one */

static void make_ps4(const char *path, const char *title, const char *category)
{
    static unsigned char f[0x800];
    memset(f, 0, sizeof(f));
    memcpy(f, "\x7f" "CNT", 4);
    be32(f + 0x10, 1);
    be32(f + 0x18, 0x100);
    memcpy(f + 0x40, "UP0000-CUSA12345_00-TESTTESTTESTTEST", 36);
    if (g_content) snprintf((char *)f + 0x40 + 32, 5, "%04u", g_content);
    be32(f + 0x100, 0x1000);
    be32(f + 0x110, 0x200);
    be32(f + 0x114, 0x100);
    unsigned char *s = f + 0x200;
    memcpy(s, "\0PSF", 4);
    le(s + 8, 0x40, 4);
    le(s + 12, 0x60, 4);
    le(s + 16, 2, 4);
    memcpy(s + 0x40, "TITLE\0CATEGORY", 15);
    le(s + 20, 0, 2);
    le(s + 24, (unsigned)strlen(title) + 1, 4);
    le(s + 32, 0, 4);
    le(s + 36, 6, 2);
    le(s + 40, 3, 4);
    le(s + 48, 0x40, 4);
    memcpy(s + 0x60, title, strlen(title));
    memcpy(s + 0xa0, category, 2);
    FILE *o = fopen(path, "wb");
    if (o) {
        fwrite(f, 1, sizeof(f), o);
        fclose(o);
    }
}

/* A small PNG: its signature and some bytes */
static const unsigned char k_png[] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 1, 2, 3 };

/* A PS5 package: the wrapper, then the header with a param.json and an icon0.png */
static void make_ps5(const char *path)
{
    static unsigned char f[0x2000];
    const char *json = "{\"titleId\":\"PPSA00001\",\"contentVersion\":\"01.002.000\",\"applicationDrmType\":\"standard\","
                       "\"localizedParameters\":{\"en-US\":{\"titleName\":\"My \\\"PS5\\\" Game\"}}}";
    memset(f, 0, sizeof(f));
    memcpy(f, "\x7f" "FIH", 4);
    le(f + 0x58, 0x1000, 4);
    unsigned char *c = f + 0x1000;
    memcpy(c, "\x7f" "CNT", 4);
    be32(c + 0x10, 2);
    be32(c + 0x18, 0x100);
    memcpy(c + 0x40, "UP0000-PPSA00001_00-TESTTESTTESTTEST", 36);
    be32(c + 0x100, 0x2000);
    be32(c + 0x110, 0x200);
    be32(c + 0x114, (unsigned)strlen(json));
    memcpy(c + 0x200, json, strlen(json));
    be32(c + 0x120, 0x1200);
    be32(c + 0x130, 0x800);
    be32(c + 0x134, sizeof(k_png));
    memcpy(c + 0x800, k_png, sizeof(k_png));
    FILE *o = fopen(path, "wb");
    if (o) {
        fwrite(f, 1, sizeof(f), o);
        fclose(o);
    }
}

static int says(void (*json)(jb_t *), const char *text)
{
    jb_t b;
    jb_init(&b);
    json(&b);
    int found = strstr(b.buf, text) != NULL;
    jb_free(&b);
    return found;
}

static void test_pkg_read_tells_games_updates_and_dlc(void)
{
    /* arrange */
    char p[400], err[200] = "";
    pkg_info_t i;
    snprintf(p, sizeof(p), "%s/a.pkg", g_root);
    /* act and assert */
    make_ps4(p, "My Game", "gd");
    check(pkg_read(p, &i, err, sizeof(err)) && !strcmp(i.name, "My Game") && !strcmp(i.kind, "game") && !strcmp(i.title_id, "CUSA12345"), "a PS4 game");
    make_ps4(p, "My Game", "gp");
    check(pkg_read(p, &i, err, sizeof(err)) && !strcmp(i.kind, "update"), "a PS4 update");
    make_ps4(p, "My Game", "ac");
    check(pkg_read(p, &i, err, sizeof(err)) && !strcmp(i.kind, "dlc"), "a PS4 DLC");
    make_ps5(p);
    check(pkg_read(p, &i, err, sizeof(err)) && !strcmp(i.name, "My \"PS5\" Game") && !strcmp(i.title_id, "PPSA00001") &&
          !strcmp(i.version, "01.002.000") && !strcmp(i.kind, "game"), "a PS5 game");
    FILE *f = fopen(p, "wb");
    if (f) {
        fprintf(f, "<!doctype html><html>not a package</html>");
        fclose(f);
    }
    check(!pkg_read(p, &i, err, sizeof(err)) && err[0], "a web page saved as .pkg is refused");
    check(!pkg_install("/etc/passwd", 0, err, sizeof(err)), "a file outside the drives is refused");
    unlink(p);
}

static void test_pkg_install_game_goes_before_its_update(void)
{
    /* arrange */
    char game[400], update[400], err[200] = "";
    snprintf(game, sizeof(game), "%s/game.pkg", g_root);
    snprintf(update, sizeof(update), "%s/update.pkg", g_root);
    make_ps4(game, "The Game", "gd");
    make_ps4(update, "The Update", "gp");
    pkg_init(g_root);
    /* act */
    pkg_scan();
    for (int i = 0; i < 100 && says(pkg_json, "\"scanning\":true"); i++) sleep_ms(20);
    check(says(pkg_json, "game.pkg") && says(pkg_json, "The Update"), "the scan finds the packages");
    pkg_stop();
    int ok = pkg_install(update, 0, err, sizeof(err)) && pkg_install(game, 0, err, sizeof(err));
    check(ok && !pkg_install(game, 0, err, sizeof(err)), "a package is queued once");
    pkg_init(g_root);
    check(pkg_busy_path(game) && pkg_busy_path(g_root) && !pkg_busy_path("/elsewhere"), "what is being installed stays where it is");
    int game_first = 0;
    for (int i = 0; i < 400 && pkg_is_active(); i++) {
        sleep_ms(100);
        game_first |= says(pkg_json, "\"id\":2,\"state\":\"done\"") && !says(pkg_json, "\"id\":1,\"state\":\"done\"");
    }
    /* assert */
    check(game_first, "the game goes first, though its update was asked for before");
    check(says(pkg_json, "\"id\":1,\"state\":\"done\"") && says(pkg_json, "\"id\":2,\"state\":\"done\""), "both end installed");
    check(!pkg_busy_path(game), "and are free again");
    pkg_stop();
    pkg_init(g_root);
    check(says(pkg_json, "\"id\":2,\"state\":\"done\"") && pkg_remove(2) && !says(pkg_json, "\"id\":2"), "the list survives a restart");
    pkg_stop();
}

/* The file is deleted a moment after the installation is called done */
static int went(const char *path)
{
    for (int i = 0; i < 50 && access(path, F_OK) == 0; i++) sleep_ms(100);
    return access(path, F_OK) != 0;
}

static int stays(const char *path)
{
    sleep_ms(300);
    return access(path, F_OK) == 0;
}

static int start_with(const char *answers, char *path, size_t n)
{
    char err[200] = "";
    snprintf(path, n, "%s/over.pkg", g_root);
    make_ps4(path, "Over It", "gp");
    setenv("PS5DM_INSTALLER", answers, 1);
    return pkg_install(path, 1, err, sizeof(err));
}

/* Installs a package of its own content ID, with the file deleted after it, over a stand-in that gives these answers */
static int install_with(const char *answers, char *path, size_t n)
{
    static unsigned last;
    g_content = ++last;
    int ok = start_with(answers, path, n);
    g_content = 0;
    for (int i = 0; i < 200 && pkg_is_active(); i++) sleep_ms(100);
    return ok && !pkg_is_active();
}

static void test_pkg_install_over_an_installed_game_waits_for_its_own_end(void)
{
    /* arrange */
    char path[400], file[400];
    snprintf(file, sizeof(file), "%s/pkg.json", g_root);
    unlink(file);
    setenv("PS5DM_STALE_MS", "2000", 1);
    pkg_init(g_root);
    /* act and assert: the game is installed, and the PS5 says only that */
    check(install_with("playable 10 10", path, sizeof(path)) && says(pkg_json, "\"id\":1,\"state\":\"unknown\""), "the game's own status does not end the update");
    check(stays(path), "and the update's file is kept");
    check(install_with("completed 10 10,playable 10 10,completed 10 10", path, sizeof(path)) && says(pkg_json, "\"id\":2,\"state\":\"unknown\"") &&
          stays(path), "nor do other words for the same installation");
    check(install_with("playable 10 10,playable 10 10,installing 2 5,completed 10 10", path, sizeof(path)) && says(pkg_json, "\"id\":3,\"state\":\"done\""),
          "seen going on, it ends installed");
    int gone = went(path);
    for (int i = 0; i < 50 && !says(pkg_json, "\"deleted\":true"); i++) sleep_ms(20);  /* told just after the file went */
    check(gone && says(pkg_json, "\"deleted\":true"), "and its file is deleted");
    check(install_with("completed 10 10,completed 5 5", path, sizeof(path)) && says(pkg_json, "\"id\":4,\"state\":\"done\""), "another size is another installation");
    check(install_with("none 0 0,completed 5 5", path, sizeof(path)) && says(pkg_json, "\"id\":5,\"state\":\"done\"") && went(path),
          "a small package on a clean console ends at once");
    check(install_with("? ? ?,completed 5 5", path, sizeof(path)) && says(pkg_json, "\"id\":6,\"state\":\"unknown\"") && stays(path),
          "with no answer before it, it must be seen going on");
    pkg_stop();
    unsetenv("PS5DM_INSTALLER");
    unsetenv("PS5DM_STALE_MS");
    unlink(path);
    unlink(file);
}

/* The same, taken as an update: the game stays "playable" and the update's own record gives these answers */
static int update_with(const char *answers, char *path, size_t n)
{
    setenv("PS5DM_INSTALLER_PATCH", answers, 1);
    int ok = install_with("playable 10 10", path, n);
    unsetenv("PS5DM_INSTALLER_PATCH");
    return ok;
}

static void test_pkg_install_of_an_update_follows_its_own_record(void)
{
    /* arrange */
    char path[400], file[400];
    snprintf(file, sizeof(file), "%s/pkg.json", g_root);
    unlink(file);
    setenv("PS5DM_STALE_MS", "2000", 1);
    pkg_init(g_root);
    /* act and assert */
    check(update_with("none 0 0,none 0 0,installing 2 5,installing 2 5,playable 5 5", path, sizeof(path)) && says(pkg_json, "\"id\":1,\"state\":\"done\"") &&
          went(path), "an update ends with its own record, not with the game's");
    check(update_with("playable 5 5", path, sizeof(path)) && says(pkg_json, "\"id\":2,\"state\":\"unknown\"") && stays(path),
          "the record of an earlier update does not end this one");
    check(update_with("none 0 0,installing 2 5,promoting 5 5,none 0 0", path, sizeof(path)) && says(pkg_json, "\"id\":3,\"state\":\"done\"") &&
          stays(path), "a record gone after all the bytes is an end, with the file kept");
    check(install_with("error 0 0,error 0 0,error 0 0,installing 2 5,completed 5 5", path, sizeof(path)) && says(pkg_json, "\"id\":4,\"state\":\"done\""),
          "the error of an earlier try does not fail this one");
    check(install_with("none 0 0,installing 2 5,error 2 5", path, sizeof(path)) && says(pkg_json, "\"id\":5,\"state\":\"failed\"") &&
          stays(path), "an error of its own does");
    check(install_with("playable 0 0", path, sizeof(path)) && says(pkg_json, "\"id\":6,\"state\":\"unknown\""), "an answer without sizes does not hold the queue");
    check(install_with("error 0 0 80a30002,installing 0 5 80a30002,installing 2 5,completed 5 5", path, sizeof(path)) && says(pkg_json, "\"id\":7,\"state\":\"done\""),
          "nor does its code, left over while this one starts");
    check(install_with("installing 2 5,installing 3 5,playable 5 5", path, sizeof(path)) && says(pkg_json, "\"id\":8,\"state\":\"done\"") && stays(path),
          "with another installation going on before it, the file is kept");
    check(install_with("error 0 0,playable 10 10", path, sizeof(path)) && says(pkg_json, "\"id\":9,\"state\":\"unknown\"") && stays(path),
          "a game installed under an old error is not this installation");
    check(install_with("completed 10 10,completed 0 0,completed 0 0,completed 10 10", path, sizeof(path)) && says(pkg_json, "\"id\":10,\"state\":\"unknown\"") &&
          stays(path), "nor are sizes gone another size");
    pkg_stop();
    unsetenv("PS5DM_INSTALLER");
    unsetenv("PS5DM_STALE_MS");
    unlink(path);
    unlink(file);
}

static void test_pkg_with_the_same_answer_for_long_waits_for_the_user(void)
{
    /* arrange */
    char path[400], file[400];
    snprintf(file, sizeof(file), "%s/pkg.json", g_root);
    unlink(file);
    setenv("PS5DM_STALE_MS", "1500", 1);
    pkg_init(g_root);
    /* act: the same content twice, the first one's record never seen */
    check(start_with("playable 10 10", path, sizeof(path)), "the first is taken");
    for (int i = 0; i < 100 && pkg_is_active(); i++) sleep_ms(100);
    start_with("none 0 0,installing 2 5,completed 5 5", path, sizeof(path));
    for (int i = 0; i < 100 && pkg_is_active(); i++) sleep_ms(100);
    /* assert */
    check(says(pkg_json, "\"id\":1,\"state\":\"unknown\"") && says(pkg_json, "\"id\":2,\"state\":\"done\"") && stays(path),
          "after one of the same content that ended unknown, the file is kept");
    start_with("none 0 0,installing 2 5", path, sizeof(path));
    sleep_ms(1000);
    check(says(pkg_json, "\"id\":3,\"state\":\"installing\"") && says(pkg_json, "\"stuck\":false") && !pkg_remove(3), "one going on stays on the list");
    sleep_ms(2000);
    check(says(pkg_json, "\"id\":3,\"state\":\"installing\"") && says(pkg_json, "\"stuck\":true"), "a long stage does not end it");
    check(pkg_remove(3) && !pkg_is_active() && stays(path), "but the user may take it off, and the file stays");
    pkg_stop();
    unsetenv("PS5DM_INSTALLER");
    unsetenv("PS5DM_STALE_MS");
    unlink(path);
    unlink(file);
}

static void leave_installing(const char *file, const char *path, int patch)
{
    FILE *f = fopen(file, "wb");
    if (!f) return;
    fprintf(f, "{\"installs\":[{\"id\":1,\"state\":\"installing\",\"path\":\"%s\",\"content_id\":\"UP0000-CUSA12345_00-TESTTESTTESTTEST\",\"patch\":%s,\"delete_after\":true}]}", path, patch ? "true" : "false");
    fclose(f);
}

static void test_pkg_init_with_an_installation_left_open_needs_to_see_it_go_on(void)
{
    /* arrange: the payload died after it wrote "installing" */
    char path[400], file[400];
    snprintf(path, sizeof(path), "%s/left.pkg", g_root);
    snprintf(file, sizeof(file), "%s/pkg.json", g_root);
    make_ps4(path, "Left Open", "gp");
    leave_installing(file, path, 0);
    setenv("PS5DM_STALE_MS", "1000", 1);
    setenv("PS5DM_INSTALLER", "completed 10 10", 1);
    /* act */
    pkg_init(g_root);
    for (int i = 0; i < 100 && pkg_is_active(); i++) sleep_ms(100);
    /* assert */
    check(says(pkg_json, "\"state\":\"unknown\"") && stays(path), "one that may never have been handed over is not called installed, nor deleted");
    pkg_stop();
    leave_installing(file, path, 0);
    setenv("PS5DM_INSTALLER", "installing 2 5,completed 5 5", 1);
    pkg_init(g_root);
    for (int i = 0; i < 100 && pkg_is_active(); i++) sleep_ms(100);
    check(says(pkg_json, "\"state\":\"done\"") && went(path), "one still going on is followed to its end");
    pkg_stop();
    make_ps4(path, "Left Open", "gp");
    leave_installing(file, path, 1);
    setenv("PS5DM_INSTALLER", "playable 10 10", 1);
    setenv("PS5DM_INSTALLER_PATCH", "installing 2 5,completed 5 5", 1);
    pkg_init(g_root);
    for (int i = 0; i < 100 && pkg_is_active(); i++) sleep_ms(100);
    check(says(pkg_json, "\"state\":\"done\"") && went(path), "and an update is still followed by its own record");
    pkg_stop();
    unsetenv("PS5DM_INSTALLER_PATCH");
    unsetenv("PS5DM_INSTALLER");
    unsetenv("PS5DM_STALE_MS");
    unlink(file);
}

static void test_exhistory_follows_the_files(void)
{
    /* arrange */
    char out[400], pkg[500], moved[400], arc[400];
    static char names[EXHIST_PKGS][EXHIST_NAME];
    snprintf(out, sizeof(out), "%s/out", g_root);
    snprintf(moved, sizeof(moved), "%s/moved", g_root);
    snprintf(pkg, sizeof(pkg), "%s/inner.pkg", out);
    snprintf(arc, sizeof(arc), "%s/game.rar", g_root);
    mkdir(out, 0777);
    make_ps4(pkg, "Inner", "gd");
    snprintf(names[0], EXHIST_NAME, "inner.pkg");
    snprintf(names[1], EXHIST_NAME, "not-there.pkg");
    exhist_init(g_root);
    /* act */
    exhist_t e = { arc, out, "done", "", "", names, 2 };
    exhist_add(&e);
    exhist_t bad = { arc, g_root, "failed", "damaged", "damaged: x", names, 0 };
    exhist_add(&bad);
    /* assert */
    check(says(exhist_json, "\"name\":\"game.rar\"") && says(exhist_json, "/out/inner.pkg\"]") && !says(exhist_json, "not-there"),
          "the packages still there are listed");
    check(says(exhist_json, "\"code\":\"damaged\""), "a failure says why");
    rename(out, moved);
    exhist_path_changed(out, moved);
    exhist_init(g_root);
    check(says(exhist_json, "/moved/inner.pkg") && !says(exhist_json, "/out"), "a move is followed, also after a restart");
    exhist_path_changed(moved, NULL);
    check(says(exhist_json, "\"state\":\"deleted\""), "a deletion too");
    check(exhist_remove(1) && !exhist_remove(1) && !says(exhist_json, "\"id\":1,"), "a record can be dropped");
    exhist_clear();
    exhist_init(g_root);
    check(!says(exhist_json, "\"id\""), "all can be dropped, also after a restart");
}

static void test_pkg_install_bigger_than_free_space_refused(void)
{
    /* arrange */
    char big[400], err[200] = "";
    snprintf(big, sizeof(big), "%s/big.pkg", g_root);
    make_ps4(big, "Too Big", "gd");
    int sparse = truncate(big, 8LL << 40) == 0;
    pkg_init(g_root);
    /* act */
    int queued = pkg_install(big, 0, err, sizeof(err));
    /* assert */
    check(sparse && !queued && strstr(err, "not enough space"), "a package larger than the free space is not queued");
    check(says(pkg_json, "\"free\":") && !says(pkg_json, "\"free\":-1"), "the free space is told to the page");
    pkg_stop();
    unlink(big);
}

static void test_pkg_check_tells_size_and_free_space(void)
{
    /* arrange */
    char path[400], err[200] = "";
    snprintf(path, sizeof(path), "%s/check.pkg", g_root);
    make_ps4(path, "Check Me", "gd");
    jb_t b;
    jb_init(&b);
    /* act */
    int ok = pkg_check(path, &b, err, sizeof(err));
    int not_pkg = pkg_check("/nowhere/x.pkg", &b, err, sizeof(err));
    /* assert */
    check(ok && strstr(b.buf, "\"name\":\"Check Me\"") && strstr(b.buf, "\"size\":") && strstr(b.buf, "\"free\":")
              && strstr(b.buf, "\"margin\":"), "the check tells the package and the free space");
    check(!not_pkg && err[0], "a path outside the drives is refused");
    jb_free(&b);
    unlink(path);
}

static void write_file(const char *path, const void *data, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(data, 1, n, f);
        fclose(f);
    }
}

static void test_pkg_icon_from_package_and_game_folder_shown(void)
{
    /* arrange: a PS5 package with its picture, a PS4 one without, and a folder with a game in it */
    char ps5[400], ps4[400], games[400], game[500], sys[600], file[700], plain[500];
    snprintf(ps5, sizeof(ps5), "%s/cover.pkg", g_root);
    snprintf(ps4, sizeof(ps4), "%s/plain.pkg", g_root);
    make_ps5(ps5);
    make_ps4(ps4, "No Cover", "gd");
    snprintf(games, sizeof(games), "%s/homebrew", g_root);
    snprintf(game, sizeof(game), "%s/My App", games);
    snprintf(sys, sizeof(sys), "%s/sce_sys", game);
    snprintf(plain, sizeof(plain), "%s/just a folder", games);
    mkdir(games, 0777);
    mkdir(game, 0777);
    mkdir(sys, 0777);
    mkdir(plain, 0777);
    const char *param = "{\"titleId\":\"LAPY20001\",\"contentVersion\":\"01.000.000\","
                        "\"localizedParameters\":{\"en-US\":{\"titleName\":\"Homebrew App\"}}}";
    snprintf(file, sizeof(file), "%s/param.json", sys);
    write_file(file, param, strlen(param));
    snprintf(file, sizeof(file), "%s/icon0.png", sys);
    write_file(file, k_png, sizeof(k_png));
    /* act */
    size_t n5 = 0, n4 = 0, nd = 0;
    unsigned char *i5 = pkg_icon(ps5, &n5), *i4 = pkg_icon(ps4, &n4), *id = pkg_icon(game, &nd), *out = pkg_icon("/etc", &nd);
    jb_t b;
    jb_init(&b);
    pkg_games_json(games, &b);
    char err[200] = "";
    jb_t c;
    jb_init(&c);
    int checked = pkg_check(ps5, &c, err, sizeof(err));
    /* assert */
    check(i5 && n5 == sizeof(k_png) && !memcmp(i5, k_png, sizeof(k_png)), "icon: the picture inside a package");
    check(!i4, "icon: a package without one has none");
    check(id != NULL, "icon: a game folder's sce_sys/icon0.png");
    check(!out, "icon: a folder outside the drives is refused");
    check(strstr(b.buf, "\"name\":\"Homebrew App\"") && strstr(b.buf, "\"title_id\":\"LAPY20001\"") && strstr(b.buf, "\"icon\":true") &&
              !strstr(b.buf, "just a folder"), "games: a folder with sce_sys is a game, a plain one is not");
    check(checked && strstr(c.buf, "\"icon\":true") && strstr(c.buf, "\"installed\":false"), "check: says the picture and whether the game is on the PS5");
    free(i5);
    free(i4);
    free(id);
    jb_free(&b);
    jb_free(&c);
    unlink(ps5);
    unlink(ps4);
}

/* What pkg_check says of the PS5 package at path, from the folder that holds the installed games */
static int check_says(const char *path, const char *text)
{
    char err[200] = "";
    jb_t b;
    jb_init(&b);
    int ok = pkg_check(path, &b, err, sizeof(err)) && strstr(b.buf, text) != NULL;
    jb_free(&b);
    return ok;
}

static void test_pkg_check_a_game_installed_from_a_pkg_is_installed(void)
{
    /* arrange: a PKG leaves an app.pkg in the game's folder, and what the game is in the menu's copy */
    char ps5[400], cwd[400];
    const char *param = "{\"titleId\":\"PPSA00001\",\"contentVersion\":\"01.001.000\"}";
    snprintf(ps5, sizeof(ps5), "%s/again.pkg", g_root);
    make_ps5(ps5);
    if (!getcwd(cwd, sizeof(cwd)) || chdir(g_root) != 0) return check(0, "check: the folder of the installed games");
    mkdir("ps5dm-titles", 0777);
    mkdir("ps5dm-appmeta", 0777);
    /* act and assert */
    int none = check_says(ps5, "\"installed\":false,\"installed_version\":\"\"");
    mkdir("ps5dm-titles/PPSA00001", 0777);
    int empty = check_says(ps5, "\"installed\":false");
    write_file("ps5dm-titles/PPSA00001/app.pkg", "x", 1);
    int bare = check_says(ps5, "\"installed\":true,\"installed_version\":\"\"");
    mkdir("ps5dm-appmeta/PPSA00001", 0777);
    write_file("ps5dm-appmeta/PPSA00001/param.json", param, strlen(param));
    int whole = check_says(ps5, "\"installed\":true,\"installed_version\":\"01.001.000\"");
    unlink("ps5dm-titles/PPSA00001/app.pkg");
    int left = check_says(ps5, "\"installed\":false,\"installed_version\":\"\"");
    rmdir("ps5dm-titles/PPSA00001");
    int gone = check_says(ps5, "\"installed\":false");
    check(none && empty, "check: without a folder, or with an empty one, the game is not installed");
    check(bare, "check: a game's app.pkg says it is installed");
    check(whole, "check: its version comes from the menu's copy");
    check(left && gone, "check: the menu's copy with an empty folder, or alone, is no installed game");
    if (chdir(cwd) != 0) check(0, "check: back to where the test started");
    unlink(ps5);
}

/* The installer refuses the PS5 package at path with this code, and the list says that error */
static int refused_as(const char *path, const char *code, const char *error)
{
    char err[200] = "", want[64];
    setenv("PS5DM_INSTALLER_REFUSES", code, 1);
    int ok = pkg_install(path, 1, err, sizeof(err));
    for (int i = 0; i < 200 && pkg_is_active(); i++) sleep_ms(50);
    unsetenv("PS5DM_INSTALLER_REFUSES");
    snprintf(want, sizeof(want), "\"error\":\"%s\"", error);
    ok = ok && says(pkg_json, "\"state\":\"failed\"") && says(pkg_json, want);
    jb_t b;
    jb_init(&b);
    pkg_json(&b);
    const char *id = strstr(b.buf, "\"id\":");
    if (id) pkg_remove(atoi(id + 5));
    jb_free(&b);
    return ok;
}

static void test_pkg_install_the_version_already_there_is_told_as_such(void)
{
    /* arrange: the version of the package is the one installed */
    char ps5[400], cwd[400], file[400];
    const char *same = "{\"titleId\":\"PPSA00001\",\"contentVersion\":\"01.002.000\"}", *older = "{\"titleId\":\"PPSA00001\",\"contentVersion\":\"01.001.000\"}";
    snprintf(ps5, sizeof(ps5), "%s/same.pkg", g_root);
    snprintf(file, sizeof(file), "%s/pkg.json", g_root);
    make_ps5(ps5);
    unlink(file);
    if (!getcwd(cwd, sizeof(cwd)) || chdir(g_root) != 0) return check(0, "same version: the folder of the installed games");
    mkdir("ps5dm-titles", 0777);
    mkdir("ps5dm-titles/PPSA00001", 0777);
    write_file("ps5dm-titles/PPSA00001/app.pkg", "x", 1);
    mkdir("ps5dm-appmeta", 0777);
    mkdir("ps5dm-appmeta/PPSA00001", 0777);
    write_file("ps5dm-appmeta/PPSA00001/param.json", same, strlen(same));
    pkg_init(g_root);
    /* act and assert */
    check(refused_as(ps5, "80b21605", "same"), "same version: said to be installed already");
    check(stays(ps5), "same version: its file is kept");
    check(refused_as(ps5, "80b2116f", "refused") && refused_as(ps5, "80b21104", "space") && refused_as(ps5, "80b21401", "installer"),
          "same version: other refusals are told as before");
    write_file("ps5dm-appmeta/PPSA00001/param.json", older, strlen(older));
    check(refused_as(ps5, "80b21605", "refused"), "another version: not said to be the same");
    pkg_stop();
    unlink("ps5dm-titles/PPSA00001/app.pkg");
    if (chdir(cwd) != 0) check(0, "same version: back to where the test started");
    unlink(ps5);
}

/* Waits until the page is told text, for up to ms */
static int comes(const char *text, int ms)
{
    for (int i = 0; i < ms / 20 && !says(pkg_json, text); i++) sleep_ms(20);
    return says(pkg_json, text);
}

static void test_pkg_auto_install_waits_a_little_then_installs(void)
{
    /* arrange */
    char game[400], update[400], other[400], junk[400], zip[400], file[400], err[200] = "";
    snprintf(game, sizeof(game), "%s/auto-game.pkg", g_root);
    snprintf(update, sizeof(update), "%s/auto-update.pkg", g_root);
    snprintf(other, sizeof(other), "%s/auto-other.pkg", g_root);
    snprintf(junk, sizeof(junk), "%s/auto-junk.pkg", g_root);
    snprintf(zip, sizeof(zip), "%s/auto.zip", g_root);
    snprintf(file, sizeof(file), "%s/pkg.json", g_root);
    make_ps4(game, "Auto Game", "gd");
    make_ps4(update, "Auto Game", "gp");
    make_ps4(other, "Auto Other", "gd");
    write_file(junk, "not a package", 13);
    write_file(zip, "PK", 2);
    unlink(file);
    setenv("PS5DM_HOLD_MS", "2000", 1);
    pkg_init(g_root);
    /* act and assert: it can be taken off before it starts */
    pkg_auto_install(other, 0);
    check(says(pkg_json, "\"state\":\"waiting\"") && says(pkg_json, "\"starts_in\":2") && pkg_is_active() && pkg_busy_path(other),
          "auto-install: it waits a little, and says for how long");
    sleep_ms(900);
    check(says(pkg_json, "\"state\":\"waiting\"") && pkg_remove(1) && !pkg_is_active(), "auto-install: taken off in the meantime, it does not start");
    /* the update ended first, and its game while the update waited */
    pkg_auto_install(update, 0);
    sleep_ms(900);
    pkg_auto_install(game, 1);
    pkg_auto_install(game, 1);
    check(says(pkg_json, "\"delete_after\":true") && says(pkg_json, "\"delete_after\":false"), "auto-install: the file goes after it only when that is set");
    int game_first = 0;
    for (int i = 0; i < 400 && pkg_is_active(); i++) {
        sleep_ms(50);
        game_first |= says(pkg_json, "\"id\":2,\"state\":\"done\"") && says(pkg_json, "\"id\":1,\"state\":\"waiting\"");
    }
    check(game_first && says(pkg_json, "\"id\":1,\"state\":\"done\"") && !says(pkg_json, "\"id\":3"), "auto-install: a game goes before its update, and once");
    /* nobody is there to be told: the list and a notification say it */
    pkg_auto_install(zip, 0);
    check(!says(pkg_json, "\"id\":3"), "auto-install: what is not a package is left alone");
    pkg_auto_install(junk, 0);
    check(says(pkg_json, "\"id\":3,\"state\":\"failed\"") && says(pkg_json, "\"error\":\"bad\"") && stays(junk), "auto-install: a broken package goes on the list as failed");
    check(truncate(other, 8LL << 40) == 0, "auto-install: a package bigger than the drive");
    pkg_auto_install(other, 1);
    check(comes("\"id\":4,\"state\":\"failed\"", 5000) && says(pkg_json, "\"error\":\"space\"") && stays(other), "auto-install: one that does not fit too");
    /* asked for by hand while it waits: it starts at once */
    unlink(other);
    make_ps4(other, "Auto Other", "gd");
    setenv("PS5DM_HOLD_MS", "60000", 1);
    pkg_auto_install(other, 0);
    check(pkg_install(other, 1, err, sizeof(err)) && comes("\"id\":5,\"state\":\"installing\"", 3000) && says(pkg_json, "\"delete_after\":true"),
          "auto-install: asked for by hand too, it starts at once");
    for (int i = 0; i < 200 && pkg_is_active(); i++) sleep_ms(50);
    /* a restart in the middle of the wait does not lose it */
    make_ps4(other, "Auto Other", "gd");
    pkg_auto_install(other, 0);
    pkg_stop();
    pkg_init(g_root);
    check(comes("\"id\":6,\"state\":\"done\"", 15000), "auto-install: one that waited goes on after a restart");
    pkg_stop();
    unsetenv("PS5DM_HOLD_MS");
    unlink(game);
    unlink(update);
    unlink(other);
    unlink(junk);
    unlink(zip);
    unlink(file);
}

static volatile int g_dl_running, g_dl_asked;

static int dl_runs(void)
{
    g_dl_asked++;
    return g_dl_running;
}

/* A download that starts once the search has begun */
static int dl_starts_in_the_middle(void)
{
    if (++g_dl_asked == 4) g_dl_running = 1;
    return g_dl_running;
}

static void test_pkg_scan_during_a_download_waits_for_its_end(void)
{
    /* arrange */
    char game[400];
    snprintf(game, sizeof(game), "%s/later.pkg", g_root);
    make_ps4(game, "Found Later", "gd");
    g_dl_running = 1;
    pkg_set_downloading(dl_runs);
    pkg_init(g_root);
    /* act */
    pkg_scan();
    sleep_ms(1000);
    check(says(pkg_json, "\"scanning\":true,\"scan_waits\":true") && !says(pkg_json, "later.pkg"), "the search waits while a download runs");
    g_dl_running = 0;
    sleep_ms(1000);
    g_dl_running = 1;
    sleep_ms(2800);
    check(says(pkg_json, "\"scan_waits\":true"), "and for the next one in line");
    g_dl_running = 0;
    for (int i = 0; i < 300 && says(pkg_json, "\"scanning\":true"); i++) sleep_ms(20);
    /* assert */
    check(says(pkg_json, "later.pkg") && says(pkg_json, "\"scan_waits\":false"), "then it finds the packages by itself");

    /* act: a download starts in the middle */
    g_dl_asked = 0;
    pkg_set_downloading(dl_starts_in_the_middle);
    pkg_scan();
    sleep_ms(1000);
    check(says(pkg_json, "\"scan_waits\":true"), "a download that starts stops the search");
    g_dl_running = 0;
    for (int i = 0; i < 300 && says(pkg_json, "\"scanning\":true"); i++) sleep_ms(20);
    char *s = NULL;
    jb_t b;
    jb_init(&b);
    pkg_json(&b);
    s = strstr(b.buf, "later.pkg");
    check(s && !strstr(s + 1, "later.pkg"), "which begins again and lists each package once");
    jb_free(&b);

    /* act: shut down while it waits */
    g_dl_running = 1;
    pkg_scan();
    sleep_ms(300);
    long long t = now_ms();
    pkg_stop();
    check(now_ms() - t < 2000, "a search that waits does not hold the shutdown");
    pkg_set_downloading(NULL);
    unlink(game);
}

int main(void)
{
    char tmpl[] = "/tmp/ps5dm-pkg-XXXXXX", cmd[300];
    if (!mkdtemp(tmpl)) return 1;
    snprintf(g_root, sizeof(g_root), "%s", tmpl);
    const char *roots[] = { g_root };
    fs_set_roots(roots, 1);
    test_pkg_read_tells_games_updates_and_dlc();
    test_pkg_install_game_goes_before_its_update();
    test_pkg_install_over_an_installed_game_waits_for_its_own_end();
    test_pkg_install_of_an_update_follows_its_own_record();
    test_pkg_with_the_same_answer_for_long_waits_for_the_user();
    test_pkg_init_with_an_installation_left_open_needs_to_see_it_go_on();
    test_pkg_install_bigger_than_free_space_refused();
    test_pkg_check_tells_size_and_free_space();
    test_pkg_icon_from_package_and_game_folder_shown();
    test_pkg_check_a_game_installed_from_a_pkg_is_installed();
    test_pkg_install_the_version_already_there_is_told_as_such();
    test_pkg_auto_install_waits_a_little_then_installs();
    test_pkg_scan_during_a_download_waits_for_its_end();
    test_exhistory_follows_the_files();
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_root);
    int r = system(cmd);
    printf("test_pkg: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures != 0 || r != 0;
}
