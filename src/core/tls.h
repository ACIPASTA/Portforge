/* HTTPS on top of MbedTLS. Built without TLS support, every function fails
 * with a clear message and pf_tls_available() is false. */
#ifndef PF_TLS_H
#define PF_TLS_H

#include "core/util.h"

typedef struct pf_tls pf_tls;                 /* certificates + settings, immutable once in use */
typedef struct pf_tls_session pf_tls_session; /* one connection */

bool pf_tls_available(void);
/* Call once before other threads start, and once after they have ended. */
bool pf_tls_global_init(void);
void pf_tls_global_free(void);

pf_tls *pf_tls_create(char *err, size_t err_len);
void pf_tls_free(pf_tls *t);
/* names is a comma-separated list of the host names served with this pair. The
 * first pair added is also the fallback when no name matches. */
bool pf_tls_add_cert(pf_tls *t, const char *cert_file, const char *key_file, const char *names, char *err,
                     size_t err_len);

/* Returns a certificate for exactly these names, creating it in dir when there
 * is none yet or it is about to expire. The key file is owner-only. */
bool pf_tls_local_cert(const char *dir, const char *names, char *cert_file, char *key_file, size_t cap,
                       char *err, size_t err_len);

pf_tls_session *pf_tls_session_new(pf_tls *t, pf_sock s);
/* 1 when done, PF_IO_WOULDBLOCK when more input is needed, PF_IO_ERROR. */
int pf_tls_handshake(pf_tls_session *s);
int pf_tls_recv(pf_tls_session *s, void *buf, size_t len, int timeout_ms);
int pf_tls_send(pf_tls_session *s, const void *buf, size_t len, int timeout_ms);
void pf_tls_session_free(pf_tls_session *s);

#endif
