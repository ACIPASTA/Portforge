/* Talks to a running PortForge from the command line and the tray. */
#ifndef PF_CLIENT_H
#define PF_CLIENT_H

#include "core/util.h"

/* Address of the control panel; false when nothing is running. */
bool pf_client_url(const char *home, char *out, size_t cap);
/* body NULL: GET, otherwise POST with this JSON. The answer goes to out.
 * status is 0 when PortForge is not running. */
bool pf_client_call(const char *home, const char *path, const char *body, int timeout_ms, int *status, pf_buf *out);

#endif
