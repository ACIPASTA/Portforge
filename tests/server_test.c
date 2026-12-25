/* The HTTP server over real sockets: framing, limits, static files. */
#include "web.h"

#include "core/path.h"
#include "core/server.h"
#include "core/static.h"

static char g_root[PF_PATH_MAX];
static bool g_listing, g_livereload;
static pf_atomic g_header_refused;

static void handle(void *ctx, pf_conn *c, pf_request *req)
{
    char path[PF_PATH_MAX];
    int st = 0;
    (void)ctx;
    if (pf_starts(req->target, "/echo")) {
        pf_buf b = {0};
        if (pf_body_read_all(c, &b, 1 << 26, &st)) pf_resp_send(c, 200, "application/octet-stream", pf_buf_str(&b), b.len);
        else pf_resp_error(c, st ? st : 400, NULL);
        pf_buf_free(&b);
    } else if (strcmp(req->target, "/ignore") == 0) {
        pf_resp_send(c, 200, "text/plain", "ok", 2);
    } else if (strcmp(req->target, "/stream") == 0) {
        pf_resp_begin(c, 200);
        for (int i = 0; i < 3; i++) pf_resp_write(c, "part ", 5);
        pf_resp_finish(c);
    } else if (strcmp(req->target, "/slow") == 0) {
        pf_sleep_ms(400);
        pf_resp_send(c, 200, "text/plain", "slow", 4);
    } else if (strcmp(req->target, "/short") == 0) {
        pf_resp_begin(c, 200);
        pf_resp_start(c, 10);
        pf_resp_write(c, "12345", 5);
        pf_resp_finish(c);
    } else if (strcmp(req->target, "/inject") == 0) {
        pf_resp_begin(c, 200);
        if (!pf_resp_header(c, "X-Evil", "a\r\nSet-Cookie: stolen=1")) pf_atomic_add(&g_header_refused, 1);
        if (!pf_resp_header(c, "X Evil", "a")) pf_atomic_add(&g_header_refused, 1);
        if (!pf_resp_header(c, "Transfer-Encoding", "chunked")) pf_atomic_add(&g_header_refused, 1);
        pf_resp_start(c, 0);
        pf_resp_finish(c);
    } else if (strcmp(req->target, "/silent") == 0) {
        /* a handler that forgets to answer */
    } else {
        pf_static_opts o = {g_root, "index.html", g_listing, g_livereload, 0};
        if (!pf_path_from_url(req->target, req->path_len, path, sizeof path)) pf_resp_error(c, 400, NULL);
        else if (pf_static_serve(c, req, path, &o) != PF_STATIC_SENT) pf_resp_error(c, 404, NULL);
    }
}

static pf_server *g_srv;
static uint16_t g_port;

static void start(const pf_server_opts *opts)
{
    pf_server_opts o;
    pf_server_defaults(&o);
    if (opts) o = *opts;
    o.handler = handle;
    g_listing = g_livereload = false;
    g_srv = pf_server_create(&o);
    CHECK(g_srv && pf_server_listen(g_srv, "127.0.0.1", 0, false, NULL, &g_port) && pf_server_start(g_srv));
}

static void stop(void)
{
    pf_server_stop(g_srv, 5000);
    g_srv = NULL;
}

static void put(const char *rel, const void *data, size_t len)
{
    char path[PF_PATH_MAX], dir[PF_PATH_MAX];
    pf_fmt(path, sizeof path, "%s%s", g_root, rel);
    pf_dirname(path, dir, sizeof dir);
    CHECK(pf_mkdirs(dir) && pf_write_file(path, data, len, false));
}

static void site(void)
{
    pf_buf text = {0};
    pf_fmt(g_root, sizeof g_root, "%s/www", test_dir());
    put("/index.html", "<html><body>home</body></html>", 30);
    for (int i = 0; i < 500; i++) pf_buf_printf(&text, "line %d of a text that compresses well\n", i);
    put("/text.txt", text.data, text.len);
    put("/app.js", "let original = 1;", 17);
    pf_sleep_ms(20);
    put("/app.js.gz", "pretend-gzip", 12);
    put("/data.bin", "0123456789", 10);
    put("/sub dir/f\xC3\xBC.txt", "umlaut", 6);
    put("/.env", "SECRET=1", 8);
    put("/.git/config", "x", 1);
    pf_buf_free(&text);
}

/* ---- static files ------------------------------------------------------------------ */
static void static_files(void)
{
    reply r = {0};
    char etag[128], date[64], head[256];
    site();
    start(NULL);
    CHECK_INT(web_get(g_port, "a.test", "/", &r), 200);
    CHECK_STR(pf_buf_str(&r.body), "<html><body>home</body></html>");
    CHECK_STR(reply_header(&r, "Content-Type"), "text/html; charset=utf-8");
    CHECK_STR(reply_header(&r, "Cache-Control"), "no-cache");
    pf_copy(etag, sizeof etag, reply_header(&r, "ETag"));
    pf_copy(date, sizeof date, reply_header(&r, "Last-Modified"));
    CHECK(etag[0] && date[0]);

    pf_fmt(head, sizeof head, "If-None-Match: \"x\", W/%s\r\n", etag);
    CHECK_INT(web_call(g_port, "a.test", "GET", "/", head, NULL, 0, &r), 304);
    CHECK_STR(reply_header(&r, "ETag"), etag);
    pf_fmt(head, sizeof head, "If-Modified-Since: %s\r\n", date);
    CHECK_INT(web_call(g_port, "a.test", "GET", "/", head, NULL, 0, &r), 304);
    CHECK_INT(web_call(g_port, "a.test", "GET", "/", "If-None-Match: \"other\"\r\n", NULL, 0, &r), 200);

    CHECK_INT(web_call(g_port, "a.test", "HEAD", "/data.bin", NULL, NULL, 0, &r), 200);
    CHECK_STR(reply_header(&r, "Content-Length"), "10");
    CHECK_INT(web_call(g_port, "a.test", "GET", "/data.bin", "Range: bytes=2-4\r\n", NULL, 0, &r), 206);
    CHECK_STR(pf_buf_str(&r.body), "234");
    CHECK_STR(reply_header(&r, "Content-Range"), "bytes 2-4/10");
    CHECK_INT(web_call(g_port, "a.test", "GET", "/data.bin", "Range: bytes=-3\r\n", NULL, 0, &r), 206);
    CHECK_STR(pf_buf_str(&r.body), "789");
    CHECK_INT(web_call(g_port, "a.test", "GET", "/data.bin", "Range: bytes=50-\r\n", NULL, 0, &r), 416);
    CHECK_INT(web_call(g_port, "a.test", "GET", "/data.bin", "Range: bytes=0-1\r\nIf-Range: \"old\"\r\n", NULL, 0, &r), 200);

    CHECK_INT(web_call(g_port, "a.test", "GET", "/text.txt", "Accept-Encoding: gzip\r\n", NULL, 0, &r), 200);
    CHECK_STR(reply_header(&r, "Content-Encoding"), "gzip");
    CHECK_STR(reply_header(&r, "Vary"), "Accept-Encoding");
    CHECK(r.body.len > 18 && r.body.len < 6000 && (unsigned char)r.body.data[0] == 0x1f);
    CHECK_INT(web_call(g_port, "a.test", "GET", "/text.txt", "Accept-Encoding: gzip;q=0\r\n", NULL, 0, &r), 200);
    CHECK_STR(reply_header(&r, "Content-Encoding"), "");
    CHECK_INT(web_call(g_port, "a.test", "GET", "/app.js", "Accept-Encoding: gzip, br\r\n", NULL, 0, &r), 200);
    CHECK_STR(pf_buf_str(&r.body), "pretend-gzip");

    CHECK_INT(web_get(g_port, "a.test", "/sub%20dir/f%C3%BC.txt", &r), 200);
    CHECK_INT(web_get(g_port, "a.test", "/sub%20dir?a=1", &r), 301);
    CHECK_STR(reply_header(&r, "Location"), "/sub%20dir/?a=1");
    CHECK_INT(web_get(g_port, "a.test", "/sub%20dir/", &r), 404);
    g_listing = true;
    CHECK_INT(web_get(g_port, "a.test", "/sub%20dir/", &r), 200);
    CHECK_HAS(pf_buf_str(&r.body), "f%C3%BC.txt");
    CHECK_INT(web_call(g_port, "a.test", "OPTIONS", "/", NULL, NULL, 0, &r), 204);
    CHECK_STR(reply_header(&r, "Allow"), "GET, HEAD, OPTIONS");
    CHECK_INT(web_call(g_port, "a.test", "PUT", "/data.bin", NULL, "x", 1, &r), 405);
    CHECK_INT(web_call(g_port, "a.test", "DELETE", "/data.bin", NULL, NULL, 0, &r), 405);
    g_livereload = true;
    CHECK_INT(web_get(g_port, "a.test", "/", &r), 200);
    CHECK_HAS(pf_buf_str(&r.body), "location.reload()");
    CHECK_HAS(pf_buf_str(&r.body), "</script></body>");
    stop();
    reply_free(&r);
}

static void traversal(void)
{
    static const char *const bad[] = {
        "/../outside.txt", "/%2e%2e/outside.txt", "/..%2foutside.txt", "/%2e%2e%2foutside.txt", "/..%5coutside.txt",
        "/sub%20dir/../../outside.txt", "/%252e%252e/outside.txt", "/.%2e/outside.txt", "/index.html%00.txt",
        "/index.html::$DATA", "/index.html:stream", "/INDEX~1.HTM", "/index.html.", "/index.html%20", "/con", "/%c0%ae%c0%ae/outside.txt",
        "/.env", "/%2eenv", "/.git/config", "/sub%20dir/%2e%2e/%2eenv", "//..//outside.txt", "/data.bin/",
    };
    reply r = {0};
    char outside[PF_PATH_MAX];
    site();
    pf_fmt(outside, sizeof outside, "%s/outside.txt", test_dir());
    pf_write_file(outside, "TOP-SECRET", 10, false);
    start(NULL);
    g_listing = true;
    for (size_t i = 0; i < PF_COUNT(bad); i++) {
        int st = web_get(g_port, "a.test", bad[i], &r);
        if ((st != 400 && st != 404) || strstr(pf_buf_str(&r.body), "SECRET"))
            test_fail(__FILE__, __LINE__, "%s gave %d", bad[i], st);
    }
    CHECK_INT(web_get(g_port, "a.test", "/", &r), 200);
    CHECK_INT(web_get(g_port, "a.test", "/sub%20dir/", &r), 200);
    CHECK(!strstr(pf_buf_str(&r.body), ".env"));
    stop();
    reply_free(&r);
}

/* ---- connections and bodies ------------------------------------------------------------- */
static void keep_alive(void)
{
    web w;
    reply r = {0};
    site();
    start(NULL);
    CHECK(web_open(&w, g_port));
    for (int i = 0; i < 5; i++) {
        CHECK(web_puts(&w, "GET /data.bin HTTP/1.1\r\nHost: a.test\r\n\r\n") && web_read(&w, &r, false, 5000));
        CHECK_INT(r.status, 200);
        CHECK_STR(reply_header(&r, "Connection"), "keep-alive");
    }
    /* Pipelined, the middle one with a body nobody reads. */
    CHECK(web_puts(&w, "GET /data.bin HTTP/1.1\r\nHost: a\r\n\r\nPOST /ignore HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n\r\nGET /"
                       "HEAD / HTTP/1.1\r\nHost: a\r\n\r\nGET /stream HTTP/1.1\r\nHost: a\r\nConnection: close\r\n\r\n"));
    CHECK(web_read(&w, &r, false, 5000));
    CHECK_STR(pf_buf_str(&r.body), "0123456789");
    CHECK(web_read(&w, &r, false, 5000));
    CHECK_STR(pf_buf_str(&r.body), "ok");
    CHECK(web_read(&w, &r, true, 5000));
    CHECK_INT(r.status, 200);
    CHECK(web_read(&w, &r, false, 5000));
    CHECK_STR(pf_buf_str(&r.body), "part part part ");
    CHECK_STR(reply_header(&r, "Transfer-Encoding"), "chunked");
    CHECK(web_ended(&w, 2000));
    web_close(&w);
    CHECK(web_open(&w, g_port)); /* HTTP/1.0 knows no chunks */
    CHECK(web_puts(&w, "GET /stream HTTP/1.0\r\n\r\n") && web_read(&w, &r, false, 5000));
    CHECK_STR(pf_buf_str(&r.body), "part part part ");
    CHECK_STR(reply_header(&r, "Transfer-Encoding"), "");
    web_close(&w);
    stop();
    reply_free(&r);
}

static void bodies(void)
{
    web w;
    reply r = {0};
    pf_buf big = {0};
    start(NULL);
    for (int i = 0; i < 300000; i++) pf_buf_putc(&big, (char)(i * 7));
    CHECK_INT(web_call(g_port, "a", "POST", "/echo", NULL, big.data, big.len, &r), 200);
    CHECK(r.body.len == big.len && memcmp(r.body.data, big.data, big.len) == 0);
    CHECK(web_open(&w, g_port));
    CHECK(web_puts(&w, "PUT /echo HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n"));
    pf_sleep_ms(30);
    CHECK(web_puts(&w, "4;ext=1\r\ndefg\r\n0\r\nTrailer: x\r\n\r\n") && web_read(&w, &r, false, 5000));
    CHECK_STR(pf_buf_str(&r.body), "abcdefg");
    CHECK(web_puts(&w, "POST /echo HTTP/1.1\r\nHost: a\r\nContent-Length: 2\r\nExpect: 100-continue\r\n\r\n") &&
          web_read(&w, &r, false, 5000));
    CHECK_INT(r.status, 100);
    CHECK(web_puts(&w, "hi") && web_read(&w, &r, false, 5000));
    CHECK_STR(pf_buf_str(&r.body), "hi");
    CHECK(web_puts(&w, "POST /echo HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n") && web_read(&w, &r, false, 5000));
    CHECK_INT(r.status, 400);
    CHECK(web_ended(&w, 2000));
    web_close(&w);
    stop();
    pf_buf_free(&big);
    reply_free(&r);
}

/* ---- hostile clients ---------------------------------------------------------------------- */
static void smuggling(void)
{
    static const char *const bad[] = {
        "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 4\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
        "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 0\r\nContent-Length: 44\r\n\r\n",
        "POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding : chunked\r\n\r\n0\r\n\r\n",
        "POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding:\013chunked\r\n\r\n0\r\n\r\n",
        "GET / HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n",
        "GET / HTTP/1.1\nHost: a\n\n\r\n\r\n",
    };
    web w;
    reply r = {0};
    site();
    start(NULL);
    for (size_t i = 0; i < PF_COUNT(bad); i++) {
        CHECK(web_open(&w, g_port));
        web_puts(&w, bad[i]);
        web_puts(&w, "GET /data.bin HTTP/1.1\r\nHost: a\r\n\r\n");
        CHECK(web_read(&w, &r, false, 5000));
        if (r.status < 400) test_fail(__FILE__, __LINE__, "case %d gave %d", (int)i, r.status);
        /* The connection must end: nothing after a doubtful request counts. */
        CHECK(web_ended(&w, 2000) && !strstr(pf_buf_str(&w.in), "0123456789"));
        web_close(&w);
    }
    stop();
    reply_free(&r);
}

static void header_injection(void)
{
    reply r = {0};
    start(NULL);
    pf_atomic_set(&g_header_refused, 0);
    CHECK_INT(web_get(g_port, "a", "/inject", &r), 200);
    CHECK(!strstr(pf_buf_str(&r.head), "stolen"));
    CHECK_INT(pf_atomic_get(&g_header_refused), 3);
    stop();
    reply_free(&r);
}

static void limits(void)
{
    pf_server_opts o;
    web w;
    reply r = {0};
    char big[9000];
    pf_server_defaults(&o);
    o.max_header = 4096;
    o.max_body = 1000;
    start(&o);
    memset(big, 'a', sizeof big);
    CHECK(web_open(&w, g_port) && web_puts(&w, "GET / HTTP/1.1\r\nHost: a\r\nX: ") && web_send(&w, big, sizeof big));
    CHECK(web_read(&w, &r, false, 5000));
    CHECK_INT(r.status, 431);
    CHECK(web_ended(&w, 2000));
    web_close(&w);
    CHECK_INT(web_call(g_port, "a", "POST", "/echo", NULL, big, 1001, &r), 413);
    CHECK_INT(web_call(g_port, "a", "POST", "/echo", NULL, big, 1000, &r), 200);
    CHECK(web_open(&w, g_port)); /* chunked: the total is only known at the end */
    CHECK(web_puts(&w, "POST /echo HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n7d0\r\n") && web_send(&w, big, 2000));
    CHECK(web_read(&w, &r, false, 5000));
    CHECK_INT(r.status, 413);
    web_close(&w);
    CHECK_INT(web_get(g_port, "a", "/silent", &r), 500);
    CHECK_INT(web_get(g_port, "a", "/short", &r), 200);
    CHECK(!r.complete); /* cut off rather than padded */
    stop();
    reply_free(&r);
}

static void slowloris(void)
{
    pf_server_opts o;
    web slow[40], w;
    reply r = {0};
    pf_server_defaults(&o);
    o.workers = 2;
    o.header_timeout_ms = 3000;
    o.body_timeout_ms = 500;
    o.idle_timeout_ms = 800;
    start(&o);
    for (size_t i = 0; i < PF_COUNT(slow); i++) CHECK(web_open(&slow[i], g_port) && web_puts(&slow[i], "GET / HT"));
    /* Twenty times more slow clients than workers, and still served at once. */
    int64_t t = pf_now_ms();
    CHECK_INT(web_get(g_port, "a", "/ignore", &r), 200);
    CHECK(pf_now_ms() - t < 2500);
    for (int step = 0; step < 10; step++) { /* a byte now and then must not extend the limit */
        pf_sleep_ms(300);
        for (size_t i = 0; i < PF_COUNT(slow); i++) web_puts(&slow[i], "T");
    }
    for (size_t i = 0; i < PF_COUNT(slow); i++) {
        if (!web_ended(&slow[i], 2000)) test_fail(__FILE__, __LINE__, "slow client %d is still connected", (int)i);
        web_close(&slow[i]);
    }
    CHECK(web_open(&w, g_port) && web_puts(&w, "POST /echo HTTP/1.1\r\nHost: a\r\nContent-Length: 100\r\n\r\nabc"));
    CHECK(web_read(&w, &r, false, 5000));
    CHECK_INT(r.status, 408);
    web_close(&w);
    CHECK(web_open(&w, g_port) && web_puts(&w, "GET /ignore HTTP/1.1\r\nHost: a\r\n\r\n") && web_read(&w, &r, false, 5000));
    CHECK(web_ended(&w, 5000)); /* idle keep-alive connections end too */
    web_close(&w);
    stop();
    reply_free(&r);
}

static void too_many_connections(void)
{
    pf_server_opts o;
    web w[6];
    reply r = {0};
    pf_server_defaults(&o);
    o.max_conns_per_ip = 5;
    start(&o);
    for (int i = 0; i < 5; i++) CHECK(web_open(&w[i], g_port) && web_puts(&w[i], "GET /ignore HTTP/1.1\r\nHost: a\r\n\r\n") &&
                                      web_read(&w[i], &r, false, 5000));
    CHECK(web_open(&w[5], g_port));
    CHECK(web_read(&w[5], &r, false, 5000) || web_ended(&w[5], 100));
    CHECK(r.status == 503 || r.status == 0);
    for (int i = 0; i < 6; i++) web_close(&w[i]);
    int st = 0; /* the server needs a moment to notice */
    for (int i = 0; i < 100 && st != 200; i++) {
        pf_sleep_ms(50);
        st = web_get(g_port, "a", "/ignore", &r);
    }
    CHECK_INT(st, 200);
    stop();
    reply_free(&r);
}

/* ---- load and shutdown -------------------------------------------------------------------- */
static pf_atomic g_good;
static void client(void *arg)
{
    web w;
    reply r = {0};
    (void)arg;
    if (!web_open(&w, g_port)) return;
    for (int i = 0; i < 200; i++) {
        char msg[200], want[32];
        pf_fmt(want, sizeof want, "message-%d", i);
        pf_fmt(msg, sizeof msg, "POST /echo HTTP/1.1\r\nHost: a\r\nContent-Length: %d\r\n\r\n%s", (int)strlen(want), want);
        int64_t t = pf_now_ms();
        if (web_puts(&w, msg) && web_read(&w, &r, false, 5000) && strcmp(pf_buf_str(&r.body), want) == 0) {
            pf_atomic_add(&g_good, 1);
        } else {
            pf_server_stats st;
            pf_server_get_stats(g_srv, &st);
            fprintf(stderr, "request %d: status %d, body \"%.40s\" after %d ms; %d busy, %d queued, %d connected\n", i, r.status,
                    pf_buf_str(&r.body), (int)(pf_now_ms() - t), (int)st.busy, (int)st.queued, (int)st.connections);
            break;
        }
    }
    web_close(&w);
    reply_free(&r);
}

static void many_clients(void)
{
    pf_thread t[16];
    pf_server_stats st;
    start(NULL);
    pf_atomic_set(&g_good, 0);
    for (size_t i = 0; i < PF_COUNT(t); i++) CHECK(pf_thread_start(&t[i], client, NULL));
    for (size_t i = 0; i < PF_COUNT(t); i++) pf_thread_join(t[i]);
    CHECK_INT(pf_atomic_get(&g_good), 16 * 200);
    pf_server_get_stats(g_srv, &st);
    CHECK_INT(st.requests, 16 * 200);
    CHECK_INT(st.rejected, 0);
    stop();
}

static void graceful_stop(void)
{
    web busy, idle;
    reply r = {0};
    start(NULL);
    CHECK(web_open(&busy, g_port) && web_puts(&busy, "GET /slow HTTP/1.1\r\nHost: a\r\n\r\n"));
    CHECK(web_open(&idle, g_port));
    pf_server_stats st = {0};
    for (int i = 0; i < 500 && (st.busy < 1 || st.connections < 2); i++) {
        pf_sleep_ms(5);
        pf_server_get_stats(g_srv, &st);
    }
    int64_t t = pf_now_ms();
    stop();
    CHECK(pf_now_ms() - t < 4000);
    CHECK(web_read(&busy, &r, false, 1000));
    CHECK_STR(pf_buf_str(&r.body), "slow");
    CHECK_STR(reply_header(&r, "Connection"), "close");
    CHECK(web_ended(&idle, 1000));
    web_close(&busy);
    web_close(&idle);
    reply_free(&r);
}

const pf_test pf_tests[] = {
    {"server: static files", static_files},
    {"server: path traversal", traversal},
    {"server: keep-alive and pipelining", keep_alive},
    {"server: request bodies", bodies},
    {"server: request smuggling", smuggling},
    {"server: header injection", header_injection},
    {"server: size limits", limits},
    {"server: slow clients", slowloris},
    {"server: connection limit", too_many_connections},
    {"server: many clients", many_clients},
    {"server: graceful stop", graceful_stop},
    {NULL, NULL},
};
