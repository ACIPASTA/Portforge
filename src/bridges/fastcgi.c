#include "bridges/fastcgi.h"

#include <string.h>

static void record(pf_buf *out, int type, const void *data, size_t len)
{
    size_t pad = (8 - len % 8) % 8;
    char h[8] = {1, (char)type, 0, PF_FCGI_ID, (char)(len >> 8), (char)(len & 0xff), (char)pad, 0};
    pf_buf_put(out, h, sizeof h);
    pf_buf_put(out, data, len);
    pf_buf_put(out, "\0\0\0\0\0\0\0", pad);
}

void pf_fcgi_begin(pf_buf *out)
{
    /* role 1 = responder, flags 0 = close the connection afterwards */
    static const char body[8] = {0, 1, 0, 0, 0, 0, 0, 0};
    record(out, PF_FCGI_BEGIN, body, sizeof body);
}

static void length(pf_buf *b, size_t n)
{
    if (n < 128) {
        pf_buf_putc(b, (char)n);
    } else {
        char v[4] = {(char)((n >> 24) | 0x80), (char)(n >> 16), (char)(n >> 8), (char)n};
        pf_buf_put(b, v, 4);
    }
}

bool pf_fcgi_pair(pf_buf *b, const char *name, const char *value)
{
    size_t n = strlen(name), v = strlen(value);
    if (n > 0x7fffffff || v > 0x7fffffff) return false;
    length(b, n);
    length(b, v);
    pf_buf_put(b, name, n);
    return pf_buf_put(b, value, v);
}

void pf_fcgi_stream(pf_buf *out, int type, const void *data, size_t len)
{
    const char *p = data;
    if (len == 0) {
        record(out, type, "", 0);
        return;
    }
    while (len > 0) {
        size_t n = len > 65528 ? 65528 : len; /* a multiple of 8: no padding */
        record(out, type, p, n);
        p += n;
        len -= n;
    }
}

bool pf_fcgi_feed(pf_fcgi_parser *p, const void *data, size_t len, pf_fcgi_sink sink, void *ctx)
{
    const char *in = data;
    while (len > 0 && !p->bad && !p->ended) {
        if (p->have < 8) {
            p->head[p->have++] = (uint8_t)*in++;
            len--;
            if (p->have < 8) continue;
            p->left = (size_t)p->head[4] << 8 | p->head[5];
            p->pad = p->head[6];
            if (p->head[0] != 1) p->bad = true;
        } else if (p->left > 0) {
            size_t n = len < p->left ? len : p->left;
            int type = p->head[1];
            if ((type == PF_FCGI_STDOUT || type == PF_FCGI_STDERR) && p->head[2] == 0 && p->head[3] == PF_FCGI_ID) {
                sink(ctx, type, in, n);
            } else if (type == PF_FCGI_END) {
                size_t k = n < 8 - p->end_have ? n : 8 - p->end_have;
                memcpy(p->end + p->end_have, in, k);
                p->end_have += k;
            } /* anything else, e.g. management records, is skipped */
            in += n;
            len -= n;
            p->left -= n;
        } else {
            size_t n = len < p->pad ? len : p->pad;
            in += n;
            len -= n;
            p->pad -= n;
        }
        if (p->have == 8 && p->left == 0) {
            if (p->head[1] == PF_FCGI_END) {
                /* No need to wait for its padding. */
                if (p->end_have < 8) {
                    p->bad = true;
                } else {
                    p->app_status = (uint32_t)p->end[0] << 24 | (uint32_t)p->end[1] << 16 |
                                    (uint32_t)p->end[2] << 8 | p->end[3];
                    p->protocol_status = p->end[4];
                    p->ended = true;
                }
            } else if (p->pad == 0) {
                p->have = 0;
            }
        }
    }
    return !p->bad;
}
