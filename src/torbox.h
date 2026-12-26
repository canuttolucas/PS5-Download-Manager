#ifndef TORBOX_H
#define TORBOX_H

#include "json.h"

#include <stddef.h>

#define TB_MAX_FILES 100

/* A file of a torrent in TorBox */
typedef struct {
    int id;
    long long size;
    char name[256];
} tb_file_t;

/* A torrent or a web download as TorBox describes it */
typedef struct {
    int id;
    char hash[64], name[256], state[48], error[160];
    double progress;              /* 0 to 1 */
    long long size, speed;
    int finished, present;        /* downloaded, and its files are there to download */
    tb_file_t file[TB_MAX_FILES];
    int nfile;
} tb_torrent_t;

/* A device code authorization session from TorBox (tor.box/link). */
typedef struct {
    char device_code[128], code[32], url[384], friendly[128];
    int interval, expires_in;
} tb_device_t;

/* Loads state_dir/torbox.json and starts following the magnet links in it. Returns 0 on failure. */
int tb_init(const char *state_dir);

/* Stops following and saves the list. */
void tb_stop(void);

/* Sends a magnet link, or a site's link (with optional password, never saved), to TorBox; its files go to dir
 * with conns connections each (0 for automatic, capped at TorBox's 4) when they are ready. Returns its id, or 0 with err set. */
int tb_add(const char *link, const char *dir, int conns, const char *password, char *err, size_t errn);

/* Asks TorBox whether key works. Returns 0 with err set. */
int tb_check_key(const char *key, char *err, size_t errn);

/* Starts a TorBox device code authorization (tor.box/link). Returns 0 with err set. */
int tb_auth_start(char *err, size_t errn);

/* Cancels any active TorBox device code authorization session. */
void tb_auth_cancel(void);

/* "torbox_auth":null|{...}, for /api/state (never includes device_code). */
void tb_auth_json(jb_t *b);

/* Downloads the files ids[0..n) of a torrent that asks which. Returns 0 with err set. */
int tb_pick(int id, const int *ids, int n, char *err, size_t errn);

/* Retries a failed TorBox web download that asked for a password. The password is never saved or logged. Returns 0 with err set. */
int tb_retry_password(int id, const char *password, char *err, size_t errn);

/* Moves a failed TorBox web download to a direct download without TorBox. Returns 0 with err set. */
int tb_fallback_direct(int id, char *err, size_t errn);

/* Normalizes known hoster mirrors (e.g. vik1ngf1le.online -> vikingfile.com) for TorBox web downloads. */
void tb_normalize_web_link(const char *in, char *out, size_t n);

/* Takes a magnet link off the list; it stays in the TorBox account. Returns 0 when it is not there. */
int tb_remove(int id);

/* 1 while a magnet link waits for TorBox. */
int tb_is_active(void);

/* "torbox":[...], for /api/state. */
void tb_json(jb_t *b);

/* For a link this module gave a download: asks TorBox for the file's link now. Returns 1 with out set,
 * -1 with err set when TorBox did not give it, 0 for any other link. */
int tb_file_link(const char *url, char *out, size_t n, char *err, size_t errn);

/* 1 when magnet is a magnet link TorBox can take. */
int tb_magnet_ok(const char *magnet);

/* 1 when link is an http(s) link TorBox can be given. */
int tb_web_link_ok(const char *link);

/* The name a magnet link carries (its dn), decoded. Returns 1 if there is one. */
int tb_magnet_name(const char *magnet, char *out, size_t n);

/* Reads TorBox's answer: 1 with *data at its "data" when it says success, 0 with err set. */
int tb_parse_answer(const char *json, int status, const char **data, char *err, size_t errn);

/* Reads the answer to a new torrent or web download: its id, or 0 when TorBox queued it, and its hash. 0 with err set. */
int tb_parse_created(const char *json, int status, int *torrent_id, char *hash, size_t hn, char *err, size_t errn);

/* Reads one object of TorBox's list of torrents or of web downloads. Returns 0 when obj is not one. */
int tb_parse_torrent(const char *obj, tb_torrent_t *t);

/* Reads the answer to a file link. 0 with err set. */
int tb_parse_link(const char *json, int status, char *out, size_t n, char *err, size_t errn);

/* Reads the answer to GET /user/auth/device/start. Returns 0 with err set. */
int tb_parse_device_start(const char *json, int status, tb_device_t *out, char *err, size_t errn);

/* Reads the answer to POST /user/auth/device/token. Returns 1 with token set, 0 with *pending=1 to keep polling, or 0 with err set. */
int tb_parse_device_token(const char *json, int status, char *token, size_t tn, int *pending, char *err, size_t errn);

/* 1 when TorBox's error JSON indicates the file is not cached yet (DOWNLOAD_NOT_CACHED). */
int tb_is_not_cached(const char *json);

#endif /* TORBOX_H */
