#ifndef SETTINGS_H
#define SETTINGS_H

#include "json.h"

#include <stddef.h>

#define SETTINGS_KEY_MAX 128
#define SETTINGS_PIN_MAX 16

/* Loads state_dir/settings.json. */
void settings_init(const char *state_dir);

/* The speed limit of all downloads together, in bytes a second; 0 for none. */
long long settings_limit(void);

/* Changes and saves it. */
void settings_set_limit(long long bytes);

/* Adds a folder to the favourites, or takes it out. Returns 0 with err set. */
int settings_favorite(const char *path, int on, char *err, size_t errn);

/* A folder was moved to `to`, or deleted when to is NULL: the favourites inside it follow. */
void settings_path_changed(const char *from, const char *to);

/* "settings":{"limit","favorites":[...]} for /api/state. */
void settings_json(jb_t *b);

/* Copies the TorBox key ("" for none). Returns 1 when there is one. */
int settings_torbox_key(char *out, size_t n);

/* Saves the TorBox key; "" removes it. */
void settings_set_torbox_key(const char *key);

/* Changes and saves whether pasted links use TorBox by default. */
void settings_set_torbox_default(int on);

/* Changes and saves whether PKG files default to auto-delete after installation. */
void settings_set_pkg_auto_delete(int on);

/* Changes and saves whether finished PKG downloads are installed by the payload itself. */
void settings_set_pkg_auto_install(int on);

/* 1 when a package that ends its download is to be installed by itself. */
int settings_pkg_auto_install(void);

/* 1 when a package's file is to be deleted after its installation. */
int settings_pkg_auto_delete(void);

/* Copies the PIN of the Console tab ("" for none). Returns 1 when there is one. */
int settings_console_pin(char *out, size_t n);

/* Saves it. */
void settings_set_console_pin(const char *pin);

/* 1 when the page should ask for support: after `downloads` finished downloads, and not before the date last set. now in seconds. */
int settings_support_due(int downloads, long long now);

/* The user closed the support balloon (supported = 0) or opened the ways to support (1): it waits 7 or 30 days. */
void settings_support_answered(int supported, long long now);

#endif /* SETTINGS_H */
