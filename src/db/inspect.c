/* Database inspector. It drives the client program that ships with the server
 * instead of linking a client library: nothing to install, and a crash of the
 * client cannot touch the core. SQL travels through standard input and the
 * password through an owner-only option file, never on the command line. */
#include "db/db.h"

#include "core/json.h"

#include <stdlib.h>
#include <string.h>

#define MAX_ROWS 1000
#define MAX_OUTPUT (8 * 1024 * 1024)
#define PAGE 100

/* The part of the client's output that explains a failure. */
static void client_error(pf_buf *out, char *err, size_t err_len)
{
    const char *text = pf_buf_str(out), *e = NULL;
    for (const char *p = text; (p = strstr(p, "ERROR ")); p++)
        if (p == text || p[-1] == '\n') e = p;
    if (!e) e = text;
    size_t n = strcspn(e, "\r\n");
    pf_copy_n(err, err_len, e, n < 480 ? n : 480);
    if (!err[0]) pf_fmt(err, err_len, "the database client failed");
}

bool pf_db_run_client(pf_db *db, bool admin, const char *schema, pf_file in, pf_sql_mode mode, int timeout_ms,
                      pf_buf *out, char *err, size_t err_len)
{
    pf_db_tools t;
    char cnf[PF_PATH_MAX];
    pf_cmd cmd = {0};
    pf_run r;
    pf_db_get_tools(db, &t);
    if (!pf_db_running(db) || !pf_db_client_file(db, admin, cnf, sizeof cnf)) {
        pf_fmt(err, err_len, "the database is not running");
        return false;
    }
    pf_cmd_arg(&cmd, t.client);
    pf_cmd_argf(&cmd, "--defaults-file=%s", cnf);
    /* Turns off every client command, such as "system" and "source". */
    pf_cmd_arg(&cmd, "--binary-mode");
    pf_cmd_arg(&cmd, "--batch");
    pf_cmd_arg(&cmd, "--local-infile=0");
    pf_cmd_arg(&cmd, "--connect-timeout=10");
    pf_cmd_arg(&cmd, "--default-character-set=utf8mb4");
    if (mode == PF_SQL_PLAIN) pf_cmd_arg(&cmd, "--skip-column-names");
    if (mode == PF_SQL_XML) {
        int seconds = timeout_ms / 1000;
        pf_cmd_arg(&cmd, "--xml");
        /* Keep going server-side only as long as we wait for the answer. */
        if (t.mysql)
            pf_cmd_argf(&cmd, "--init-command=SET SESSION max_execution_time=%d, sql_select_limit=%d", seconds * 1000, MAX_ROWS);
        else
            pf_cmd_argf(&cmd, "--init-command=SET SESSION max_statement_time=%d, sql_select_limit=%d", seconds, MAX_ROWS);
    }
    if (schema && *schema) pf_cmd_argf(&cmd, "--database=%s", schema);
    if (!out->max) out->max = MAX_OUTPUT;
    bool ok = pf_cmd_run(&cmd, in, PF_BAD_FILE, out, timeout_ms + 5000, &r, err, err_len);
    if (ok && r.exit_code != 0) {
        client_error(out, err, err_len);
        ok = false;
    }
    pf_cmd_free(&cmd);
    return ok;
}

bool pf_db_run_sql(pf_db *db, bool admin, const char *schema, const char *sql, pf_sql_mode mode, int timeout_ms,
                   pf_buf *out, char *err, size_t err_len)
{
    pf_file f = pf_temp_file(pf_db_get_opts(db)->tmp_dir);
    if (f == PF_BAD_FILE || !pf_file_write(f, sql, strlen(sql)) || !pf_file_write(f, "\n", 1) || !pf_file_seek(f, 0)) {
        if (f != PF_BAD_FILE) pf_file_close(f);
        pf_fmt(err, err_len, "cannot create a temporary file");
        return false;
    }
    bool ok = pf_db_run_client(db, admin, schema, f, mode, timeout_ms, out, err, err_len);
    pf_file_close(f);
    return ok;
}

/* ---- XML -> JSON ------------------------------------------------------------------------- */
typedef struct cursor {
    const char *p, *end;
} cursor;

static const char *find(const char *p, const char *end, const char *lit)
{
    size_t n = strlen(lit);
    while (p && (size_t)(end - p) >= n) {
        p = memchr(p, lit[0], (size_t)(end - p) - n + 1);
        if (!p) return NULL;
        if (memcmp(p, lit, n) == 0) return p;
        p++;
    }
    return NULL;
}

static void unescape(const char *p, size_t n, pf_buf *out)
{
    static const struct {
        const char *name;
        char c;
    } ents[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
    out->len = 0;
    for (size_t i = 0; i < n;) {
        size_t k = PF_COUNT(ents);
        if (p[i] == '&')
            for (k = 0; k < PF_COUNT(ents); k++) {
                size_t m = strlen(ents[k].name);
                if (n - i >= m && memcmp(p + i, ents[k].name, m) == 0) break;
            }
        if (k < PF_COUNT(ents)) {
            pf_buf_putc(out, ents[k].c);
            i += strlen(ents[k].name);
        } else {
            pf_buf_putc(out, p[i++]);
        }
    }
}

typedef enum tag { T_NONE, T_FIELD, T_ROW_END, T_ROW, T_SET_END } tag;

/* Advances to the next tag inside a result set. For a field, name and value
 * point into the text; value is NULL for SQL NULL. */
static tag next(cursor *c, const char **name, size_t *name_len, const char **value, size_t *value_len)
{
    const char *lt, *gt;
    for (;;) {
        lt = memchr(c->p, '<', (size_t)(c->end - c->p));
        gt = lt ? memchr(lt, '>', (size_t)(c->end - lt)) : NULL;
        if (!gt) return T_NONE;
        size_t n = (size_t)(gt - lt);
        c->p = gt + 1;
        if (n >= 4 && memcmp(lt, "<row", 4) == 0) return T_ROW;
        if (n >= 5 && memcmp(lt, "</row", 5) == 0) return T_ROW_END;
        if (n >= 11 && memcmp(lt, "</resultset", 11) == 0) return T_SET_END;
        if (n >= 6 && memcmp(lt, "<field", 6) == 0) break;
    }
    const char *q = find(lt, gt, "name=\"");
    const char *qe = q ? memchr(q + 6, '"', (size_t)(gt - q - 6)) : NULL;
    if (!qe) return T_NONE;
    *name = q + 6;
    *name_len = (size_t)(qe - *name);
    *value = NULL;
    *value_len = 0;
    if (gt[-1] == '/') return T_FIELD; /* xsi:nil="true" */
    const char *close = find(c->p, c->end, "</field>");
    if (!close) return T_NONE;
    *value = c->p;
    *value_len = (size_t)(close - c->p);
    c->p = close + 8;
    return T_FIELD;
}

/* False when the text ends in the middle; what was complete is still there. */
bool pf_db_xml_to_json(const char *xml, size_t len, pf_buf *out)
{
    const char *p = xml, *end = xml + len, *name = NULL, *value = NULL;
    size_t name_len = 0, value_len = 0;
    pf_buf text = {0}, row = {0};
    bool whole = true, open;
    pf_json_arr(out);
    while (whole && (p = find(p, end, "<resultset"))) {
        const char *gt = memchr(p, '>', (size_t)(end - p));
        if (!gt) {
            whole = false;
            break;
        }
        cursor c = {gt + 1, end}, look = c;
        tag t;
        pf_json_obj(out);
        pf_json_key(out, "columns");
        pf_json_arr(out);
        while ((t = next(&look, &name, &name_len, &value, &value_len)) == T_FIELD || t == T_ROW)
            if (t == T_FIELD) {
                unescape(name, name_len, &text);
                pf_json_str_n(out, pf_buf_str(&text), text.len);
            }
        pf_json_end_arr(out);
        pf_json_key(out, "rows");
        pf_json_arr(out);
        open = false;
        for (;;) {
            t = next(&c, &name, &name_len, &value, &value_len);
            if (t == T_ROW) {
                row.len = 0;
                pf_json_arr(&row);
                open = true;
            } else if (t == T_FIELD) {
                if (!open) {
                    continue; /* not something the client writes */
                } else if (value) {
                    unescape(value, value_len, &text);
                    pf_json_str_n(&row, pf_buf_str(&text), text.len);
                } else {
                    pf_json_raw(&row, "null");
                }
            } else if (t == T_ROW_END) {
                if (!open) continue;
                open = false;
                pf_json_end_arr(&row);
                pf_json_raw(out, pf_buf_str(&row)); /* only complete rows */
            } else {
                whole = t == T_SET_END;
                break;
            }
        }
        pf_json_end_arr(out);
        pf_json_end_obj(out);
        p = c.p;
    }
    pf_json_end_arr(out);
    pf_buf_free(&text);
    pf_buf_free(&row);
    return whole;
}

/* ---- queries ------------------------------------------------------------------------------- */
bool pf_db_query(pf_db *db, const char *schema, const char *sql, bool write, pf_buf *out, char *err, size_t err_len)
{
    pf_buf xml = {0};
    int64_t start = pf_now_ms();
    if (write && pf_db_get_rescue(db) > 0) {
        /* read_only does not bind the administrator account. */
        pf_fmt(err, err_len, "the database is in rescue mode and read-only");
        return false;
    }
    bool ok = pf_db_run_sql(db, write, schema, sql, PF_SQL_XML, write ? 300000 : 30000, &xml, err, err_len);
    if (ok) {
        int64_t ms = pf_now_ms() - start;
        pf_json_obj(out);
        pf_json_key(out, "results");
        bool whole = pf_db_xml_to_json(pf_buf_str(&xml), xml.len, out);
        pf_json_kv_bool(out, "truncated", !whole || xml.failed);
        pf_json_kv_int(out, "maxRows", MAX_ROWS);
        pf_json_kv_int(out, "ms", ms);
        pf_json_end_obj(out);
    }
    pf_buf_free(&xml);
    return ok;
}

static bool put_ident(pf_buf *b, const char *name)
{
    if (!*name || strlen(name) > 256) return false;
    pf_buf_putc(b, '`');
    for (; *name; name++) {
        if (*name == '`') pf_buf_putc(b, '`');
        pf_buf_putc(b, *name);
    }
    return pf_buf_putc(b, '`');
}

bool pf_db_schemas(pf_db *db, pf_buf *out, char *err, size_t err_len)
{
    return pf_db_query(db, NULL,
                       "SELECT s.schema_name AS name, COUNT(t.table_name) AS tables, "
                       "COALESCE(SUM(t.data_length + t.index_length), 0) AS bytes "
                       "FROM information_schema.schemata s LEFT JOIN information_schema.tables t "
                       "ON t.table_schema = s.schema_name GROUP BY s.schema_name ORDER BY s.schema_name",
                       false, out, err, err_len);
}

bool pf_db_tables(pf_db *db, const char *schema, pf_buf *out, char *err, size_t err_len)
{
    pf_buf sql = {0};
    char hex[513];
    size_t n = strlen(schema);
    if (n == 0 || n > 256) {
        pf_fmt(err, err_len, "invalid name");
        return false;
    }
    pf_hex(schema, n, hex); /* a hex literal cannot break out of anything */
    pf_buf_printf(&sql, "SELECT table_name AS name, table_type AS type, engine, table_rows AS approx_rows, "
                        "COALESCE(data_length + index_length, 0) AS bytes FROM information_schema.tables "
                        "WHERE table_schema = CONVERT(X'%s' USING utf8mb4) ORDER BY table_name", hex);
    bool ok = pf_db_query(db, NULL, pf_buf_str(&sql), false, out, err, err_len);
    pf_buf_free(&sql);
    return ok;
}

bool pf_db_rows(pf_db *db, const char *schema, const char *table, int64_t offset, pf_buf *out, char *err, size_t err_len)
{
    pf_buf name = {0}, sql = {0};
    bool ok = put_ident(&name, schema) && pf_buf_putc(&name, '.') && put_ident(&name, table) && offset >= 0;
    if (ok) {
        pf_buf_printf(&sql, "SHOW FULL COLUMNS FROM %s;\nSELECT * FROM %s LIMIT %d OFFSET %lld;", name.data, name.data,
                      PAGE, (long long)offset);
        ok = pf_db_query(db, NULL, pf_buf_str(&sql), false, out, err, err_len);
    } else {
        pf_fmt(err, err_len, "invalid name");
    }
    pf_buf_free(&name);
    pf_buf_free(&sql);
    return ok;
}

bool pf_db_health(pf_db *db, pf_buf *out, char *err, size_t err_len)
{
    return pf_db_query(db, NULL,
                       "SELECT VERSION() AS version, @@max_connections AS max_connections, "
                       "@@innodb_buffer_pool_size AS buffer_pool, @@read_only AS read_only;\n"
                       "SHOW GLOBAL STATUS WHERE Variable_name IN ('Uptime','Threads_connected','Threads_running',"
                       "'Max_used_connections','Questions','Slow_queries','Aborted_clients','Aborted_connects',"
                       "'Innodb_buffer_pool_reads','Innodb_buffer_pool_read_requests','Innodb_row_lock_waits',"
                       "'Innodb_deadlocks','Bytes_received','Bytes_sent','Open_tables');\n"
                       "SHOW PROCESSLIST;",
                       false, out, err, err_len);
}

bool pf_db_check_tables(pf_db *db, pf_buf *report, char *err, size_t err_len)
{
    pf_db_tools t;
    char cnf[PF_PATH_MAX];
    pf_cmd cmd = {0};
    pf_buf out = {0};
    pf_run r;
    pf_db_get_tools(db, &t);
    if (!t.check[0] || !pf_db_running(db) || !pf_db_client_file(db, true, cnf, sizeof cnf)) {
        pf_fmt(err, err_len, t.check[0] ? "the database is not running" : "mariadb-check is missing from the installation");
        return false;
    }
    pf_cmd_arg(&cmd, t.check);
    pf_cmd_argf(&cmd, "--defaults-file=%s", cnf);
    pf_cmd_arg(&cmd, "--all-databases");
    pf_cmd_arg(&cmd, "--check");
    out.max = MAX_OUTPUT;
    pf_db_job_lock(db);
    bool ok = pf_cmd_run(&cmd, PF_BAD_FILE, PF_BAD_FILE, &out, 3600 * 1000, &r, err, err_len);
    pf_db_job_unlock(db);
    if (ok) {
        int good = 0;
        for (char *p = out.data; p && *p;) {
            size_t n = strcspn(p, "\r\n");
            if (n > 3 && memcmp(p + n - 2, "OK", 2) == 0) {
                good++;
            } else if (n > 0) {
                pf_buf_put(report, p, n);
                pf_buf_putc(report, '\n');
            }
            p += n;
            p += strspn(p, "\r\n");
        }
        pf_buf_printf(report, "%d tables OK\n", good);
        if (r.exit_code != 0) pf_buf_printf(report, "exit code %d\n", r.exit_code);
    }
    pf_cmd_free(&cmd);
    pf_buf_free(&out);
    return ok;
}
