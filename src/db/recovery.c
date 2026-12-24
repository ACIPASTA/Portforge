#include "db/recovery.h"

#include "supervisor/service.h"

#include <stdlib.h>
#include <string.h>

static const struct {
    unsigned finding;
    const char *text;
} SIGNS[] = {
    {PF_F_CRASH_RECOVERY, "Starting crash recovery"},
    {PF_F_CRASH_RECOVERY, "Database was not shut down normally"},
    {PF_F_CRASH_RECOVERY, "Starting recovery for XA"},
    {PF_F_INNODB_CORRUPT, "InnoDB: Database page corruption"},
    {PF_F_INNODB_CORRUPT, "InnoDB: Corruption"},
    {PF_F_INNODB_CORRUPT, "InnoDB: Failed to read page"},
    {PF_F_INNODB_CORRUPT, "InnoDB: Plugin initialization aborted"},
    {PF_F_INNODB_CORRUPT, "is in the future"},
    {PF_F_INNODB_CORRUPT, "InnoDB: Missing MLOG_CHECKPOINT"},
    {PF_F_ARIA_FAILED, "Aria recovery failed"},
    {PF_F_ARIA_FAILED, "Aria engine: log initialization failed"},
    {PF_F_ARIA_FAILED, "Aria engine is not enabled or did not start"},
    {PF_F_TABLES_CRASHED, "is marked as crashed"},
    {PF_F_TABLES_CRASHED, "Incorrect key file for table"},
    {PF_F_LOCKED, "Unable to lock ./ibdata1"},
    {PF_F_LOCKED, "Can't lock aria control file"},
    {PF_F_LOCKED, "Check that you do not already have another"},
    {PF_F_LOCKED, "The innodb_system data file 'ibdata1' must be writable"},
    {PF_F_DISK_FULL, "No space left on device"},
    {PF_F_DISK_FULL, "Disk is full"},
    {PF_F_PORT_IN_USE, "Can't start server: Bind on TCP/IP port"},
    {PF_F_PORT_IN_USE, "Do you already have another"},
    {PF_F_BAD_OPTION, "unknown variable"},
    {PF_F_BAD_OPTION, "unknown option"},
    {PF_F_READY, "ready for connections"},
    {PF_F_CLEAN_SHUTDOWN, "Shutdown complete"},
};

unsigned pf_recovery_scan(const char *log)
{
    unsigned f = 0;
    for (size_t i = 0; i < PF_COUNT(SIGNS); i++)
        if (strstr(log, SIGNS[i].text)) f |= SIGNS[i].finding;
    return f;
}

void pf_recovery_explain(unsigned f, pf_buf *out)
{
    if (f & PF_F_CRASH_RECOVERY)
        pf_buf_puts(out, "The previous run ended without a clean shutdown. InnoDB replayed its log and restored a consistent state.\n");
    if (f & PF_F_INNODB_CORRUPT)
        pf_buf_puts(out, "InnoDB reports damaged data. Start in rescue mode, make a backup, then use it to rebuild the database.\n");
    if (f & PF_F_ARIA_FAILED)
        pf_buf_puts(out, "The Aria log could not be replayed. The affected system tables can be repaired automatically.\n");
    if (f & PF_F_TABLES_CRASHED) pf_buf_puts(out, "Some tables are marked as crashed. Run the table check.\n");
    if (f & PF_F_LOCKED) pf_buf_puts(out, "Another database server is using this data directory.\n");
    if (f & PF_F_DISK_FULL) pf_buf_puts(out, "The disk is full. Free some space before starting again.\n");
    if (f & PF_F_PORT_IN_USE) pf_buf_puts(out, "The database port is used by another program.\n");
    if (f & PF_F_BAD_OPTION) pf_buf_puts(out, "The configuration contains an option this server does not know.\n");
}

static bool is_db_server(int64_t pid)
{
    char name[128];
    return pf_proc_name(pid, name, sizeof name) && (pf_ifind(name, "mariadbd") || pf_ifind(name, "mysqld"));
}

void pf_recovery_check_stale(const char *pid_file, const char *socket_file, const char *marker, pf_stale *out)
{
    pf_buf b = {0};
    pf_proc p;
    memset(out, 0, sizeof *out);
    out->unclean = pf_exists(marker);
    if (pf_read_file(pid_file, 64, &b)) {
        char *text = pf_trim(b.data);
        out->pid_file = true;
        if (!pf_parse_i64(text, 1, INT32_MAX, &out->pid)) out->pid = 0;
    }
    pf_buf_free(&b);
    if (out->pid > 0 && pf_proc_adopt(out->pid, &p)) {
        /* The number may meanwhile belong to an unrelated program. */
        out->alive = is_db_server(out->pid);
        pf_proc_close(&p);
    }
    if (out->alive) return;
    if (out->pid_file) out->unclean = true;
    if (out->pid_file && pf_remove(pid_file)) out->removed++;
    if (socket_file && *socket_file && pf_exists(socket_file) && pf_remove(socket_file)) out->removed++;
}

/* ---- Aria ---------------------------------------------------------------------------- */
#define MAX_TABLES 2000

typedef struct tables {
    char *path[MAX_TABLES];
    int n;
    const char *dir;
    const char *data;
} tables;

static bool add_table(void *ctx, const char *name, const pf_statinfo *st)
{
    tables *t = ctx;
    char path[PF_PATH_MAX];
    if (!st->is_file || !pf_ends_i(name, ".MAI")) return true;
    if (t->n < MAX_TABLES && pf_fmt(path, sizeof path, "%s/%s", t->dir, name)) {
        t->path[t->n] = pf_strdup(path);
        if (t->path[t->n]) t->n++;
    }
    return true;
}

static bool add_schema(void *ctx, const char *name, const pf_statinfo *st)
{
    tables *t = ctx;
    char path[PF_PATH_MAX];
    if (!st->is_dir || !pf_fmt(path, sizeof path, "%s/%s", t->data, name)) return true;
    t->dir = path;
    pf_list_dir(path, add_table, t);
    return true;
}

typedef struct log_files {
    char name[256][32];
    int n;
} log_files;

static bool add_log(void *ctx, const char *name, const pf_statinfo *st)
{
    log_files *l = ctx;
    if (st->is_file && pf_starts(name, "aria_log") && l->n < 256 && pf_copy(l->name[l->n], sizeof l->name[0], name)) l->n++;
    return true;
}

bool pf_recovery_fix_aria(const char *aria_chk, const char *data_dir, const char *save_dir, pf_buf *report)
{
    tables *t = calloc(1, sizeof *t);
    log_files *logs = calloc(1, sizeof *logs);
    bool ok = t && logs && pf_mkdirs(save_dir);
    char from[PF_PATH_MAX], to[PF_PATH_MAX], err[512];
    int repaired = 0;
    if (ok) {
        t->data = data_dir;
        pf_list_dir(data_dir, add_log, logs);
        pf_list_dir(data_dir, add_schema, t);
    }
    for (int i = 0; ok && i < logs->n; i++) {
        ok = pf_fmt(from, sizeof from, "%s/%s", data_dir, logs->name[i]) &&
             pf_fmt(to, sizeof to, "%s/%s", save_dir, logs->name[i]) && pf_copy_file(from, to);
        if (!ok) pf_buf_printf(report, "Could not save %s, so nothing was changed.\n", logs->name[i]);
    }
    for (int i = 0; ok && i < t->n; i++) {
        pf_cmd cmd = {0};
        pf_buf out = {0};
        pf_run r;
        out.max = 1 << 20;
        pf_cmd_arg(&cmd, aria_chk);
        pf_cmd_arg(&cmd, "--no-defaults");
        pf_cmd_arg(&cmd, "--silent");
        pf_cmd_arg(&cmd, "--recover");
        pf_cmd_arg(&cmd, t->path[i]);
        pf_copy(cmd.cwd, sizeof cmd.cwd, data_dir); /* where it expects aria_log_control */
        if (pf_cmd_run(&cmd, PF_BAD_FILE, PF_BAD_FILE, &out, 600000, &r, err, sizeof err) && r.exit_code == 0) {
            repaired++;
        } else {
            pf_buf_printf(report, "aria_chk could not repair %s: %.300s\n", pf_basename(t->path[i]), pf_buf_str(&out));
            ok = false;
        }
        pf_cmd_free(&cmd);
        pf_buf_free(&out);
    }
    /* The control file stays: it carries the server's unique id. */
    for (int i = 0; ok && i < logs->n; i++)
        if (strcmp(logs->name[i], "aria_log_control") != 0 && pf_fmt(from, sizeof from, "%s/%s", data_dir, logs->name[i]))
            ok = pf_remove(from);
    if (ok) pf_buf_printf(report, "Checked %d Aria tables. The old log files are kept in %s.\n", repaired, save_dir);
    for (int i = 0; t && i < t->n; i++) free(t->path[i]);
    free(t);
    free(logs);
    return ok;
}
