/* Structured log (memory ring + rotating JSON-lines file) and the live HTTP
 * traffic inspector. */
#ifndef PF_LOG_H
#define PF_LOG_H

#include "core/util.h"

typedef enum pf_level { PF_DEBUG, PF_INFO, PF_WARN, PF_ERROR } pf_level;

/* file may be NULL (memory only). Safe to log before and after init. */
void pf_log_init(const char *file, bool json_file, pf_level min, bool console);
/* Changes format and level while running. */
void pf_log_options(bool json_file, pf_level min);
void pf_log_shutdown(void);
void pf_log(pf_level lv, const char *source, const char *fmt, ...) PF_PRINTF(3, 4);
/* A line some other program already wrote to its own file: memory only. */
void pf_log_line(pf_level lv, const char *source, const char *text);
/* Appends {"next":N,"entries":[...]} with everything after seq. source "" and
 * min PF_DEBUG mean no filter. */
void pf_log_query(int64_t after_seq, pf_level min, const char *source, int limit, pf_buf *out);
const char *pf_level_name(pf_level lv);
bool pf_level_parse(const char *s, pf_level *out);
/* Guesses the severity of a line written by PHP, a JVM or MariaDB. */
pf_level pf_level_guess(const char *line);

typedef struct pf_traffic {
    int64_t time_ms;
    const char *client, *method, *host, *target, *site, *runtime;
    int status;
    int64_t latency_us, bytes_in, bytes_out;
    const char *request_headers, *response_headers; /* "Name: value\n" lines */
} pf_traffic;

void pf_traffic_add(const pf_traffic *t);
void pf_traffic_query(int64_t after_seq, const char *site, int min_status, int limit, pf_buf *out);
/* Credentials never reach the inspector or any log. */
bool pf_header_is_secret(const char *name);

#endif
