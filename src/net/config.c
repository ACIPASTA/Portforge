#include "net/config.h"

#include "core/http.h"

#include <string.h>

const char PF_DEFAULT_CONFIG[] =
    "; PortForge configuration. Every change is validated before it is used;\n"
    "; the previous versions are kept in config/history.\n"
    "\n"
    "[server]\n"
    "; local   = only this computer (127.0.0.1)\n"
    "; network = other devices too, but only sites with network = on\n"
    "mode = local\n"
    "http_port = 8080\n"
    "https = on\n"
    "https_port = 8443\n"
    "\n"
    "[admin]\n"
    "bind = 127.0.0.1\n"
    "port = 8088\n"
    "\n"
    "[log]\n"
    "level = info\n"
    "format = json\n"
    "\n"
    "[php]\n"
    "enabled = on\n"
    "workers = 4\n"
    "\n"
    "[database]\n"
    "autostart = off\n"
    "port = 3306\n"
    "backup_hours = 24\n"
    "backup_keep = 7\n"
    "\n"
    "[site:default]\n"
    "domains = localhost\n"
    "root = sites/default\n"
    "runtime = php\n"
    "network = off\n";

static const char *const RUNTIMES[] = {"static", "php", "java", "proxy"};
const char *pf_runtime_name(pf_runtime r) { return RUNTIMES[r]; }

bool pf_runtime_parse(const char *s, pf_runtime *out)
{
    for (size_t i = 0; i < PF_COUNT(RUNTIMES); i++)
        if (pf_ieq(s, RUNTIMES[i])) {
            *out = (pf_runtime)i;
            return true;
        }
    return false;
}

bool pf_domain_ok(const char *d)
{
    uint8_t ip[16];
    size_t n = strlen(d), label = 0;
    if (n == 0 || n > 253) return false;
    if (pf_parse_ip(d, ip) == 4) return true;
    if (pf_starts(d, "*.")) {
        d += 2;
        if (!strchr(d, '.')) return false; /* "*.com" would catch everything */
    }
    for (; *d; d++) {
        bool alnum = (*d >= 'a' && *d <= 'z') || (*d >= '0' && *d <= '9');
        if (*d == '.') {
            if (label == 0 || d[-1] == '-' || !d[1]) return false;
            label = 0;
        } else if (alnum || (*d == '-' && label > 0) || *d == '_') {
            if (++label > 63) return false;
        } else {
            return false;
        }
    }
    return label > 0 && d[-1] != '-';
}

bool pf_site_name_ok(const char *name)
{
    size_t n = strlen(name);
    if (n == 0 || n > 40) return false;
    for (; *name; name++)
        if (!((*name >= 'a' && *name <= 'z') || (*name >= '0' && *name <= '9') || *name == '-' || *name == '_'))
            return false;
    return true;
}

/* ---- reading ---------------------------------------------------------------- */
typedef struct reader {
    const pf_ini *ini;
    const char *section;
    pf_buf *problems;
} reader;

static void problem(reader *r, const char *key, const char *what)
{
    pf_buf_printf(r->problems, "[%s] %s: %s\n", r->section, key, what);
}

static void get_str(reader *r, const char *key, char *out, size_t cap, const char *def)
{
    const char *v = pf_ini_get(r->ini, r->section, key);
    if (!pf_copy(out, cap, v ? v : def)) problem(r, key, "value is too long");
}

static void get_bool(reader *r, const char *key, bool *out, bool def)
{
    const char *v = pf_ini_get(r->ini, r->section, key);
    *out = def;
    if (v && !pf_parse_bool(v, out)) problem(r, key, "expected on or off");
}

static int64_t get_int(reader *r, const char *key, int64_t def, int64_t min, int64_t max)
{
    const char *v = pf_ini_get(r->ini, r->section, key);
    int64_t n = def;
    if (v && !pf_parse_i64(v, min, max, &n)) {
        char msg[96];
        pf_fmt(msg, sizeof msg, "expected a number from %lld to %lld", (long long)min, (long long)max);
        problem(r, key, msg);
        return def;
    }
    return n;
}

typedef struct domain_check {
    reader *r;
    const pf_config *cfg;
    const pf_site *self;
    int count;
} domain_check;

typedef struct dup {
    const char *want;
    bool hit;
} dup;

static void same_domain(void *ctx, const char *d)
{
    dup *x = ctx;
    if (strcmp(d, x->want) == 0) x->hit = true;
}

static void check_domain(void *ctx, const char *d)
{
    domain_check *k = ctx;
    char msg[400];
    k->count++;
    if (!pf_domain_ok(d)) {
        pf_fmt(msg, sizeof msg, "\"%s\" is not a valid domain name", d);
        problem(k->r, "domains", msg);
        return;
    }
    for (int i = 0; i < k->cfg->site_count; i++) {
        dup x = {d, false};
        pf_each_item(k->cfg->sites[i].domains, same_domain, &x);
        if (x.hit) {
            pf_fmt(msg, sizeof msg, "\"%s\" is already used by site \"%s\"", d, k->cfg->sites[i].name);
            problem(k->r, "domains", msg);
        }
    }
}

static void read_site(pf_config *cfg, reader *r, const char *name)
{
    char rt[32];
    pf_site *s = &cfg->sites[cfg->site_count];
    memset(s, 0, sizeof *s);
    if (!pf_site_name_ok(name)) {
        problem(r, "name", "use up to 40 of a-z, 0-9, - and _");
        return;
    }
    pf_copy(s->name, sizeof s->name, name);
    get_str(r, "domains", s->domains, sizeof s->domains, "");
    pf_lower(s->domains);
    domain_check k = {r, cfg, s, 0};
    pf_each_item(s->domains, check_domain, &k);
    if (k.count == 0) problem(r, "domains", "at least one domain is needed");
    get_str(r, "root", s->root, sizeof s->root, "");
    get_str(r, "runtime", rt, sizeof rt, "static");
    if (!pf_runtime_parse(rt, &s->runtime)) problem(r, "runtime", "expected static, php, java or proxy");
    get_bool(r, "enabled", &s->enabled, true);
    get_bool(r, "network", &s->network, false);
    get_bool(r, "https", &s->https, true);
    get_bool(r, "force_https", &s->force_https, false);
    get_bool(r, "listing", &s->listing, false);
    get_bool(r, "livereload", &s->livereload, false);
    get_str(r, "index", s->index, sizeof s->index,
            s->runtime == PF_RT_PHP ? "index.php, index.html" : "index.html, index.htm");
    if (!pf_trim(s->index)[0]) pf_copy(s->index, sizeof s->index, "index.html");
    get_str(r, "fallback", s->fallback, sizeof s->fallback, "");
    get_str(r, "cert", s->cert, sizeof s->cert, "");
    get_str(r, "key", s->key, sizeof s->key, "");
    get_str(r, "jar", s->jar, sizeof s->jar, "");
    get_str(r, "java_args", s->java_args, sizeof s->java_args, "");
    get_str(r, "app_args", s->app_args, sizeof s->app_args, "");
    get_str(r, "health_path", s->health_path, sizeof s->health_path, "");
    get_str(r, "stop_path", s->stop_path, sizeof s->stop_path, "");
    get_str(r, "upstream", s->upstream, sizeof s->upstream, "");

    if ((s->runtime == PF_RT_STATIC || s->runtime == PF_RT_PHP) && !s->root[0])
        problem(r, "root", "a folder is needed");
    if (s->runtime == PF_RT_JAVA && !s->jar[0]) problem(r, "jar", "a .jar file is needed");
    if (s->runtime == PF_RT_PROXY && !pf_starts(s->upstream, "http://"))
        problem(r, "upstream", "expected http://host:port");
    if ((s->cert[0] != 0) != (s->key[0] != 0)) problem(r, "cert", "cert and key must be set together");
    if (s->fallback[0] && s->fallback[0] != '/') problem(r, "fallback", "must start with /");
    if (s->health_path[0] && s->health_path[0] != '/') problem(r, "health_path", "must start with /");
    if (s->stop_path[0] && s->stop_path[0] != '/') problem(r, "stop_path", "must start with /");
    cfg->site_count++;
}

static const char *const KNOWN[][20] = {
    {"server", "mode", "bind", "http_port", "https", "https_port", "workers", "max_body_mb", "request_timeout",
     "default_site", NULL},
    {"admin", "bind", "port", "password_hash", NULL},
    {"log", "level", "format", NULL},
    {"php", "enabled", "php_cgi", "fastcgi", "mode", "workers", "max_requests", "memory_mb", NULL},
    {"java", "java", "memory_mb", NULL},
    {"database", "autostart", "dir", "port", "backup_hours", "backup_keep", "stop_timeout", NULL},
    {"site:", "domains", "root", "runtime", "enabled", "network", "https", "force_https", "listing",
     "livereload", "index", "fallback", "cert", "key", "jar", "java_args", "app_args", "health_path"},
};

/* A mistyped key silently falling back to a default is hard to debug, and for
 * keys like "network" it matters for security. */
static void reject_unknown(const pf_ini *ini, pf_buf *problems)
{
    for (size_t i = 0; i < ini->count; i++) {
        const pf_ini_line *l = &ini->lines[i];
        if (!l->key) continue;
        bool section = false, key = false;
        for (size_t k = 0; k < PF_COUNT(KNOWN); k++) {
            bool site = strcmp(KNOWN[k][0], "site:") == 0;
            if (site ? !pf_starts(l->section, "site:") : strcmp(l->section, KNOWN[k][0]) != 0) continue;
            section = true;
            for (size_t j = 1; j < PF_COUNT(KNOWN[k]) && KNOWN[k][j]; j++)
                if (pf_ieq(l->key, KNOWN[k][j])) key = true;
            if (site && (pf_ieq(l->key, "stop_path") || pf_ieq(l->key, "upstream"))) key = true;
        }
        if (!section) pf_buf_printf(problems, "line %d: unknown section [%s]\n", l->number, l->section);
        else if (!key) pf_buf_printf(problems, "line %d: unknown key \"%s\" in [%s]\n", l->number, l->key, l->section);
    }
}

bool pf_config_from_ini(pf_config *cfg, const pf_ini *ini, pf_buf *problems)
{
    char word[256];
    uint8_t ip[16];
    size_t before = problems->len;
    memset(cfg, 0, sizeof *cfg);
    reject_unknown(ini, problems);

    reader r = {ini, "server", problems};
    get_str(&r, "mode", word, sizeof word, "local");
    cfg->lan = pf_ieq(word, "network");
    if (!cfg->lan && !pf_ieq(word, "local")) problem(&r, "mode", "expected local or network");
    get_str(&r, "bind", cfg->lan_bind, sizeof cfg->lan_bind, "0.0.0.0");
    if (!pf_parse_ip(cfg->lan_bind, ip)) problem(&r, "bind", "expected an IP address");
    cfg->http_port = (uint16_t)get_int(&r, "http_port", 8080, 1, 65535);
    cfg->https_port = (uint16_t)get_int(&r, "https_port", 8443, 1, 65535);
    get_bool(&r, "https", &cfg->https, true);
    cfg->workers = (int)get_int(&r, "workers", 0, 0, 512);
    cfg->max_body = get_int(&r, "max_body_mb", 64, 1, 65536) * 1024 * 1024;
    cfg->request_timeout_s = (int)get_int(&r, "request_timeout", 60, 1, 86400);
    get_str(&r, "default_site", cfg->default_site, sizeof cfg->default_site, "");

    r.section = "admin";
    get_str(&r, "bind", cfg->admin_bind, sizeof cfg->admin_bind, "127.0.0.1");
    cfg->admin_port = (uint16_t)get_int(&r, "port", 8088, 1, 65535);
    get_str(&r, "password_hash", cfg->admin_password, sizeof cfg->admin_password, "");
    if (!pf_parse_ip(cfg->admin_bind, ip)) problem(&r, "bind", "expected an IP address");
    else if (!pf_starts(cfg->admin_bind, "127.") && strcmp(cfg->admin_bind, "::1") != 0 && !cfg->admin_password[0])
        problem(&r, "bind", "the panel may only leave this computer once a password is set");

    r.section = "log";
    get_str(&r, "level", word, sizeof word, "info");
    if (!pf_level_parse(word, &cfg->log_level)) problem(&r, "level", "expected debug, info, warn or error");
    get_str(&r, "format", word, sizeof word, "json");
    cfg->log_json = pf_ieq(word, "json");
    if (!cfg->log_json && !pf_ieq(word, "plain")) problem(&r, "format", "expected json or plain");

    r.section = "php";
    get_bool(&r, "enabled", &cfg->php_enabled, true);
    get_str(&r, "php_cgi", cfg->php_cgi, sizeof cfg->php_cgi, "");
    get_str(&r, "fastcgi", cfg->php_fastcgi, sizeof cfg->php_fastcgi, "");
    get_str(&r, "mode", word, sizeof word, "fastcgi");
    cfg->php_cgi_mode = pf_ieq(word, "cgi");
    if (!cfg->php_cgi_mode && !pf_ieq(word, "fastcgi")) problem(&r, "mode", "expected fastcgi or cgi");
    cfg->php_workers = (int)get_int(&r, "workers", 4, 1, 64);
    cfg->php_max_requests = (int)get_int(&r, "max_requests", 500, 1, 1000000);
    cfg->php_memory_mb = (int)get_int(&r, "memory_mb", 512, 0, 65536);

    r.section = "java";
    get_str(&r, "java", cfg->java, sizeof cfg->java, "");
    cfg->java_memory_mb = (int)get_int(&r, "memory_mb", 1024, 0, 1048576);

    r.section = "database";
    get_bool(&r, "autostart", &cfg->db_enabled, false);
    get_str(&r, "dir", cfg->db_dir, sizeof cfg->db_dir, "");
    cfg->db_port = (uint16_t)get_int(&r, "port", 3306, 1, 65535);
    cfg->db_backup_hours = (int)get_int(&r, "backup_hours", 24, 0, 8760);
    cfg->db_backup_keep = (int)get_int(&r, "backup_keep", 7, 1, 1000);
    cfg->db_stop_timeout_s = (int)get_int(&r, "stop_timeout", 120, 5, 3600);

    uint16_t ports[4] = {cfg->http_port, cfg->admin_port, cfg->db_port, cfg->https ? cfg->https_port : (uint16_t)0};
    for (int a = 0; a < 4; a++)
        for (int b = a + 1; b < 4; b++)
            if (ports[a] && ports[a] == ports[b])
                pf_buf_printf(problems, "port %u is used for two different services\n", (unsigned)ports[a]);

    for (size_t i = 0; i < ini->count; i++) {
        const pf_ini_line *l = &ini->lines[i];
        if (!l->header || !pf_starts(l->section, "site:")) continue;
        r.section = l->section;
        bool again = false;
        for (size_t k = 0; k < i; k++)
            if (ini->lines[k].header && strcmp(ini->lines[k].section, l->section) == 0) again = true;
        if (again) {
            problem(&r, "section", "defined twice");
        } else if (cfg->site_count == PF_MAX_SITES) {
            problem(&r, "section", "too many sites (the limit is 64)");
            break;
        } else {
            read_site(cfg, &r, l->section + 5);
        }
    }
    if (cfg->default_site[0]) {
        bool found = false;
        for (int i = 0; i < cfg->site_count; i++) found |= strcmp(cfg->sites[i].name, cfg->default_site) == 0;
        r.section = "server";
        if (!found) problem(&r, "default_site", "there is no site with this name");
    }
    return problems->len == before && !problems->failed;
}

bool pf_config_parse(pf_config *cfg, const char *text, size_t len, pf_buf *problems)
{
    pf_ini ini;
    char err[256];
    if (!pf_ini_parse(&ini, text, len, err, sizeof err)) {
        pf_buf_printf(problems, "%s\n", err);
        return false;
    }
    bool ok = pf_config_from_ini(cfg, &ini, problems);
    pf_ini_free(&ini);
    return ok;
}

/* ---- routing ------------------------------------------------------------------ */
typedef struct route {
    const char *host;
    size_t best; /* length of the match; exact beats every wildcard */
} route;

static void try_domain(void *ctx, const char *d)
{
    route *r = ctx;
    if (strcmp(d, r->host) == 0) {
        r->best = 1000;
    } else if (d[0] == '*') {
        size_t n = strlen(d + 1), h = strlen(r->host);
        if (h > n && strcmp(r->host + h - n, d + 1) == 0 && n > r->best) r->best = n;
    }
}

/* Names that always mean this machine. Anything else could be a public page
 * that points its own domain here to read local sites (DNS rebinding). */
static bool direct(const char *host)
{
    return !*host || strcmp(host, "localhost") == 0 || pf_ends_i(host, ".localhost") || pf_http_host_is_ip(host);
}

const pf_site *pf_config_route(const pf_config *cfg, const char *host)
{
    const pf_site *best = NULL, *def = NULL;
    size_t score = 0;
    for (int i = 0; i < cfg->site_count; i++) {
        const pf_site *s = &cfg->sites[i];
        if (!s->enabled) continue;
        if (!def || strcmp(s->name, cfg->default_site) == 0) def = s;
        route r = {host, 0};
        pf_each_item(s->domains, try_domain, &r);
        if (r.best > score) {
            score = r.best;
            best = s;
        }
    }
    if (best) return best;
    return cfg->default_site[0] || direct(host) ? def : NULL;
}
