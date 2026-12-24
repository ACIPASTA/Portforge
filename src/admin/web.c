/* Requests for the user's sites: routing by host name and runtime. */
#include "admin/app.h"

#include "core/path.h"
#include "core/static.h"

#include <string.h>

static bool script(const char *root, const char *url, char *real, size_t cap)
{
    pf_statinfo st;
    if (pf_path_is_hidden(url)) return false;
    pf_file f = pf_path_open(root, url, real, cap);
    if (f == PF_BAD_FILE) return false;
    bool ok = pf_file_stat(f, &st) && st.is_file && pf_ends_i(real, ".php");
    pf_file_close(f);
    return ok;
}

static void run(pf_app *a, pf_conn *c, const pf_request *req, const char *root, const char *file, const char *name,
                const char *path_info)
{
    pf_script s = {file, name, path_info, root};
    pf_php_handle(a->php, c, req, &s);
}

/* Source code that must never be sent as text. */
static bool is_source(const char *path)
{
    static const char *const ext[] = {".php", ".phtml", ".phar", ".phps", ".php3", ".php4", ".php5", ".php7", ".php8", ".inc"};
    for (size_t i = 0; i < PF_COUNT(ext); i++)
        if (pf_ends_i(path, ext[i])) return true;
    return false;
}

typedef struct index_run {
    pf_app *a;
    pf_conn *c;
    const pf_request *req;
    const char *root, *dir;
    bool done, other; /* other: an earlier non-PHP index file wins */
} index_run;

static void try_index(void *ctx, const char *name)
{
    index_run *x = ctx;
    char url[PF_PATH_MAX], real[PF_PATH_MAX];
    if (x->done || x->other || !pf_fmt(url, sizeof url, "%s%s", x->dir, name)) return;
    if (!pf_ends_i(name, ".php")) {
        x->other = pf_fmt(real, sizeof real, "%s%s", x->root, url) && pf_exists(real);
    } else if (script(x->root, url, real, sizeof real)) {
        run(x->a, x->c, x->req, x->root, real, url, "");
        x->done = true;
    }
}

/* True when a PHP file answered the request. */
static bool try_php(pf_app *a, const pf_site *s, pf_conn *c, const pf_request *req, const char *root, const char *path)
{
    char url[PF_PATH_MAX], real[PF_PATH_MAX];
    size_t n = strlen(path);
    for (size_t i = 4; i <= n; i++) { /* "/a.php" or "/a.php/extra/path" */
        if ((path[i] != 0 && path[i] != '/') || !pf_ieq_n(path + i - 4, ".php", 4)) continue;
        if (!pf_copy_n(url, sizeof url, path, i) || !script(root, url, real, sizeof real)) continue;
        run(a, c, req, root, real, url, path + i);
        return true;
    }
    if (path[n - 1] == '/') {
        index_run x = {a, c, req, root, path, false, false};
        pf_each_item(s->index, try_index, &x);
        return x.done;
    }
    return false;
}

static void files(pf_app *a, const pf_snapshot *snap, int index, pf_conn *c, const pf_request *req)
{
    const pf_site *s = &snap->cfg.sites[index];
    char path[PF_PATH_MAX], real[PF_PATH_MAX];
    const char *root = snap->roots[index];
    if (!root[0]) { /* the folder may have been created since */
        if (!pf_realpath(s->root, real, sizeof real)) {
            char msg[PF_PATH_MAX + 64];
            pf_fmt(msg, sizeof msg, "The folder of this site does not exist: %s", s->root);
            pf_resp_error(c, 404, msg);
            return;
        }
        root = real;
    }
    if (!pf_path_from_url(req->target, req->path_len, path, sizeof path)) {
        pf_resp_error(c, 400, "The address contains characters that are not allowed.");
        return;
    }
    bool php = s->runtime == PF_RT_PHP;
    pf_static_opts o = {root, s->index, s->listing, s->livereload, 0};
    if (php && try_php(a, s, c, req, root, path)) return;
    if (!is_source(path) && pf_static_serve(c, req, path, &o) == PF_STATIC_SENT) return;
    if (s->fallback[0]) { /* front controller or single-page application */
        char file[PF_PATH_MAX];
        if (php && pf_ends_i(s->fallback, ".php")) {
            if (script(root, s->fallback, file, sizeof file)) {
                run(a, c, req, root, file, s->fallback, "");
                return;
            }
        } else if (!is_source(s->fallback) && pf_static_serve(c, req, s->fallback, &o) == PF_STATIC_SENT) {
            return;
        }
    }
    pf_resp_error(c, 404, NULL);
}

/* The page polls this; walking the tree for every open tab would be wasteful. */
static void livereload(pf_app *a, const pf_snapshot *snap, int index, pf_conn *c)
{
    char text[24];
    int64_t now = pf_now_ms();
    pf_mutex_lock(&a->lock);
    bool fresh = a->reloads[index].at && now - a->reloads[index].at < 400;
    uint64_t v = a->reloads[index].version;
    pf_mutex_unlock(&a->lock);
    if (!fresh) {
        v = pf_tree_version(snap->cfg.sites[index].root);
        pf_mutex_lock(&a->lock);
        a->reloads[index].at = now;
        a->reloads[index].version = v;
        pf_mutex_unlock(&a->lock);
    }
    pf_fmt(text, sizeof text, "%llx", (unsigned long long)v);
    pf_resp_begin(c, 200);
    pf_resp_header(c, "Content-Type", "text/plain");
    pf_resp_header(c, "Cache-Control", "no-store");
    pf_resp_start(c, (int64_t)strlen(text));
    pf_resp_write(c, text, strlen(text));
    pf_resp_finish(c);
}

static bool is_livereload(const pf_request *req)
{
    return req->path_len == strlen(PF_LIVERELOAD_PATH) && memcmp(req->target, PF_LIVERELOAD_PATH, req->path_len) == 0;
}

static void route(pf_app *a, const pf_snapshot *snap, pf_conn *c, const pf_request *req)
{
    const pf_config *cfg = &snap->cfg;
    if (req->target[0] == '*') {
        pf_resp_begin(c, 204);
        pf_resp_header(c, "Allow", "GET, HEAD, POST, PUT, DELETE, PATCH, OPTIONS");
        pf_resp_start(c, 0);
        pf_resp_finish(c);
        return;
    }
    const pf_site *s = pf_config_route(cfg, req->host);
    if (!s) {
        pf_resp_error(c, 421, "No site uses this domain. Add it to a site in the control panel.");
        return;
    }
    int index = (int)(s - cfg->sites);
    pf_conn_tag(c, s->name, pf_runtime_name(s->runtime));
    if (!s->network && !pf_conn_is_loopback(c)) {
        pf_resp_error(c, 403, NULL);
        return;
    }
    if (pf_conn_is_tls(c) && !s->https) {
        pf_resp_error(c, 421, "HTTPS is switched off for this site.");
        return;
    }
    if (!pf_conn_is_tls(c) && s->force_https && cfg->https && s->https) {
        char to[8192];
        bool ok = cfg->https_port == 443 ? pf_fmt(to, sizeof to, "https://%s%s", req->host, req->target)
                                         : pf_fmt(to, sizeof to, "https://%s:%u%s", req->host, (unsigned)cfg->https_port, req->target);
        if (ok) pf_resp_redirect(c, 308, to);
        else pf_resp_error(c, 414, NULL);
        return;
    }
    if (s->livereload && is_livereload(req)) {
        livereload(a, snap, index, c);
        return;
    }
    switch (s->runtime) {
    case PF_RT_STATIC:
    case PF_RT_PHP:
        files(a, snap, index, c, req);
        break;
    case PF_RT_JAVA:
        pf_java_handle(a->java, s->name, c, req, cfg->request_timeout_s * 1000);
        break;
    case PF_RT_PROXY: {
        pf_upstream up;
        if (pf_upstream_parse(s->upstream, &up)) pf_proxy_handle(c, req, &up, cfg->request_timeout_s * 1000);
        else pf_resp_error(c, 502, "The upstream address of this site is not valid.");
        break;
    }
    }
}

void pf_web_handle(void *ctx, pf_conn *c, pf_request *req)
{
    pf_app *a = ctx;
    pf_snapshot *snap = pf_app_snapshot(a);
    route(a, snap, c, req);
    pf_app_release(a, snap);
}

/* ---- traffic inspector -------------------------------------------------------- */
static void add_line(pf_buf *b, const char *name, size_t name_len, const char *value, size_t value_len)
{
    char key[64];
    bool secret = !pf_copy_n(key, sizeof key, name, name_len) || pf_header_is_secret(key);
    pf_buf_put(b, name, name_len);
    pf_buf_puts(b, ": ");
    if (secret) pf_buf_puts(b, "(hidden)");
    else pf_buf_put(b, value, value_len);
    pf_buf_putc(b, '\n');
}

void pf_web_done(void *ctx, pf_conn *c, const pf_request *req, int64_t latency_us)
{
    pf_buf in = {0}, out = {0};
    (void)ctx;
    if (!req || is_livereload(req)) return;
    for (int i = 0; i < req->header_count; i++)
        add_line(&in, req->headers[i].name, strlen(req->headers[i].name), req->headers[i].value,
                 strlen(req->headers[i].value));
    const char *p = pf_conn_response_head(c);
    p += strcspn(p, "\n");
    while (*p) {
        p++;
        size_t n = strcspn(p, "\r\n");
        const char *colon = memchr(p, ':', n);
        if (colon) {
            size_t k = (size_t)(colon - p), v = k + 1;
            while (v < n && p[v] == ' ') v++;
            add_line(&out, p, k, p + v, n - v);
        }
        p += n;
        p += strcspn(p, "\n");
    }
    pf_traffic t = {pf_unix_ms(), pf_conn_ip(c), req->method_name, req->host, req->target, pf_conn_site(c), pf_conn_runtime(c),
                    pf_conn_status(c), latency_us, pf_conn_bytes_in(c), pf_conn_bytes_out(c), pf_buf_str(&in), pf_buf_str(&out)};
    pf_traffic_add(&t);
    pf_buf_free(&in);
    pf_buf_free(&out);
}
