/* Stand-ins for php-cgi, MariaDB's programs and java.
 *
 * One program, copied under several names, that behaves like the real thing as
 * far as PortForge can tell, and misbehaves on request: it crashes, hangs,
 * loses its data directory lock, writes half a dump. This is how the crash and
 * recovery tests run on every system without installing anything. */
#include "bridges/fastcgi.h"
#include "core/http.h"

#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <signal.h>
#endif

static const char *option(int argc, char **argv, const char *name)
{
    size_t n = strlen(name);
    for (int i = 1; i < argc; i++)
        if (strncmp(argv[i], name, n) == 0) return argv[i] + n;
    return NULL;
}

static bool has(int argc, char **argv, const char *arg)
{
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], arg) == 0) return true;
    return false;
}

static bool file_has(const char *path, const char *word)
{
    pf_buf b = {0};
    bool found = pf_read_file(path, 1 << 20, &b) && strstr(pf_buf_str(&b), word);
    pf_buf_free(&b);
    return found;
}

/* Ends at once, without any clean-up: what a crash looks like from outside. */
static void die(int code)
{
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), (UINT)code);
#else
    (void)code;
    raise(SIGKILL);
#endif
}

static bool send_all(pf_sock s, const pf_buf *b)
{
    size_t off = 0;
    while (off < b->len) {
        int n = pf_sock_send(s, b->data + off, b->len - off, 10000);
        if (n <= 0) return false;
        off += (size_t)n;
    }
    return true;
}

static void read_stdin(pf_buf *out)
{
    char chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, stdin)) > 0) pf_buf_put(out, chunk, n);
}

/* ---- php-cgi -------------------------------------------------------------------- */
static bool read_exact(pf_sock s, void *buf, size_t len)
{
    char *p = buf;
    while (len > 0) {
        int n = pf_sock_recv(s, p, len, 10000);
        if (n <= 0) return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

static bool read_record(pf_sock s, int *type, pf_buf *content)
{
    uint8_t h[8];
    char data[65536 + 256];
    if (!read_exact(s, h, 8) || h[0] != 1) return false;
    size_t n = (size_t)(h[4] << 8 | h[5]);
    if (!read_exact(s, data, n + h[6])) return false;
    *type = h[1];
    return n == 0 || pf_buf_put(content, data, n);
}

static size_t pair_length(const uint8_t **p)
{
    size_t n = *(*p)++;
    if (n & 0x80) {
        n = (n & 0x7f) << 24 | (size_t)(*p)[0] << 16 | (size_t)(*p)[1] << 8 | (*p)[2];
        *p += 3;
    }
    return n;
}

/* The page says what should happen: "<?php // fake: crash". */
static void script_mode(const char *file, char *out, size_t cap)
{
    pf_buf b = {0};
    pf_copy(out, cap, "echo");
    if (pf_read_file(file, 65536, &b)) {
        const char *p = strstr(pf_buf_str(&b), "fake: ");
        if (p) pf_copy_n(out, cap, p + 6, strcspn(p + 6, " \r\n"));
    }
    pf_buf_free(&b);
}

static void php_request(pf_sock s)
{
    pf_buf params = {0}, body = {0}, text = {0}, out = {0}, raw = {0};
    char file[PF_PATH_MAX] = "", mode[32] = "echo";
    static const char end[] = {1, PF_FCGI_END, 0, PF_FCGI_ID, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    static int count;
    int type = 0;
    bool params_done = false;
    count++;
    while (!params_done) {
        size_t before = params.len;
        raw.len = 0;
        if (!read_record(s, &type, &raw)) goto done;
        if (type != PF_FCGI_PARAMS) continue;
        pf_buf_put(&params, raw.data, raw.len);
        params_done = params.len == before;
    }
    const uint8_t *p = (const uint8_t *)params.data, *stop = p + params.len;
    while (p < stop) {
        size_t n = pair_length(&p), v = pair_length(&p);
        pf_buf_put(&text, p, n);
        pf_buf_putc(&text, '=');
        pf_buf_put(&text, p + n, v);
        pf_buf_putc(&text, '\n');
        if (n == 15 && memcmp(p, "SCRIPT_FILENAME", 15) == 0) pf_copy_n(file, sizeof file, (const char *)p + 15, v);
        p += n + v;
    }
    script_mode(file, mode, sizeof mode);
    bool early = strcmp(mode, "early") == 0; /* answers before reading the upload */
    while (!early) {
        size_t before = body.len;
        if (!read_record(s, &type, &body)) goto done;
        if (type == PF_FCGI_STDIN && body.len == before) break;
    }
    if (strcmp(mode, "crash") == 0) die(139);
    if (strcmp(mode, "hang") == 0) pf_sleep_ms(600000);
    if (strcmp(mode, "hold") == 0) { /* until somebody puts a file "go" next to the page */
        char dir[PF_PATH_MAX], go[PF_PATH_MAX];
        pf_dirname(file, dir, sizeof dir);
        pf_fmt(go, sizeof go, "%s/go", dir);
        for (int i = 0; i < 3000 && !pf_exists(go); i++) pf_sleep_ms(10);
    }
    if (strcmp(mode, "hog") == 0) {
        size_t n = 200u << 20;
        char *hog = malloc(n);
        for (size_t i = 0; hog && i < n; i += 1024) hog[i] = (char)(i >> 10);
        pf_sleep_ms(10000 + (hog ? hog[n / 2] : 0) % 2);
        free(hog);
    }
    if (strcmp(mode, "garbage") == 0) {
        pf_buf_puts(&out, "this is not FastCGI at all");
        send_all(s, &out);
        goto done;
    }
    raw.len = 0;
    if (strcmp(mode, "noheader") != 0)
        pf_buf_puts(&raw, strcmp(mode, "missing") == 0 ? "Status: 404 Not Found\r\nX-Fake: yes\r\n\r\n"
                          : strcmp(mode, "inject") == 0 ? "Content-Length: 3\r\nTransfer-Encoding: chunked\r\nX-Ok: 1\r\n\r\n"
                                                        : "Content-Type: text/plain\r\nX-Fake: yes\r\n\r\n");
    pf_buf_printf(&raw, "pid=%lld\nrequest=%d\n", (long long)pf_self_pid(), count);
    pf_buf_put(&raw, text.data, text.len);
    pf_buf_printf(&raw, "\nbody:%llu:", (unsigned long long)body.len);
    pf_buf_put(&raw, body.data, body.len < 2000 ? body.len : 2000);
    if (strcmp(mode, "big") == 0)
        for (int i = 0; i < 40000; i++) pf_buf_puts(&raw, "0123456789012345678901234567890123456789012345678901234567890123\n");
    if (strcmp(mode, "stderr") == 0) {
        static const char msg[] = "PHP Fatal error:  Uncaught Error: broken in page.php:3";
        pf_fcgi_stream(&out, PF_FCGI_STDERR, msg, sizeof msg - 1);
    }
    pf_fcgi_stream(&out, PF_FCGI_STDOUT, raw.data, raw.len);
    if (strcmp(mode, "halfway") == 0) {
        send_all(s, &out);
        pf_sleep_ms(200);
        die(139);
    }
    pf_fcgi_stream(&out, PF_FCGI_STDOUT, NULL, 0);
    pf_buf_put(&out, end, sizeof end);
    send_all(s, &out);
    pf_sock_shutdown_write(s);
    while (early && pf_sock_recv(s, file, sizeof file, 2000) > 0) {
    }
done:
    pf_buf_free(&params);
    pf_buf_free(&body);
    pf_buf_free(&text);
    pf_buf_free(&out);
    pf_buf_free(&raw);
}

static int php(int argc, char **argv)
{
    char max[16];
    int64_t port = 0, limit = 0;
    if (has(argc, argv, "-v")) {
        for (int i = 1; i + 1 < argc; i++)
            if (strcmp(argv[i], "-c") == 0 && file_has(argv[i + 1], "bogus["))
                puts("PHP:  syntax error, unexpected '[' in php.ini on line 3");
        puts("PHP 8.4.0 (cgi-fcgi) (built: fake)");
        return 0;
    }
    for (int i = 1; i + 1 < argc; i++)
        if (strcmp(argv[i], "-b") == 0) pf_parse_i64(strchr(argv[i + 1], ':') + 1, 1, 65535, &port);
    if (pf_getenv("PHP_FCGI_MAX_REQUESTS", max, sizeof max)) pf_parse_i64(max, 1, 1000000, &limit);
    pf_sock ls = pf_sock_listen("127.0.0.1", (uint16_t)port, 16, NULL);
    if (ls == PF_BAD_SOCK) return 2;
    for (int64_t n = 0; limit == 0 || n < limit;) {
        if (!pf_sock_wait(ls, false, 1000)) continue;
        pf_sock s = pf_sock_accept(ls, NULL, 0, NULL);
        if (s == PF_BAD_SOCK) continue;
        php_request(s);
        pf_sock_close(s);
        n++;
    }
    return 0;
}

/* ---- MariaDB server ---------------------------------------------------------------- */
#ifdef _WIN32
static HANDLE g_stop;
static void stop_channel(void)
{
    wchar_t name[64];
    swprintf(name, 64, L"MySQLShutdown%lu", GetCurrentProcessId());
    g_stop = CreateEventW(NULL, TRUE, FALSE, name);
}
static bool stopping(void) { return WaitForSingleObject(g_stop, 0) == WAIT_OBJECT_0; }
#else
static volatile sig_atomic_t g_stop;
static void on_term(int sig)
{
    (void)sig;
    g_stop = 1;
}
static void stop_channel(void) { signal(SIGTERM, on_term); }
static bool stopping(void) { return g_stop != 0; }
#endif

static void log_line(const char *path, const char *text)
{
    pf_file f = pf_file_open(path, PF_OPEN_APPEND);
    pf_file_write(f, text, strlen(text));
    pf_file_write(f, "\n", 1);
    pf_file_close(f);
}

static int server(int argc, char **argv)
{
    const char *conf = option(argc, argv, "--defaults-file="), *data = option(argc, argv, "--datadir="),
               *log = option(argc, argv, "--log-error="), *port = option(argc, argv, "--port="),
               *pid = option(argc, argv, "--pid-file="), *rescue = option(argc, argv, "--innodb-force-recovery=");
    char dirty[PF_PATH_MAX], path[PF_PATH_MAX], num[32];
    int64_t n = 0;
    if (file_has(conf, "bogus=")) {
        puts("[ERROR] unknown variable 'bogus=1'");
        return 7;
    }
    if (has(argc, argv, "--help")) return 0;
    if (file_has(conf, "fake_fail_start")) {
        log_line(log, "[ERROR] Aborting");
        return 1;
    }
    pf_fmt(path, sizeof path, "%s/ibdata1", data);
    if (file_has(path, "corrupt") && !rescue) {
        log_line(log, "[ERROR] InnoDB: Database page corruption on disk or a failed file read of page 7");
        return 1;
    }
    pf_fmt(path, sizeof path, "%s/aria_log.00000001", data);
    if (file_has(path, "damaged")) {
        log_line(log, "[ERROR] mariadbd: Aria recovery failed. Please run aria_chk -r on all Aria tables");
        return 1;
    }
    pf_fmt(dirty, sizeof dirty, "%s/fake.dirty", data);
    if (pf_exists(dirty)) log_line(log, "InnoDB: Starting crash recovery from checkpoint LSN=42");
    pf_write_file(dirty, "x", 1, false);
    stop_channel();
    /* First the file, then the port: the real server, too, lets nobody log in
     * before its process id can be read. */
    pf_fmt(num, sizeof num, "%lld\n", (long long)pf_self_pid());
    pf_write_file(pid, num, strlen(num), false);
    pf_parse_i64(port, 1, 65535, &n);
    pf_sock ls = pf_sock_listen("127.0.0.1", (uint16_t)n, 16, NULL);
    if (ls == PF_BAD_SOCK) {
        log_line(log, "[ERROR] Can't start server: Bind on TCP/IP port");
        pf_remove(pid);
        return 1;
    }
    log_line(log, "mariadbd: ready for connections.");
    while (!stopping()) {
        if (!pf_sock_wait(ls, false, 50)) continue;
        pf_sock s = pf_sock_accept(ls, NULL, 0, NULL);
        if (s != PF_BAD_SOCK) pf_sock_close(s);
    }
    pf_sock_close(ls);
    pf_remove(dirty);
    pf_remove(pid);
    log_line(log, "mariadbd: Shutdown complete");
    return 0;
}

/* ---- MariaDB client programs ----------------------------------------------------------- */
static bool flag_file(const char *defaults, const char *name)
{
    char dir[PF_PATH_MAX], path[PF_PATH_MAX];
    pf_dirname(defaults, dir, sizeof dir);
    return pf_fmt(path, sizeof path, "%s/%s", dir, name) && pf_exists(path);
}

static int client(int argc, char **argv)
{
    const char *defaults = option(argc, argv, "--defaults-file=");
    char dir[PF_PATH_MAX], path[PF_PATH_MAX];
    pf_buf sql = {0}, out = {0};
    if (has(argc, argv, "-e")) return 0;
    read_stdin(&sql);
    if (strstr(pf_buf_str(&sql), "BOOM")) {
        puts("--------------\nBOOM\n--------------\n\nERROR 1064 (42000) at line 1: You have an error in your SQL syntax");
        pf_buf_free(&sql);
        return 1;
    }
    if (has(argc, argv, "--xml")) {
        pf_buf_puts(&out, "<?xml version=\"1.0\"?>\n<resultset statement=\"x\">\n  <row>\n\t<field name=\"sql\">");
        for (const char *p = sql.data; *p; p++) { /* the four the real client escapes */
            if (*p == '&') pf_buf_puts(&out, "&amp;");
            else if (*p == '<') pf_buf_puts(&out, "&lt;");
            else if (*p == '>') pf_buf_puts(&out, "&gt;");
            else if (*p == '"') pf_buf_puts(&out, "&quot;");
            else pf_buf_putc(&out, *p);
        }
        pf_buf_puts(&out, "</field>\n\t<field name=\"none\" xsi:nil=\"true\" />\n  </row>\n</resultset>\n");
        fputs(pf_buf_str(&out), stdout);
    } else if (has(argc, argv, "--skip-column-names")) {
        puts("73686F70"); /* HEX('shop') */
    } else {
        pf_dirname(defaults, dir, sizeof dir);
        pf_fmt(path, sizeof path, "%s/fake.restored", dir);
        pf_write_file(path, sql.data, sql.len, false);
    }
    pf_buf_free(&sql);
    pf_buf_free(&out);
    return 0;
}

static int dump(int argc, char **argv)
{
    const char *defaults = option(argc, argv, "--defaults-file=");
    if (flag_file(defaults, "fake.dump-fails")) {
        fputs("mariadb-dump: Got error: 2013: Lost connection\n", stderr);
        return 2;
    }
    puts("-- fake dump\nCREATE DATABASE shop;\nUSE shop;");
    if (!flag_file(defaults, "fake.dump-short")) puts("-- Dump completed on 2026-01-01");
    return 0;
}

static int install_db(int argc, char **argv)
{
    char dir[PF_PATH_MAX], path[PF_PATH_MAX];
    const char *data = option(argc, argv, "--datadir=");
    if (!data || !pf_fmt(dir, sizeof dir, "%s/mysql", data) || !pf_mkdirs(dir)) return 1;
    pf_fmt(path, sizeof path, "%s/ibdata1", data);
    return pf_write_file(path, "data", 4, false) ? 0 : 1;
}

/* ---- java --------------------------------------------------------------------------------- */
static int java(int argc, char **argv)
{
    char text[16];
    int64_t port = 0;
    if (has(argc, argv, "-version")) {
        fputs("openjdk version \"21.0.0\" fake\n", stderr);
        return 0;
    }
    if (!pf_getenv("PORT", text, sizeof text) || !pf_parse_i64(text, 1, 65535, &port)) return 2;
    pf_sock ls = pf_sock_listen("127.0.0.1", (uint16_t)port, 16, NULL);
    puts("INFO application started");
    fflush(stdout);
    for (bool quit = false; !quit;) {
        char chunk[4096];
        size_t scan = 0, head = 0;
        pf_buf in = {0}, out = {0};
        if (!pf_sock_wait(ls, false, 1000)) continue;
        pf_sock s = pf_sock_accept(ls, NULL, 0, NULL);
        while (s != PF_BAD_SOCK && (head = pf_http_head_end(pf_buf_str(&in), in.len, &scan)) == 0) {
            int n = pf_sock_recv(s, chunk, sizeof chunk, 5000);
            if (n <= 0) break;
            pf_buf_put(&in, chunk, (size_t)n);
        }
        if (pf_starts(pf_buf_str(&in), "GET /crash")) {
            puts("Exception in thread \"main\" java.lang.OutOfMemoryError");
            fflush(stdout);
            die(1);
        }
        quit = pf_starts(in.data, "POST /stop");
        if (head) {
            pf_buf_puts(&out, "HTTP/1.1 200 OK\r\nX-Java: yes\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n");
            pf_buf_printf(&out, "%llx\r\n", (unsigned long long)head);
            pf_buf_put(&out, in.data, head);
            pf_buf_puts(&out, "\r\n0\r\n\r\n");
            send_all(s, &out);
            pf_sock_shutdown_write(s);
            pf_sock_recv(s, chunk, sizeof chunk, 200);
        }
        if (s != PF_BAD_SOCK) pf_sock_close(s);
        pf_buf_free(&in);
        pf_buf_free(&out);
    }
    return 0;
}

int main(int argc, char **argv)
{
    char exe[PF_PATH_MAX];
    int rc = 9;
    argv = pf_utf8_args(&argc, argv);
    if (!pf_pal_init() || !pf_exe_path(exe, sizeof exe)) return 9;
    const char *me = pf_basename(exe);
    if (pf_starts(me, "php-cgi")) rc = php(argc, argv);
    else if (pf_starts(me, "mariadbd")) rc = server(argc, argv);
    else if (pf_starts(me, "mariadb-install-db")) rc = install_db(argc, argv);
    else if (pf_starts(me, "mariadb-dump")) rc = dump(argc, argv);
    else if (pf_starts(me, "mariadb-check")) rc = puts("shop.items OK") < 0;
    else if (pf_starts(me, "mariadb-admin") || pf_starts(me, "aria_chk")) rc = 0;
    else if (pf_starts(me, "mariadb")) rc = client(argc, argv);
    else if (pf_starts(me, "java")) rc = java(argc, argv);
    fflush(stdout);
    pf_pal_cleanup();
    return rc;
}
