/* Crash-resilient MariaDB / MySQL supervision, backups and inspection.
 *
 * The server process is deliberately detached: if PortForge itself crashes,
 * the database keeps running and is taken over again on the next start. It is
 * only ever asked to stop, never terminated by force. */
#ifndef PF_DB_H
#define PF_DB_H

#include "core/util.h"
#include "supervisor/service.h"

typedef struct pf_db_opts {
    char install_dir[PF_PATH_MAX];  /* "" = search */
    pf_runtimes runtimes;
    char data_dir[PF_PATH_MAX];     /* holds the databases */
    char private_dir[PF_PATH_MAX];  /* credentials, owner-only files */
    char conf[PF_PATH_MAX];         /* my.ini */
    char log[PF_PATH_MAX], slow_log[PF_PATH_MAX];
    char run_dir[PF_PATH_MAX], backup_dir[PF_PATH_MAX], tmp_dir[PF_PATH_MAX];
    uint16_t port;
    int stop_timeout_s, backup_hours, backup_keep;
} pf_db_opts;

typedef struct pf_db_tools {
    bool found, mysql; /* mysql: Oracle MySQL instead of MariaDB */
    char base[PF_PATH_MAX];
    char server[PF_PATH_MAX], client[PF_PATH_MAX], admin[PF_PATH_MAX], dump[PF_PATH_MAX];
    char check[PF_PATH_MAX], install[PF_PATH_MAX], aria_chk[PF_PATH_MAX];
} pf_db_tools;

typedef struct pf_db pf_db;

bool pf_db_find_tools(const char *install_dir, const pf_runtimes *runtimes, pf_db_tools *out);

pf_db *pf_db_create(pf_supervisor *sup, const pf_db_opts *o);
void pf_db_free(pf_db *db); /* clean shutdown */
/* New port, limits or installation. Restarts a running server when needed. */
void pf_db_configure(pf_db *db, const pf_db_opts *o);
void pf_db_start(pf_db *db);
void pf_db_stop(pf_db *db);
void pf_db_restart(pf_db *db);
pf_svc_state pf_db_state(pf_db *db);
bool pf_db_running(pf_db *db);
/* True when a server from an earlier, crashed PortForge is still up. */
bool pf_db_left_running(pf_db *db);
/* level 1-3: starts read-only with innodb_force_recovery, 0: normal again. */
void pf_db_rescue(pf_db *db, int level);
/* Periodic work: scheduled backups. */
void pf_db_tick(pf_db *db);

/* State, findings, last recovery report, credentials location. */
void pf_db_status_json(pf_db *db, pf_buf *out);

/* ---- configuration ----------------------------------------------------- */
void pf_db_default_conf(const pf_db_opts *o, bool mysql, pf_buf *out);
/* Asks the server binary itself whether it accepts the file. */
bool pf_db_check_conf(const pf_db_tools *t, const char *conf, pf_buf *problems);
/* Validates, swaps atomically, restarts, and returns to the previous file when
 * the server does not come up with the new one. */
bool pf_db_apply_conf(pf_db *db, const char *text, size_t len, pf_buf *problems);

/* ---- backups --------------------------------------------------------------- */
bool pf_db_backup(pf_db *db, const char *kind, char *name, size_t cap, char *err, size_t err_len);
/* Makes a safety backup first and plays it back if the restore fails. */
bool pf_db_restore(pf_db *db, const char *name, char *err, size_t err_len);
/* The way out of damaged data files: moves the data directory aside, creates
 * a new one and plays the backup into it. The old files are kept. */
bool pf_db_rebuild(pf_db *db, const char *name, char *err, size_t err_len);
bool pf_db_backup_delete(pf_db *db, const char *name);
void pf_db_backups_json(pf_db *db, pf_buf *out);
bool pf_backup_name_ok(const char *name);

/* ---- inspector -------------------------------------------------------------- */
/* Appends {"results":[{"columns":[],"rows":[[]]}...],"truncated":bool,"ms":N}.
 * Read-only queries run as a database user without any write privilege, so the
 * server enforces it. */
bool pf_db_query(pf_db *db, const char *schema, const char *sql, bool write, pf_buf *out, char *err, size_t err_len);
bool pf_db_schemas(pf_db *db, pf_buf *out, char *err, size_t err_len);
bool pf_db_tables(pf_db *db, const char *schema, pf_buf *out, char *err, size_t err_len);
bool pf_db_rows(pf_db *db, const char *schema, const char *table, int64_t offset, pf_buf *out, char *err, size_t err_len);
bool pf_db_health(pf_db *db, pf_buf *out, char *err, size_t err_len);
bool pf_db_check_tables(pf_db *db, pf_buf *report, char *err, size_t err_len);
bool pf_db_credentials(pf_db *db, char *user, size_t user_cap, char *password, size_t pw_cap);
/* Converts the client's --xml output to JSON; exposed for tests. */
bool pf_db_xml_to_json(const char *xml, size_t len, pf_buf *out);

/* ---- shared by the source files of this module ------------------------------ */
/* Only the folders may be read through this pointer; they never change. */
const pf_db_opts *pf_db_get_opts(pf_db *db);
void pf_db_get_tools(pf_db *db, pf_db_tools *out);
int pf_db_get_rescue(pf_db *db);
pf_supervisor *pf_db_supervisor(pf_db *db);
int pf_db_backup_keep(pf_db *db);
bool pf_db_backup_due(pf_db *db, int hours);
/* Stops the server, puts its data directory aside and starts an empty one. On
 * failure everything is as before. Call with the job lock held. */
bool pf_db_fresh_start(pf_db *db, char *aside, size_t cap, char *err, size_t err_len);
void pf_db_job_lock(pf_db *db);
void pf_db_job_unlock(pf_db *db);
bool pf_db_client_file(pf_db *db, bool admin, char *out, size_t cap);

typedef enum pf_sql_mode {
    PF_SQL_XML,   /* results for people, with row and time limits */
    PF_SQL_PLAIN, /* bare values, one row per line */
    PF_SQL_SCRIPT /* a dump: no limits */
} pf_sql_mode;
bool pf_db_run_client(pf_db *db, bool admin, const char *schema, pf_file in, pf_sql_mode mode, int timeout_ms,
                      pf_buf *out, char *err, size_t err_len);
bool pf_db_run_sql(pf_db *db, bool admin, const char *schema, const char *sql, pf_sql_mode mode, int timeout_ms,
                   pf_buf *out, char *err, size_t err_len);

#endif
