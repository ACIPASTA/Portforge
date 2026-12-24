/* A deliberately simple HTTP client that can also send broken requests. */
#ifndef PF_TEST_WEB_H
#define PF_TEST_WEB_H

#include "test.h"

typedef struct web {
    pf_sock s;
    void *tls;
    pf_buf in;
} web;

typedef struct reply {
    int status;    /* 0: no valid answer */
    pf_buf head, body;
    bool complete; /* the body ended the way its framing promised */
} reply;

bool web_open(web *w, uint16_t port);
/* Verifies the certificate against ca_file and the host name. */
bool web_open_tls(web *w, uint16_t port, const char *host, const char *ca_file);
void web_close(web *w);
bool web_send(web *w, const void *data, size_t len);
bool web_puts(web *w, const char *text);
/* Reads one response; what follows stays for the next call. */
bool web_read(web *w, reply *r, bool head_only, int timeout_ms);
/* True when the other side ends the connection within the time. */
bool web_ended(web *w, int timeout_ms);

/* One request on its own connection. headers: complete lines or NULL. */
int web_call(uint16_t port, const char *host, const char *method, const char *path, const char *headers,
             const void *body, size_t len, reply *r);
int web_get(uint16_t port, const char *host, const char *path, reply *r);
/* Value of a response header, "" when missing. Main thread only. */
const char *reply_header(const reply *r, const char *name);
void reply_free(reply *r);

#endif
