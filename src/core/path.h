/* Turning untrusted URL paths into safe file paths. */
#ifndef PF_PATH_H
#define PF_PATH_H

#include "core/util.h"

/* Decodes and normalises a request path ("/a/%62/../c" -> "/a/c").
 *
 * Fails on anything that could mean something else to the file system than it
 * does to us: malformed or double-encoded separators, NUL and control
 * characters, backslashes, "..", drive letters and NTFS alternate data streams
 * (':'), names ending in a dot or blank, 8.3 short names, and DOS devices. The
 * rules are the same on every platform so a project behaves identically
 * everywhere. */
bool pf_path_from_url(const char *raw, size_t len, char *out, size_t cap);

/* True for paths that must never be served: dotfiles (except /.well-known/),
 * and common secret or backup files that end up in web roots by accident. */
bool pf_path_is_hidden(const char *url_path);

/* True when child is root itself or lies below it. Both must be real paths. */
bool pf_path_inside(const char *root, const char *child);

/* Opens root + url_path and verifies on the open handle that the file really
 * is inside root, so symlinks and junctions cannot lead out. root_real must
 * come from pf_realpath(). real receives the file's true path. */
pf_file pf_path_open(const char *root_real, const char *url_path, char *real, size_t real_cap);

#endif
