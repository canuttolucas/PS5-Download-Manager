#include "console.h"
#include "fs.h"
#include "log.h"
#include "pkg.h"
#include "settings.h"
#include "util.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef __PROSPERO__
#include <dlfcn.h>
#include <ps5/kernel.h>
#endif

#define TITLES_MAX   400
#define TICK_MS      250
#define READ_MS      3000      /* between two readings */
#define TITLES_MS    30000     /* between two looks at the installed games */
#define ASKED_MS     10000     /* nobody asked for this long: nothing is read */
#define ANSWER_MS    1000      /* the page gets its answer before the console goes to rest or off */
#define OBEY_MS      60000     /* still running this long after a power request: the PS5 ignored it (it took 25 s to go to rest, 27 Dec) */
#define SLEPT_MS     5000      /* a gap this long between two ticks means the console slept */
#define SETTLE_MS    10000     /* an app may take this long to open or close */
#define PIN_TRIES    5
#define PIN_WAIT_MS  60000

#define TEMP_MAX_C   150
#define FAN_FULL     1024      /* the fan's duty is a 10-bit number */
#define RAILS        8         /* the power block: 8 rails of {mW, mV, mA} */
#define RAIL_MAX_MW  400000u
#define TOTAL_MAX_MW 500000u

typedef struct {
    int cpu, soc, fan, watts;    /* -1 when the console does not say */
    int app;                     /* the open game's app id, or -1 */
    int unknown;                 /* 1 when something is open and the console does not say what */
    char title_id[16];           /* "" when no game is open, or unknown */
} reading_t;

enum { A_NONE, A_QUEUED, A_RUNNING, A_DONE, A_FAILED, A_IGNORED, A_COUNT };
static const char *const k_state[A_COUNT] = { "", "queued", "running", "done", "failed", "ignored" };
static const char *const k_what[] = { "open", "close", "rest", "off" };

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_thread;
static volatile int g_running;
static int (*g_busy)(void);
static long long g_asked;        /* when the page last asked */
static reading_t g_now = { -1, -1, -1, -1, -1, 0, "" };
static int g_read;               /* 1 once the console was read */
static pkg_info_t g_titles[TITLES_MAX];
static int g_ntitles, g_listed;
static struct {
    int id, state;
    console_act_t what;
    char title_id[16];
    unsigned code;
} g_act;
static int g_wrong;
static long long g_wait_until;

/* ---------- the console's own functions ---------- */

#ifdef __PROSPERO__

typedef struct {
    uint32_t size, user, options;
    uint64_t crash_report;
    uint32_t check;
} launch_ctx_t;

static struct {
    int (*cpu)(int *), (*soc)(int, int *), (*fan)(uint16_t *, uint64_t *), (*power)(void *);
    int (*big_app)(void), (*title_of)(int, char *);
    int (*launch)(const char *, char **, launch_ctx_t *), (*kill)(int, int, int, int);
    int (*rest)(void), (*off)(void);
} g_sce;

/* Looked up at run time: a function missing on a firmware costs that line of the tab, not the payload */
static void *symbol(const char *lib, const char *name)
{
    uint32_t handle;
    void *p = dlsym(RTLD_DEFAULT, name);
    if (!p && kernel_dynlib_handle(-1, lib, &handle) == 0) p = (void *)kernel_dynlib_dlsym(-1, handle, name);
    if (!p) log_line("console: %s is missing on this firmware", name);
    return p;
}

static void *kernel_symbol(const char *name)
{
    void *p = dlsym(RTLD_DEFAULT, name);
    return p ? p : symbol("libkernel_sys.sprx", name);
}

static void find_functions(void)
{
    static const char lib[] = "libSceSystemService.sprx";
    g_sce.cpu = (int (*)(int *))kernel_symbol("sceKernelGetCpuTemperature");
    g_sce.soc = (int (*)(int, int *))kernel_symbol("sceKernelGetSocSensorTemperature");
    g_sce.fan = (int (*)(uint16_t *, uint64_t *))kernel_symbol("sceKernelGetCurrentFanDuty");
    g_sce.power = (int (*)(void *))kernel_symbol("sceKernelGetSocPowerConsumption");
    g_sce.big_app = (int (*)(void))symbol(lib, "sceSystemServiceGetAppIdOfRunningBigApp");
    g_sce.title_of = (int (*)(int, char *))symbol(lib, "sceSystemServiceGetAppTitleId");
    g_sce.launch = (int (*)(const char *, char **, launch_ctx_t *))symbol(lib, "sceSystemServiceLaunchApp");
    g_sce.kill = (int (*)(int, int, int, int))symbol(lib, "sceSystemServiceKillApp");
    g_sce.rest = (int (*)(void))symbol(lib, "sceSystemStateMgrEnterStandby");
    g_sce.off = (int (*)(void))symbol(lib, "sceSystemStateMgrTurnOff");
}

static int celsius(int rc, int v)
{
    return rc == 0 && v > 0 && v <= TEMP_MAX_C ? v : -1;
}

/* Watts of the chip and its memory, or -1. The function fills 112 bytes whatever it is given: the block is
 * larger, so that a firmware that writes more still lands inside it. */
static int watts(int *rc)
{
    static _Alignas(16) uint32_t block[128];
    uint64_t sum = 0;
    memset(block, 0, sizeof(block));
    *rc = g_sce.power ? g_sce.power(block) : -1;
    if (*rc != 0) return -1;
    for (int r = 0; r < RAILS; r++) {
        if (block[r * 3] > RAIL_MAX_MW) return -1;
        sum += block[r * 3];
    }
    return sum > 0 && sum <= TOTAL_MAX_MW ? (int)((sum + 500) / 1000) : -1;
}

static void read_app(reading_t *r)
{
    static char title[64];
    r->app = g_sce.big_app ? g_sce.big_app() : -1;
    r->title_id[0] = 0;
    r->unknown = 0;
    if (r->app <= 0) return;
    memset(title, 0, sizeof(title));
    int rc = g_sce.title_of ? g_sce.title_of(r->app, title) : -1;
    if (rc == 0 && pkg_title_ok(title)) snprintf(r->title_id, sizeof(r->title_id), "%.9s", title);
    /* The menu's own apps (NPXS) also count as big ones: they are neither shown nor closed */
    else r->unknown = rc != 0 || strncmp(title, "NPXS", 4) != 0;
}

static void read_console(reading_t *r)
{
    static int said;
    int cpu = 0, soc = 0, a = g_sce.cpu ? g_sce.cpu(&cpu) : -1, b = g_sce.soc ? g_sce.soc(0, &soc) : -1, d;
    uint16_t duty = 0xffff;
    uint64_t chassis[8] = { 0 };
    int c = g_sce.fan ? g_sce.fan(&duty, chassis) : -1;
    r->cpu = celsius(a, cpu);
    r->soc = celsius(b, soc);
    r->fan = c == 0 && duty <= FAN_FULL ? (duty * 100 + FAN_FULL / 2) / FAN_FULL : -1;
    r->watts = watts(&d);
    read_app(r);
    if (!said) {
        said = 1;
        log_line("console: first reading: CPU %d C (0x%08x), SoC %d C (0x%08x), fan duty %u (0x%08x), power %d W (0x%08x), app 0x%08x %s", cpu,
                 (unsigned)a, soc, (unsigned)b, (unsigned)duty, (unsigned)c, r->watts, (unsigned)d, (unsigned)r->app, r->title_id);
    }
}

static int launch_title(const char *title_id)
{
    static launch_ctx_t ctx;     /* static: the system may read it after the call returned */
    static char id[16];
    static char *argv[2];
    void *lib = dlopen("libSceUserService.sprx", RTLD_NOW | RTLD_LOCAL);
    int (*init)(void *) = lib ? (int (*)(void *))dlsym(lib, "sceUserServiceInitialize") : NULL;
    int (*term)(void) = lib ? (int (*)(void))dlsym(lib, "sceUserServiceTerminate") : NULL;
    int (*user)(uint32_t *) = lib ? (int (*)(uint32_t *))dlsym(lib, "sceUserServiceGetForegroundUser") : NULL;
    int a = init ? init(NULL) : -1, rc = -1;
    memset(&ctx, 0, sizeof(ctx));
    snprintf(id, sizeof(id), "%s", title_id);
    int b = user ? user(&ctx.user) : -1;
    if (b == 0 && g_sce.launch) rc = g_sce.launch(id, argv, &ctx);
    if (a == 0 && term) term();
    log_line("console: open %s: user service 0x%08x, user 0x%08x, launch 0x%08x", title_id, (unsigned)a, (unsigned)b, (unsigned)rc);
    return rc;
}

static int close_app(int app)
{
    int rc = g_sce.kill ? g_sce.kill(app, -1, 0, 0) : -1;
    log_line("console: close app 0x%08x: 0x%08x", (unsigned)app, (unsigned)rc);
    return rc;
}

/* The calls the PS5's own menu ends with. What they return is no proof: sceSystemServiceRequestReboot returned
 * 0 and nothing happened (PS5 14.23, 26 Dec), so the thread watches whether the console goes. */
static int power(console_act_t what)
{
    int (*fn)(void) = what == CONSOLE_REST ? g_sce.rest : g_sce.off;
    int rc = fn ? fn() : -1;
    log_line("console: %s: 0x%08x", k_what[what], (unsigned)rc);
    return rc;
}

static int can(console_act_t what)
{
    return what == CONSOLE_OPEN ? g_sce.launch != NULL && g_sce.big_app != NULL && g_sce.title_of != NULL : what == CONSOLE_CLOSE ? g_sce.kill != NULL && g_sce.title_of != NULL
         : what == CONSOLE_REST ? g_sce.rest != NULL : g_sce.off != NULL;
}

#else

/* On the PC: a stand-in console, so that the page and the tests go through the same paths */
static char g_pc_open[16];

static void find_functions(void) {}

static void read_app(reading_t *r)
{
    /* XXXX00001 stands for an app the console does not name */
    r->app = g_pc_open[0] ? 1 : -1;
    r->unknown = !strncmp(g_pc_open, "XXXX", 4);
    snprintf(r->title_id, sizeof(r->title_id), "%s", r->unknown ? "" : g_pc_open);
}

static void read_console(reading_t *r)
{
    r->cpu = 58;
    r->soc = 61;
    r->fan = 27;
    r->watts = -1;
    read_app(r);
}

static int launch_title(const char *title_id)
{
    snprintf(g_pc_open, sizeof(g_pc_open), "%s", title_id);
    return 1;
}

static int close_app(int app)
{
    (void)app;
    g_pc_open[0] = 0;
    return 0;
}

static int power(console_act_t what)
{
    (void)what;
    return -1;
}

static int can(console_act_t what)
{
    (void)what;
    return 1;
}

#endif

/* ---------- the thread ---------- */

static int by_name(const void *a, const void *b)
{
    const pkg_info_t *x = a, *y = b;
    int c = strcasecmp(x->name[0] ? x->name : x->title_id, y->name[0] ? y->name : y->title_id);
    return c ? c : strcmp(x->title_id, y->title_id);
}

static void list_titles(void)
{
    static pkg_info_t found[TITLES_MAX];   /* read without the lock: the drives may be slow */
    int n = pkg_titles(found, TITLES_MAX);
    qsort(found, (size_t)n, sizeof(found[0]), by_name);
    pthread_mutex_lock(&g_lock);
    if (!g_listed || n != g_ntitles) log_line("console: %d installed game(s) and app(s)", n);
    memcpy(g_titles, found, (size_t)n * sizeof(found[0]));
    g_ntitles = n;
    g_listed = 1;
    pthread_mutex_unlock(&g_lock);
}

static void take_reading(void)
{
    reading_t r;
    read_console(&r);
    pthread_mutex_lock(&g_lock);
    g_now = r;
    g_read = 1;
    pthread_mutex_unlock(&g_lock);
}

/* Waits up to ms for the open game to be title_id ("" for none). Returns 1 when it is. */
static int settles(const char *title_id, int ms)
{
    reading_t r;
    for (int left = ms; g_running; left -= TICK_MS) {
        read_app(&r);
        if (!strcmp(r.title_id, title_id) && !r.unknown) return 1;
        if (left <= 0) break;
        sleep_ms(TICK_MS);
    }
    return 0;
}

static int do_power(console_act_t what, unsigned *code)
{
    sleep_ms(ANSWER_MS);
    /* Work may have started since the page asked: resting in the middle of a download can hang the PS5 */
    if (!g_running || (g_busy && g_busy())) {
        log_line("console: %s dropped: work started meanwhile", k_what[what]);
        return A_FAILED;
    }
    int rc = power(what);
    *code = (unsigned)rc;
    if (rc < 0) return A_FAILED;
    long long last = now_ms(), until = last + OBEY_MS;
    while (g_running) {
        sleep_ms(TICK_MS);
        long long now = now_ms();
        if (now - last > SLEPT_MS) return A_DONE;
        if (now > until) {
            log_line("console: the PS5 took the request (0x%08x) and did not go", (unsigned)rc);
            return A_IGNORED;
        }
        last = now;
    }
    return A_DONE;
}

static void carry_out(console_act_t what, const char *title_id)
{
    unsigned code = 0;
    int state = A_FAILED, rc;
    reading_t r;
    if (what == CONSOLE_OPEN) {
        read_app(&r);
        /* Opening a game over another one could close the other, with its progress */
        if (r.title_id[0] || r.unknown) {
            log_line("console: %s is open by now, %s not opened", r.unknown ? "something unnamed" : r.title_id, title_id);
        } else {
            rc = launch_title(title_id);
            code = (unsigned)rc;
            /* What it returns when it works is the new app's id */
            if (rc >= 0) state = settles(title_id, SETTLE_MS) ? A_DONE : A_IGNORED;
        }
    } else if (what == CONSOLE_CLOSE) {
        read_app(&r);
        /* Read again: only the game the user saw is closed, never one opened since */
        if (r.app > 0 && !strcmp(r.title_id, title_id)) {
            rc = close_app(r.app);
            code = (unsigned)rc;
            if (rc >= 0) state = settles("", SETTLE_MS) ? A_DONE : A_IGNORED;
        } else {
            log_line("console: %s is not open any more, nothing closed", title_id);
        }
    } else {
        state = do_power(what, &code);
    }
    pthread_mutex_lock(&g_lock);
    g_act.state = state;
    g_act.code = code;
    pthread_mutex_unlock(&g_lock);
    log_line("console: %s %s: %s", k_what[what], title_id, k_state[state]);
}

static void *worker(void *arg)
{
    long long read = 0, listed = 0;
    (void)arg;
    find_functions();
    while (g_running) {
        char title_id[16];
        console_act_t what;
        pthread_mutex_lock(&g_lock);
        long long now = now_ms();
        int go = g_act.state == A_QUEUED, wanted = g_asked && now - g_asked < ASKED_MS;
        if (go) g_act.state = A_RUNNING;
        what = g_act.what;
        memcpy(title_id, g_act.title_id, sizeof(title_id));
        pthread_mutex_unlock(&g_lock);
        if (go) {
            carry_out(what, title_id);
            read = 0;
        }
        if (wanted && (!read || now - read >= READ_MS)) {
            take_reading();
            read = now_ms();
        }
        if (wanted && (!listed || now - listed >= TITLES_MS)) {
            list_titles();
            listed = now_ms();
        }
        sleep_ms(TICK_MS);
    }
    return NULL;
}

int console_init(int (*busy)(void))
{
    g_busy = busy;
    g_running = 1;
    if (!thread_start(&g_thread, worker, NULL, "console")) g_running = 0;
    return g_running;
}

void console_stop(void)
{
    if (!g_running) return;
    g_running = 0;
    pthread_join(g_thread, NULL);
}

/* ---------- the PIN ---------- */

static int pin_ok(const char *pin)
{
    size_t n = strlen(pin);
    return n >= CONSOLE_PIN_MIN && n <= CONSOLE_PIN_MAX && strspn(pin, "0123456789") == n;
}

/* Under the lock. A wait, and not a sleep: the page's server answers one request at a time. */
static int pin_check_locked(const char *pin, char *err, size_t errn)
{
    char saved[CONSOLE_PIN_MAX + 1];
    long long now = now_ms();
    if (!settings_console_pin(saved, sizeof(saved))) {
        snprintf(err, errn, "set a PIN first");
        return 0;
    }
    if (now < g_wait_until) {
        snprintf(err, errn, "too many wrong PINs: wait %d s", (int)((g_wait_until - now + 999) / 1000));
        return 0;
    }
    if (!strcmp(pin, saved)) {
        g_wrong = 0;
        return 1;
    }
    if (++g_wrong >= PIN_TRIES) {
        g_wrong = 0;
        g_wait_until = now + PIN_WAIT_MS;
        log_line("console: %d wrong PINs, waiting %d s", PIN_TRIES, PIN_WAIT_MS / 1000);
    }
    snprintf(err, errn, "wrong PIN");
    return 0;
}

int console_set_pin(const char *old, const char *pin, int on_console, char *err, size_t errn)
{
    char saved[CONSOLE_PIN_MAX + 1];
    if (!pin_ok(pin)) {
        snprintf(err, errn, "the PIN needs %d to %d digits", CONSOLE_PIN_MIN, CONSOLE_PIN_MAX);
        return 0;
    }
    pthread_mutex_lock(&g_lock);
    int ok = on_console || !settings_console_pin(saved, sizeof(saved)) || pin_check_locked(old, err, errn);
    if (ok) {
        settings_set_console_pin(pin);
        g_wrong = 0;
        g_wait_until = 0;
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

/* ---------- what the page asks ---------- */

static const pkg_info_t *title_locked(const char *title_id)
{
    for (int i = 0; i < g_ntitles; i++)
        if (!strcmp(g_titles[i].title_id, title_id)) return &g_titles[i];
    return NULL;
}

int console_ask(console_act_t what, const char *title_id, const char *pin, char *err, size_t errn)
{
    int ok = 0, busy = (what == CONSOLE_REST || what == CONSOLE_OFF) && g_busy && g_busy();
    pthread_mutex_lock(&g_lock);
    if (!pin_check_locked(pin, err, errn)) {
        /* err says why */
    } else if (g_act.state == A_QUEUED || g_act.state == A_RUNNING) {
        snprintf(err, errn, "the PS5 is still carrying out the last request");
    } else if (!can(what)) {
        snprintf(err, errn, "this firmware does not offer it");
    } else if (busy) {
        snprintf(err, errn, "wait for the downloads, file operations and installations to finish");
    } else if (what == CONSOLE_OPEN && !title_locked(title_id)) {
        snprintf(err, errn, "this game is not installed");
    } else if (what == CONSOLE_OPEN && g_now.title_id[0]) {
        snprintf(err, errn, "another game is open: close it first");
    } else if (what == CONSOLE_OPEN && (g_now.unknown || !g_read)) {
        snprintf(err, errn, "the PS5 does not say which game is open");
    } else if (what == CONSOLE_CLOSE && (!g_now.title_id[0] || strcmp(g_now.title_id, title_id) != 0)) {
        snprintf(err, errn, "this game is not open any more");
    } else {
        ok = 1;
        g_act.id++;
        g_act.state = A_QUEUED;
        g_act.what = what;
        g_act.code = 0;
        snprintf(g_act.title_id, sizeof(g_act.title_id), "%s", what == CONSOLE_OPEN || what == CONSOLE_CLOSE ? title_id : "");
    }
    pthread_mutex_unlock(&g_lock);
    log_line("console: %s %s asked: %s", k_what[what], ok ? title_id : "", ok ? "in line" : err);
    return ok;
}

static void number(jb_t *b, const char *key, int v)
{
    if (v < 0) jb_printf(b, "\"%s\":null,", key);
    else jb_printf(b, "\"%s\":%d,", key, v);
}

static void title_json(jb_t *b, const char *title_id, const pkg_info_t *i)
{
    jb_printf(b, "{\"title_id\":");
    jb_str(b, title_id);
    jb_printf(b, ",\"name\":");
    jb_str(b, i && i->name[0] ? i->name : title_id);
    jb_printf(b, ",\"version\":");
    jb_str(b, i ? i->version : "");
    jb_printf(b, ",\"icon\":%s}", i && i->icon ? "true" : "false");
}

void console_json(jb_t *b)
{
    char pin[CONSOLE_PIN_MAX + 1];
    long long total = 0, free_b = fs_space("/user", &total);
    int busy = g_busy && g_busy();
    if (free_b < 0) free_b = fs_space("/data", &total);
    pthread_mutex_lock(&g_lock);
    g_asked = now_ms();
    jb_printf(b, "{\"read\":%s,\"pin\":%s,\"busy\":%s,", g_read ? "true" : "false", settings_console_pin(pin, sizeof(pin)) ? "true" : "false",
              busy ? "true" : "false");
    number(b, "cpu", g_now.cpu);
    number(b, "soc", g_now.soc);
    number(b, "fan", g_now.fan);
    number(b, "watts", g_now.watts);
    jb_printf(b, "\"free\":%lld,\"total\":%lld,\"open\":", free_b, total);
    if (g_now.title_id[0]) title_json(b, g_now.title_id, title_locked(g_now.title_id));
    else jb_printf(b, "null");
    jb_printf(b, ",\"unknown\":%s", g_now.unknown ? "true" : "false");
    jb_printf(b, ",\"action\":{\"id\":%d,\"what\":\"%s\",\"state\":\"%s\",\"code\":\"0x%08x\",\"title\":", g_act.id, g_act.state ? k_what[g_act.what] : "",
              k_state[g_act.state], g_act.code);
    const pkg_info_t *i = title_locked(g_act.title_id);
    jb_str(b, i && i->name[0] ? i->name : g_act.title_id);
    jb_printf(b, "},\"listed\":%s,\"games\":[", g_listed ? "true" : "false");
    for (int k = 0; k < g_ntitles; k++) {
        if (k) jb_printf(b, ",");
        title_json(b, g_titles[k].title_id, &g_titles[k]);
    }
    jb_printf(b, "]}");
    pthread_mutex_unlock(&g_lock);
}
