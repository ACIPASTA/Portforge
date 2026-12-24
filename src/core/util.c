#include "core/util.h"

#include <stdlib.h>
#include <string.h>

/* ---- strings ----------------------------------------------------------- */
bool pf_copy_n(char *dst, size_t cap, const char *src, size_t n)
{
    if (cap == 0) return false;
    bool fits = n < cap;
    if (!fits) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
    return fits;
}

bool pf_copy(char *dst, size_t cap, const char *src) { return pf_copy_n(dst, cap, src, strlen(src)); }

bool pf_append(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(dst);
    return n < cap && pf_copy(dst + n, cap - n, src);
}

bool pf_vfmt(char *dst, size_t cap, const char *fmt, va_list ap)
{
    if (cap == 0) return false;
    int n = vsnprintf(dst, cap, fmt, ap);
    if (n < 0) {
        dst[0] = 0;
        return false;
    }
    return (size_t)n < cap;
}

bool pf_fmt(char *dst, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    bool ok = pf_vfmt(dst, cap, fmt, ap);
    va_end(ap);
    return ok;
}

char *pf_strndup(const char *s, size_t n)
{
    char *p = malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

char *pf_strdup(const char *s) { return pf_strndup(s, strlen(s)); }

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

bool pf_ieq_n(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (lower(a[i]) != lower(b[i])) return false;
        if (!a[i]) return true;
    }
    return true;
}

bool pf_ieq(const char *a, const char *b)
{
    while (*a && lower(*a) == lower(*b)) {
        a++;
        b++;
    }
    return lower(*a) == lower(*b);
}

bool pf_starts(const char *s, const char *prefix) { return strncmp(s, prefix, strlen(prefix)) == 0; }

bool pf_ends_i(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && pf_ieq(s + a - b, suffix);
}

const char *pf_ifind(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; hay++)
        if (pf_ieq_n(hay, needle, n)) return hay;
    return NULL;
}

void pf_lower(char *s)
{
    for (; *s; s++) *s = lower(*s);
}

static bool blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

char *pf_trim(char *s)
{
    while (blank(*s)) s++;
    size_t n = strlen(s);
    while (n > 0 && blank(s[n - 1])) n--;
    s[n] = 0;
    return s;
}

bool pf_parse_i64(const char *s, int64_t min, int64_t max, int64_t *out)
{
    bool neg = false;
    uint64_t v = 0;
    if (*s == '-') {
        neg = true;
        s++;
    }
    if (!*s) return false;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return false;
        if (v > (uint64_t)(INT64_MAX - 9) / 10) return false;
        v = v * 10 + (uint64_t)(*s - '0');
    }
    int64_t r = neg ? -(int64_t)v : (int64_t)v;
    if (r < min || r > max) return false;
    *out = r;
    return true;
}

bool pf_parse_bool(const char *s, bool *out)
{
    if (pf_ieq(s, "on") || pf_ieq(s, "true") || pf_ieq(s, "yes") || strcmp(s, "1") == 0) {
        *out = true;
        return true;
    }
    if (pf_ieq(s, "off") || pf_ieq(s, "false") || pf_ieq(s, "no") || strcmp(s, "0") == 0) {
        *out = false;
        return true;
    }
    return false;
}

void pf_each_item(const char *list, void (*cb)(void *ctx, const char *item), void *ctx)
{
    char item[512];
    while (*list) {
        size_t n = strcspn(list, ", \t\r\n");
        if (n > 0 && pf_copy_n(item, sizeof item, list, n)) cb(ctx, item);
        list += n;
        if (*list) list++;
    }
}

bool pf_utf8_valid(const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s, *end = p + n;
    while (p < end) {
        unsigned char c = *p;
        size_t k;
        uint32_t cp;
        if (c < 0x80) {
            p++;
            continue;
        }
        if (c >= 0xC2 && c <= 0xDF) {
            k = 1;
            cp = c & 0x1Fu;
        } else if (c >= 0xE0 && c <= 0xEF) {
            k = 2;
            cp = c & 0x0Fu;
        } else if (c >= 0xF0 && c <= 0xF4) {
            k = 3;
            cp = c & 0x07u;
        } else {
            return false;
        }
        if ((size_t)(end - p) <= k) return false;
        for (size_t i = 1; i <= k; i++) {
            if ((p[i] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (p[i] & 0x3Fu);
        }
        if ((k == 2 && cp < 0x800) || (k == 3 && cp < 0x10000) || cp > 0x10FFFF ||
            (cp >= 0xD800 && cp <= 0xDFFF))
            return false;
        p += k + 1;
    }
    return true;
}

/* ---- buffer ------------------------------------------------------------ */
bool pf_buf_reserve(pf_buf *b, size_t extra)
{
    size_t max = b->max ? b->max : PF_BUF_DEFAULT_MAX;
    if (b->failed) return false;
    if (extra > max || b->len > max - extra) {
        b->failed = true;
        return false;
    }
    size_t need = b->len + extra + 1;
    if (need <= b->cap) return true;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < need) cap *= 2;
    char *p = realloc(b->data, cap);
    if (!p) {
        b->failed = true;
        return false;
    }
    b->data = p;
    b->data[b->len] = 0;
    b->cap = cap;
    return true;
}

bool pf_buf_put(pf_buf *b, const void *data, size_t len)
{
    if (!pf_buf_reserve(b, len)) return false;
    if (len) memcpy(b->data + b->len, data, len);
    b->len += len;
    b->data[b->len] = 0;
    return true;
}

bool pf_buf_puts(pf_buf *b, const char *s) { return pf_buf_put(b, s, strlen(s)); }
bool pf_buf_putc(pf_buf *b, char c) { return pf_buf_put(b, &c, 1); }

bool pf_buf_printf(pf_buf *b, const char *fmt, ...)
{
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    bool ok = n >= 0 && pf_buf_reserve(b, (size_t)n);
    if (ok) {
        vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap2);
        b->len += (size_t)n;
    }
    va_end(ap2);
    return ok;
}

void pf_buf_consume(pf_buf *b, size_t n)
{
    if (n == 0) return;
    if (n >= b->len) {
        b->len = 0;
    } else {
        memmove(b->data, b->data + n, b->len - n);
        b->len -= n;
    }
    if (b->data) b->data[b->len] = 0;
}

void pf_buf_free(pf_buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
    b->failed = false;
}

const char *pf_buf_str(pf_buf *b) { return b->data ? b->data : ""; }

/* ---- encoding ---------------------------------------------------------- */
void pf_hex(const void *data, size_t len, char *out)
{
    static const char digits[] = "0123456789abcdef";
    const uint8_t *p = data;
    for (size_t i = 0; i < len; i++) {
        out[i * 2] = digits[p[i] >> 4];
        out[i * 2 + 1] = digits[p[i] & 15];
    }
    out[len * 2] = 0;
}

int pf_hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int pf_url_decode(const char *in, size_t n, char *out, size_t cap, bool plus_is_space)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        char c = in[i];
        if (c == '%') {
            if (n - i < 3) return -1;
            int hi = pf_hex_val(in[i + 1]), lo = pf_hex_val(in[i + 2]);
            if (hi < 0 || lo < 0) return -1;
            c = (char)(hi * 16 + lo);
            i += 2;
        } else if (c == '+' && plus_is_space) {
            c = ' ';
        }
        if (c == 0 || o + 1 >= cap) return -1;
        out[o++] = c;
    }
    if (cap == 0) return -1;
    out[o] = 0;
    return (int)o;
}

void pf_html_escape(pf_buf *b, const char *s)
{
    for (; *s; s++) {
        switch (*s) {
        case '&': pf_buf_puts(b, "&amp;"); break;
        case '<': pf_buf_puts(b, "&lt;"); break;
        case '>': pf_buf_puts(b, "&gt;"); break;
        case '"': pf_buf_puts(b, "&quot;"); break;
        case '\'': pf_buf_puts(b, "&#39;"); break;
        default: pf_buf_putc(b, *s);
        }
    }
}

void pf_url_encode_path(pf_buf *b, const char *s)
{
    static const char safe[] = "-_.~/!$&'()*,;=:@";
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (alnum || strchr(safe, c)) pf_buf_putc(b, (char)c);
        else pf_buf_printf(b, "%%%02X", c);
    }
}

bool pf_query_get(const char *query, const char *key, char *out, size_t cap)
{
    size_t kn = strlen(key);
    if (cap) out[0] = 0;
    while (query && *query) {
        size_t n = strcspn(query, "&");
        const char *eq = memchr(query, '=', n);
        size_t name = eq ? (size_t)(eq - query) : n;
        if (name == kn && memcmp(query, key, kn) == 0) {
            if (!eq) return true;
            return pf_url_decode(eq + 1, n - name - 1, out, cap, true) >= 0;
        }
        query += n;
        if (*query) query++;
    }
    return false;
}

/* ---- hashing ----------------------------------------------------------- */
static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(pf_sha256 *s, const uint8_t *p)
{
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 |
               p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t a = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t b = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + a + w[i - 7] + b;
    }
    memcpy(v, s->h, sizeof v);
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = v[7] + (ROR(v[4], 6) ^ ROR(v[4], 11) ^ ROR(v[4], 25)) +
                      ((v[4] & v[5]) ^ (~v[4] & v[6])) + K256[i] + w[i];
        uint32_t t2 = (ROR(v[0], 2) ^ ROR(v[0], 13) ^ ROR(v[0], 22)) +
                      ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        v[7] = v[6];
        v[6] = v[5];
        v[5] = v[4];
        v[4] = v[3] + t1;
        v[3] = v[2];
        v[2] = v[1];
        v[1] = v[0];
        v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) s->h[i] += v[i];
}

void pf_sha256_init(pf_sha256 *s)
{
    static const uint32_t init[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                     0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memset(s, 0, sizeof *s);
    memcpy(s->h, init, sizeof init);
}

void pf_sha256_update(pf_sha256 *s, const void *data, size_t len)
{
    const uint8_t *p = data;
    s->total += len;
    while (len > 0) {
        size_t n = 64 - s->used;
        if (n > len) n = len;
        memcpy(s->block + s->used, p, n);
        s->used += n;
        p += n;
        len -= n;
        if (s->used == 64) {
            sha256_block(s, s->block);
            s->used = 0;
        }
    }
}

void pf_sha256_final(pf_sha256 *s, uint8_t out[32])
{
    uint64_t bits = s->total * 8;
    uint8_t pad[72] = {0x80};
    size_t n = (s->used < 56 ? 56 : 120) - s->used;
    for (int i = 0; i < 8; i++) pad[n + (size_t)i] = (uint8_t)(bits >> (56 - 8 * i));
    pf_sha256_update(s, pad, n + 8);
    for (int i = 0; i < 8; i++) {
        out[i * 4] = (uint8_t)(s->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(s->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(s->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)s->h[i];
    }
}

typedef struct hmac_ctx {
    pf_sha256 inner, outer;
} hmac_ctx;

static void hmac_key(hmac_ctx *c, const void *key, size_t key_len)
{
    uint8_t k[64] = {0}, pad[64];
    if (key_len > 64) {
        pf_sha256 s;
        pf_sha256_init(&s);
        pf_sha256_update(&s, key, key_len);
        pf_sha256_final(&s, k);
    } else if (key_len) {
        memcpy(k, key, key_len);
    }
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    pf_sha256_init(&c->inner);
    pf_sha256_update(&c->inner, pad, 64);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    pf_sha256_init(&c->outer);
    pf_sha256_update(&c->outer, pad, 64);
}

static void hmac_run(const hmac_ctx *c, const void *a, size_t an, const void *b, size_t bn, uint8_t out[32])
{
    pf_sha256 s = c->inner;
    pf_sha256_update(&s, a, an);
    pf_sha256_update(&s, b, bn);
    pf_sha256_final(&s, out);
    s = c->outer;
    pf_sha256_update(&s, out, 32);
    pf_sha256_final(&s, out);
}

void pf_hmac_sha256(const void *key, size_t key_len, const void *msg, size_t msg_len, uint8_t out[32])
{
    hmac_ctx c;
    hmac_key(&c, key, key_len);
    hmac_run(&c, msg, msg_len, "", 0, out);
}

void pf_pbkdf2_sha256(const char *password, const uint8_t *salt, size_t salt_len, uint32_t rounds,
                      uint8_t out[32])
{
    static const uint8_t block1[4] = {0, 0, 0, 1};
    hmac_ctx c;
    uint8_t u[32];
    hmac_key(&c, password, strlen(password));
    hmac_run(&c, salt, salt_len, block1, sizeof block1, u);
    memcpy(out, u, 32);
    for (uint32_t i = 1; i < rounds; i++) {
        hmac_run(&c, u, 32, "", 0, u);
        for (int k = 0; k < 32; k++) out[k] ^= u[k];
    }
}

bool pf_const_eq(const void *a, const void *b, size_t n)
{
    const volatile uint8_t *x = a, *y = b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= (uint8_t)(x[i] ^ y[i]);
    return d == 0;
}

uint32_t pf_crc32(uint32_t crc, const void *data, size_t len)
{
    /* Nibble table: small enough to be constant, so there is no init race. */
    static const uint32_t t[16] = {0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4,
                                   0x4db26158, 0x5005713c, 0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c,
                                   0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c};
    const uint8_t *p = data;
    crc = ~crc;
    while (len--) {
        crc = t[(crc ^ *p) & 15] ^ (crc >> 4);
        crc = t[(crc ^ (*p >> 4)) & 15] ^ (crc >> 4);
        p++;
    }
    return ~crc;
}

bool pf_random_hex(char *out, size_t cap, size_t bytes)
{
    uint8_t raw[64];
    if (bytes > sizeof raw || cap < bytes * 2 + 1 || !pf_random_bytes(raw, bytes)) return false;
    pf_hex(raw, bytes, out);
    return true;
}

#define PBKDF2_ROUNDS 210000u

bool pf_password_hash(const char *password, char *out, size_t cap)
{
    uint8_t salt[16], h[32];
    char salt_hex[33], h_hex[65];
    if (!pf_random_bytes(salt, sizeof salt)) return false;
    pf_pbkdf2_sha256(password, salt, sizeof salt, PBKDF2_ROUNDS, h);
    pf_hex(salt, sizeof salt, salt_hex);
    pf_hex(h, sizeof h, h_hex);
    return pf_fmt(out, cap, "pbkdf2$%u$%s$%s", PBKDF2_ROUNDS, salt_hex, h_hex);
}

bool pf_password_check(const char *password, const char *stored)
{
    unsigned rounds = 0;
    char salt_hex[33], h_hex[65];
    uint8_t salt[16], want[32], have[32];
    if (sscanf(stored, "pbkdf2$%u$%32[0-9a-f]$%64[0-9a-f]", &rounds, salt_hex, h_hex) != 3) return false;
    if (strlen(salt_hex) != 32 || strlen(h_hex) != 64 || rounds < 1 || rounds > 10000000) return false;
    for (int i = 0; i < 16; i++) salt[i] = (uint8_t)(pf_hex_val(salt_hex[i * 2]) * 16 + pf_hex_val(salt_hex[i * 2 + 1]));
    for (int i = 0; i < 32; i++) want[i] = (uint8_t)(pf_hex_val(h_hex[i * 2]) * 16 + pf_hex_val(h_hex[i * 2 + 1]));
    pf_pbkdf2_sha256(password, salt, sizeof salt, rounds, have);
    return pf_const_eq(want, have, sizeof have);
}

/* ---- time -------------------------------------------------------------- */
typedef struct civil {
    int year, mon, day, hour, min, sec, wday;
} civil;

/* Howard Hinnant's algorithm: no locale, no time zone, no static buffers. */
static civil to_civil(int64_t t)
{
    civil c;
    int64_t days = t / 86400, rem = t % 86400;
    if (rem < 0) {
        rem += 86400;
        days--;
    }
    c.hour = (int)(rem / 3600);
    c.min = (int)(rem % 3600 / 60);
    c.sec = (int)(rem % 60);
    c.wday = (int)(((days % 7) + 11) % 7);
    days += 719468;
    int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    int64_t doe = days - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    c.day = (int)(doy - (153 * mp + 2) / 5 + 1);
    c.mon = (int)(mp < 10 ? mp + 3 : mp - 9);
    c.year = (int)(yoe + era * 400 + (c.mon <= 2));
    return c;
}

static int64_t from_civil(int y, int m, int d)
{
    int64_t yy = y - (m <= 2);
    int64_t era = (yy >= 0 ? yy : yy - 399) / 400;
    int64_t yoe = yy - era * 400;
    int64_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static const char MONTHS[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
static const char DAYS[] = "SunMonTueWedThuFriSat";

void pf_http_date(int64_t unix_s, char out[32])
{
    civil c = to_civil(unix_s);
    pf_fmt(out, 32, "%.3s, %02d %.3s %04d %02d:%02d:%02d GMT", DAYS + c.wday * 3, c.day,
           MONTHS + (c.mon - 1) * 3, c.year, c.hour, c.min, c.sec);
}

bool pf_parse_http_date(const char *s, int64_t *out)
{
    char mon[4];
    int d, y, h, m, sec;
    if (sscanf(s, "%*3s, %2d %3s %4d %2d:%2d:%2d GMT", &d, mon, &y, &h, &m, &sec) != 6) return false;
    for (int i = 0; i < 12; i++) {
        if (memcmp(MONTHS + i * 3, mon, 3) != 0) continue;
        if (d < 1 || d > 31 || y < 1970 || h > 23 || m > 59 || sec > 60 || h < 0 || m < 0 || sec < 0) return false;
        *out = from_civil(y, i + 1, d) * 86400 + h * 3600 + m * 60 + sec;
        return true;
    }
    return false;
}

void pf_iso_time(int64_t ms, char out[32])
{
    civil c = to_civil(ms / 1000);
    pf_fmt(out, 32, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", c.year, c.mon, c.day, c.hour, c.min, c.sec,
           (int)(ms % 1000));
}

void pf_stamp(int64_t ms, char out[24])
{
    civil c = to_civil(ms / 1000);
    pf_fmt(out, 24, "%04d%02d%02d-%02d%02d%02d-%03d", c.year, c.mon, c.day, c.hour, c.min, c.sec,
           (int)(ms % 1000));
}

/* ---- whole files ------------------------------------------------------- */
bool pf_read_file(const char *path, size_t max, pf_buf *out)
{
    pf_statinfo st;
    pf_file f = pf_file_open(path, PF_OPEN_READ);
    if (f == PF_BAD_FILE) return false;
    bool ok = pf_file_stat(f, &st) && st.is_file && (uint64_t)st.size <= max;
    char chunk[16384];
    while (ok) {
        int64_t n = pf_file_read(f, chunk, sizeof chunk);
        if (n == 0) break;
        ok = n > 0 && out->len + (size_t)n <= max && pf_buf_put(out, chunk, (size_t)n);
    }
    pf_file_close(f);
    return ok && pf_buf_reserve(out, 0);
}

bool pf_write_file(const char *path, const void *data, size_t len, bool secret)
{
    char tmp[PF_PATH_MAX], tag[17];
    if (!pf_random_hex(tag, sizeof tag, 8) || !pf_fmt(tmp, sizeof tmp, "%s.%s.tmp", path, tag)) return false;
    pf_file f = pf_file_open(tmp, PF_OPEN_TRUNC);
    if (f == PF_BAD_FILE) return false;
    bool ok = (!secret || pf_restrict_to_owner(tmp)) && pf_file_write(f, data, len) && pf_file_sync(f);
    pf_file_close(f);
    ok = ok && pf_rename_replace(tmp, path);
    if (!ok) pf_remove(tmp);
    return ok;
}

bool pf_copy_file(const char *from, const char *to)
{
    char chunk[65536], tmp[PF_PATH_MAX];
    if (!pf_fmt(tmp, sizeof tmp, "%s.copy.tmp", to)) return false;
    pf_file in = pf_file_open(from, PF_OPEN_READ);
    if (in == PF_BAD_FILE) return false;
    pf_file out = pf_file_open(tmp, PF_OPEN_TRUNC);
    bool ok = out != PF_BAD_FILE;
    while (ok) {
        int64_t n = pf_file_read(in, chunk, sizeof chunk);
        if (n == 0) break;
        ok = n > 0 && pf_file_write(out, chunk, (size_t)n);
    }
    ok = ok && pf_file_sync(out);
    pf_file_close(in);
    pf_file_close(out);
    ok = ok && pf_rename_replace(tmp, to);
    if (!ok) pf_remove(tmp);
    return ok;
}

bool pf_read_tail(const char *path, size_t max, pf_buf *out)
{
    pf_statinfo st;
    pf_file f = pf_file_open(path, PF_OPEN_READ);
    if (f == PF_BAD_FILE) return false;
    if (!pf_file_stat(f, &st)) {
        pf_file_close(f);
        return false;
    }
    int64_t off = st.size > (int64_t)max ? st.size - (int64_t)max : 0;
    size_t want = (size_t)(st.size - off), start = out->len;
    bool ok = pf_buf_reserve(out, want);
    while (ok && out->len - start < want) {
        int64_t n = pf_file_pread(f, out->data + out->len, want - (out->len - start),
                                  off + (int64_t)(out->len - start));
        if (n <= 0) break;
        out->len += (size_t)n;
    }
    pf_file_close(f);
    if (!ok) return false;
    out->data[out->len] = 0;
    if (off > 0) {
        char *nl = memchr(out->data + start, '\n', out->len - start);
        if (nl) {
            size_t cut = (size_t)(nl + 1 - (out->data + start));
            memmove(out->data + start, nl + 1, out->len - start - cut + 1);
            out->len -= cut;
        }
    }
    return true;
}

void pf_dirname(const char *path, char *out, size_t cap)
{
    const char *base = pf_basename(path);
    size_t n = (size_t)(base - path);
    if (n == 0) {
        pf_copy(out, cap, ".");
        return;
    }
    /* Keep the slash of "/" and "C:/". */
    if (n > 1 && path[n - 2] != ':') n--;
    pf_copy_n(out, cap, path, n);
}

const char *pf_basename(const char *path)
{
    const char *base = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    return base;
}
