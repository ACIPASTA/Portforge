#ifndef PF_GZIP_H
#define PF_GZIP_H

#include "core/util.h"

/* Appends a complete gzip member. A compact LZ77 + fixed Huffman encoder:
 * fast, dependency-free, and typically 3-4x smaller for HTML, CSS and JS. */
bool pf_gzip(const void *data, size_t len, pf_buf *out);

#endif
