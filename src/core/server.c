#include "core/server.h"

#include "core/threadpool.h"

#include <stdlib.h>
#include <string.h>

#define MAX_LISTENERS 8
#define IO_CHUNK 16384

typedef struct listener {
    pf_sock sock;
    bool tls;
    uint16_t port;
} listener;

struct pf_conn {
    pf_server *srv;
    pf_sock sock;
    pf_tls_session *tls;
    bool handshaken;
    char ip[46];
    bool loopback;
    uint16_t local_port;

    pf_buf in; /* received, not yet consumed */
    size_t scan;
    int64_t deadline; /* while waiting in the poll thread */
    int requests;

    /* request body */
    int64_t body_left; /* Content-Length framing */
    pf_chunked chunk;
    bool chunked, body_done, body_failed, want_continue;
    int64_t body_read, body_wait_ms;
    int64_t bytes_in;

    /* response */
    int status;
    pf_buf head;
    bool begun, started, finished, failed, keep_alive, no_body, resp_chunked, http11;
    bool has_type, has_length;
    int64_t resp_left;
    int64_t bytes_out;

    char site[64], runtime[16];
    struct pf_conn *all_prev, *all_next; /* every open connection */
    struct pf_conn *next;                /* handover queue */
};

struct pf_server {
    pf_server_opts o;
    listener ls[MAX_LISTENERS];
    int nls;
    pf_pool *pool;
    pf_thread thread;
    bool running;
    pf_wakeup wake;
    pf_mutex lock; /* guards all, inbox, count */
    pf_cond emptied;
    pf_conn *all, *inbox;
    int count;
    pf_atomic stopping, requests, bytes_out, rejected;
};

void pf_server_defaults(pf_server_opts *o)
{
    int cpus = pf_cpu_count();
    memset(o, 0, sizeof *o);
    o->workers = cpus * 2 < 8 ? 8 : cpus * 2 > 64 ? 64 : cpus * 2;
    o->queue = 256;
    o->max_conns = 1024;
    o->max_conns_per_ip = 256;
    o->header_timeout_ms = 10000;
    o->body_timeout_ms = 15000;
    o->idle_timeout_ms = 15000;
    o->write_timeout_ms = 30000;
    o->min_body_rate = 1024;
    o->max_header = 32 * 1024;
    o->max_body = 64LL * 1024 * 1024;
}

/* ---- raw connection I/O --------------------------------------------------- */
static int raw_recv(pf_conn *c, void *buf, size_t len, int timeout_ms)
{
    int n = c->tls ? pf_tls_recv(c->tls, buf, len, timeout_ms) : pf_sock_recv(c->sock, buf, len, timeout_ms);
    if (n > 0) c->bytes_in += n;
    return n;
}

static bool raw_send(pf_conn *c, const void *data, size_t len)
{
    const char *p = data;
    while (len > 0) {
        size_t k = c->tls && len > IO_CHUNK ? IO_CHUNK : len;
        int n = c->tls ? pf_tls_send(c->tls, p, k, c->srv->o.write_timeout_ms)
                       : pf_sock_send(c->sock, p, k, c->srv->o.write_timeout_ms);
        if (n <= 0) {
            c->failed = true;
            return false;
        }
        p += n;
        len -= (size_t)n;
        c->bytes_out += n;
    }
    return true;
}

static bool is_loopback(const char *ip) { return pf_starts(ip, "127.") || strcmp(ip, "::1") == 0; }

bool pf_ip_is_private(const char *ip)
{
    uint8_t a[16];
    int n = pf_parse_ip(ip, a);
    if (n == 4)
        return a[0] == 127 || a[0] == 10 || (a[0] == 172 && (a[1] & 0xf0) == 16) || (a[0] == 192 && a[1] == 168) ||
               (a[0] == 169 && a[1] == 254) || (a[0] == 100 && (a[1] & 0xc0) == 64);
    return n == 16 && ((a[0] & 0xfe) == 0xfc || (a[0] == 0xfe && (a[1] & 0xc0) == 0x80) || strcmp(ip, "::1") == 0);
}

/* ---- connection list ------------------------------------------------------ */
static void conn_close(pf_conn *c)
{
    pf_server *s = c->srv;
    /* Unlink first: pf_server_stop() may shut down every listed socket, and a
     * closed descriptor could already belong to someone else. */
    pf_mutex_lock(&s->lock);
    if (c->all_prev) c->all_prev->all_next = c->all_next;
    else s->all = c->all_next;
    if (c->all_next) c->all_next->all_prev = c->all_prev;
    pf_mutex_unlock(&s->lock);
    pf_tls_session_free(c->tls);
    if (c->failed || !c->finished) {
        pf_sock_close(c->sock);
    } else {
        /* Unread input would make close() send a reset that can destroy the
         * response on its way. Finish our side and swallow a little first. */
        char junk[2048];
        pf_sock_shutdown_write(c->sock);
        for (int i = 0; i < 16; i++)
            if (pf_sock_recv(c->sock, junk, sizeof junk, i == 0 ? 50 : 10) <= 0) break;
        pf_sock_close(c->sock);
    }
    pf_buf_free(&c->in);
    pf_buf_free(&c->head);
    free(c);
    pf_mutex_lock(&s->lock);
    if (--s->count == 0) pf_cond_broadcast(&s->emptied);
    pf_mutex_unlock(&s->lock);
}

/* Hands the connection back to the poll thread. */
static void park(pf_conn *c, int64_t deadline)
{
    pf_server *s = c->srv;
    c->deadline = deadline;
    pf_mutex_lock(&s->lock);
    c->next = s->inbox;
    s->inbox = c;
    pf_mutex_unlock(&s->lock);
    pf_wakeup_signal(&s->wake);
}

/* ---- request processing --------------------------------------------------- */
static void reset_exchange(pf_conn *c)
{
    memset(&c->chunk, 0, sizeof c->chunk);
    c->body_left = 0;
    c->chunked = c->body_done = c->body_failed = c->want_continue = false;
    c->body_read = c->body_wait_ms = 0;
    c->status = 0;
    c->head.len = 0;
    c->begun = c->started = c->finished = c->no_body = c->resp_chunked = false;
    c->has_type = c->has_length = false;
    c->resp_left = 0;
    c->bytes_out = 0;
    c->site[0] = c->runtime[0] = 0;
}

/* Skips what is left of the request body so the next request lines up. */
static bool drain_body(pf_conn *c)
{
    char junk[IO_CHUNK];
    int st;
    int64_t total = 0;
    if (c->want_continue) return false; /* the client may or may not send it */
    while (!c->body_done) {
        int64_t n = pf_body_read(c, junk, sizeof junk, &st);
        if (n < 0) return false;
        total += n;
        if (total > 256 * 1024) return false; /* closing is cheaper */
    }
    return true;
}

static void run_request(pf_conn *c, pf_request *req, int parse_status)
{
    pf_server *s = c->srv;
    int64_t t0 = pf_now_us();
    c->http11 = req->minor >= 1;
    c->keep_alive = req->keep_alive && parse_status == 0;
    c->no_body = req->method == PF_HEAD && req->method_name[0] == 'H';
    c->chunked = req->chunked;
    c->body_left = req->content_length > 0 ? req->content_length : 0;
    c->body_done = !pf_request_has_body(req);
    c->want_continue = req->expect_continue && !c->body_done;
    c->requests++;
    if (pf_atomic_get(&s->stopping)) c->keep_alive = false;

    if (parse_status) {
        pf_resp_error(c, parse_status, NULL);
    } else if (req->content_length > s->o.max_body) {
        c->keep_alive = false;
        pf_resp_error(c, 413, "The request body is larger than max_body.");
    } else {
        s->o.handler(s->o.ctx, c, req);
        if (!c->started && !c->failed) pf_resp_error(c, 500, "The handler produced no response.");
        else if (!c->finished && !c->failed) pf_resp_finish(c);
    }
    pf_atomic_add(&s->requests, 1);
    pf_atomic_add(&s->bytes_out, c->bytes_out);
    if (s->o.done) s->o.done(s->o.ctx, c, req, pf_now_us() - t0);
}

static void serve(void *arg)
{
    pf_conn *c = arg;
    pf_server *s = c->srv;
    if (c->tls && !c->handshaken) {
        int rc = pf_tls_handshake(c->tls);
        if (rc == PF_IO_WOULDBLOCK) {
            park(c, c->deadline); /* the original deadline keeps running */
            return;
        }
        if (rc != 1) {
            c->failed = true;
            conn_close(c);
            return;
        }
        c->handshaken = true;
    }
    for (;;) {
        size_t end = pf_http_head_end(pf_buf_str(&c->in), c->in.len, &c->scan);
        if (end == 0 && c->in.len <= s->o.max_header) {
            char chunk[IO_CHUNK];
            /* Stray blank lines between requests are allowed (RFC 9112 2.2). */
            while (c->in.len >= 2 && c->in.data[0] == '\r' && c->in.data[1] == '\n') {
                pf_buf_consume(&c->in, 2);
                c->scan = 0;
            }
            bool fresh = c->in.len == 0;
            int n = raw_recv(c, chunk, sizeof chunk, 0);
            if (n > 0) {
                if (fresh) c->deadline = pf_now_ms() + s->o.header_timeout_ms;
                if (!pf_buf_put(&c->in, chunk, (size_t)n)) break;
                continue;
            }
            if (n != PF_IO_WOULDBLOCK || pf_atomic_get(&s->stopping)) break;
            if (fresh && c->requests > 0) c->deadline = pf_now_ms() + s->o.idle_timeout_ms;
            park(c, c->deadline);
            return;
        }
        pf_request *req = calloc(1, sizeof *req);
        if (!req) break;
        reset_exchange(c);
        int st = 431;
        if (end > 0 && end <= s->o.max_header) {
            st = pf_http_parse_request(c->in.data, end, req);
            pf_buf_consume(&c->in, end);
        } else {
            req->method_name = "-";
            req->target = req->query = (char *)(uintptr_t) "";
            req->content_length = -1;
            c->in.len = 0;
        }
        c->scan = 0;
        run_request(c, req, st);
        bool again = c->keep_alive && !c->failed && c->finished && drain_body(c);
        pf_request_free(req);
        free(req);
        if (!again) break;
        c->deadline = pf_now_ms() + s->o.idle_timeout_ms;
    }
    conn_close(c);
}

/* ---- poll thread ---------------------------------------------------------- */
static void reject(pf_server *s, pf_sock sock, bool tls)
{
    static const char msg[] = "HTTP/1.1 503 Service Unavailable\r\nRetry-After: 1\r\n"
                              "Content-Length: 0\r\nConnection: close\r\n\r\n";
    pf_atomic_add(&s->rejected, 1);
    if (!tls) pf_sock_send(sock, msg, sizeof msg - 1, 0);
    pf_sock_shutdown_write(sock);
    pf_sock_close(sock);
}

static void dispatch(pf_server *s, pf_conn *c)
{
    if (pf_pool_submit(s->pool, serve, c)) return;
    static const char msg[] = "HTTP/1.1 503 Service Unavailable\r\nRetry-After: 1\r\n"
                              "Content-Length: 0\r\nConnection: close\r\n\r\n";
    pf_atomic_add(&s->rejected, 1);
    if (!c->tls) pf_sock_send(c->sock, msg, sizeof msg - 1, 0);
    c->failed = true;
    conn_close(c);
}

static pf_conn *accept_one(pf_server *s, const listener *l)
{
    char ip[46];
    pf_sock sock = pf_sock_accept(l->sock, ip, sizeof ip, NULL);
    if (sock == PF_BAD_SOCK) return NULL;
    int same = 0;
    pf_mutex_lock(&s->lock);
    int total = s->count;
    for (pf_conn *k = s->all; k; k = k->all_next)
        if (strcmp(k->ip, ip) == 0) same++;
    pf_mutex_unlock(&s->lock);
    pf_conn *c = NULL;
    if (total < s->o.max_conns && (s->o.max_conns_per_ip <= 0 || same < s->o.max_conns_per_ip))
        c = calloc(1, sizeof *c);
    if (!c) {
        reject(s, sock, l->tls);
        return NULL;
    }
    c->srv = s;
    c->sock = sock;
    c->local_port = l->port;
    pf_copy(c->ip, sizeof c->ip, ip);
    c->loopback = is_loopback(ip);
    c->in.max = s->o.max_header + 2 * IO_CHUNK;
    c->deadline = pf_now_ms() + s->o.header_timeout_ms;
    if (l->tls && !(c->tls = pf_tls_session_new(s->o.tls, sock))) {
        pf_sock_close(sock);
        free(c);
        return NULL;
    }
    pf_mutex_lock(&s->lock);
    c->all_next = s->all;
    if (s->all) s->all->all_prev = c;
    s->all = c;
    s->count++;
    pf_mutex_unlock(&s->lock);
    return c;
}

static void poll_loop(void *arg)
{
    pf_server *s = arg;
    size_t cap = (size_t)s->o.max_conns + 1 + MAX_LISTENERS;
    pf_pollfd *fds = calloc(cap, sizeof *fds);
    pf_conn **idle = calloc((size_t)s->o.max_conns, sizeof *idle);
    size_t n = 0;
    while (fds && idle) {
        bool stopping = pf_atomic_get(&s->stopping) != 0;
        pf_mutex_lock(&s->lock);
        pf_conn *in = s->inbox;
        s->inbox = NULL;
        pf_mutex_unlock(&s->lock);
        while (in) {
            pf_conn *next = in->next;
            idle[n++] = in;
            in = next;
        }
        if (stopping) {
            for (int i = 0; i < s->nls; i++) { /* frees the ports for a replacement */
                pf_sock_close(s->ls[i].sock);
                s->ls[i].sock = PF_BAD_SOCK;
            }
            while (n > 0) {
                idle[--n]->failed = true; /* no lingering close for idle clients */
                conn_close(idle[n]);
            }
            pf_mutex_lock(&s->lock);
            bool done = s->count == 0;
            pf_mutex_unlock(&s->lock);
            if (done) break;
        }
        size_t k = 0;
        fds[k].fd = s->wake.rd;
        fds[k++].events = POLLIN;
        int listeners = stopping ? 0 : s->nls;
        for (int i = 0; i < listeners; i++) {
            fds[k].fd = s->ls[i].sock;
            fds[k++].events = POLLIN;
        }
        size_t base = k;
        int64_t now = pf_now_ms(), wait = 1000;
        for (size_t i = 0; i < n; i++) {
            fds[k].fd = idle[i]->sock;
            fds[k++].events = POLLIN;
            if (idle[i]->deadline - now < wait) wait = idle[i]->deadline - now;
        }
        for (size_t i = 0; i < k; i++) fds[i].revents = 0;
        if (pf_poll(fds, k, wait < 0 ? 0 : (int)wait) < 0) pf_sleep_ms(10);
        if (fds[0].revents) pf_wakeup_drain(&s->wake);

        now = pf_now_ms();
        size_t w = 0;
        for (size_t i = 0; i < n; i++) {
            pf_conn *c = idle[i];
            if (fds[base + i].revents) {
                dispatch(s, c);
            } else if (now >= c->deadline) {
                /* A half-sent request gets an answer, an idle client a close. */
                if (c->in.len > 0 && !c->tls) {
                    static const char msg[] = "HTTP/1.1 408 Request Timeout\r\nContent-Length: 0\r\n"
                                              "Connection: close\r\n\r\n";
                    pf_sock_send(c->sock, msg, sizeof msg - 1, 0);
                }
                c->failed = true;
                conn_close(c);
            } else {
                idle[w++] = c;
            }
        }
        n = w;
        for (int i = 0; i < listeners; i++) {
            if (!fds[1 + i].revents) continue;
            for (int burst = 0; burst < 64 && n < (size_t)s->o.max_conns; burst++) {
                pf_conn *c = accept_one(s, &s->ls[i]);
                if (!c) {
                    if (burst == 0) pf_sleep_ms(1); /* out of descriptors: do not spin */
                    break;
                }
                idle[n++] = c;
            }
        }
    }
    free(fds);
    free(idle);
}

/* ---- lifecycle ------------------------------------------------------------ */
pf_server *pf_server_create(const pf_server_opts *o)
{
    pf_server *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->o = *o;
    if (!pf_wakeup_open(&s->wake)) {
        free(s);
        return NULL;
    }
    pf_mutex_init(&s->lock);
    pf_cond_init(&s->emptied);
    return s;
}

bool pf_server_listen(pf_server *s, const char *ip, uint16_t port, bool tls, pf_neterr *err, uint16_t *actual)
{
    if (err) *err = PF_NET_OTHER;
    if (s->nls == MAX_LISTENERS || (tls && !s->o.tls)) return false;
    pf_sock ls = pf_sock_listen(ip, port, 512, err);
    if (ls == PF_BAD_SOCK) return false;
    listener *l = &s->ls[s->nls++];
    l->sock = ls;
    l->tls = tls;
    l->port = pf_sock_local_port(ls);
    if (actual) *actual = l->port;
    return true;
}

bool pf_server_start(pf_server *s)
{
    s->pool = pf_pool_create(s->o.workers, s->o.queue);
    s->running = s->pool && pf_thread_start(&s->thread, poll_loop, s);
    return s->running;
}

void pf_server_stop(pf_server *s, int grace_ms)
{
    if (!s) return;
    pf_atomic_set(&s->stopping, 1);
    if (s->running) {
        int64_t deadline = pf_now_ms() + grace_ms;
        pf_wakeup_signal(&s->wake);
        pf_mutex_lock(&s->lock);
        while (s->count > 0) {
            int64_t left = deadline - pf_now_ms();
            if (left <= 0) {
                /* Unblocks every worker still waiting for its client. */
                for (pf_conn *c = s->all; c; c = c->all_next) pf_sock_shutdown_both(c->sock);
                left = 1000;
            }
            pf_cond_wait(&s->emptied, &s->lock, (int)(left > 1000 ? 1000 : left));
        }
        pf_mutex_unlock(&s->lock);
        pf_wakeup_signal(&s->wake);
        pf_thread_join(s->thread);
    }
    pf_pool_destroy(s->pool);
    for (int i = 0; i < s->nls; i++) pf_sock_close(s->ls[i].sock);
    pf_wakeup_close(&s->wake);
    pf_cond_destroy(&s->emptied);
    pf_mutex_destroy(&s->lock);
    free(s);
}

void pf_server_get_stats(pf_server *s, pf_server_stats *st)
{
    pf_mutex_lock(&s->lock);
    st->connections = s->count;
    pf_mutex_unlock(&s->lock);
    st->requests = pf_atomic_get(&s->requests);
    st->bytes_out = pf_atomic_get(&s->bytes_out);
    st->rejected = pf_atomic_get(&s->rejected);
    st->busy = s->pool ? pf_pool_busy(s->pool) : 0;
    st->queued = s->pool ? pf_pool_queued(s->pool) : 0;
    st->workers = s->o.workers;
}

/* ---- accessors ------------------------------------------------------------ */
const char *pf_conn_ip(const pf_conn *c) { return c->ip; }
bool pf_conn_is_loopback(const pf_conn *c) { return c->loopback; }
bool pf_conn_is_tls(const pf_conn *c) { return c->tls != NULL; }
uint16_t pf_conn_local_port(const pf_conn *c) { return c->local_port; }
const char *pf_conn_site(const pf_conn *c) { return c->site; }
const char *pf_conn_runtime(const pf_conn *c) { return c->runtime; }
int pf_conn_status(const pf_conn *c) { return c->status; }
int64_t pf_conn_bytes_out(const pf_conn *c) { return c->bytes_out; }
int64_t pf_conn_bytes_in(const pf_conn *c) { return c->bytes_in; }
const char *pf_conn_response_head(const pf_conn *c) { return c->head.data ? c->head.data : ""; }

void pf_conn_tag(pf_conn *c, const char *site, const char *runtime)
{
    pf_copy(c->site, sizeof c->site, site);
    pf_copy(c->runtime, sizeof c->runtime, runtime);
}

/* ---- request body --------------------------------------------------------- */
bool pf_request_has_body(const pf_request *req) { return req->chunked || req->content_length > 0; }

int64_t pf_body_read(pf_conn *c, void *buf, size_t len, int *status)
{
    const pf_server_opts *o = &c->srv->o;
    *status = 0;
    if (c->body_failed) return -1;
    if (c->body_done || len == 0) return 0;
    if (c->want_continue) {
        static const char go[] = "HTTP/1.1 100 Continue\r\n\r\n";
        c->want_continue = false;
        if (!c->started && !raw_send(c, go, sizeof go - 1)) return -1;
    }
    for (;;) {
        if (c->in.len == 0) {
            char chunk[IO_CHUNK];
            /* A trickle of bytes would otherwise hold a worker for hours. Only
             * time spent waiting for the client counts, not the handler's. */
            int64_t t = pf_now_ms(), spent = c->body_wait_ms;
            bool crawling = o->min_body_rate > 0 && spent > 10000 && c->body_read / (spent / 1000) < o->min_body_rate;
            int n = crawling ? PF_IO_TIMEOUT : raw_recv(c, chunk, sizeof chunk, o->body_timeout_ms);
            c->body_wait_ms += pf_now_ms() - t;
            if (n <= 0) {
                *status = n == PF_IO_TIMEOUT ? 408 : 0;
                goto fail;
            }
            if (!pf_buf_put(&c->in, chunk, (size_t)n)) goto fail;
        }
        if (!c->chunked) {
            size_t n = c->in.len < len ? c->in.len : len;
            if ((int64_t)n > c->body_left) n = (size_t)c->body_left;
            memcpy(buf, c->in.data, n);
            pf_buf_consume(&c->in, n);
            c->body_left -= (int64_t)n;
            c->body_read += (int64_t)n;
            if (c->body_left == 0) c->body_done = true;
            return (int64_t)n;
        }
        size_t used, made;
        pf_chunk_result r = pf_chunked_feed(&c->chunk, c->in.data, c->in.len, &used, buf, len, &made);
        pf_buf_consume(&c->in, used);
        c->body_read += (int64_t)made;
        if (r == PF_CHUNK_BAD) {
            *status = 400;
            goto fail;
        }
        if (c->body_read > o->max_body) {
            *status = 413;
            goto fail;
        }
        if (r == PF_CHUNK_DONE) c->body_done = true;
        if (made > 0 || c->body_done) return (int64_t)made;
    }
fail:
    c->body_failed = true;
    c->keep_alive = false;
    return -1;
}

bool pf_body_read_all(pf_conn *c, pf_buf *out, size_t max, int *status)
{
    char chunk[IO_CHUNK];
    for (;;) {
        int64_t n = pf_body_read(c, chunk, sizeof chunk, status);
        if (n < 0) return false;
        if (n == 0) return pf_buf_reserve(out, 0);
        if (out->len + (size_t)n > max || !pf_buf_put(out, chunk, (size_t)n)) {
            c->body_failed = true;
            c->keep_alive = false;
            *status = 413;
            return false;
        }
    }
}

/* ---- response ------------------------------------------------------------- */
void pf_resp_begin(pf_conn *c, int status)
{
    char date[32];
    c->status = status;
    c->begun = true;
    c->has_type = c->has_length = false;
    c->head.len = 0;
    pf_http_date(pf_unix_ms() / 1000, date);
    pf_buf_printf(&c->head, "HTTP/1.1 %d %s\r\nServer: PortForge\r\nDate: %s\r\n", status, pf_http_reason(status), date);
}

bool pf_resp_header(pf_conn *c, const char *name, const char *value)
{
    if (!pf_http_token(name) || !pf_http_value_ok(value)) return false;
    /* Framing belongs to the server alone. */
    if (pf_ieq(name, "Content-Length") || pf_http_hop_by_hop(name)) return false;
    if (pf_ieq(name, "Date") || pf_ieq(name, "Server")) return true;
    if (pf_ieq(name, "Content-Type")) c->has_type = true;
    return pf_buf_printf(&c->head, "%s: %s\r\n", name, value);
}

bool pf_resp_headerf(pf_conn *c, const char *name, const char *fmt, ...)
{
    char v[2048];
    va_list ap;
    va_start(ap, fmt);
    bool ok = pf_vfmt(v, sizeof v, fmt, ap);
    va_end(ap);
    return ok && pf_resp_header(c, name, v);
}

bool pf_resp_start(pf_conn *c, int64_t length)
{
    if (c->started) return false;
    if (!c->begun) pf_resp_begin(c, 200);
    bool bodiless = c->status == 204 || c->status == 304 || c->status < 200;
    if (bodiless) {
        c->no_body = true;
        length = 0;
    } else if (length >= 0) {
        pf_buf_printf(&c->head, "Content-Length: %lld\r\n", (long long)length);
    } else if (c->no_body) {
        length = 0; /* HEAD: the real length is unknown */
    } else {
        /* An HTTP/1.0 client cannot parse chunks; it reads until close. */
        c->resp_chunked = c->http11;
        if (c->resp_chunked) pf_buf_puts(&c->head, "Transfer-Encoding: chunked\r\n");
        else c->keep_alive = false;
    }
    c->resp_left = length;
    if (pf_atomic_get(&c->srv->stopping)) c->keep_alive = false;
    pf_buf_puts(&c->head, c->keep_alive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n");
    c->started = true;
    if (c->head.failed) {
        c->failed = true;
        return false;
    }
    return raw_send(c, c->head.data, c->head.len);
}

bool pf_resp_write(pf_conn *c, const void *data, size_t len)
{
    if (!c->started && !pf_resp_start(c, -1)) return false;
    if (c->failed || c->finished) return false;
    if (len == 0 || c->no_body) return true;
    if (c->resp_left >= 0) {
        /* More data than announced would be read as the next response. */
        if ((int64_t)len > c->resp_left) {
            c->failed = true;
            return false;
        }
        c->resp_left -= (int64_t)len;
        return raw_send(c, data, len);
    }
    if (!c->resp_chunked) return raw_send(c, data, len);
    char size[24];
    pf_fmt(size, sizeof size, "%zx\r\n", len);
    return raw_send(c, size, strlen(size)) && raw_send(c, data, len) && raw_send(c, "\r\n", 2);
}

bool pf_resp_finish(pf_conn *c)
{
    if (!c->started && !pf_resp_start(c, 0)) return false;
    if (c->finished) return !c->failed;
    c->finished = true;
    if (c->failed) return false;
    if (!c->no_body && c->resp_left > 0) {
        c->failed = true; /* promised more than was sent */
        return false;
    }
    return !c->resp_chunked || raw_send(c, "0\r\n\r\n", 5);
}

bool pf_resp_started(const pf_conn *c) { return c->started; }
void pf_resp_abort(pf_conn *c) { c->failed = true; }

bool pf_resp_send(pf_conn *c, int status, const char *type, const void *body, size_t len)
{
    pf_resp_begin(c, status);
    if (type) pf_resp_header(c, "Content-Type", type);
    return pf_resp_start(c, (int64_t)len) && pf_resp_write(c, body, len) && pf_resp_finish(c);
}

bool pf_resp_error(pf_conn *c, int status, const char *detail)
{
    pf_buf b = {0};
    if (c->started) {
        pf_resp_abort(c);
        return false;
    }
    const char *reason = pf_http_reason(status);
    pf_buf_printf(&b,
                  "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
                  "<meta name=\"viewport\" content=\"width=device-width\"><title>%d %s</title><style>"
                  ":root{color-scheme:light dark}body{font:16px/1.5 system-ui,sans-serif;max-width:40rem;"
                  "margin:15vh auto;padding:0 1.5rem}h1{font-size:1.5rem}p{opacity:.75}</style></head>"
                  "<body><h1>%d %s</h1>",
                  status, reason, status, reason);
    if (detail && c->loopback) {
        pf_buf_puts(&b, "<p>");
        pf_html_escape(&b, detail);
        pf_buf_puts(&b, "</p>");
    }
    pf_buf_puts(&b, "</body></html>\n");
    pf_resp_begin(c, status);
    pf_resp_header(c, "Content-Type", "text/html; charset=utf-8");
    pf_resp_header(c, "Cache-Control", "no-store");
    pf_resp_header(c, "X-Content-Type-Options", "nosniff");
    bool ok = pf_resp_start(c, (int64_t)b.len) && pf_resp_write(c, b.data, b.len) && pf_resp_finish(c);
    pf_buf_free(&b);
    return ok;
}

bool pf_resp_redirect(pf_conn *c, int status, const char *location)
{
    pf_resp_begin(c, status);
    if (!pf_resp_header(c, "Location", location)) return pf_resp_error(c, 400, NULL);
    return pf_resp_start(c, 0) && pf_resp_finish(c);
}
