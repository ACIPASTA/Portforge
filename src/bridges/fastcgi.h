/* FastCGI 1.0 wire format (responder role), independent of any socket. */
#ifndef PF_FASTCGI_H
#define PF_FASTCGI_H

#include "core/util.h"

enum {
    PF_FCGI_BEGIN = 1,
    PF_FCGI_ABORT = 2,
    PF_FCGI_END = 3,
    PF_FCGI_PARAMS = 4,
    PF_FCGI_STDIN = 5,
    PF_FCGI_STDOUT = 6,
    PF_FCGI_STDERR = 7
};
#define PF_FCGI_ID 1

void pf_fcgi_begin(pf_buf *out);
/* Encodes one name-value pair; collect them, then send as a PARAMS stream. */
bool pf_fcgi_pair(pf_buf *pairs, const char *name, const char *value);
/* Splits data into records. len 0 writes the empty record that ends a stream. */
void pf_fcgi_stream(pf_buf *out, int type, const void *data, size_t len);

typedef struct pf_fcgi_parser {
    uint8_t head[8];
    int have;
    size_t left, pad;
    uint8_t end[8];
    size_t end_have;
    bool ended, bad;
    uint32_t app_status;
    int protocol_status; /* 0 = request complete */
} pf_fcgi_parser;

/* Called with pieces of stdout and stderr in order. */
typedef void (*pf_fcgi_sink)(void *ctx, int type, const char *data, size_t len);
/* Accepts input split at any byte. False when the peer broke the protocol. */
bool pf_fcgi_feed(pf_fcgi_parser *p, const void *data, size_t len, pf_fcgi_sink sink, void *ctx);

#endif
