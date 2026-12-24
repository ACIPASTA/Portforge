#include "core/static.h"

#include "core/gzip.h"
#include "core/mime.h"
#include "core/path.h"

#include <stdlib.h>
#include <string.h>

#define GZIP_MAX (2 * 1024 * 1024)
#define GZIP_MIN 512
#define INJECT_MAX (4 * 1024 * 1024)

/* ---- conditional requests ------------------------------------------------- */
static bool etag_matches(const char *list, const char *etag)
{
    size_t n = strlen(etag);
    while (*list) {
        while (*list == ' ' || *list == ',' || *list == '\t') list++;
        if (*list == '*') return true;
        if (list[0] == 'W' && list[1] == '/') list += 2; /* weak comparison */
        size_t k = strcspn(list, ",");
        while (k > 0 && (list[k - 1] == ' ' || list[k - 1] == '\t')) k--;
        if (k == n && memcmp(list, etag, n) == 0) return true;
        list += strcspn(list, ",");
    }
    return false;
}

static bool not_modified(const pf_request *req, const char *etag, int64_t mtime)
{
    const char *inm = pf_request_header(req, "If-None-Match");
    if (inm) return etag_matches(inm, etag); /* takes precedence over the date */
    const char *ims = pf_request_header(req, "If-Modified-Since");
    int64_t t;
    return ims && pf_parse_http_date(ims, &t) && mtime <= t;
}

static void common_headers(pf_conn *c, const pf_static_opts *o, const char *etag, int64_t mtime, bool vary)
{
    char date[32];
    pf_http_date(mtime, date);
    pf_resp_header(c, "ETag", etag);
    pf_resp_header(c, "Last-Modified", date);
    if (o->max_age > 0) pf_resp_headerf(c, "Cache-Control", "public, max-age=%d", o->max_age);
    else pf_resp_header(c, "Cache-Control", "no-cache");
    if (vary) pf_resp_header(c, "Vary", "Accept-Encoding");
}

static bool send_range(pf_conn *c, pf_file f, int64_t from, int64_t len)
{
    char *buf = malloc(65536);
    bool ok = buf != NULL;
    while (ok && len > 0) {
        int64_t n = pf_file_pread(f, buf, len > 65536 ? 65536 : (size_t)len, from);
        if (n <= 0) { /* truncated while being sent */
            pf_resp_abort(c);
            ok = false;
            break;
        }
        ok = pf_resp_write(c, buf, (size_t)n);
        from += n;
        len -= n;
    }
    free(buf);
    return ok && pf_resp_finish(c);
}

static bool accepts(const pf_request *req, const char *coding)
{
    const char *v = pf_request_header(req, "Accept-Encoding");
    if (!v || !pf_http_list_has(v, coding)) return false;
    /* "gzip;q=0" means "never". */
    const char *p = pf_ifind(v, coding);
    p += strlen(coding);
    while (*p == ' ') p++;
    if (*p != ';') return true;
    p++;
    while (*p == ' ') p++;
    return !(pf_ieq_n(p, "q=0", 3) && (p[3] == 0 || p[3] == ',' || p[3] == ' ' ||
                                      (p[3] == '.' && strspn(p + 4, "0") == strcspn(p + 4, ", "))));
}

static const char RELOAD_SNIPPET[] =
    "<script>(()=>{let v;const t=async()=>{try{const r=await fetch('" PF_LIVERELOAD_PATH
    "',{cache:'no-store'});const n=await r.text();if(v&&n!==v)location.reload();v=n}catch(e){}"
    "setTimeout(t,1000)};t()})()</script>";

static bool send_injected(pf_conn *c, pf_file f, int64_t size, const char *mime)
{
    pf_buf b = {0};
    bool ok = pf_buf_reserve(&b, (size_t)size + sizeof RELOAD_SNIPPET);
    while (ok && (int64_t)b.len < size) {
        int64_t n = pf_file_pread(f, b.data + b.len, (size_t)(size - (int64_t)b.len), (int64_t)b.len);
        if (n <= 0) break;
        b.len += (size_t)n;
    }
    if (ok) {
        b.data[b.len] = 0;
        size_t at = b.len;
        for (const char *p = b.data; (p = pf_ifind(p, "</body>")) != NULL; p++) at = (size_t)(p - b.data);
        size_t k = sizeof RELOAD_SNIPPET - 1;
        memmove(b.data + at + k, b.data + at, b.len - at + 1);
        memcpy(b.data + at, RELOAD_SNIPPET, k);
        b.len += k;
        pf_resp_begin(c, 200);
        pf_resp_header(c, "Content-Type", mime);
        pf_resp_header(c, "Cache-Control", "no-store");
        ok = pf_resp_start(c, (int64_t)b.len) && pf_resp_write(c, b.data, b.len) && pf_resp_finish(c);
    } else {
        pf_resp_error(c, 500, "Out of memory");
    }
    pf_buf_free(&b);
    return ok;
}

/* Sends name.gz / name.br when the build produced one that is not older. */
static bool send_precompressed(pf_conn *c, const pf_request *req, const char *url_path, const char *mime,
                               const pf_static_opts *o, int64_t mtime_ns)
{
    static const char *const kinds[][2] = {{"br", ".br"}, {"gzip", ".gz"}};
    for (size_t i = 0; i < PF_COUNT(kinds); i++) {
        char path[PF_PATH_MAX], real[PF_PATH_MAX], etag[64];
        pf_statinfo st;
        if (!accepts(req, kinds[i][0]) || !pf_fmt(path, sizeof path, "%s%s", url_path, kinds[i][1])) continue;
        pf_file f = pf_path_open(o->root, path, real, sizeof real);
        if (f == PF_BAD_FILE) continue;
        if (!pf_file_stat(f, &st) || st.mtime_ns < mtime_ns) {
            pf_file_close(f);
            continue;
        }
        pf_fmt(etag, sizeof etag, "\"%llx-%llx-%s\"", (unsigned long long)st.mtime_ns,
               (unsigned long long)st.size, kinds[i][0]);
        if (not_modified(req, etag, st.mtime)) {
            pf_resp_begin(c, 304);
            common_headers(c, o, etag, st.mtime, true);
            pf_resp_start(c, 0);
            pf_resp_finish(c);
        } else {
            pf_resp_begin(c, 200);
            pf_resp_header(c, "Content-Type", mime);
            pf_resp_header(c, "X-Content-Type-Options", "nosniff");
            pf_resp_header(c, "Content-Encoding", kinds[i][0]);
            common_headers(c, o, etag, st.mtime, true);
            if (pf_resp_start(c, st.size)) send_range(c, f, 0, st.size);
        }
        pf_file_close(f);
        return true;
    }
    return false;
}

static bool send_gzip(pf_conn *c, const pf_static_opts *o, pf_file f, const pf_statinfo *st, const char *mime,
                      const char *etag)
{
    pf_buf raw = {0}, gz = {0};
    bool ok = pf_buf_reserve(&raw, (size_t)st->size);
    while (ok && (int64_t)raw.len < st->size) {
        int64_t n = pf_file_pread(f, raw.data + raw.len, (size_t)st->size - raw.len, (int64_t)raw.len);
        if (n <= 0) ok = false;
        else raw.len += (size_t)n;
    }
    ok = ok && pf_gzip(raw.data, raw.len, &gz) && gz.len < raw.len;
    if (ok) {
        pf_resp_begin(c, 200);
        pf_resp_header(c, "Content-Type", mime);
        pf_resp_header(c, "X-Content-Type-Options", "nosniff");
        pf_resp_header(c, "Content-Encoding", "gzip");
        common_headers(c, o, etag, st->mtime, true);
        if (pf_resp_start(c, (int64_t)gz.len)) pf_resp_write(c, gz.data, gz.len);
        pf_resp_finish(c);
    }
    pf_buf_free(&raw);
    pf_buf_free(&gz);
    return ok;
}

static void send_file(pf_conn *c, const pf_request *req, const char *url_path, pf_file f, const pf_statinfo *st,
                      const pf_static_opts *o)
{
    const char *mime = pf_mime_type(url_path);
    char etag[64], etag_gz[64];
    int64_t from = 0, to = st->size - 1;
    if (o->livereload && pf_starts(mime, "text/html") && st->size <= INJECT_MAX) {
        send_injected(c, f, st->size, mime);
        return;
    }
    bool shrinks = pf_mime_compressible(mime) && !pf_request_header(req, "Range");
    if (shrinks && send_precompressed(c, req, url_path, mime, o, st->mtime_ns)) return;
    pf_fmt(etag, sizeof etag, "\"%llx-%llx\"", (unsigned long long)st->mtime_ns, (unsigned long long)st->size);
    pf_fmt(etag_gz, sizeof etag_gz, "\"%llx-%llx-gz\"", (unsigned long long)st->mtime_ns,
           (unsigned long long)st->size);
    bool gz = shrinks && st->size >= GZIP_MIN && st->size <= GZIP_MAX && accepts(req, "gzip");
    if (not_modified(req, gz ? etag_gz : etag, st->mtime)) {
        pf_resp_begin(c, 304);
        common_headers(c, o, gz ? etag_gz : etag, st->mtime, shrinks);
        pf_resp_start(c, 0);
        pf_resp_finish(c);
        return;
    }
    if (gz && send_gzip(c, o, f, st, mime, etag_gz)) return;

    const char *range = pf_request_header(req, "Range"), *if_range = pf_request_header(req, "If-Range");
    if (range && if_range) {
        int64_t t;
        bool same = *if_range == '"' ? strcmp(if_range, etag) == 0
                                     : pf_parse_http_date(if_range, &t) && t == st->mtime;
        if (!same) range = NULL; /* the file changed: send all of it */
    }
    pf_range_result rr = range && req->method == PF_GET ? pf_http_parse_range(range, st->size, &from, &to)
                                                        : PF_RANGE_NONE;
    if (rr == PF_RANGE_UNSATISFIABLE) {
        pf_resp_begin(c, 416);
        pf_resp_headerf(c, "Content-Range", "bytes */%lld", (long long)st->size);
        pf_resp_start(c, 0);
        pf_resp_finish(c);
        return;
    }
    pf_resp_begin(c, rr == PF_RANGE_OK ? 206 : 200);
    pf_resp_header(c, "Content-Type", mime);
    pf_resp_header(c, "X-Content-Type-Options", "nosniff");
    pf_resp_header(c, "Accept-Ranges", "bytes");
    common_headers(c, o, etag, st->mtime, pf_mime_compressible(mime));
    if (rr == PF_RANGE_OK)
        pf_resp_headerf(c, "Content-Range", "bytes %lld-%lld/%lld", (long long)from, (long long)to,
                        (long long)st->size);
    else {
        from = 0;
        to = st->size - 1;
    }
    if (!pf_resp_start(c, to - from + 1)) return;
    if (req->method == PF_HEAD) pf_resp_finish(c);
    else send_range(c, f, from, to - from + 1);
}

/* ---- directories ---------------------------------------------------------- */
typedef struct dir_item {
    char *name;
    bool dir;
    int64_t size;
} dir_item;

typedef struct dir_items {
    dir_item *v;
    size_t n, cap;
} dir_items;

static bool collect(void *ctx, const char *name, const pf_statinfo *st)
{
    dir_items *l = ctx;
    char path[PF_PATH_MAX];
    if (!pf_fmt(path, sizeof path, "/%s", name) || pf_path_is_hidden(path)) return true;
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 64;
        dir_item *p = realloc(l->v, cap * sizeof *p);
        if (!p) return false;
        l->v = p;
        l->cap = cap;
    }
    l->v[l->n].name = pf_strdup(name);
    l->v[l->n].dir = st->is_dir;
    l->v[l->n].size = st->size;
    if (!l->v[l->n].name) return false;
    l->n++;
    return l->n < 5000;
}

static int by_name(const void *a, const void *b)
{
    const dir_item *x = a, *y = b;
    if (x->dir != y->dir) return x->dir ? -1 : 1;
    return strcmp(x->name, y->name);
}

static void send_listing(pf_conn *c, const char *dir, const char *url_path)
{
    dir_items l = {0};
    pf_buf b = {0};
    pf_list_dir(dir, collect, &l);
    if (l.n) qsort(l.v, l.n, sizeof *l.v, by_name);
    pf_buf_puts(&b, "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
                    "<meta name=\"viewport\" content=\"width=device-width\"><title>");
    pf_html_escape(&b, url_path);
    pf_buf_puts(&b, "</title><style>:root{color-scheme:light dark}body{font:15px/1.6 system-ui,sans-serif;"
                    "max-width:50rem;margin:3rem auto;padding:0 1.5rem}li{display:flex;gap:1rem;"
                    "justify-content:space-between}ul{padding:0}</style></head><body><h1>");
    pf_html_escape(&b, url_path);
    pf_buf_puts(&b, "</h1><ul>");
    if (strcmp(url_path, "/") != 0) pf_buf_puts(&b, "<li><a href=\"../\">../</a></li>");
    for (size_t i = 0; i < l.n; i++) {
        /* "./" keeps a name such as "javascript:x" from becoming a scheme. */
        pf_buf href = {0};
        pf_url_encode_path(&href, l.v[i].name);
        pf_buf_puts(&b, "<li><a href=\"./");
        pf_html_escape(&b, pf_buf_str(&href));
        pf_buf_puts(&b, l.v[i].dir ? "/\">" : "\">");
        pf_buf_free(&href);
        pf_html_escape(&b, l.v[i].name);
        if (l.v[i].dir) pf_buf_puts(&b, "/</a></li>");
        else pf_buf_printf(&b, "</a><span>%lld</span></li>", (long long)l.v[i].size);
        free(l.v[i].name);
    }
    free(l.v);
    pf_buf_puts(&b, "</ul></body></html>\n");
    pf_resp_send(c, 200, "text/html; charset=utf-8", b.data, b.len);
    pf_buf_free(&b);
}

typedef struct index_search {
    pf_conn *c;
    const pf_request *req;
    const pf_static_opts *o;
    const char *dir;
    bool sent;
} index_search;

static void try_index(void *ctx, const char *name)
{
    index_search *s = ctx;
    char path[PF_PATH_MAX], real[PF_PATH_MAX];
    pf_statinfo st;
    if (s->sent || pf_ends_i(name, ".php") || !pf_fmt(path, sizeof path, "%s%s", s->dir, name)) return;
    pf_file f = pf_path_open(s->o->root, path, real, sizeof real);
    if (f == PF_BAD_FILE) return;
    if (pf_file_stat(f, &st)) {
        send_file(s->c, s->req, path, f, &st, s->o);
        s->sent = true;
    }
    pf_file_close(f);
}

pf_static_result pf_static_serve(pf_conn *c, const pf_request *req, const char *url_path, const pf_static_opts *o)
{
    char full[PF_PATH_MAX], real[PF_PATH_MAX];
    pf_statinfo st;
    if (pf_path_is_hidden(url_path)) return PF_STATIC_NOT_FOUND;
    if (!pf_fmt(full, sizeof full, "%s%s", o->root, url_path)) return PF_STATIC_NOT_FOUND;
    size_t n = strlen(full);
    bool slash = full[n - 1] == '/';
    if (slash) full[n - 1] = 0; /* Windows refuses to stat "file.txt/" anyway */
    if (!pf_stat(full, &st) || (slash && !st.is_dir)) return PF_STATIC_NOT_FOUND;

    if (req->method == PF_OPTIONS || (req->method != PF_GET && req->method != PF_HEAD)) {
        pf_resp_begin(c, req->method == PF_OPTIONS ? 204 : 405);
        pf_resp_header(c, "Allow", "GET, HEAD, OPTIONS");
        pf_resp_start(c, 0);
        pf_resp_finish(c);
        return PF_STATIC_SENT;
    }
    if (st.is_dir) {
        if (!slash) {
            pf_buf to = {0};
            pf_url_encode_path(&to, url_path);
            pf_buf_putc(&to, '/');
            if (*req->query) pf_buf_printf(&to, "?%s", req->query);
            pf_resp_redirect(c, 301, pf_buf_str(&to));
            pf_buf_free(&to);
            return PF_STATIC_SENT;
        }
        if (!pf_realpath(full, real, sizeof real) || !pf_path_inside(o->root, real)) return PF_STATIC_NOT_FOUND;
        index_search s = {c, req, o, url_path, false};
        pf_each_item(o->index, try_index, &s);
        if (s.sent) return PF_STATIC_SENT;
        if (!o->listing) return PF_STATIC_NOT_FOUND;
        send_listing(c, real, url_path);
        return PF_STATIC_SENT;
    }
    pf_file f = pf_path_open(o->root, url_path, real, sizeof real);
    if (f == PF_BAD_FILE) return PF_STATIC_NOT_FOUND;
    /* Judge the real name too: a link must not expose "/.env" as "/x". */
    if (pf_path_is_hidden(real + strlen(o->root)) || !pf_file_stat(f, &st)) {
        pf_file_close(f);
        return PF_STATIC_NOT_FOUND;
    }
    send_file(c, req, url_path, f, &st, o);
    pf_file_close(f);
    return PF_STATIC_SENT;
}

/* ---- live reload ------------------------------------------------------------ */
typedef struct tree_walk {
    const char *dir;
    uint64_t hash;
    int budget, depth;
} tree_walk;

static bool walk(void *ctx, const char *name, const pf_statinfo *st)
{
    tree_walk *w = ctx;
    if (name[0] == '.' || strcmp(name, "node_modules") == 0 || strcmp(name, "vendor") == 0) return true;
    if (--w->budget <= 0) return false;
    for (const char *p = name; *p; p++) w->hash = (w->hash ^ (unsigned char)*p) * 1099511628211ULL;
    if (st->is_dir) {
        char sub[PF_PATH_MAX];
        if (w->depth < 12 && pf_fmt(sub, sizeof sub, "%s/%s", w->dir, name)) {
            tree_walk k = {sub, w->hash, w->budget, w->depth + 1};
            pf_list_dir(sub, walk, &k);
            w->hash = k.hash;
            w->budget = k.budget;
        }
    } else {
        w->hash = (w->hash ^ (uint64_t)st->mtime_ns) * 1099511628211ULL;
        w->hash = (w->hash ^ (uint64_t)st->size) * 1099511628211ULL;
    }
    return true;
}

uint64_t pf_tree_version(const char *root)
{
    tree_walk w = {root, 14695981039346656037ULL, 20000, 0};
    pf_list_dir(root, walk, &w);
    return w.hash;
}
