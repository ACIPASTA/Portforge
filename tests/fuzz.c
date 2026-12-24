/* Deterministic mutation fuzzing of everything that reads untrusted bytes.
 * The value of this program is in the sanitizer builds: any read or write out
 * of bounds ends it. PF_FUZZ_ROUNDS raises the number of rounds. */
#include "test.h"

#include "bridges/fastcgi.h"
#include "core/http.h"
#include "core/ini.h"
#include "core/json.h"
#include "core/path.h"
#include "db/db.h"
#include "net/config.h"
#include "net/hosts.h"

static uint64_t g_state = 0x9E3779B97F4A7C15ULL;
static uint32_t rnd(uint32_t n)
{
    g_state ^= g_state << 13;
    g_state ^= g_state >> 7;
    g_state ^= g_state << 17;
    return (uint32_t)((g_state >> 32) % n);
}

/* Exactly sized heap copy, so one byte too far is noticed. */
static char *mutate(const char *seed, size_t len, size_t *out_len)
{
    static const char *const tokens[] = {"\r\n", "\r\n\r\n", "%2e%2e", "\x00", "%00", ":", " ", "\t", "0", "ffffffffffffffff", "[", "]",
                                         "\"", "\\", "\xff", "\xC3", "Content-Length: 1\r\n", "<row>", "</field>", "&amp;", "..", "~1"};
    size_t cap = len + 256, n = len;
    char *tmp = malloc(cap);
    memcpy(tmp, seed, len);
    for (uint32_t k = 1 + rnd(6); k > 0; k--) {
        size_t at = n ? rnd((uint32_t)n) : 0;
        switch (rnd(5)) {
        case 0:
            if (n) tmp[at] = (char)rnd(256);
            break;
        case 1:
            if (n) tmp[at] ^= (char)(1 << rnd(8));
            break;
        case 2: { /* delete a piece */
            size_t cut = n ? 1 + rnd((uint32_t)(n - at < 16 ? n - at : 16)) : 0;
            memmove(tmp + at, tmp + at + cut, n - at - cut);
            n -= cut;
            break;
        }
        case 3: { /* insert something interesting */
            const char *t = tokens[rnd(PF_COUNT(tokens))];
            size_t m = *t ? strlen(t) : 1;
            if (n + m > cap) break;
            memmove(tmp + at + m, tmp + at, n - at);
            memcpy(tmp + at, t, m);
            n += m;
            break;
        }
        default:
            n = n ? rnd((uint32_t)n + 1) : 0;
            break;
        }
    }
    char *out = malloc(n ? n : 1);
    memcpy(out, tmp, n);
    free(tmp);
    *out_len = n;
    return out;
}

static int rounds(int base)
{
    char v[16];
    int64_t n;
    return pf_getenv("PF_FUZZ_ROUNDS", v, sizeof v) && pf_parse_i64(v, 1, 100000000, &n) ? (int)n : base;
}

static void fuzz_http(void)
{
    static const char *const seeds[] = {
        "GET /a/b?x=1 HTTP/1.1\r\nHost: example.test:8080\r\nAccept: */*\r\nRange: bytes=0-9\r\n\r\n",
        "POST http://a.test/x HTTP/1.1\r\nHost: a.test\r\nTransfer-Encoding: chunked\r\nExpect: 100-continue\r\n\r\n",
        "OPTIONS * HTTP/1.0\r\nHost: [::1]:80\r\nConnection: keep-alive, x\r\n\r\n",
    };
    for (int i = rounds(60000); i > 0; i--) {
        const char *s = seeds[rnd(PF_COUNT(seeds))];
        size_t n, scan = 0;
        char *t = mutate(s, strlen(s), &n);
        pf_request r;
        size_t head = pf_http_head_end(t, n, &scan);
        if (head) {
            int st = pf_http_parse_request(t, head, &r);
            if (st == 0) {
                /* What was accepted must be safe to forward and to log. */
                CHECK(r.target[0] == '/' || strcmp(r.target, "*") == 0);
                CHECK(!strpbrk(r.target, " \r\n") && !strpbrk(r.host, " \r\n/"));
                CHECK(!(r.chunked && r.content_length >= 0));
                for (int k = 0; k < r.header_count; k++) CHECK(pf_http_token(r.headers[k].name) && pf_http_value_ok(r.headers[k].value));
                char path[PF_PATH_MAX];
                if (r.target[0] == '/' && pf_path_from_url(r.target, r.path_len, path, sizeof path)) {
                    CHECK(path[0] == '/' && !strstr(path, "/../") && !strchr(path, '\\') && !strchr(path, ':'));
                    CHECK(!pf_ends_i(path, "/.."));
                }
            }
            pf_request_free(&r);
        }
        free(t);
    }
}

static void fuzz_paths(void)
{
    static const char seed[] = "/%2e%2e/a%5c..%5cb/con/x::$DATA/%c0%ae/SECRET~1.TXT";
    for (int i = rounds(60000); i > 0; i--) {
        size_t n;
        char path[PF_PATH_MAX], *t = mutate(seed, sizeof seed - 1, &n);
        if (pf_path_from_url(t, n, path, sizeof path)) {
            CHECK(path[0] == '/' && !strchr(path, '\\') && !strchr(path, ':'));
            CHECK(!strstr(path, "/../") && !pf_ends_i(path, "/.."));
        }
        free(t);
    }
}

static void fuzz_chunked(void)
{
    static const char seed[] = "5\r\nhello\r\n6;x=y\r\n world\r\n0\r\nA: b\r\n\r\n";
    for (int i = rounds(60000); i > 0; i--) {
        size_t n, at = 0;
        char out[16], *t = mutate(seed, sizeof seed - 1, &n);
        pf_chunked d = {0};
        for (int guard = 0; at < n && guard < 4000; guard++) {
            size_t used = 0, made = 0, room = 1 + rnd(sizeof out);
            pf_chunk_result r = pf_chunked_feed(&d, t + at, n - at, &used, out, room, &made);
            CHECK(used <= n - at && made <= room);
            at += used;
            if (r != PF_CHUNK_MORE) break;
        }
        free(t);
    }
}

static void ignore(void *ctx, int type, const char *data, size_t len)
{
    size_t *sum = ctx;
    (void)type;
    for (size_t i = 0; i < len; i++) *sum += (unsigned char)data[i];
}

static void fuzz_fastcgi(void)
{
    pf_buf seed = {0};
    pf_fcgi_stream(&seed, PF_FCGI_STDOUT, "Status: 200\r\n\r\nbody", 19);
    pf_fcgi_stream(&seed, PF_FCGI_STDERR, "oops", 4);
    pf_buf_put(&seed, "\x01\x03\x00\x01\x00\x08\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 16);
    for (int i = rounds(60000); i > 0; i--) {
        size_t n, at = 0, sum = 0;
        char *t = mutate(seed.data, seed.len, &n);
        pf_fcgi_parser p = {0};
        while (at < n) {
            size_t step = 1 + rnd(20);
            if (step > n - at) step = n - at;
            if (!pf_fcgi_feed(&p, t + at, step, ignore, &sum)) break;
            at += step;
        }
        free(t);
    }
    pf_buf_free(&seed);
}

/* strstr would stop at the zero bytes this program likes to insert. */
static bool contains(const pf_buf *b, const char *part)
{
    size_t n = strlen(part);
    for (size_t i = 0; i + n <= b->len; i++)
        if (memcmp(b->data + i, part, n) == 0) return true;
    return false;
}

static void fuzz_text_formats(void)
{
    static const char json[] = "{\"a\":[1,-2.5e3,true,null,\"\\u00fc\\ud83d\\ude00\"],\"b\":{\"c\":\"\\n\"}}";
    static const char xml[] = "<resultset statement=\"x\"><row><field name=\"a\">1&amp;2</field><field name=\"b\" xsi:nil=\"true\" /></row></resultset>";
    static const char hosts[] = "127.0.0.1 localhost\r\n# BEGIN PortForge\r\n127.0.0.1 a.test\r\n# END PortForge\r\n";
    pf_config *cfg = malloc(sizeof *cfg);
    for (int i = rounds(4000); i > 0; i--) {
        size_t n;
        char err[128], *t = mutate(json, sizeof json - 1, &n);
        pf_json_free(pf_json_parse(t, n));
        free(t);

        pf_buf out = {0}, problems = {0};
        t = mutate(xml, sizeof xml - 1, &n);
        pf_db_xml_to_json(t, n, &out);
        pf_json *j = pf_json_parse(pf_buf_str(&out), out.len);
        /* Valid JSON may hold a zero character; our own parser refuses those. */
        if (!j && !strstr(pf_buf_str(&out), "\\u0000")) test_fail(__FILE__, __LINE__, "bad JSON %s from %.*s", pf_buf_str(&out), (int)n, t);
        pf_json_free(j);
        free(t);

        out.len = 0;
        t = mutate(hosts, sizeof hosts - 1, &n);
        pf_hosts_render(t, n, "b.test", &out);
        CHECK(contains(&out, "127.0.0.1 b.test"));
        free(t);

        t = mutate(PF_DEFAULT_CONFIG, strlen(PF_DEFAULT_CONFIG), &n);
        pf_ini ini;
        if (pf_ini_parse(&ini, t, n, err, sizeof err)) {
            pf_config_from_ini(cfg, &ini, &problems);
            pf_config_route(cfg, "x.test");
            pf_ini_free(&ini);
        }
        free(t);
        pf_buf_free(&out);
        pf_buf_free(&problems);
    }
    free(cfg);
}

const pf_test pf_tests[] = {
    {"fuzz: HTTP requests", fuzz_http},
    {"fuzz: URL paths", fuzz_paths},
    {"fuzz: chunked bodies", fuzz_chunked},
    {"fuzz: FastCGI records", fuzz_fastcgi},
    {"fuzz: JSON, XML, INI, hosts", fuzz_text_formats},
    {NULL, NULL},
};
