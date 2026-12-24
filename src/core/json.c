#include "core/json.h"

#include <stdlib.h>
#include <string.h>

/* ---- writer ------------------------------------------------------------- */
static void comma(pf_buf *b)
{
    if (b->len == 0) return;
    char c = b->data[b->len - 1];
    if (c != '{' && c != '[' && c != ':' && c != ',') pf_buf_putc(b, ',');
}

/* Length of the valid UTF-8 sequence at p, or 0. */
static size_t seq_len(const char *p, size_t left)
{
    unsigned char c = (unsigned char)*p;
    size_t n = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
    return n <= left && pf_utf8_valid(p, n) ? n : 0;
}

static void quoted(pf_buf *b, const char *s, size_t n)
{
    pf_buf_putc(b, '"');
    for (size_t i = 0; i < n;) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x80) {
            size_t k = seq_len(s + i, n - i);
            if (k) {
                pf_buf_put(b, s + i, k);
                i += k;
            } else {
                pf_buf_puts(b, "\xEF\xBF\xBD");
                i++;
            }
            continue;
        }
        switch (c) {
        case '"': pf_buf_puts(b, "\\\""); break;
        case '\\': pf_buf_puts(b, "\\\\"); break;
        case '\n': pf_buf_puts(b, "\\n"); break;
        case '\r': pf_buf_puts(b, "\\r"); break;
        case '\t': pf_buf_puts(b, "\\t"); break;
        default:
            /* '<' too, so the text is harmless even inside a <script>. */
            if (c < 0x20 || c == '<' || c == 0x7f) pf_buf_printf(b, "\\u%04x", c);
            else pf_buf_putc(b, (char)c);
        }
        i++;
    }
    pf_buf_putc(b, '"');
}

void pf_json_str_n(pf_buf *b, const char *s, size_t n)
{
    comma(b);
    quoted(b, s, n);
}

void pf_json_str(pf_buf *b, const char *s) { pf_json_str_n(b, s, strlen(s)); }
void pf_json_item_str(pf_buf *b, const char *val) { pf_json_str(b, val); }

void pf_json_raw(pf_buf *b, const char *raw)
{
    comma(b);
    pf_buf_puts(b, raw);
}

void pf_json_key(pf_buf *b, const char *key)
{
    pf_json_str(b, key);
    pf_buf_putc(b, ':');
}

void pf_json_obj(pf_buf *b)
{
    comma(b);
    pf_buf_putc(b, '{');
}

void pf_json_end_obj(pf_buf *b) { pf_buf_putc(b, '}'); }

void pf_json_arr(pf_buf *b)
{
    comma(b);
    pf_buf_putc(b, '[');
}

void pf_json_end_arr(pf_buf *b) { pf_buf_putc(b, ']'); }

void pf_json_kv_str(pf_buf *b, const char *key, const char *val)
{
    pf_json_key(b, key);
    quoted(b, val, strlen(val));
}

void pf_json_kv_int(pf_buf *b, const char *key, int64_t val)
{
    pf_json_key(b, key);
    pf_buf_printf(b, "%lld", (long long)val);
}

void pf_json_kv_bool(pf_buf *b, const char *key, bool val)
{
    pf_json_key(b, key);
    pf_buf_puts(b, val ? "true" : "false");
}

void pf_json_kv_raw(pf_buf *b, const char *key, const char *raw)
{
    pf_json_key(b, key);
    pf_buf_puts(b, raw);
}

/* ---- parser ------------------------------------------------------------- */
#define MAX_DEPTH 32

typedef struct parser {
    const char *p, *end;
} parser;

static void ws(parser *ps)
{
    while (ps->p < ps->end && (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r')) ps->p++;
}

static void put_utf8(pf_buf *b, uint32_t cp)
{
    char o[4];
    if (cp < 0x80) {
        pf_buf_putc(b, (char)cp);
    } else if (cp < 0x800) {
        o[0] = (char)(0xC0 | (cp >> 6));
        o[1] = (char)(0x80 | (cp & 0x3F));
        pf_buf_put(b, o, 2);
    } else if (cp < 0x10000) {
        o[0] = (char)(0xE0 | (cp >> 12));
        o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (char)(0x80 | (cp & 0x3F));
        pf_buf_put(b, o, 3);
    } else {
        o[0] = (char)(0xF0 | (cp >> 18));
        o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        o[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[3] = (char)(0x80 | (cp & 0x3F));
        pf_buf_put(b, o, 4);
    }
}

static bool hex4(parser *ps, uint32_t *out)
{
    uint32_t v = 0;
    if (ps->end - ps->p < 4) return false;
    for (int i = 0; i < 4; i++) {
        int h = pf_hex_val(*ps->p++);
        if (h < 0) return false;
        v = v * 16 + (uint32_t)h;
    }
    *out = v;
    return true;
}

static char *string(parser *ps)
{
    pf_buf b = {0};
    ps->p++; /* opening quote */
    while (ps->p < ps->end && *ps->p != '"') {
        unsigned char c = (unsigned char)*ps->p++;
        if (c < 0x20) goto bad;
        if (c != '\\') {
            pf_buf_putc(&b, (char)c);
            continue;
        }
        if (ps->p >= ps->end) goto bad;
        switch (*ps->p++) {
        case '"': pf_buf_putc(&b, '"'); break;
        case '\\': pf_buf_putc(&b, '\\'); break;
        case '/': pf_buf_putc(&b, '/'); break;
        case 'b': pf_buf_putc(&b, '\b'); break;
        case 'f': pf_buf_putc(&b, '\f'); break;
        case 'n': pf_buf_putc(&b, '\n'); break;
        case 'r': pf_buf_putc(&b, '\r'); break;
        case 't': pf_buf_putc(&b, '\t'); break;
        case 'u': {
            uint32_t cp, lo;
            if (!hex4(ps, &cp) || cp == 0) goto bad; /* no embedded NUL in C strings */
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                if (ps->end - ps->p < 6 || ps->p[0] != '\\' || ps->p[1] != 'u') goto bad;
                ps->p += 2;
                if (!hex4(ps, &lo) || lo < 0xDC00 || lo > 0xDFFF) goto bad;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                goto bad;
            }
            put_utf8(&b, cp);
            break;
        }
        default: goto bad;
        }
    }
    if (ps->p >= ps->end || b.failed || !pf_utf8_valid(pf_buf_str(&b), b.len)) goto bad;
    ps->p++;
    if (!b.data) return pf_strdup("");
    return b.data;
bad:
    pf_buf_free(&b);
    return NULL;
}

static pf_json *value(parser *ps, int depth);

static bool members(parser *ps, pf_json *j, int depth)
{
    bool obj = j->type == PF_J_OBJ;
    char close = obj ? '}' : ']';
    pf_json **tail = &j->child;
    ps->p++;
    ws(ps);
    if (ps->p < ps->end && *ps->p == close) {
        ps->p++;
        return true;
    }
    for (;;) {
        char *key = NULL;
        ws(ps);
        if (obj) {
            if (ps->p >= ps->end || *ps->p != '"' || !(key = string(ps))) return false;
            ws(ps);
            if (ps->p >= ps->end || *ps->p++ != ':') {
                free(key);
                return false;
            }
        }
        pf_json *c = value(ps, depth + 1);
        if (!c) {
            free(key);
            return false;
        }
        c->key = key;
        *tail = c;
        tail = &c->next;
        ws(ps);
        if (ps->p >= ps->end) return false;
        char sep = *ps->p++;
        if (sep == close) return true;
        if (sep != ',') return false;
    }
}

static bool literal(parser *ps, const char *word)
{
    size_t n = strlen(word);
    if ((size_t)(ps->end - ps->p) < n || memcmp(ps->p, word, n) != 0) return false;
    ps->p += n;
    return true;
}

static bool digits(parser *ps)
{
    const char *start = ps->p;
    while (ps->p < ps->end && *ps->p >= '0' && *ps->p <= '9') ps->p++;
    return ps->p > start;
}

static bool number(parser *ps, pf_json *j)
{
    const char *start = ps->p;
    if (*ps->p == '-') ps->p++;
    if (ps->p < ps->end && *ps->p == '0') ps->p++;
    else if (!digits(ps)) return false;
    if (ps->p < ps->end && *ps->p == '.') {
        ps->p++;
        if (!digits(ps)) return false;
    }
    if (ps->p < ps->end && (*ps->p == 'e' || *ps->p == 'E')) {
        ps->p++;
        if (ps->p < ps->end && (*ps->p == '+' || *ps->p == '-')) ps->p++;
        if (!digits(ps)) return false;
    }
    j->str = pf_strndup(start, (size_t)(ps->p - start));
    return j->str != NULL;
}

static pf_json *value(parser *ps, int depth)
{
    bool ok = false;
    ws(ps);
    if (ps->p >= ps->end || depth > MAX_DEPTH) return NULL;
    pf_json *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    switch (*ps->p) {
    case '{':
        j->type = PF_J_OBJ;
        ok = members(ps, j, depth);
        break;
    case '[':
        j->type = PF_J_ARR;
        ok = members(ps, j, depth);
        break;
    case '"':
        j->type = PF_J_STR;
        j->str = string(ps);
        ok = j->str != NULL;
        break;
    case 't':
        j->type = PF_J_BOOL;
        j->boolean = true;
        ok = literal(ps, "true");
        break;
    case 'f':
        j->type = PF_J_BOOL;
        ok = literal(ps, "false");
        break;
    case 'n': ok = literal(ps, "null"); break;
    default:
        j->type = PF_J_NUM;
        ok = number(ps, j);
    }
    if (ok) return j;
    pf_json_free(j);
    return NULL;
}

pf_json *pf_json_parse(const char *text, size_t len)
{
    parser ps = {text, text + len};
    pf_json *j = value(&ps, 0);
    ws(&ps);
    if (j && ps.p != ps.end) {
        pf_json_free(j);
        return NULL;
    }
    return j;
}

void pf_json_free(pf_json *j)
{
    while (j) {
        pf_json *next = j->next;
        pf_json_free(j->child); /* depth is bounded by MAX_DEPTH */
        free(j->key);
        free(j->str);
        free(j);
        j = next;
    }
}

const pf_json *pf_json_get(const pf_json *obj, const char *key)
{
    if (!obj || obj->type != PF_J_OBJ) return NULL;
    for (const pf_json *c = obj->child; c; c = c->next)
        if (strcmp(c->key, key) == 0) return c;
    return NULL;
}

const char *pf_json_get_str(const pf_json *obj, const char *key, const char *fallback)
{
    const pf_json *j = pf_json_get(obj, key);
    return j && j->type == PF_J_STR ? j->str : fallback;
}

bool pf_json_get_bool(const pf_json *obj, const char *key, bool fallback)
{
    const pf_json *j = pf_json_get(obj, key);
    return j && j->type == PF_J_BOOL ? j->boolean : fallback;
}

int64_t pf_json_get_int(const pf_json *obj, const char *key, int64_t fallback)
{
    const pf_json *j = pf_json_get(obj, key);
    int64_t v;
    return j && j->type == PF_J_NUM && pf_parse_i64(j->str, INT64_MIN + 1, INT64_MAX, &v) ? v : fallback;
}
