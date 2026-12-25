/* What CGI and FastCGI have in common: the variables a script receives and the
 * translation of its output into an HTTP response. Also plain CGI. */
#ifndef PF_CGI_H
#define PF_CGI_H

#include "core/server.h"
#include "supervisor/service.h"

typedef struct pf_script {
    const char *file;      /* absolute path of the script */
    const char *name;      /* its URL path, "/app/index.php" */
    const char *path_info; /* "" or "/rest" */
    const char *root;      /* document root */
} pf_script;

/* Calls put(ctx, "NAME", "value") for every variable. Client headers that
 * could be confused with trusted ones (underscores, "Proxy") are left out. */
typedef void (*pf_var_sink)(void *ctx, const char *name, const char *value);
void pf_cgi_vars(pf_conn *c, const pf_request *req, const pf_script *s, int64_t body_len, pf_var_sink put,
                 void *ctx);

/* Feeds script output into the HTTP response. */
typedef struct pf_cgi_out {
    pf_conn *conn;
    pf_buf head;
    bool in_body, bad, client_gone;
    int64_t left; /* of the announced Content-Length, -1 when unknown */
} pf_cgi_out;
void pf_cgi_out_init(pf_cgi_out *o, pf_conn *c);
void pf_cgi_out_feed(pf_cgi_out *o, const char *data, size_t len);
/* Call after the last byte. False when no valid response was produced; the
 * caller then still has to answer. */
bool pf_cgi_out_finish(pf_cgi_out *o);
void pf_cgi_out_free(pf_cgi_out *o);

/* Logs script error output line by line. */
void pf_script_errors(const char *source, const char *where, const char *text, size_t len);

/* Runs one process for this request. cmd has the program, its arguments and
 * its folder; the CGI variables are added here. */
void pf_cgi_handle(pf_conn *c, const pf_request *req, const pf_script *s, pf_cmd *cmd,
                   const char *tmp_dir, int64_t max_body, int timeout_ms);

#endif
