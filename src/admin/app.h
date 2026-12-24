/* The running PortForge instance: folders, configuration, services, servers. */
#ifndef PF_APP_H
#define PF_APP_H

#include "bridges/java.h"
#include "bridges/php.h"
#include "core/server.h"
#include "db/db.h"
#include "net/config.h"

typedef struct pf_paths {
    char home[PF_PATH_MAX];
    char config[PF_PATH_MAX], ini[PF_PATH_MAX], my_ini[PF_PATH_MAX], php_ini[PF_PATH_MAX], history[PF_PATH_MAX];
    char sites[PF_PATH_MAX], certs[PF_PATH_MAX], private_dir[PF_PATH_MAX], db_data[PF_PATH_MAX];
    char logs[PF_PATH_MAX], crashes[PF_PATH_MAX], run[PF_PATH_MAX], tmp[PF_PATH_MAX], sessions[PF_PATH_MAX];
    char backups[PF_PATH_MAX], hosts[PF_PATH_MAX], token[PF_PATH_MAX];
    pf_runtimes runtimes;
} pf_paths;

/* An immutable configuration. Requests hold a reference, so a reload never
 * changes anything under a running request. */
typedef struct pf_snapshot {
    int refs;
    pf_config cfg;                          /* every path is absolute */
    char roots[PF_MAX_SITES][PF_PATH_MAX];  /* real paths, "" when missing */
} pf_snapshot;

typedef struct pf_app pf_app;
typedef struct pf_auth pf_auth;

struct pf_app {
    pf_paths p;
    pf_file instance;
    int64_t started_ms;

    pf_supervisor *sup;
    pf_php *php;
    pf_java *java;
    pf_db *db;
    pf_auth *auth;

    pf_mutex edit;   /* read, modify and save of portforge.ini */
    pf_mutex change; /* one configuration change or server restart at a time */
    pf_php_opts php_opts;
    char *http_sig;  /* what the running web server was built from */
    pf_tls *http_tls, *admin_tls;

    pf_mutex lock; /* guards everything below; never held for long */
    pf_snapshot *snap;
    pf_server *http, *admin;
    bool http_want, https_up;
    char http_error[512];
    uint16_t admin_port;
    char control[65]; /* token for the command line and the tray */
    char php_version[128], java_version[128], java_program[PF_PATH_MAX];
    bool detect, admin_restart, quit;
    struct {
        int64_t at;
        uint64_t version;
    } reloads[PF_MAX_SITES];

    pf_cond wake;
    pf_thread watcher, jobs;
    bool have_watcher, have_jobs;
};

/* home: "" picks the portable folder or the per-user default. */
bool pf_app_find_home(const char *home, char *out, size_t cap);
bool pf_app_paths(const char *home, pf_paths *p);
/* Makes every relative path in the configuration absolute. */
void pf_app_absolute(const pf_paths *p, pf_config *cfg);

pf_app *pf_app_start(const char *home, bool console, char *err, size_t err_len);
/* Clean shutdown: requests finish, the database flushes. */
void pf_app_stop(pf_app *a);

pf_snapshot *pf_app_snapshot(pf_app *a);
void pf_app_release(pf_app *a, pf_snapshot *s);

/* Validates, archives the old file, swaps, applies. A web server that no
 * longer starts brings the old configuration back. */
bool pf_app_save_config(pf_app *a, const char *text, size_t len, pf_buf *problems);
bool pf_app_save_php_ini(pf_app *a, const char *text, size_t len, pf_buf *problems);
void pf_app_default_php_ini(pf_app *a, pf_buf *out);
/* name: http, php, java, database, all, or a single worker or Java app. */
bool pf_app_service(pf_app *a, const char *name, const char *action, char *err, size_t err_len);

/* web.c: requests for the user's sites */
void pf_web_handle(void *ctx, pf_conn *c, pf_request *req);
void pf_web_done(void *ctx, pf_conn *c, const pf_request *req, int64_t latency_us);

/* auth.c */
pf_auth *pf_auth_create(void);
void pf_auth_free(pf_auth *a);
typedef struct pf_session_info {
    char token[65], csrf[65];
} pf_session_info;
bool pf_auth_open(pf_auth *a, pf_session_info *out);
bool pf_auth_check(pf_auth *a, const char *token, pf_session_info *out);
void pf_auth_close(pf_auth *a, const char *token); /* NULL: everyone */
/* Seconds this address has to wait before it may try a password again. */
int pf_auth_wait(pf_auth *a, const char *ip);
void pf_auth_result(pf_auth *a, const char *ip, bool good);

/* api.c: the control panel */
void pf_api_handle(void *ctx, pf_conn *c, pf_request *req);

#endif
