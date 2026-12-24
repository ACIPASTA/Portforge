/* Static files: conditional requests, ranges, compression, live reload. */
#ifndef PF_STATIC_H
#define PF_STATIC_H

#include "core/server.h"

typedef struct pf_static_opts {
    const char *root;  /* from pf_realpath() */
    const char *index; /* comma-separated, first match wins */
    bool listing;      /* show a directory index when there is no index file */
    bool livereload;   /* inject the reload script into HTML pages */
    int max_age;       /* Cache-Control seconds; 0 means revalidate always */
} pf_static_opts;

typedef enum pf_static_result {
    PF_STATIC_SENT,      /* a response was sent (including errors) */
    PF_STATIC_NOT_FOUND, /* nothing sent: the caller may try something else */
} pf_static_result;

/* url_path must come from pf_path_from_url(). */
pf_static_result pf_static_serve(pf_conn *c, const pf_request *req, const char *url_path,
                                 const pf_static_opts *o);

#define PF_LIVERELOAD_PATH "/.portforge/livereload"
/* Changes whenever a file below root is added, removed or modified. */
uint64_t pf_tree_version(const char *root);

#endif
