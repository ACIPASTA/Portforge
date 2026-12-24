/* HTTP/1.1 message parsing. Pure functions over memory: no sockets, no global
 * state, so every rule can be tested and fuzzed directly. */
#ifndef PF_HTTP_H
#define PF_HTTP_H

#include "core/util.h"

#define PF_MAX_HEADERS 100

typedef enum pf_method {
    PF_GET,
    PF_HEAD,
    PF_POST,
    PF_PUT,
    PF_DELETE,
    PF_OPTIONS,
    PF_PATCH
} pf_method;

typedef struct pf_header {
    char *name, *value;
} pf_header;

typedef struct pf_request {
    pf_method method;
    const char *method_name;
    char *target;  /* as sent, always starts with '/' (or is "*") */
    char *query;   /* part after '?', "" when absent */
    size_t path_len; /* length of the path part of target */
    int minor;     /* HTTP/1.<minor> */
    char host[256]; /* lower case, no port, no trailing dot */
    uint16_t host_port; /* 0 when not given */
    bool keep_alive, chunked, expect_continue;
    int64_t content_length; /* -1 when there is no Content-Length */
    pf_header headers[PF_MAX_HEADERS];
    int header_count;
    char *storage; /* owns every string above */
} pf_request;

/* Offset just past the blank line, or 0 while it has not arrived. *scan keeps
 * the position between calls so slow senders cost linear time only. */
size_t pf_http_head_end(const char *buf, size_t len, size_t *scan);

/* Parses a complete head (including the blank line). Returns 0, or the HTTP
 * status to answer with. Anything ambiguous between implementations is an
 * error: that is what request smuggling lives on. */
int pf_http_parse_request(const char *head, size_t len, pf_request *req);
void pf_request_free(pf_request *req);
const char *pf_request_header(const pf_request *req, const char *name);

/* Splits header lines in place. lenient also accepts bare LF, as CGI output
 * does. Returns the count or -1. */
int pf_http_split_headers(char *text, size_t len, pf_header *out, int max, bool lenient);
bool pf_http_token(const char *s);
bool pf_http_value_ok(const char *s);
const char *pf_http_reason(int status);
/* Headers that belong to one connection and must not be forwarded. */
bool pf_http_hop_by_hop(const char *name);
/* True when a comma-separated header value contains the token. */
bool pf_http_list_has(const char *value, const char *token);

/* True for "10.0.0.1" and "[::1]" as they appear in pf_request.host. */
bool pf_http_host_is_ip(const char *host);

/* Status line of an upstream response ("HTTP/1.1 200 OK"): 0 when malformed. */
int pf_http_parse_status(const char *line, int *minor);

/* ---- chunked bodies ----------------------------------------------------- */
typedef struct pf_chunked {
    int state;
    uint64_t left;
    int digits, trailer, line;
} pf_chunked;
typedef enum pf_chunk_result { PF_CHUNK_MORE, PF_CHUNK_DONE, PF_CHUNK_BAD } pf_chunk_result;
/* Consumes *used bytes of in and appends the payload to out (up to room
 * bytes). */
pf_chunk_result pf_chunked_feed(pf_chunked *d, const char *in, size_t len, size_t *used, char *out,
                                size_t room, size_t *produced);

/* ---- ranges ------------------------------------------------------------- */
typedef enum pf_range_result { PF_RANGE_NONE, PF_RANGE_OK, PF_RANGE_UNSATISFIABLE } pf_range_result;
/* A single byte range. Multiple ranges are answered with the full body, which
 * RFC 9110 allows and which defuses overlapping-range attacks. */
pf_range_result pf_http_parse_range(const char *value, int64_t size, int64_t *start, int64_t *end);

#endif
