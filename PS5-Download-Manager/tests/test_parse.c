#include "http.h"
#include "json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_checks, g_failures;

static void check(int ok, const char *what)
{
    g_checks++;
    if (!ok) {
        g_failures++;
        printf("FAIL: %s\n", what);
    }
}

static void test_http_header_mixed_case_returns_trimmed_value(void)
{
    /* arrange */
    const char *h = "HTTP/1.1 206 Partial Content\r\ncontent-range:  bytes 0-0/1234 \r\nServer: x\r\n\r\n";
    char v[64];
    /* act */
    int found = http_header(h, strlen(h), "Content-Range", v, sizeof(v));
    /* assert */
    check(found && strcmp(v, "bytes 0-0/1234") == 0, "header found and trimmed");
    check(!http_header(h, strlen(h), "ETag", v, sizeof(v)), "missing header not found");
}

static void test_http_content_range_forms_parse(void)
{
    /* arrange */
    long long s, e, t;
    /* act + assert */
    check(http_content_range("bytes 0-0/27584094208", &s, &e, &t) && s == 0 && e == 0 && t == 27584094208LL,
          "range above 4 GB parsed");
    check(http_content_range("bytes 0-0/*", &s, &e, &t) && t == -1, "unknown total is -1");
    check(http_content_range("bytes */100", &s, &e, &t) && s == -1 && t == 100, "unsatisfied range keeps the total");
    check(!http_content_range("items 0-1/2", &s, &e, &t), "other units refused");
}

static void test_http_url_resolve_forms_build_expected_urls(void)
{
    /* arrange */
    const char *base = "https://github.com/o/r/releases/download/v1/f.bin?x=1";
    char out[256];
    /* act + assert */
    check(http_url_resolve(base, "https://objects.example/f?sig=1", out, sizeof(out)) &&
              !strcmp(out, "https://objects.example/f?sig=1"), "absolute location");
    check(http_url_resolve(base, "//cdn.example/f", out, sizeof(out)) && !strcmp(out, "https://cdn.example/f"),
          "scheme-relative location");
    check(http_url_resolve(base, "/other/g", out, sizeof(out)) && !strcmp(out, "https://github.com/other/g"),
          "absolute path location");
    check(http_url_resolve(base, "g.bin", out, sizeof(out)) && !strcmp(out, "https://github.com/o/r/releases/download/v1/g.bin"),
          "relative location");
}

static void test_http_same_site_only_same_host_and_not_weaker(void)
{
    /* act + assert */
    check(http_same_site("https://a.example/x?y", "https://A.EXAMPLE/z"), "same host");
    check(http_same_site("http://a.example/", "https://a.example/z"), "HTTP to HTTPS");
    check(!http_same_site("https://a.example/", "http://a.example/"), "HTTPS to HTTP refused");
    check(!http_same_site("https://a.example/", "https://a.example:8443/"), "another port refused");
    check(!http_same_site("https://a.example/", "https://b.a.example/"), "a subdomain refused");
    check(!http_same_site("https://a.example/", "https://a.example.evil/"), "a lookalike refused");
    check(!http_same_site("https://a.example/", "https://a.example@evil/"), "a user name refused");
}

static void test_http_url_for_log_with_query_cuts_it(void)
{
    /* arrange */
    char out[128];
    /* act */
    http_url_for_log("https://h.example/a/b.bin?token=secret", out, sizeof(out));
    /* assert */
    check(!strcmp(out, "https://h.example/a/b.bin (+query)"), "query not logged");
}

static void test_http_url_with_a_password_never_shows_it(void)
{
    /* arrange */
    char log[128], host[128], at[128], none[128];
    /* act */
    http_url_for_log("http://user:p@ss@h.example:81/a/b.bin?k=1", log, sizeof(log));
    http_url_host("http://user:p@ss@h.example:81/a/b.bin?k=1", host, sizeof(host));
    http_url_for_log("https://h.example/@name/b.bin", at, sizeof(at));
    http_url_host("https://h.example?next=http://u:p@x.example/", none, sizeof(none));
    /* assert */
    check(!strcmp(log, "http://h.example:81/a/b.bin (+query)"), "log: no user name nor password");
    check(!strcmp(host, "h.example:81"), "host: no user name nor password");
    check(!strcmp(at, "https://h.example/@name/b.bin"), "an @ in the path stays");
    check(!strcmp(none, "h.example"), "an @ in the query is no user name");
}

static void test_http_url_expiry_reads_signed_links(void)
{
    check(http_url_expiry("https://h.example/f?name=a%20b&X-Amz-Date=20261219T134556Z&X-Amz-Expires=172800&X-Amz-Signature=0") ==
              1797860756LL, "S3: signed at plus how long it lasts");
    check(http_url_expiry("https://h.example/f?X-Goog-Date=20240229T000000Z&X-Goog-Expires=60") == 1709164860LL, "Google, on 29 February");
    check(http_url_expiry("https://h.example/f?Expires=1700000000&Signature=x") == 1700000000LL, "Expires alone");
    check(!http_url_expiry("https://h.example/f?Expires=3600") && !http_url_expiry("https://h.example/f?NoExpires=1700000000") &&
              !http_url_expiry("https://h.example/f") && !http_url_expiry("https://h.example/f#?Expires=1700000000"), "nothing said");
    check(!http_url_expiry("https://h.example/f?X-Amz-Date=20261319T134556Z&X-Amz-Expires=60") &&
              !http_url_expiry("https://h.example/f?X-Amz-Date=&X-Amz-Expires=60") &&
              !http_url_expiry("https://h.example/f?X-Amz-Date=20261219T134556Z"), "a broken date, or no duration");
}

static void test_http_disposition_name_forms_return_name(void)
{
    /* arrange */
    char out[128];
    /* act + assert */
    check(http_disposition_name("attachment; filename=\"big-file.bin\"", out, sizeof(out)) &&
              !strcmp(out, "big-file.bin"), "quoted name");
    check(http_disposition_name("attachment; filename=plain.bin; size=3", out, sizeof(out)) && !strcmp(out, "plain.bin"),
          "bare name");
    check(http_disposition_name("attachment; filename=\"a.bin\"; filename*=UTF-8''Jogo%20Novo.pkg", out, sizeof(out)) &&
              !strcmp(out, "Jogo Novo.pkg"), "filename* wins");
    check(!http_disposition_name("inline", out, sizeof(out)), "no name");
}

static void test_http_url_name_encoded_path_decodes(void)
{
    /* arrange */
    char out[128];
    /* act + assert */
    check(http_url_name("https://h/dl/My%20File.zip?t=1", out, sizeof(out)) && !strcmp(out, "My File.zip"), "decoded");
    check(!http_url_name("https://h/", out, sizeof(out)), "no name at a folder");
}

static void test_http_looks_like_page_html_only(void)
{
    /* arrange */
    const char *a = "\xef\xbb\xbf\n <!DOCTYPE HTML><html>", *b = "<html lang=pt>", *c = "Rar!\x1a\x07", *d = "<?xml version";
    /* act + assert */
    check(http_looks_like_page(a, strlen(a)) && http_looks_like_page(b, strlen(b)), "pages recognised");
    check(!http_looks_like_page(c, strlen(c)) && !http_looks_like_page(d, strlen(d)) && !http_looks_like_page("<", 1), "files are not pages");
}

static void test_json_reader_nested_object_reads_own_keys(void)
{
    /* arrange */
    const char *j = "{\"a\":{\"url\":\"inner\"},\"url\":\"http://x/\\u00e9\\\"q\",\"n\":42,\"b\":true,\"list\":[\"x\",\"y\"]}";
    char s[64];
    const char *item, *p;
    int count = 0;
    /* act */
    int got = json_str(j, "url", s, sizeof(s));
    for (p = json_get(j, "list"); (p = json_next(p, &item)) != NULL;) count++;
    /* assert */
    check(got && !strcmp(s, "http://x/\xc3\xa9\"q"), "own key read and unescaped, not the nested one");
    check(json_num(j, "n", 0) == 42 && json_bool(j, "b", 0) == 1 && json_num(j, "zz", -7) == -7, "numbers and bools");
    check(count == 2, "array walked");
}

static void test_jb_str_control_chars_escape(void)
{
    /* arrange */
    jb_t b;
    jb_init(&b);
    /* act */
    jb_str(&b, "a\"b\\c\n");
    /* assert */
    check(b.buf && !strcmp(b.buf, "\"a\\\"b\\\\c\\u000a\""), "escaped");
    jb_free(&b);
}

static void test_json_file_saved_is_loaded_and_failure_keeps_the_old_one(void)
{
    /* arrange */
    char dir[] = "/tmp/ps5dm_json_XXXXXX", file[64], tmp[72], *s;
    check(mkdtemp(dir) != NULL, "a folder for the test");
    snprintf(file, sizeof(file), "%s/a.json", dir);
    snprintf(tmp, sizeof(tmp), "%s.tmp", file);
    jb_t b;
    jb_init(&b);
    /* act, assert */
    s = json_load(file);
    check(!s && errno == ENOENT, "no file: NULL, and errno says so");
    jb_printf(&b, "{\"n\":1}");
    check(jb_save(&b, file) && access(tmp, F_OK) != 0, "saved, nothing left beside it");
    jb_printf(&b, "   ");
    check(jb_save(&b, file), "saved over the old one");
    s = json_load(file);
    check(s && strlen(s) == 10 && json_num(s, "n", 0) == 1, "loaded whole");
    free(s);
    b.failed = 1;
    check(!jb_save(&b, file) && access(file, F_OK) == 0, "a buffer that ran out of memory never replaces the file");
    b.failed = 0;
    check(!jb_save(&b, "/tmp/ps5dm-no-such-folder/a.json"), "a folder that is not there: not saved");
    fclose(fopen(file, "wb"));
    s = json_load(file);
    check(s && !s[0] && !json_get(s, "n"), "an empty file is empty text");
    free(s);
    jb_free(&b);
    unlink(file);
    rmdir(dir);
}

int main(void)
{
    test_http_header_mixed_case_returns_trimmed_value();
    test_http_content_range_forms_parse();
    test_http_url_resolve_forms_build_expected_urls();
    test_http_same_site_only_same_host_and_not_weaker();
    test_http_url_for_log_with_query_cuts_it();
    test_http_url_with_a_password_never_shows_it();
    test_http_url_expiry_reads_signed_links();
    test_http_disposition_name_forms_return_name();
    test_http_url_name_encoded_path_decodes();
    test_http_looks_like_page_html_only();
    test_json_reader_nested_object_reads_own_keys();
    test_jb_str_control_chars_escape();
    test_json_file_saved_is_loaded_and_failure_keeps_the_old_one();
    printf("test_parse: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures != 0;
}
