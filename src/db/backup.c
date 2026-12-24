/* Logical backups with mariadb-dump / mysqldump.
 *
 * A backup only gets its final name after the dump program has succeeded, its
 * closing line was found and everything has reached the disk. A file that is
 * listed is therefore complete. */
#include "db/db.h"

#include "core/json.h"
#include "debug/log.h"

#include <stdlib.h>
#include <string.h>

#define DUMP_TIMEOUT_MS (6 * 3600 * 1000)
#define DONE_LINE "-- Dump completed"
#define MAX_LISTED 1000

bool pf_backup_name_ok(const char *name)
{
    size_t n = strlen(name);
    if (n < 5 || n > 100 || strcmp(name + n - 4, ".sql") != 0) return false;
    for (size_t i = 0; i < n - 4; i++)
        if (!((name[i] >= 'a' && name[i] <= 'z') || (name[i] >= '0' && name[i] <= '9') || name[i] == '-')) return false;
    return true;
}

static bool backup_path(pf_db *db, const char *name, char *out, size_t cap)
{
    return pf_backup_name_ok(name) && pf_fmt(out, cap, "%s/%s", pf_db_get_opts(db)->backup_dir, name);
}

/* ---- listing ------------------------------------------------------------------------- */
typedef struct entry {
    char name[104];
    int64_t size, mtime;
} entry;

typedef struct listing {
    entry e[MAX_LISTED];
    int n;
} listing;

static bool add_entry(void *ctx, const char *name, const pf_statinfo *st)
{
    listing *l = ctx;
    if (!st->is_file || !pf_backup_name_ok(name)) return true;
    if (l->n == MAX_LISTED) return false;
    entry *e = &l->e[l->n++];
    pf_copy(e->name, sizeof e->name, name);
    e->size = st->size;
    e->mtime = st->mtime;
    return true;
}

static int newest_first(const void *a, const void *b)
{
    const entry *x = a, *y = b;
    if (x->mtime != y->mtime) return x->mtime < y->mtime ? 1 : -1;
    return strcmp(y->name, x->name);
}

static listing *list(pf_db *db)
{
    listing *l = calloc(1, sizeof *l);
    if (!l) return NULL;
    pf_list_dir(pf_db_get_opts(db)->backup_dir, add_entry, l);
    qsort(l->e, (size_t)l->n, sizeof l->e[0], newest_first);
    return l;
}

void pf_db_backups_json(pf_db *db, pf_buf *out)
{
    listing *l = list(db);
    pf_json_arr(out);
    for (int i = 0; l && i < l->n; i++) {
        char when[32], kind[16];
        pf_iso_time(l->e[i].mtime * 1000, when);
        pf_copy_n(kind, sizeof kind, l->e[i].name, strcspn(l->e[i].name, "-"));
        pf_json_obj(out);
        pf_json_kv_str(out, "name", l->e[i].name);
        pf_json_kv_str(out, "kind", kind);
        pf_json_kv_str(out, "time", when);
        pf_json_kv_int(out, "size", l->e[i].size);
        pf_json_end_obj(out);
    }
    pf_json_end_arr(out);
    free(l);
}

/* Manual backups are never deleted automatically. */
static void prune(pf_db *db, const char *kind)
{
    listing *l = list(db);
    int seen = 0;
    for (int i = 0; l && i < l->n; i++) {
        char path[PF_PATH_MAX];
        if (!pf_starts(l->e[i].name, kind) || l->e[i].name[strlen(kind)] != '-') continue;
        if (++seen > pf_db_backup_keep(db) && backup_path(db, l->e[i].name, path, sizeof path)) pf_remove(path);
    }
    free(l);
}

static bool complete(const char *path)
{
    pf_buf tail = {0};
    bool ok = pf_read_tail(path, 4096, &tail) && strstr(pf_buf_str(&tail), DONE_LINE);
    pf_buf_free(&tail);
    return ok;
}

/* ---- dump ----------------------------------------------------------------------------- */
/* Adds the names of all databases that belong to the user. */
static bool add_schemas(pf_db *db, pf_cmd *cmd, int *count, char *err, size_t err_len)
{
    pf_buf out = {0};
    bool ok = pf_db_run_sql(db, true, NULL,
                            "SELECT HEX(schema_name) FROM information_schema.schemata WHERE LOWER(schema_name) NOT IN "
                            "('information_schema','performance_schema','mysql','sys') ORDER BY schema_name",
                            PF_SQL_PLAIN, 30000, &out, err, err_len);
    *count = 0;
    for (char *p = out.data; ok && p && *p;) {
        char name[256 + 1];
        size_t n = strcspn(p, "\r\n"), k = 0;
        for (; k * 2 + 1 < n && k + 1 < sizeof name; k++)
            name[k] = (char)(pf_hex_val(p[k * 2]) * 16 + pf_hex_val(p[k * 2 + 1]));
        name[k] = 0;
        if (k > 0) {
            pf_cmd_arg(cmd, name);
            ++*count;
        }
        p += n;
        p += strspn(p, "\r\n");
    }
    pf_buf_free(&out);
    return ok;
}

/* Returns false with an empty err when there is nothing to back up. */
static bool dump(pf_db *db, const char *kind, char *name, size_t cap, char *err, size_t err_len)
{
    pf_db_tools t;
    char path[PF_PATH_MAX], tmp[PF_PATH_MAX], cnf[PF_PATH_MAX], stamp[24];
    pf_cmd cmd = {0};
    pf_buf msg = {0};
    pf_run r;
    int schemas = 0;
    pf_db_get_tools(db, &t);
    err[0] = 0;
    if (!t.dump[0]) {
        pf_fmt(err, err_len, "mariadb-dump is missing from the installation");
        return false;
    }
    if (!pf_db_running(db)) {
        pf_fmt(err, err_len, "the database is not running");
        return false;
    }
    pf_stamp(pf_unix_ms(), stamp);
    if (!pf_fmt(name, cap, "%s-%s.sql", kind, stamp) || !backup_path(db, name, path, sizeof path) ||
        !pf_fmt(tmp, sizeof tmp, "%s.tmp", path) || !pf_db_client_file(db, true, cnf, sizeof cnf))
        return false;
    pf_cmd_arg(&cmd, t.dump);
    pf_cmd_argf(&cmd, "--defaults-file=%s", cnf);
    pf_cmd_arg(&cmd, "--single-transaction"); /* consistent without locking InnoDB tables */
    pf_cmd_arg(&cmd, "--quick");
    pf_cmd_arg(&cmd, "--routines");
    pf_cmd_arg(&cmd, "--events");
    pf_cmd_arg(&cmd, "--triggers");
    pf_cmd_arg(&cmd, "--hex-blob");
    pf_cmd_arg(&cmd, "--default-character-set=utf8mb4");
    pf_cmd_arg(&cmd, "--databases");
    bool ok = add_schemas(db, &cmd, &schemas, err, err_len);
    if (!ok || schemas == 0) {
        pf_cmd_free(&cmd);
        return false;
    }
    pf_mkdirs(pf_db_get_opts(db)->backup_dir);
    pf_file f = pf_file_open(tmp, PF_OPEN_TRUNC);
    if (f == PF_BAD_FILE || !pf_restrict_to_owner(tmp)) {
        pf_fmt(err, err_len, "cannot write to the backup folder");
        ok = false;
    }
    msg.max = 65536;
    ok = ok && pf_cmd_run(&cmd, PF_BAD_FILE, f, &msg, DUMP_TIMEOUT_MS, &r, err, err_len);
    if (ok && r.exit_code != 0) {
        pf_fmt(err, err_len, "the dump failed: %.300s", pf_buf_str(&msg));
        ok = false;
    }
    if (ok && !pf_file_sync(f)) {
        pf_fmt(err, err_len, "cannot write the backup to disk");
        ok = false;
    }
    if (f != PF_BAD_FILE) pf_file_close(f);
    if (ok && !complete(tmp)) {
        pf_fmt(err, err_len, "the dump is incomplete");
        ok = false;
    }
    if (ok && !pf_rename_replace(tmp, path)) {
        pf_fmt(err, err_len, "cannot rename the finished backup");
        ok = false;
    }
    if (!ok) pf_remove(tmp);
    pf_cmd_free(&cmd);
    pf_buf_free(&msg);
    return ok;
}

bool pf_db_backup(pf_db *db, const char *kind, char *name, size_t cap, char *err, size_t err_len)
{
    pf_db_job_lock(db);
    int64_t start = pf_now_ms();
    bool ok = dump(db, kind, name, cap, err, err_len);
    if (ok) {
        pf_log(PF_INFO, "database", "backup %s finished in %lld ms", name, (long long)(pf_now_ms() - start));
        if (strcmp(kind, "manual") != 0) prune(db, kind);
    } else if (err[0]) {
        pf_log(PF_ERROR, "database", "backup failed: %s", err);
    } else {
        pf_fmt(err, err_len, "there are no databases to back up yet");
    }
    pf_db_job_unlock(db);
    return ok;
}

/* ---- restore ---------------------------------------------------------------------------- */
static bool play(pf_db *db, const char *path, char *err, size_t err_len)
{
    pf_buf out = {0};
    pf_file f = pf_file_open(path, PF_OPEN_READ);
    if (f == PF_BAD_FILE) {
        pf_fmt(err, err_len, "cannot read the backup");
        return false;
    }
    bool ok = pf_db_run_client(db, true, NULL, f, PF_SQL_SCRIPT, DUMP_TIMEOUT_MS, &out, err, err_len);
    pf_file_close(f);
    pf_buf_free(&out);
    return ok;
}

bool pf_db_restore(pf_db *db, const char *name, char *err, size_t err_len)
{
    char path[PF_PATH_MAX], safety[PF_PATH_MAX], safety_name[104], why[512] = "";
    if (!backup_path(db, name, path, sizeof path) || !pf_exists(path)) {
        pf_fmt(err, err_len, "there is no such backup");
        return false;
    }
    if (!complete(path)) {
        pf_fmt(err, err_len, "this backup is incomplete and was not touched");
        return false;
    }
    if (!pf_db_running(db)) {
        pf_fmt(err, err_len, "the database is not running");
        return false;
    }
    if (pf_db_get_rescue(db) > 0) {
        pf_fmt(err, err_len, "the database is in rescue mode and read-only");
        return false;
    }
    pf_db_job_lock(db);
    bool have = dump(db, "safety", safety_name, sizeof safety_name, why, sizeof why);
    if (!have && why[0]) {
        pf_fmt(err, err_len, "nothing was changed, because the safety backup failed: %s", why);
        pf_db_job_unlock(db);
        return false;
    }
    bool ok = play(db, path, why, sizeof why);
    if (ok) {
        pf_log(PF_WARN, "database", "restored %s%s%s", name, have ? "; the state before is kept as " : "",
               have ? safety_name : "");
        prune(db, "safety");
    } else if (have && backup_path(db, safety_name, safety, sizeof safety)) {
        char again[512];
        bool back = play(db, safety, again, sizeof again);
        pf_fmt(err, err_len, "%s. %s", why,
               back ? "The previous state was brought back." : "Bringing back the previous state failed too; it is kept in the safety backup.");
        pf_log(PF_ERROR, "database", "restore of %s failed: %s", name, err);
    } else {
        pf_copy(err, err_len, why);
        pf_log(PF_ERROR, "database", "restore of %s failed: %s", name, err);
    }
    pf_db_job_unlock(db);
    return ok;
}

bool pf_db_rebuild(pf_db *db, const char *name, char *err, size_t err_len)
{
    char path[PF_PATH_MAX], aside[PF_PATH_MAX], why[512] = "", note[PF_PATH_MAX + 200];
    if (!backup_path(db, name, path, sizeof path) || !pf_exists(path)) {
        pf_fmt(err, err_len, "there is no such backup");
        return false;
    }
    if (!complete(path)) {
        pf_fmt(err, err_len, "this backup is incomplete, so the database was not touched");
        return false;
    }
    pf_db_job_lock(db);
    bool ok = pf_db_fresh_start(db, aside, sizeof aside, err, err_len);
    if (ok) {
        ok = play(db, path, why, sizeof why);
        if (!ok) pf_fmt(err, err_len, "the new database is running but %s could not be read in: %s. The old files are in %s", name, why, aside);
        pf_fmt(note, sizeof note, "New data directory from %s. The old files are kept in %s.", name, aside);
        pf_sup_note(pf_db_supervisor(db), "database", ok ? "rebuilt" : "rebuild-failed", ok ? note : err);
    }
    pf_log(ok ? PF_WARN : PF_ERROR, "database", "%s", ok ? note : err);
    pf_db_job_unlock(db);
    return ok;
}

bool pf_db_backup_delete(pf_db *db, const char *name)
{
    char path[PF_PATH_MAX];
    return backup_path(db, name, path, sizeof path) && pf_exists(path) && pf_remove(path);
}

/* ---- schedule ------------------------------------------------------------------------------ */
bool pf_db_backup_due(pf_db *db, int hours)
{
    listing *l = list(db);
    int64_t last = 0;
    for (int i = 0; l && i < l->n && !last; i++)
        if (pf_starts(l->e[i].name, "auto-")) last = l->e[i].mtime;
    free(l);
    int64_t now = pf_unix_ms() / 1000;
    /* A clock that was set back must not stop backups for years. */
    return last == 0 || last > now + 3600 || now - last >= (int64_t)hours * 3600;
}
