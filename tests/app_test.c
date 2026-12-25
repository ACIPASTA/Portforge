/* The whole application in a temporary home folder: control panel security,
 * sites, configuration rollback, and crash recovery with programs that crash
 * on command (see fake_tool.c). */
#include "web.h"

#include "admin/app.h"
#include "core/json.h"
#include "supervisor/ports.h"

#ifndef _WIN32
#include <signal.h>
#endif

#ifdef _WIN32
#define EXE ".exe"
#else
#define EXE ""
#endif

static pf_app *g_app;
static char g_home[PF_PATH_MAX], g_cookie[128], g_csrf[65];
static char g_php[PF_PATH_MAX] = PF_TEST_FAKES "/php/php-cgi" EXE, g_db_dir[PF_PATH_MAX] = PF_TEST_FAKES "/db";
static const char *g_php_more = "";
static int g_php_workers = 2, g_request_s = 2;
static uint16_t g_http, g_https, g_admin, g_db;
static reply g_r; /* the last answer */

/* ---- set-up ------------------------------------------------------------------------- */
static void set_env(const char *name, const char *value)
{
#ifdef _WIN32
    wchar_t n[64], v[PF_PATH_MAX];
    MultiByteToWideChar(CP_UTF8, 0, name, -1, n, PF_COUNT(n));
    MultiByteToWideChar(CP_UTF8, 0, value, -1, v, PF_COUNT(v));
    SetEnvironmentVariableW(n, v);
#else
    setenv(name, value, 1);
#endif
}

static const char *in_home(const char *rel)
{
    static char path[4][PF_PATH_MAX];
    static int next;
    next = (next + 1) % 4;
    pf_fmt(path[next], sizeof path[0], "%s/%s", g_home, rel);
    return path[next];
}

static void put(const char *rel, const char *text)
{
    char dir[PF_PATH_MAX];
    pf_dirname(in_home(rel), dir, sizeof dir);
    CHECK(pf_mkdirs(dir) && pf_write_file(in_home(rel), text, strlen(text), false));
}

static const char *get(const char *path)
{
    static char text[65536];
    pf_buf b = {0};
    text[0] = 0;
    if (pf_read_file(path, sizeof text - 1, &b)) pf_copy_n(text, sizeof text, pf_buf_str(&b), b.len);
    pf_buf_free(&b);
    return text;
}

static void config(const char *server, const char *sites)
{
    pf_buf b = {0};
    pf_buf_printf(&b, "[server]\nhttp_port = %u\nhttps_port = %u\nrequest_timeout = %d\n%s", (unsigned)g_http, (unsigned)g_https, g_request_s, server);
    pf_buf_printf(&b, "[admin]\nport = %u\n[php]\nphp_cgi = %s\nworkers = %d\n%s", (unsigned)g_admin, g_php, g_php_workers, g_php_more);
    pf_buf_puts(&b, "[java]\njava = " PF_TEST_FAKES "/java/bin/java" EXE "\n");
    pf_buf_printf(&b, "[database]\ndir = %s\nport = %u\nstop_timeout = 60\n", g_db_dir, (unsigned)g_db);
    pf_buf_printf(&b, "[site:default]\ndomains = localhost\nroot = sites/default\nruntime = php\n%s", sites);
    put("config/portforge.ini", pf_buf_str(&b));
    pf_buf_free(&b);
}

static void prepare(const char *server, const char *sites)
{
    pf_copy(g_home, sizeof g_home, test_dir());
    g_http = pf_port_any();
    g_https = pf_port_any();
    g_admin = pf_port_any();
    g_db = pf_port_any();
    set_env("PORTFORGE_HOSTS_FILE", in_home("hosts-for-tests"));
    put("hosts-for-tests", "127.0.0.1 localhost\n");
    put("sites/default/index.php", "<?php // fake: echo");
    config(server, sites);
}

static int call(const char *method, const char *path, const char *headers, const char *json)
{
    char host[32];
    pf_fmt(host, sizeof host, "127.0.0.1:%u", (unsigned)g_admin);
    return web_call(g_admin, host, method, path, headers, json, json ? strlen(json) : 0, &g_r);
}

static int api_get(const char *path)
{
    char h[256];
    pf_fmt(h, sizeof h, "Cookie: %s\r\n", g_cookie);
    return call("GET", path, h, NULL);
}

static int api_post(const char *path, const char *json)
{
    char h[512];
    pf_fmt(h, sizeof h, "Cookie: %s\r\nX-CSRF-Token: %s\r\nContent-Type: application/json\r\n", g_cookie, g_csrf);
    return call("POST", path, h, json);
}

/* A value from the last answer, e.g. "database.state". */
static const char *value(const char *path)
{
    static char out[8192];
    char part[64];
    pf_json *j = pf_json_parse(pf_buf_str(&g_r.body), g_r.body.len);
    const pf_json *v = j;
    while (v && *path) {
        size_t n = strcspn(path, ".");
        int64_t index;
        pf_copy_n(part, sizeof part, path, n);
        if (v->type == PF_J_ARR && pf_parse_i64(part, 0, 100000, &index)) {
            v = v->child;
            while (v && index-- > 0) v = v->next;
        } else {
            v = pf_json_get(v, part);
        }
        path += n + (path[n] == '.');
    }
    pf_copy(out, sizeof out, !v ? "(missing)" : v->type == PF_J_STR ? v->str : v->type == PF_J_BOOL ? (v->boolean ? "true" : "false") : "");
    if (v && v->type == PF_J_NUM) pf_copy(out, sizeof out, v->str);
    pf_json_free(j);
    return out;
}

static void sign_in(void)
{
    CHECK_INT(call("GET", "/api/session", NULL, NULL), 200);
    pf_copy_n(g_cookie, sizeof g_cookie, reply_header(&g_r, "Set-Cookie"), strcspn(reply_header(&g_r, "Set-Cookie"), ";"));
    pf_copy(g_csrf, sizeof g_csrf, value("csrf"));
}

static bool start(void)
{
    char err[1024];
    g_app = pf_app_start(g_home, false, err, sizeof err);
    if (!g_app) test_fail(__FILE__, __LINE__, "start: %s", err);
    else {
        g_admin = g_app->admin_port;
        sign_in();
    }
    return g_app != NULL;
}

static void stop(void)
{
    pf_app_stop(g_app);
    g_app = NULL;
    reply_free(&g_r);
}

/* Says why something was refused. */
#define CHECK_DONE(call)                                                                                               \
    do {                                                                                                               \
        int st_ = (call);                                                                                              \
        if (st_ != 200) test_fail(__FILE__, __LINE__, "%s is %d: %.300s", #call, st_, value("error"));                 \
    } while (0)

/* Polls until the value is as wanted. */
static bool settles(const char *path, const char *key, const char *want, int timeout_ms)
{
    int64_t deadline = pf_now_ms() + timeout_ms;
    do {
        api_get(path);
        if (strcmp(value(key), want) == 0) return true;
        pf_sleep_ms(50);
    } while (pf_now_ms() < deadline);
    test_fail(__FILE__, __LINE__, "%s is \"%s\", waited for \"%s\"", key, value(key), want);
    return false;
}

static bool appears(const char *path, const char *text, int timeout_ms)
{
    int64_t deadline = pf_now_ms() + timeout_ms;
    do {
        api_get(path);
        if (strstr(pf_buf_str(&g_r.body), text)) return true;
        pf_sleep_ms(50);
    } while (pf_now_ms() < deadline);
    test_fail(__FILE__, __LINE__, "\"%s\" did not appear in %s: %.1500s", text, path, pf_buf_str(&g_r.body));
    return false;
}

/* Repeats while the answer is "busy": programs need a moment to start. */
static int page_after(const char *host, const char *path, int busy)
{
    int st = 0;
    for (int64_t deadline = pf_now_ms() + 20000; pf_now_ms() < deadline; pf_sleep_ms(50)) {
        st = web_get(g_http, host, path, &g_r);
        if (st != 503 && st != busy) break;
    }
    return st;
}

static int page(const char *host, const char *path) { return page_after(host, path, 503); }

static void kill_process(int64_t pid)
{
    CHECK(pid > 1);
    if (pid <= 1) return; /* 0 would be this test and everything around it */
#ifdef _WIN32
    HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, (DWORD)pid);
    CHECK(h != NULL);
    TerminateProcess(h, 1);
    WaitForSingleObject(h, 5000);
    CloseHandle(h);
#else
    CHECK(kill((pid_t)pid, SIGKILL) == 0);
#endif
}

static bool alive(int64_t pid)
{
    pf_proc p;
    if (pid <= 0 || !pf_proc_adopt(pid, &p)) return false;
    bool up = !pf_proc_has_exited(&p);
    pf_proc_close(&p);
    return up;
}

static bool dies(int64_t pid)
{
    for (int i = 0; i < 300 && alive(pid); i++) pf_sleep_ms(50);
    return !alive(pid);
}

static int64_t db_pid(void)
{
    int64_t pid = 0;
    char text[32];
    pf_copy(text, sizeof text, get(in_home("run/database.pid")));
    return pf_parse_i64(pf_trim(text), 1, INT32_MAX, &pid) ? pid : 0;
}

/* ---- first start --------------------------------------------------------------------- */
static void first_start(void)
{
    char err[1024];
    pf_copy(g_home, sizeof g_home, test_dir());
    set_env("PORTFORGE_HOSTS_FILE", in_home("hosts-for-tests"));
    pf_app *a = pf_app_start(g_home, false, err, sizeof err);
    CHECK(a != NULL);
    if (!a) return;
    CHECK_HAS(get(in_home("config/portforge.ini")), "[site:default]");
    CHECK_HAS(get(in_home("sites/default/index.html")), "PortForge is running");
    CHECK(pf_is_dir(in_home("backups")) && pf_is_dir(in_home("runtimes")));
    /* A second instance on the same data must not start. */
    CHECK(pf_app_start(g_home, false, err, sizeof err) == NULL);
    CHECK_HAS(err, "already running");
    pf_app_stop(a);
    CHECK(!pf_exists(in_home("run/control.token")));
}

/* ---- control panel --------------------------------------------------------------------- */
static void panel_security(void)
{
    char h[1024], token[80];
    prepare("https = off\n", "");
    if (!start()) return;
    CHECK_HAS(reply_header(&g_r, "Set-Cookie"), "HttpOnly");
    CHECK_HAS(reply_header(&g_r, "Set-Cookie"), "SameSite=Strict");
    CHECK_INT(strlen(g_csrf), 64);
    CHECK_STR(reply_header(&g_r, "Cache-Control"), "no-store");

    CHECK_INT(web_get(g_admin, "evil.example", "/api/session", &g_r), 421); /* DNS rebinding */
    CHECK_INT(web_get(g_admin, "evil.example", "/", &g_r), 421);
    CHECK_INT(call("GET", "/api/status", NULL, NULL), 401);
    CHECK_INT(call("GET", "/api/status", "Cookie: pf_session=0000\r\n", NULL), 401);
    CHECK_INT(api_get("/api/status"), 200);
    CHECK_INT(api_get("/api/nothing"), 404);
    CHECK_INT(api_get("/api/service"), 405);

    static const char body[] = "{\"name\":\"php\",\"action\":\"start\"}";
    CHECK_DONE(api_post("/api/service", body));
    pf_fmt(h, sizeof h, "Cookie: %s\r\nContent-Type: application/json\r\n", g_cookie);
    CHECK_INT(call("POST", "/api/service", h, body), 403); /* no CSRF token */
    pf_fmt(h, sizeof h, "Cookie: %s\r\nX-CSRF-Token: %064d\r\nContent-Type: application/json\r\n", g_cookie, 0);
    CHECK_INT(call("POST", "/api/service", h, body), 403);
    pf_fmt(h, sizeof h, "Cookie: %s\r\nX-CSRF-Token: %s\r\nContent-Type: text/plain\r\n", g_cookie, g_csrf);
    CHECK_INT(call("POST", "/api/service", h, body), 415); /* what a form could send */
    pf_fmt(h, sizeof h, "Cookie: %s\r\nX-CSRF-Token: %s\r\nContent-Type: application/json\r\nOrigin: http://evil.example\r\n", g_cookie, g_csrf);
    CHECK_INT(call("POST", "/api/service", h, body), 403);
    pf_fmt(h, sizeof h, "Cookie: %s\r\nSec-Fetch-Site: cross-site\r\n", g_cookie);
    CHECK_INT(call("GET", "/api/status", h, NULL), 403);
    CHECK_INT(api_post("/api/service", "not json"), 400);
    CHECK_INT(api_get("/api/crash?name=../../config/portforge.ini"), 404);
    CHECK_INT(api_get("/api/crash?name=..%2f..%2fx.json"), 404);

    pf_copy_n(token, sizeof token, strrchr(get(in_home("run/control.token")), ' ') + 1, 64);
    pf_fmt(h, sizeof h, "X-PortForge-Token: %s\r\n", token);
    CHECK_INT(call("GET", "/api/status", h, NULL), 200);
    token[5] = token[5] == 'a' ? 'b' : 'a';
    pf_fmt(h, sizeof h, "X-PortForge-Token: %s\r\n", token);
    CHECK_INT(call("GET", "/api/status", h, NULL), 401);

    CHECK_INT(call("GET", "/", NULL, NULL), 200);
    CHECK_HAS(reply_header(&g_r, "Content-Security-Policy"), "default-src 'none'");
    CHECK_STR(reply_header(&g_r, "X-Frame-Options"), "DENY");
    CHECK_INT(call("GET", "/../config/portforge.ini", NULL, NULL), 404);

    CHECK_DONE(api_post("/api/logout", "{}"));
    CHECK_INT(api_get("/api/status"), 401);
    stop();
}

static void password(void)
{
    static const char right[] = "{\"password\":\"a long enough password\"}", wrong[] = "{\"password\":\"guess\"}";
    static const char json[] = "Content-Type: application/json\r\n";
    prepare("https = off\n", "");
    if (!start()) return;
    CHECK_INT(api_post("/api/password", "{\"password\":\"short\"}"), 422);
    CHECK_DONE(api_post("/api/password", right));
    for (int i = 0; i < 200 && call("GET", "/api/session", NULL, NULL) != 200; i++) pf_sleep_ms(50);
    for (int i = 0; i < 200 && api_get("/api/status") != 401; i++) pf_sleep_ms(50); /* old sessions are gone */
    CHECK_INT(call("GET", "/api/session", NULL, NULL), 200);
    CHECK_STR(value("authenticated"), "false");
    CHECK_STR(value("passwordNeeded"), "true");
    CHECK_STR(reply_header(&g_r, "Set-Cookie"), "");
    CHECK_INT(call("POST", "/api/login", json, wrong), 401);
    CHECK_INT(call("POST", "/api/login", json, right), 200);
    pf_copy_n(g_cookie, sizeof g_cookie, reply_header(&g_r, "Set-Cookie"), strcspn(reply_header(&g_r, "Set-Cookie"), ";"));
    pf_copy(g_csrf, sizeof g_csrf, value("csrf"));
    CHECK_INT(api_get("/api/config?file=portforge"), 200);
    CHECK_HAS(value("text"), "password_hash = ********"); /* the hash stays inside */
    CHECK(!strstr(pf_buf_str(&g_r.body), "pbkdf2"));
    CHECK_INT(api_get("/api/settings"), 200);
    CHECK(!strstr(pf_buf_str(&g_r.body), "pbkdf2"));
    int st = 0;
    for (int i = 0; i < 8 && st != 429; i++) st = call("POST", "/api/login", json, wrong);
    CHECK_INT(st, 429);
    CHECK_INT(call("POST", "/api/login", json, right), 429); /* even the right one has to wait */
    CHECK_HAS(get(in_home("config/portforge.ini")), "pbkdf2$");
    stop();
}

static void sites(void)
{
    prepare("https = off\n", "");
    put("sites/shop/index.html", "the shop");
    put("sites/shop/config.inc", "<?php secret");
    if (!start()) return;
    CHECK_INT(web_get(g_http, "shop.test", "/", &g_r), 421);
    CHECK_DONE(api_post("/api/sites", "{\"name\":\"shop\",\"domains\":\"shop.test, *.shop.test\",\"root\":\"sites/shop\",\"runtime\":\"static\"}"));
    CHECK_INT(web_get(g_http, "shop.test", "/", &g_r), 200);
    CHECK_STR(pf_buf_str(&g_r.body), "the shop");
    CHECK_INT(web_get(g_http, "www.SHOP.test:1", "/", &g_r), 200);
    CHECK_INT(web_get(g_http, "shop.test", "/config.inc", &g_r), 404); /* source code */
    CHECK_INT(api_post("/api/sites", "{\"name\":\"shop\",\"domains\":\"x.test\",\"root\":\"sites/shop\"}"), 409);
    CHECK_INT(api_post("/api/sites", "{\"name\":\"two\",\"domains\":\"shop.test\",\"root\":\"sites/two\"}"), 422);
    CHECK_HAS(value("error"), "already used by site");
    CHECK_INT(api_post("/api/sites", "{\"name\":\"Bad/Name\",\"domains\":\"a.test\",\"root\":\"x\"}"), 422);
    CHECK_INT(api_post("/api/sites", "{\"name\":\"two\",\"domains\":\"two.test\\nmode = network\",\"root\":\"x\"}"), 422);
    CHECK_DONE(api_post("/api/sites", "{\"name\":\"store\",\"original\":\"shop\",\"domains\":\"store.test\",\"root\":\"sites/shop\",\"runtime\":\"static\"}"));
    CHECK_INT(web_get(g_http, "shop.test", "/", &g_r), 421);
    CHECK_INT(web_get(g_http, "store.test", "/", &g_r), 200);
    CHECK_DONE(api_post("/api/sites", "{\"name\":\"fresh\",\"domains\":\"fresh.test\",\"root\":\"sites/fresh\",\"runtime\":\"static\",\"create\":true}"));
    CHECK_INT(web_get(g_http, "fresh.test", "/", &g_r), 200);
    CHECK_DONE(api_post("/api/hosts", "{}"));
    CHECK_STR(value("ok"), "true");
    CHECK_HAS(get(in_home("hosts-for-tests")), "127.0.0.1 store.test");
    CHECK_HAS(get(in_home("hosts-for-tests")), "127.0.0.1 localhost\n");
    CHECK_DONE(api_post("/api/sites/delete", "{\"name\":\"store\"}"));
    CHECK_INT(web_get(g_http, "store.test", "/", &g_r), 421);
    CHECK(pf_exists(in_home("sites/shop/index.html"))); /* the files stay */
    CHECK_INT(web_get(g_http, "127.0.0.1", "/info.txt", &g_r), 404);
    appears("/api/traffic", "\"host\":\"store.test\"", 2000);
    stop();
}

static void config_rollback(void)
{
    char version[64], msg[512];
    prepare("https = off\n", "");
    if (!start()) return;
    CHECK_DONE(api_post("/api/settings", "{\"values\":{\"server.workers\":\"12\"}}"));
    CHECK_HAS(get(in_home("config/portforge.ini")), "workers = 12");
    CHECK_INT(api_post("/api/settings", "{\"values\":{\"server.workers\":\"many\"}}"), 422);
    CHECK_INT(api_post("/api/settings", "{\"values\":{\"admin.password_hash\":\"x\"}}"), 422);
    CHECK_HAS(get(in_home("config/portforge.ini")), "workers = 12");
    CHECK_INT(api_get("/api/config?file=portforge"), 200);
    pf_copy(version, sizeof version, value("versions.0.version"));
    CHECK(version[0] == '2');
    CHECK_INT(api_post("/api/config", "{\"file\":\"portforge\",\"text\":\"[server\"}"), 422);
    pf_fmt(msg, sizeof msg, "{\"file\":\"portforge\",\"version\":\"%s\"}", version);
    CHECK_DONE(api_post("/api/config", msg));
    CHECK(!strstr(get(in_home("config/portforge.ini")), "workers = 12"));
    CHECK_INT(api_post("/api/config", "{\"file\":\"portforge\",\"version\":\"../../x\"}"), 404);
    CHECK_INT(api_post("/api/config", "{\"file\":\"other\",\"text\":\"\"}"), 404);

    /* A port that somebody else holds is refused and nothing changes. */
    uint16_t taken = pf_port_any();
    pf_sock other = pf_sock_listen("127.0.0.1", taken, 1, NULL);
    pf_fmt(msg, sizeof msg, "{\"values\":{\"server.http_port\":\"%u\"}}", (unsigned)taken);
    CHECK_INT(api_post("/api/settings", msg), 422);
    CHECK_HAS(value("error"), "already used");
    CHECK_INT(page("localhost", "/"), 200);
    pf_sock_close(other);

    /* PHP checks its own file. */
    CHECK_INT(api_post("/api/config", "{\"file\":\"php\",\"text\":\"bogus[\"}"), 422);
    CHECK_HAS(value("error"), "syntax error");
    CHECK_DONE(api_post("/api/config", "{\"file\":\"php\",\"text\":\"memory_limit = 1G\"}"));
    CHECK_STR(get(in_home("config/php.ini")), "memory_limit = 1G");
    stop();

    /* Broken by hand: PortForge still comes up, with the last good version. */
    put("config/portforge.ini", "[server\nthis is broken");
    if (!start()) return;
    CHECK_INT(page("localhost", "/"), 200);
    CHECK_INT(api_get("/api/sites"), 200);
    CHECK(value("problems")[0] != 0);
    stop();
}

static pf_atomic g_started, g_all_started;
static void start_programs(void *arg)
{
    const char *argv[] = {PF_TEST_CORE, "version", NULL};
    pf_proc_spec spec;
    pf_proc_spec_init(&spec);
    spec.argv = argv;
    (void)arg;
    for (int i = 0; i < 60; i++) {
        pf_proc p;
        char err[256];
        if (!pf_proc_spawn(&spec, &p, err, sizeof err)) continue;
        if (pf_proc_wait(&p, 20000)) pf_atomic_add(&g_started, 1);
        pf_proc_close(&p);
    }
    pf_atomic_set(&g_all_started, 1);
}

/* A setting that restarts the web server closes its port and opens it again.
 * A program that starts just then holds a copy of the port for a moment. */
static void port_again(void)
{
    uint16_t port = pf_port_any();
    int opened = 0, refused = 0;
    pf_thread t;
    pf_atomic_set(&g_started, 0);
    pf_atomic_set(&g_all_started, 0);
    if (!pf_thread_start(&t, start_programs, NULL)) {
        CHECK(!"a thread");
        return;
    }
    while (!pf_atomic_get(&g_all_started)) {
        pf_sock s = pf_sock_listen("127.0.0.1", port, 8, NULL);
        if (s == PF_BAD_SOCK) refused++;
        else opened++;
        pf_sleep_ms(1);
        if (s != PF_BAD_SOCK) pf_sock_close(s);
    }
    pf_thread_join(t);
    CHECK_INT(pf_atomic_get(&g_started), 60);
    CHECK(opened > 0);
    CHECK_INT(refused, 0);
}

static void port_conflict(void)
{
    prepare("https = off\n", "");
    pf_sock other = pf_sock_listen("127.0.0.1", g_http, 1, NULL);
    CHECK(other != PF_BAD_SOCK);
    if (start()) {
        api_get("/api/status");
        CHECK_STR(value("http.state"), "failed");
        CHECK_HAS(value("http.error"), "already used by");
        api_get("/api/ports");
        CHECK_STR(value("0.free"), "false");
        CHECK_STR(value("0.ours"), "false");
        char pid[32];
        pf_fmt(pid, sizeof pid, "%lld", (long long)pf_self_pid());
        CHECK_STR(value("0.ownerPid"), pid);
        CHECK_DONE(api_post("/api/ports", "{\"setting\":\"server.http_port\"}"));
        int64_t port = 0;
        CHECK(pf_parse_i64(value("port"), 1, 65535, &port) && port != g_http);
        g_http = (uint16_t)port;
        CHECK_INT(page("localhost", "/"), 200);
        api_get("/api/status");
        CHECK_STR(value("http.state"), "running");
        stop();
    }
    pf_sock_close(other);
}

/* ---- HTTPS ------------------------------------------------------------------------------- */
static bool find_cert(void *ctx, const char *name, const pf_statinfo *st)
{
    (void)st;
    if (pf_ends_i(name, ".crt")) pf_fmt(ctx, PF_PATH_MAX, "%s/data/certs/%s", g_home, name);
    return true;
}

static void https(void)
{
    char err[256], cert[PF_PATH_MAX], key[PF_PATH_MAX], local[PF_PATH_MAX] = "";
    pf_buf extra = {0};
    web w;
    if (!pf_tls_available()) {
        test_skip("built without TLS");
        return;
    }
    prepare("", "");
    pf_tls_global_init();
    CHECK(pf_mkdirs(in_home("own")) &&
          pf_tls_local_cert(in_home("own"), "custom.example", cert, key, sizeof cert, err, sizeof err));
    pf_tls_global_free();
    put("sites/own/index.html", "own certificate");
    put("sites/dev/index.html", "dev certificate");
    pf_buf_printf(&extra, "[site:own]\ndomains = custom.example\nroot = sites/own\ncert = %s\nkey = %s\n"
                          "[site:dev]\ndomains = dev.test\nroot = sites/dev\nforce_https = on\n"
                          "[site:plain]\ndomains = plain.test\nroot = sites/dev\nhttps = off\n", cert, key);
    config("", pf_buf_str(&extra));
    pf_buf_free(&extra);
    if (!start()) return;
    pf_list_dir(in_home("data/certs"), find_cert, local);
    CHECK(local[0] != 0);
    CHECK(web_open_tls(&w, g_https, "dev.test", local));
    CHECK(web_puts(&w, "GET / HTTP/1.1\r\nHost: dev.test\r\n\r\n") && web_read(&w, &g_r, false, 5000));
    CHECK_STR(pf_buf_str(&g_r.body), "dev certificate");
    CHECK(web_puts(&w, "GET / HTTP/1.1\r\nHost: plain.test\r\n\r\n") && web_read(&w, &g_r, false, 5000));
    CHECK_INT(g_r.status, 421);
    web_close(&w);
    CHECK(web_open_tls(&w, g_https, "custom.example", cert)); /* chosen by SNI */
    CHECK(web_puts(&w, "GET / HTTP/1.1\r\nHost: custom.example\r\n\r\n") && web_read(&w, &g_r, false, 5000));
    CHECK_STR(pf_buf_str(&g_r.body), "own certificate");
    web_close(&w);
    CHECK(!web_open_tls(&w, g_https, "stranger.test", local)); /* not in the certificate */
    CHECK_INT(web_get(g_http, "dev.test", "/a?b=1", &g_r), 308);
    pf_fmt(err, sizeof err, "https://dev.test:%u/a?b=1", (unsigned)g_https);
    CHECK_STR(reply_header(&g_r, "Location"), err);
    stop();
}

/* ---- PHP ------------------------------------------------------------------------------------ */
static void php_requests(void)
{
    char big[70000];
    prepare("https = off\n", "[site:front]\ndomains = front.test\nroot = sites/front\nruntime = php\nfallback = /index.php\n");
    put("sites/default/page.php", "<?php // fake: echo");
    put("sites/default/missing.php", "<?php // fake: missing");
    put("sites/default/inject.php", "<?php // fake: inject");
    put("sites/default/big.php", "<?php // fake: big");
    put("sites/default/early.php", "<?php // fake: early");
    put("sites/default/lib.PHTML", "<?php secret");
    put("sites/front/index.php", "<?php // fake: echo");
    put("sites/front/style.css", "body{}");
    if (!start()) return;
    CHECK_INT(page("localhost", "/page.php/extra/path?x=1&y=2"), 200);
    CHECK_STR(reply_header(&g_r, "X-Fake"), "yes");
    CHECK_HAS(pf_buf_str(&g_r.body), "\nSCRIPT_NAME=/page.php\n");
    CHECK_HAS(pf_buf_str(&g_r.body), "\nPATH_INFO=/extra/path\n");
    CHECK_HAS(pf_buf_str(&g_r.body), "\nQUERY_STRING=x=1&y=2\n");
    CHECK_HAS(pf_buf_str(&g_r.body), "\nREMOTE_ADDR=127.0.0.1\n");
    CHECK_HAS(pf_buf_str(&g_r.body), "\nREDIRECT_STATUS=200\n");
    CHECK_INT(web_call(g_http, "localhost", "POST", "/page.php", "Content-Type: text/x\r\nProxy: evil\r\nX_Real: spoof\r\nX-Real: ok\r\n", "hello", 5, &g_r), 200);
    CHECK_HAS(pf_buf_str(&g_r.body), "\nCONTENT_LENGTH=5\n");
    CHECK_HAS(pf_buf_str(&g_r.body), "\nHTTP_X_REAL=ok\n");
    CHECK_HAS(pf_buf_str(&g_r.body), "body:5:hello");
    CHECK(!strstr(pf_buf_str(&g_r.body), "HTTP_PROXY") && !strstr(pf_buf_str(&g_r.body), "spoof"));
    CHECK_INT(web_call(g_http, "localhost", "POST", "/page.php", "Transfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n0\r\n", NULL, 0, &g_r), 200);
    CHECK_HAS(pf_buf_str(&g_r.body), "\nCONTENT_LENGTH=3\n");
    CHECK_HAS(pf_buf_str(&g_r.body), "body:3:abc");
    memset(big, 'u', sizeof big);
    CHECK_INT(web_call(g_http, "localhost", "POST", "/page.php", NULL, big, sizeof big, &g_r), 200);
    CHECK_HAS(pf_buf_str(&g_r.body), "body:70000:uuu");
    CHECK_INT(web_call(g_http, "localhost", "POST", "/early.php", NULL, big, sizeof big, &g_r), 200);
    CHECK_INT(page("localhost", "/big.php"), 200);
    CHECK(g_r.complete && g_r.body.len > 40000 * 65);
    CHECK_INT(page("localhost", "/missing.php"), 404);
    CHECK_INT(page("localhost", "/inject.php"), 200); /* longer than its own Content-Length */
    CHECK(g_r.complete);
    CHECK_STR(pf_buf_str(&g_r.body), "pid");
    CHECK_STR(reply_header(&g_r, "Transfer-Encoding"), "");
    CHECK_STR(reply_header(&g_r, "X-Ok"), "1");
    CHECK_INT(page("localhost", "/lib.PHTML"), 404);
    CHECK_INT(page("localhost", "/page.php%20"), 400);
    CHECK_INT(page("localhost", "/nothing.php"), 404);
    CHECK_INT(page("front.test", "/any/pretty/url?q=1"), 200);
    CHECK_HAS(pf_buf_str(&g_r.body), "\nREQUEST_URI=/any/pretty/url?q=1\n");
    CHECK_HAS(pf_buf_str(&g_r.body), "\nSCRIPT_NAME=/index.php\n");
    CHECK_INT(page("front.test", "/style.css"), 200);
    CHECK_STR(pf_buf_str(&g_r.body), "body{}");
    CHECK_DONE(api_post("/api/service", "{\"name\":\"php\",\"action\":\"stop\"}"));
    CHECK_INT(web_get(g_http, "localhost", "/page.php", &g_r), 503);
    CHECK_INT(web_get(g_http, "front.test", "/style.css", &g_r), 200);
    CHECK_DONE(api_post("/api/service", "{\"name\":\"php\",\"action\":\"start\"}"));
    CHECK_INT(page("localhost", "/page.php"), 200);
    stop();
}

static void php_crashes(void)
{
    prepare("https = off\n", "");
    put("sites/default/page.php", "<?php // fake: echo");
    put("sites/default/crash.php", "<?php // fake: crash");
    put("sites/default/halfway.php", "<?php // fake: halfway");
    put("sites/default/hang.php", "<?php // fake: hang");
    put("sites/default/garbage.php", "<?php // fake: garbage");
    put("sites/default/noheader.php", "<?php // fake: noheader");
    put("sites/default/stderr.php", "<?php // fake: stderr");
    if (!start()) return;
    CHECK_INT(page("localhost", "/crash.php"), 502);
    CHECK_INT(page("localhost", "/page.php"), 200); /* the other worker, or the replacement */
    CHECK_INT(page("localhost", "/halfway.php"), 200);
    CHECK(!g_r.complete); /* an unfinished page is not passed off as whole */
    CHECK_INT(page("localhost", "/garbage.php"), 502);
    CHECK_INT(page("localhost", "/noheader.php"), 502);
    int64_t t = pf_now_ms();
    CHECK_INT(page("localhost", "/hang.php"), 504);
    CHECK(pf_now_ms() - t < 12000);
    CHECK_INT(page("localhost", "/page.php"), 200);
    CHECK_INT(page("localhost", "/stderr.php"), 200);
    appears("/api/logs?source=php&level=error", "PHP Fatal error:  Uncaught Error: broken in page.php:3 [/stderr.php]", 15000);
    appears("/api/history", "\"event\":\"crash\"", 15000);
    appears("/api/history", "\"event\":\"hang\"", 15000);
    char path[256];
    pf_fmt(path, sizeof path, "/api/crash?name=%s", value("0.report"));
    CHECK_INT(api_get(path), 200);
    CHECK_HAS(value("service"), "php-");
    stop();
    if (!start()) return;
    appears("/api/history", "\"event\":\"hang\"", 15000); /* a restart forgets nothing */
    CHECK_INT(api_get(path), 200);
    stop();
}

static pf_atomic g_ok;
static void reload_page(void *arg)
{
    reply r = {0};
    (void)arg;
    for (int i = 0; i < 25; i++)
        if (web_get(g_http, "localhost", "/page.php", &r) == 200 && r.complete) pf_atomic_add(&g_ok, 1);
    reply_free(&r);
}

static void php_recycling(void)
{
    pf_thread t[4];
    g_php_more = "max_requests = 3\nmemory_mb = 100\n";
    g_request_s = 30; /* a slow computer may take a while to start new ones */
    prepare("https = off\n", "");
    g_request_s = 2;
    g_php_more = "";
    put("sites/default/page.php", "<?php // fake: echo");
    put("sites/default/hog.php", "<?php // fake: hog");
    if (!start()) return;
    CHECK_INT(page("localhost", "/page.php"), 200);
    /* Workers end after three requests all the time; no visitor may notice. */
    pf_atomic_set(&g_ok, 0);
    for (size_t i = 0; i < PF_COUNT(t); i++) CHECK(pf_thread_start(&t[i], reload_page, NULL));
    for (size_t i = 0; i < PF_COUNT(t); i++) pf_thread_join(t[i]);
    CHECK_INT(pf_atomic_get(&g_ok), 100);
    CHECK_INT(page("localhost", "/hog.php"), 502);
    appears("/api/history", "\"event\":\"memory-limit\"", 15000);
    CHECK_INT(page("localhost", "/page.php"), 200);
    stop();
}

/* Which request of its PHP process the page was. */
static void stand_in_line(void *arg)
{
    reply r = {0};
    char num[16] = "";
    if (web_get(g_http, "localhost", "/hold.php", &r) == 200) {
        const char *p = strstr(pf_buf_str(&r.body), "request=");
        if (p) pf_copy_n(num, sizeof num, p + 8, strcspn(p + 8, "\n"));
    }
    if (!pf_parse_i64(num, 1, 1000, arg)) *(int64_t *)arg = 0;
    reply_free(&r);
}

static void php_order(void)
{
    pf_thread t[6];
    int64_t turn[PF_COUNT(t)] = {0};
    g_php_workers = 1;
    g_request_s = 30;
    prepare("https = off\n", "");
    g_php_workers = g_request_s = 2;
    put("sites/default/hold.php", "<?php // fake: hold");
    if (!start()) return;
    CHECK_INT(page("localhost", "/"), 200);
    bool ok = settles("/api/status", "http.busy", "0", 5000);
    int n = 0;
    while (ok && n < (int)PF_COUNT(t)) {
        char busy[16];
        CHECK(pf_thread_start(&t[n], stand_in_line, &turn[n]));
        pf_fmt(busy, sizeof busy, "%d", ++n);
        ok = settles("/api/status", "http.busy", busy, 10000);
        pf_sleep_ms(50); /* from there to the line it is only a step */
    }
    put("sites/default/go", "");
    for (int i = 0; i < n; i++) pf_thread_join(t[i]);
    for (int i = 0; i < n; i++) CHECK_INT(turn[i], i + 2);
    stop();
}

/* ---- Java ------------------------------------------------------------------------------------- */
static void java_app(void)
{
    prepare("https = off\n", "[site:app]\ndomains = app.test\nruntime = java\njar = apps/app.jar\nhealth_path = /health\nstop_path = /stop\n");
    put("apps/app.jar", "not really a jar");
    if (!start()) return;
    CHECK_INT(page("app.test", "/hello?a=b"), 200);
    CHECK_STR(reply_header(&g_r, "X-Java"), "yes");
    CHECK_HAS(pf_buf_str(&g_r.body), "GET /hello?a=b HTTP/1.1\r\nHost: app.test\r\n");
    CHECK_HAS(pf_buf_str(&g_r.body), "X-Forwarded-For: 127.0.0.1\r\n");
    CHECK_INT(web_call(g_http, "app.test", "GET", "/", "X-Forwarded-Proto: https\r\nConnection: X-Secret\r\nX-Secret: 1\r\n", NULL, 0, &g_r), 200);
    CHECK_HAS(pf_buf_str(&g_r.body), "X-Forwarded-Proto: http\r\n");
    CHECK(!strstr(pf_buf_str(&g_r.body), "X-Secret"));
    CHECK_INT(web_get(g_http, "app.test", "/crash", &g_r), 502);
    CHECK_INT(page_after("app.test", "/again", 502), 200);
    CHECK_INT(page("localhost", "/"), 200); /* nobody else noticed */
    appears("/api/logs?source=java", "java.lang.OutOfMemoryError", 15000);
    appears("/api/history", "\"service\":\"java-app\",\"event\":\"crash\"", 15000);
    stop();
}

/* ---- database ------------------------------------------------------------------------------------ */
static void db_command(const char *action)
{
    char msg[64];
    pf_fmt(msg, sizeof msg, "{\"name\":\"database\",\"action\":\"%s\"}", action);
    CHECK_DONE(api_post("/api/service", msg));
}

static bool db_up(void) { return settles("/api/status", "database.state", "running", 30000); }

static void db_recovery(void)
{
    prepare("https = off\n", "");
    if (!start()) return;
    api_get("/api/status");
    CHECK_STR(value("database.state"), "stopped");
    db_command("start");
    CHECK(db_up());
    CHECK(pf_is_dir(in_home("data/mariadb/mysql")) && pf_exists(in_home("config/my.ini")));
    CHECK(pf_exists(in_home("run/database.running")) && !pf_exists(in_home("data/private/db-provision.sql")));

    /* Killed from outside: back within seconds, and the log is understood. */
    int64_t pid = db_pid();
    CHECK(alive(pid));
    kill_process(pid);
    for (int i = 0; i < 200 && (db_pid() == pid || db_pid() == 0); i++) pf_sleep_ms(50);
    CHECK(db_up() && db_pid() != pid);
    appears("/api/history", "\"event\":\"recovered\"", 15000);
    CHECK_HAS(pf_buf_str(&g_r.body), "\"event\":\"unclean-shutdown\"");
    api_get("/api/status");
    CHECK_STR(value("database.recovered"), "true");

    pid = db_pid();
    db_command("stop");
    CHECK(settles("/api/status", "database.state", "stopped", 20000));
    CHECK(!alive(pid) && !pf_exists(in_home("run/database.running")) && !pf_exists(in_home("run/database.pid")));

    stop();
}

static void db_damaged_aria(void)
{
    /* Damaged Aria log: diagnosed, saved, repaired, started. */
    prepare("https = off\n", "");
    if (!start()) return;
    db_command("start");
    CHECK(db_up());
    db_command("stop");
    CHECK(settles("/api/status", "database.state", "stopped", 20000));
    put("data/mariadb/aria_log.00000001", "damaged");
    put("data/mariadb/aria_log_control", "control");
    db_command("start");
    CHECK(db_up());
    CHECK(!pf_exists(in_home("data/mariadb/aria_log.00000001")) && pf_exists(in_home("data/mariadb/aria_log_control")));
    appears("/api/history", "\"event\":\"aria-repaired\"", 15000);
    stop();
}

static void db_damaged_pages(void)
{
    /* Damaged pages: gives up instead of looping, and explains the way out. */
    prepare("https = off\n", "");
    if (!start()) return;
    db_command("start");
    CHECK(db_up());
    db_command("stop");
    CHECK(settles("/api/status", "database.state", "stopped", 20000));
    put("data/mariadb/ibdata1", "corrupt");
    db_command("start");
    CHECK(settles("/api/status", "database.state", "failed", 30000));
    CHECK_STR(value("database.corrupt"), "true");
    CHECK_HAS(value("database.findings"), "rescue mode");
    CHECK_DONE(api_post("/api/db/rescue", "{\"level\":1}"));
    CHECK(db_up());
    CHECK_STR(value("database.rescue"), "1");
    CHECK_INT(api_post("/api/db/query", "{\"sql\":\"DELETE\",\"write\":true}"), 409); /* read-only */
    CHECK_DONE(api_post("/api/db/backup", "{}"));
    char msg[256];
    pf_fmt(msg, sizeof msg, "{\"name\":\"%s\"}", value("name"));
    CHECK_INT(api_post("/api/db/restore", msg), 409);
    CHECK_DONE(api_post("/api/db/rebuild", msg));
    CHECK(db_up());
    CHECK_STR(value("database.rescue"), "0");
    CHECK_STR(value("database.corrupt"), "false");
    CHECK_STR(get(in_home("data/mariadb/ibdata1")), "data");
    CHECK_HAS(get(in_home("data/private/fake.restored")), "CREATE DATABASE shop");
    appears("/api/history", "\"event\":\"rebuilt\"", 15000);
    stop();
    CHECK(!pf_exists(in_home("run/database.pid")));
}

static void db_foreign_files(void)
{
    prepare("https = off\n", "");
    put("data/mariadb/holiday.txt", "not a database");
    if (!start()) return;
    db_command("start");
    CHECK(settles("/api/status", "database.state", "failed", 30000));
    CHECK_HAS(value("database.error"), "left untouched");
    CHECK_STR(get(in_home("data/mariadb/holiday.txt")), "not a database");
    stop();
}

static void db_config(void)
{
    prepare("https = off\n", "");
    if (!start()) return;
    db_command("start");
    CHECK(db_up());
    int64_t pid = db_pid();
    CHECK_INT(api_post("/api/config", "{\"file\":\"mysql\",\"text\":\"[mysqld]\\nbogus=1\\n\"}"), 422);
    CHECK_HAS(value("error"), "unknown variable");
    CHECK_INT(db_pid(), pid); /* refused before anything was restarted */
    CHECK_DONE(api_post("/api/config", "{\"file\":\"mysql\",\"text\":\"[mysqld]\\nmax_connections=50\\n\"}"));
    CHECK(db_pid() != pid && db_pid() != 0);
    CHECK_HAS(get(in_home("config/my.ini")), "max_connections=50");
    /* Passes the check but does not start: the old file comes back by itself. */
    CHECK_INT(api_post("/api/config", "{\"file\":\"mysql\",\"text\":\"[mysqld]\\nfake_fail_start\\n\"}"), 422);
    CHECK_HAS(value("error"), "the previous one is active again");
    CHECK_HAS(get(in_home("config/my.ini")), "max_connections=50");
    CHECK(db_up());
    db_command("stop");
    CHECK(settles("/api/status", "database.state", "stopped", 20000));
    put("config/my.ini", "[mysqld]\nbogus=1\n"); /* broken by hand while stopped */
    db_command("start");
    CHECK(db_up());
    CHECK_HAS(get(in_home("config/my.ini")), "max_connections=50");
    appears("/api/history", "\"event\":\"config-rollback\"", 15000);
    stop();
}

static void db_backups(void)
{
    char name[128], msg[256], safety[PF_PATH_MAX];
    prepare("https = off\n", "");
    if (!start()) return;
    CHECK_INT(api_post("/api/db/backup", "{}"), 409); /* not running */
    db_command("start");
    CHECK(db_up());
    CHECK_DONE(api_post("/api/db/backup", "{}"));
    pf_copy(name, sizeof name, value("name"));
    CHECK(pf_starts(name, "manual-"));
    pf_fmt(safety, sizeof safety, "backups/%s", name);
    CHECK_HAS(get(in_home(safety)), "-- Dump completed");

    /* Half a dump never shows up as a backup. */
    put("data/private/fake.dump-short", "");
    CHECK_INT(api_post("/api/db/backup", "{}"), 409);
    CHECK_HAS(value("error"), "incomplete");
    pf_fmt(msg, sizeof msg, "{\"name\":\"%s\"}", name);
    CHECK_INT(api_post("/api/db/restore", msg), 409); /* no safety backup, no restore */
    CHECK_HAS(value("error"), "nothing was changed");
    CHECK(!pf_exists(in_home("data/private/fake.restored")));
    pf_remove(in_home("data/private/fake.dump-short"));
    api_get("/api/db");
    CHECK_STR(value("backups.0.name"), name);
    CHECK_STR(value("backups.1.name"), "(missing)");

    CHECK_DONE(api_post("/api/db/restore", msg));
    CHECK_HAS(get(in_home("data/private/fake.restored")), "CREATE DATABASE shop");
    api_get("/api/db");
    CHECK_HAS(pf_buf_str(&g_r.body), "\"kind\":\"safety\"");

    /* A restore that breaks off brings the state before it back. */
    put("backups/manual-20200101-000000-000.sql", "BOOM\n-- Dump completed\n");
    pf_remove(in_home("data/private/fake.restored"));
    CHECK_INT(api_post("/api/db/restore", "{\"name\":\"manual-20200101-000000-000.sql\"}"), 409);
    CHECK_HAS(value("error"), "ERROR 1064");
    CHECK_HAS(value("error"), "The previous state was brought back");
    CHECK_HAS(get(in_home("data/private/fake.restored")), "CREATE DATABASE shop");
    put("backups/manual-20200101-000000-001.sql", "half a file");
    CHECK_INT(api_post("/api/db/restore", "{\"name\":\"manual-20200101-000000-001.sql\"}"), 409);
    CHECK_INT(api_post("/api/db/restore", "{\"name\":\"../config/portforge.ini\"}"), 409);
    CHECK_INT(api_post("/api/db/backup/delete", "{\"name\":\"../config/portforge.ini\"}"), 404);
    CHECK_DONE(api_post("/api/db/backup/delete", msg));
    CHECK(!pf_exists(in_home(safety)));

    CHECK_DONE(api_post("/api/db/query", "{\"sql\":\"SELECT '<a>' & 1\"}"));
    CHECK_HAS(value("results.0.rows.0.0"), "SELECT '<a>' & 1");
    CHECK_INT(api_post("/api/db/query", "{\"sql\":\"BOOM\"}"), 409);
    CHECK_HAS(value("error"), "ERROR 1064");
    CHECK_INT(api_get("/api/db/rows?schema=a%60b&table=t%60%3Bdrop"), 200);
    CHECK_HAS(value("results.0.rows.0.0"), "`a``b`.`t``;drop`"); /* names are quoted */
    stop();
}

/* ---- the core itself crashes ------------------------------------------------------------------------ */
static bool run_core(pf_proc *p)
{
    char err[256];
    const char *argv[] = {PF_TEST_CORE, "run", "--quiet", "--home", g_home, NULL};
    pf_proc_spec spec;
    pf_proc_spec_init(&spec);
    spec.argv = argv;
    spec.detached = true;
    pf_remove(in_home("run/control.token"));
    if (!pf_proc_spawn(&spec, p, err, sizeof err)) return false;
    for (int i = 0; i < 600; i++) {
        if (pf_exists(in_home("run/control.token")) && call("GET", "/api/session", NULL, NULL) == 200) return true;
        pf_sleep_ms(50);
    }
    return false;
}

static void core_crash(void)
{
    pf_proc p;
    int64_t worker = 0, database;
    prepare("https = off\n", "");
    CHECK(run_core(&p));
    sign_in();
    db_command("start");
    CHECK(db_up());
    CHECK_INT(page("localhost", "/"), 200);
    CHECK(pf_parse_i64(pf_buf_str(&g_r.body) + 4, 1, INT32_MAX, &worker) || (worker = strtoll(pf_buf_str(&g_r.body) + 4, NULL, 10)) > 0);
    database = db_pid();
    CHECK(alive(worker) && alive(database));
    kill_process(p.pid);
    pf_proc_close(&p);
    CHECK(dies(worker));    /* no orphaned PHP keeps a port or a file */
    CHECK(alive(database)); /* the data keeps being served and is not torn */

    if (!start()) return;
    CHECK(db_up());
    CHECK_INT(db_pid(), database); /* taken over, not started twice */
    appears("/api/history", "\"event\":\"adopted\"", 15000);
    CHECK_INT(page("localhost", "/"), 200);
    stop();
    CHECK(!alive(database));
    CHECK(!pf_exists(in_home("run/database.running")));
}

/* The command line against a running instance, then a clean end. */
static int cli(const char *a, const char *b, const char *c, pf_buf *out)
{
    char err[256];
    pf_cmd cmd = {0};
    pf_run r = {-1, false};
    pf_cmd_arg(&cmd, PF_TEST_CORE);
    pf_cmd_arg(&cmd, a);
    if (b) pf_cmd_arg(&cmd, b);
    if (c) pf_cmd_arg(&cmd, c);
    pf_cmd_arg(&cmd, "--home");
    pf_cmd_arg(&cmd, g_home);
    out->len = 0;
    pf_cmd_run(&cmd, PF_BAD_FILE, PF_BAD_FILE, out, 60000, &r, err, sizeof err);
    pf_cmd_free(&cmd);
    return r.exit_code;
}

static void command_line(void)
{
    pf_proc p;
    pf_buf out = {0};
    prepare("https = off\n", "[site:x]\ndomains = x.test\nroot = sites/default\n");
    CHECK_INT(cli("status", NULL, NULL, &out), 3);
    CHECK_INT(cli("check", NULL, NULL, &out), 0);
    CHECK_HAS(pf_buf_str(&out), "is valid (2 sites)");
    CHECK_INT(cli("hosts", "apply", NULL, &out), 0);
    CHECK_HAS(get(in_home("hosts-for-tests")), "127.0.0.1 x.test");
    CHECK_INT(cli("hosts", "remove", NULL, &out), 0);
    CHECK(!strstr(get(in_home("hosts-for-tests")), "x.test"));
    CHECK_INT(cli("nonsense", NULL, NULL, &out), 2);
    CHECK(run_core(&p));
    CHECK_INT(cli("start", "database", NULL, &out), 0);
    sign_in();
    CHECK(db_up());
    CHECK_INT(cli("status", NULL, NULL, &out), 0);
    CHECK_HAS(pf_buf_str(&out), "database");
    CHECK_INT(cli("restart", "nonsense", NULL, &out), 1);
    CHECK_INT(cli("shutdown", NULL, NULL, &out), 0);
    CHECK(pf_proc_wait(&p, 10000) && p.exit_code == 0);
    CHECK(!pf_exists(in_home("run/database.running"))); /* flushed first */
    pf_proc_close(&p);
    pf_buf_free(&out);
    reply_free(&g_r);
}

/* ---- the end of a Windows session ---------------------------------------------------------------------- */
#ifdef _WIN32
static HWND session_window(int64_t pid)
{
    for (int i = 0; i < 200; i++, pf_sleep_ms(50))
        for (HWND w = NULL; (w = FindWindowExW(NULL, w, PF_SESSION_WINDOW, NULL)) != NULL;) {
            DWORD owner = 0;
            GetWindowThreadProcessId(w, &owner);
            if (owner == (DWORD)pid) return w;
        }
    return NULL;
}

static DWORD_PTR tell(HWND w, UINT msg, WPARAM wp)
{
    DWORD_PTR answer = 0;
    CHECK(SendMessageTimeoutW(w, msg, wp, (LPARAM)ENDSESSION_LOGOFF, SMTO_NORMAL, 60000, &answer) != 0);
    return answer;
}
#endif

/* Windows sends the same two messages before it ends the programs. */
static void sign_out(void)
{
#ifdef _WIN32
    USEROBJECTFLAGS f = {0};
    pf_proc p;
    if (!GetUserObjectInformationW(GetProcessWindowStation(), UOI_FLAGS, &f, sizeof f, NULL) || !(f.dwFlags & WSF_VISIBLE)) {
        test_skip("this session has no desktop");
        return;
    }
    prepare("https = off\n", "");
    CHECK(run_core(&p));
    HWND w = session_window(p.pid);
    CHECK(w != NULL);
    sign_in();
    db_command("start");
    CHECK(db_up());
    int64_t database = db_pid();
    CHECK(alive(database));

    CHECK_INT(tell(w, WM_QUERYENDSESSION, 0), TRUE);
    tell(w, WM_ENDSESSION, FALSE); /* another program said no */
    CHECK(settles("/api/status", "database.state", "running", 1000) && db_pid() == database);

    CHECK_INT(tell(w, WM_QUERYENDSESSION, 0), TRUE);
    tell(w, WM_ENDSESSION, TRUE);
    /* From here on Windows may end everything, so all has to be done by now. */
    CHECK(!alive(database) && !pf_exists(in_home("run/database.running")));
    CHECK_HAS(get(in_home("logs/database.log")), "Shutdown complete");
    CHECK(!strstr(get(in_home("logs/portforge.log")), "crash"));
    CHECK(pf_proc_wait(&p, 10000) && p.exit_code == 0);
    pf_proc_close(&p);
    reply_free(&g_r);
#else
    test_skip("only Windows has this");
#endif
}

/* ---- the real programs --------------------------------------------------------------------------------- */
static int query(const char *sql, bool write)
{
    pf_buf b = {0};
    pf_json_obj(&b);
    pf_json_kv_str(&b, "sql", sql);
    pf_json_kv_bool(&b, "write", write);
    pf_json_end_obj(&b);
    int st = api_post("/api/db/query", pf_buf_str(&b));
    pf_buf_free(&b);
    return st;
}

static void real_php(void)
{
    char program[PF_PATH_MAX], fake[PF_PATH_MAX];
    if (!pf_getenv("PF_TEST_PHP_CGI", program, sizeof program)) {
        test_skip("PF_TEST_PHP_CGI is not set");
        return;
    }
    pf_copy(fake, sizeof fake, g_php);
    pf_copy(g_php, sizeof g_php, program);
    g_php_more = "max_requests = 20\n";
    prepare("https = off\n", "");
    g_php_more = "";
    pf_copy(g_php, sizeof g_php, fake);
    put("sites/default/page.php", "<?php header('X-Test: a'); echo PHP_SAPI, '|', $_GET['q'] ?? '', '|', strlen(file_get_contents('php://input')), '|', "
                                  "$_SERVER['SCRIPT_NAME'], '|', $_SERVER['PATH_INFO'] ?? '', '|', $_POST['f'] ?? '';");
    put("sites/default/broken.php", "<?php\necho 'a';\nundefined_function();");
    put("sites/default/syntax.php", "<?php if (");
    put("sites/default/session.php", "<?php session_start(); $_SESSION['n'] = ($_SESSION['n'] ?? 0) + 1; echo $_SESSION['n'];");
    put("sites/default/slow.php", "<?php while (true) { usleep(1000); }");
    put("sites/default/memory.php", "<?php $a = str_repeat('x', 1 << 30);");
    put("sites/default/away.php", "<?php header('Location: /page.php');");
    put("sites/default/chunks.php", "<?php for ($i = 0; $i < 5; $i++) { echo str_repeat((string)$i, 100000); flush(); }");
    if (!start()) return;
    CHECK_INT(page("localhost", "/page.php/more?q=%C3%BC+1"), 200);
    CHECK_STR(pf_buf_str(&g_r.body), "cgi-fcgi|\xC3\xBC 1|0|/page.php|/more|");
    CHECK_STR(reply_header(&g_r, "X-Test"), "a");
    CHECK_INT(web_call(g_http, "localhost", "POST", "/page.php", "Content-Type: application/x-www-form-urlencoded\r\n", "f=x%26y", 7, &g_r), 200);
    CHECK_HAS(pf_buf_str(&g_r.body), "|7|/page.php||x&y");
    CHECK_INT(page("localhost", "/away.php"), 302);
    CHECK_INT(page("localhost", "/chunks.php"), 200);
    CHECK(g_r.complete && g_r.body.len == 500000);
    CHECK_INT(page("localhost", "/broken.php"), 200);
    appears("/api/logs?source=php&level=error", "undefined_function", 15000);
    page("localhost", "/syntax.php");
    appears("/api/logs?source=php&level=error", "Parse error", 15000);
    page("localhost", "/memory.php");
    appears("/api/logs?source=php&level=error", "Allowed memory size", 15000);
    CHECK_INT(page("localhost", "/session.php"), 200);
    CHECK_STR(pf_buf_str(&g_r.body), "1");
    char cookie[256];
    pf_fmt(cookie, sizeof cookie, "Cookie: %.*s\r\n", (int)strcspn(reply_header(&g_r, "Set-Cookie"), ";"), reply_header(&g_r, "Set-Cookie"));
    CHECK_INT(web_call(g_http, "localhost", "GET", "/session.php", cookie, NULL, 0, &g_r), 200);
    CHECK_STR(pf_buf_str(&g_r.body), "2");
    CHECK_INT(page("localhost", "/slow.php"), 504);
    int good = 0;
    for (int i = 0; i < 100; i++) good += web_get(g_http, "localhost", "/page.php", &g_r) == 200 && g_r.complete;
    CHECK_INT(good, 100); /* php-cgi replaces itself five times meanwhile */
    CHECK_INT(api_post("/api/config", "{\"file\":\"php\",\"text\":\"memory_limit = [\"}"), 422);
    stop();
}

static void real_database(void)
{
    char dir[PF_PATH_MAX], fake[PF_PATH_MAX], name[128], msg[256];
    if (!pf_getenv("PF_TEST_MARIADB_DIR", dir, sizeof dir)) {
        test_skip("PF_TEST_MARIADB_DIR is not set");
        return;
    }
    pf_copy(fake, sizeof fake, g_db_dir);
    pf_copy(g_db_dir, sizeof g_db_dir, dir);
    prepare("https = off\n", "");
    pf_copy(g_db_dir, sizeof g_db_dir, fake);
    if (!start()) return;
    db_command("start");
    if (!settles("/api/status", "database.state", "running", 120000)) {
        test_fail(__FILE__, __LINE__, "%s", get(in_home("logs/database.log")));
        stop();
        return;
    }
    CHECK_INT(query("CREATE DATABASE shop", false), 409); /* the console is read-only unless asked */
    CHECK_INT(query("CREATE DATABASE shop", true), 200);
    CHECK_INT(query("CREATE TABLE shop.items (id INT PRIMARY KEY, name VARCHAR(50), note TEXT) CHARACTER SET utf8mb4", true), 200);
    CHECK_INT(query("INSERT INTO shop.items VALUES (1, '\xC3\xA7" "ay & <b>\"q\"</b>', NULL), (2, 'a\\nb', 'x')", true), 200);
    CHECK_INT(query("SELECT name, note FROM shop.items ORDER BY id", false), 200);
    CHECK_STR(value("results.0.rows.0.0"), "\xC3\xA7" "ay & <b>\"q\"</b>");
    CHECK_STR(value("results.0.rows.1.0"), "a\nb");
    CHECK_INT(query("SELEC 1", false), 409);
    CHECK_HAS(value("error"), "1064");
    CHECK_INT(query("SELECT LOAD_FILE('/etc/passwd')", false), 200);
    CHECK_INT(api_get("/api/db/schemas"), 200);
    CHECK_HAS(pf_buf_str(&g_r.body), "shop");
    CHECK_INT(api_get("/api/db/tables?schema=shop"), 200);
    CHECK_HAS(pf_buf_str(&g_r.body), "items");
    CHECK_INT(api_get("/api/db/rows?schema=shop&table=items&offset=0"), 200);
    CHECK_STR(value("results.0.rows.0.0"), "id");
    CHECK_STR(value("results.1.rows.1.0"), "2");
    CHECK_INT(api_get("/api/db/health"), 200);
    CHECK_DONE(api_post("/api/db/check", "{}"));
    CHECK_DONE(api_post("/api/db/backup", "{}"));
    pf_copy(name, sizeof name, value("name"));
    CHECK_INT(query("DROP TABLE shop.items", true), 200);
    CHECK_INT(query("CREATE DATABASE later", true), 200);
    pf_fmt(msg, sizeof msg, "{\"name\":\"%s\"}", name);
    CHECK_DONE(api_post("/api/db/restore", msg));
    CHECK_INT(query("SELECT COUNT(*) FROM shop.items", false), 200);
    CHECK_STR(value("results.0.rows.0.0"), "2");

    /* Killed in the middle of its work: committed rows survive. */
    CHECK_INT(query("INSERT INTO shop.items VALUES (3, 'late', NULL)", true), 200);
    int64_t pid = db_pid();
    kill_process(pid);
    for (int i = 0; i < 600 && (db_pid() == pid || db_pid() == 0); i++) pf_sleep_ms(50);
    CHECK(settles("/api/status", "database.state", "running", 60000));
    CHECK_INT(query("SELECT COUNT(*) FROM shop.items", false), 200);
    CHECK_STR(value("results.0.rows.0.0"), "3");
    appears("/api/history", "\"event\":\"recovered\"", 15000);

    CHECK_INT(api_post("/api/config", "{\"file\":\"mysql\",\"text\":\"[mysqld]\\nno_such_option=1\\n\"}"), 422);
    CHECK_HAS(value("error"), "no_such_option");
    CHECK_INT(query("SELECT 1", false), 200);
    db_command("stop");
    CHECK(settles("/api/status", "database.state", "stopped", 60000));
    CHECK(!pf_exists(in_home("run/database.running")));
    CHECK_DONE(api_post("/api/db/rescue", "{\"level\":1}"));
    CHECK(settles("/api/status", "database.state", "running", 60000));
    CHECK_INT(query("SELECT COUNT(*) FROM shop.items", false), 200);
    CHECK_INT(query("DELETE FROM shop.items", true), 409); /* rescue mode never writes */
    CHECK_DONE(api_post("/api/db/backup", "{}"));
    pf_fmt(msg, sizeof msg, "{\"name\":\"%s\"}", value("name"));
    CHECK_DONE(api_post("/api/db/rebuild", msg));
    CHECK_INT(query("SELECT COUNT(*) FROM shop.items", false), 200);
    CHECK_STR(value("results.0.rows.0.0"), "3");
    CHECK_INT(query("DELETE FROM shop.items", true), 200);
    stop();
}

const pf_test pf_tests[] = {
    {"app: first start", first_start},
    {"panel: security", panel_security},
    {"panel: password and lock-out", password},
    {"panel: sites and hosts file", sites},
    {"panel: configuration rollback", config_rollback},
    {"panel: port conflict", port_conflict},
    {"https: certificates and redirects", https},
    {"php: requests", php_requests},
    {"php: crashes and hangs", php_crashes},
    {"php: recycling and memory limit", php_recycling},
    {"php: first come, first served", php_order},
    {"java: application", java_app},
    {"database: crash recovery", db_recovery},
    {"database: damaged Aria log", db_damaged_aria},
    {"database: damaged InnoDB pages", db_damaged_pages},
    {"database: foreign files", db_foreign_files},
    {"database: configuration", db_config},
    {"database: backups", db_backups},
    {"core: ports while programs start", port_again},
    {"core: killed and started again", core_crash},
    {"core: command line", command_line},
    {"core: Windows signs out", sign_out},
    {"real: PHP", real_php},
    {"real: MariaDB", real_database},
    {NULL, NULL},
};
