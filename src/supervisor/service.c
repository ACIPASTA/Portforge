#include "supervisor/service.h"

#include "core/json.h"
#include "debug/log.h"

#include <stdlib.h>
#include <string.h>

/* ---- command builder -------------------------------------------------------- */
static void cmd_add(pf_cmd *c, char **list, int *n, int max, char *s)
{
    if (!s || *n >= max - 1) {
        free(s);
        c->failed = true;
        return;
    }
    list[(*n)++] = s;
}

void pf_cmd_arg(pf_cmd *c, const char *arg) { cmd_add(c, c->argv, &c->argc, PF_COUNT(c->argv), pf_strdup(arg)); }

static char *format(const char *fmt, va_list ap) PF_PRINTF(1, 0);
static char *format(const char *fmt, va_list ap)
{
    char tmp[PF_PATH_MAX * 2];
    return pf_vfmt(tmp, sizeof tmp, fmt, ap) ? pf_strdup(tmp) : NULL;
}

void pf_cmd_argf(pf_cmd *c, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    cmd_add(c, c->argv, &c->argc, PF_COUNT(c->argv), format(fmt, ap));
    va_end(ap);
}

void pf_cmd_envf(pf_cmd *c, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    cmd_add(c, c->env, &c->envc, PF_COUNT(c->env), format(fmt, ap));
    va_end(ap);
}

void pf_cmd_split(pf_cmd *c, const char *s)
{
    while (*s) {
        char tmp[1024];
        size_t n = 0;
        bool quoted = false, any = false;
        while (*s == ' ' || *s == '\t') s++;
        for (; *s && (quoted || (*s != ' ' && *s != '\t')); s++) {
            any = true;
            if (*s == '"') quoted = !quoted;
            else if (n + 1 < sizeof tmp) tmp[n++] = *s;
            else c->failed = true;
        }
        tmp[n] = 0;
        if (any) pf_cmd_arg(c, tmp);
    }
}

void pf_cmd_free(pf_cmd *c)
{
    for (int i = 0; i < c->argc; i++) free(c->argv[i]);
    for (int i = 0; i < c->envc; i++) free(c->env[i]);
    memset(c, 0, sizeof *c);
}

static void to_spec(const pf_cmd *c, pf_proc_spec *spec)
{
    pf_proc_spec_init(spec);
    spec->argv = (const char *const *)c->argv;
    spec->env = (const char *const *)c->env;
    spec->cwd = c->cwd[0] ? c->cwd : NULL;
}

bool pf_cmd_run(const pf_cmd *c, pf_file in, pf_file out_file, pf_buf *out, int timeout_ms, pf_run *result,
                char *err, size_t err_len)
{
    pf_proc_spec spec;
    pf_proc p;
    pf_file rd = PF_BAD_FILE, wr = PF_BAD_FILE;
    int64_t deadline = pf_now_ms() + timeout_ms;
    memset(result, 0, sizeof *result);
    if (c->failed || c->argc == 0) {
        pf_fmt(err, err_len, "command line is too long");
        return false;
    }
    if (!pf_pipe(&rd, &wr)) {
        pf_fmt(err, err_len, "cannot create a pipe");
        return false;
    }
    to_spec(c, &spec);
    spec.in = in;
    spec.out = out_file != PF_BAD_FILE ? out_file : wr;
    spec.err = wr;
    bool ok = pf_proc_spawn(&spec, &p, err, err_len);
    pf_file_close(wr);
    while (ok) {
        char chunk[8192];
        int64_t left = deadline - pf_now_ms();
        int n = left > 0 ? pf_pipe_read(rd, chunk, sizeof chunk, (int)left) : PF_IO_TIMEOUT;
        if (n > 0) {
            if (out) pf_buf_put(out, chunk, (size_t)n); /* past the ceiling: keep draining */
            continue;
        }
        if (n == PF_IO_TIMEOUT) result->timed_out = true;
        break;
    }
    pf_file_close(rd);
    if (!ok) return false;
    int64_t left = deadline - pf_now_ms();
    if (result->timed_out || !pf_proc_wait(&p, left > 0 ? (int)left : 0)) {
        result->timed_out = true;
        pf_proc_kill(&p);
        pf_proc_wait(&p, 5000);
    }
    result->exit_code = p.exit_code;
    pf_proc_close(&p);
    if (result->timed_out) pf_fmt(err, err_len, "%s did not finish in time", pf_basename(c->argv[0]));
    return !result->timed_out;
}

/* ---- supervisor --------------------------------------------------------------- */
#define MAX_SERVICES 256
#define HISTORY 200
#define STABLE_MS 60000
#define LOG_LIMIT (8 * 1024 * 1024)
#define CRASH_FILES 50
#define HISTORY_LIMIT (256 * 1024)

typedef struct event {
    int64_t time_ms;
    char service[64], what[32];
    char *detail;
    char report[64];
} event;

struct pf_supervisor {
    pf_mutex lock; /* guards services and history */
    pf_service *services[MAX_SERVICES];
    int count;
    event history[HISTORY];
    int64_t events;
    char crash_dir[PF_PATH_MAX], history_file[PF_PATH_MAX]; /* one JSON object per line */
};

struct pf_service {
    pf_supervisor *sup;
    pf_service_opts o;
    pf_thread thread;
    pf_mutex lock;
    pf_cond changed;
    pf_svc_state state;
    bool want, quit, restart, kick;
    char kick_reason[128];
    pf_proc proc;
    bool have_proc;
    int64_t pid, started_ms;
    int restarts, failures; /* since the program started; in a row */
    char error[512];
};

static const char *const STATES[] = {"stopped", "starting", "running", "backoff", "stopping", "failed"};
const char *pf_svc_state_name(pf_svc_state s) { return STATES[s]; }

static const event *remember(pf_supervisor *s, int64_t time_ms, const char *service, const char *what,
                             const char *detail, const char *report)
{
    event *e = &s->history[s->events++ % HISTORY];
    free(e->detail);
    e->time_ms = time_ms;
    pf_copy(e->service, sizeof e->service, service);
    pf_copy(e->what, sizeof e->what, what);
    pf_copy(e->report, sizeof e->report, report);
    e->detail = pf_strdup(detail);
    return e;
}

static void event_line(pf_buf *b, const event *e)
{
    pf_json_obj(b);
    pf_json_kv_int(b, "ms", e->time_ms);
    pf_json_kv_str(b, "service", e->service);
    pf_json_kv_str(b, "event", e->what);
    pf_json_kv_str(b, "detail", e->detail ? e->detail : "");
    pf_json_kv_str(b, "report", e->report);
    pf_json_end_obj(b);
    pf_buf_put(b, "\n", 1);
}

/* Brings back the events of earlier runs. Lines that a crash cut short are skipped. */
static void load_history(pf_supervisor *s)
{
    pf_buf b = {0};
    pf_statinfo st;
    pf_read_tail(s->history_file, HISTORY_LIMIT, &b);
    const char *p = pf_buf_str(&b);
    while (*p) {
        size_t n = strcspn(p, "\n");
        pf_json *j = pf_json_parse(p, n);
        const char *what = pf_json_get_str(j, "event", "");
        if (j && what[0]) {
            char path[PF_PATH_MAX];
            const char *report = pf_json_get_str(j, "report", "");
            bool there = pf_fmt(path, sizeof path, "%s/%s", s->crash_dir, report) && pf_stat(path, &st);
            remember(s, pf_json_get_int(j, "ms", 0), pf_json_get_str(j, "service", ""), what,
                     pf_json_get_str(j, "detail", ""), there ? report : "");
        }
        pf_json_free(j);
        p += n + (p[n] == '\n');
    }
    if (pf_stat(s->history_file, &st) && st.size > HISTORY_LIMIT) {
        b.len = 0;
        for (int64_t i = s->events > HISTORY ? s->events - HISTORY : 0; i < s->events; i++)
            event_line(&b, &s->history[i % HISTORY]);
        pf_write_file(s->history_file, b.data, b.len, false);
    }
    pf_buf_free(&b);
}

pf_supervisor *pf_sup_create(const char *crash_dir)
{
    pf_supervisor *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    pf_mutex_init(&s->lock);
    pf_copy(s->crash_dir, sizeof s->crash_dir, crash_dir);
    pf_mkdirs(crash_dir);
    if (pf_fmt(s->history_file, sizeof s->history_file, "%s/history.jsonl", crash_dir)) load_history(s);
    return s;
}

static void add_event(pf_supervisor *s, const char *service, const char *what, const char *detail,
                      const char *report)
{
    pf_buf b = {0};
    pf_mutex_lock(&s->lock);
    event_line(&b, remember(s, pf_unix_ms(), service, what, detail, report));
    pf_file f = pf_file_open(s->history_file, PF_OPEN_APPEND);
    if (f != PF_BAD_FILE) {
        pf_file_write(f, b.data, b.len);
        pf_file_close(f);
    }
    pf_mutex_unlock(&s->lock);
    pf_buf_free(&b);
}

void pf_sup_note(pf_supervisor *s, const char *service, const char *what, const char *detail)
{
    add_event(s, service, what, detail, "");
}

typedef struct oldest {
    char name[128];
    int64_t mtime;
    int count;
} oldest;

static bool find_oldest(void *ctx, const char *name, const pf_statinfo *st)
{
    oldest *o = ctx;
    if (!pf_ends_i(name, ".json")) return true;
    if (o->count++ == 0 || st->mtime < o->mtime) {
        o->mtime = st->mtime;
        pf_copy(o->name, sizeof o->name, name);
    }
    return true;
}

/* Writes what is known about a crash, including the end of the service's log. */
static void crash_report(pf_service *v, const char *what, const char *detail, int code, int64_t uptime_ms)
{
    char stamp[24], name[128], path[PF_PATH_MAX], when[32];
    pf_buf b = {0}, tail = {0};
    int64_t now = pf_unix_ms();
    pf_stamp(now, stamp);
    pf_iso_time(now, when);
    pf_fmt(name, sizeof name, "%s-%s.json", v->o.name, stamp);
    for (char *p = name; *p; p++)
        if (*p == ':' || *p == '#' || *p == '/') *p = '-';
    pf_read_tail(v->o.log, 16384, &tail);
    pf_json_obj(&b);
    pf_json_kv_str(&b, "time", when);
    pf_json_kv_str(&b, "service", v->o.name);
    pf_json_kv_str(&b, "event", what);
    pf_json_kv_str(&b, "detail", detail);
    pf_json_kv_int(&b, "exitCode", code);
    pf_json_kv_int(&b, "uptimeMs", uptime_ms);
    pf_json_key(&b, "log");
    pf_json_str_n(&b, pf_buf_str(&tail), tail.len);
    pf_json_end_obj(&b);
    if (pf_fmt(path, sizeof path, "%s/%s", v->sup->crash_dir, name)) pf_write_file(path, b.data, b.len, false);
    pf_buf_free(&b);
    pf_buf_free(&tail);
    add_event(v->sup, v->o.name, what, detail, name);
    oldest o = {"", 0, 0};
    pf_list_dir(v->sup->crash_dir, find_oldest, &o);
    if (o.count > CRASH_FILES && pf_fmt(path, sizeof path, "%s/%s", v->sup->crash_dir, o.name)) pf_remove(path);
}

void pf_service_defaults(pf_service_opts *o)
{
    memset(o, 0, sizeof *o);
    o->start_timeout_ms = 30000;
    o->stop_timeout_ms = 10000;
    o->health_interval_ms = 2000;
    o->backoff_min_ms = 500;
    o->backoff_max_ms = 30000;
    o->max_failures = 8;
}

/* ---- the supervising thread (functions below run with v->lock held) ------------- */
static void set_state(pf_service *v, pf_svc_state st)
{
    v->state = st;
    pf_cond_broadcast(&v->changed);
}

static bool spawn(pf_service *v, char *err, size_t err_len)
{
    pf_cmd cmd = {0};
    pf_proc_spec spec;
    pf_proc p;
    if (v->o.adopt && v->o.adopt(v->o.ctx, &p)) {
        pf_log(PF_INFO, v->o.name, "took over running process %lld", (long long)p.pid);
        v->proc = p;
        return true;
    }
    if (!v->o.prepare(v->o.ctx, &cmd, err, err_len) || cmd.failed) {
        if (cmd.failed && !err[0]) pf_fmt(err, err_len, "command line is too long");
        pf_cmd_free(&cmd);
        return false;
    }
    pf_statinfo st;
    if (pf_stat(v->o.log, &st) && st.size > LOG_LIMIT) {
        char old[PF_PATH_MAX];
        if (pf_fmt(old, sizeof old, "%s.1", v->o.log)) pf_rename_replace(v->o.log, old);
    }
    to_spec(&cmd, &spec);
    spec.detached = v->o.detached;
    spec.out = spec.err = pf_file_open(v->o.log, PF_OPEN_APPEND);
    bool ok = pf_proc_spawn(&spec, &p, err, err_len);
    pf_file_close(spec.out);
    pf_cmd_free(&cmd);
    if (ok) v->proc = p;
    return ok;
}

static void end_process(pf_service *v)
{
    bool asked;
    int timeout = v->o.stop_timeout_ms;
    int64_t deadline = pf_now_ms() + timeout;
    set_state(v, PF_SVC_STOPPING);
    pf_mutex_unlock(&v->lock);
    asked = v->o.stop ? v->o.stop(v->o.ctx, &v->proc) : pf_proc_request_stop(&v->proc);
    bool gone = pf_proc_has_exited(&v->proc);
    if (asked || v->o.never_kill)
        while (!gone && pf_now_ms() < deadline) gone = pf_proc_wait(&v->proc, 100);
    if (!gone && v->o.never_kill) {
        pf_log(PF_WARN, v->o.name, "still shutting down after %d s; leaving it to finish by itself (process %lld)",
               timeout / 1000, (long long)v->proc.pid);
    } else if (!gone) {
        if (asked) pf_log(PF_WARN, v->o.name, "did not stop in time, ending it");
        pf_proc_kill(&v->proc);
        pf_proc_wait(&v->proc, 5000);
    } else if (!v->o.never_kill) {
        pf_proc_kill(&v->proc); /* children it may have left behind */
    }
    pf_mutex_lock(&v->lock);
}

/* Watches a started process until it ends. Returns true when the end was
 * intended (stop, restart, clean recycling). */
static bool watch(pf_service *v, char *what, size_t what_len, char *detail, size_t detail_len, bool *ready)
{
    int64_t start = pf_now_ms(), next_health = start, next_mem = start + 1000;
    int bad = 0;
    *ready = false;
    for (;;) {
        if (!v->want || v->quit || v->restart) {
            end_process(v);
            return true;
        }
        if (v->kick) {
            v->kick = false;
            pf_copy(what, what_len, "hang");
            pf_copy(detail, detail_len, v->kick_reason);
            pf_proc_kill(&v->proc);
            pf_proc_wait(&v->proc, 5000);
            return false;
        }
        if (pf_proc_has_exited(&v->proc)) {
            int code = v->proc.exit_code;
            if (code == 0 && v->o.clean_exit_is_normal && *ready) return true;
            pf_copy(what, what_len, *ready ? "crash" : "start-failed");
            if (code >= 128 && code < 160) pf_fmt(detail, detail_len, "ended by signal %d", code - 128);
            else if ((unsigned)code == 0xC0000135u) /* STATUS_DLL_NOT_FOUND; PHP and MariaDB need it */
                pf_copy(detail, detail_len, "a DLL is missing; install the Microsoft Visual C++ Redistributable (x64)");
            else if (code < 0 || code > 255) pf_fmt(detail, detail_len, "ended with code 0x%08x", (unsigned)code);
            else pf_fmt(detail, detail_len, "ended with exit code %d", code);
            return false;
        }
        int64_t now = pf_now_ms();
        if (now >= next_health) {
            int h = 1;
            if (v->o.health) {
                int64_t pid = v->pid;
                pf_mutex_unlock(&v->lock);
                h = v->o.health(v->o.ctx, pid);
                pf_mutex_lock(&v->lock);
            }
            if (h > 0) {
                bad = 0;
                if (!*ready) {
                    *ready = true;
                    v->error[0] = 0;
                    set_state(v, PF_SVC_RUNNING);
                    pf_log(PF_INFO, v->o.name, "running (process %lld)", (long long)v->pid);
                }
            } else if (*ready && ++bad >= 5) {
                pf_copy(what, what_len, "hang");
                pf_copy(detail, detail_len, "stopped answering health checks");
                if (v->o.never_kill) { /* never shoot a database: report only */
                    if (bad == 5) pf_log(PF_ERROR, v->o.name, "%s", detail);
                } else {
                    pf_proc_kill(&v->proc);
                    pf_proc_wait(&v->proc, 5000);
                    return false;
                }
            }
            now = pf_now_ms();
            next_health = now + (*ready ? v->o.health_interval_ms : 100);
        }
        if (!*ready && now - start > v->o.start_timeout_ms) {
            pf_copy(what, what_len, "start-failed");
            pf_fmt(detail, detail_len, "not ready after %d s", v->o.start_timeout_ms / 1000);
            end_process(v);
            return false;
        }
        if (v->o.memory_limit_mb > 0 && now >= next_mem) {
            pf_proc_usage u;
            next_mem = now + 1000;
            if (pf_proc_get_usage(v->pid, &u) && u.rss_bytes / 1048576 > (uint64_t)v->o.memory_limit_mb) {
                pf_copy(what, what_len, "memory-limit");
                pf_fmt(detail, detail_len, "used %llu MB, the limit is %d MB",
                       (unsigned long long)(u.rss_bytes / 1048576), v->o.memory_limit_mb);
                pf_proc_kill(&v->proc);
                pf_proc_wait(&v->proc, 5000);
                return false;
            }
        }
        pf_cond_wait(&v->changed, &v->lock, *ready ? 250 : 50);
    }
}

static void cycle(pf_service *v)
{
    while (v->want && !v->quit) {
        char what[32] = "", detail[512] = "";
        bool ready = false, intended;
        v->restart = v->kick = false;
        set_state(v, PF_SVC_STARTING);
        pf_mutex_unlock(&v->lock);
        bool ok = spawn(v, detail, sizeof detail);
        pf_mutex_lock(&v->lock);
        int64_t begun = pf_now_ms();
        if (ok) {
            v->have_proc = true;
            v->pid = v->proc.pid;
            v->started_ms = begun;
            intended = watch(v, what, sizeof what, detail, sizeof detail, &ready);
        } else {
            pf_copy(what, sizeof what, "start-failed");
            intended = false;
        }
        int code = ok ? v->proc.exit_code : -1;
        int64_t uptime = pf_now_ms() - begun;
        v->have_proc = false;
        v->pid = 0;
        if (ok) pf_proc_close(&v->proc);
        pf_mutex_unlock(&v->lock);
        if (v->o.exited) v->o.exited(v->o.ctx, code, !intended);
        if (!intended) {
            pf_log(PF_ERROR, v->o.name, "%s: %s", what, detail);
            crash_report(v, what, detail, code, uptime);
        }
        pf_mutex_lock(&v->lock);
        if (!v->want || v->quit) break;
        if (intended) {
            v->failures = 0;
            continue;
        }
        v->restarts++; /* only those nobody asked for */
        pf_copy(v->error, sizeof v->error, detail);
        v->failures = ready && uptime > STABLE_MS ? 1 : v->failures + 1;
        if (v->o.max_failures > 0 && v->failures >= v->o.max_failures) {
            /* A crash loop helps nobody and can make database damage worse. */
            v->want = false;
            pf_mutex_unlock(&v->lock);
            pf_log(PF_ERROR, v->o.name, "gave up after %d failures in a row", v->o.max_failures);
            add_event(v->sup, v->o.name, "gave-up", detail, "");
            pf_mutex_lock(&v->lock);
            v->failures = 0;
            set_state(v, PF_SVC_FAILED);
            return;
        }
        int64_t delay = v->o.backoff_min_ms;
        for (int i = 1; i < v->failures && delay < v->o.backoff_max_ms; i++) delay *= 2;
        if (delay > v->o.backoff_max_ms) delay = v->o.backoff_max_ms;
        set_state(v, PF_SVC_BACKOFF);
        int64_t until = pf_now_ms() + delay;
        while (v->want && !v->quit && !v->restart && pf_now_ms() < until)
            pf_cond_wait(&v->changed, &v->lock, (int)(until - pf_now_ms()) + 1);
    }
    v->failures = 0;
    set_state(v, PF_SVC_STOPPED);
}

static void service_main(void *arg)
{
    pf_service *v = arg;
    pf_mutex_lock(&v->lock);
    while (!v->quit) {
        if (v->want) cycle(v);
        else pf_cond_wait(&v->changed, &v->lock, -1);
    }
    pf_mutex_unlock(&v->lock);
}

/* ---- public ------------------------------------------------------------------------ */
pf_service *pf_sup_add(pf_supervisor *s, const pf_service_opts *o)
{
    pf_service *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    v->sup = s;
    v->o = *o;
    pf_mutex_init(&v->lock);
    pf_cond_init(&v->changed);
    pf_mutex_lock(&s->lock);
    bool ok = s->count < MAX_SERVICES && pf_thread_start(&v->thread, service_main, v);
    if (ok) s->services[s->count++] = v;
    pf_mutex_unlock(&s->lock);
    if (!ok) {
        pf_cond_destroy(&v->changed);
        pf_mutex_destroy(&v->lock);
        free(v);
        return NULL;
    }
    return v;
}

void pf_sup_remove(pf_service *v)
{
    if (!v) return;
    pf_supervisor *s = v->sup;
    pf_mutex_lock(&s->lock);
    for (int i = 0; i < s->count; i++)
        if (s->services[i] == v) {
            memmove(&s->services[i], &s->services[i + 1], (size_t)(s->count - i - 1) * sizeof v);
            s->count--;
            break;
        }
    pf_mutex_unlock(&s->lock);
    pf_mutex_lock(&v->lock);
    v->want = false;
    v->quit = true;
    pf_cond_broadcast(&v->changed);
    pf_mutex_unlock(&v->lock);
    pf_thread_join(v->thread);
    pf_cond_destroy(&v->changed);
    pf_mutex_destroy(&v->lock);
    free(v);
}

void pf_sup_destroy(pf_supervisor *s)
{
    if (!s) return;
    /* Tell everyone first so they stop side by side, then collect them. */
    pf_mutex_lock(&s->lock);
    for (int i = 0; i < s->count; i++) pf_service_stop(s->services[i]);
    pf_mutex_unlock(&s->lock);
    for (;;) {
        pf_mutex_lock(&s->lock);
        pf_service *v = s->count ? s->services[s->count - 1] : NULL;
        pf_mutex_unlock(&s->lock);
        if (!v) break;
        pf_sup_remove(v);
    }
    for (int i = 0; i < HISTORY; i++) free(s->history[i].detail);
    pf_mutex_destroy(&s->lock);
    free(s);
}

static void command(pf_service *v, bool want, bool restart)
{
    pf_mutex_lock(&v->lock);
    v->want = want;
    if (want && v->state == PF_SVC_FAILED) v->state = PF_SVC_STARTING;
    if (want && v->state == PF_SVC_STOPPED) v->state = PF_SVC_STARTING;
    if (restart) v->restart = true;
    pf_cond_broadcast(&v->changed);
    pf_mutex_unlock(&v->lock);
}

void pf_service_start(pf_service *v) { command(v, true, false); }
void pf_service_stop(pf_service *v) { command(v, false, false); }
void pf_service_restart(pf_service *v) { command(v, true, true); }

int pf_sup_command(pf_supervisor *s, const char *name, const char *action)
{
    int n = 0;
    pf_mutex_lock(&s->lock);
    for (int i = 0; i < s->count; i++) {
        pf_service *v = s->services[i];
        if (strcmp(v->o.name, name) != 0 && strcmp(v->o.kind, name) != 0) continue;
        if (strcmp(action, "start") == 0) pf_service_start(v);
        else if (strcmp(action, "stop") == 0) pf_service_stop(v);
        else pf_service_restart(v);
        n++;
    }
    pf_mutex_unlock(&s->lock);
    return n;
}

void pf_service_kick(pf_service *v, const char *reason)
{
    pf_mutex_lock(&v->lock);
    if (v->have_proc) {
        v->kick = true;
        pf_copy(v->kick_reason, sizeof v->kick_reason, reason);
        pf_cond_broadcast(&v->changed);
    }
    pf_mutex_unlock(&v->lock);
}

bool pf_service_wait(pf_service *v, pf_svc_state want, int timeout_ms)
{
    int64_t deadline = pf_now_ms() + timeout_ms;
    pf_mutex_lock(&v->lock);
    while (v->state != want && !(v->state == PF_SVC_FAILED && !v->want)) {
        int64_t left = deadline - pf_now_ms();
        if (left <= 0) break;
        pf_cond_wait(&v->changed, &v->lock, (int)left);
    }
    bool ok = v->state == want;
    pf_mutex_unlock(&v->lock);
    return ok;
}

pf_svc_state pf_service_state(pf_service *v)
{
    pf_mutex_lock(&v->lock);
    pf_svc_state st = v->state;
    pf_mutex_unlock(&v->lock);
    return st;
}

void pf_service_set_stop_timeout(pf_service *v, int ms)
{
    pf_mutex_lock(&v->lock);
    v->o.stop_timeout_ms = ms;
    pf_mutex_unlock(&v->lock);
}

int64_t pf_service_pid(pf_service *v)
{
    pf_mutex_lock(&v->lock);
    int64_t pid = v->pid;
    pf_mutex_unlock(&v->lock);
    return pid;
}

void pf_service_last_error(pf_service *v, char *out, size_t cap)
{
    pf_mutex_lock(&v->lock);
    pf_copy(out, cap, v->error);
    pf_mutex_unlock(&v->lock);
}

void pf_sup_status_json(pf_supervisor *s, pf_buf *out)
{
    pf_json_arr(out);
    pf_mutex_lock(&s->lock);
    for (int i = 0; i < s->count; i++) {
        pf_service *v = s->services[i];
        pf_proc_usage u = {0, 0};
        pf_mutex_lock(&v->lock);
        if (v->pid) pf_proc_get_usage(v->pid, &u);
        pf_json_obj(out);
        pf_json_kv_str(out, "name", v->o.name);
        pf_json_kv_str(out, "kind", v->o.kind);
        pf_json_kv_str(out, "state", STATES[v->state]);
        pf_json_kv_int(out, "pid", v->pid);
        pf_json_kv_int(out, "uptimeMs", v->pid ? pf_now_ms() - v->started_ms : 0);
        pf_json_kv_int(out, "restarts", v->restarts);
        pf_json_kv_int(out, "rss", (int64_t)u.rss_bytes);
        pf_json_kv_int(out, "cpuMs", (int64_t)u.cpu_ms);
        pf_json_kv_str(out, "error", v->error);
        pf_json_end_obj(out);
        pf_mutex_unlock(&v->lock);
    }
    pf_mutex_unlock(&s->lock);
    pf_json_end_arr(out);
}

void pf_sup_history_json(pf_supervisor *s, pf_buf *out)
{
    pf_json_arr(out);
    pf_mutex_lock(&s->lock);
    int64_t n = s->events < HISTORY ? s->events : HISTORY;
    for (int64_t i = 0; i < n; i++) {
        const event *e = &s->history[(s->events - 1 - i) % HISTORY];
        char when[32];
        pf_iso_time(e->time_ms, when);
        pf_json_obj(out);
        pf_json_kv_str(out, "time", when);
        pf_json_kv_str(out, "service", e->service);
        pf_json_kv_str(out, "event", e->what);
        pf_json_kv_str(out, "detail", e->detail ? e->detail : "");
        pf_json_kv_str(out, "report", e->report);
        pf_json_end_obj(out);
    }
    pf_mutex_unlock(&s->lock);
    pf_json_end_arr(out);
}
