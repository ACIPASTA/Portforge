/* Streaming HTTP/1.1 reverse proxy and a tiny HTTP client for health checks. */
#ifndef PF_PROXY_H
#define PF_PROXY_H

#include "core/server.h"

typedef struct pf_upstream {
    char host[256];
    uint16_t port;
    char base[256]; /* path prefix, "" for none */
} pf_upstream;

/* "http://host[:port][/base]" */
bool pf_upstream_parse(const char *url, pf_upstream *out);
void pf_proxy_handle(pf_conn *c, const pf_request *req, const pf_upstream *up, int timeout_ms);
/* Status code of a small request, 0 when there was no valid answer. */
int pf_http_probe(const char *method, const char *host, uint16_t port, const char *path, int timeout_ms);

#endif
