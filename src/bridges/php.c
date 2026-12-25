#include "bridges/php.h"

#include "bridges/fastcgi.h"
#include "debug/log.h"
#include "supervisor/ports.h"

#include <stdlib.h>
#include <string.h>

#define MAX_WORKERS 64
#define MAX_LINE 512 /* as many as the server has threads at most */

typedef struct worker {
    pf_php *php;
    pf_service *svc;
    int index;
    uint16_t port;      /* 0: do not use, a new process is on its way */
    int served;         /* requests since the process started */
    int64_t retired_ms; /* when port was cleared */
    bool busy;
} worker;

struct pf_php {
    pf_supervisor *sup;
    pf_mutex lock;
    pf_cond released;
    pf_php_opts o;
    worker workers[MAX_WORKERS];
    int count;
    uint64_t line[MAX_LINE], tickets; /* requests waiting for a worker, the oldest first */
    int waiting;
    bool running;
};

/* On Windows PHP gets its arguments in the character set of the system
 * language, and a folder with other letters never arrives: PHP would run without
 * any settings. So it starts in the folder of php.ini and is told the name only.
 * A relative extension_dir still works, it counts from the program. */
static void use_ini(pf_cmd *cmd, const char *program, const char *ini)
{
    pf_dirname(ini[0] ? ini : program, cmd->cwd, sizeof cmd->cwd);
    if (!ini[0]) return;
    pf_cmd_arg(cmd, "-c");
    pf_cmd_arg(cmd, pf_basename(ini));
}

/* ---- worker processes ------------------------------------------------------------- */
static bool prepare(void *ctx, pf_cmd *cmd, char *err, size_t err_len)
{
    worker *w = ctx;
    pf_php *p = w->php;
    uint16_t port = pf_port_any(); /* a new one each time: the old may linger */
    if (!port) {
        pf_fmt(err, err_len, "no free local port");
        return false;
    }
    pf_mutex_lock(&p->lock);
    w->port = port;
    w->served = 0;
    pf_mutex_unlock(&p->lock);
    pf_cmd_arg(cmd, p->o.program);
    use_ini(cmd, p->o.program, p->o.ini);
    pf_cmd_arg(cmd, "-b");
    pf_cmd_argf(cmd, "127.0.0.1:%u", (unsigned)port);
    pf_cmd_envf(cmd, "PHP_FCGI_MAX_REQUESTS=%d", p->o.max_requests);
    pf_cmd_envf(cmd, "FCGI_WEB_SERVER_ADDRS=127.0.0.1");
    return true;
}

static int health(void *ctx, int64_t pid)
{
    worker *w = ctx;
    pf_php *p = w->php;
    (void)pid;
    pf_mutex_lock(&p->lock);
    uint16_t port = w->port;
    bool busy = w->busy;
    int64_t retired = w->retired_ms;
    pf_mutex_unlock(&p->lock);
    /* It should have ended by itself; if it did not, have it replaced. */
    if (!port) return pf_now_ms() - retired < 5000;
    /* A probe would wait in line behind the running script. */
    if (busy) return 1;
    /* Look at the listener without connecting: php-cgi handles connections one
     * by one and a probe would briefly occupy it. */
    if (!pf_port_listening(port)) return 0;
    pf_cond_broadcast(&p->released); /* someone may be waiting for a worker */
    return 1;
}

pf_php *pf_php_create(pf_supervisor *sup)
{
    pf_php *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->sup = sup;
    pf_mutex_init(&p->lock);
    pf_cond_init(&p->released);
    return p;
}

static bool managed(const pf_php *p)
{
    return p->o.enabled && !p->o.cgi_mode && !p->o.fastcgi[0] && p->o.program[0];
}

void pf_php_start(pf_php *p)
{
    pf_mutex_lock(&p->lock);
    p->running = p->o.enabled;
    int n = managed(p) ? p->o.workers : 0;
    if (n > MAX_WORKERS) n = MAX_WORKERS;
    int have = p->count;
    pf_mutex_unlock(&p->lock);
    for (int i = have; i < n; i++) {
        worker *w = &p->workers[i];
        pf_service_opts so;
        pf_service_defaults(&so);
        w->php = p;
        w->index = i;
        w->busy = false;
        w->port = 0;
        pf_fmt(so.name, sizeof so.name, "php-%d", i + 1);
        pf_copy(so.kind, sizeof so.kind, "php");
        pf_fmt(so.log, sizeof so.log, "%s/php-worker.log", p->o.log_dir);
        so.ctx = w;
        so.prepare = prepare;
        so.health = health;
        so.start_timeout_ms = 15000;
        so.stop_timeout_ms = 2000;
        so.memory_limit_mb = p->o.memory_mb;
        so.clean_exit_is_normal = true;
        w->svc = pf_sup_add(p->sup, &so);
        if (!w->svc) break;
        pf_mutex_lock(&p->lock);
        p->count = i + 1;
        pf_mutex_unlock(&p->lock);
        pf_service_start(w->svc);
    }
}

void pf_php_stop(pf_php *p)
{
    int64_t deadline = pf_now_ms() + 10000;
    pf_mutex_lock(&p->lock);
    p->running = false;
    pf_cond_broadcast(&p->released);
    for (;;) {
        int busy = p->waiting;
        for (int i = 0; i < p->count; i++) busy += p->workers[i].busy;
        int64_t left = deadline - pf_now_ms();
        if (busy == 0 || left <= 0) break;
        pf_cond_wait(&p->released, &p->lock, left > 100 ? 100 : (int)left);
    }
    int n = p->count;
    pf_mutex_unlock(&p->lock);
    for (int i = 0; i < n; i++) pf_service_stop(p->workers[i].svc);
    /* Requests that outlived the deadline still point at their worker. Its
     * process is gone now, so their sockets are dead and this is short. */
    pf_mutex_lock(&p->lock);
    for (int i = 0; i < n; i++)
        while (p->workers[i].busy) pf_cond_wait(&p->released, &p->lock, 100);
    p->count = 0;
    pf_mutex_unlock(&p->lock);
    for (int i = 0; i < n; i++) pf_sup_remove(p->workers[i].svc);
}

void pf_php_configure(pf_php *p, const pf_php_opts *o)
{
    bool was = pf_php_running(p);
    if (was) pf_php_stop(p);
    pf_mutex_lock(&p->lock);
    p->o = *o;
    pf_mutex_unlock(&p->lock);
}

bool pf_php_running(pf_php *p)
{
    pf_mutex_lock(&p->lock);
    bool r = p->running;
    pf_mutex_unlock(&p->lock);
    return r;
}

void pf_php_free(pf_php *p)
{
    if (!p) return;
    pf_php_stop(p);
    pf_cond_destroy(&p->released);
    pf_mutex_destroy(&p->lock);
    free(p);
}

/* Waits for an idle, healthy worker. First come, first served: without a line a
 * request can be overtaken again and again until its time is up. One that had
 * its turn in vain goes back to the front. */
static worker *acquire(pf_php *p, int timeout_ms, bool again, uint16_t *port)
{
    int64_t deadline = pf_now_ms() + timeout_ms;
    worker *found = NULL;
    pf_mutex_lock(&p->lock);
    if (p->waiting == MAX_LINE) {
        pf_mutex_unlock(&p->lock);
        return NULL;
    }
    uint64_t me = ++p->tickets;
    int at = again ? 0 : p->waiting;
    memmove(&p->line[at + 1], &p->line[at], (size_t)(p->waiting - at) * sizeof p->line[0]);
    p->line[at] = me;
    p->waiting++;
    while (p->running && !found) {
        for (int i = 0; p->line[0] == me && i < p->count && !found; i++) {
            worker *w = &p->workers[i];
            if (w->busy || !w->port) continue;
            /* The service lock is never held while ours is requested inside. */
            pf_service *svc = w->svc;
            w->busy = true;
            pf_mutex_unlock(&p->lock);
            bool up = pf_service_state(svc) == PF_SVC_RUNNING;
            pf_mutex_lock(&p->lock);
            if (up) found = w;
            else w->busy = false;
        }
        int64_t left = deadline - pf_now_ms();
        if (found || left <= 0) break;
        pf_cond_wait(&p->released, &p->lock, left > 50 ? 50 : (int)left);
    }
    if (found) *port = found->port;
    for (at = 0; p->line[at] != me; at++) {
    }
    p->waiting--;
    memmove(&p->line[at], &p->line[at + 1], (size_t)(p->waiting - at) * sizeof p->line[0]);
    pf_cond_broadcast(&p->released); /* the next one's turn */
    pf_mutex_unlock(&p->lock);
    return found;
}

typedef enum outcome {
    DONE,
    BROKEN,   /* crashed, hung or talked nonsense */
    UNREACHED /* nothing listens there: nothing was sent or read yet */
} outcome;

static void release(pf_php *p, worker *w, uint16_t port, outcome how)
{
    pf_mutex_lock(&p->lock);
    w->busy = false;
    /* php-cgi exits after max_requests, and a crashed one is gone before the
     * supervisor sees it. Nobody else should run into either. A different
     * port means that the replacement is already there. */
    if (w->port == port && (how != DONE || ++w->served >= p->o.max_requests)) {
        w->port = 0;
        w->retired_ms = pf_now_ms();
    }
    pf_cond_broadcast(&p->released);
    pf_mutex_unlock(&p->lock);
}

/* ---- one request ------------------------------------------------------------------------ */
typedef struct exchange {
    pf_sock sock;
    pf_fcgi_parser parser;
    pf_cgi_out out;
    pf_buf errors;
    int64_t deadline;
    bool closed, timed_out;
} exchange;

static void on_data(void *ctx, int type, const char *data, size_t len)
{
    exchange *x = ctx;
    if (type == PF_FCGI_STDOUT) pf_cgi_out_feed(&x->out, data, len);
    else if (x->errors.len < 65536) pf_buf_put(&x->errors, data, len);
}

/* Reads what has arrived; false when the exchange is over. */
static bool pump(exchange *x, int timeout_ms)
{
    char chunk[32768];
    int n = pf_sock_recv(x->sock, chunk, sizeof chunk, timeout_ms);
    if (n == PF_IO_WOULDBLOCK) return true;
    if (n == PF_IO_TIMEOUT) {
        x->timed_out = true;
        return false;
    }
    if (n <= 0) {
        x->closed = true;
        return false;
    }
    return pf_fcgi_feed(&x->parser, chunk, (size_t)n, on_data, x) && !x->parser.ended;
}

/* Sends while also reading. A script may answer before it has read all of its
 * input; waiting for one direction only would then block both sides. */
static bool send_duplex(exchange *x, const pf_buf *b)
{
    size_t off = 0;
    while (off < b->len) {
        int n = pf_sock_send(x->sock, b->data + off, b->len - off, 0);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n != PF_IO_WOULDBLOCK) {
            x->closed = true;
            return false;
        }
        int64_t left = x->deadline - pf_now_ms();
        pf_pollfd p;
        p.fd = x->sock;
        p.events = POLLIN | POLLOUT;
        p.revents = 0;
        if (left <= 0 || pf_poll(&p, 1, (int)left) <= 0) {
            x->timed_out = true;
            return false;
        }
        if ((p.revents & POLLIN) && !pump(x, 0)) return false;
    }
    return true;
}

static void put_param(void *ctx, const char *name, const char *value) { pf_fcgi_pair(ctx, name, value); }

static pf_sock open_pool(pf_php *p, worker *w, uint16_t port)
{
    pf_neterr e;
    int64_t colon_port;
    if (w) return pf_sock_connect("127.0.0.1", port, 2000, &e);
    if (pf_starts(p->o.fastcgi, "unix:")) return pf_sock_connect_unix(p->o.fastcgi + 5, 2000, &e);
    char host[256];
    const char *colon = strrchr(p->o.fastcgi, ':');
    if (!colon || !pf_copy_n(host, sizeof host, p->o.fastcgi, (size_t)(colon - p->o.fastcgi)) ||
        !pf_parse_i64(colon + 1, 1, 65535, &colon_port))
        return PF_BAD_SOCK;
    return pf_sock_connect(host, (uint16_t)colon_port, 2000, &e);
}

static outcome run_fastcgi(pf_php *p, pf_conn *c, const pf_request *req, const pf_script *s, worker *w,
                           uint16_t port, pf_buf *body)
{
    exchange x;
    pf_buf msg = {0}, params = {0};
    char chunk[32768];
    int st = 0, client_error = 0;
    int64_t length = req->chunked ? (int64_t)body->len : req->content_length > 0 ? req->content_length : 0;

    memset(&x, 0, sizeof x);
    pf_cgi_out_init(&x.out, c);
    x.deadline = pf_now_ms() + p->o.timeout_ms;
    x.sock = open_pool(p, w, port);
    if (x.sock == PF_BAD_SOCK) {
        pf_cgi_out_free(&x.out);
        return UNREACHED;
    }
    pf_cgi_vars(c, req, s, length, put_param, &params);
    pf_fcgi_begin(&msg);
    pf_fcgi_stream(&msg, PF_FCGI_PARAMS, params.data, params.len);
    pf_fcgi_stream(&msg, PF_FCGI_PARAMS, NULL, 0);
    if (req->chunked && body->len) pf_fcgi_stream(&msg, PF_FCGI_STDIN, body->data, body->len);
    bool ok = !msg.failed && !params.failed && send_duplex(&x, &msg);
    while (ok && !req->chunked) {
        int64_t n = pf_body_read(c, chunk, sizeof chunk, &st);
        if (n < 0) client_error = st ? st : 400;
        if (n <= 0) break;
        x.deadline = pf_now_ms() + p->o.timeout_ms; /* a slow upload is not a slow script */
        msg.len = 0;
        pf_fcgi_stream(&msg, PF_FCGI_STDIN, chunk, (size_t)n);
        ok = send_duplex(&x, &msg);
    }
    if (ok && !client_error) {
        msg.len = 0;
        pf_fcgi_stream(&msg, PF_FCGI_STDIN, NULL, 0);
        ok = send_duplex(&x, &msg);
    }
    /* Even after a failed send the worker may have left an answer. */
    while (!client_error && !x.parser.ended && !x.parser.bad && !x.closed && !x.timed_out) {
        int64_t left = x.deadline - pf_now_ms();
        if (left <= 0) x.timed_out = true;
        else if (!pump(&x, (int)left)) break;
    }
    if (x.closed && !x.parser.ended && !client_error) {
        /* The send side broke first: drain what is still readable. */
        x.closed = false;
        while (pump(&x, 200)) {
        }
        x.closed = true;
    }
    pf_sock_close(x.sock);

    if (x.errors.len) pf_script_errors("php", s->name, x.errors.data, x.errors.len);
    if (client_error) {
        pf_resp_error(c, client_error, NULL);
    } else if (x.timed_out) {
        pf_log(PF_ERROR, "php", "%s ran longer than %d s", s->name, p->o.timeout_ms / 1000);
        if (w) pf_service_kick(w->svc, "script exceeded the time limit");
        if (pf_resp_started(c)) pf_resp_abort(c);
        else pf_resp_error(c, 504, "The script took too long. The limit is request_timeout in portforge.ini.");
    } else if (!x.parser.ended) {
        pf_log(PF_ERROR, "php", "the PHP process ended while running %s", s->name);
        if (pf_resp_started(c)) pf_resp_abort(c);
        else pf_resp_error(c, 502, "The PHP process crashed while running this page. It is being restarted; the log has details.");
    } else if (!pf_cgi_out_finish(&x.out)) {
        pf_resp_error(c, 502, "PHP sent no valid response.");
    }
    pf_buf_free(&x.errors);
    pf_buf_free(&msg);
    pf_buf_free(&params);
    pf_cgi_out_free(&x.out);
    return client_error || x.parser.ended ? DONE : BROKEN;
}

static void no_worker(pf_conn *c, const pf_script *s)
{
    static const char msg[] = "All PHP workers are busy or restarting.\n";
    pf_log(PF_WARN, "php", "no free worker for %s", s->name);
    pf_resp_begin(c, 503);
    pf_resp_header(c, "Retry-After", "2");
    pf_resp_header(c, "Content-Type", "text/plain; charset=utf-8");
    if (pf_resp_start(c, sizeof msg - 1)) pf_resp_write(c, msg, sizeof msg - 1);
    pf_resp_finish(c);
}

void pf_php_handle(pf_php *p, pf_conn *c, const pf_request *req, const pf_script *s)
{
    pf_buf body = {0};
    uint16_t port = 0;
    int st = 0;
    if (!pf_php_running(p)) {
        pf_resp_error(c, 503, "PHP is stopped. Start it in the control panel.");
        return;
    }
    if (p->o.cgi_mode) {
        pf_cmd cmd = {0};
        if (!p->o.program[0]) {
            pf_resp_error(c, 503, "PHP was not found. Set php_cgi in portforge.ini.");
            return;
        }
        pf_cmd_arg(&cmd, p->o.program);
        use_ini(&cmd, p->o.program, p->o.ini);
        pf_cgi_handle(c, req, s, &cmd, p->o.tmp_dir, p->o.max_body, p->o.timeout_ms);
        pf_cmd_free(&cmd);
        return;
    }
    if (!p->o.fastcgi[0] && !p->o.program[0]) {
        pf_resp_error(c, 503, "PHP was not found. Install it into runtimes/php or set php_cgi in portforge.ini.");
        return;
    }
    /* CGI needs the length up front, which a chunked body does not have. */
    if (req->chunked && !pf_body_read_all(c, &body, (size_t)p->o.max_body, &st)) {
        pf_buf_free(&body);
        pf_resp_error(c, st ? st : 400, NULL);
        return;
    }
    if (p->o.fastcgi[0]) {
        if (run_fastcgi(p, c, req, s, NULL, 0, &body) == UNREACHED) {
            pf_log(PF_ERROR, "php", "cannot connect to %s", p->o.fastcgi);
            pf_resp_error(c, 502, "PHP cannot be reached. It may be restarting; try again in a moment.");
        }
    } else {
        int64_t deadline = pf_now_ms() + (p->o.timeout_ms < 30000 ? p->o.timeout_ms : 30000);
        bool again = false;
        for (outcome how = UNREACHED; how == UNREACHED; again = true) {
            int64_t left = deadline - pf_now_ms();
            worker *w = left > 0 ? acquire(p, (int)left, again, &port) : NULL;
            if (!w) {
                no_worker(c, s);
                break;
            }
            how = run_fastcgi(p, c, req, s, w, port, &body);
            release(p, w, port, how);
        }
    }
    pf_buf_free(&body);
}

/* ---- tools --------------------------------------------------------------------------------- */
#ifdef _WIN32
#define PHP_CGI "php-cgi.exe"
#else
#define PHP_CGI "php-cgi"
#endif

typedef struct php_search {
    const char *dir;
    char *out;
    size_t cap;
    bool found;
} php_search;

static bool try_folder(void *ctx, const char *name, const pf_statinfo *st)
{
    php_search *s = ctx;
    if (st->is_dir)
        s->found = (pf_fmt(s->out, s->cap, "%s/%s/" PHP_CGI, s->dir, name) && pf_exists(s->out)) ||
                   (pf_fmt(s->out, s->cap, "%s/%s/bin/" PHP_CGI, s->dir, name) && pf_exists(s->out));
    return !s->found;
}

bool pf_php_find(const char *setting, const pf_runtimes *runtimes, char *out, size_t cap)
{
    static const char *const names[] = {"php-cgi", "php-cgi8.5", "php-cgi8.4", "php-cgi8.3", "php-cgi8.2", "php-cgi8.1"};
    char dir[PF_PATH_MAX];
    if (setting[0]) return pf_copy(out, cap, setting) && pf_exists(out);
    for (size_t i = 0; i < PF_COUNT(runtimes->dir); i++) {
        if (pf_fmt(out, cap, "%s/php/" PHP_CGI, runtimes->dir[i]) && pf_exists(out)) return true;
        if (!pf_fmt(dir, sizeof dir, "%s/php", runtimes->dir[i])) continue;
        php_search s = {dir, out, cap, false}; /* a versioned folder inside */
        pf_list_dir(dir, try_folder, &s);
        if (s.found) return true;
    }
    for (size_t i = 0; i < PF_COUNT(names); i++)
        if (pf_find_program(names[i], out, cap)) return true;
    if (cap) out[0] = 0;
    return false;
}

bool pf_php_version(const char *program, char *out, size_t cap)
{
    pf_cmd cmd = {0};
    pf_buf b = {0};
    pf_run r;
    char err[256];
    if (cap) out[0] = 0;
    pf_cmd_arg(&cmd, program);
    pf_cmd_arg(&cmd, "-n");
    pf_cmd_arg(&cmd, "-v");
    b.max = 65536;
    bool ok = pf_cmd_run(&cmd, PF_BAD_FILE, PF_BAD_FILE, &b, 10000, &r, err, sizeof err) && r.exit_code == 0 &&
              pf_starts(pf_buf_str(&b), "PHP ");
    if (ok) pf_copy_n(out, cap, b.data, strcspn(b.data, "\r\n("));
    pf_cmd_free(&cmd);
    pf_buf_free(&b);
    return ok;
}

static void strip_tags(char *s)
{
    char *w = s;
    for (bool in = false; *s; s++) {
        if (*s == '<') in = true;
        else if (*s == '>' && in) in = false;
        else if (!in) *w++ = *s;
    }
    *w = 0;
}

bool pf_php_check_ini(const char *program, const char *ini, pf_buf *problems)
{
    pf_cmd cmd = {0};
    pf_buf b = {0};
    pf_run r;
    char err[256] = "";
    pf_cmd_arg(&cmd, program);
    use_ini(&cmd, program, ini);
    pf_cmd_arg(&cmd, "-d");
    pf_cmd_arg(&cmd, "display_startup_errors=1");
    pf_cmd_arg(&cmd, "-v");
    b.max = 1 << 20;
    bool ok = pf_cmd_run(&cmd, PF_BAD_FILE, PF_BAD_FILE, &b, 15000, &r, err, sizeof err);
    if (!ok) pf_buf_puts(problems, err);
    char *save = b.data;
    while (ok && save && *save) {
        size_t n = strcspn(save, "\r\n");
        char line[1024];
        pf_copy_n(line, sizeof line, save, n);
        strip_tags(line); /* php-cgi prints "<b>Warning</b>:  ..." */
        if (pf_ifind(line, "syntax error") || pf_ifind(line, "warning:") || pf_ifind(line, "fatal error"))
            pf_buf_printf(problems, "%s\n", line);
        save += n;
        save += strspn(save, "\r\n");
    }
    if (ok && r.exit_code != 0) pf_buf_printf(problems, "php-cgi ended with exit code %d\n", r.exit_code);
    pf_cmd_free(&cmd);
    pf_buf_free(&b);
    return problems->len == 0;
}
