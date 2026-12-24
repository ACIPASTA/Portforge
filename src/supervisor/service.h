/* Watchdog: keeps child processes alive without letting one affect another.
 *
 * Every service has its own supervising thread. A slow database recovery can
 * therefore never delay the restart of a crashed PHP worker. */
#ifndef PF_SERVICE_H
#define PF_SERVICE_H

#include "core/util.h"

/* ---- command builder ------------------------------------------------------- */
/* Folders that may hold PHP, MariaDB and Java: the one in the home folder,
 * then the one next to the program, which an installation shares. */
typedef struct pf_runtimes {
    char dir[2][PF_PATH_MAX];
} pf_runtimes;

typedef struct pf_cmd {
    char *argv[256], *env[64];
    int argc, envc;
    char cwd[PF_PATH_MAX];
    bool failed;
} pf_cmd;
void pf_cmd_arg(pf_cmd *c, const char *arg);
void pf_cmd_argf(pf_cmd *c, const char *fmt, ...) PF_PRINTF(2, 3);
void pf_cmd_envf(pf_cmd *c, const char *fmt, ...) PF_PRINTF(2, 3);
/* Splits a user-written option string; "double quotes" group. */
void pf_cmd_split(pf_cmd *c, const char *options);
void pf_cmd_free(pf_cmd *c);

typedef struct pf_run {
    int exit_code;
    bool timed_out;
} pf_run;
/* Runs a helper program to completion. in may be PF_BAD_FILE; output (stdout
 * and stderr) is appended to out, or goes to out_file when that is set. */
bool pf_cmd_run(const pf_cmd *c, pf_file in, pf_file out_file, pf_buf *out, int timeout_ms, pf_run *result,
                char *err, size_t err_len);

/* ---- services --------------------------------------------------------------- */
typedef enum pf_svc_state {
    PF_SVC_STOPPED,
    PF_SVC_STARTING,
    PF_SVC_RUNNING,
    PF_SVC_BACKOFF, /* crashed, waiting before the next attempt */
    PF_SVC_STOPPING,
    PF_SVC_FAILED   /* gave up after repeated crashes */
} pf_svc_state;
const char *pf_svc_state_name(pf_svc_state s);

typedef struct pf_supervisor pf_supervisor;
typedef struct pf_service pf_service;

typedef struct pf_service_opts {
    char name[64], kind[16]; /* kind groups services in the panel */
    char log[PF_PATH_MAX];   /* receives stdout and stderr */
    void *ctx;
    /* Builds the command line. Runs before every start, so it may pick a new
     * port or repair things first. Required. */
    bool (*prepare)(void *ctx, pf_cmd *cmd, char *err, size_t err_len);
    /* 1 healthy, 0 not ready yet, -1 broken. NULL: running means healthy. */
    int (*health)(void *ctx, int64_t pid);
    /* Asks for a clean exit; false when there is no way to ask. */
    bool (*stop)(void *ctx, pf_proc *p);
    /* Takes over a process left by an earlier run instead of starting one. */
    bool (*adopt)(void *ctx, pf_proc *p);
    /* unexpected is false for requested stops and clean recycling. */
    void (*exited)(void *ctx, int exit_code, bool unexpected);
    int start_timeout_ms, stop_timeout_ms, health_interval_ms;
    int backoff_min_ms, backoff_max_ms;
    int max_failures;      /* in a row; 0 = never give up */
    int memory_limit_mb;   /* 0 = unlimited */
    bool clean_exit_is_normal; /* exit code 0 means "recycle me" (PHP) */
    bool detached;         /* outlives a crash of the core */
    bool never_kill;       /* databases: wait, never terminate by force */
} pf_service_opts;

pf_supervisor *pf_sup_create(const char *crash_dir);
void pf_sup_destroy(pf_supervisor *s); /* stops everything first */
void pf_service_defaults(pf_service_opts *o);
pf_service *pf_sup_add(pf_supervisor *s, const pf_service_opts *o);
void pf_sup_remove(pf_service *svc); /* stops, joins and frees */

void pf_service_start(pf_service *svc);
void pf_service_stop(pf_service *svc);
void pf_service_restart(pf_service *svc);
/* Kills a hung process now; it is restarted like after a crash. */
void pf_service_kick(pf_service *svc, const char *reason);
/* Waits until the service is settled (running, stopped or failed). */
bool pf_service_wait(pf_service *svc, pf_svc_state want, int timeout_ms);
pf_svc_state pf_service_state(pf_service *svc);
void pf_service_set_stop_timeout(pf_service *svc, int ms);
int64_t pf_service_pid(pf_service *svc);
void pf_service_last_error(pf_service *svc, char *out, size_t cap);

/* Applies start, stop or restart to one service or to all of a kind. Returns
 * how many there were. */
int pf_sup_command(pf_supervisor *s, const char *name_or_kind, const char *action);

/* [{"name","kind","state","pid","uptime","restarts","rss","cpuMs","error"}] */
void pf_sup_status_json(pf_supervisor *s, pf_buf *out);
/* Newest first: crashes, hangs, memory kills, recoveries. */
void pf_sup_history_json(pf_supervisor *s, pf_buf *out);
void pf_sup_note(pf_supervisor *s, const char *service, const char *event, const char *detail);

#endif
