#include "core/gzip.h"

#include <stdlib.h>
#include <string.h>

#define WINDOW 32768u
#define HASH_SIZE 32768u
#define MIN_MATCH 3u
#define MAX_MATCH 258u
#define MAX_CHAIN 48

typedef struct bits {
    pf_buf *out;
    uint32_t acc;
    unsigned n;
} bits;

static void put_bits(bits *b, uint32_t v, unsigned n)
{
    b->acc |= v << b->n;
    b->n += n;
    while (b->n >= 8) {
        pf_buf_putc(b->out, (char)(b->acc & 0xff));
        b->acc >>= 8;
        b->n -= 8;
    }
}

/* Huffman codes go most significant bit first. */
static void put_code(bits *b, uint32_t code, unsigned n)
{
    uint32_t r = 0;
    for (unsigned i = 0; i < n; i++) r |= ((code >> i) & 1u) << (n - 1 - i);
    put_bits(b, r, n);
}

static void put_symbol(bits *b, unsigned s)
{
    if (s < 144) put_code(b, 0x30 + s, 8);
    else if (s < 256) put_code(b, 0x190 + s - 144, 9);
    else if (s < 280) put_code(b, s - 256, 7);
    else put_code(b, 0xC0 + s - 280, 8);
}

static const uint16_t LEN_BASE[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                      31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t LEN_EXTRA[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                      2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t DIST_BASE[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
                                       33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
                                       1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t DIST_EXTRA[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                       6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static void put_match(bits *b, unsigned len, unsigned dist)
{
    unsigned i = 28, d = 29;
    while (LEN_BASE[i] > len) i--;
    put_symbol(b, 257 + i);
    put_bits(b, len - LEN_BASE[i], LEN_EXTRA[i]);
    while (DIST_BASE[d] > dist) d--;
    put_code(b, d, 5);
    put_bits(b, dist - DIST_BASE[d], DIST_EXTRA[d]);
}

static uint32_t hash3(const uint8_t *p)
{
    return (((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16) * 2654435761u) >> 17;
}

static void put_le32(pf_buf *out, uint32_t v)
{
    char b[4] = {(char)v, (char)(v >> 8), (char)(v >> 16), (char)(v >> 24)};
    pf_buf_put(out, b, 4);
}

bool pf_gzip(const void *data, size_t len, pf_buf *out)
{
    static const char header[10] = {0x1f, (char)0x8b, 8, 0, 0, 0, 0, 0, 0, (char)0xff};
    const uint8_t *in = data;
    bits b = {out, 0, 0};
    if (len > 0x7fffffff) return false;
    /* Positions are stored + 1 so that zero means "none". */
    uint32_t *head = calloc(HASH_SIZE + WINDOW, sizeof *head);
    if (!head) return false;
    uint32_t *prev = head + HASH_SIZE;

    pf_buf_put(out, header, sizeof header);
    put_bits(&b, 1, 1); /* final block */
    put_bits(&b, 1, 2); /* fixed Huffman */
    for (size_t i = 0; i < len;) {
        unsigned best = 0, best_dist = 0;
        if (len - i >= MIN_MATCH) {
            uint32_t h = hash3(in + i), cand = head[h];
            size_t limit = len - i < MAX_MATCH ? len - i : MAX_MATCH;
            for (int chain = 0; cand && chain < MAX_CHAIN; chain++) {
                size_t pos = cand - 1, dist = i - pos;
                if (dist > WINDOW - 1) break;
                if (best == 0 || in[pos + best] == in[i + best]) {
                    unsigned k = 0;
                    while (k < limit && in[pos + k] == in[i + k]) k++;
                    if (k > best) {
                        best = k;
                        best_dist = (unsigned)dist;
                        if (k == limit) break;
                    }
                }
                uint32_t older = prev[pos % WINDOW];
                if (older >= cand) break; /* overwritten slot */
                cand = older;
            }
        }
        unsigned step = best >= MIN_MATCH ? best : 1;
        if (step > 1) put_match(&b, best, best_dist);
        else put_symbol(&b, in[i]);
        for (unsigned k = 0; k < step; k++, i++) {
            if (len - i < MIN_MATCH) continue;
            uint32_t h = hash3(in + i);
            prev[i % WINDOW] = head[h];
            head[h] = (uint32_t)i + 1;
        }
    }
    put_symbol(&b, 256);
    if (b.n) put_bits(&b, 0, 8 - b.n);
    put_le32(out, pf_crc32(0, data, len));
    put_le32(out, (uint32_t)len);
    free(head);
    return !out->failed;
}
