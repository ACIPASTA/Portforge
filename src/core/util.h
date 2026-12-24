/* Bounded strings, growable buffers, encoding, hashing and atomic file writes. */
#ifndef PF_UTIL_H
#define PF_UTIL_H

#include "pal/pal.h"

#include <stdarg.h>

#define PF_COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* ---- strings: never overflow, always terminate, report truncation ------ */
bool pf_copy(char *dst, size_t cap, const char *src);
bool pf_copy_n(char *dst, size_t cap, const char *src, size_t n);
bool pf_append(char *dst, size_t cap, const char *src);
bool pf_fmt(char *dst, size_t cap, const char *fmt, ...) PF_PRINTF(3, 4);
bool pf_vfmt(char *dst, size_t cap, const char *fmt, va_list ap) PF_PRINTF(3, 0);
char *pf_strdup(const char *s);
char *pf_strndup(const char *s, size_t n);
bool pf_ieq(const char *a, const char *b);
bool pf_ieq_n(const char *a, const char *b, size_t n);
bool pf_starts(const char *s, const char *prefix);
bool pf_ends_i(const char *s, const char *suffix);
const char *pf_ifind(const char *hay, const char *needle);
void pf_lower(char *s);
char *pf_trim(char *s); /* in place; returns the first non-blank character */
/* Whole string must be a decimal number inside [min, max]. */
bool pf_parse_i64(const char *s, int64_t min, int64_t max, int64_t *out);
bool pf_parse_bool(const char *s, bool *out);
/* Splits on commas and blanks; calls cb for each non-empty item. */
void pf_each_item(const char *list, void (*cb)(void *ctx, const char *item), void *ctx);
bool pf_utf8_valid(const char *s, size_t n);

/* ---- growable buffer with a hard ceiling ------------------------------- */
typedef struct pf_buf {
    char *data;
    size_t len, cap;
    size_t max;  /* 0 means the default ceiling */
    bool failed; /* sticky: out of memory or over the ceiling */
} pf_buf;
#define PF_BUF_DEFAULT_MAX ((size_t)256 * 1024 * 1024)
bool pf_buf_reserve(pf_buf *b, size_t extra);
bool pf_buf_put(pf_buf *b, const void *data, size_t len);
bool pf_buf_puts(pf_buf *b, const char *s);
bool pf_buf_putc(pf_buf *b, char c);
bool pf_buf_printf(pf_buf *b, const char *fmt, ...) PF_PRINTF(2, 3);
void pf_buf_consume(pf_buf *b, size_t n); /* drop bytes from the front */
void pf_buf_free(pf_buf *b);
/* Always a valid C string. */
const char *pf_buf_str(pf_buf *b);

/* ---- encoding ---------------------------------------------------------- */
void pf_hex(const void *data, size_t len, char *out); /* out: 2 * len + 1 */
int pf_hex_val(char c);
/* Rejects malformed escapes and encoded NUL. Returns the length or -1. */
int pf_url_decode(const char *in, size_t n, char *out, size_t cap, bool plus_is_space);
void pf_html_escape(pf_buf *b, const char *s);
void pf_url_encode_path(pf_buf *b, const char *s);
/* Reads one field from "a=1&b=2". */
bool pf_query_get(const char *query, const char *key, char *out, size_t cap);

/* ---- hashing ----------------------------------------------------------- */
typedef struct pf_sha256 {
    uint32_t h[8];
    uint64_t total;
    uint8_t block[64];
    size_t used;
} pf_sha256;
void pf_sha256_init(pf_sha256 *s);
void pf_sha256_update(pf_sha256 *s, const void *data, size_t len);
void pf_sha256_final(pf_sha256 *s, uint8_t out[32]);
void pf_hmac_sha256(const void *key, size_t key_len, const void *msg, size_t msg_len, uint8_t out[32]);
void pf_pbkdf2_sha256(const char *password, const uint8_t *salt, size_t salt_len, uint32_t rounds,
                      uint8_t out[32]);
bool pf_const_eq(const void *a, const void *b, size_t n);
uint32_t pf_crc32(uint32_t crc, const void *data, size_t len);
bool pf_random_hex(char *out, size_t cap, size_t bytes);

/* "pbkdf2$rounds$salt$hash" */
bool pf_password_hash(const char *password, char *out, size_t cap);
bool pf_password_check(const char *password, const char *stored);

/* ---- time -------------------------------------------------------------- */
void pf_http_date(int64_t unix_s, char out[32]);
bool pf_parse_http_date(const char *s, int64_t *out);
void pf_iso_time(int64_t unix_ms, char out[32]);     /* 2026-01-31T12:00:00.123Z */
void pf_stamp(int64_t unix_ms, char out[24]);        /* 20260131-120000-123 */

/* ---- whole files ------------------------------------------------------- */
bool pf_read_file(const char *path, size_t max, pf_buf *out);
/* Temp file + flush + atomic rename. secret restricts it to the owner before
 * any content is written. */
bool pf_write_file(const char *path, const void *data, size_t len, bool secret);
bool pf_copy_file(const char *from, const char *to);
/* Last max bytes of a file, starting at a line boundary. */
bool pf_read_tail(const char *path, size_t max, pf_buf *out);
void pf_dirname(const char *path, char *out, size_t cap);
const char *pf_basename(const char *path);

#endif
