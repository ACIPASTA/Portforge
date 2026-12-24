/* Follows log files written by other programs (MariaDB, JVMs, php-cgi) and
 * feeds new lines into the live log viewer. */
#ifndef PF_TAIL_H
#define PF_TAIL_H

#include "debug/log.h"

typedef struct pf_tail pf_tail;

pf_tail *pf_tail_create(void);
void pf_tail_free(pf_tail *t);
/* Starts at the current end of the file, which may not exist yet. Adding the
 * same path again changes nothing. */
void pf_tail_add(pf_tail *t, const char *path, const char *source);
/* Forwards everything written since the last call. Not thread-safe. */
void pf_tail_poll(pf_tail *t);

#endif
