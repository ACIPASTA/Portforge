/* The control panel: embedded files and a JSON API.
 *
 * Who may call it:
 *  - Host must be localhost or an IP address, which stops DNS rebinding.
 *  - Requests a browser marks as coming from another site are refused.
 *  - A session cookie (HttpOnly, SameSite=Strict) plus, for every change, the
 *    session's CSRF token in a header that other sites cannot set.
 *  - Or the control token from a file only the owner can read (command line). */
#include "admin/app.h"

#include "admin/assets.h"
#include "core/json.h"
#include "core/mime.h"
#include "net/confstore.h"
#include "net/hosts.h"
#include "portforge/version.h"
#include "supervisor/ports.h"

#include <stdlib.h>
#include <string.h>

#define BODY_MAX (2 * 1024 * 1024)
#define MASK "********"

typedef struct call {
    pf_app *a;
    pf_conn *c;
    const pf_request *req;
    pf_json *body;
    pf_buf out;
    int status;
    bool cli;
    pf_session_info session;
    char *cookie; /* extra Set-Cookie header, or NULL */
} call;

static void security_headers(pf_conn *c)
{
    pf_resp_header(c, "Content-Security-Policy",
                   "default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self' data:; connect-src 'self'; "
                   "form-action 'none'; frame-ancestors 'none'; base-uri 'none'");
    pf_resp_header(c, "X-Content-Type-Options", "nosniff");
    pf_resp_header(c, "X-Frame-Options", "DENY");
    pf_resp_header(c, "Referrer-Policy", "no-referrer");
    pf_resp_header(c, "Cross-Origin-Resource-Policy", "same-origin");
    pf_resp_header(c, "Cross-Origin-Opener-Policy", "same-origin");
}

static void fail(call *k, int status, const char *msg)
{
    k->status = status;
    k->out.len = 0;
    pf_json_obj(&k->out);
    pf_json_kv_str(&k->out, "error", msg);
    pf_json_end_obj(&k->out);
}

static void done(call *k)
{
    k->out.len = 0;
    pf_buf_puts(&k->out, "{\"ok\":true}");
}

/* Either {"ok":true} or the list of problems. */
static void outcome(call *k, bool ok, pf_buf *problems)
{
    if (ok) {
        done(k);
    } else {
        fail(k, 422, problems->len ? pf_trim(problems->data) : "failed");
    }
    pf_buf_free(problems);
}

static const char *arg(const call *k, const char *name) { return pf_json_get_str(k->body, name, ""); }

static void query_arg(const call *k, const char *name, char *out, size_t cap)
{
    if (!pf_query_get(k->req->query, name, out, cap) && cap) out[0] = 0;
}

static int64_t query_int(const call *k, const char *name)
{
    char text[32];
    int64_t v = 0;
    query_arg(k, name, text, sizeof text);
    return text[0] && pf_parse_i64(text, 0, INT64_MAX / 2, &v) ? v : 0;
}

/* ---- session ------------------------------------------------------------------------- */
static bool password_set(pf_app *a)
{
    pf_snapshot *s = pf_app_snapshot(a);
    bool set = s->cfg.admin_password[0] != 0;
    pf_app_release(a, s);
    return set;
}

static void open_session(call *k)
{
    static const char attrs[] = "; Path=/; HttpOnly; SameSite=Strict";
    char *cookie = malloc(256);
    if (!cookie || !pf_auth_open(k->a->auth, &k->session)) {
        free(cookie);
        fail(k, 500, "out of memory");
        return;
    }
    pf_fmt(cookie, 256, "pf_session=%s%s%s", k->session.token, attrs, pf_conn_is_tls(k->c) ? "; Secure" : "");
    k->cookie = cookie;
}

static void session_json(call *k, bool in, bool need_password)
{
    pf_json_obj(&k->out);
    pf_json_kv_bool(&k->out, "authenticated", in);
    pf_json_kv_bool(&k->out, "passwordNeeded", need_password);
    pf_json_kv_str(&k->out, "csrf", in ? k->session.csrf : "");
    pf_json_kv_str(&k->out, "version", PF_VERSION);
    pf_json_end_obj(&k->out);
}

static void get_session(call *k)
{
    bool set = password_set(k->a), in = k->session.token[0] != 0;
    if (!in && !set && pf_conn_is_loopback(k->c)) {
        open_session(k);
        in = k->status == 200;
        if (!in) return;
    }
    session_json(k, in, set);
}

static void post_login(call *k)
{
    const char *ip = pf_conn_ip(k->c);
    int wait = pf_auth_wait(k->a->auth, ip);
    if (wait > 0) {
        char msg[96];
        pf_fmt(msg, sizeof msg, "too many attempts, try again in %d s", wait);
        fail(k, 429, msg);
        return;
    }
    pf_snapshot *s = pf_app_snapshot(k->a);
    bool good = s->cfg.admin_password[0] && pf_password_check(arg(k, "password"), s->cfg.admin_password);
    pf_app_release(k->a, s);
    pf_auth_result(k->a->auth, ip, good);
    if (!good) {
        pf_log(PF_WARN, "panel", "wrong password from %s", ip);
        fail(k, 401, "wrong password");
        return;
    }
    open_session(k);
    if (k->status == 200) session_json(k, true, true);
}

static void post_logout(call *k)
{
    pf_auth_close(k->a->auth, k->session.token);
    done(k);
}

/* ---- status --------------------------------------------------------------------------------- */
static void get_status(call *k)
{
    pf_app *a = k->a;
    pf_buf *o = &k->out;
    pf_snapshot *s = pf_app_snapshot(a);
    pf_server_stats st;
    pf_sys_usage sys;
    pf_proc_usage self = {0, 0};
    char lan[16][46], error[512], php[128], java[128], java_program[PF_PATH_MAX];
    memset(&st, 0, sizeof st);
    memset(&sys, 0, sizeof sys);
    pf_mutex_lock(&a->lock);
    bool up = a->http != NULL, https = a->https_up;
    if (up) pf_server_get_stats(a->http, &st);
    pf_copy(error, sizeof error, a->http_error);
    pf_copy(php, sizeof php, a->php_version);
    pf_copy(java, sizeof java, a->java_version);
    pf_copy(java_program, sizeof java_program, a->java_program);
    pf_mutex_unlock(&a->lock);
    pf_sys_get_usage(&sys);
    pf_proc_get_usage(pf_self_pid(), &self);

    pf_json_obj(o);
    pf_json_kv_str(o, "version", PF_VERSION);
    pf_json_kv_str(o, "home", a->p.home);
    pf_json_kv_int(o, "uptimeMs", pf_now_ms() - a->started_ms);
    pf_json_kv_str(o, "mode", s->cfg.lan ? "network" : "local");
    pf_json_kv_bool(o, "passwordSet", s->cfg.admin_password[0] != 0);
    pf_json_kv_bool(o, "tlsAvailable", pf_tls_available());
    pf_json_kv_int(o, "sites", s->cfg.site_count);

    pf_json_key(o, "lan");
    pf_json_arr(o);
    int n = pf_lan_addresses(lan, 16);
    for (int i = 0; i < n; i++) pf_json_item_str(o, lan[i]);
    pf_json_end_arr(o);

    pf_json_key(o, "http");
    pf_json_obj(o);
    pf_json_kv_str(o, "state", up ? "running" : error[0] ? "failed" : "stopped");
    pf_json_kv_str(o, "error", error);
    pf_json_kv_int(o, "port", s->cfg.http_port);
    pf_json_kv_int(o, "httpsPort", s->cfg.https_port);
    pf_json_kv_bool(o, "https", https);
    pf_json_kv_int(o, "connections", st.connections);
    pf_json_kv_int(o, "requests", st.requests);
    pf_json_kv_int(o, "bytesOut", st.bytes_out);
    pf_json_kv_int(o, "rejected", st.rejected);
    pf_json_kv_int(o, "busy", st.busy);
    pf_json_kv_int(o, "workers", st.workers);
    pf_json_kv_int(o, "queued", st.queued);
    pf_json_end_obj(o);

    pf_json_key(o, "php");
    pf_json_obj(o);
    pf_json_kv_bool(o, "installed", php[0] != 0 || s->cfg.php_fastcgi[0]);
    pf_json_kv_bool(o, "running", pf_php_running(a->php));
    pf_json_kv_str(o, "version", php);
    pf_json_kv_str(o, "external", s->cfg.php_fastcgi);
    pf_json_end_obj(o);

    pf_json_key(o, "java");
    pf_json_obj(o);
    pf_json_kv_bool(o, "installed", java_program[0] != 0);
    pf_json_kv_str(o, "version", java);
    pf_json_end_obj(o);

    pf_json_key(o, "database");
    pf_db_status_json(a->db, o);
    pf_json_key(o, "services");
    pf_sup_status_json(a->sup, o);

    pf_json_key(o, "system");
    pf_json_obj(o);
    pf_json_kv_int(o, "memTotal", (int64_t)sys.mem_total);
    pf_json_kv_int(o, "memUsed", (int64_t)sys.mem_used);
    pf_json_kv_int(o, "cpuBusy", (int64_t)sys.cpu_busy);
    pf_json_kv_int(o, "cpuTotal", (int64_t)sys.cpu_total);
    pf_json_kv_int(o, "cpus", pf_cpu_count());
    pf_json_kv_int(o, "selfRss", (int64_t)self.rss_bytes);
    pf_json_kv_int(o, "selfCpuMs", (int64_t)self.cpu_ms);
    pf_json_end_obj(o);
    pf_json_end_obj(o);
    pf_app_release(a, s);
}

static void post_service(call *k)
{
    char err[512] = "";
    if (pf_app_service(k->a, arg(k, "name"), arg(k, "action"), err, sizeof err)) done(k);
    else fail(k, 409, err[0] ? err : "failed");
}

static void post_shutdown(call *k)
{
    pf_log(PF_INFO, "core", "stop requested");
    done(k);
    pf_shutdown_request();
}

/* ---- editing portforge.ini -------------------------------------------------------------------- */
static bool load_ini(pf_app *a, pf_ini *ini, char *err, size_t err_len)
{
    pf_buf text = {0};
    bool ok = pf_read_file(a->p.ini, PF_CONF_MAX, &text);
    if (!ok) pf_fmt(err, err_len, "cannot read the configuration file");
    ok = ok && pf_ini_parse(ini, text.data, text.len, err, err_len);
    pf_buf_free(&text);
    return ok;
}

static bool store_ini(pf_app *a, const pf_ini *ini, pf_buf *problems)
{
    pf_buf text = {0};
    bool ok = pf_ini_write(ini, &text) && pf_app_save_config(a, pf_buf_str(&text), text.len, problems);
    pf_buf_free(&text);
    return ok;
}

static void site_json(pf_app *a, const pf_site *s, pf_buf *o)
{
    char path[PF_PATH_MAX];
    pf_json_obj(o);
    pf_json_kv_str(o, "name", s->name);
    pf_json_kv_str(o, "domains", s->domains);
    pf_json_kv_str(o, "root", s->root);
    pf_json_kv_str(o, "runtime", pf_runtime_name(s->runtime));
    pf_json_kv_bool(o, "enabled", s->enabled);
    pf_json_kv_bool(o, "network", s->network);
    pf_json_kv_bool(o, "https", s->https);
    pf_json_kv_bool(o, "force_https", s->force_https);
    pf_json_kv_bool(o, "listing", s->listing);
    pf_json_kv_bool(o, "livereload", s->livereload);
    pf_json_kv_str(o, "index", s->index);
    pf_json_kv_str(o, "fallback", s->fallback);
    pf_json_kv_str(o, "cert", s->cert);
    pf_json_kv_str(o, "key", s->key);
    pf_json_kv_str(o, "jar", s->jar);
    pf_json_kv_str(o, "java_args", s->java_args);
    pf_json_kv_str(o, "app_args", s->app_args);
    pf_json_kv_str(o, "health_path", s->health_path);
    pf_json_kv_str(o, "stop_path", s->stop_path);
    pf_json_kv_str(o, "upstream", s->upstream);
    bool rel = s->root[0] && s->root[0] != '/' && s->root[1] != ':' && s->root[0] != '\\';
    bool ok = rel ? pf_fmt(path, sizeof path, "%s/%s", a->p.home, s->root) : pf_copy(path, sizeof path, s->root);
    pf_json_kv_str(o, "folder", ok ? path : "");
    pf_json_kv_bool(o, "folderExists", ok && pf_is_dir(path));
    pf_json_end_obj(o);
}

static void get_sites(call *k)
{
    pf_buf text = {0}, problems = {0};
    pf_config *cfg = malloc(sizeof *cfg);
    if (cfg && pf_read_file(k->a->p.ini, PF_CONF_MAX, &text)) {
        /* Even a file with mistakes yields the sites that could be read. */
        pf_config_parse(cfg, text.data, text.len, &problems);
        pf_json_obj(&k->out);
        pf_json_kv_str(&k->out, "problems", pf_buf_str(&problems));
        pf_json_kv_str(&k->out, "home", k->a->p.home);
        pf_json_key(&k->out, "sites");
        pf_json_arr(&k->out);
        for (int i = 0; i < cfg->site_count; i++) site_json(k->a, &cfg->sites[i], &k->out);
        pf_json_end_arr(&k->out);
        pf_json_end_obj(&k->out);
    } else {
        fail(k, 500, "cannot read the configuration file");
    }
    free(cfg);
    pf_buf_free(&text);
    pf_buf_free(&problems);
}

/* Creates a missing site folder with a first page. */
static bool create_folder(pf_app *a, const char *root, bool php)
{
    static const char html[] = "<!doctype html>\n<html lang=\"en\">\n<meta charset=\"utf-8\">\n<title>New site</title>\n"
                               "<h1>It works</h1>\n";
    static const char code[] = "<!doctype html>\n<html lang=\"en\">\n<meta charset=\"utf-8\">\n<title>New site</title>\n"
                               "<h1>It works</h1>\n<p>PHP <?= htmlspecialchars(PHP_VERSION) ?></p>\n";
    char dir[PF_PATH_MAX], file[PF_PATH_MAX];
    bool abs = root[0] == '/' || root[0] == '\\' || (root[0] && root[1] == ':');
    if (!root[0] || !(abs ? pf_copy(dir, sizeof dir, root) : pf_fmt(dir, sizeof dir, "%s/%s", a->p.home, root))) return false;
    if (pf_is_dir(dir)) return true;
    return pf_mkdirs(dir) && pf_fmt(file, sizeof file, "%s/index.%s", dir, php ? "php" : "html") &&
           pf_write_file(file, php ? code : html, php ? sizeof code - 1 : sizeof html - 1, false);
}

static void post_site(call *k)
{
    static const char *const texts[] = {"domains", "root", "index", "fallback", "cert", "key", "jar", "java_args",
                                        "app_args", "health_path", "stop_path", "upstream"};
    static const char *const flags[] = {"enabled", "network", "https", "force_https", "listing", "livereload"};
    char section[80], old[80], err[256] = "";
    const char *name = arg(k, "name"), *original = arg(k, "original");
    pf_buf problems = {0};
    pf_ini ini;
    if (!pf_site_name_ok(name) || !pf_fmt(section, sizeof section, "site:%s", name) ||
        !pf_fmt(old, sizeof old, "site:%s", original)) {
        fail(k, 422, "the name may only contain a-z, 0-9, - and _ (up to 40 characters)");
        return;
    }
    pf_mutex_lock(&k->a->edit);
    if (!load_ini(k->a, &ini, err, sizeof err)) {
        fail(k, 422, err);
        pf_mutex_unlock(&k->a->edit);
        return;
    }
    bool rename = *original && strcmp(original, name) != 0;
    if ((!*original || rename) && pf_ini_has_section(&ini, section)) {
        fail(k, 409, "a site with this name already exists");
        goto done;
    }
    if (rename) pf_ini_remove_section(&ini, old);
    bool ok = pf_ini_set(&ini, section, "runtime", pf_json_get_str(k->body, "runtime", "static"));
    for (size_t i = 0; i < PF_COUNT(texts); i++) {
        const pf_json *v = pf_json_get(k->body, texts[i]);
        if (v && v->type == PF_J_STR && (v->str[0] || pf_ini_get(&ini, section, texts[i])))
            ok = ok && pf_ini_set(&ini, section, texts[i], v->str);
    }
    for (size_t i = 0; i < PF_COUNT(flags); i++) {
        const pf_json *v = pf_json_get(k->body, flags[i]);
        if (v && v->type == PF_J_BOOL) ok = ok && pf_ini_set(&ini, section, flags[i], v->boolean ? "on" : "off");
    }
    if (!ok) {
        fail(k, 422, "a value contains characters that are not allowed");
        goto done;
    }
    const char *runtime = pf_json_get_str(k->body, "runtime", "static");
    if (pf_json_get_bool(k->body, "create", false) && (strcmp(runtime, "php") == 0 || strcmp(runtime, "static") == 0) &&
        !create_folder(k->a, arg(k, "root"), strcmp(runtime, "php") == 0)) {
        fail(k, 422, "the folder cannot be created");
        goto done;
    }
    ok = store_ini(k->a, &ini, &problems);
    outcome(k, ok, &problems);
done:
    pf_ini_free(&ini);
    pf_mutex_unlock(&k->a->edit);
}

static void post_site_delete(call *k)
{
    char section[80], err[256] = "";
    pf_buf problems = {0};
    pf_ini ini;
    if (!pf_site_name_ok(arg(k, "name")) || !pf_fmt(section, sizeof section, "site:%s", arg(k, "name"))) {
        fail(k, 422, "invalid name");
        return;
    }
    pf_mutex_lock(&k->a->edit);
    if (!load_ini(k->a, &ini, err, sizeof err)) {
        fail(k, 422, err);
    } else {
        if (!pf_ini_remove_section(&ini, section)) {
            fail(k, 404, "there is no such site");
        } else {
            bool ok = store_ini(k->a, &ini, &problems); /* the files of the site stay */
            outcome(k, ok, &problems);
        }
        pf_ini_free(&ini);
    }
    pf_mutex_unlock(&k->a->edit);
}

/* {"values":{"server.http_port":"8081"}} */
static bool set_values(call *k, const pf_json *values)
{
    char err[256] = "";
    pf_buf problems = {0};
    pf_ini ini;
    pf_mutex_lock(&k->a->edit);
    bool ok = load_ini(k->a, &ini, err, sizeof err);
    if (!ok) {
        fail(k, 422, err);
        pf_mutex_unlock(&k->a->edit);
        return false;
    }
    for (const pf_json *v = values ? values->child : NULL; v && ok; v = v->next) {
        char section[32];
        const char *dot = v->key ? strchr(v->key, '.') : NULL;
        const char *text = v->type == PF_J_BOOL ? (v->boolean ? "on" : "off") : v->str;
        ok = dot && text && pf_copy_n(section, sizeof section, v->key, (size_t)(dot - v->key)) &&
             !pf_starts(section, "site") && !pf_ieq(dot + 1, "password_hash") && pf_ini_set(&ini, section, dot + 1, text);
    }
    if (!ok) {
        fail(k, 422, "invalid setting");
    } else {
        ok = store_ini(k->a, &ini, &problems);
        outcome(k, ok, &problems);
    }
    pf_ini_free(&ini);
    pf_mutex_unlock(&k->a->edit);
    return ok;
}

static void post_settings(call *k) { set_values(k, pf_json_get(k->body, "values")); }

static void get_settings(call *k)
{
    char err[256] = "";
    pf_ini ini;
    if (!load_ini(k->a, &ini, err, sizeof err)) {
        fail(k, 422, err);
        return;
    }
    pf_json_obj(&k->out);
    for (size_t i = 0; i < ini.count; i++) {
        const pf_ini_line *l = &ini.lines[i];
        char key[200];
        if (!l->key || pf_starts(l->section, "site:") || pf_ieq(l->key, "password_hash")) continue;
        if (pf_fmt(key, sizeof key, "%s.%s", l->section, l->key)) pf_json_kv_str(&k->out, key, l->value);
    }
    pf_json_end_obj(&k->out);
    pf_ini_free(&ini);
}

static void post_password(call *k)
{
    char hash[256] = "", err[256] = "";
    const char *next = arg(k, "password");
    pf_buf problems = {0};
    pf_ini ini;
    pf_snapshot *s = pf_app_snapshot(k->a);
    bool good = !s->cfg.admin_password[0] || pf_password_check(arg(k, "current"), s->cfg.admin_password);
    pf_app_release(k->a, s);
    if (!good) {
        fail(k, 403, "the current password is wrong");
        return;
    }
    if (*next && strlen(next) < 10) {
        fail(k, 422, "use at least 10 characters");
        return;
    }
    if (*next && !pf_password_hash(next, hash, sizeof hash)) {
        fail(k, 500, "failed");
        return;
    }
    pf_mutex_lock(&k->a->edit);
    if (!load_ini(k->a, &ini, err, sizeof err)) {
        fail(k, 422, err);
    } else {
        bool ok = pf_ini_set(&ini, "admin", "password_hash", hash) && store_ini(k->a, &ini, &problems);
        outcome(k, ok, &problems);
        pf_ini_free(&ini);
    }
    pf_mutex_unlock(&k->a->edit);
}

/* ---- ports and hosts --------------------------------------------------------------------------- */
static void get_ports(call *k)
{
    pf_app *a = k->a;
    pf_snapshot *s = pf_app_snapshot(a);
    pf_mutex_lock(&a->lock);
    bool http = a->http != NULL, https = a->https_up;
    uint16_t admin = a->admin_port;
    pf_mutex_unlock(&a->lock);
    pf_svc_state db = pf_db_state(a->db);
    pf_json_arr(&k->out);
    pf_port_report(&k->out, "HTTP", "server.http_port", s->cfg.http_port, http);
    if (s->cfg.https) pf_port_report(&k->out, "HTTPS", "server.https_port", s->cfg.https_port, https);
    pf_port_report(&k->out, "MariaDB", "database.port", s->cfg.db_port, db == PF_SVC_RUNNING || db == PF_SVC_STOPPING);
    pf_port_report(&k->out, "Panel", "admin.port", s->cfg.admin_port, admin == s->cfg.admin_port);
    pf_json_end_arr(&k->out);
    pf_app_release(a, s);
}

/* One click: move the service to the next free port and start it there. */
static void post_remap(call *k)
{
    const char *setting = arg(k, "setting");
    pf_snapshot *s = pf_app_snapshot(k->a);
    uint16_t port = strcmp(setting, "server.http_port") == 0    ? s->cfg.http_port
                    : strcmp(setting, "server.https_port") == 0 ? s->cfg.https_port
                    : strcmp(setting, "database.port") == 0     ? s->cfg.db_port
                    : strcmp(setting, "admin.port") == 0        ? s->cfg.admin_port
                                                                : (uint16_t)0;
    pf_app_release(k->a, s);
    int64_t wanted = pf_json_get_int(k->body, "port", 0);
    uint16_t next = wanted > 0 && wanted < 65536 ? (uint16_t)wanted : port ? pf_port_suggest(port) : (uint16_t)0;
    if (!port || !next) {
        fail(k, 422, port ? "no free port was found" : "unknown setting");
        return;
    }
    char text[96];
    pf_fmt(text, sizeof text, "{\"%s\":\"%u\"}", setting, (unsigned)next);
    pf_json *values = pf_json_parse(text, strlen(text));
    bool ok = set_values(k, values);
    pf_json_free(values);
    if (!ok) return;
    k->out.len = 0;
    pf_json_obj(&k->out);
    pf_json_kv_bool(&k->out, "ok", true);
    pf_json_kv_int(&k->out, "port", next);
    pf_json_end_obj(&k->out);
}

static void hosts_state(call *k, bool ok, const char *message)
{
    pf_buf names = {0}, args = {0};
    pf_snapshot *s = pf_app_snapshot(k->a);
    pf_hosts_names(&s->cfg, &names);
    pf_app_release(k->a, s);
#ifdef _WIN32
    pf_buf_printf(&args, "portforge hosts apply --home \"%s\"", k->a->p.home);
#else
    pf_buf_printf(&args, "sudo portforge hosts apply --home '%s'", k->a->p.home);
#endif
    pf_json_obj(&k->out);
    pf_json_kv_bool(&k->out, "ok", ok);
    pf_json_kv_str(&k->out, "path", k->a->p.hosts);
    pf_json_kv_str(&k->out, "names", pf_buf_str(&names));
    pf_json_kv_bool(&k->out, "current", pf_hosts_current(k->a->p.hosts, pf_buf_str(&names)));
    pf_json_kv_str(&k->out, "command", pf_buf_str(&args));
    pf_json_kv_str(&k->out, "message", message);
    pf_json_end_obj(&k->out);
    pf_buf_free(&names);
    pf_buf_free(&args);
}

static void get_hosts(call *k) { hosts_state(k, true, ""); }

static void post_hosts(call *k)
{
    char err[512] = "";
    pf_buf names = {0}, args = {0};
    pf_snapshot *s = pf_app_snapshot(k->a);
    pf_hosts_names(&s->cfg, &names);
    pf_app_release(k->a, s);
    pf_hosts_result r = pf_hosts_apply(k->a->p.hosts, k->a->p.backups, pf_buf_str(&names), err, sizeof err);
    if (r == PF_HOSTS_DENIED) {
        /* Windows asks the user; the core itself never gains these rights. */
        pf_buf_printf(&args, "hosts apply --home \"%s\"", k->a->p.home);
        if (pf_run_elevated(pf_buf_str(&args)) && pf_hosts_current(k->a->p.hosts, pf_buf_str(&names))) r = PF_HOSTS_OK;
    }
    pf_buf_free(&names);
    pf_buf_free(&args);
    bool ok = r == PF_HOSTS_OK || r == PF_HOSTS_UNCHANGED;
    if (r == PF_HOSTS_OK) pf_log(PF_INFO, "hosts", "the hosts file was updated");
    hosts_state(k, ok, ok ? "" : err);
}

/* ---- logs ------------------------------------------------------------------------------------------ */
static void get_logs(call *k)
{
    char level[16], source[64];
    pf_level min = PF_DEBUG;
    query_arg(k, "level", level, sizeof level);
    query_arg(k, "source", source, sizeof source);
    if (level[0]) pf_level_parse(level, &min);
    pf_log_query(query_int(k, "since"), min, source, 500, &k->out);
}

static void get_traffic(call *k)
{
    char site[64];
    query_arg(k, "site", site, sizeof site);
    pf_traffic_query(query_int(k, "since"), site, (int)(query_int(k, "min") % 1000), 200, &k->out);
}

static void get_history(call *k) { pf_sup_history_json(k->a->sup, &k->out); }

static void get_crash(call *k)
{
    char name[128], path[PF_PATH_MAX];
    query_arg(k, "name", name, sizeof name);
    bool ok = pf_ends_i(name, ".json") && name[0] != '.';
    for (const char *p = name; *p; p++)
        ok = ok && ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' || *p == '.');
    ok = ok && pf_fmt(path, sizeof path, "%s/%s", k->a->p.crashes, name) && pf_read_file(path, 1 << 20, &k->out);
    if (!ok) fail(k, 404, "there is no such report");
}

/* ---- database ----------------------------------------------------------------------------------------- */
static void get_db(call *k)
{
    pf_json_obj(&k->out);
    pf_json_key(&k->out, "status");
    pf_db_status_json(k->a->db, &k->out);
    pf_json_key(&k->out, "backups");
    pf_db_backups_json(k->a->db, &k->out);
    pf_json_end_obj(&k->out);
}

static void db_answer(call *k, bool ok, const char *err)
{
    if (!ok) fail(k, 409, err);
}

static void get_db_health(call *k)
{
    char err[512];
    db_answer(k, pf_db_health(k->a->db, &k->out, err, sizeof err), err);
}

static void get_db_schemas(call *k)
{
    char err[512];
    db_answer(k, pf_db_schemas(k->a->db, &k->out, err, sizeof err), err);
}

static void get_db_tables(call *k)
{
    char err[512], schema[260];
    query_arg(k, "schema", schema, sizeof schema);
    db_answer(k, pf_db_tables(k->a->db, schema, &k->out, err, sizeof err), err);
}

static void get_db_rows(call *k)
{
    char err[512], schema[260], table[260];
    query_arg(k, "schema", schema, sizeof schema);
    query_arg(k, "table", table, sizeof table);
    db_answer(k, pf_db_rows(k->a->db, schema, table, query_int(k, "offset"), &k->out, err, sizeof err), err);
}

static void post_db_query(call *k)
{
    char err[512];
    const char *sql = arg(k, "sql");
    bool write = pf_json_get_bool(k->body, "write", false);
    if (!*sql) {
        fail(k, 422, "the query is empty");
        return;
    }
    if (write) pf_log(PF_INFO, "database", "query with write access from the panel");
    db_answer(k, pf_db_query(k->a->db, arg(k, "schema"), sql, write, &k->out, err, sizeof err), err);
}

static void post_db_backup(call *k)
{
    char name[128], err[512];
    if (!pf_db_backup(k->a->db, "manual", name, sizeof name, err, sizeof err)) {
        fail(k, 409, err);
        return;
    }
    pf_json_obj(&k->out);
    pf_json_kv_bool(&k->out, "ok", true);
    pf_json_kv_str(&k->out, "name", name);
    pf_json_end_obj(&k->out);
}

static void post_db_restore(call *k)
{
    char err[512];
    if (pf_db_restore(k->a->db, arg(k, "name"), err, sizeof err)) done(k);
    else fail(k, 409, err);
}

static void post_db_rebuild(call *k)
{
    char err[PF_PATH_MAX + 1024];
    if (pf_db_rebuild(k->a->db, arg(k, "name"), err, sizeof err)) done(k);
    else fail(k, 409, err);
}

static void post_db_backup_delete(call *k)
{
    if (pf_db_backup_delete(k->a->db, arg(k, "name"))) done(k);
    else fail(k, 404, "there is no such backup");
}

static void post_db_check(call *k)
{
    char err[512];
    pf_buf report = {0};
    if (pf_db_check_tables(k->a->db, &report, err, sizeof err)) {
        pf_json_obj(&k->out);
        pf_json_kv_bool(&k->out, "ok", true);
        pf_json_kv_str(&k->out, "report", pf_buf_str(&report));
        pf_json_end_obj(&k->out);
    } else {
        fail(k, 409, err);
    }
    pf_buf_free(&report);
}

static void post_db_rescue(call *k)
{
    pf_db_rescue(k->a->db, (int)pf_json_get_int(k->body, "level", 0));
    done(k);
}

static void post_db_credentials(call *k)
{
    char user[64], password[128];
    pf_snapshot *s = pf_app_snapshot(k->a);
    if (pf_db_credentials(k->a->db, user, sizeof user, password, sizeof password)) {
        pf_json_obj(&k->out);
        pf_json_kv_str(&k->out, "host", "127.0.0.1");
        pf_json_kv_int(&k->out, "port", s->cfg.db_port);
        pf_json_kv_str(&k->out, "user", user);
        pf_json_kv_str(&k->out, "password", password);
        pf_json_end_obj(&k->out);
    } else {
        fail(k, 404, "the database has not been set up yet; start it once");
    }
    pf_app_release(k->a, s);
}

/* ---- configuration editor ---------------------------------------------------------------------------------- */
static const char *config_path(const pf_app *a, const char *file)
{
    if (strcmp(file, "portforge") == 0) return a->p.ini;
    if (strcmp(file, "mysql") == 0) return a->p.my_ini;
    if (strcmp(file, "php") == 0) return a->p.php_ini;
    return NULL;
}

/* The editor never shows the password hash, and puts it back when saving. */
static void swap_hash(const char *in, size_t len, const char *from, const char *to, pf_buf *out)
{
    char err[128];
    pf_ini ini;
    const char *v = NULL;
    if (pf_ini_parse(&ini, in, len, err, sizeof err)) {
        v = pf_ini_get(&ini, "admin", "password_hash");
        if (v && *v && (!from || strcmp(v, from) == 0) && pf_ini_set(&ini, "admin", "password_hash", to)) pf_ini_write(&ini, out);
        else v = NULL;
        pf_ini_free(&ini);
    }
    if (!v) pf_buf_put(out, in, len);
}

static bool read_config(pf_app *a, const char *file, const char *version, pf_buf *out)
{
    const char *path = config_path(a, file);
    pf_buf raw = {0};
    bool ok = path != NULL;
    if (ok && *version) {
        ok = pf_conf_read_version(path, a->p.history, version, &raw);
    } else if (ok && pf_exists(path)) {
        ok = pf_read_file(path, PF_CONF_MAX, &raw);
    } else if (ok && strcmp(file, "mysql") == 0) {
        pf_db_tools t;
        pf_db_get_tools(a->db, &t);
        pf_db_default_conf(pf_db_get_opts(a->db), t.mysql, &raw);
    } else if (ok) {
        pf_app_default_php_ini(a, &raw);
    }
    if (ok) swap_hash(pf_buf_str(&raw), raw.len, NULL, MASK, out);
    pf_buf_free(&raw);
    return ok && pf_buf_reserve(out, 0);
}

static void get_config(call *k)
{
    char file[32], version[32];
    pf_buf text = {0};
    query_arg(k, "file", file, sizeof file);
    query_arg(k, "version", version, sizeof version);
    if (!read_config(k->a, file, version, &text)) {
        fail(k, 404, "there is no such file or version");
    } else {
        pf_json_obj(&k->out);
        pf_json_kv_str(&k->out, "path", config_path(k->a, file));
        pf_json_key(&k->out, "text");
        pf_json_str_n(&k->out, text.data, text.len);
        pf_json_key(&k->out, "versions");
        pf_conf_versions_json(config_path(k->a, file), k->a->p.history, &k->out);
        pf_json_end_obj(&k->out);
    }
    pf_buf_free(&text);
}

static bool save_config(call *k, const char *file, const char *text, size_t len, bool dry, pf_buf *problems)
{
    pf_app *a = k->a;
    bool ok;
    if (strcmp(file, "portforge") == 0) {
        pf_buf full = {0};
        pf_snapshot *s = pf_app_snapshot(a);
        swap_hash(text, len, MASK, s->cfg.admin_password, &full);
        pf_app_release(a, s);
        if (dry) {
            pf_config *cfg = malloc(sizeof *cfg);
            ok = cfg && pf_config_parse(cfg, pf_buf_str(&full), full.len, problems);
            free(cfg);
        } else {
            pf_mutex_lock(&a->edit);
            ok = pf_app_save_config(a, pf_buf_str(&full), full.len, problems);
            pf_mutex_unlock(&a->edit);
        }
        pf_buf_free(&full);
        return ok;
    }
    char tmp[PF_PATH_MAX], tag[17];
    if (dry) {
        ok = pf_random_hex(tag, sizeof tag, 8) && pf_fmt(tmp, sizeof tmp, "%s/check-%s.ini", a->p.tmp, tag) &&
             pf_write_file(tmp, text, len, true);
        if (!ok) pf_buf_puts(problems, "cannot write a temporary file\n");
        pf_db_tools t;
        pf_db_get_tools(a->db, &t);
        pf_mutex_lock(&a->change);
        char php[PF_PATH_MAX];
        pf_copy(php, sizeof php, a->php_opts.program);
        pf_mutex_unlock(&a->change);
        if (ok && strcmp(file, "mysql") == 0) {
            if (!t.found) pf_buf_puts(problems, "no database server is installed, so the file cannot be checked\n");
            ok = t.found && pf_db_check_conf(&t, tmp, problems);
        } else if (ok) {
            if (!php[0]) pf_buf_puts(problems, "PHP is not installed, so the file cannot be checked\n");
            ok = php[0] && pf_php_check_ini(php, tmp, problems);
        }
        pf_remove(tmp);
        return ok;
    }
    if (strcmp(file, "php") == 0) return pf_app_save_php_ini(a, text, len, problems);
    if (!pf_conf_archive(a->p.my_ini, a->p.history)) {
        pf_buf_puts(problems, "the current version cannot be archived\n");
        return false;
    }
    return pf_db_apply_conf(a->db, text, len, problems);
}

/* {"file","text"} to save, plus "check":true to only validate, or
 * {"file","version"} to go back. */
static void post_config(call *k)
{
    const char *file = arg(k, "file"), *version = arg(k, "version");
    pf_buf problems = {0}, text = {0};
    if (!config_path(k->a, file)) {
        fail(k, 404, "there is no such file");
        return;
    }
    if (*version ? !read_config(k->a, file, version, &text) : !pf_buf_puts(&text, arg(k, "text"))) {
        pf_buf_free(&text);
        fail(k, 404, "there is no such version");
        return;
    }
    bool dry = pf_json_get_bool(k->body, "check", false);
    bool ok = save_config(k, file, pf_buf_str(&text), text.len, dry, &problems);
    if (!dry) pf_log(ok ? PF_INFO : PF_WARN, "config", "%s %s", file, ok ? (*version ? "rolled back" : "saved") : "was not accepted");
    outcome(k, ok, &problems);
    pf_buf_free(&text);
}

/* ---- dispatch --------------------------------------------------------------------------------------------------- */
static const struct {
    const char *path;
    bool post, open; /* open: no session needed */
    void (*fn)(call *);
} ROUTES[] = {
    {"/api/session", false, true, get_session},
    {"/api/login", true, true, post_login},
    {"/api/logout", true, false, post_logout},
    {"/api/status", false, false, get_status},
    {"/api/service", true, false, post_service},
    {"/api/shutdown", true, false, post_shutdown},
    {"/api/sites", false, false, get_sites},
    {"/api/sites", true, false, post_site},
    {"/api/sites/delete", true, false, post_site_delete},
    {"/api/settings", false, false, get_settings},
    {"/api/settings", true, false, post_settings},
    {"/api/password", true, false, post_password},
    {"/api/ports", false, false, get_ports},
    {"/api/ports", true, false, post_remap},
    {"/api/hosts", false, false, get_hosts},
    {"/api/hosts", true, false, post_hosts},
    {"/api/logs", false, false, get_logs},
    {"/api/traffic", false, false, get_traffic},
    {"/api/history", false, false, get_history},
    {"/api/crash", false, false, get_crash},
    {"/api/config", false, false, get_config},
    {"/api/config", true, false, post_config},
    {"/api/db", false, false, get_db},
    {"/api/db/health", false, false, get_db_health},
    {"/api/db/schemas", false, false, get_db_schemas},
    {"/api/db/tables", false, false, get_db_tables},
    {"/api/db/rows", false, false, get_db_rows},
    {"/api/db/query", true, false, post_db_query},
    {"/api/db/backup", true, false, post_db_backup},
    {"/api/db/restore", true, false, post_db_restore},
    {"/api/db/backup/delete", true, false, post_db_backup_delete},
    {"/api/db/check", true, false, post_db_check},
    {"/api/db/rescue", true, false, post_db_rescue},
    {"/api/db/rebuild", true, false, post_db_rebuild},
    {"/api/db/credentials", true, false, post_db_credentials},
};

static bool same_origin(const call *k)
{
    const char *site = pf_request_header(k->req, "Sec-Fetch-Site"), *origin = pf_request_header(k->req, "Origin");
    if (site && !pf_ieq(site, "same-origin") && !pf_ieq(site, "none")) return false;
    if (!origin) return true;
    const char *host = pf_request_header(k->req, "Host");
    const char *scheme = pf_conn_is_tls(k->c) ? "https://" : "http://";
    return host && pf_starts(origin, scheme) && pf_ieq(origin + strlen(scheme), host);
}

static bool cookie_token(const pf_request *req, char *out, size_t cap)
{
    const char *p = pf_request_header(req, "Cookie");
    while (p && *p) {
        while (*p == ' ' || *p == ';') p++;
        size_t n = strcspn(p, ";");
        if (n > 11 && memcmp(p, "pf_session=", 11) == 0) return pf_copy_n(out, cap, p + 11, n - 11);
        p += n;
    }
    return false;
}

static void authenticate(call *k)
{
    const char *header = pf_request_header(k->req, "X-PortForge-Token");
    char token[80];
    if (header) {
        k->cli = pf_conn_is_loopback(k->c) && strlen(header) == 64 && pf_const_eq(header, k->a->control, 64);
        return;
    }
    if (cookie_token(k->req, token, sizeof token) && !pf_auth_check(k->a->auth, token, &k->session)) k->session.token[0] = 0;
}

static void dispatch(call *k)
{
    const pf_request *req = k->req;
    bool post = req->method == PF_POST, known = false;
    for (size_t i = 0; i < PF_COUNT(ROUTES); i++) {
        if (strlen(ROUTES[i].path) != req->path_len || memcmp(ROUTES[i].path, req->target, req->path_len) != 0) continue;
        known = true;
        if (ROUTES[i].post != post || (!post && req->method != PF_GET)) continue;
        if (!same_origin(k)) {
            fail(k, 403, "requests from other sites are refused");
            return;
        }
        if (!ROUTES[i].open && !k->cli && !k->session.token[0]) {
            fail(k, 401, "please sign in");
            return;
        }
        if (post) {
            const char *type = pf_request_header(req, "Content-Type");
            const char *csrf = pf_request_header(req, "X-CSRF-Token");
            pf_buf raw = {0};
            int st = 0;
            if (!type || !pf_ieq_n(type, "application/json", 16)) {
                fail(k, 415, "expected application/json");
                return;
            }
            if (!ROUTES[i].open && !k->cli && (!csrf || strlen(csrf) != 64 || !pf_const_eq(csrf, k->session.csrf, 64))) {
                fail(k, 403, "the CSRF token is missing or wrong");
                return;
            }
            if (pf_body_read_all(k->c, &raw, BODY_MAX, &st)) k->body = pf_json_parse(pf_buf_str(&raw), raw.len);
            pf_buf_free(&raw);
            if (!k->body || k->body->type != PF_J_OBJ) {
                fail(k, st ? st : 400, "the request is not a JSON object");
                return;
            }
        }
        ROUTES[i].fn(k);
        return;
    }
    fail(k, known ? 405 : 404, known ? "method not allowed" : "not found");
}

static void send_asset(pf_conn *c, const pf_request *req)
{
    size_t n = req->path_len;
    const char *path = req->target;
    if (n == 1) {
        path = "/index.html";
        n = strlen(path);
    }
    for (const pf_asset *f = pf_panel_assets; f->path; f++) {
        char tag[16];
        if (strlen(f->path) != n || memcmp(f->path, path, n) != 0) continue;
        if (req->method != PF_GET && req->method != PF_HEAD) {
            pf_resp_error(c, 405, NULL);
            return;
        }
        pf_fmt(tag, sizeof tag, "\"%08x\"", (unsigned)pf_crc32(0, f->data, f->size));
        const char *have = pf_request_header(req, "If-None-Match");
        bool same = have && strcmp(have, tag) == 0;
        pf_resp_begin(c, same ? 304 : 200);
        security_headers(c);
        pf_resp_header(c, "Cache-Control", "no-cache");
        pf_resp_header(c, "ETag", tag);
        if (!same) pf_resp_header(c, "Content-Type", pf_mime_type(f->path));
        if (pf_resp_start(c, same ? 0 : (int64_t)f->size) && !same) pf_resp_write(c, f->data, f->size);
        pf_resp_finish(c);
        return;
    }
    pf_resp_error(c, 404, NULL);
}

void pf_api_handle(void *ctx, pf_conn *c, pf_request *req)
{
    if (!pf_ip_is_private(pf_conn_ip(c))) { /* a forwarded port must not expose the panel */
        pf_resp_error(c, 403, "The control panel only answers devices in your own network.");
        return;
    }
    if (strcmp(req->host, "localhost") != 0 && !pf_http_host_is_ip(req->host)) {
        pf_resp_error(c, 421, "Open the panel through localhost or an IP address.");
        return;
    }
    if (!pf_starts(req->target, "/api/")) {
        send_asset(c, req);
        return;
    }
    call k;
    memset(&k, 0, sizeof k);
    k.a = ctx;
    k.c = c;
    k.req = req;
    k.status = 200;
    authenticate(&k);
    dispatch(&k);
    if (k.out.failed) {
        pf_buf_free(&k.out);
        fail(&k, 500, "the answer is too large");
    }
    pf_resp_begin(c, k.status);
    security_headers(c);
    pf_resp_header(c, "Content-Type", "application/json; charset=utf-8");
    pf_resp_header(c, "Cache-Control", "no-store");
    if (k.cookie) pf_resp_header(c, "Set-Cookie", k.cookie);
    if (pf_resp_start(c, (int64_t)k.out.len)) pf_resp_write(c, pf_buf_str(&k.out), k.out.len);
    pf_resp_finish(c);
    free(k.cookie);
    pf_json_free(k.body);
    pf_buf_free(&k.out);
}
