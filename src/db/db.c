#include "db/db.h"

#include "core/ini.h"
#include "core/json.h"
#include "db/recovery.h"
#include "debug/log.h"
#include "supervisor/ports.h"

#include <stdlib.h>
#include <string.h>

struct pf_db {
    pf_supervisor *sup;
    pf_service *svc;
    pf_mutex lock; /* guards everything below except opts/tools */
    pf_mutex job;  /* one backup, restore or configuration change at a time */
    pf_db_opts o;
    pf_db_tools tools;
    int64_t log_start; /* size of the log when the server was last started */
    unsigned findings; /* from the current or last run */
    char *report;      /* what recovery did, for the panel */
    bool aria_fixed;   /* tried once per successful start */
    bool logged_in;    /* the credentials worked in this run */
    int rescue;
    int64_t next_backup; /* earliest next attempt, monotonic */
};

#ifdef _WIN32
#define EXE ".exe"
#else
#define EXE ""
#endif

/* ---- finding an installation ---------------------------------------------------------- */
static bool find_tool(const char *base, const char *maria, const char *mysql, char *out, size_t cap)
{
    static const char *const dirs[] = {"bin", "sbin", "libexec", "scripts"};
    const char *names[2] = {maria, mysql};
    for (size_t n = 0; n < 2; n++) {
        if (!names[n]) continue;
        if (!*base) {
            char file[64];
            pf_fmt(file, sizeof file, "%s" EXE, names[n]);
            if (pf_find_program(file, out, cap)) return true;
            continue;
        }
        for (size_t d = 0; d < PF_COUNT(dirs); d++)
            if (pf_fmt(out, cap, "%s/%s/%s" EXE, base, dirs[d], names[n]) && pf_exists(out)) return true;
    }
    if (cap) out[0] = 0;
    return false;
}

static bool try_base(const char *base, pf_db_tools *t)
{
    memset(t, 0, sizeof *t);
    if (!find_tool(base, "mariadbd", "mysqld", t->server, sizeof t->server) ||
        !find_tool(base, "mariadb", "mysql", t->client, sizeof t->client))
        return false;
    find_tool(base, "mariadb-admin", "mysqladmin", t->admin, sizeof t->admin);
    find_tool(base, "mariadb-dump", "mysqldump", t->dump, sizeof t->dump);
    find_tool(base, "mariadb-check", "mysqlcheck", t->check, sizeof t->check);
    find_tool(base, "mariadb-install-db", "mysql_install_db", t->install, sizeof t->install);
    find_tool(base, "aria_chk", NULL, t->aria_chk, sizeof t->aria_chk);
    /* Old MariaDB releases also use the mysql names; only they ship Aria. */
    t->mysql = !pf_ifind(pf_basename(t->server), "mariadb") && !t->aria_chk[0];
    pf_copy(t->base, sizeof t->base, base);
    if (!*base) { /* .../bin/mariadbd -> ... */
        char dir[PF_PATH_MAX];
        pf_dirname(t->server, dir, sizeof dir);
        pf_dirname(dir, t->base, sizeof t->base);
    }
    t->found = true;
    return true;
}

typedef struct sub_search {
    const char *dir;
    pf_db_tools *t;
} sub_search;

static bool try_sub(void *ctx, const char *name, const pf_statinfo *st)
{
    sub_search *s = ctx;
    char base[PF_PATH_MAX];
    return !(st->is_dir && pf_fmt(base, sizeof base, "%s/%s", s->dir, name) && try_base(base, s->t));
}

bool pf_db_find_tools(const char *install_dir, const pf_runtimes *runtimes, pf_db_tools *t)
{
    static const char *const names[] = {"mariadb", "mysql"};
    if (install_dir[0]) return try_base(install_dir, t);
    for (size_t i = 0; i < PF_COUNT(names) * PF_COUNT(runtimes->dir); i++) {
        char dir[PF_PATH_MAX];
        if (!pf_fmt(dir, sizeof dir, "%s/%s", runtimes->dir[i / 2], names[i % 2])) continue;
        if (try_base(dir, t)) return true;
        sub_search s = {dir, t}; /* unpacked archives keep a versioned folder */
        pf_list_dir(dir, try_sub, &s);
        if (t->found) return true;
    }
    return try_base("", t);
}

/* ---- paths and credentials ------------------------------------------------------------ */
static bool in_run(const pf_db *db, const char *file, char *out, size_t cap)
{
    return pf_fmt(out, cap, "%s/%s", db->o.run_dir, file);
}

#ifndef _WIN32
/* sockaddr_un holds about 100 characters. */
static void socket_file(const pf_db *db, char *out, size_t cap)
{
    if (!in_run(db, "database.sock", out, cap) || strlen(out) > 95)
        pf_fmt(out, cap, "/tmp/portforge-%08x.sock", (unsigned)pf_crc32(0, db->o.run_dir, strlen(db->o.run_dir)));
}
#endif

bool pf_db_client_file(pf_db *db, bool admin, char *out, size_t cap)
{
    return pf_fmt(out, cap, "%s/%s", db->o.private_dir, admin ? "db-admin.cnf" : "db-readonly.cnf");
}

static bool provision_file(const pf_db *db, char *out, size_t cap)
{
    return pf_fmt(out, cap, "%s/db-provision.sql", db->o.private_dir);
}

static bool write_client_file(pf_db *db, bool admin, const char *user, const char *password)
{
    char path[PF_PATH_MAX];
    pf_buf b = {0};
    pf_buf_printf(&b, "# Written by PortForge. Keep private.\n[client]\nuser=%s\npassword=%s\n", user, password);
#ifdef _WIN32
    pf_buf_printf(&b, "host=127.0.0.1\nport=%u\nprotocol=tcp\n", (unsigned)db->o.port);
#else
    char sock[PF_PATH_MAX]; /* works without name resolution */
    socket_file(db, sock, sizeof sock);
    pf_buf_printf(&b, "protocol=socket\nsocket=%s\n", sock);
#endif
    bool ok = pf_db_client_file(db, admin, path, sizeof path) && pf_write_file(path, b.data, b.len, true);
    pf_buf_free(&b);
    return ok;
}

static bool read_password(pf_db *db, bool admin, char *user, size_t user_cap, char *pw, size_t pw_cap)
{
    char path[PF_PATH_MAX], err[128];
    pf_buf b = {0};
    pf_ini ini;
    bool ok = false;
    if (pf_db_client_file(db, admin, path, sizeof path) && pf_read_file(path, 65536, &b) &&
        pf_ini_parse(&ini, b.data, b.len, err, sizeof err)) {
        const char *u = pf_ini_get(&ini, "client", "user"), *p = pf_ini_get(&ini, "client", "password");
        ok = u && p && pf_copy(user, user_cap, u) && pf_copy(pw, pw_cap, p);
        pf_ini_free(&ini);
    }
    pf_buf_free(&b);
    return ok;
}

bool pf_db_credentials(pf_db *db, char *user, size_t user_cap, char *pw, size_t pw_cap)
{
    return read_password(db, true, user, user_cap, pw, pw_cap);
}

/* Random passwords are created once. The statements run inside the server
 * before it accepts its first connection, so there is no moment in which an
 * account without a password can be reached. */
static bool provision(pf_db *db)
{
    char root[33], ro[33], path[PF_PATH_MAX];
    pf_buf b = {0};
    if (!pf_random_hex(root, sizeof root, 16) || !pf_random_hex(ro, sizeof ro, 16)) return false;
    pf_buf_printf(&b, "CREATE USER IF NOT EXISTS 'root'@'localhost';\n"
                      "ALTER USER 'root'@'localhost' IDENTIFIED BY '%s';\n"
                      "GRANT ALL PRIVILEGES ON *.* TO 'root'@'localhost' WITH GRANT OPTION;\n", root);
    pf_buf_printf(&b, "CREATE USER IF NOT EXISTS 'portforge_ro'@'localhost';\n"
                      "ALTER USER 'portforge_ro'@'localhost' IDENTIFIED BY '%s';\n"
                      "GRANT SELECT, SHOW DATABASES, SHOW VIEW, PROCESS ON *.* TO 'portforge_ro'@'localhost';\n", ro);
    if (!db->tools.mysql) pf_buf_puts(&b, "DELETE FROM mysql.global_priv WHERE User='';\nFLUSH PRIVILEGES;\n");
    bool ok = write_client_file(db, true, "root", root) && write_client_file(db, false, "portforge_ro", ro) &&
              provision_file(db, path, sizeof path) && pf_write_file(path, b.data, b.len, true);
    memset(b.data, 0, b.len);
    pf_buf_free(&b);
    return ok;
}

/* Keeps the client files on the configured port. */
static void refresh_client_files(pf_db *db)
{
    char user[64], pw[128];
    for (int admin = 0; admin < 2; admin++)
        if (read_password(db, admin, user, sizeof user, pw, sizeof pw)) write_client_file(db, admin, user, pw);
}

/* ---- configuration file ---------------------------------------------------------------- */
void pf_db_default_conf(const pf_db_opts *o, bool mysql, pf_buf *out)
{
    pf_buf_puts(out, "# Database configuration, managed by PortForge.\n"
                     "# Change it in the control panel: new versions are checked by the server\n"
                     "# and rolled back automatically if it does not start with them.\n\n"
                     "[mysqld]\n");
    pf_buf_printf(out, "datadir=%s\n", o->data_dir);
    pf_buf_puts(out, "bind-address=127.0.0.1\n"
                     "character-set-server=utf8mb4\n"
                     "max_connections=100\n"
                     "max_connect_errors=1000000\n"
                     "max_allowed_packet=64M\n"
                     "local-infile=0\n\n"
                     "# Durability first: every commit reaches the disk, and torn pages are\n"
                     "# repaired from the doublewrite buffer.\n"
                     "innodb_flush_log_at_trx_commit=1\n"
                     "innodb_doublewrite=1\n"
                     "innodb_buffer_pool_size=128M\n");
    if (!mysql) pf_buf_puts(out, "aria_recover_options=BACKUP,QUICK\n");
    if (o->slow_log[0])
        pf_buf_printf(out, "\n# Shown in the log viewer.\nslow_query_log=1\nlong_query_time=2\nslow_query_log_file=%s\n", o->slow_log);
}

bool pf_db_check_conf(const pf_db_tools *t, const char *conf, pf_buf *problems)
{
    pf_cmd cmd = {0};
    pf_buf out = {0};
    pf_run r;
    char err[512] = "";
    pf_cmd_arg(&cmd, t->server);
    pf_cmd_argf(&cmd, "--defaults-file=%s", conf);
    if (t->mysql) {
        pf_cmd_arg(&cmd, "--validate-config");
    } else {
        /* MariaDB has no validation switch; --help parses the whole file,
         * rejects unknown options and touches no data. */
        pf_cmd_arg(&cmd, "--verbose");
        pf_cmd_arg(&cmd, "--help");
    }
    out.max = 4 << 20;
    bool ok = pf_cmd_run(&cmd, PF_BAD_FILE, PF_BAD_FILE, &out, 60000, &r, err, sizeof err);
    size_t before = problems->len;
    if (!ok) pf_buf_printf(problems, "%s\n", err);
    for (char *p = out.data; ok && p && *p;) {
        size_t n = strcspn(p, "\r\n");
        char line[600];
        pf_copy_n(line, sizeof line, p, n);
        if (strstr(line, "[ERROR]") || pf_ifind(line, "unknown variable") || pf_ifind(line, "unknown option") ||
            pf_starts(line, "error:") || pf_ifind(line, "Found option without preceding group"))
            pf_buf_printf(problems, "%s\n", line);
        p += n;
        p += strspn(p, "\r\n");
    }
    if (ok && r.exit_code != 0 && problems->len == before)
        pf_buf_printf(problems, "the server rejected the file (exit code %d)\n", r.exit_code);
    pf_cmd_free(&cmd);
    pf_buf_free(&out);
    return problems->len == before;
}

static bool sibling(const char *path, const char *suffix, char *out, size_t cap)
{
    return pf_fmt(out, cap, "%s%s", path, suffix);
}

/* Makes sure there is a file the server accepts, falling back to the last one
 * it ran with. */
static bool ensure_conf(pf_db *db, char *err, size_t err_len)
{
    char good[PF_PATH_MAX], bad[PF_PATH_MAX], stamp[24];
    pf_buf problems = {0}, text = {0};
    if (!pf_exists(db->o.conf)) {
        pf_db_default_conf(&db->o, db->tools.mysql, &text);
        bool ok = pf_write_file(db->o.conf, text.data, text.len, false);
        pf_buf_free(&text);
        if (!ok) {
            pf_fmt(err, err_len, "cannot write %s", db->o.conf);
            return false;
        }
    }
    if (pf_db_check_conf(&db->tools, db->o.conf, &problems)) return true;
    pf_log(PF_ERROR, "database", "%s is not usable: %s", pf_basename(db->o.conf), pf_buf_str(&problems));
    bool ok = false;
    pf_stamp(pf_unix_ms(), stamp);
    if (sibling(db->o.conf, ".good", good, sizeof good) && pf_exists(good) &&
        pf_fmt(bad, sizeof bad, "%s.rejected-%s", db->o.conf, stamp) && pf_copy_file(db->o.conf, bad) &&
        pf_copy_file(good, db->o.conf)) {
        pf_buf again = {0};
        ok = pf_db_check_conf(&db->tools, db->o.conf, &again);
        pf_buf_free(&again);
        if (ok) {
            pf_log(PF_WARN, "database", "went back to the last working configuration; yours is kept as %s", pf_basename(bad));
            pf_sup_note(db->sup, "database", "config-rollback", pf_buf_str(&problems));
        }
    }
    if (!ok) pf_fmt(err, err_len, "configuration error: %s", pf_buf_str(&problems));
    pf_buf_free(&problems);
    return ok;
}

/* ---- data directory ---------------------------------------------------------------------- */
static bool initialised(const pf_db *db)
{
    char path[PF_PATH_MAX];
    return pf_fmt(path, sizeof path, "%s/mysql", db->o.data_dir) && pf_is_dir(path);
}

static bool any_entry(void *ctx, const char *name, const pf_statinfo *st)
{
    (void)name;
    (void)st;
    *(bool *)ctx = true;
    return false;
}

static bool initialise(pf_db *db, char *err, size_t err_len)
{
    char tmp[PF_PATH_MAX], stamp[24], extra[PF_PATH_MAX];
    pf_cmd cmd = {0};
    pf_buf out = {0};
    pf_run r;
    bool used = false;
    pf_list_dir(db->o.data_dir, any_entry, &used);
    if (used) {
        /* Never guess with someone's files. */
        pf_fmt(err, err_len, "%s is not empty but holds no database; it was left untouched", db->o.data_dir);
        return false;
    }
    /* Built next to its final place and renamed when complete, so an
     * interrupted set-up cannot leave half a database behind. */
    pf_stamp(pf_unix_ms(), stamp);
    if (!pf_fmt(tmp, sizeof tmp, "%s.new-%s", db->o.data_dir, stamp)) return false;
    pf_log(PF_INFO, "database", "creating a new data directory (this happens once)");
    if (db->tools.mysql) {
        pf_cmd_arg(&cmd, db->tools.server);
        pf_cmd_arg(&cmd, "--no-defaults");
        pf_cmd_arg(&cmd, "--initialize-insecure"); /* provision() adds the password */
        pf_cmd_argf(&cmd, "--basedir=%s", db->tools.base);
        pf_cmd_argf(&cmd, "--datadir=%s", tmp);
    } else if (db->tools.install[0]) {
        pf_cmd_arg(&cmd, db->tools.install);
#ifndef _WIN32
        pf_cmd_arg(&cmd, "--no-defaults");
        pf_cmd_argf(&cmd, "--basedir=%s", db->tools.base);
        pf_cmd_arg(&cmd, "--auth-root-authentication-method=normal");
        pf_cmd_arg(&cmd, "--skip-test-db");
        if (!pf_mkdirs(tmp)) {
            pf_cmd_free(&cmd);
            pf_fmt(err, err_len, "cannot create %s", tmp);
            return false;
        }
#endif
        pf_cmd_argf(&cmd, "--datadir=%s", tmp);
    } else {
        pf_fmt(err, err_len, "mariadb-install-db is missing from the installation");
        return false;
    }
    pf_copy(cmd.cwd, sizeof cmd.cwd, db->tools.base);
    out.max = 1 << 20;
    bool ok = pf_cmd_run(&cmd, PF_BAD_FILE, PF_BAD_FILE, &out, 600000, &r, err, err_len);
    if (ok && r.exit_code != 0) {
        size_t skip = out.len > 400 ? out.len - 400 : 0;
        pf_fmt(err, err_len, "creating the database failed: %s", pf_buf_str(&out) + skip);
        ok = false;
    }
    if (ok) {
        if (pf_fmt(extra, sizeof extra, "%s/my.ini", tmp)) pf_remove(extra); /* we use our own */
        pf_remove_dir(db->o.data_dir);
        ok = pf_rename_replace(tmp, db->o.data_dir);
        if (!ok) pf_fmt(err, err_len, "cannot move %s into place", tmp);
    }
    if (ok && !provision(db)) {
        pf_fmt(err, err_len, "cannot store the database credentials");
        ok = false;
    }
    pf_cmd_free(&cmd);
    pf_buf_free(&out);
    return ok;
}

/* ---- service callbacks --------------------------------------------------------------------- */
static void set_report(pf_db *db, const char *text)
{
    pf_mutex_lock(&db->lock);
    free(db->report);
    db->report = pf_strdup(text);
    pf_mutex_unlock(&db->lock);
}

/* What the server has written since it was last started. */
static unsigned scan_since_start(pf_db *db)
{
    pf_statinfo st;
    pf_buf b = {0};
    unsigned f = 0;
    pf_mutex_lock(&db->lock);
    int64_t from = db->log_start;
    pf_mutex_unlock(&db->lock);
    if (pf_stat(db->o.log, &st)) {
        int64_t n = st.size >= from ? st.size - from : st.size;
        if (n > 1 << 20) n = 1 << 20;
        /* pf_read_tail drops a line that may be cut off. One byte more, the
         * line break before our part, keeps the first line of this run. */
        if (n > 0 && n < st.size) n++;
        if (n > 0 && pf_read_tail(db->o.log, (size_t)n, &b)) f = pf_recovery_scan(pf_buf_str(&b));
    }
    pf_buf_free(&b);
    return f;
}

static bool prepare(void *ctx, pf_cmd *cmd, char *err, size_t err_len)
{
    pf_db *db = ctx;
    char pid_file[PF_PATH_MAX], sock[PF_PATH_MAX] = "", marker[PF_PATH_MAX], init_sql[PF_PATH_MAX];
    pf_stale stale;
    pf_statinfo st;
    pf_mutex_lock(&db->lock);
    bool found = db->tools.found;
    pf_mutex_unlock(&db->lock);
    if (!found) {
        pf_fmt(err, err_len, "no MariaDB or MySQL found; put one into runtimes/mariadb or set dir in [database]");
        return false;
    }
    if (!pf_mkdirs(db->o.run_dir) || !pf_mkdirs(db->o.private_dir) || !pf_mkdirs(db->o.backup_dir)) {
        pf_fmt(err, err_len, "cannot create %s", db->o.run_dir);
        return false;
    }
    int64_t space = pf_disk_free(db->o.run_dir);
    if (space >= 0 && space < 64LL * 1024 * 1024) {
        /* Running out of space mid-write is a classic cause of damage. */
        pf_fmt(err, err_len, "less than 64 MB of disk space left; the database was not started");
        return false;
    }
    in_run(db, "database.pid", pid_file, sizeof pid_file);
    in_run(db, "database.running", marker, sizeof marker);
#ifndef _WIN32
    socket_file(db, sock, sizeof sock);
#endif

    pf_recovery_check_stale(pid_file, sock, marker, &stale);
    if (stale.alive) {
        pf_fmt(err, err_len, "the previous server (process %lld) is still shutting down", (long long)stale.pid);
        return false;
    }
    if (!initialised(db) && !initialise(db, err, err_len)) return false;
    if (!pf_port_free(db->o.port)) {
        pf_port_explain(db->o.port, PF_NET_IN_USE, err, err_len);
        return false;
    }
    if (!ensure_conf(db, err, err_len)) return false;

    if (stale.unclean) {
        unsigned before = scan_since_start(db);
        pf_log(PF_WARN, "database", "the last run did not end cleanly; %d stale file(s) removed, recovery will run now", stale.removed);
        pf_sup_note(db->sup, "database", "unclean-shutdown", "The server will recover its data while starting.");
        pf_mutex_lock(&db->lock);
        bool fix = (before & PF_F_ARIA_FAILED) && !db->aria_fixed && db->tools.aria_chk[0];
        if (fix) db->aria_fixed = true;
        pf_mutex_unlock(&db->lock);
        if (fix) {
            char save[PF_PATH_MAX], stamp[24];
            pf_buf report = {0};
            pf_stamp(pf_unix_ms(), stamp);
            if (pf_fmt(save, sizeof save, "%s/aria-%s", db->o.backup_dir, stamp)) {
                bool done = pf_recovery_fix_aria(db->tools.aria_chk, db->o.data_dir, save, &report);
                pf_log(done ? PF_WARN : PF_ERROR, "database", "%s", pf_buf_str(&report));
                pf_sup_note(db->sup, "database", done ? "aria-repaired" : "aria-repair-failed", pf_buf_str(&report));
                set_report(db, pf_buf_str(&report));
            }
            pf_buf_free(&report);
        }
    }

    pf_mutex_lock(&db->lock);
    db->log_start = pf_stat(db->o.log, &st) ? st.size : 0;
    db->findings = 0;
    db->logged_in = false;
    int rescue = db->rescue;
    pf_mutex_unlock(&db->lock);

    pf_cmd_arg(cmd, db->tools.server);
    pf_cmd_argf(cmd, "--defaults-file=%s", db->o.conf);
    /* Things PortForge relies on; the command line wins over the file. */
    pf_cmd_argf(cmd, "--basedir=%s", db->tools.base);
    pf_cmd_argf(cmd, "--datadir=%s", db->o.data_dir);
    pf_cmd_argf(cmd, "--port=%u", (unsigned)db->o.port);
    pf_cmd_argf(cmd, "--pid-file=%s", pid_file);
    pf_cmd_argf(cmd, "--log-error=%s", db->o.log);
    if (sock[0]) pf_cmd_argf(cmd, "--socket=%s", sock);
    if (provision_file(db, init_sql, sizeof init_sql) && pf_exists(init_sql)) pf_cmd_argf(cmd, "--init-file=%s", init_sql);
    if (rescue > 0) {
        pf_cmd_argf(cmd, "--innodb-force-recovery=%d", rescue);
        pf_cmd_arg(cmd, "--read-only=1");
    }
    pf_copy(cmd->cwd, sizeof cmd->cwd, db->tools.base);
    pf_write_file(marker, "This file exists while the database runs.\n", 42, false);
    return true;
}

static bool still_running(pf_db *db, int64_t *out)
{
    char pid_file[PF_PATH_MAX], name[128];
    pf_buf b = {0};
    int64_t pid = 0;
    bool ok = in_run(db, "database.pid", pid_file, sizeof pid_file) && pf_read_file(pid_file, 64, &b) &&
              pf_parse_i64(pf_trim(b.data), 1, INT32_MAX, &pid);
    pf_buf_free(&b);
    if (!ok || !pf_port_listening(db->o.port) || !pf_proc_name(pid, name, sizeof name)) return false;
    *out = pid;
    return pf_ifind(name, "mariadbd") || pf_ifind(name, "mysqld");
}

bool pf_db_left_running(pf_db *db)
{
    int64_t pid;
    return still_running(db, &pid);
}

static bool adopt(void *ctx, pf_proc *p)
{
    pf_db *db = ctx;
    int64_t pid;
    if (!still_running(db, &pid) || !pf_proc_adopt(pid, p)) return false;
    pf_sup_note(db->sup, "database", "adopted", "The database had kept running and was taken over.");
    return true;
}

static bool login_works(pf_db *db)
{
    char cnf[PF_PATH_MAX], err[256];
    pf_cmd cmd = {0};
    pf_buf out = {0};
    pf_run r;
    pf_db_client_file(db, true, cnf, sizeof cnf);
    pf_cmd_arg(&cmd, db->tools.client);
    pf_cmd_argf(&cmd, "--defaults-file=%s", cnf);
    pf_cmd_arg(&cmd, "--connect-timeout=5");
    pf_cmd_arg(&cmd, "-e");
    pf_cmd_arg(&cmd, "SELECT 1");
    out.max = 65536;
    bool ok = pf_cmd_run(&cmd, PF_BAD_FILE, PF_BAD_FILE, &out, 15000, &r, err, sizeof err) && r.exit_code == 0;
    if (!ok && pf_ifind(pf_buf_str(&out), "access denied")) {
        /* The server is up; only our stored password is wrong. */
        pf_log(PF_WARN, "database", "the stored credentials are not accepted; the inspector and backups will not work");
        ok = true;
    }
    pf_cmd_free(&cmd);
    pf_buf_free(&out);
    return ok;
}

static int health(void *ctx, int64_t pid)
{
    pf_db *db = ctx;
    char path[PF_PATH_MAX];
    (void)pid;
    if (!pf_port_listening(db->o.port)) return 0;
    pf_mutex_lock(&db->lock);
    bool known = db->logged_in;
    pf_mutex_unlock(&db->lock);
    if (known) return 1;
    if (!login_works(db)) return 0;

    /* First success of this run: remember what worked, drop the passwords. */
    unsigned f = scan_since_start(db);
    if (provision_file(db, path, sizeof path)) pf_remove(path);
    if (sibling(db->o.conf, ".good", path, sizeof path)) pf_copy_file(db->o.conf, path);
    pf_mutex_lock(&db->lock);
    db->logged_in = true;
    db->findings = f;
    db->aria_fixed = false;
    pf_mutex_unlock(&db->lock);
    if (f & PF_F_CRASH_RECOVERY) {
        pf_sup_note(db->sup, "database", "recovered", "InnoDB crash recovery finished; the data is consistent.");
        pf_log(PF_INFO, "database", "crash recovery finished, the data is consistent");
    }
    return 1;
}

static bool stop(void *ctx, pf_proc *p)
{
    pf_db *db = ctx;
    char cnf[PF_PATH_MAX], err[256];
    pf_cmd cmd = {0};
    pf_run r;
    /* The signal (or shutdown event) needs no password and works even when
     * all connections are taken. */
    if (pf_proc_request_stop(p)) return true;
    if (!db->tools.admin[0]) return false;
    pf_db_client_file(db, true, cnf, sizeof cnf);
    pf_cmd_arg(&cmd, db->tools.admin);
    pf_cmd_argf(&cmd, "--defaults-file=%s", cnf);
    pf_cmd_arg(&cmd, "--connect-timeout=10");
    pf_cmd_arg(&cmd, "shutdown");
    bool ok = pf_cmd_run(&cmd, PF_BAD_FILE, PF_BAD_FILE, NULL, 30000, &r, err, sizeof err) && r.exit_code == 0;
    pf_cmd_free(&cmd);
    return ok;
}

static void exited(void *ctx, int code, bool unexpected)
{
    pf_db *db = ctx;
    char path[PF_PATH_MAX];
    unsigned f = scan_since_start(db);
    pf_buf text = {0};
    (void)code;
    pf_mutex_lock(&db->lock);
    db->findings = f;
    db->logged_in = false;
    pf_mutex_unlock(&db->lock);
    if (f & PF_F_CLEAN_SHUTDOWN) {
        if (in_run(db, "database.running", path, sizeof path)) pf_remove(path);
        if (!unexpected) pf_log(PF_INFO, "database", "stopped cleanly");
    }
    if (unexpected) {
        pf_recovery_explain(f, &text);
        if (text.len) {
            pf_log(PF_ERROR, "database", "%s", pf_buf_str(&text));
            set_report(db, pf_buf_str(&text));
        }
    }
    pf_buf_free(&text);
}

/* ---- public ----------------------------------------------------------------------------------- */
static void service_opts(pf_db *db, pf_service_opts *so)
{
    pf_service_defaults(so);
    pf_copy(so->name, sizeof so->name, "database");
    pf_copy(so->kind, sizeof so->kind, "database");
    pf_copy(so->log, sizeof so->log, db->o.log);
    so->ctx = db;
    so->prepare = prepare;
    so->health = health;
    so->stop = stop;
    so->adopt = adopt;
    so->exited = exited;
    so->start_timeout_ms = 30 * 60 * 1000; /* recovery of a big database takes time */
    so->stop_timeout_ms = db->o.stop_timeout_s * 1000;
    so->health_interval_ms = 5000;
    so->backoff_min_ms = 2000;
    so->max_failures = 3;
    so->detached = true;
    so->never_kill = true;
}

pf_db *pf_db_create(pf_supervisor *sup, const pf_db_opts *o)
{
    pf_service_opts so;
    pf_db *db = calloc(1, sizeof *db);
    if (!db) return NULL;
    db->sup = sup;
    db->o = *o;
    pf_mutex_init(&db->lock);
    pf_mutex_init(&db->job);
    pf_db_find_tools(o->install_dir, &o->runtimes, &db->tools);
    refresh_client_files(db);
    service_opts(db, &so);
    db->svc = pf_sup_add(sup, &so);
    if (!db->svc) {
        free(db);
        return NULL;
    }
    return db;
}

void pf_db_free(pf_db *db)
{
    if (!db) return;
    pf_mutex_lock(&db->job); /* let a running backup finish */
    pf_sup_remove(db->svc);
    pf_mutex_unlock(&db->job);
    pf_mutex_destroy(&db->job);
    pf_mutex_destroy(&db->lock);
    free(db->report);
    free(db);
}

/* Installations may be unpacked while PortForge runs. */
static void find_again(pf_db *db)
{
    pf_db_tools t;
    pf_db_find_tools(db->o.install_dir, &db->o.runtimes, &t);
    pf_mutex_lock(&db->lock);
    db->tools = t;
    pf_mutex_unlock(&db->lock);
}

void pf_db_configure(pf_db *db, const pf_db_opts *o)
{
    pf_mutex_lock(&db->job);
    bool server = strcmp(db->o.install_dir, o->install_dir) != 0 || db->o.port != o->port;
    pf_svc_state st = pf_service_state(db->svc);
    bool was = st == PF_SVC_RUNNING || st == PF_SVC_STARTING || st == PF_SVC_BACKOFF;
    if (server && was) {
        pf_service_stop(db->svc);
        pf_service_wait(db->svc, PF_SVC_STOPPED, (db->o.stop_timeout_s + 5) * 1000);
    }
    pf_mutex_lock(&db->lock);
    pf_copy(db->o.install_dir, sizeof db->o.install_dir, o->install_dir);
    db->o.port = o->port;
    db->o.stop_timeout_s = o->stop_timeout_s;
    db->o.backup_hours = o->backup_hours;
    db->o.backup_keep = o->backup_keep;
    bool found = db->tools.found;
    pf_mutex_unlock(&db->lock);
    pf_service_set_stop_timeout(db->svc, o->stop_timeout_s * 1000);
    if (server || !found) find_again(db);
    if (server) refresh_client_files(db);
    if (server && was) pf_service_start(db->svc);
    pf_mutex_unlock(&db->job);
}

void pf_db_start(pf_db *db)
{
    pf_db_tools t;
    pf_db_get_tools(db, &t);
    if (!t.found) find_again(db);
    pf_service_start(db->svc);
}

void pf_db_stop(pf_db *db) { pf_service_stop(db->svc); }
void pf_db_restart(pf_db *db) { pf_service_restart(db->svc); }
pf_svc_state pf_db_state(pf_db *db) { return pf_service_state(db->svc); }
bool pf_db_running(pf_db *db) { return pf_service_state(db->svc) == PF_SVC_RUNNING; }

void pf_db_rescue(pf_db *db, int level)
{
    pf_mutex_lock(&db->lock);
    db->rescue = level < 0 ? 0 : level > 3 ? 3 : level; /* 4 and up can destroy data */
    pf_mutex_unlock(&db->lock);
    pf_log(PF_WARN, "database", level > 0 ? "rescue mode %d: read-only" : "rescue mode off (%d)", level);
    pf_service_restart(db->svc);
}

static bool stop_and_wait(pf_db *db, char *err, size_t err_len)
{
    pf_service_stop(db->svc);
    pf_service_wait(db->svc, PF_SVC_STOPPED, (db->o.stop_timeout_s + 5) * 1000);
    if (!pf_db_running(db) && !pf_db_left_running(db)) return true;
    pf_fmt(err, err_len, "the database is still shutting down; try again in a moment");
    return false;
}

bool pf_db_fresh_start(pf_db *db, char *aside, size_t cap, char *err, size_t err_len)
{
    char stamp[24], marker[PF_PATH_MAX], failed[PF_PATH_MAX];
    int rescue = pf_db_get_rescue(db);
    pf_stamp(pf_unix_ms(), stamp);
    if (!stop_and_wait(db, err, err_len)) return false;
    if (!pf_fmt(aside, cap, "%s.damaged-%s", db->o.data_dir, stamp) || !pf_rename_replace(db->o.data_dir, aside)) {
        pf_fmt(err, err_len, "cannot move %s aside; nothing was changed", db->o.data_dir);
        return false;
    }
    if (in_run(db, "database.running", marker, sizeof marker)) pf_remove(marker);
    pf_mutex_lock(&db->lock);
    db->rescue = 0;
    db->aria_fixed = false;
    pf_mutex_unlock(&db->lock);
    pf_service_start(db->svc);
    for (int64_t deadline = pf_now_ms() + 600000; pf_now_ms() < deadline; pf_sleep_ms(100)) {
        pf_svc_state st = pf_service_state(db->svc);
        if (st == PF_SVC_RUNNING) return true;
        if (st == PF_SVC_FAILED || st == PF_SVC_STOPPED) break;
    }
    pf_fmt(err, err_len, "the new, empty database did not start; the previous files are back in place");
    if (!stop_and_wait(db, err, err_len) ||
        (pf_exists(db->o.data_dir) && !(pf_fmt(failed, sizeof failed, "%s.failed-%s", db->o.data_dir, stamp) &&
                                        pf_rename_replace(db->o.data_dir, failed))) ||
        !pf_rename_replace(aside, db->o.data_dir))
        pf_fmt(err, err_len, "the new, empty database did not start; the previous files are in %s", aside);
    pf_mutex_lock(&db->lock);
    db->rescue = rescue;
    pf_mutex_unlock(&db->lock);
    return false;
}

const pf_db_opts *pf_db_get_opts(pf_db *db) { return &db->o; }
void pf_db_get_tools(pf_db *db, pf_db_tools *out)
{
    pf_mutex_lock(&db->lock);
    *out = db->tools;
    pf_mutex_unlock(&db->lock);
}

pf_supervisor *pf_db_supervisor(pf_db *db) { return db->sup; }
int pf_db_get_rescue(pf_db *db)
{
    pf_mutex_lock(&db->lock);
    int level = db->rescue;
    pf_mutex_unlock(&db->lock);
    return level;
}

int pf_db_backup_keep(pf_db *db)
{
    pf_mutex_lock(&db->lock);
    int keep = db->o.backup_keep;
    pf_mutex_unlock(&db->lock);
    return keep;
}

void pf_db_tick(pf_db *db)
{
    char name[128], err[512];
    pf_mutex_lock(&db->lock);
    int hours = db->o.backup_hours;
    bool wait = pf_now_ms() < db->next_backup || !db->logged_in;
    pf_mutex_unlock(&db->lock);
    if (hours <= 0 || wait || !pf_db_running(db) || !pf_db_backup_due(db, hours)) return;
    bool ok = pf_db_backup(db, "auto", name, sizeof name, err, sizeof err);
    pf_mutex_lock(&db->lock);
    db->next_backup = pf_now_ms() + (ok ? 60 : 1800) * 1000;
    pf_mutex_unlock(&db->lock);
}
void pf_db_job_lock(pf_db *db) { pf_mutex_lock(&db->job); }
void pf_db_job_unlock(pf_db *db) { pf_mutex_unlock(&db->job); }

bool pf_db_apply_conf(pf_db *db, const char *text, size_t len, pf_buf *problems)
{
    char tmp[PF_PATH_MAX], prev[PF_PATH_MAX];
    pf_db_tools t;
    pf_db_get_tools(db, &t);
    if (!t.found) {
        pf_buf_puts(problems, "no database server is installed, so the file cannot be checked\n");
        return false;
    }
    pf_mutex_lock(&db->job);
    bool ok = sibling(db->o.conf, ".candidate", tmp, sizeof tmp) && sibling(db->o.conf, ".previous", prev, sizeof prev) &&
              pf_write_file(tmp, text, len, false);
    if (!ok) pf_buf_puts(problems, "cannot write the new file\n");
    ok = ok && pf_db_check_conf(&t, tmp, problems);
    bool had = pf_exists(db->o.conf);
    if (ok && had && !pf_copy_file(db->o.conf, prev)) {
        pf_buf_puts(problems, "cannot save the previous file\n");
        ok = false;
    }
    if (ok && !pf_rename_replace(tmp, db->o.conf)) {
        pf_buf_puts(problems, "cannot replace the file\n");
        ok = false;
    }
    if (!ok) pf_remove(tmp);
    if (ok && pf_db_running(db)) {
        int64_t old = pf_service_pid(db->svc), pid = old;
        int64_t deadline = pf_now_ms() + 180000;
        pf_service_restart(db->svc);
        /* Settled means: a different process that answers, or a failure. */
        pf_svc_state st = PF_SVC_STARTING;
        char why[512] = "";
        while (pf_now_ms() < deadline) {
            pf_sleep_ms(100);
            st = pf_service_state(db->svc);
            pid = pf_service_pid(db->svc);
            if (st == PF_SVC_RUNNING && pid != old) break;
            if (st == PF_SVC_BACKOFF || st == PF_SVC_FAILED || st == PF_SVC_STOPPED) break;
        }
        if (st != PF_SVC_RUNNING || pid == old) {
            pf_service_last_error(db->svc, why, sizeof why);
            pf_buf_printf(problems, "the server did not start with this file (%s); the previous one is active again\n", why);
            pf_service_stop(db->svc);
            pf_service_wait(db->svc, PF_SVC_STOPPED, (db->o.stop_timeout_s + 5) * 1000);
            if (had) pf_copy_file(prev, db->o.conf);
            pf_sup_note(db->sup, "database", "config-rollback", why);
            pf_service_start(db->svc);
            pf_service_wait(db->svc, PF_SVC_RUNNING, 180000);
            ok = false;
        }
    }
    pf_mutex_unlock(&db->job);
    return ok;
}

void pf_db_status_json(pf_db *db, pf_buf *out)
{
    char err[512];
    pf_buf text = {0};
    pf_service_last_error(db->svc, err, sizeof err);
    pf_svc_state state = pf_service_state(db->svc);
    pf_mutex_lock(&db->lock);
    pf_recovery_explain(db->findings, &text);
    pf_json_obj(out);
    pf_json_kv_bool(out, "installed", db->tools.found);
    pf_json_kv_str(out, "server", db->tools.server);
    pf_json_kv_str(out, "family", db->tools.mysql ? "MySQL" : "MariaDB");
    pf_json_kv_str(out, "state", pf_svc_state_name(state));
    pf_json_kv_int(out, "port", db->o.port);
    pf_json_kv_int(out, "rescue", db->rescue);
    pf_json_kv_bool(out, "corrupt", (db->findings & PF_F_INNODB_CORRUPT) != 0);
    pf_json_kv_bool(out, "crashedTables", (db->findings & PF_F_TABLES_CRASHED) != 0);
    pf_json_kv_bool(out, "recovered", (db->findings & PF_F_CRASH_RECOVERY) != 0);
    pf_json_kv_str(out, "findings", pf_buf_str(&text));
    pf_json_kv_str(out, "report", db->report ? db->report : "");
    pf_json_kv_str(out, "error", err);
    pf_json_kv_int(out, "diskFree", pf_disk_free(db->o.run_dir));
    pf_json_kv_int(out, "backupHours", db->o.backup_hours);
    pf_json_kv_int(out, "backupKeep", db->o.backup_keep);
    pf_json_end_obj(out);
    pf_mutex_unlock(&db->lock);
    pf_buf_free(&text);
}
