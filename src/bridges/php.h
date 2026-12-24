/* PHP through a pool of supervised php-cgi processes (FastCGI), an external
 * php-fpm, or one process per request (CGI). A fatal error, crash or endless
 * loop ends at most one worker; the core only ever sees a socket close. */
#ifndef PF_PHP_H
#define PF_PHP_H

#include "bridges/cgi.h"
#include "supervisor/service.h"

typedef struct pf_php_opts {
    bool enabled, cgi_mode;
    char program[PF_PATH_MAX]; /* php-cgi, "" when none was found */
    char ini[PF_PATH_MAX];
    char fastcgi[256];         /* external pool, replaces the managed one */
    char log_dir[PF_PATH_MAX], tmp_dir[PF_PATH_MAX];
    int workers, max_requests, memory_mb, timeout_ms;
    int64_t max_body;
} pf_php_opts;

typedef struct pf_php pf_php;

pf_php *pf_php_create(pf_supervisor *sup);
void pf_php_free(pf_php *p);
/* Applies new settings; running requests finish on the old workers first. */
void pf_php_configure(pf_php *p, const pf_php_opts *o);
void pf_php_start(pf_php *p);
void pf_php_stop(pf_php *p);
bool pf_php_running(pf_php *p);
void pf_php_handle(pf_php *p, pf_conn *c, const pf_request *req, const pf_script *s);
/* Looks in the setting, runtimes/php and PATH. */
bool pf_php_find(const char *setting, const pf_runtimes *runtimes, char *out, size_t cap);
/* Version line of a php-cgi binary, "" when it does not work. */
bool pf_php_version(const char *program, char *out, size_t cap);
/* Checks a php.ini with PHP itself. */
bool pf_php_check_ini(const char *program, const char *ini, pf_buf *problems);

#endif
