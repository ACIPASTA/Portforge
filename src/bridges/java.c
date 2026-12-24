#include "bridges/java.h"

#include "debug/log.h"
#include "supervisor/ports.h"

#include <stdlib.h>
#include <string.h>

typedef struct app {
    struct pf_java *owner;
    pf_service *svc;
    char site[64], java[PF_PATH_MAX], jar[PF_PATH_MAX];
    char java_args[512], app_args[512], health_path[256], stop_path[256];
    char log[PF_PATH_MAX];
    int memory_mb;
    uint16_t port;
    int users; /* requests in progress */
} app;

struct pf_java {
    pf_supervisor *sup;
    pf_mutex lock;
    app *apps[PF_MAX_SITES];
    int count;
};

static uint16_t port_of(app *a)
{
    pf_mutex_lock(&a->owner->lock);
    uint16_t p = a->port;
    pf_mutex_unlock(&a->owner->lock);
    return p;
}

static bool with_port(const char *in, uint16_t port, char *out, size_t cap)
{
    char num[8];
    pf_fmt(num, sizeof num, "%u", (unsigned)port);
    out[0] = 0;
    for (;;) {
        const char *p = strstr(in, "{port}");
        size_t n = p ? (size_t)(p - in) : strlen(in), have = strlen(out);
        if (have + n + 8 > cap) return false;
        memcpy(out + have, in, n);
        out[have + n] = 0;
        if (!p) return true;
        pf_append(out, cap, num);
        in = p + 6;
    }
}

static bool prepare(void *ctx, pf_cmd *cmd, char *err, size_t err_len)
{
    app *a = ctx;
    char args[1024];
    uint16_t port = pf_port_any();
    if (!a->java[0]) {
        pf_fmt(err, err_len, "Java was not found; set java in the [java] section");
        return false;
    }
    if (!pf_exists(a->jar)) {
        pf_fmt(err, err_len, "%s does not exist", a->jar);
        return false;
    }
    if (!port) {
        pf_fmt(err, err_len, "no free local port");
        return false;
    }
    pf_mutex_lock(&a->owner->lock);
    a->port = port;
    pf_mutex_unlock(&a->owner->lock);
    pf_cmd_arg(cmd, a->java);
    pf_cmd_argf(cmd, "-Dserver.port=%u", (unsigned)port); /* Spring Boot */
    pf_cmd_arg(cmd, "-Dserver.address=127.0.0.1");
    if (!with_port(a->java_args, port, args, sizeof args)) cmd->failed = true;
    pf_cmd_split(cmd, args);
    pf_cmd_arg(cmd, "-jar");
    pf_cmd_arg(cmd, a->jar);
    if (!with_port(a->app_args, port, args, sizeof args)) cmd->failed = true;
    pf_cmd_split(cmd, args);
    pf_cmd_envf(cmd, "PORT=%u", (unsigned)port);
    pf_cmd_envf(cmd, "SERVER_PORT=%u", (unsigned)port);
    pf_dirname(a->jar, cmd->cwd, sizeof cmd->cwd);
    return true;
}

static int health(void *ctx, int64_t pid)
{
    app *a = ctx;
    uint16_t port = port_of(a);
    (void)pid;
    if (!a->health_path[0]) return pf_port_listening(port) ? 1 : 0;
    int st = pf_http_probe("GET", "127.0.0.1", port, a->health_path, 3000);
    return st >= 200 && st < 400 ? 1 : 0;
}

static bool stop(void *ctx, pf_proc *p)
{
    app *a = ctx;
    if (a->stop_path[0]) {
        int st = pf_http_probe("POST", "127.0.0.1", port_of(a), a->stop_path, 3000);
        if (st >= 200 && st < 300) return true;
    }
    return pf_proc_request_stop(p); /* SIGTERM runs the JVM's shutdown hooks */
}

pf_java *pf_java_create(pf_supervisor *sup)
{
    pf_java *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->sup = sup;
    pf_mutex_init(&j->lock);
    return j;
}

static void retire(app *a)
{
    pf_service_stop(a->svc);
    pf_mutex_lock(&a->owner->lock);
    while (a->users > 0) { /* their sockets die with the JVM */
        pf_mutex_unlock(&a->owner->lock);
        pf_sleep_ms(20);
        pf_mutex_lock(&a->owner->lock);
    }
    pf_mutex_unlock(&a->owner->lock);
    pf_sup_remove(a->svc);
    free(a);
}

void pf_java_free(pf_java *j)
{
    if (!j) return;
    pf_mutex_lock(&j->lock);
    int n = j->count;
    j->count = 0;
    pf_mutex_unlock(&j->lock);
    for (int i = 0; i < n; i++) pf_service_stop(j->apps[i]->svc);
    for (int i = 0; i < n; i++) retire(j->apps[i]);
    pf_mutex_destroy(&j->lock);
    free(j);
}

static bool same(const app *a, const app *b)
{
    return strcmp(a->site, b->site) == 0 && strcmp(a->java, b->java) == 0 && strcmp(a->jar, b->jar) == 0 &&
           strcmp(a->java_args, b->java_args) == 0 && strcmp(a->app_args, b->app_args) == 0 &&
           strcmp(a->health_path, b->health_path) == 0 && strcmp(a->stop_path, b->stop_path) == 0 &&
           a->memory_mb == b->memory_mb;
}

static app *build(pf_java *j, const pf_config *cfg, const pf_site *s, const char *java, const char *log_dir)
{
    app *a = calloc(1, sizeof *a);
    if (!a) return NULL;
    a->owner = j;
    a->memory_mb = cfg->java_memory_mb;
    pf_copy(a->site, sizeof a->site, s->name);
    pf_copy(a->java, sizeof a->java, java);
    pf_copy(a->jar, sizeof a->jar, s->jar);
    pf_copy(a->java_args, sizeof a->java_args, s->java_args);
    pf_copy(a->app_args, sizeof a->app_args, s->app_args);
    pf_copy(a->health_path, sizeof a->health_path, s->health_path);
    pf_copy(a->stop_path, sizeof a->stop_path, s->stop_path);
    pf_fmt(a->log, sizeof a->log, "%s/java-%s.log", log_dir, s->name);
    return a;
}

static bool launch(app *a)
{
    pf_service_opts o;
    pf_service_defaults(&o);
    pf_fmt(o.name, sizeof o.name, "java-%s", a->site);
    pf_copy(o.kind, sizeof o.kind, "java");
    pf_copy(o.log, sizeof o.log, a->log);
    o.ctx = a;
    o.prepare = prepare;
    o.health = health;
    o.stop = stop;
    o.start_timeout_ms = 120000;
    o.stop_timeout_ms = 15000;
    o.health_interval_ms = 5000;
    o.memory_limit_mb = a->memory_mb;
    a->svc = pf_sup_add(a->owner->sup, &o);
    if (a->svc) pf_service_start(a->svc);
    return a->svc != NULL;
}

void pf_java_configure(pf_java *j, const pf_config *cfg, const char *java, const char *log_dir)
{
    app *want[PF_MAX_SITES], *drop[PF_MAX_SITES];
    int n = 0, d = 0;
    for (int i = 0; i < cfg->site_count; i++)
        if (cfg->sites[i].enabled && cfg->sites[i].runtime == PF_RT_JAVA) {
            want[n] = build(j, cfg, &cfg->sites[i], java, log_dir);
            if (want[n]) n++;
        }
    pf_mutex_lock(&j->lock);
    for (int i = 0; i < j->count; i++) {
        bool keep = false;
        for (int k = 0; k < n && !keep; k++)
            if (!want[k]->svc && same(want[k], j->apps[i])) {
                free(want[k]);
                want[k] = j->apps[i];
                keep = true;
            }
        if (!keep) drop[d++] = j->apps[i];
    }
    j->count = 0;
    pf_mutex_unlock(&j->lock);
    for (int i = 0; i < d; i++) retire(drop[i]);
    int up = 0;
    for (int k = 0; k < n; k++) {
        if (want[k]->svc || launch(want[k])) want[up++] = want[k];
        else free(want[k]);
    }
    pf_mutex_lock(&j->lock);
    memcpy(j->apps, want, (size_t)up * sizeof *want);
    j->count = up;
    pf_mutex_unlock(&j->lock);
}

void pf_java_handle(pf_java *j, const char *site, pf_conn *c, const pf_request *req, int timeout_ms)
{
    app *a = NULL;
    pf_upstream up = {"127.0.0.1", 0, ""};
    pf_mutex_lock(&j->lock);
    for (int i = 0; i < j->count; i++)
        if (strcmp(j->apps[i]->site, site) == 0) a = j->apps[i];
    if (a) {
        a->users++;
        up.port = a->port;
    }
    pf_mutex_unlock(&j->lock);
    if (a && pf_service_state(a->svc) == PF_SVC_RUNNING) {
        pf_proxy_handle(c, req, &up, timeout_ms);
    } else {
        pf_resp_begin(c, 503);
        pf_resp_header(c, "Retry-After", "2");
        pf_resp_header(c, "Content-Type", "text/plain; charset=utf-8");
        static const char msg[] = "The Java application is starting or stopped.\n";
        if (pf_resp_start(c, sizeof msg - 1)) pf_resp_write(c, msg, sizeof msg - 1);
        pf_resp_finish(c);
    }
    if (a) {
        pf_mutex_lock(&j->lock);
        a->users--;
        pf_mutex_unlock(&j->lock);
    }
}

#ifdef _WIN32
#define JAVA "bin/java.exe"
#else
#define JAVA "bin/java"
#endif

typedef struct java_search {
    const char *dir;
    char *out;
    size_t cap;
    bool found;
} java_search;

static bool try_folder(void *ctx, const char *name, const pf_statinfo *st)
{
    java_search *s = ctx;
    if (st->is_dir)
        s->found = (pf_fmt(s->out, s->cap, "%s/%s/" JAVA, s->dir, name) && pf_exists(s->out)) ||
                   (pf_fmt(s->out, s->cap, "%s/%s/Contents/Home/" JAVA, s->dir, name) && pf_exists(s->out)); /* macOS */
    return !s->found;
}

bool pf_java_find(const char *setting, const pf_runtimes *runtimes, char *out, size_t cap)
{
    char dir[PF_PATH_MAX];
    if (setting[0]) return pf_copy(out, cap, setting) && pf_exists(out);
    for (size_t i = 0; i < PF_COUNT(runtimes->dir); i++) {
        if (pf_fmt(out, cap, "%s/java/" JAVA, runtimes->dir[i]) && pf_exists(out)) return true;
        if (!pf_fmt(dir, sizeof dir, "%s/java", runtimes->dir[i])) continue;
        java_search s = {dir, out, cap, false}; /* a versioned folder inside */
        pf_list_dir(dir, try_folder, &s);
        if (s.found) return true;
    }
    if (pf_getenv("JAVA_HOME", dir, sizeof dir) && pf_fmt(out, cap, "%s/" JAVA, dir) && pf_exists(out)) return true;
    return pf_find_program("java", out, cap);
}

bool pf_java_version(const char *java, char *out, size_t cap)
{
    pf_cmd cmd = {0};
    pf_buf b = {0};
    pf_run r;
    char err[256];
    if (cap) out[0] = 0;
    pf_cmd_arg(&cmd, java);
    pf_cmd_arg(&cmd, "-version");
    b.max = 65536;
    bool ok = pf_cmd_run(&cmd, PF_BAD_FILE, PF_BAD_FILE, &b, 15000, &r, err, sizeof err) && r.exit_code == 0;
    if (ok) pf_copy_n(out, cap, pf_buf_str(&b), strcspn(pf_buf_str(&b), "\r\n"));
    pf_cmd_free(&cmd);
    pf_buf_free(&b);
    return ok;
}
