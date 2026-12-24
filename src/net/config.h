/* portforge.ini: typed settings, sites (virtual hosts) and their validation. */
#ifndef PF_CONFIG_H
#define PF_CONFIG_H

#include "core/ini.h"
#include "debug/log.h"

#define PF_MAX_SITES 64

typedef enum pf_runtime { PF_RT_STATIC, PF_RT_PHP, PF_RT_JAVA, PF_RT_PROXY } pf_runtime;

typedef struct pf_site {
    char name[64];     /* [site:name] */
    char domains[1024]; /* comma-separated, lower case; "*.x" allowed */
    char root[PF_PATH_MAX];
    pf_runtime runtime;
    bool enabled;
    bool network;    /* also answer clients that are not on this machine */
    bool https;      /* serve on the HTTPS port too */
    bool force_https;
    bool listing, livereload;
    char index[256];
    char fallback[256]; /* URL path used when nothing matches ("/index.php") */
    char cert[PF_PATH_MAX], key[PF_PATH_MAX]; /* empty: local certificate */
    /* java */
    char jar[PF_PATH_MAX];
    char java_args[512], app_args[512]; /* "{port}" is replaced */
    char health_path[256], stop_path[256];
    /* proxy */
    char upstream[256]; /* http://host:port */
} pf_site;

typedef struct pf_config {
    /* [server] */
    bool lan;             /* mode = local | network */
    char lan_bind[46];    /* address used in network mode */
    uint16_t http_port, https_port;
    bool https;
    int workers;          /* 0 = automatic */
    int64_t max_body;
    int request_timeout_s;
    char default_site[64];
    /* [admin] */
    char admin_bind[46];
    uint16_t admin_port;
    char admin_password[256]; /* pbkdf2 hash, "" = none */
    /* [log] */
    pf_level log_level;
    bool log_json;
    /* [php] */
    bool php_enabled;
    char php_cgi[PF_PATH_MAX]; /* "" = search runtimes/ and PATH */
    char php_fastcgi[256];     /* external pool: host:port or unix:/path */
    bool php_cgi_mode;         /* one process per request, no pool */
    int php_workers, php_max_requests, php_memory_mb;
    /* [java] */
    char java[PF_PATH_MAX];
    int java_memory_mb;
    /* [database] */
    bool db_enabled;           /* start together with PortForge */
    char db_dir[PF_PATH_MAX];  /* MariaDB/MySQL installation, "" = search */
    uint16_t db_port;
    int db_backup_hours, db_backup_keep;
    int db_stop_timeout_s;

    pf_site sites[PF_MAX_SITES];
    int site_count;
} pf_config;

/* Reports every problem at once, one per line. */
bool pf_config_from_ini(pf_config *cfg, const pf_ini *ini, pf_buf *problems);
bool pf_config_parse(pf_config *cfg, const char *text, size_t len, pf_buf *problems);
const char *pf_runtime_name(pf_runtime r);
bool pf_runtime_parse(const char *s, pf_runtime *out);
bool pf_domain_ok(const char *d);
bool pf_site_name_ok(const char *name);

/* The site for a Host value: exact name, then the longest wildcard. localhost
 * and IP addresses fall back to the default (or first) site; unknown domains
 * only do when default_site is set. NULL when nothing fits. */
const pf_site *pf_config_route(const pf_config *cfg, const char *host);
/* Written to a new home directory. */
extern const char PF_DEFAULT_CONFIG[];

#endif
