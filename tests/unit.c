/* Pure functions and small modules: no servers, no child processes. */
#include "test.h"

#include "bridges/fastcgi.h"
#include "bridges/java.h"
#include "bridges/php.h"
#include "core/gzip.h"
#include "core/http.h"
#include "core/ini.h"
#include "core/json.h"
#include "core/path.h"
#include "core/server.h"
#include "core/threadpool.h"
#include "db/db.h"
#include "db/recovery.h"
#include "debug/log.h"
#include "debug/tail.h"
#include "net/config.h"
#include "net/confstore.h"
#include "net/hosts.h"

/* ---- util --------------------------------------------------------------------------- */
static void private_addresses(void)
{
    static const char *const yes[] = {"127.0.0.1", "10.0.0.1", "172.16.0.1", "172.31.255.254", "192.168.1.20", "169.254.3.4",
                                      "100.64.0.1", "::1", "fe80::1", "fd12:3456::1"};
    static const char *const no[] = {"8.8.8.8", "11.0.0.1", "172.15.0.1", "172.32.0.1", "192.169.0.1", "100.128.0.1",
                                     "169.253.0.1", "2001:db8::1", "::", "", "localhost", "10.0.0"};
    for (size_t i = 0; i < PF_COUNT(yes); i++) CHECK(pf_ip_is_private(yes[i]));
    for (size_t i = 0; i < PF_COUNT(no); i++) CHECK(!pf_ip_is_private(no[i]));
}

static void strings(void)
{
    char b[8];
    CHECK(pf_copy(b, sizeof b, "1234567"));
    CHECK(!pf_copy(b, sizeof b, "12345678"));
    CHECK_INT(strlen(b) < sizeof b, 1);
    CHECK(!pf_fmt(b, sizeof b, "%s", "way too long"));
    CHECK(pf_copy(b, sizeof b, "abc") && pf_append(b, sizeof b, "def") && !pf_append(b, sizeof b, "gh"));
    CHECK(pf_ieq("AbC", "aBc") && !pf_ieq("abc", "abcd"));
    CHECK(pf_ends_i("file.PHP", ".php") && !pf_ends_i("php", ".php"));
    int64_t v;
    CHECK(pf_parse_i64("42", 0, 100, &v) && v == 42);
    CHECK(!pf_parse_i64("101", 0, 100, &v) && !pf_parse_i64("", 0, 100, &v) && !pf_parse_i64("1x", 0, 100, &v));
    CHECK(!pf_parse_i64("99999999999999999999999", 0, INT64_MAX, &v) && !pf_parse_i64("+5", 0, 100, &v));
    CHECK(pf_utf8_valid("\xC3\xBC", 2) && !pf_utf8_valid("\xC3", 1) && !pf_utf8_valid("\xC0\xAF", 2));
    CHECK(!pf_utf8_valid("\xED\xA0\x80", 3)); /* surrogate */
}

static void buffers(void)
{
    pf_buf b = {0};
    b.max = 10;
    CHECK(pf_buf_put(&b, "12345", 5) && pf_buf_puts(&b, "67890"));
    CHECK(!pf_buf_putc(&b, 'x') && b.failed);
    CHECK_STR(pf_buf_str(&b), "1234567890");
    pf_buf_consume(&b, 4);
    CHECK_STR(pf_buf_str(&b), "567890");
    pf_buf_free(&b);
    CHECK_STR(pf_buf_str(&b), "");
}

static void url_decoding(void)
{
    char out[16];
    CHECK_INT(pf_url_decode("a%20b+c", 7, out, sizeof out, true), 5);
    CHECK_STR(out, "a b c");
    CHECK_INT(pf_url_decode("%zz", 3, out, sizeof out, false), -1);
    CHECK_INT(pf_url_decode("%0", 2, out, sizeof out, false), -1);
    CHECK_INT(pf_url_decode("a%00b", 5, out, sizeof out, false), -1);
    CHECK_INT(pf_url_decode("0123456789abcdef", 16, out, sizeof out, false), -1);
    CHECK(pf_query_get("a=1&name=x%26y&b", "name", out, sizeof out));
    CHECK_STR(out, "x&y");
    CHECK(!pf_query_get("aname=1", "name", out, sizeof out));
}

static void hash_hex(const uint8_t *h, char *out) { pf_hex(h, 32, out); }

static void hashing(void)
{
    uint8_t h[32];
    char hex[65];
    pf_sha256 s;
    pf_sha256_init(&s);
    pf_sha256_update(&s, "abc", 3);
    pf_sha256_final(&s, h);
    hash_hex(h, hex);
    CHECK_STR(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    pf_sha256_init(&s); /* one million "a", in odd pieces */
    char block[997];
    memset(block, 'a', sizeof block);
    for (size_t left = 1000000; left > 0;) {
        size_t n = left < sizeof block ? left : sizeof block;
        pf_sha256_update(&s, block, n);
        left -= n;
    }
    pf_sha256_final(&s, h);
    hash_hex(h, hex);
    CHECK_STR(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    pf_hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, h); /* RFC 4231 */
    hash_hex(h, hex);
    CHECK_STR(hex, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    pf_pbkdf2_sha256("passwd", (const uint8_t *)"salt", 4, 1, h); /* RFC 7914 */
    hash_hex(h, hex);
    CHECK_STR(hex, "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc");
    CHECK_INT(pf_crc32(0, "123456789", 9), 0xCBF43926u);
}

static void passwords(void)
{
    char a[256], b[256];
    CHECK(pf_password_hash("correct horse", a, sizeof a) && pf_password_hash("correct horse", b, sizeof b));
    CHECK(strcmp(a, b) != 0); /* salted */
    CHECK(pf_password_check("correct horse", a) && !pf_password_check("correct hors", a));
    CHECK(!pf_password_check("", "") && !pf_password_check("x", "pbkdf2$1$zz$zz"));
}

static void dates(void)
{
    char d[32];
    int64_t t = 0;
    pf_http_date(784111777, d);
    CHECK_STR(d, "Sun, 06 Nov 1994 08:49:37 GMT");
    CHECK(pf_parse_http_date(d, &t) && t == 784111777);
    CHECK(!pf_parse_http_date("yesterday", &t));
    pf_iso_time(951782400123LL, d); /* 29 February 2000 */
    CHECK_STR(d, "2000-02-29T00:00:00.123Z");
}

static void files(void)
{
    char path[PF_PATH_MAX], copy[PF_PATH_MAX];
    pf_buf b = {0};
    pf_fmt(path, sizeof path, "%s/a.txt", test_dir());
    pf_fmt(copy, sizeof copy, "%s/b.txt", test_dir());
    CHECK(pf_write_file(path, "one\ntwo\nthree\n", 14, false));
    CHECK(pf_write_file(path, "eins\nzwei\ndrei\n", 15, true)); /* replaces */
    CHECK(pf_read_file(path, 100, &b));
    CHECK_STR(pf_buf_str(&b), "eins\nzwei\ndrei\n");
    b.len = 0;
    CHECK(!pf_read_file(path, 5, &b));
    b.len = 0;
    CHECK(pf_read_tail(path, 8, &b));
    CHECK_STR(pf_buf_str(&b), "drei\n");
    CHECK(pf_copy_file(path, copy) && pf_exists(copy));
    CHECK(!pf_copy_file("does-not-exist", copy) && pf_exists(copy));
    CHECK(pf_disk_free(test_dir()) > 0);
    pf_file lock = pf_lock_file(path);
    CHECK(lock != PF_BAD_FILE);
    CHECK(pf_lock_file(path) == PF_BAD_FILE);
    pf_file_close(lock);
    pf_buf_free(&b);
}

/* ---- JSON and INI ------------------------------------------------------------------------ */
static void json(void)
{
    pf_buf b = {0};
    pf_json_obj(&b);
    pf_json_kv_str(&b, "a", "q\"\\\n\x01\xC3\xBC\xFF");
    pf_json_kv_int(&b, "n", -5);
    pf_json_key(&b, "l");
    pf_json_arr(&b);
    pf_json_item_str(&b, "x");
    pf_json_obj(&b);
    pf_json_end_obj(&b);
    pf_json_end_arr(&b);
    pf_json_kv_bool(&b, "t", true);
    pf_json_end_obj(&b);
    CHECK_STR(pf_buf_str(&b), "{\"a\":\"q\\\"\\\\\\n\\u0001\xC3\xBC\xEF\xBF\xBD\",\"n\":-5,\"l\":[\"x\",{}],\"t\":true}");
    pf_json *j = pf_json_parse(b.data, b.len);
    CHECK(j != NULL);
    CHECK_INT(pf_json_get_int(j, "n", 0), -5);
    CHECK(pf_json_get_bool(j, "t", false));
    CHECK_INT(pf_json_get_int(j, "missing", 7), 7);
    pf_json_free(j);
    static const char *const bad[] = {"", "{", "[1,]", "{\"a\":1,}", "{'a':1}", "01", "\"\\x\"", "\"\\ud800\"", "nul", "1 2", "\"\n\""};
    for (size_t i = 0; i < PF_COUNT(bad); i++) {
        j = pf_json_parse(bad[i], strlen(bad[i]));
        if (j) test_fail(__FILE__, __LINE__, "accepted %s", bad[i]);
        pf_json_free(j);
    }
    j = pf_json_parse("\"\\ud83d\\ude00\"", 14);
    CHECK(j && strcmp(j->str, "\xF0\x9F\x98\x80") == 0);
    pf_json_free(j);
    b.len = 0; /* nesting must not exhaust the stack */
    for (int i = 0; i < 100000; i++) pf_buf_putc(&b, '[');
    CHECK(pf_json_parse(b.data, b.len) == NULL);
    pf_buf_free(&b);
}

static void ini(void)
{
    static const char text[] = "; note\r\n[a]\r\nx = 1\r\n# keep\r\ny = \"two words \"\r\n\r\n[b]\r\nx=3\r\n";
    char err[128];
    pf_ini d;
    pf_buf out = {0};
    CHECK(pf_ini_parse(&d, text, sizeof text - 1, err, sizeof err));
    CHECK_STR(pf_ini_get(&d, "a", "X"), "1");
    CHECK_STR(pf_ini_get(&d, "a", "y"), "two words ");
    CHECK(pf_ini_get(&d, "c", "x") == NULL);
    CHECK(pf_ini_set(&d, "a", "x", "9") && pf_ini_set(&d, "a", "new", "z") && pf_ini_set(&d, "c", "k", "v"));
    CHECK(!pf_ini_set(&d, "a", "x", "1\n[evil]"));
    CHECK(pf_ini_write(&d, &out));
    CHECK_HAS(pf_buf_str(&out), "; note");
    CHECK_HAS(pf_buf_str(&out), "# keep");
    CHECK_HAS(pf_buf_str(&out), "x = 9");
    CHECK(strstr(out.data, "new = z") < strstr(out.data, "[b]"));
    pf_ini_free(&d);
    CHECK(pf_ini_parse(&d, out.data, out.len, err, sizeof err));
    CHECK_STR(pf_ini_get(&d, "c", "k"), "v");
    CHECK(pf_ini_remove_section(&d, "a") && pf_ini_get(&d, "a", "x") == NULL);
    pf_ini_free(&d);
    CHECK(!pf_ini_parse(&d, "[a\n", 3, err, sizeof err));
    CHECK_HAS(err, "1");
    CHECK(!pf_ini_parse(&d, "[a]\nnonsense\n", 13, err, sizeof err));
    CHECK_HAS(err, "2");
    pf_buf_free(&out);
}

/* ---- paths --------------------------------------------------------------------------------- */
static void url_paths(void)
{
    static const char *const good[][2] = {
        {"/", "/"}, {"/a/b.html", "/a/b.html"}, {"//a///b/", "/a/b/"}, {"/./a/./b", "/a/b"},
        {"/a%20b", "/a b"}, {"/%C3%BC.txt", "/\xC3\xBC.txt"}, {"/chunk~1a2b3c4d.js", "/chunk~1a2b3c4d.js"},
        {"/console.log", "/console.log"}, {"/...a", "/...a"},
    };
    static const char *const bad[] = {
        "", "a", "/..", "/../etc/passwd", "/a/../../b", "/%2e%2e/x", "/%2E%2e%2fx", "/..%2f..%2fx", "/a/%2e%2e",
        "/..%5c..%5cx", "/a\\b", "/a%5Cb", "/a%00.txt", "/a%0d%0ab", "/x:stream", "/index.php::$DATA", "/C:/Windows",
        "/con", "/CON.txt", "/a/nul", "/com1.log", "/a.", "/a ", "/a%20", "/a./b", "/SECRET~1.TXT", "/a*b", "/a?b%3f",
        "/a%3Fb", "/%c0%ae%c0%ae/x", "/%ff", "/%", "/%1", "/a|b", "/lpt\xC2\xB9",
    };
    char out[PF_PATH_MAX];
    for (size_t i = 0; i < PF_COUNT(good); i++) {
        if (!pf_path_from_url(good[i][0], strlen(good[i][0]), out, sizeof out)) test_fail(__FILE__, __LINE__, "refused %s", good[i][0]);
        else CHECK_STR(out, good[i][1]);
    }
    for (size_t i = 0; i < PF_COUNT(bad); i++)
        if (pf_path_from_url(bad[i], strlen(bad[i]), out, sizeof out)) test_fail(__FILE__, __LINE__, "accepted %s as %s", bad[i], out);
    char tiny[6];
    CHECK(!pf_path_from_url("/abcdefgh", 9, tiny, sizeof tiny));
}

static void hidden_paths(void)
{
    CHECK(pf_path_is_hidden("/.env") && pf_path_is_hidden("/a/.git/config") && pf_path_is_hidden("/dump.SQL"));
    CHECK(pf_path_is_hidden("/index.php~") && pf_path_is_hidden("/key.pem") && pf_path_is_hidden("/.well-known/.x"));
    CHECK(!pf_path_is_hidden("/.well-known/acme-challenge/abc") && !pf_path_is_hidden("/a.b/c.html"));
    CHECK(pf_path_inside("/srv/www", "/srv/www/a") && pf_path_inside("/srv/www/", "/srv/www"));
    CHECK(!pf_path_inside("/srv/www", "/srv/www2/a") && !pf_path_inside("/srv/www", "/srv"));
}

/* ---- HTTP ------------------------------------------------------------------------------------ */
static int parse(const char *text, pf_request *r)
{
    size_t scan = 0, n = pf_http_head_end(text, strlen(text), &scan);
    if (n == 0) return -1;
    return pf_http_parse_request(text, n, r);
}

static void expect(int line, const char *text, int want)
{
    pf_request r;
    int st = parse(text, &r);
    if (st != want) test_fail(__FILE__, line, "status %d instead of %d for %.120s", st, want, text);
    if (st >= 0) pf_request_free(&r);
}
#define EXPECT(text, want) expect(__LINE__, text, want)

static void http_requests(void)
{
    pf_request r;
    CHECK_INT(parse("GET /a/b?x=1&y HTTP/1.1\r\nHost: Example.COM:8080\r\nX-A:  v \r\n\r\n", &r), 0);
    CHECK_STR(r.host, "example.com");
    CHECK_INT(r.host_port, 8080);
    CHECK_STR(r.query, "x=1&y");
    CHECK_INT(r.path_len, 4);
    CHECK_STR(pf_request_header(&r, "x-a"), "v");
    CHECK(r.keep_alive && !pf_request_header(&r, "missing"));
    pf_request_free(&r);
    CHECK_INT(parse("GET http://h.test/p HTTP/1.1\r\nHost: h.test\r\nConnection: x, Close\r\n\r\n", &r), 0);
    CHECK_STR(r.target, "/p");
    CHECK(!r.keep_alive);
    pf_request_free(&r);
    CHECK_INT(parse("GET http://h.test HTTP/1.1\r\nHost: h.test\r\n\r\n", &r), 0);
    CHECK_STR(r.target, "/");
    pf_request_free(&r);
    CHECK_INT(parse("GET / HTTP/1.0\r\n\r\n", &r), 0);
    CHECK(!r.keep_alive && r.host[0] == 0);
    pf_request_free(&r);
    EXPECT("GET / HTTP/1.1\r\nHost: [::1]:80\r\n\r\n", 0);
    EXPECT("OPTIONS * HTTP/1.1\r\nHost: a\r\n\r\n", 0);
    EXPECT("GET / HTTP/1.1\r\n\r\n", 400);
    EXPECT("GET / HTTP/1.1\r\nHost: a\r\nHost: a\r\n\r\n", 400);
    EXPECT("GET / HTTP/1.1\r\nHost: a/b\r\n\r\n", 400);
    EXPECT("GET / HTTP/1.1\r\nHost: a@b\r\n\r\n", 400);
    EXPECT("GET http://a/ HTTP/1.1\r\nHost: b\r\n\r\n", 400);
    EXPECT("GET  / HTTP/1.1\r\nHost: a\r\n\r\n", 400);
    EXPECT("GET /a b HTTP/1.1\r\nHost: a\r\n\r\n", 400);
    EXPECT("GET / HTTP/2.0\r\nHost: a\r\n\r\n", 505);
    EXPECT("GET / http/1.1\r\nHost: a\r\n\r\n", 400);
    EXPECT("BREW / HTTP/1.1\r\nHost: a\r\n\r\n", 501);
    EXPECT("G(T / HTTP/1.1\r\nHost: a\r\n\r\n", 400);
    EXPECT("GET / HTTP/1.1\r\nHost: a\r\nExpect: tea\r\n\r\n", 417);
}

static void http_smuggling(void)
{
    EXPECT("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\nTransfer-Encoding: chunked\r\n\r\n", 400);
    EXPECT("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\nContent-Length: 5\r\n\r\n", 400);
    EXPECT("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 5, 5\r\n\r\n", 400);
    EXPECT("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: +5\r\n\r\n", 400);
    EXPECT("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: -1\r\n\r\n", 400);
    EXPECT("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 0x5\r\n\r\n", 400);
    EXPECT("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 99999999999999999999\r\n\r\n", 400);
    EXPECT("POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked, identity\r\n\r\n", 501);
    EXPECT("POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: xchunked\r\n\r\n", 501);
    EXPECT("POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\nTransfer-Encoding: chunked\r\n\r\n", 400);
    EXPECT("POST / HTTP/1.0\r\nTransfer-Encoding: chunked\r\n\r\n", 400);
    EXPECT("GET / HTTP/1.1\r\nHost : a\r\n\r\n", 400);
    EXPECT("GET / HTTP/1.1\r\nHost: a\r\nX: 1\r\n folded\r\n\r\n", 400);
    EXPECT("GET / HTTP/1.1\r\nHost: a\r\nX: a\nY: b\r\n\r\n", 400);
    EXPECT("GET / HTTP/1.1\r\nHost: a\r\nX: a\rb\r\n\r\n", 400);
    EXPECT("GET / HTTP/1.1\r\n Host: a\r\n\r\n", 400);
    EXPECT("GET / HTTP/1.1\r\nHost: a\r\n: x\r\n\r\n", 400);
    pf_buf b = {0};
    pf_buf_puts(&b, "GET / HTTP/1.1\r\nHost: a\r\n");
    for (int i = 0; i < 200; i++) pf_buf_printf(&b, "X-%d: 1\r\n", i);
    pf_buf_puts(&b, "\r\n");
    EXPECT(pf_buf_str(&b), 431);
    pf_buf_free(&b);
}

/* Feeds the text in pieces of every size: the result must never change. */
static void chunk_case(int line, const char *in, pf_chunk_result want, const char *body)
{
    size_t len = strlen(in);
    for (size_t step = 1; step <= len; step++) {
        pf_chunked d = {0};
        pf_chunk_result r = PF_CHUNK_MORE;
        char out[256];
        size_t have = 0, at = 0;
        while (r == PF_CHUNK_MORE && at < len) {
            size_t used = 0, made = 0, n = len - at < step ? len - at : step;
            r = pf_chunked_feed(&d, in + at, n, &used, out + have, sizeof out - have - 1, &made);
            at += used;
            have += made;
            if (used == 0 && made == 0 && r == PF_CHUNK_MORE) break;
        }
        out[have] = 0;
        if (r != want || (body && strcmp(out, body) != 0)) {
            test_fail(__FILE__, line, "step %d: result %d, body \"%s\"", (int)step, (int)r, out);
            return;
        }
    }
}

static void chunked(void)
{
    chunk_case(__LINE__, "5\r\nhello\r\n6;x=y\r\n world\r\n0\r\n\r\n", PF_CHUNK_DONE, "hello world");
    chunk_case(__LINE__, "0\r\nTrailer: x\r\n\r\n", PF_CHUNK_DONE, "");
    chunk_case(__LINE__, "00a\r\n0123456789\r\n0\r\n\r\n", PF_CHUNK_DONE, "0123456789");
    chunk_case(__LINE__, "5\r\nhel", PF_CHUNK_MORE, "hel");
    chunk_case(__LINE__, "5\nhello\r\n0\r\n\r\n", PF_CHUNK_BAD, NULL);
    chunk_case(__LINE__, "5\r\nhelloXX", PF_CHUNK_BAD, NULL);
    chunk_case(__LINE__, "g\r\n", PF_CHUNK_BAD, NULL);
    chunk_case(__LINE__, " 5\r\nhello\r\n", PF_CHUNK_BAD, NULL);
    chunk_case(__LINE__, "0x5\r\nhello\r\n", PF_CHUNK_BAD, NULL);
    chunk_case(__LINE__, "ffffffffffffffffffff\r\n", PF_CHUNK_BAD, NULL);
}

static void ranges(void)
{
    static const struct {
        const char *v;
        pf_range_result r;
        int64_t a, b;
    } t[] = {
        {"bytes=0-9", PF_RANGE_OK, 0, 9},     {"bytes=90-", PF_RANGE_OK, 90, 99},  {"bytes=-10", PF_RANGE_OK, 90, 99},
        {"bytes=0-1000", PF_RANGE_OK, 0, 99}, {"bytes=-1000", PF_RANGE_OK, 0, 99}, {"bytes=100-", PF_RANGE_UNSATISFIABLE, 0, 0},
        {"bytes=-0", PF_RANGE_UNSATISFIABLE, 0, 0}, {"bytes=5-1", PF_RANGE_NONE, 0, 0}, {"bytes=0-1,5-6", PF_RANGE_NONE, 0, 0},
        {"lines=0-1", PF_RANGE_NONE, 0, 0},   {"bytes=a-b", PF_RANGE_NONE, 0, 0},  {"bytes=-", PF_RANGE_NONE, 0, 0},
    };
    for (size_t i = 0; i < PF_COUNT(t); i++) {
        int64_t a = 0, b = 0;
        pf_range_result r = pf_http_parse_range(t[i].v, 100, &a, &b);
        if (r != t[i].r || (r == PF_RANGE_OK && (a != t[i].a || b != t[i].b)))
            test_fail(__FILE__, __LINE__, "%s gave %d %lld-%lld", t[i].v, (int)r, (long long)a, (long long)b);
    }
}

/* ---- gzip: a small inflater to check the encoder against ------------------------------------------ */
typedef struct reader {
    const uint8_t *p;
    size_t n, bit;
} reader;

static unsigned bits(reader *r, unsigned n)
{
    unsigned v = 0;
    for (unsigned i = 0; i < n; i++, r->bit++)
        if (r->bit / 8 < r->n) v |= (unsigned)((r->p[r->bit / 8] >> (r->bit % 8)) & 1) << i;
    return v;
}

static unsigned symbol(reader *r)
{
    unsigned c = 0;
    for (int i = 0; i < 7; i++) c = c << 1 | bits(r, 1);
    if (c <= 0x17) return 256 + c;
    c = c << 1 | bits(r, 1);
    if (c >= 0x30 && c <= 0xBF) return c - 0x30;
    if (c >= 0xC0 && c <= 0xC7) return 280 + c - 0xC0;
    c = c << 1 | bits(r, 1);
    return 144 + c - 0x190;
}

static bool gunzip(const pf_buf *in, pf_buf *out)
{
    reader r = {(const uint8_t *)in->data + 10, in->len - 18, 0};
    if (bits(&r, 1) != 1 || bits(&r, 2) != 1) return false;
    while (r.bit / 8 < r.n) {
        unsigned s = symbol(&r);
        if (s == 256) return true;
        if (s < 256) {
            pf_buf_putc(out, (char)s);
            continue;
        }
        unsigned base = 3, dist = 1, k = s - 257, d;
        if (k == 28) {
            base = 258;
        } else {
            for (unsigned i = 0; i < k; i++) base += 1u << (i < 4 ? 0 : (i - 4) / 4);
            base += bits(&r, k < 8 ? 0 : (k - 4) / 4);
        }
        d = 0;
        for (int i = 0; i < 5; i++) d = d << 1 | bits(&r, 1);
        for (unsigned i = 0; i < d; i++) dist += 1u << (i < 2 ? 0 : (i - 2) / 2);
        dist += bits(&r, d < 4 ? 0 : (d - 2) / 2);
        if (dist > out->len) return false;
        for (unsigned i = 0; i < base; i++) pf_buf_putc(out, out->data[out->len - dist]);
    }
    return false;
}

static void gzip_round_trip(void)
{
    uint32_t seed = 12345;
    for (int kind = 0; kind < 4; kind++) {
        size_t sizes[] = {0, 1, 2, 3, 100, 70000, 300000};
        for (size_t i = 0; i < PF_COUNT(sizes); i++) {
            pf_buf in = {0}, gz = {0}, back = {0};
            for (size_t k = 0; k < sizes[i]; k++) {
                seed = seed * 1664525u + 1013904223u;
                char c = kind == 0 ? 'a' : kind == 1 ? (char)(seed >> 24) : kind == 2 ? "<div class=\"x\">"[k % 15] : (char)('a' + (seed >> 28));
                pf_buf_putc(&in, c);
            }
            CHECK(pf_gzip(pf_buf_str(&in), in.len, &gz) && gunzip(&gz, &back));
            if (back.len != in.len || (in.len && memcmp(back.data, in.data, in.len) != 0))
                test_fail(__FILE__, __LINE__, "kind %d, size %d differs", kind, (int)sizes[i]);
            if (kind == 2 && sizes[i] > 1000) CHECK(gz.len < in.len / 20);
            pf_buf_free(&in);
            pf_buf_free(&gz);
            pf_buf_free(&back);
        }
    }
}

/* ---- FastCGI ------------------------------------------------------------------------------------------- */
static void sink(void *ctx, int type, const char *data, size_t len)
{
    pf_buf *b = ctx;
    pf_buf_put(&b[type == PF_FCGI_STDERR], data, len);
}

static void end_record(pf_buf *b)
{
    static const char end[] = {1, PF_FCGI_END, 0, PF_FCGI_ID, 0, 8, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0};
    pf_buf_put(b, end, sizeof end);
}

static void fastcgi(void)
{
    pf_buf msg = {0};
    char big[70000];
    memset(big, 'x', sizeof big);
    pf_fcgi_stream(&msg, PF_FCGI_STDOUT, big, sizeof big); /* more than one record */
    pf_fcgi_stream(&msg, PF_FCGI_STDERR, "warn", 4);
    pf_fcgi_stream(&msg, PF_FCGI_STDOUT, "tail", 4);
    pf_fcgi_stream(&msg, PF_FCGI_STDOUT, NULL, 0);
    end_record(&msg);
    size_t steps[] = {1, 7, 8, 9, 4096, msg.len};
    for (size_t i = 0; i < PF_COUNT(steps); i++) {
        pf_fcgi_parser p = {0};
        pf_buf out[2] = {{0}, {0}};
        for (size_t at = 0; at < msg.len; at += steps[i])
            CHECK(pf_fcgi_feed(&p, msg.data + at, msg.len - at < steps[i] ? msg.len - at : steps[i], sink, out));
        CHECK(p.ended && !p.bad && p.app_status == 3 && p.protocol_status == 0);
        CHECK_INT(out[0].len, sizeof big + 4);
        CHECK_STR(pf_buf_str(&out[1]), "warn");
        pf_buf_free(&out[0]);
        pf_buf_free(&out[1]);
    }
    pf_fcgi_parser bad = {0};
    CHECK(!pf_fcgi_feed(&bad, "HTTP/1.1 200 OK\r\n", 17, sink, NULL) && bad.bad);
    /* Long names and values switch to four-byte lengths. */
    pf_buf pair = {0};
    char value[301];
    memset(value, 'v', 300);
    value[300] = 0;
    CHECK(pf_fcgi_pair(&pair, "NAME", value));
    CHECK_INT(pair.len, 1 + 4 + 4 + 300);
    CHECK_INT((unsigned char)pair.data[1], 0x80);
    pf_buf_free(&pair);
    pf_buf_free(&msg);
}

/* ---- configuration ------------------------------------------------------------------------------------------ */
static bool config(const char *text, pf_config *cfg, pf_buf *problems)
{
    problems->len = 0;
    return pf_config_parse(cfg, text, strlen(text), problems);
}

/* The documented example must stay valid, and its defaults the real ones. */
static void example_config(void)
{
    pf_config *plain = calloc(1, sizeof *plain), *example = calloc(1, sizeof *example);
    pf_buf text = {0}, p = {0};
    CHECK(pf_read_file(PF_TEST_EXAMPLE, 1 << 20, &text));
    CHECK(config("", plain, &p) && config(pf_buf_str(&text), example, &p));
    CHECK_STR(pf_buf_str(&p), "");
    CHECK(memcmp(plain, example, offsetof(pf_config, sites)) == 0);
    CHECK_INT(example->site_count, 6);
    pf_buf_free(&text);
    pf_buf_free(&p);
    free(plain);
    free(example);
}

static void configuration(void)
{
    pf_config *c = malloc(sizeof *c);
    pf_buf p = {0};
    CHECK(config(PF_DEFAULT_CONFIG, c, &p));
    CHECK_STR(pf_buf_str(&p), "");
    CHECK(!c->lan && c->http_port == 8080 && c->site_count == 1 && c->sites[0].runtime == PF_RT_PHP && !c->sites[0].network);
    CHECK(config("", c, &p) && c->site_count == 0);

    static const struct {
        const char *text, *problem;
    } bad[] = {
        {"[server]\nmode = open\n", "local or network"},
        {"[server]\nhttp_port = 0\n", "1 to 65535"},
        {"[server]\nhtpp_port = 80\n", "unknown key"},
        {"[servers]\nmode = local\n", "unknown section"},
        {"[server]\nhttp_port = 8088\n", "two different services"},
        {"[admin]\nbind = 0.0.0.0\n", "password"},
        {"[site:Bad Name]\ndomains = a\nroot = x\n", "a-z"},
        {"[site:a]\nroot = x\n", "at least one domain"},
        {"[site:a]\ndomains = a.test\n", "a folder is needed"},
        {"[site:a]\ndomains = -x.test\nroot = x\n", "not a valid domain"},
        {"[site:a]\ndomains = *.com\nroot = x\n", "not a valid domain"},
        {"[site:a]\ndomains = a.test\nroot = x\n[site:b]\ndomains = b.test, a.test\nroot = y\n", "already used"},
        {"[site:a]\ndomains = a.test\nroot = x\nnetwork = maybe\n", "on or off"},
        {"[site:a]\ndomains = a.test\nroot = x\nruntime = ruby\n", "static, php"},
        {"[site:a]\ndomains = a.test\nroot = x\ncert = c.pem\n", "together"},
        {"[site:a]\ndomains = a.test\nruntime = proxy\nupstream = ftp://x\n", "http://"},
        {"[server]\ndefault_site = none\n", "no site"},
    };
    for (size_t i = 0; i < PF_COUNT(bad); i++) {
        if (config(bad[i].text, c, &p)) test_fail(__FILE__, __LINE__, "accepted %s", bad[i].text);
        else CHECK_HAS(pf_buf_str(&p), bad[i].problem);
    }
    free(c);
    pf_buf_free(&p);
}

static const char *routed(const pf_config *c, const char *host)
{
    const pf_site *s = pf_config_route(c, host);
    return s ? s->name : "-";
}

static void routing(void)
{
    pf_config *c = malloc(sizeof *c);
    pf_buf p = {0};
    CHECK(config("[site:first]\ndomains = localhost\nroot = a\n"
                 "[site:shop]\ndomains = shop.test, *.shop.test, Example.com\nroot = b\n"
                 "[site:api]\ndomains = *.api.shop.test\nroot = c\n"
                 "[site:off]\ndomains = off.test\nroot = d\nenabled = off\n", c, &p));
    CHECK_STR(routed(c, "localhost"), "first");
    CHECK_STR(routed(c, "shop.test"), "shop");
    CHECK_STR(routed(c, "www.shop.test"), "shop");
    CHECK_STR(routed(c, "v1.api.shop.test"), "api"); /* the longer wildcard */
    CHECK_STR(routed(c, "example.com"), "shop");
    CHECK_STR(routed(c, "192.168.1.5"), "first");
    CHECK_STR(routed(c, "[::1]"), "first");
    CHECK_STR(routed(c, "evilshop.test"), "-");
    CHECK_STR(routed(c, "off.test"), "-");
    CHECK_STR(routed(c, "attacker.example"), "-"); /* DNS rebinding */
    pf_copy(c->default_site, sizeof c->default_site, "shop");
    CHECK_STR(routed(c, "anything.example"), "shop");
    free(c);
    pf_buf_free(&p);
}

static void config_versions(void)
{
    char path[PF_PATH_MAX], dir[PF_PATH_MAX];
    pf_buf list = {0}, old = {0};
    pf_fmt(path, sizeof path, "%s/my.ini", test_dir());
    pf_fmt(dir, sizeof dir, "%s/history", test_dir());
    CHECK(pf_conf_save(path, dir, "one", 3)); /* nothing to archive yet */
    for (int i = 0; i < PF_CONF_VERSIONS + 5; i++) {
        char text[16];
        pf_fmt(text, sizeof text, "v%d", i);
        CHECK(pf_conf_save(path, dir, text, strlen(text)));
        pf_sleep_ms(2);
    }
    pf_conf_versions_json(path, dir, &list);
    pf_json *j = pf_json_parse(pf_buf_str(&list), list.len);
    int n = 0;
    for (const pf_json *v = j ? j->child : NULL; v; v = v->next) n++;
    CHECK_INT(n, PF_CONF_VERSIONS);
    CHECK(j && pf_conf_read_version(path, dir, pf_json_get_str(j->child, "version", ""), &old));
    pf_fmt(path, sizeof path, "v%d", PF_CONF_VERSIONS + 3);
    CHECK_STR(pf_buf_str(&old), path);
    CHECK(!pf_conf_read_version("my.ini", dir, "../../etc/passwd", &old));
    pf_json_free(j);
    pf_buf_free(&list);
    pf_buf_free(&old);
}

static void hosts_file(void)
{
    static const char mine[] = "127.0.0.1 localhost\r\n# my comment\r\n10.0.0.1 nas";
    pf_buf a = {0}, b = {0};
    char path[PF_PATH_MAX], backups[PF_PATH_MAX], err[256];
    CHECK(pf_hosts_wanted("project.local") && pf_hosts_wanted("x.test") && !pf_hosts_wanted("example.com"));
    CHECK(!pf_hosts_wanted("*.x.test") && !pf_hosts_wanted("localhost") && !pf_hosts_wanted("127.0.0.1"));
    CHECK(!pf_hosts_wanted("a.test\n1.2.3.4 bank.com"));
    pf_hosts_render(mine, sizeof mine - 1, "a.test,b.local,example.com", &a);
    CHECK(pf_starts(a.data, mine));
    CHECK_HAS(a.data, "\r\n# BEGIN PortForge\r\n127.0.0.1 a.test\r\n::1 a.test\r\n127.0.0.1 b.local\r\n");
    CHECK(!strstr(a.data, "example.com"));
    pf_hosts_render(a.data, a.len, "a.test,b.local,example.com", &b);
    CHECK_STR(pf_buf_str(&b), a.data); /* running it twice changes nothing */
    b.len = 0;
    pf_hosts_render(a.data, a.len, "", &b);
    CHECK_STR(pf_buf_str(&b), "127.0.0.1 localhost\r\n# my comment\r\n10.0.0.1 nas\r\n");
    b.len = 0;
    pf_hosts_render("# BEGIN PortForge\n1.1.1.1 keep\n", 31, "", &b); /* end marker lost */
    CHECK_HAS(pf_buf_str(&b), "1.1.1.1 keep");
    a.len = b.len = 0; /* ... and still there after the next two updates */
    pf_hosts_render("# BEGIN PortForge\n1.1.1.1 keep\n", 31, "a.test", &a);
    pf_hosts_render(a.data, a.len, "b.test", &b);
    CHECK_HAS(pf_buf_str(&b), "1.1.1.1 keep");
    CHECK_HAS(pf_buf_str(&b), "127.0.0.1 b.test");
    CHECK(!strstr(b.data, "a.test"));

    pf_fmt(path, sizeof path, "%s/hosts", test_dir());
    pf_fmt(backups, sizeof backups, "%s/backups", test_dir());
    CHECK(pf_write_file(path, mine, sizeof mine - 1, false));
    CHECK(!pf_hosts_current(path, "a.test"));
    CHECK_INT(pf_hosts_apply(path, backups, "a.test", err, sizeof err), PF_HOSTS_OK);
    CHECK(pf_hosts_current(path, "a.test"));
    CHECK_INT(pf_hosts_apply(path, backups, "a.test", err, sizeof err), PF_HOSTS_UNCHANGED);
    CHECK_INT(pf_hosts_apply(path, backups, "", err, sizeof err), PF_HOSTS_OK);
    pf_buf_free(&a);
    pf_buf_free(&b);
}

/* ---- database helpers -------------------------------------------------------------------------------------------- */
static void recovery_log(void)
{
    unsigned f = pf_recovery_scan("2026-01-01 InnoDB: Starting crash recovery from checkpoint LSN=1\nready for connections.\n");
    CHECK_INT(f, PF_F_CRASH_RECOVERY | PF_F_READY);
    CHECK(pf_recovery_scan("[ERROR] mariadbd: Aria recovery failed. Please run aria_chk -r") & PF_F_ARIA_FAILED);
    CHECK(pf_recovery_scan("InnoDB: Database page corruption on disk or a failed read") & PF_F_INNODB_CORRUPT);
    CHECK(pf_recovery_scan("unknown variable 'x=1'") & PF_F_BAD_OPTION);
    CHECK_INT(pf_recovery_scan("mariadbd: Shutdown complete"), PF_F_CLEAN_SHUTDOWN);
    CHECK_INT(pf_recovery_scan(""), 0);
}

#ifdef _WIN32
#define EXE ".exe"
#else
#define EXE ""
#endif

static void put_program(const char *path)
{
    char dir[PF_PATH_MAX];
    pf_dirname(path, dir, sizeof dir);
    CHECK(pf_mkdirs(dir) && pf_write_file(path, "", 0, false));
}

static void runtime_search(void)
{
    pf_runtimes *r = calloc(1, sizeof *r);
    pf_db_tools *t = calloc(1, sizeof *t);
    char home[PF_PATH_MAX], app[PF_PATH_MAX], path[PF_PATH_MAX], found[PF_PATH_MAX];
    pf_fmt(home, sizeof home, "%s/home/runtimes", test_dir());
    pf_fmt(app, sizeof app, "%s/app/runtimes", test_dir());
    pf_copy(r->dir[0], PF_PATH_MAX, home);
    pf_copy(r->dir[1], PF_PATH_MAX, app);

    pf_fmt(path, sizeof path, "%s/php/php-cgi" EXE, app);
    put_program(path);
    CHECK(pf_php_find("", r, found, sizeof found));
    CHECK_STR(found, path);
    pf_fmt(path, sizeof path, "%s/php/php-8.4/php-cgi" EXE, home); /* the home folder wins */
    put_program(path);
    CHECK(pf_php_find("", r, found, sizeof found));
    CHECK_STR(found, path);
    CHECK(!pf_php_find("no/such/php-cgi", r, found, sizeof found)); /* a wrong setting is not papered over */

    pf_fmt(path, sizeof path, "%s/java/jdk-21-jre/bin/java" EXE, app);
    put_program(path);
    CHECK(pf_java_find("", r, found, sizeof found));
    CHECK_STR(found, path);

    pf_fmt(path, sizeof path, "%s/mysql/bin/mysql" EXE, app);
    put_program(path);
    pf_fmt(path, sizeof path, "%s/mysql/bin/mysqld" EXE, app);
    put_program(path);
    CHECK(pf_db_find_tools("", r, t));
    CHECK_STR(t->server, path);
    CHECK(t->mysql);
    pf_fmt(path, sizeof path, "%s/mariadb/mariadb-11.8/bin/mariadb" EXE, app);
    put_program(path);
    pf_fmt(path, sizeof path, "%s/mariadb/mariadb-11.8/bin/mariadbd" EXE, app);
    put_program(path);
    CHECK(pf_db_find_tools("", r, t));
    CHECK_STR(t->server, path);
    CHECK(!t->mysql);
    free(r);
    free(t);
}

static void stale_files(void)
{
    char pid[PF_PATH_MAX], sock[PF_PATH_MAX], marker[PF_PATH_MAX], text[32];
    pf_stale s;
    pf_fmt(pid, sizeof pid, "%s/db.pid", test_dir());
    pf_fmt(sock, sizeof sock, "%s/db.sock", test_dir());
    pf_fmt(marker, sizeof marker, "%s/db.running", test_dir());
    pf_recovery_check_stale(pid, sock, marker, &s);
    CHECK(!s.unclean && !s.alive && s.removed == 0);
    /* Our own process is alive but no database: the number was reused. */
    pf_fmt(text, sizeof text, "%lld\n", (long long)pf_self_pid());
    pf_write_file(pid, text, strlen(text), false);
    pf_write_file(sock, "", 0, false);
    pf_write_file(marker, "x", 1, false);
    pf_recovery_check_stale(pid, sock, marker, &s);
    CHECK(s.unclean && !s.alive);
    CHECK_INT(s.removed, 2);
    CHECK(!pf_exists(pid) && !pf_exists(sock));
    pf_write_file(pid, "garbage", 7, false);
    pf_recovery_check_stale(pid, sock, marker, &s);
    CHECK(!s.alive && s.removed == 1);
}

static void query_results(void)
{
    static const char xml[] =
        "<?xml version=\"1.0\"?>\n\n<resultset statement=\"SELECT 1 &lt; 2\" xmlns:xsi=\"x\">\n  <row>\n"
        "\t<field name=\"a&amp;b\">1 &lt; &quot;2&quot;</field>\n\t<field name=\"n\" xsi:nil=\"true\" />\n  </row>\n  <row>\n"
        "\t<field name=\"a&amp;b\"></field>\n\t<field name=\"n\">x</field>\n  </row>\n</resultset>\n"
        "<resultset statement=\"empty\">\n</resultset>\n";
    pf_buf out = {0};
    CHECK(pf_db_xml_to_json(xml, sizeof xml - 1, &out));
    CHECK_STR(pf_buf_str(&out), "[{\"columns\":[\"a&b\",\"n\"],\"rows\":[[\"1 \\u003c \\\"2\\\"\",null],[\"\",\"x\"]]},"
                                "{\"columns\":[],\"rows\":[]}]");
    static const char odd[] = "<resultset></row><field name=\"a\">1</field><row><field name=\"b\">2</field></row></row></resultset>";
    out.len = 0;
    CHECK(pf_db_xml_to_json(odd, sizeof odd - 1, &out));
    CHECK_STR(pf_buf_str(&out), "[{\"columns\":[],\"rows\":[[\"2\"]]}]");
    for (size_t n = 0; n < sizeof xml - 1; n++) { /* cut anywhere: still valid JSON */
        out.len = 0;
        pf_db_xml_to_json(xml, n, &out);
        pf_json *j = pf_json_parse(pf_buf_str(&out), out.len);
        if (!j) test_fail(__FILE__, __LINE__, "invalid JSON when cut at %d", (int)n);
        pf_json_free(j);
    }
    pf_buf_free(&out);
    CHECK(pf_backup_name_ok("manual-20260101-120000-000.sql") && !pf_backup_name_ok("../x.sql") && !pf_backup_name_ok("a.sql.tmp"));
    CHECK(!pf_backup_name_ok(".sql") && !pf_backup_name_ok("A b.sql"));
}

/* ---- logs ----------------------------------------------------------------------------------------------------------- */
static void logs(void)
{
    char path[PF_PATH_MAX], other[PF_PATH_MAX];
    pf_buf b = {0};
    pf_fmt(path, sizeof path, "%s/portforge.log", test_dir());
    pf_fmt(other, sizeof other, "%s/java.log", test_dir());
    pf_log_init(path, true, PF_INFO, false);
    pf_log(PF_DEBUG, "t", "not shown");
    pf_log(PF_ERROR, "t", "first\r\n{\"level\":\"info\"} %s", "forged");
    pf_read_file(path, 65536, &b);
    CHECK_INT(b.len > 0 && strchr(b.data, '\n') == b.data + b.len - 1, 1); /* one event, one line */
    pf_tail *t = pf_tail_create();
    pf_tail_add(t, other, "java-shop");
    static const char java[] = "INFO up\nException in thread \"main\" java.lang.Error\n\tat Main.main\nhalf";
    CHECK(pf_write_file(other, java, sizeof java - 1, false));
    pf_tail_poll(t);
    b.len = 0;
    pf_log_query(0, PF_WARN, "java", 0, &b);
    CHECK_HAS(pf_buf_str(&b), "java.lang.Error");
    CHECK_HAS(pf_buf_str(&b), "at Main.main"); /* a stack trace keeps its level */
    CHECK(!strstr(b.data, "INFO up") && !strstr(b.data, "half"));
    pf_tail_free(t);
    CHECK(pf_header_is_secret("Authorization") && pf_header_is_secret("cookie") && !pf_header_is_secret("Accept"));
    pf_buf_free(&b);
    pf_log_shutdown();
}

/* ---- thread pool ------------------------------------------------------------------------------------------------------ */
static pf_atomic g_count, g_gate;
static void count_job(void *arg)
{
    (void)arg;
    while (!pf_atomic_get(&g_gate)) pf_sleep_ms(1);
    pf_atomic_add(&g_count, 1);
}

static void thread_pool(void)
{
    pf_atomic_set(&g_count, 0);
    pf_atomic_set(&g_gate, 0);
    pf_pool *p = pf_pool_create(4, 8);
    int taken = 0;
    for (int i = 0; i < 200 && pf_pool_busy(p) < 4; i++) {
        if (taken < 4 && pf_pool_submit(p, count_job, NULL)) taken++;
        pf_sleep_ms(1);
    }
    CHECK_INT(pf_pool_busy(p), 4);
    for (int i = 0; i < 20; i++) taken += pf_pool_submit(p, count_job, NULL);
    CHECK_INT(taken, 12); /* four running, eight waiting, the rest refused */
    pf_atomic_set(&g_gate, 1);
    pf_pool_destroy(p); /* finishes what was accepted */
    CHECK_INT(pf_atomic_get(&g_count), 12);
}

const pf_test pf_tests[] = {
    {"util: strings and numbers", strings},
    {"util: bounded buffers", buffers},
    {"util: URL decoding", url_decoding},
    {"util: SHA-256, HMAC, PBKDF2, CRC-32", hashing},
    {"util: password hashes", passwords},
    {"net: private addresses", private_addresses},
    {"util: dates", dates},
    {"util: files and locks", files},
    {"json: writer and parser", json},
    {"ini: keeps comments and order", ini},
    {"path: traversal and Windows tricks", url_paths},
    {"path: hidden files", hidden_paths},
    {"http: request parsing", http_requests},
    {"http: smuggling and header injection", http_smuggling},
    {"http: chunked decoding", chunked},
    {"http: ranges", ranges},
    {"gzip: round trip", gzip_round_trip},
    {"fastcgi: records", fastcgi},
    {"config: validation", configuration},
    {"config: documented example", example_config},
    {"config: host routing", routing},
    {"config: versions", config_versions},
    {"hosts: managed block", hosts_file},
    {"db: reading the error log", recovery_log},
    {"db: stale files after a crash", stale_files},
    {"runtimes: where programs are found", runtime_search},
    {"db: query results", query_results},
    {"log: one event per line, tailing", logs},
    {"threadpool: bounded queue", thread_pool},
    {NULL, NULL},
};
