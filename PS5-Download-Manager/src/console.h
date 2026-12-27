#ifndef CONSOLE_H
#define CONSOLE_H

#include "json.h"

#include <stddef.h>

/* The Console tab: readings of the PS5, its installed games, and the actions behind the PIN. */

#define CONSOLE_PIN_MIN 4
#define CONSOLE_PIN_MAX 8

typedef enum { CONSOLE_OPEN, CONSOLE_CLOSE, CONSOLE_REST, CONSOLE_OFF } console_act_t;

/* Starts the thread that reads the console and carries out the actions. busy says whether downloads,
 * file jobs or installations are running. Returns 1 on success. */
int console_init(int (*busy)(void));

/* Stops that thread. */
void console_stop(void);

/* Everything the tab shows, for GET /api/console. Asking keeps the readings fresh. */
void console_json(jb_t *b);

/* Sets or changes the PIN. old is needed when there is one, unless the page is open on the PS5 itself
 * (on_console), where a forgotten PIN is replaced. Returns 0 with err set. */
int console_set_pin(const char *old, const char *pin, int on_console, char *err, size_t errn);

/* Puts an action in line after checking the PIN. title_id is the game to open, or the one the page showed
 * as open when closing. Returns 0 with err set. */
int console_ask(console_act_t what, const char *title_id, const char *pin, char *err, size_t errn);

#endif /* CONSOLE_H */
