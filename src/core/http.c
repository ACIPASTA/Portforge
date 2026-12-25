#include "core/http.h"

#include <stdlib.h>
#include <string.h>

static const char *const METHODS[] = {"GET", "HEAD", "POST", "PUT", "DELETE", "OPTIONS", "PATCH"};

size_t pf_http_head_end(const char *buf, size_t len, size_t *scan)
{
    size_t i = *scan > 3 ? *scan - 3 : 0;
    for (; i + 3 < len; i++) {
        const char *cr = memchr(buf + i, '\r', len - 3 - i);
        if (!cr) break;
        i = (size_t)(cr - buf);
        if (buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') return i + 4;
    }
    *scan = len;
    return 0;
}

static bool token_char(unsigned char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c && strchr("!#$%&'*+-.^_`|~", c));
}

bool pf_http_token(const char *s)
{
    if (!*s) return false;
    for (; *s; s++)
        if (!token_char((unsigned char)*s)) return false;
    return true;
}

bool pf_http_value_ok(const char *s)
{
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c < 0x20 && c != '\t') || c == 0x7f) return false;
    }
    return true;
}

int pf_http_split_headers(char *text, size_t len, pf_header *out, int max, bool lenient)
{
    int n = 0;
    char *p = text, *end = text + len;
    while (p < end) {
        char *nl = memchr(p, '\n', (size_t)(end - p));
        if (!nl) return -1;
        char *stop = nl;
        if (stop > p && stop[-1] == '\r') stop--;
        else if (!lenient) return -1; /* bare LF */
        if (stop == p) return n;      /* blank line */
        /* Obsolete line folding (leading blank) fails the token check below. */
        char *colon = memchr(p, ':', (size_t)(stop - p));
        if (!colon || memchr(p, 0, (size_t)(stop - p))) return -1;
        *colon = 0;
        *stop = 0;
        char *v = colon + 1;
        while (*v == ' ' || *v == '\t') v++;
        while (stop > v && (stop[-1] == ' ' || stop[-1] == '\t')) *--stop = 0;
        if (!pf_http_token(p) || !pf_http_value_ok(v)) return -1;
        if (n == max) return -2;
        out[n].name = p;
        out[n].value = v;
        n++;
        p = nl + 1;
    }
    return n;
}

const char *pf_request_header(const pf_request *req, const char *name)
{
    for (int i = 0; i < req->header_count; i++)
        if (pf_ieq(req->headers[i].name, name)) return req->headers[i].value;
    return NULL;
}

bool pf_http_list_has(const char *value, const char *token)
{
    size_t n = strlen(token);
    while (value && *value) {
        while (*value == ' ' || *value == '\t' || *value == ',') value++;
        size_t k = strcspn(value, ",;");
        size_t t = k;
        while (t > 0 && (value[t - 1] == ' ' || value[t - 1] == '\t')) t--;
        if (t == n && pf_ieq_n(value, token, n)) return true;
        value += k;
        value += strcspn(value, ",");
    }
    return false;
}

/* host[:port], [v6][:port]. Lower-cases, strips the root dot. */
static bool parse_host(const char *v, char *out, size_t cap, uint16_t *port)
{
    size_t n;
    *port = 0;
    if (*v == '[') {
        const char *close = strchr(v, ']');
        if (!close) return false;
        n = (size_t)(close + 1 - v);
        for (size_t i = 1; i + 1 < n; i++)
            if (pf_hex_val(v[i]) < 0 && v[i] != ':' && v[i] != '.') return false;
    } else {
        n = strcspn(v, ":");
        for (size_t i = 0; i < n; i++) {
            unsigned char c = (unsigned char)v[i];
            bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      c == '-' || c == '.' || c == '_';
            if (!ok) return false;
        }
    }
    if (n == 0 || !pf_copy_n(out, cap, v, n)) return false;
    if (v[n] == ':') {
        int64_t p = 0; /* "host:" without a number is allowed */
        if (v[n + 1] && !pf_parse_i64(v + n + 1, 1, 65535, &p)) return false;
        *port = (uint16_t)p;
    } else if (v[n]) {
        return false;
    }
    pf_lower(out);
    n = strlen(out);
    if (n > 1 && out[n - 1] == '.') out[n - 1] = 0;
    return out[0] != '.';
}

bool pf_http_host_is_ip(const char *host)
{
    char text[64];
    uint8_t ip[16];
    size_t n = strlen(host);
    if (n > 2 && host[0] == '[' && host[n - 1] == ']') return pf_copy_n(text, sizeof text, host + 1, n - 2) && pf_parse_ip(text, ip) == 16;
    return pf_parse_ip(host, ip) == 4;
}

static int check_headers(pf_request *req)
{
    int hosts = 0, lengths = 0, encodings = 0;
    req->content_length = -1;
    req->keep_alive = req->minor >= 1;
    for (int i = 0; i < req->header_count; i++) {
        const char *k = req->headers[i].name, *v = req->headers[i].value;
        if (pf_ieq(k, "Host")) {
            if (++hosts > 1 || !parse_host(v, req->host, sizeof req->host, &req->host_port)) return 400;
        } else if (pf_ieq(k, "Content-Length")) {
            /* Even two identical values are refused: proxies disagree here. */
            if (++lengths > 1 || *v == '-' || !pf_parse_i64(v, 0, INT64_MAX / 2, &req->content_length))
                return 400;
        } else if (pf_ieq(k, "Transfer-Encoding")) {
            if (++encodings > 1) return 400;
            if (!pf_ieq(v, "chunked")) return 501;
            req->chunked = true;
        } else if (pf_ieq(k, "Connection")) {
            if (pf_http_list_has(v, "close")) req->keep_alive = false;
            else if (req->minor == 0 && pf_http_list_has(v, "keep-alive")) req->keep_alive = true;
        } else if (pf_ieq(k, "Expect")) {
            if (!pf_ieq(v, "100-continue")) return 417;
            req->expect_continue = req->minor >= 1;
        }
    }
    if (hosts == 0 && req->minor >= 1) return 400;
    /* Both framings at once is the classic smuggling vector. */
    if (req->chunked && (lengths || req->minor == 0)) return 400;
    return 0;
}

int pf_http_parse_request(const char *head, size_t len, pf_request *req)
{
    memset(req, 0, sizeof *req);
    req->method_name = "-";
    req->content_length = -1;
    if (memchr(head, 0, len)) return 400;
    char *s = pf_strndup(head, len);
    if (!s) return 500;
    req->storage = s;
    req->target = req->query = s + len; /* "" until parsed */

    char *nl = memchr(s, '\n', len);
    if (!nl || nl == s || nl[-1] != '\r') return 400;
    nl[-1] = 0;
    char *sp1 = strchr(s, ' ');
    if (!sp1) return 400;
    *sp1 = 0;
    char *target = sp1 + 1, *sp2 = strchr(target, ' ');
    if (!sp2) return 400;
    *sp2 = 0;
    const char *ver = sp2 + 1;
    if (!pf_http_token(s)) return 400;
    if (strcmp(ver, "HTTP/1.1") == 0) req->minor = 1;
    else if (strcmp(ver, "HTTP/1.0") == 0) req->minor = 0;
    else return pf_starts(ver, "HTTP/") && strlen(ver) == 8 ? 505 : 400;

    bool known = false;
    for (size_t i = 0; i < PF_COUNT(METHODS); i++)
        if (strcmp(s, METHODS[i]) == 0) {
            req->method = (pf_method)i;
            req->method_name = METHODS[i];
            known = true;
        }

    for (const char *p = target; *p; p++)
        if ((unsigned char)*p <= 0x20 || (unsigned char)*p == 0x7f) return 400;
    /* Absolute form: the authority must agree with Host, so drop it only
     * after the header check below has compared the two. */
    char authority[256] = "";
    uint16_t authority_port = 0;
    if (pf_ieq_n(target, "http://", 7) || pf_ieq_n(target, "https://", 8)) {
        char *auth = strstr(target, "://") + 3;
        size_t n = strcspn(auth, "/?");
        char text[300];
        if (!pf_copy_n(text, sizeof text, auth, n) ||
            !parse_host(text, authority, sizeof authority, &authority_port))
            return 400;
        target = auth + n;
        if (*target != '/') {
            if (*target) return 400;
            target = auth - 1; /* reuse the second slash of "://" as "/" */
            target[1] = 0;
        }
    }
    if (*target != '/' && !(strcmp(target, "*") == 0 && strcmp(s, "OPTIONS") == 0)) return 400;
    if (strchr(target, '#')) return 400;
    if (strlen(target) > 8192) return 414;
    req->target = target;
    req->path_len = strcspn(target, "?");
    if (target[req->path_len] == '?') req->query = target + req->path_len + 1;

    int n = pf_http_split_headers(nl + 1, len - (size_t)(nl + 1 - s), req->headers, PF_MAX_HEADERS, false);
    if (n == -2) return 431;
    if (n < 0) return 400;
    req->header_count = n;
    int rc = check_headers(req);
    if (rc) return rc;
    if (authority[0] && strcmp(authority, req->host) != 0) return 400;
    return known ? 0 : 501;
}

void pf_request_free(pf_request *req)
{
    free(req->storage);
    req->storage = NULL;
}

int pf_http_parse_status(const char *line, int *minor)
{
    if (!pf_starts(line, "HTTP/1.") || (line[7] != '0' && line[7] != '1') || line[8] != ' ') return 0;
    *minor = line[7] - '0';
    int st = 0;
    for (int i = 9; i < 12; i++) {
        if (line[i] < '0' || line[i] > '9') return 0;
        st = st * 10 + line[i] - '0';
    }
    return (line[12] == ' ' || line[12] == 0) && st >= 100 && st <= 599 ? st : 0;
}

const char *pf_http_reason(int status)
{
    switch (status) {
    case 100: return "Continue";
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 206: return "Partial Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 303: return "See Other";
    case 304: return "Not Modified";
    case 307: return "Temporary Redirect";
    case 308: return "Permanent Redirect";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 409: return "Conflict";
    case 411: return "Length Required";
    case 412: return "Precondition Failed";
    case 413: return "Content Too Large";
    case 414: return "URI Too Long";
    case 415: return "Unsupported Media Type";
    case 416: return "Range Not Satisfiable";
    case 417: return "Expectation Failed";
    case 421: return "Misdirected Request";
    case 422: return "Unprocessable Content";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    case 505: return "HTTP Version Not Supported";
    default: return "Status";
    }
}

bool pf_http_hop_by_hop(const char *name)
{
    static const char *const hop[] = {"connection", "keep-alive", "proxy-connection", "proxy-authenticate",
                                      "proxy-authorization", "te", "trailer", "transfer-encoding", "upgrade"};
    for (size_t i = 0; i < PF_COUNT(hop); i++)
        if (pf_ieq(name, hop[i])) return true;
    return false;
}

/* ---- chunked bodies ----------------------------------------------------- */
enum { C_SIZE, C_EXT, C_SIZE_LF, C_DATA, C_DATA_CR, C_DATA_LF, C_TRAILER, C_TRAILER_LF, C_DONE };

pf_chunk_result pf_chunked_feed(pf_chunked *d, const char *in, size_t len, size_t *used, char *out,
                                size_t room, size_t *produced)
{
    size_t i = 0;
    *produced = 0;
    while (i < len && d->state != C_DONE) {
        char c = in[i];
        switch (d->state) {
        case C_SIZE: {
            int h = pf_hex_val(c);
            if (h >= 0) {
                if (++d->digits > 15) goto bad;
                d->left = d->left * 16 + (uint64_t)h;
            } else if (d->digits == 0) {
                goto bad;
            } else if (c == ';') {
                d->state = C_EXT;
            } else if (c == '\r') {
                d->state = C_SIZE_LF;
            } else {
                goto bad;
            }
            i++;
            break;
        }
        case C_EXT:
            if (++d->trailer > 4096 || c == '\n') goto bad;
            if (c == '\r') d->state = C_SIZE_LF;
            i++;
            break;
        case C_SIZE_LF:
            if (c != '\n') goto bad;
            d->state = d->left ? C_DATA : C_TRAILER;
            d->line = 0;
            i++;
            break;
        case C_DATA: {
            size_t n = len - i;
            if (n > room - *produced) n = room - *produced;
            if (n > d->left) n = (size_t)d->left;
            if (n == 0) { /* output is full */
                *used = i;
                return PF_CHUNK_MORE;
            }
            memcpy(out + *produced, in + i, n);
            *produced += n;
            i += n;
            d->left -= n;
            if (d->left == 0) d->state = C_DATA_CR;
            break;
        }
        case C_DATA_CR:
            if (c != '\r') goto bad;
            d->state = C_DATA_LF;
            i++;
            break;
        case C_DATA_LF:
            if (c != '\n') goto bad;
            d->state = C_SIZE;
            d->digits = 0;
            i++;
            break;
        case C_TRAILER:
            /* Trailer fields are read and dropped. */
            if (++d->trailer > 8192 || c == '\n') goto bad;
            if (c == '\r') d->state = C_TRAILER_LF;
            else d->line++;
            i++;
            break;
        case C_TRAILER_LF:
            if (c != '\n') goto bad;
            d->state = d->line == 0 ? C_DONE : C_TRAILER;
            d->line = 0;
            i++;
            break;
        default: goto bad;
        }
    }
    *used = i;
    return d->state == C_DONE ? PF_CHUNK_DONE : PF_CHUNK_MORE;
bad:
    *used = i;
    return PF_CHUNK_BAD;
}

/* ---- ranges ------------------------------------------------------------- */
pf_range_result pf_http_parse_range(const char *value, int64_t size, int64_t *start, int64_t *end)
{
    char a[24], b[24];
    int64_t from = 0, to = 0;
    if (!pf_ieq_n(value, "bytes=", 6)) return PF_RANGE_NONE;
    value += 6;
    const char *dash = strchr(value, '-');
    if (!dash || strchr(value, ',')) return PF_RANGE_NONE;
    if (!pf_copy_n(a, sizeof a, value, (size_t)(dash - value)) || !pf_copy(b, sizeof b, dash + 1))
        return PF_RANGE_NONE;
    if (a[0] && !pf_parse_i64(a, 0, INT64_MAX, &from)) return PF_RANGE_NONE;
    if (b[0] && !pf_parse_i64(b, 0, INT64_MAX, &to)) return PF_RANGE_NONE;
    if (!a[0] && !b[0]) return PF_RANGE_NONE;
    if (!a[0]) { /* the last N bytes */
        if (to == 0 || size == 0) return PF_RANGE_UNSATISFIABLE;
        *start = to >= size ? 0 : size - to;
        *end = size - 1;
        return PF_RANGE_OK;
    }
    if (b[0] && to < from) return PF_RANGE_NONE;
    if (from >= size) return PF_RANGE_UNSATISFIABLE;
    *start = from;
    *end = !b[0] || to >= size ? size - 1 : to;
    return PF_RANGE_OK;
}
