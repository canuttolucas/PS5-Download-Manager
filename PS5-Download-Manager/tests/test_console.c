/* The Console tab: the PIN, what is refused, and the games it lists, over a stand-in console */
#include "console.h"
#include "fs.h"
#include "json.h"
#include "log.h"
#include "settings.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_checks, g_failures, g_working;
static char g_root[256];

static void check(int ok, const char *what)
{
    g_checks++;
    if (!ok) {
        g_failures++;
        printf("FAIL: %s\n", what);
    }
}

static int working(void)
{
    return g_working;
}

static int says(const char *text)
{
    jb_t b;
    jb_init(&b);
    console_json(&b);
    int found = strstr(b.buf, text) != NULL;
    jb_free(&b);
    return found;
}

/* Waits up to 5 s for the tab to say it */
static int comes_to_say(const char *text)
{
    for (int i = 0; i < 100; i++) {
        if (says(text)) return 1;
        sleep_ms(50);
    }
    return 0;
}

static void put(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fputs(text, f);
    fclose(f);
}

static void make_title(const char *id, const char *name)
{
    char path[256], text[256];
    snprintf(path, sizeof(path), "ps5dm-titles/%s", id);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "ps5dm-titles/%s/sce_sys", id);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "ps5dm-titles/%s/sce_sys/param.json", id);
    snprintf(text, sizeof(text), "{\"titleId\":\"%s\",\"contentVersion\":\"01.000.000\",\"localizedParameters\":{\"en-US\":{\"titleName\":\"%s\"}}}", id, name);
    if (name[0]) put(path, text);
}

static void test_console_ask_without_a_pin_is_refused(void)
{
    /* arrange */
    char err[192] = "";
    /* act */
    int asked = console_ask(CONSOLE_REST, "", "", err, sizeof(err));
    /* assert */
    check(!asked && !strcmp(err, "set a PIN first"), "no PIN yet: nothing can be asked, not even with an empty one");
}

static void test_console_set_pin_checks_form_and_the_old_one(void)
{
    /* arrange */
    char err[192];
    /* act */
    int shorty = console_set_pin("", "123", 0, err, sizeof(err)), letters = console_set_pin("", "12a4", 0, err, sizeof(err));
    int longy = console_set_pin("", "123456789", 0, err, sizeof(err)), first = console_set_pin("", "1234", 0, err, sizeof(err));
    int stranger = console_set_pin("9999", "5555", 0, err, sizeof(err)), changed = console_set_pin("1234", "4321", 0, err, sizeof(err));
    int forgotten = console_set_pin("", "2468", 1, err, sizeof(err));
    settings_init(g_root);
    char saved[32];
    settings_console_pin(saved, sizeof(saved));
    jb_t b;
    jb_init(&b);
    settings_json(&b);
    /* assert */
    check(!shorty && !letters && !longy && first, "a PIN is 4 to 8 digits");
    check(!stranger && changed, "changing it needs the old one");
    check(forgotten && !strcmp(saved, "2468"), "on the PS5 itself a forgotten PIN is replaced, and it survives a restart");
    check(!strstr(b.buf, "2468") && !says("2468"), "the PIN is never sent to the page");
    jb_free(&b);
}

static void test_console_lists_installed_games_by_name(void)
{
    /* arrange, act */
    int listed = comes_to_say("\"listed\":true");
    jb_t b;
    jb_init(&b);
    console_json(&b);
    const char *kart = strstr(b.buf, "\"Kart\""), *zebra = strstr(b.buf, "\"zebra\""), *bare = strstr(b.buf, "\"name\":\"CUSA00003\"");
    /* assert */
    check(listed && kart && zebra && kart < zebra, "games come by name, whatever the case");
    check(bare != NULL, "a game that says nothing about itself goes by its title ID");
    check(!strstr(b.buf, "NPXS") && !strstr(b.buf, "PSDM00001") && !strstr(b.buf, "readme"), "system parts and our own tile are not games");
    jb_free(&b);
}

static void test_console_ask_opens_and_closes_only_what_the_page_showed(void)
{
    /* arrange */
    char e1[192], e2[192], e3[192], e4[192];
    /* act */
    int unknown = console_ask(CONSOLE_OPEN, "PPSA77777", "2468", e1, sizeof(e1)), path = console_ask(CONSOLE_OPEN, "../../etc", "2468", e1, sizeof(e1));
    int none = console_ask(CONSOLE_CLOSE, "", "2468", e2, sizeof(e2));
    int opened = console_ask(CONSOLE_OPEN, "PPSA00001", "2468", e3, sizeof(e3)) && comes_to_say("\"what\":\"open\",\"state\":\"done\"") &&
                 comes_to_say("\"open\":{\"title_id\":\"PPSA00001\"");
    int second = console_ask(CONSOLE_OPEN, "CUSA00002", "2468", e3, sizeof(e3)), other = console_ask(CONSOLE_CLOSE, "CUSA00002", "2468", e4, sizeof(e4));
    int still = says("\"open\":{\"title_id\":\"PPSA00001\"");
    int closed = console_ask(CONSOLE_CLOSE, "PPSA00001", "2468", e4, sizeof(e4)) && comes_to_say("\"what\":\"close\",\"state\":\"done\"") &&
                 comes_to_say("\"open\":null");
    /* assert */
    check(!unknown && !path && !strcmp(e1, "this game is not installed"), "only an installed game opens");
    check(!none, "nothing to close when nothing is open");
    check(opened, "an installed game opens");
    check(!second && !other && still, "a second game does not open over the first, and a game that is not the open one is not closed");
    check(closed, "the open game closes");
}

static void test_console_ask_open_over_an_unnamed_app_is_refused(void)
{
    /* arrange */
    char err[192] = "";
    /* act */
    int first = console_ask(CONSOLE_OPEN, "XXXX00001", "2468", err, sizeof(err));
    /* The thread waits 10 s for the game to show up before it reads the console again */
    for (int i = 0; i < 300 && !says("\"state\":\"ignored\""); i++) sleep_ms(50);
    first = first && comes_to_say("\"unknown\":true");
    int over = console_ask(CONSOLE_OPEN, "PPSA00001", "2468", err, sizeof(err));
    /* assert */
    check(first && says("\"open\":null"), "an app the PS5 does not name is said to be unknown, not absent");
    check(!over && !strcmp(err, "the PS5 does not say which game is open"), "no game opens over an app that is not known");
}

static void test_console_ask_power_waits_for_the_work(void)
{
    /* arrange */
    char err[192];
    g_working = 1;
    /* act */
    int rest = console_ask(CONSOLE_REST, "", "2468", err, sizeof(err)), off = console_ask(CONSOLE_OFF, "", "2468", err, sizeof(err));
    g_working = 0;
    int taken = console_ask(CONSOLE_REST, "", "2468", err, sizeof(err)), twice = console_ask(CONSOLE_OFF, "", "2468", err, sizeof(err));
    g_working = 1;
    int dropped = comes_to_say("\"what\":\"rest\",\"state\":\"failed\"");
    g_working = 0;
    /* assert */
    check(!rest && !off, "no rest and no power off while there is work");
    check(taken && !twice, "one request at a time");
    check(dropped, "a request is dropped when work starts before it is carried out");
}

static void test_console_ask_wrong_pins_wait(void)
{
    /* arrange */
    char err[192], late[192];
    int let = 0;
    /* act */
    for (int i = 0; i < 5; i++) let += console_ask(CONSOLE_REST, "", "0000", err, sizeof(err));
    int right = console_ask(CONSOLE_REST, "", "2468", late, sizeof(late));
    char change[192];
    int guess = console_set_pin("2468", "1111", 0, change, sizeof(change)), tv = console_set_pin("", "1357", 1, change, sizeof(change));
    /* assert */
    check(!let && !strcmp(err, "wrong PIN"), "a wrong PIN does nothing");
    check(!right && !strncmp(late, "too many wrong PINs: wait ", 26), "after five wrong ones even the right one waits");
    check(!guess && tv, "the wait also holds for changing it, but not on the PS5 itself");
}

int main(void)
{
    char tmpl[] = "/tmp/ps5dm_console_XXXXXX", logp[300], cmd[300];
    if (!mkdtemp(tmpl) || chdir(tmpl) != 0) return 1;
    snprintf(g_root, sizeof(g_root), "%s", tmpl);
    snprintf(logp, sizeof(logp), "%s/log.txt", g_root);
    log_init(logp);
    mkdir("ps5dm-titles", 0755);
    make_title("CUSA00002", "zebra");
    make_title("PPSA00001", "Kart");
    make_title("CUSA00003", "");
    make_title("XXXX00001", "Unnamed");
    make_title("NPXS40001", "System");
    make_title("PSDM00001", "Tile");
    put("ps5dm-titles/readme.txt", "x");
    settings_init(g_root);
    if (!console_init(working)) return 1;
    test_console_ask_without_a_pin_is_refused();
    test_console_set_pin_checks_form_and_the_old_one();
    test_console_lists_installed_games_by_name();
    test_console_ask_opens_and_closes_only_what_the_page_showed();
    test_console_ask_open_over_an_unnamed_app_is_refused();
    test_console_ask_power_waits_for_the_work();
    test_console_ask_wrong_pins_wait();
    console_stop();
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_root);
    if (system(cmd) != 0) printf("cleanup failed\n");
    printf("test_console: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures != 0;
}
