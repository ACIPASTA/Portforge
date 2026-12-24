/* Java applications: one supervised JVM per site behind the reverse proxy. */
#ifndef PF_JAVA_H
#define PF_JAVA_H

#include "bridges/proxy.h"
#include "net/config.h"
#include "supervisor/service.h"

typedef struct pf_java pf_java; /* all Java sites */

pf_java *pf_java_create(pf_supervisor *sup);
void pf_java_free(pf_java *j);
/* Starts, restarts or stops JVMs so that they match the enabled Java sites.
 * Applications whose settings did not change keep running. */
void pf_java_configure(pf_java *j, const pf_config *cfg, const char *java, const char *log_dir);
void pf_java_handle(pf_java *j, const char *site, pf_conn *c, const pf_request *req, int timeout_ms);
/* Looks in the setting, runtimes/java, JAVA_HOME and PATH. */
bool pf_java_find(const char *setting, const pf_runtimes *runtimes, char *out, size_t cap);
bool pf_java_version(const char *java, char *out, size_t cap);

#endif
