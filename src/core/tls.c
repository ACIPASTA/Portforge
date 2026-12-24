#include "core/tls.h"

#include <stdlib.h>
#include <string.h>

#ifndef PF_HAVE_TLS

bool pf_tls_available(void) { return false; }
bool pf_tls_global_init(void) { return true; }
void pf_tls_global_free(void) {}
pf_tls *pf_tls_create(char *err, size_t err_len)
{
    pf_fmt(err, err_len, "this build has no HTTPS support (PF_ENABLE_TLS=OFF)");
    return NULL;
}
void pf_tls_free(pf_tls *t) { (void)t; }
bool pf_tls_add_cert(pf_tls *t, const char *c, const char *k, const char *n, char *err, size_t err_len)
{
    (void)t, (void)c, (void)k, (void)n, (void)err, (void)err_len;
    return false;
}
bool pf_tls_local_cert(const char *dir, const char *names, char *c, char *k, size_t cap, char *err, size_t err_len)
{
    (void)dir, (void)names, (void)c, (void)k, (void)cap, (void)err, (void)err_len;
    return false;
}
pf_tls_session *pf_tls_session_new(pf_tls *t, pf_sock s)
{
    (void)t, (void)s;
    return NULL;
}
int pf_tls_handshake(pf_tls_session *s) { (void)s; return PF_IO_ERROR; }
int pf_tls_recv(pf_tls_session *s, void *b, size_t n, int t) { (void)s, (void)b, (void)n, (void)t; return PF_IO_ERROR; }
int pf_tls_send(pf_tls_session *s, const void *b, size_t n, int t) { (void)s, (void)b, (void)n, (void)t; return PF_IO_ERROR; }
void pf_tls_session_free(pf_tls_session *s) { (void)s; }

#else

#include <mbedtls/error.h>
#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include <mbedtls/ssl_ticket.h>
#include <mbedtls/threading.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#define MAX_NAMES 128

typedef struct cert {
    mbedtls_x509_crt crt;
    mbedtls_pk_context key;
    char *names;
    struct cert *next;
} cert;

struct pf_tls {
    mbedtls_ssl_config conf;
    mbedtls_ssl_ticket_context tickets;
    cert *certs;
};

struct pf_tls_session {
    mbedtls_ssl_context ssl;
    pf_sock sock;
};

bool pf_tls_available(void) { return true; }

#ifdef MBEDTLS_THREADING_ALT
static int mx_init(mbedtls_platform_mutex_t *m) { InitializeSRWLock(m); return 0; }
static void mx_free(mbedtls_platform_mutex_t *m) { (void)m; }
static int mx_lock(mbedtls_platform_mutex_t *m) { AcquireSRWLockExclusive(m); return 0; }
static int mx_unlock(mbedtls_platform_mutex_t *m) { ReleaseSRWLockExclusive(m); return 0; }
static int cv_init(mbedtls_platform_condition_variable_t *c) { InitializeConditionVariable(c); return 0; }
static void cv_free(mbedtls_platform_condition_variable_t *c) { (void)c; }
static int cv_signal(mbedtls_platform_condition_variable_t *c) { WakeConditionVariable(c); return 0; }
static int cv_broadcast(mbedtls_platform_condition_variable_t *c) { WakeAllConditionVariable(c); return 0; }
static int cv_wait(mbedtls_platform_condition_variable_t *c, mbedtls_platform_mutex_t *m)
{
    return SleepConditionVariableSRW(c, m, INFINITE, 0) ? 0 : -1;
}
#endif

bool pf_tls_global_init(void)
{
#ifdef MBEDTLS_THREADING_ALT
    mbedtls_threading_set_alt(mx_init, mx_free, mx_lock, mx_unlock, cv_init, cv_free, cv_signal, cv_broadcast, cv_wait);
#endif
    return psa_crypto_init() == PSA_SUCCESS;
}

void pf_tls_global_free(void)
{
    mbedtls_psa_crypto_free();
#ifdef MBEDTLS_THREADING_ALT
    mbedtls_threading_free_alt();
#endif
}

static void explain(char *err, size_t err_len, const char *what, int rc)
{
    char msg[160] = "";
    mbedtls_strerror(rc, msg, sizeof msg);
    pf_fmt(err, err_len, "%s: %s (-0x%04x)", what, msg, (unsigned)-rc);
}

typedef struct match {
    const char *host;
    bool hit;
} match;

static void match_name(void *ctx, const char *item)
{
    match *m = ctx;
    if (pf_ieq(item, m->host)) {
        m->hit = true;
    } else if (item[0] == '*' && item[1] == '.') {
        const char *dot = strchr(m->host, '.');
        if (dot && pf_ieq(dot, item + 1)) m->hit = true;
    }
}

static int on_sni(void *ctx, mbedtls_ssl_context *ssl, const unsigned char *name, size_t len)
{
    pf_tls *t = ctx;
    char host[256];
    if (!pf_copy_n(host, sizeof host, (const char *)name, len)) return 0;
    for (cert *c = t->certs; c; c = c->next) {
        match m = {host, false};
        pf_each_item(c->names, match_name, &m);
        if (m.hit) return mbedtls_ssl_set_hs_own_cert(ssl, &c->crt, &c->key);
    }
    return 0; /* fall back to the first certificate */
}

pf_tls *pf_tls_create(char *err, size_t err_len)
{
    static const char *const alpn[] = {"http/1.1", NULL};
    pf_tls *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    mbedtls_ssl_config_init(&t->conf);
    mbedtls_ssl_ticket_init(&t->tickets);
    int rc = mbedtls_ssl_config_defaults(&t->conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM,
                                         MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc == 0) rc = mbedtls_ssl_conf_alpn_protocols(&t->conf, alpn);
    if (rc == 0)
        rc = mbedtls_ssl_ticket_setup(&t->tickets, PSA_ALG_GCM, PSA_KEY_TYPE_AES, 256, 86400);
    if (rc != 0) {
        explain(err, err_len, "TLS setup failed", rc);
        pf_tls_free(t);
        return NULL;
    }
    mbedtls_ssl_conf_authmode(&t->conf, MBEDTLS_SSL_VERIFY_NONE); /* no client certificates */
    mbedtls_ssl_conf_session_tickets_cb(&t->conf, mbedtls_ssl_ticket_write, mbedtls_ssl_ticket_parse, &t->tickets);
    mbedtls_ssl_conf_sni(&t->conf, on_sni, t);
    return t;
}

static void cert_free(cert *c)
{
    mbedtls_x509_crt_free(&c->crt);
    mbedtls_pk_free(&c->key);
    free(c->names);
    free(c);
}

void pf_tls_free(pf_tls *t)
{
    if (!t) return;
    while (t->certs) {
        cert *next = t->certs->next;
        cert_free(t->certs);
        t->certs = next;
    }
    mbedtls_ssl_config_free(&t->conf);
    mbedtls_ssl_ticket_free(&t->tickets);
    free(t);
}

bool pf_tls_add_cert(pf_tls *t, const char *cert_file, const char *key_file, const char *names, char *err,
                     size_t err_len)
{
    pf_buf crt = {0}, key = {0};
    char what[PF_PATH_MAX + 64];
    cert *c = calloc(1, sizeof *c);
    int rc = 0;
    if (!c) return false;
    mbedtls_x509_crt_init(&c->crt);
    mbedtls_pk_init(&c->key);
    c->names = pf_strdup(names);
    bool ok = c->names != NULL;
    if (ok && !pf_read_file(cert_file, 1 << 20, &crt)) {
        pf_fmt(err, err_len, "cannot read certificate %s", cert_file);
        ok = false;
    }
    if (ok && !pf_read_file(key_file, 1 << 20, &key)) {
        pf_fmt(err, err_len, "cannot read private key %s", key_file);
        ok = false;
    }
    /* PEM parsing wants the terminating NUL counted. */
    if (ok && (rc = mbedtls_x509_crt_parse(&c->crt, (const unsigned char *)crt.data, crt.len + 1)) != 0) {
        pf_fmt(what, sizeof what, "invalid certificate %s", cert_file);
        if (rc > 0) rc = MBEDTLS_ERR_X509_INVALID_FORMAT;
    }
    if (ok && rc == 0 &&
        (rc = mbedtls_pk_parse_key(&c->key, (const unsigned char *)key.data, key.len + 1, NULL, 0)) != 0)
        pf_fmt(what, sizeof what, "invalid private key %s", key_file);
    if (ok && rc == 0 && (rc = mbedtls_pk_check_pair(&c->crt.pk, &c->key)) != 0)
        pf_fmt(what, sizeof what, "%s does not belong to %s", key_file, cert_file);
    if (ok && rc == 0 && (rc = mbedtls_ssl_conf_own_cert(&t->conf, &c->crt, &c->key)) != 0)
        pf_fmt(what, sizeof what, "cannot use certificate %s", cert_file);
    if (key.data) memset(key.data, 0, key.len);
    pf_buf_free(&key);
    pf_buf_free(&crt);
    if (ok && rc != 0) {
        explain(err, err_len, what, rc);
        ok = false;
    }
    if (!ok) {
        cert_free(c);
        return false;
    }
    cert **tail = &t->certs;
    while (*tail) tail = &(*tail)->next;
    *tail = c;
    return true;
}

/* ---- self-signed certificates -------------------------------------------- */
typedef struct sans {
    mbedtls_x509_san_list items[MAX_NAMES];
    char text[MAX_NAMES][256];
    unsigned char ip[MAX_NAMES][16];
    int n;
} sans;

static void add_san(void *ctx, const char *item)
{
    sans *s = ctx;
    if (s->n == MAX_NAMES || !pf_copy(s->text[s->n], sizeof s->text[0], item)) return;
    mbedtls_x509_san_list *e = &s->items[s->n];
    int ip_len = pf_parse_ip(item, s->ip[s->n]);
    if (ip_len > 0) {
        e->node.type = MBEDTLS_X509_SAN_IP_ADDRESS;
        e->node.san.unstructured_name.p = s->ip[s->n];
        e->node.san.unstructured_name.len = (size_t)ip_len;
    } else {
        e->node.type = MBEDTLS_X509_SAN_DNS_NAME;
        e->node.san.unstructured_name.p = (unsigned char *)s->text[s->n];
        e->node.san.unstructured_name.len = strlen(item);
    }
    if (s->n > 0) s->items[s->n - 1].next = e;
    s->n++;
}

static void cert_time(int64_t unix_s, char out[16])
{
    char st[24];
    pf_stamp(unix_s * 1000, st); /* YYYYMMDD-HHMMSS-mmm */
    memcpy(out, st, 8);
    memcpy(out + 8, st + 9, 6);
    out[14] = 0;
}

static bool still_good(const char *cert_file, const char *key_file)
{
    pf_buf b = {0};
    mbedtls_x509_crt crt;
    mbedtls_x509_time soon;
    if (!pf_exists(key_file) || !pf_read_file(cert_file, 1 << 20, &b)) return false;
    mbedtls_x509_crt_init(&crt);
    bool ok = mbedtls_x509_crt_parse(&crt, (const unsigned char *)b.data, b.len + 1) == 0 &&
              mbedtls_x509_time_gmtime((mbedtls_time_t)(pf_unix_ms() / 1000 + 30 * 86400), &soon) == 0 &&
              mbedtls_x509_time_cmp(&crt.valid_to, &soon) > 0;
    mbedtls_x509_crt_free(&crt);
    pf_buf_free(&b);
    return ok;
}

static int write_pair(const sans *s, const char *cert_file, const char *key_file)
{
    static const unsigned char server_auth[] = {0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x01};
    unsigned char pem[8192], serial[16];
    char from[16], to[16], subject[] = "CN=PortForge local development,O=PortForge";
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    mbedtls_svc_key_id_t id = MBEDTLS_SVC_KEY_ID_INIT;
    mbedtls_pk_context pk;
    mbedtls_x509write_cert w;
    mbedtls_asn1_sequence eku;
    int64_t now = pf_unix_ms() / 1000;
    int rc;

    memset(&eku, 0, sizeof eku);
    eku.buf.tag = 0x06; /* OBJECT IDENTIFIER */
    eku.buf.p = (unsigned char *)(uintptr_t)server_auth;
    eku.buf.len = sizeof server_auth;
    cert_time(now - 86400, from);
    cert_time(now + 397LL * 86400, to); /* longer ones are refused by browsers */
    if (!pf_random_bytes(serial, sizeof serial)) return PSA_ERROR_INSUFFICIENT_ENTROPY;
    serial[0] = (unsigned char)((serial[0] & 0x7f) | 0x40);

    mbedtls_pk_init(&pk);
    mbedtls_x509write_crt_init(&w);
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_EXPORT);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    rc = psa_generate_key(&attr, &id);
    if (rc == 0) rc = mbedtls_pk_copy_from_psa(id, &pk);
    if (rc == 0) rc = mbedtls_pk_write_key_pem(&pk, pem, sizeof pem);
    if (rc == 0 && !pf_write_file(key_file, pem, strlen((char *)pem), true)) rc = MBEDTLS_ERR_X509_FILE_IO_ERROR;
    memset(pem, 0, sizeof pem);
    mbedtls_x509write_crt_set_version(&w, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&w, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&w, &pk);
    mbedtls_x509write_crt_set_issuer_key(&w, &pk);
    if (rc == 0) rc = mbedtls_x509write_crt_set_subject_name(&w, subject);
    if (rc == 0) rc = mbedtls_x509write_crt_set_issuer_name(&w, subject);
    if (rc == 0) rc = mbedtls_x509write_crt_set_serial_raw(&w, serial, sizeof serial);
    if (rc == 0) rc = mbedtls_x509write_crt_set_validity(&w, from, to);
    /* Not a CA: if this key ever leaks it cannot vouch for other sites. */
    if (rc == 0) rc = mbedtls_x509write_crt_set_basic_constraints(&w, 0, -1);
    if (rc == 0) rc = mbedtls_x509write_crt_set_key_usage(&w, MBEDTLS_X509_KU_DIGITAL_SIGNATURE);
    if (rc == 0) rc = mbedtls_x509write_crt_set_ext_key_usage(&w, &eku);
    if (rc == 0) rc = mbedtls_x509write_crt_set_subject_alternative_name(&w, &s->items[0]);
    if (rc == 0) rc = mbedtls_x509write_crt_pem(&w, pem, sizeof pem);
    if (rc == 0 && !pf_write_file(cert_file, pem, strlen((char *)pem), false)) rc = MBEDTLS_ERR_X509_FILE_IO_ERROR;
    mbedtls_x509write_crt_free(&w);
    mbedtls_pk_free(&pk);
    psa_destroy_key(id);
    return rc;
}

bool pf_tls_local_cert(const char *dir, const char *names, char *cert_file, char *key_file, size_t cap,
                       char *err, size_t err_len)
{
    pf_sha256 h;
    uint8_t digest[32];
    char tag[17];
    /* The name set is part of the file name, so adding a domain leads to a
     * new certificate and removing it again finds the old one. */
    pf_sha256_init(&h);
    pf_sha256_update(&h, names, strlen(names));
    pf_sha256_final(&h, digest);
    pf_hex(digest, 8, tag);
    if (!pf_mkdirs(dir) || !pf_fmt(cert_file, cap, "%s/local-%s.crt", dir, tag) ||
        !pf_fmt(key_file, cap, "%s/local-%s.key", dir, tag)) {
        pf_fmt(err, err_len, "cannot use certificate folder %s", dir);
        return false;
    }
    if (still_good(cert_file, key_file)) return true;
    sans *s = calloc(1, sizeof *s);
    if (!s) return false;
    pf_each_item(names, add_san, s);
    int rc = s->n > 0 ? write_pair(s, cert_file, key_file) : MBEDTLS_ERR_X509_BAD_INPUT_DATA;
    free(s);
    if (rc != 0) explain(err, err_len, "cannot create local certificate", rc);
    return rc == 0;
}

/* ---- connections ---------------------------------------------------------- */
static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    int n = pf_sock_send(((pf_tls_session *)ctx)->sock, buf, len, 0);
    return n == PF_IO_WOULDBLOCK ? MBEDTLS_ERR_SSL_WANT_WRITE : n < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : n;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    int n = pf_sock_recv(((pf_tls_session *)ctx)->sock, buf, len, 0);
    return n == PF_IO_WOULDBLOCK ? MBEDTLS_ERR_SSL_WANT_READ : n < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : n;
}

pf_tls_session *pf_tls_session_new(pf_tls *t, pf_sock sock)
{
    pf_tls_session *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->sock = sock;
    mbedtls_ssl_init(&s->ssl);
    if (mbedtls_ssl_setup(&s->ssl, &t->conf) != 0) {
        mbedtls_ssl_free(&s->ssl);
        free(s);
        return NULL;
    }
    mbedtls_ssl_set_bio(&s->ssl, s, bio_send, bio_recv, NULL);
    return s;
}

int pf_tls_handshake(pf_tls_session *s)
{
    for (;;) {
        int rc = mbedtls_ssl_handshake(&s->ssl);
        if (rc == 0) return 1;
        if (rc == MBEDTLS_ERR_SSL_WANT_READ) return PF_IO_WOULDBLOCK;
        if (rc == MBEDTLS_ERR_SSL_WANT_WRITE && pf_sock_wait(s->sock, true, 2000)) continue;
        return PF_IO_ERROR;
    }
}

int pf_tls_recv(pf_tls_session *s, void *buf, size_t len, int timeout_ms)
{
    for (;;) {
        int n = mbedtls_ssl_read(&s->ssl, buf, len);
        if (n >= 0) return n;
        if (n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || n == MBEDTLS_ERR_SSL_CONN_EOF) return 0;
        if (n != MBEDTLS_ERR_SSL_WANT_READ && n != MBEDTLS_ERR_SSL_WANT_WRITE) return PF_IO_ERROR;
        if (timeout_ms == 0) return PF_IO_WOULDBLOCK;
        if (!pf_sock_wait(s->sock, n == MBEDTLS_ERR_SSL_WANT_WRITE, timeout_ms)) return PF_IO_TIMEOUT;
    }
}

int pf_tls_send(pf_tls_session *s, const void *buf, size_t len, int timeout_ms)
{
    for (;;) {
        int n = mbedtls_ssl_write(&s->ssl, buf, len);
        if (n >= 0) return n;
        if (n != MBEDTLS_ERR_SSL_WANT_READ && n != MBEDTLS_ERR_SSL_WANT_WRITE) return PF_IO_ERROR;
        if (!pf_sock_wait(s->sock, n == MBEDTLS_ERR_SSL_WANT_WRITE, timeout_ms)) return PF_IO_TIMEOUT;
    }
}

void pf_tls_session_free(pf_tls_session *s)
{
    if (!s) return;
    mbedtls_ssl_close_notify(&s->ssl); /* best effort, never blocks */
    mbedtls_ssl_free(&s->ssl);
    free(s);
}

#endif
