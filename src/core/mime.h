#ifndef PF_MIME_H
#define PF_MIME_H

#include <stdbool.h>

/* Never NULL; unknown types are application/octet-stream. */
const char *pf_mime_type(const char *path);
/* Text-like types that shrink well. */
bool pf_mime_compressible(const char *mime);

#endif
