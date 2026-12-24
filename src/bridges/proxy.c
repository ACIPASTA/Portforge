#include "bridges/proxy.h"

#include "debug/log.h"

#include <string.h>

#define CHUNK 32768

bool pf_upstream_parse(const char *url, pf_upstream *out)
{
    memset(out, 0, sizeof *out);
    if (!pf_starts(url, "http://")) return false;
    url += 7;
    size_t n = strcspn(url, "/");
    char auth[300];
    if (n == 0 || !pf_copy_n(auth, sizeof auth, url, n) || !pf_copy(out->base, sizeof out->base, url + n)) return false;
    n = strlen(out->base);
    if (n > 0 && out->base[n - 1] == '/') out->base[n - 1] = 0;
    char *colon = strrchr(auth, ':'), *close = strchr(auth, ']');
    int64_t port = 80;
    if (colon && (!close || colon > close)) {
        if (!pf_parse_i64(colon + 1, 1, 65535, &port)) return false;
        *colon = 0;
    }
    out->port = (uint16_t)port;
    n = strlen(auth);
    if (auth[0] == '[' && n > 2 && auth[n - 1] == ']') return pf_copy_n(out->host, sizeof out->host, auth + 1, n - 2);
    for (const char *p = auth; *p; p++)
        if ((unsigned char)*p <= ' ' || strchr("@?#[]\\", *p)) return false;
    return auth[0] && pf_copy(out->host, sizeof out->host, auth);
}

/* ---- request -------------------------------------------------------------------- */
static bool listed(const pf_request *req, const char *name)
{
    /* Headers named by "Connection" are hop-by-hop as well. */
    for (int i = 0; i < req->header_count; i++)
        if (pf_ieq(req->headers[i].name, "Connection") && pf_http_list_has(req->headers[i].value, name)) return true;
    return false;
}

static void build_head(pf_buf *b, pf_conn *c, const pf_request *req, const pf_upstream *up)
{
    const char *host = pf_request_header(req, "Host"), *xff = pf_request_header(req, "X-Forwarded-For");
    pf_buf_printf(b, "%s %s%s HTTP/1.1\r\n", req->method_name, up->base, req->target);
    if (host) pf_buf_printf(b, "Host: %s\r\n", host);
    else pf_buf_printf(b, "Host: %s:%u\r\n", up->host, (unsigned)up->port);
    for (int i = 0; i < req->header_count; i++) {
        const char *k = req->headers[i].name;
        if (pf_http_hop_by_hop(k) || listed(req, k) || pf_ieq(k, "Host") || pf_ieq(k, "Content-Length") ||
            pf_ieq(k, "Expect") || pf_ieq_n(k, "X-Forwarded-", 12) || pf_ieq(k, "Forwarded") || pf_ieq(k, "X-Real-IP"))
            continue;
        pf_buf_printf(b, "%s: %s\r\n", k, req->headers[i].value);
    }
    /* Only a proxy on this computer may vouch for an earlier address. */
    if (xff && pf_conn_is_loopback(c)) pf_buf_printf(b, "X-Forwarded-For: %s, %s\r\n", xff, pf_conn_ip(c));
    else pf_buf_printf(b, "X-Forwarded-For: %s\r\n", pf_conn_ip(c));
    pf_buf_printf(b, "X-Forwarded-Proto: %s\r\n", pf_conn_is_tls(c) ? "https" : "http");
    if (host) pf_buf_printf(b, "X-Forwarded-Host: %s\r\n", host);
    pf_buf_printf(b, "X-Forwarded-Port: %u\r\n", (unsigned)pf_conn_local_port(c));
    if (req->chunked) pf_buf_puts(b, "Transfer-Encoding: chunked\r\n");
    else if (req->content_length >= 0) pf_buf_printf(b, "Content-Length: %lld\r\n", (long long)req->content_length);
    pf_buf_puts(b, "Connection: close\r\n\r\n");
}

static bool send_all(pf_sock s, const void *data, size_t len, int timeout_ms)
{
    const char *p = data;
    while (len > 0) {
        int n = pf_sock_send(s, p, len, timeout_ms);
        if (n <= 0) return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

typedef enum relay { SENT, UPSTREAM_CLOSED, CLIENT_ERROR } relay;

static relay send_body(pf_conn *c, const pf_request *req, pf_sock s, int timeout_ms, int *status)
{
    char chunk[CHUNK], size[24];
    for (;;) {
        int64_t n = pf_body_read(c, chunk, sizeof chunk, status);
        if (n < 0) return CLIENT_ERROR;
        if (n == 0) break;
        if (req->chunked) {
            pf_fmt(size, sizeof size, "%llx\r\n", (unsigned long long)n);
            if (!send_all(s, size, strlen(size), timeout_ms)) return UPSTREAM_CLOSED;
        }
        if (!send_all(s, chunk, (size_t)n, timeout_ms)) return UPSTREAM_CLOSED;
        if (req->chunked && !send_all(s, "\r\n", 2, timeout_ms)) return UPSTREAM_CLOSED;
    }
    if (req->chunked && !send_all(s, "0\r\n\r\n", 5, timeout_ms)) return UPSTREAM_CLOSED;
    return SENT;
}

/* ---- response ------------------------------------------------------------------- */
/* Reads up to the blank line. Returns the head's length, 0 on failure. */
static size_t read_head(pf_sock s, pf_buf *in, int timeout_ms, bool *timed_out)
{
    size_t scan = 0;
    int64_t deadline = pf_now_ms() + timeout_ms;
    for (;;) {
        char chunk[8192];
        size_t end = pf_http_head_end(pf_buf_str(in), in->len, &scan);
        if (end) return end;
        int64_t left = deadline - pf_now_ms();
        int n = left > 0 ? pf_sock_recv(s, chunk, sizeof chunk, (int)left) : PF_IO_TIMEOUT;
        *timed_out = n == PF_IO_TIMEOUT;
        if (n <= 0 || in->len > 65536 || !pf_buf_put(in, chunk, (size_t)n)) return 0;
    }
}

static void relay_response(pf_conn *c, const pf_request *req, pf_sock s, pf_buf *in, int timeout_ms, const char *who)
{
    pf_header h[PF_MAX_HEADERS];
    int status = 0, minor = 0, n = -1;
    size_t end = 0;
    bool timed_out = false;
    for (;;) {
        end = read_head(s, in, timeout_ms, &timed_out);
        char *nl = end ? memchr(in->data, '\n', end) : NULL;
        if (nl && nl > in->data) {
            nl[-1] = 0;
            status = pf_http_parse_status(in->data, &minor);
            if (status) n = pf_http_split_headers(nl + 1, end - (size_t)(nl + 1 - in->data), h, PF_MAX_HEADERS, false);
        }
        if (n < 0) {
            pf_log(PF_ERROR, "proxy", "%s sent %s for %s", who, timed_out ? "no answer in time" : "no valid answer", req->target);
            pf_resp_error(c, timed_out ? 504 : 502, timed_out ? "The application did not answer in time." : "The application sent no valid answer.");
            return;
        }
        if (status >= 200) break;
        pf_buf_consume(in, end); /* 100 Continue, 103 Early Hints */
        n = -1;
    }

    bool chunked = false;
    int64_t length = -1;
    pf_resp_begin(c, status);
    for (int i = 0; i < n; i++) {
        if (pf_ieq(h[i].name, "Transfer-Encoding")) chunked = pf_http_list_has(h[i].value, "chunked");
        else if (pf_ieq(h[i].name, "Content-Length")) {
            if (!pf_parse_i64(h[i].value, 0, INT64_MAX / 2, &length)) length = -1;
        } else if (!pf_http_hop_by_hop(h[i].name)) {
            pf_resp_header(c, h[i].name, h[i].value);
        }
    }
    if (chunked) length = -1;
    pf_buf_consume(in, end);
    bool empty = req->method == PF_HEAD || status == 204 || status == 304;
    if (!pf_resp_start(c, length)) return;
    int64_t left = length;
    pf_chunked dec;
    memset(&dec, 0, sizeof dec);
    while (!empty && left != 0) {
        char out[CHUNK];
        if (in->len == 0) {
            int k = pf_sock_recv(s, out, sizeof out, timeout_ms);
            if (k == 0 && !chunked && left < 0) break; /* body ends with the connection */
            if (k <= 0) {
                pf_log(PF_ERROR, "proxy", "%s broke off while sending %s", who, req->target);
                pf_resp_abort(c);
                return;
            }
            pf_buf_put(in, out, (size_t)k);
        }
        size_t used = in->len, made = in->len;
        if (chunked) {
            pf_chunk_result r = pf_chunked_feed(&dec, in->data, in->len, &used, out, sizeof out, &made);
            if (r == PF_CHUNK_BAD) {
                pf_resp_abort(c);
                return;
            }
            if (made && !pf_resp_write(c, out, made)) return;
            if (r == PF_CHUNK_DONE) break;
        } else {
            if (left > 0 && (int64_t)used > left) used = (size_t)left;
            if (!pf_resp_write(c, in->data, used)) return;
            if (left > 0) left -= (int64_t)used;
        }
        pf_buf_consume(in, used);
    }
    pf_resp_finish(c);
}

void pf_proxy_handle(pf_conn *c, const pf_request *req, const pf_upstream *up, int timeout_ms)
{
    char who[300];
    pf_buf head = {0}, in = {0};
    pf_neterr e;
    int st = 0;
    pf_fmt(who, sizeof who, "%s:%u", up->host, (unsigned)up->port);
    pf_sock s = pf_sock_connect(up->host, up->port, 5000, &e);
    if (s == PF_BAD_SOCK) {
        pf_log(PF_WARN, "proxy", "cannot connect to %s", who);
        pf_resp_error(c, e == PF_NET_TIMEOUT ? 504 : 502, "The application behind this address is not running.");
        return;
    }
    build_head(&head, c, req, up);
    relay r = !head.failed && send_all(s, head.data, head.len, timeout_ms) ? send_body(c, req, s, timeout_ms, &st)
                                                                            : UPSTREAM_CLOSED;
    /* An early refusal (413, 401) arrives while the body is still being sent,
     * so look for an answer even if sending failed. */
    if (r == CLIENT_ERROR) pf_resp_error(c, st ? st : 400, NULL);
    else relay_response(c, req, s, &in, timeout_ms, who);
    pf_sock_close(s);
    pf_buf_free(&head);
    pf_buf_free(&in);
}

int pf_http_probe(const char *method, const char *host, uint16_t port, const char *path, int timeout_ms)
{
    pf_buf b = {0}, in = {0};
    int status = 0, minor;
    bool timed_out;
    pf_sock s = pf_sock_connect(host, port, timeout_ms, NULL);
    if (s == PF_BAD_SOCK) return 0;
    pf_buf_printf(&b, "%s %s HTTP/1.1\r\nHost: localhost:%u\r\nUser-Agent: PortForge-Health\r\nContent-Length: 0\r\n"
                      "Connection: close\r\n\r\n", method, path, (unsigned)port);
    if (send_all(s, b.data, b.len, timeout_ms) && read_head(s, &in, timeout_ms, &timed_out)) {
        in.data[strcspn(in.data, "\r\n")] = 0;
        status = pf_http_parse_status(in.data, &minor);
    }
    pf_sock_close(s);
    pf_buf_free(&b);
    pf_buf_free(&in);
    return status;
}
