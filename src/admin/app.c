#include "admin/app.h"

#include "debug/tail.h"
#include "net/confstore.h"
#include "portforge/version.h"
#include "supervisor/ports.h"

#include <stdlib.h>
#include <string.h>

/* ---- folders ---------------------------------------------------------------------- */
bool pf_app_find_home(const char *home, char *out, size_t cap)
{
    char exe[PF_PATH_MAX], dir[PF_PATH_MAX], marker[PF_PATH_MAX];
    if (home && *home) {
        pf_mkdirs(home);
        return pf_realpath(home, out, cap);
    }
    if (pf_getenv("PORTFORGE_HOME", out, cap) && out[0]) return pf_app_find_home(out, dir, sizeof dir) && pf_copy(out, cap, dir);
    if (pf_exe_path(exe, sizeof exe)) {
        pf_dirname(exe, dir, sizeof dir);
        if (pf_fmt(marker, sizeof marker, "%s/portforge.portable", dir) && pf_exists(marker)) return pf_copy(out, cap, dir);
    }
    return pf_default_home(out, cap);
}

bool pf_app_paths(const char *home, pf_paths *p)
{
    memset(p, 0, sizeof *p);
    const struct {
        char *out;
        const char *rel;
    } all[] = {
        {p->config, "config"}, {p->ini, "config/portforge.ini"}, {p->my_ini, "config/my.ini"},
        {p->php_ini, "config/php.ini"}, {p->history, "config/history"}, {p->sites, "sites"},
        {p->certs, "data/certs"}, {p->private_dir, "data/private"}, {p->db_data, "data/mariadb"},
        {p->logs, "logs"}, {p->crashes, "logs/crashes"}, {p->run, "run"}, {p->tmp, "run/tmp"},
        {p->sessions, "run/sessions"}, {p->backups, "backups"}, {p->runtimes.dir[0], "runtimes"}, {p->token, "run/control.token"},
    };
    bool ok = pf_copy(p->home, sizeof p->home, home);
    for (size_t i = 0; i < PF_COUNT(all); i++) ok = ok && pf_fmt(all[i].out, PF_PATH_MAX, "%s/%s", home, all[i].rel);
    char exe[PF_PATH_MAX], dir[PF_PATH_MAX];
    if (pf_exe_path(exe, sizeof exe)) {
        pf_dirname(exe, dir, sizeof dir);
        ok = ok && pf_fmt(p->runtimes.dir[1], PF_PATH_MAX, "%s/runtimes", dir);
    }
    if (!pf_getenv("PORTFORGE_HOSTS_FILE", p->hosts, sizeof p->hosts)) pf_hosts_path(p->hosts, sizeof p->hosts);
    return ok;
}

static bool is_absolute(const char *p) { return p[0] == '/' || p[0] == '\\' || (p[0] && p[1] == ':'); }

static void absolute(const pf_paths *p, char *path)
{
    char tmp[PF_PATH_MAX];
    if (!path[0] || is_absolute(path)) return;
    if (pf_fmt(tmp, sizeof tmp, "%s/%s", p->home, path)) pf_copy(path, PF_PATH_MAX, tmp);
}

void pf_app_absolute(const pf_paths *p, pf_config *cfg)
{
    absolute(p, cfg->php_cgi);
    absolute(p, cfg->java);
    absolute(p, cfg->db_dir);
    for (int i = 0; i < cfg->site_count; i++) {
        absolute(p, cfg->sites[i].root);
        absolute(p, cfg->sites[i].cert);
        absolute(p, cfg->sites[i].key);
        absolute(p, cfg->sites[i].jar);
    }
}

/* ---- snapshots ---------------------------------------------------------------------- */
pf_snapshot *pf_app_snapshot(pf_app *a)
{
    pf_mutex_lock(&a->lock);
    pf_snapshot *s = a->snap;
    s->refs++;
    pf_mutex_unlock(&a->lock);
    return s;
}

void pf_app_release(pf_app *a, pf_snapshot *s)
{
    pf_mutex_lock(&a->lock);
    bool last = --s->refs == 0;
    pf_mutex_unlock(&a->lock);
    if (last) free(s);
}

/* ---- first run ----------------------------------------------------------------------- */
static const char WELCOME[] =
    "<!doctype html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
    "<meta name=\"viewport\" content=\"width=device-width\">\n<title>PortForge is running</title>\n"
    "<style>:root{color-scheme:light dark}body{font:17px/1.6 system-ui,sans-serif;max-width:38rem;"
    "margin:18vh auto 0;padding:0 1.5rem}</style>\n</head>\n<body>\n<h1>PortForge is running</h1>\n"
    "<p>This page is <code>sites/default/index.html</code>. Replace it with your project, or add another site in the "
    "control panel.</p>\n<p><a href=\"info.php\">PHP information</a></p>\n</body>\n</html>\n";
static const char INFO[] = "<?php\nphpinfo();\n";

void pf_app_default_php_ini(pf_app *a, pf_buf *out)
{
    pf_buf_puts(out, "; PHP settings for development, managed by PortForge.\n"
                     "; Change them in the control panel: PHP itself checks new versions first.\n\n"
                     "[PHP]\n"
                     "error_reporting = E_ALL\n"
                     "display_errors = On\n"
                     "display_startup_errors = On\n"
                     "; Errors go to the PortForge log viewer.\n"
                     "log_errors = On\n"
                     "html_errors = On\n"
                     "expose_php = Off\n"
                     "memory_limit = 256M\n"
                     "max_execution_time = 60\n"
                     "post_max_size = 64M\n"
                     "upload_max_filesize = 64M\n"
                     "allow_url_include = Off\n"
                     "cgi.fix_pathinfo = 1\n"
                     "default_charset = \"UTF-8\"\n"
                     "date.timezone = \"UTC\"\n"
                     "session.cookie_httponly = 1\n"
                     "session.use_strict_mode = 1\n");
    pf_buf_printf(out, "session.save_path = \"%s\"\n", a->p.sessions);
#ifdef _WIN32
    /* Distributions on other systems switch their extensions on themselves. */
    static const char *const wanted[] = {"curl", "fileinfo", "gd", "intl", "mbstring", "exif", "mysqli",
                                          "openssl", "pdo_mysql", "pdo_sqlite", "sqlite3", "zip"};
    char dir[PF_PATH_MAX], dll[PF_PATH_MAX];
    if (a->php_opts.program[0]) {
        pf_dirname(a->php_opts.program, dir, sizeof dir);
        pf_buf_puts(out, "\nextension_dir = \"ext\"\n");
        for (size_t i = 0; i < PF_COUNT(wanted); i++)
            if (pf_fmt(dll, sizeof dll, "%s/ext/php_%s.dll", dir, wanted[i]) && pf_exists(dll))
                pf_buf_printf(out, "extension = %s\n", wanted[i]);
    }
#endif
}

static bool first_run(pf_app *a, char *err, size_t err_len)
{
    const char *const dirs[] = {a->p.config, a->p.history, a->p.sites, a->p.certs, a->p.private_dir, a->p.logs,
                                a->p.crashes, a->p.run, a->p.tmp, a->p.sessions, a->p.backups, a->p.runtimes.dir[0]};
    for (size_t i = 0; i < PF_COUNT(dirs); i++)
        if (!pf_mkdirs(dirs[i])) {
            pf_fmt(err, err_len, "cannot create the folder %s", dirs[i]);
            return false;
        }
    if (pf_exists(a->p.ini)) return true;
    char dir[PF_PATH_MAX], path[PF_PATH_MAX];
    if (pf_fmt(dir, sizeof dir, "%s/default", a->p.sites) && !pf_exists(dir) && pf_mkdirs(dir)) {
        if (pf_fmt(path, sizeof path, "%s/index.html", dir)) pf_write_file(path, WELCOME, sizeof WELCOME - 1, false);
        if (pf_fmt(path, sizeof path, "%s/info.php", dir)) pf_write_file(path, INFO, sizeof INFO - 1, false);
    }
    if (pf_write_file(a->p.ini, PF_DEFAULT_CONFIG, strlen(PF_DEFAULT_CONFIG), true)) return true;
    pf_fmt(err, err_len, "cannot write %s", a->p.ini);
    return false;
}

/* ---- the web server --------------------------------------------------------------------- */
static void add_domain(void *ctx, const char *d)
{
    pf_buf *b = ctx;
    if (pf_ieq(d, "localhost")) return; /* always included */
    pf_buf_putc(b, ',');
    pf_buf_puts(b, d);
}

static void sign_file(pf_buf *sig, const char *path)
{
    pf_statinfo st;
    pf_buf_printf(sig, "|%s@%lld", path, pf_stat(path, &st) ? (long long)st.mtime_ns : 0LL);
}

static pf_tls *web_tls(pf_app *a, const pf_config *cfg, const char *cert, const char *key, const char *names)
{
    char err[256];
    pf_tls *t = pf_tls_create(err, sizeof err);
    if (!t || !pf_tls_add_cert(t, cert, key, names, err, sizeof err)) {
        pf_log(PF_ERROR, "https", "%s", err);
        pf_tls_free(t);
        return NULL;
    }
    (void)a;
    for (int i = 0; i < cfg->site_count; i++) {
        const pf_site *s = &cfg->sites[i];
        if (s->enabled && s->https && s->cert[0] && !pf_tls_add_cert(t, s->cert, s->key, s->domains, err, sizeof err))
            pf_log(PF_ERROR, "https", "certificate of site %s: %s", s->name, err);
    }
    return t;
}

static void http_stop(pf_app *a)
{
    pf_mutex_lock(&a->lock);
    pf_server *s = a->http;
    a->http = NULL;
    a->https_up = false;
    pf_mutex_unlock(&a->lock);
    pf_server_stop(s, 5000);
    pf_tls_free(a->http_tls);
    a->http_tls = NULL;
    free(a->http_sig);
    a->http_sig = NULL;
}

static bool listen_all(pf_server *s, const pf_config *cfg, uint16_t port, bool tls, char *err, size_t err_len)
{
    pf_neterr e = PF_NET_OK;
    const char *main_ip = cfg->lan ? cfg->lan_bind : "127.0.0.1";
    if (!pf_server_listen(s, main_ip, port, tls, &e, NULL)) {
        pf_port_explain(port, e, err, err_len);
        return false;
    }
    bool wildcard = strcmp(main_ip, "0.0.0.0") == 0 || strcmp(main_ip, "::") == 0;
    if (!wildcard && !pf_starts(main_ip, "127.")) pf_server_listen(s, "127.0.0.1", port, tls, &e, NULL);
    /* Browsers try ::1 first for "localhost". IPv6 may be switched off. */
    if (strcmp(main_ip, "::") != 0 && strcmp(main_ip, "::1") != 0) pf_server_listen(s, "::1", port, tls, &e, NULL);
    return true;
}

/* Starts, restarts or leaves the web server alone, whatever the configuration
 * needs. Called with a->change held. */
static bool http_apply(pf_app *a, const pf_config *cfg, bool force)
{
    char cert[PF_PATH_MAX] = "", key[PF_PATH_MAX] = "", err[512] = "";
    pf_buf sig = {0}, names = {0};
    bool tls_wanted = cfg->https && pf_tls_available();
    pf_buf_printf(&sig, "%d|%s|%u|%u|%d|%d|%lld", cfg->lan, cfg->lan ? cfg->lan_bind : "", (unsigned)cfg->http_port,
                  (unsigned)cfg->https_port, tls_wanted, cfg->workers, (long long)cfg->max_body);
    if (tls_wanted) {
        pf_buf_puts(&names, "localhost,127.0.0.1,::1");
        for (int i = 0; i < cfg->site_count; i++) {
            const pf_site *s = &cfg->sites[i];
            if (!s->enabled || !s->https) continue;
            if (s->cert[0]) {
                pf_buf_printf(&sig, "|%s", s->domains);
                sign_file(&sig, s->cert);
                sign_file(&sig, s->key);
            } else {
                pf_each_item(s->domains, add_domain, &names);
            }
        }
        if (!pf_tls_local_cert(a->p.certs, pf_buf_str(&names), cert, key, sizeof cert, err, sizeof err)) {
            pf_log(PF_ERROR, "https", "cannot create the local certificate: %s", err);
            tls_wanted = false;
        }
        sign_file(&sig, cert);
    }
    pf_mutex_lock(&a->lock);
    bool up = a->http != NULL, want = a->http_want;
    pf_mutex_unlock(&a->lock);
    if (!want || (up && !force && a->http_sig && strcmp(a->http_sig, pf_buf_str(&sig)) == 0)) {
        if (!want && up) http_stop(a);
        pf_buf_free(&sig);
        pf_buf_free(&names);
        return true;
    }
    if (up) http_stop(a);

    pf_server_opts o;
    pf_server_defaults(&o);
    if (cfg->workers > 0) o.workers = cfg->workers;
    o.max_body = cfg->max_body;
    o.handler = pf_web_handle;
    o.done = pf_web_done;
    o.ctx = a;
    if (tls_wanted) a->http_tls = web_tls(a, cfg, cert, key, pf_buf_str(&names));
    o.tls = a->http_tls;
    pf_server *s = pf_server_create(&o);
    bool ok = s && listen_all(s, cfg, cfg->http_port, false, err, sizeof err), https = false;
    if (ok && o.tls) {
        https = listen_all(s, cfg, cfg->https_port, true, err, sizeof err);
        if (!https) pf_log(PF_ERROR, "https", "HTTPS is off: %s", err);
    }
    ok = ok && pf_server_start(s);
    if (ok) {
        a->http_sig = pf_strdup(pf_buf_str(&sig));
        pf_log(PF_INFO, "http", "listening on %s, port %u%s", cfg->lan ? "the network" : "this computer only",
               (unsigned)cfg->http_port, https ? " and HTTPS" : "");
    } else {
        if (!err[0]) pf_copy(err, sizeof err, "the web server could not start");
        pf_log(PF_ERROR, "http", "%s", err);
        pf_server_stop(s, 0);
        s = NULL;
        pf_tls_free(a->http_tls);
        a->http_tls = NULL;
    }
    pf_mutex_lock(&a->lock);
    a->http = s;
    a->https_up = https;
    pf_copy(a->http_error, sizeof a->http_error, ok && (https || !tls_wanted) ? "" : err);
    pf_mutex_unlock(&a->lock);
    pf_buf_free(&sig);
    pf_buf_free(&names);
    return ok;
}

/* ---- the control panel's own server --------------------------------------------------------- */
static void write_control_file(pf_app *a)
{
    pf_buf b = {0};
    pf_buf_printf(&b, "127.0.0.1 %u %s\n", (unsigned)a->admin_port, a->control);
    if (!pf_write_file(a->p.token, b.data, b.len, true)) pf_log(PF_WARN, "panel", "cannot write %s", a->p.token);
    pf_buf_free(&b);
}

static void admin_stop(pf_app *a)
{
    pf_mutex_lock(&a->lock);
    pf_server *s = a->admin;
    a->admin = NULL;
    pf_mutex_unlock(&a->lock);
    pf_server_stop(s, 2000);
    pf_tls_free(a->admin_tls);
    a->admin_tls = NULL;
}

/* Plain HTTP stays on this computer. Everyone else only gets HTTPS. */
static bool admin_start(pf_app *a, const pf_config *cfg, char *err, size_t err_len)
{
    char lan[16][46], names[1024] = "localhost", cert[PF_PATH_MAX], key[PF_PATH_MAX], why[256] = "";
    bool wild = strcmp(cfg->admin_bind, "0.0.0.0") == 0 || strcmp(cfg->admin_bind, "::") == 0;
    bool open = wild || (!pf_starts(cfg->admin_bind, "127.") && strcmp(cfg->admin_bind, "::1") != 0);
    int n = 0;
    if (wild) n = pf_lan_addresses(lan, 16);
    else if (open && pf_copy(lan[0], sizeof lan[0], cfg->admin_bind)) n = 1;
    if (n > 0) {
        for (int i = 0; i < n; i++) {
            pf_append(names, sizeof names, ",");
            pf_append(names, sizeof names, lan[i]);
        }
        a->admin_tls = pf_tls_available() ? pf_tls_create(why, sizeof why) : NULL;
        if (!a->admin_tls || !pf_tls_local_cert(a->p.certs, names, cert, key, sizeof cert, why, sizeof why) ||
            !pf_tls_add_cert(a->admin_tls, cert, key, names, why, sizeof why)) {
            pf_log(PF_ERROR, "panel", "the panel stays on this computer, because HTTPS is not available: %s", why);
            n = 0;
        }
    }
    pf_server_opts o;
    pf_server_defaults(&o);
    o.workers = 8;
    o.queue = 64;
    o.max_conns = 128;
    o.max_body = 4 * 1024 * 1024;
    o.handler = pf_api_handle;
    o.ctx = a;
    o.tls = a->admin_tls;
    pf_server *s = pf_server_create(&o);
    pf_neterr e = PF_NET_OK;
    uint16_t port = cfg->admin_port;
    bool ok = s && pf_server_listen(s, "127.0.0.1", port, false, &e, NULL);
    if (s && !ok) {
        /* The panel is where port conflicts get solved, so it must come up. */
        pf_port_explain(port, e, err, err_len);
        port = pf_port_suggest(port);
        ok = port && pf_server_listen(s, "127.0.0.1", port, false, &e, NULL);
        if (ok) pf_log(PF_WARN, "panel", "%s; using port %u this time", err, (unsigned)port);
    }
    if (ok) {
        pf_server_listen(s, "::1", port, false, &e, NULL);
        for (int i = 0; i < n; i++)
            if (!pf_server_listen(s, lan[i], port, true, &e, NULL)) {
                pf_port_explain(port, e, why, sizeof why);
                pf_log(PF_ERROR, "panel", "%s: %s", lan[i], why);
            }
        ok = pf_server_start(s);
    }
    if (!ok) {
        if (!err[0]) pf_fmt(err, err_len, "the control panel could not start");
        pf_server_stop(s, 0);
        return false;
    }
    pf_mutex_lock(&a->lock);
    a->admin = s;
    a->admin_port = port;
    pf_mutex_unlock(&a->lock);
    write_control_file(a);
    pf_log(PF_INFO, "panel", "http://127.0.0.1:%u", (unsigned)port);
    return true;
}

/* ---- applying a configuration ------------------------------------------------------------------ */
static void php_options(pf_app *a, const pf_config *cfg, pf_php_opts *o)
{
    memset(o, 0, sizeof *o); /* compared as a whole */
    o->enabled = cfg->php_enabled;
    o->cgi_mode = cfg->php_cgi_mode;
    pf_php_find(cfg->php_cgi, &a->p.runtimes, o->program, sizeof o->program);
    pf_copy(o->ini, sizeof o->ini, a->p.php_ini);
    pf_copy(o->fastcgi, sizeof o->fastcgi, cfg->php_fastcgi);
    pf_copy(o->log_dir, sizeof o->log_dir, a->p.logs);
    pf_copy(o->tmp_dir, sizeof o->tmp_dir, a->p.tmp);
    o->workers = cfg->php_workers;
    o->max_requests = cfg->php_max_requests;
    o->memory_mb = cfg->php_memory_mb;
    o->timeout_ms = cfg->request_timeout_s * 1000;
    o->max_body = cfg->max_body;
}

static void db_options(pf_app *a, const pf_config *cfg, pf_db_opts *o)
{
    memset(o, 0, sizeof *o);
    pf_copy(o->install_dir, sizeof o->install_dir, cfg->db_dir);
    o->runtimes = a->p.runtimes;
    pf_copy(o->data_dir, sizeof o->data_dir, a->p.db_data);
    pf_copy(o->private_dir, sizeof o->private_dir, a->p.private_dir);
    pf_copy(o->conf, sizeof o->conf, a->p.my_ini);
    pf_fmt(o->log, sizeof o->log, "%s/database.log", a->p.logs);
    pf_fmt(o->slow_log, sizeof o->slow_log, "%s/database-slow.log", a->p.logs);
    pf_copy(o->run_dir, sizeof o->run_dir, a->p.run);
    pf_copy(o->backup_dir, sizeof o->backup_dir, a->p.backups);
    pf_copy(o->tmp_dir, sizeof o->tmp_dir, a->p.tmp);
    o->port = cfg->db_port;
    o->stop_timeout_s = cfg->db_stop_timeout_s;
    o->backup_hours = cfg->db_backup_hours;
    o->backup_keep = cfg->db_backup_keep;
}

static void php_restart(pf_app *a, const pf_php_opts *o, bool start)
{
    if (o->program[0] && !pf_exists(a->p.php_ini)) {
        pf_buf ini = {0};
        a->php_opts = *o;
        pf_app_default_php_ini(a, &ini);
        pf_write_file(a->p.php_ini, ini.data, ini.len, true);
        pf_buf_free(&ini);
    }
    pf_php_configure(a->php, o);
    a->php_opts = *o;
    if (start) pf_php_start(a->php);
}

/* Takes over cfg (with raw paths). Called with a->change held. */
static bool apply(pf_app *a, pf_snapshot *next, bool first)
{
    pf_config *cfg = &next->cfg;
    char java[PF_PATH_MAX] = "";
    pf_php_opts php;
    pf_db_opts db;
    pf_app_absolute(&a->p, cfg);
    for (int i = 0; i < cfg->site_count; i++)
        if (cfg->sites[i].root[0] && !pf_realpath(cfg->sites[i].root, next->roots[i], sizeof next->roots[i])) next->roots[i][0] = 0;
    next->refs = 2; /* the application's and ours */

    pf_mutex_lock(&a->lock);
    pf_snapshot *old = a->snap;
    a->snap = next;
    memset(a->reloads, 0, sizeof a->reloads);
    bool admin_changed = old && (strcmp(old->cfg.admin_bind, cfg->admin_bind) != 0 || old->cfg.admin_port != cfg->admin_port ||
                                 strcmp(old->cfg.admin_password, cfg->admin_password) != 0);
    bool php_was_enabled = old && old->cfg.php_enabled, db_was_enabled = old && old->cfg.db_enabled;
    pf_mutex_unlock(&a->lock);
    if (old) pf_app_release(a, old);
    if (!first) pf_log_options(cfg->log_json, cfg->log_level);

    php_options(a, cfg, &php);
    if (first || memcmp(&php, &a->php_opts, sizeof php) != 0) {
        bool start = cfg->php_enabled && (first || !php_was_enabled || pf_php_running(a->php));
        php_restart(a, &php, start);
    }
    pf_java_find(cfg->java, &a->p.runtimes, java, sizeof java);
    pf_java_configure(a->java, cfg, java, a->p.logs);
    bool ok = http_apply(a, cfg, false);

    db_options(a, cfg, &db);
    if (first) {
        a->db = pf_db_create(a->sup, &db);
        if (!a->db) ok = false;
        else if (cfg->db_enabled || pf_db_left_running(a->db)) pf_db_start(a->db);
    } else {
        pf_db_configure(a->db, &db);
        if (cfg->db_enabled && !db_was_enabled) pf_db_start(a->db);
    }

    pf_mutex_lock(&a->lock);
    pf_copy(a->java_program, sizeof a->java_program, java);
    a->detect = true;
    if (admin_changed) a->admin_restart = true;
    pf_cond_broadcast(&a->wake);
    pf_mutex_unlock(&a->lock);
    pf_app_release(a, next);
    return ok;
}

static pf_snapshot *parse(const char *text, size_t len, pf_buf *problems)
{
    pf_snapshot *s = calloc(1, sizeof *s);
    if (s && pf_config_parse(&s->cfg, text, len, problems)) return s;
    free(s);
    return NULL;
}

static bool ours(const pf_config *now, uint16_t port)
{
    return port == now->http_port || port == now->https_port || port == now->db_port || port == now->admin_port;
}

/* A port somebody else holds is refused before anything is changed. */
static void check_ports(const pf_config *now, const pf_config *next, pf_buf *problems)
{
    const uint16_t ports[] = {next->http_port, next->https ? next->https_port : next->http_port, next->db_port, next->admin_port};
    for (size_t i = 0; i < PF_COUNT(ports); i++) {
        char why[256];
        if (ours(now, ports[i]) || pf_port_free(ports[i])) continue;
        pf_port_explain(ports[i], PF_NET_IN_USE, why, sizeof why);
        pf_buf_printf(problems, "%s\n", why);
    }
}

bool pf_app_save_config(pf_app *a, const char *text, size_t len, pf_buf *problems)
{
    pf_buf old = {0};
    pf_snapshot *next = parse(text, len, problems);
    if (!next) return false;
    pf_mutex_lock(&a->change);
    pf_snapshot *now = pf_app_snapshot(a);
    size_t before = problems->len;
    check_ports(&now->cfg, &next->cfg, problems);
    pf_app_release(a, now);
    bool ok = problems->len == before;
    if (ok && (!pf_read_file(a->p.ini, PF_CONF_MAX, &old) || !pf_conf_save(a->p.ini, a->p.history, text, len))) {
        pf_buf_puts(problems, "the configuration file cannot be written\n");
        ok = false;
    }
    if (!ok) {
        free(next);
    } else {
        pf_mutex_lock(&a->lock);
        bool was = a->http != NULL;
        pf_mutex_unlock(&a->lock);
        ok = apply(a, next, false);
        if (!ok && was) {
            pf_buf ignored = {0};
            pf_mutex_lock(&a->lock);
            pf_buf_printf(problems, "%s; the previous configuration is active again\n", a->http_error);
            pf_mutex_unlock(&a->lock);
            next = parse(old.data, old.len, &ignored);
            if (next && pf_write_file(a->p.ini, old.data, old.len, true)) apply(a, next, false);
            else free(next);
            pf_buf_free(&ignored);
        } else {
            ok = true;
            pf_log(PF_INFO, "config", "new configuration is active");
        }
    }
    pf_mutex_unlock(&a->change);
    pf_buf_free(&old);
    return ok;
}

bool pf_app_save_php_ini(pf_app *a, const char *text, size_t len, pf_buf *problems)
{
    char tmp[PF_PATH_MAX];
    pf_mutex_lock(&a->change);
    pf_php_opts o = a->php_opts;
    bool ok = pf_fmt(tmp, sizeof tmp, "%s/php-check.ini", a->p.tmp) && pf_write_file(tmp, text, len, true);
    if (!ok) pf_buf_puts(problems, "cannot write the new file\n");
    if (ok && o.program[0]) ok = pf_php_check_ini(o.program, tmp, problems);
    pf_remove(tmp);
    if (ok && !pf_conf_save(a->p.php_ini, a->p.history, text, len)) {
        pf_buf_puts(problems, "cannot replace the file\n");
        ok = false;
    }
    if (ok) php_restart(a, &o, pf_php_running(a->php));
    pf_mutex_unlock(&a->change);
    return ok;
}

/* ---- service commands ----------------------------------------------------------------------------- */
static void http_command(pf_app *a, const char *action)
{
    pf_snapshot *s = pf_app_snapshot(a);
    pf_mutex_lock(&a->lock);
    a->http_want = strcmp(action, "stop") != 0;
    if (!a->http_want) a->http_error[0] = 0;
    pf_mutex_unlock(&a->lock);
    http_apply(a, &s->cfg, strcmp(action, "restart") == 0);
    pf_app_release(a, s);
}

static void php_command(pf_app *a, const char *action)
{
    pf_snapshot *s = pf_app_snapshot(a);
    pf_php_opts o;
    if (strcmp(action, "start") != 0) pf_php_stop(a->php);
    if (strcmp(action, "stop") != 0) {
        php_options(a, &s->cfg, &o); /* PHP may have been installed since */
        o.enabled = true;
        if (!pf_php_running(a->php)) php_restart(a, &o, true);
    }
    pf_app_release(a, s);
}

static void db_command(pf_app *a, const char *action)
{
    if (strcmp(action, "start") == 0) pf_db_start(a->db);
    else if (strcmp(action, "stop") == 0) pf_db_stop(a->db);
    else pf_db_restart(a->db);
}

bool pf_app_service(pf_app *a, const char *name, const char *action, char *err, size_t err_len)
{
    bool ok = true, all = strcmp(name, "all") == 0;
    if (strcmp(action, "start") != 0 && strcmp(action, "stop") != 0 && strcmp(action, "restart") != 0) {
        pf_fmt(err, err_len, "unknown action");
        return false;
    }
    pf_log(PF_INFO, "panel", "%s: %s", name, action);
    pf_mutex_lock(&a->change);
    if (all || strcmp(name, "database") == 0) db_command(a, action);
    if (all || strcmp(name, "php") == 0) php_command(a, action);
    if (all || strcmp(name, "java") == 0) pf_sup_command(a->sup, "java", action);
    if (all || strcmp(name, "http") == 0) http_command(a, action);
    if (!all && strcmp(name, "database") != 0 && strcmp(name, "php") != 0 && strcmp(name, "java") != 0 &&
        strcmp(name, "http") != 0) {
        ok = pf_starts(name, "java-") || (pf_starts(name, "php-") && strcmp(action, "restart") == 0);
        ok = ok && pf_sup_command(a->sup, name, action) > 0;
        if (!ok) pf_fmt(err, err_len, "there is no such service");
    }
    pf_mutex_unlock(&a->change);
    if (strcmp(action, "stop") != 0 && (all || strcmp(name, "http") == 0)) {
        pf_mutex_lock(&a->lock);
        if (!a->http) {
            pf_copy(err, err_len, a->http_error);
            ok = false;
        }
        pf_mutex_unlock(&a->lock);
    }
    return ok;
}

/* ---- background work --------------------------------------------------------------------------------- */
static void follow_logs(pf_app *a, pf_tail *t)
{
    char path[PF_PATH_MAX], source[80];
    pf_snapshot *s = pf_app_snapshot(a);
    if (pf_fmt(path, sizeof path, "%s/database.log", a->p.logs)) pf_tail_add(t, path, "database");
    if (pf_fmt(path, sizeof path, "%s/database-slow.log", a->p.logs)) pf_tail_add(t, path, "database");
    if (pf_fmt(path, sizeof path, "%s/php-worker.log", a->p.logs)) pf_tail_add(t, path, "php");
    for (int i = 0; i < s->cfg.site_count; i++)
        if (s->cfg.sites[i].runtime == PF_RT_JAVA && pf_fmt(path, sizeof path, "%s/java-%s.log", a->p.logs, s->cfg.sites[i].name) &&
            pf_fmt(source, sizeof source, "java-%s", s->cfg.sites[i].name))
            pf_tail_add(t, path, source);
    pf_app_release(a, s);
    pf_tail_poll(t);
}

static void watcher_main(void *arg)
{
    pf_app *a = arg;
    pf_tail *t = pf_tail_create();
    pf_mutex_lock(&a->lock);
    while (!a->quit) {
        bool restart = a->admin_restart;
        a->admin_restart = false;
        pf_mutex_unlock(&a->lock);
        if (t) follow_logs(a, t);
        if (restart) {
            char err[256] = "";
            pf_sleep_ms(300); /* lets the answer that caused this go out */
            pf_snapshot *s = pf_app_snapshot(a);
            admin_stop(a);
            pf_auth_close(a->auth, NULL);
            if (!admin_start(a, &s->cfg, err, sizeof err)) pf_log(PF_ERROR, "panel", "%s", err);
            pf_app_release(a, s);
        }
        pf_mutex_lock(&a->lock);
        if (!a->quit) pf_cond_wait(&a->wake, &a->lock, 500);
    }
    pf_mutex_unlock(&a->lock);
    pf_tail_free(t);
}

static void detect(pf_app *a)
{
    char php[128] = "", java[128] = "", java_program[PF_PATH_MAX], php_program[PF_PATH_MAX];
    pf_mutex_lock(&a->change);
    pf_copy(php_program, sizeof php_program, a->php_opts.program);
    pf_mutex_unlock(&a->change);
    pf_mutex_lock(&a->lock);
    pf_copy(java_program, sizeof java_program, a->java_program);
    pf_mutex_unlock(&a->lock);
    if (php_program[0]) pf_php_version(php_program, php, sizeof php);
    if (java_program[0]) pf_java_version(java_program, java, sizeof java);
    pf_mutex_lock(&a->lock);
    pf_copy(a->php_version, sizeof a->php_version, php);
    pf_copy(a->java_version, sizeof a->java_version, java);
    pf_mutex_unlock(&a->lock);
}

static void jobs_main(void *arg)
{
    pf_app *a = arg;
    int64_t next_backup = pf_now_ms() + 60000, next_cert = pf_now_ms() + 6LL * 3600 * 1000;
    pf_mutex_lock(&a->lock);
    while (!a->quit) {
        bool look = a->detect;
        a->detect = false;
        pf_mutex_unlock(&a->lock);
        int64_t now = pf_now_ms();
        if (look) detect(a);
        if (now >= next_backup) {
            pf_db_tick(a->db);
            next_backup = pf_now_ms() + 60000;
        }
        if (now >= next_cert) { /* renews a certificate that is about to expire */
            pf_snapshot *s = pf_app_snapshot(a);
            pf_mutex_lock(&a->change);
            http_apply(a, &s->cfg, false);
            pf_mutex_unlock(&a->change);
            pf_app_release(a, s);
            next_cert = pf_now_ms() + 6LL * 3600 * 1000;
        }
        pf_mutex_lock(&a->lock);
        if (!a->quit && !a->detect) pf_cond_wait(&a->wake, &a->lock, 5000);
    }
    pf_mutex_unlock(&a->lock);
}

/* ---- start and stop -------------------------------------------------------------------------------------- */
/* A file somebody broke by hand must not take the control panel down, which is
 * where it can be repaired: fall back to the newest version that is valid. */
static pf_snapshot *load(pf_app *a, char *err, size_t err_len)
{
    pf_buf text = {0}, problems = {0}, list = {0};
    char good[PF_PATH_MAX];
    pf_snapshot *s = NULL;
    if (pf_read_file(a->p.ini, PF_CONF_MAX, &text)) s = parse(text.data, text.len, &problems);
    else pf_buf_printf(&problems, "cannot read %s", a->p.ini);
    if (pf_fmt(good, sizeof good, "%s.good", a->p.ini)) {
        if (s) {
            pf_write_file(good, text.data, text.len, true);
        } else if (pf_exists(good)) {
            pf_buf old = {0};
            pf_log(PF_ERROR, "config", "portforge.ini has errors, using the last valid version: %s", pf_buf_str(&problems));
            if (pf_read_file(good, PF_CONF_MAX, &old)) s = parse(old.data, old.len, &list);
            pf_buf_free(&old);
        }
    }
    if (!s) pf_fmt(err, err_len, "%.900s", pf_buf_str(&problems));
    pf_buf_free(&text);
    pf_buf_free(&problems);
    pf_buf_free(&list);
    return s;
}

pf_app *pf_app_start(const char *home, bool console, char *err, size_t err_len)
{
    char path[PF_PATH_MAX];
    pf_app *a = calloc(1, sizeof *a);
    err[0] = 0;
    if (!a) return NULL;
    a->instance = PF_BAD_FILE;
    a->started_ms = pf_now_ms();
    pf_mutex_init(&a->edit);
    pf_mutex_init(&a->change);
    pf_mutex_init(&a->lock);
    pf_cond_init(&a->wake);
    pf_snapshot *first = NULL;
    if (!pf_app_paths(home, &a->p)) {
        pf_fmt(err, err_len, "the path of the home folder is too long");
        goto fail;
    }
    if (!first_run(a, err, err_len)) goto fail;
    if (!pf_fmt(path, sizeof path, "%s/portforge.lock", a->p.run)) goto fail;
    a->instance = pf_lock_file(path);
    if (a->instance == PF_BAD_FILE) {
        pf_fmt(err, err_len, "PortForge is already running with the folder %s", home);
        goto fail;
    }
    pf_fmt(path, sizeof path, "%s/portforge.log", a->p.logs);
    pf_log_init(path, true, PF_INFO, console);
    pf_log(PF_INFO, "core", "PortForge %s, folder %s", PF_VERSION, home);
    first = load(a, err, err_len);
    if (!first) goto fail;
    pf_log_init(path, first->cfg.log_json, first->cfg.log_level, console);

    pf_tls_global_init();
    a->sup = pf_sup_create(a->p.crashes);
    a->php = a->sup ? pf_php_create(a->sup) : NULL;
    a->java = a->sup ? pf_java_create(a->sup) : NULL;
    a->auth = pf_auth_create();
    if (!a->php || !a->java || !a->auth || !pf_random_hex(a->control, sizeof a->control, 32)) {
        pf_fmt(err, err_len, "out of memory");
        goto fail;
    }
    a->http_want = true;
    pf_mutex_lock(&a->change);
    apply(a, first, true); /* a busy port is shown in the panel, not fatal */
    first = NULL;
    pf_mutex_unlock(&a->change);
    pf_snapshot *s = pf_app_snapshot(a);
    bool ok = a->db && admin_start(a, &s->cfg, err, err_len);
    pf_app_release(a, s);
    if (!ok) goto fail;
    a->have_watcher = pf_thread_start(&a->watcher, watcher_main, a);
    a->have_jobs = pf_thread_start(&a->jobs, jobs_main, a);
    return a;
fail:
    free(first);
    if (!err[0]) pf_fmt(err, err_len, "start failed");
    pf_app_stop(a);
    return NULL;
}

void pf_app_stop(pf_app *a)
{
    if (!a) return;
    if (a->db) {
        pf_log(PF_INFO, "core", "shutting down");
        pf_db_stop(a->db); /* flushing takes longest, so it starts first */
    }
    pf_mutex_lock(&a->lock);
    a->quit = true;
    pf_cond_broadcast(&a->wake);
    pf_mutex_unlock(&a->lock);
    http_stop(a);
    if (a->have_watcher) pf_thread_join(a->watcher);
    admin_stop(a);
    pf_java_free(a->java);
    pf_php_free(a->php);
    if (a->have_jobs) pf_thread_join(a->jobs);
    pf_db_free(a->db);
    pf_sup_destroy(a->sup);
    pf_auth_free(a->auth);
    if (a->control[0]) pf_remove(a->p.token);
    if (a->snap) pf_app_release(a, a->snap);
    pf_tls_global_free();
    pf_log(PF_INFO, "core", "stopped");
    pf_log_shutdown();
    if (a->instance != PF_BAD_FILE) pf_file_close(a->instance);
    pf_cond_destroy(&a->wake);
    pf_mutex_destroy(&a->lock);
    pf_mutex_destroy(&a->change);
    pf_mutex_destroy(&a->edit);
    free(a);
}
