#ifndef JSON_H
#define JSON_H

#include <stddef.h>

/* Reading. obj points at a JSON object's '{'; only its own keys are looked at, not nested ones. */

/* The start of key's value in obj, or NULL. */
const char *json_get(const char *obj, const char *key);

/* Copies key's string value, unescaped. Returns 1 if key holds a string. */
int json_str(const char *obj, const char *key, char *out, size_t n);

/* key's number value, or def. */
long long json_num(const char *obj, const char *key, long long def);

/* key's true/false value (or a number, non-zero is true), or def. */
int json_bool(const char *obj, const char *key, int def);

/* Walks an array: pass the '[' first, then the returned pointer. Sets *item to the next element's
 * start. Returns NULL when there are no more elements. */
const char *json_next(const char *p, const char **item);

/* Unescapes the string at p (its opening quote) into out. Returns 1 if p is a string. */
int json_str_at(const char *p, char *out, size_t n);

/* Writing: a growing buffer. Out of memory sets failed and stops appending. */
typedef struct {
    char *buf;
    size_t len, cap;
    int failed;
} jb_t;

/* Starts an empty buffer. */
void jb_init(jb_t *b);

/* Frees the buffer. */
void jb_free(jb_t *b);

/* Appends formatted text. */
void jb_printf(jb_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* Appends s as a quoted, escaped JSON string ("" for NULL). */
void jb_str(jb_t *b, const char *s);

/* Files of saved state. The whole file as text, for the caller to free, or NULL (errno says why). */
char *json_load(const char *path);

/* Waits until what was written to fd is on the drive. Returns 1 then, and on a drive that has no such wait. */
int file_sync(int fd);

/* Replaces the file with the buffer, through a .tmp beside it that is on the drive first. Returns 1 if it was written. */
int jb_save(const jb_t *b, const char *path);

#endif /* JSON_H */
