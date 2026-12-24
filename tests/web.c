#include "web.h"

#include "core/http.h"

#ifdef PF_HAVE_TLS
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

typedef struct tls_client {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt ca;
} tls_client;

static int tls_out(void *ctx, const unsigned char *buf, size_t len)
{
    int n = pf_sock_send(((web *)ctx)->s, buf, len, 5000);
    return n > 0 ? n : -1;
}

static int tls_in(void *ctx, unsigned char *buf, size_t len, uint32_t timeout)
{
    int n = pf_sock_recv(((web *)ctx)->s, buf, len, timeout ? (int)timeout : 5000);
    return n >= 0 ? n : n == PF_IO_TIMEOUT ? MBEDTLS_ERR_SSL_TIMEOUT : -1;
}

static void tls_close(web *w)
{
    tls_client *t = w->tls;
    if (!t) return;
    mbedtls_ssl_free(&t->ssl);
    mbedtls_ssl_config_free(&t->conf);
    mbedtls_x509_crt_free(&t->ca);
    free(t);
    w->tls = NULL;
}

bool web_open_tls(web *w, uint16_t port, const char *host, const char *ca_file)
{
    pf_buf pem = {0};
    if (!web_open(w, port)) return false;
    tls_client *t = calloc(1, sizeof *t);
    w->tls = t;
    mbedtls_ssl_init(&t->ssl);
    mbedtls_ssl_config_init(&t->conf);
    mbedtls_x509_crt_init(&t->ca);
    bool ok = pf_read_file(ca_file, 65536, &pem) &&
              mbedtls_x509_crt_parse(&t->ca, (const unsigned char *)pf_buf_str(&pem), pem.len + 1) == 0 &&
              mbedtls_ssl_config_defaults(&t->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                          MBEDTLS_SSL_PRESET_DEFAULT) == 0;
    pf_buf_free(&pem);
    mbedtls_ssl_conf_authmode(&t->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&t->conf, &t->ca, NULL);
    mbedtls_ssl_conf_read_timeout(&t->conf, 5000);
    ok = ok && mbedtls_ssl_setup(&t->ssl, &t->conf) == 0 && mbedtls_ssl_set_hostname(&t->ssl, host) == 0;
    mbedtls_ssl_set_bio(&t->ssl, w, tls_out, NULL, tls_in);
    int rc = -1;
    for (int i = 0; ok && i < 20; i++) {
        rc = mbedtls_ssl_handshake(&t->ssl);
        if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) break;
    }
    if (rc != 0) web_close(w);
    return rc == 0;
}

static int tls_recv(web *w, char *buf, size_t len, int timeout_ms)
{
    tls_client *t = w->tls;
    mbedtls_ssl_conf_read_timeout(&t->conf, (uint32_t)timeout_ms);
    for (;;) { /* TLS 1.3 sends session tickets between the data */
        int n = mbedtls_ssl_read(&t->ssl, (unsigned char *)buf, len);
        if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE ||
            n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET)
            continue;
        return n == MBEDTLS_ERR_SSL_TIMEOUT ? PF_IO_TIMEOUT : n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY ? 0 : n;
    }
}

static int tls_send(web *w, const char *buf, size_t len)
{
    return mbedtls_ssl_write(&((tls_client *)w->tls)->ssl, (const unsigned char *)buf, len);
}
#else
static void tls_close(web *w) { (void)w; }
static int tls_recv(web *w, char *buf, size_t len, int timeout_ms)
{
    (void)w, (void)buf, (void)len, (void)timeout_ms;
    return -1;
}
static int tls_send(web *w, const char *buf, size_t len)
{
    (void)w, (void)buf, (void)len;
    return -1;
}
bool web_open_tls(web *w, uint16_t port, const char *host, const char *ca_file)
{
    (void)w, (void)port, (void)host, (void)ca_file;
    return false;
}
#endif

bool web_open(web *w, uint16_t port)
{
    pf_neterr e;
    memset(w, 0, sizeof *w);
    w->s = pf_sock_connect("127.0.0.1", port, 5000, &e);
    return w->s != PF_BAD_SOCK;
}

void web_close(web *w)
{
    tls_close(w);
    if (w->s != PF_BAD_SOCK) pf_sock_close(w->s);
    w->s = PF_BAD_SOCK;
    pf_buf_free(&w->in);
}

bool web_send(web *w, const void *data, size_t len)
{
    const char *p = data;
    while (len > 0) {
        int n = w->tls ? tls_send(w, p, len) : pf_sock_send(w->s, p, len, 5000);
        if (n <= 0) return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

bool web_puts(web *w, const char *text) { return web_send(w, text, strlen(text)); }

static int more(web *w, int64_t deadline)
{
    char chunk[16384];
    int64_t left = deadline - pf_now_ms();
    if (left <= 0) return PF_IO_TIMEOUT;
    int n = w->tls ? tls_recv(w, chunk, sizeof chunk, (int)left) : pf_sock_recv(w->s, chunk, sizeof chunk, (int)left);
    if (n > 0) pf_buf_put(&w->in, chunk, (size_t)n);
    return n;
}

bool web_ended(web *w, int timeout_ms)
{
    int64_t deadline = pf_now_ms() + timeout_ms;
    int n;
    while ((n = more(w, deadline)) > 0) {
    }
    return n != PF_IO_TIMEOUT;
}

static void header_of(const reply *r, const char *name, char *out, size_t cap)
{
    const char *p = r->head.data;
    size_t n = strlen(name);
    out[0] = 0;
    while (p && (p = strchr(p, '\n')) != NULL) {
        p++;
        if (pf_ieq_n(p, name, n) && p[n] == ':') {
            const char *v = p + n + 1;
            while (*v == ' ') v++;
            pf_copy_n(out, cap, v, strcspn(v, "\r\n"));
            break;
        }
    }
}

const char *reply_header(const reply *r, const char *name)
{
    static char value[4096];
    header_of(r, name, value, sizeof value);
    return value;
}

void reply_free(reply *r)
{
    pf_buf_free(&r->head);
    pf_buf_free(&r->body);
    memset(r, 0, sizeof *r);
}

bool web_read(web *w, reply *r, bool head_only, int timeout_ms)
{
    int64_t deadline = pf_now_ms() + timeout_ms, length = -1;
    size_t scan = 0, head;
    int minor;
    reply_free(r);
    while ((head = pf_http_head_end(pf_buf_str(&w->in), w->in.len, &scan)) == 0)
        if (more(w, deadline) <= 0) return false;
    pf_buf_put(&r->head, w->in.data, head);
    pf_buf_consume(&w->in, head);
    char line[128], value[64]; /* several threads may read at once */
    pf_copy_n(line, sizeof line, pf_buf_str(&r->head), strcspn(r->head.data, "\r\n"));
    r->status = pf_http_parse_status(line, &minor);
    pf_buf_str(&r->body);
    if (r->status == 100) return true;
    if (head_only || r->status == 204 || r->status == 304) {
        r->complete = true;
        return true;
    }
    header_of(r, "Transfer-Encoding", value, sizeof value);
    if (pf_ieq(value, "chunked")) {
        pf_chunked d = {0};
        for (;;) {
            char out[8192];
            size_t used = 0, made = 0;
            pf_chunk_result res = pf_chunked_feed(&d, pf_buf_str(&w->in), w->in.len, &used, out, sizeof out, &made);
            pf_buf_put(&r->body, out, made);
            pf_buf_consume(&w->in, used);
            r->complete = res == PF_CHUNK_DONE;
            if (res != PF_CHUNK_MORE) return true;
            if (made == 0 && used == 0 && more(w, deadline) <= 0) return true;
        }
    }
    header_of(r, "Content-Length", value, sizeof value);
    bool sized = pf_parse_i64(value, 0, INT64_MAX, &length);
    for (;;) {
        size_t n = w->in.len;
        if (sized && (int64_t)(r->body.len + n) > length) n = (size_t)length - r->body.len;
        pf_buf_put(&r->body, w->in.data, n);
        pf_buf_consume(&w->in, n);
        if (sized && (int64_t)r->body.len == length) break;
        int got = more(w, deadline);
        if (got > 0) continue;
        r->complete = !sized && got == 0;
        return true;
    }
    r->complete = true;
    return true;
}

int web_call(uint16_t port, const char *host, const char *method, const char *path, const char *headers,
             const void *body, size_t len, reply *r)
{
    web w;
    pf_buf b = {0};
    reply_free(r);
    if (!web_open(&w, port)) return 0;
    pf_buf_printf(&b, "%s %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n%s", method, path, host, headers ? headers : "");
    if (body) pf_buf_printf(&b, "Content-Length: %llu\r\n", (unsigned long long)len);
    pf_buf_puts(&b, "\r\n");
    bool ok = web_send(&w, b.data, b.len);
    if (ok && body) web_send(&w, body, len); /* a refusal may arrive before the end */
    pf_buf_free(&b);
    if (ok) web_read(&w, r, strcmp(method, "HEAD") == 0, 30000);
    web_close(&w);
    return r->status;
}

int web_get(uint16_t port, const char *host, const char *path, reply *r)
{
    return web_call(port, host, "GET", path, NULL, NULL, 0, r);
}
