/* Port conflicts: who holds a port, and which one could be used instead. */
#ifndef PF_PORTS_H
#define PF_PORTS_H

#include "core/util.h"

bool pf_port_free(uint16_t port);
/* First free port after the given one, or 0. */
uint16_t pf_port_suggest(uint16_t port);
/* An unused loopback port chosen by the system, or 0. */
uint16_t pf_port_any(void);
/* {"name","port","free","ownerPid","ownerName","ours","suggestion"} */
void pf_port_report(pf_buf *out, const char *name, const char *setting, uint16_t port, bool ours);
/* "port 80 is already used by nginx (process 1234)" */
void pf_port_explain(uint16_t port, pf_neterr e, char *out, size_t cap);

#endif
