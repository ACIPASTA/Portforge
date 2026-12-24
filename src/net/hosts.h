/* The system's hosts file: PortForge only ever touches its own marked block. */
#ifndef PF_HOSTS_H
#define PF_HOSTS_H

#include "net/config.h"

/* Only names that can never be a real internet domain (project.local, x.test)
 * belong in the hosts file; redirecting a public name would break it. */
bool pf_hosts_wanted(const char *domain);
/* The new content for old, with a block for names (comma-separated). Every
 * other line stays byte for byte. No names: the block disappears. */
void pf_hosts_render(const char *old, size_t len, const char *names, pf_buf *out);
/* All names from the configuration that need an entry, comma-separated. */
void pf_hosts_names(const pf_config *cfg, pf_buf *out);

typedef enum pf_hosts_result { PF_HOSTS_OK, PF_HOSTS_UNCHANGED, PF_HOSTS_DENIED, PF_HOSTS_FAILED } pf_hosts_result;
/* Saves a copy in backup_dir, then replaces the file. */
pf_hosts_result pf_hosts_apply(const char *path, const char *backup_dir, const char *names, char *err, size_t err_len);
/* True when the file already contains exactly the block for names. */
bool pf_hosts_current(const char *path, const char *names);

#endif
