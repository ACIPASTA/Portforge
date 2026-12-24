/* Configuration files with versions: every save keeps what was there before. */
#ifndef PF_CONFSTORE_H
#define PF_CONFSTORE_H

#include "core/util.h"

#define PF_CONF_MAX (1024 * 1024)
#define PF_CONF_VERSIONS 30

/* Puts the current content of path into history_dir. True when there is
 * nothing to keep. */
bool pf_conf_archive(const char *path, const char *history_dir);
/* Archives, then replaces the file atomically. */
bool pf_conf_save(const char *path, const char *history_dir, const char *text, size_t len);
/* [{"version","time","size"}], newest first. */
void pf_conf_versions_json(const char *path, const char *history_dir, pf_buf *out);
bool pf_conf_read_version(const char *path, const char *history_dir, const char *version, pf_buf *out);

#endif
