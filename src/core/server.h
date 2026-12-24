/* Multi-threaded HTTP/1.1 server.
 *
 * One poll thread owns every connection that is waiting for input. Workers
 * only ever get connections with something to do and give them back when they
 * run dry, so idle keep-alive clients and slow header senders cannot occupy
 * the thread pool. */
#ifndef PF_SERVER_H
#define PF_SERVER_H

#include "core/http.h"
#include "core/tls.h"

typedef struct pf_server pf_server;
typedef struct pf_conn pf_conn;

typedef void (*pf_handler)(void *ctx, pf_conn *c, pf_request *req);
/* Runs after every request, e.g. for the traffic inspector. */
typedef void (*pf_done_hook)(void *ctx, pf_conn *c, const pf_request *req, int64_t latency_us);

typedef struct pf_server_opts {
    int workers, queue;
    int max_conns, max_conns_per_ip;
    int header_timeout_ms; /* whole request head, not per read */
    int body_timeout_ms;   /* longest pause while a body arrives */
    int idle_timeout_ms;   /* between requests */
    int write_timeout_ms;  /* longest pause while the client takes no data */
    int min_body_rate;     /* bytes per second after a grace period; 0 disables */
    size_t max_header;
    int64_t max_body;
    pf_handler handler;
    pf_done_hook done;
    void *ctx;
    pf_tls *tls; /* used by TLS listeners; owned by the caller */
} pf_server_opts;

void pf_server_defaults(pf_server_opts *o);
pf_server *pf_server_create(const pf_server_opts *o);
/* port 0 picks a free one. *actual may be NULL. Call before pf_server_start. */
bool pf_server_listen(pf_server *s, const char *ip, uint16_t port, bool tls, pf_neterr *err, uint16_t *actual);
bool pf_server_start(pf_server *s);
/* Stops accepting, lets running requests finish for up to grace_ms, frees s. */
void pf_server_stop(pf_server *s, int grace_ms);

typedef struct pf_server_stats {
    int64_t connections, requests, bytes_out, rejected;
    int busy, workers, queued;
} pf_server_stats;
void pf_server_get_stats(pf_server *s, pf_server_stats *st);

/* ---- for handlers -------------------------------------------------------- */
const char *pf_conn_ip(const pf_conn *c);
bool pf_conn_is_loopback(const pf_conn *c);
/* Loopback, private, link-local and carrier-grade NAT (VPN) addresses. */
bool pf_ip_is_private(const char *ip);
bool pf_conn_is_tls(const pf_conn *c);
uint16_t pf_conn_local_port(const pf_conn *c);
/* Labels shown in the traffic inspector. */
void pf_conn_tag(pf_conn *c, const char *site, const char *runtime);
const char *pf_conn_site(const pf_conn *c);
const char *pf_conn_runtime(const pf_conn *c);
int pf_conn_status(const pf_conn *c);
int64_t pf_conn_bytes_out(const pf_conn *c);
int64_t pf_conn_bytes_in(const pf_conn *c);
const char *pf_conn_response_head(const pf_conn *c);

/* Request body: > 0 bytes, 0 at the end, < 0 on error (then *status holds the
 * HTTP status that fits, 0 when the client is gone). */
int64_t pf_body_read(pf_conn *c, void *buf, size_t len, int *status);
/* Reads the whole body into memory; the ceiling applies on top of max_body. */
bool pf_body_read_all(pf_conn *c, pf_buf *out, size_t max, int *status);
bool pf_request_has_body(const pf_request *req);

void pf_resp_begin(pf_conn *c, int status);
/* Values with line breaks are refused, so header injection is impossible. */
bool pf_resp_header(pf_conn *c, const char *name, const char *value);
bool pf_resp_headerf(pf_conn *c, const char *name, const char *fmt, ...) PF_PRINTF(3, 4);
/* length -1: unknown, sent chunked (or until close for HTTP/1.0). */
bool pf_resp_start(pf_conn *c, int64_t length);
bool pf_resp_write(pf_conn *c, const void *data, size_t len);
bool pf_resp_finish(pf_conn *c);
bool pf_resp_started(const pf_conn *c);
/* After an upstream died halfway: closes without a proper end so the client
 * can tell that the body is incomplete. */
void pf_resp_abort(pf_conn *c);
/* Complete response in one call. */
bool pf_resp_send(pf_conn *c, int status, const char *type, const void *body, size_t len);
/* Small HTML error page. detail is only shown to clients on this machine. */
bool pf_resp_error(pf_conn *c, int status, const char *detail);
bool pf_resp_redirect(pf_conn *c, int status, const char *location);

#endif
