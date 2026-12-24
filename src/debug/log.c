#include "debug/log.h"

#include "core/json.h"

#include <stdlib.h>
#include <string.h>

#define LOG_RING 1024
#define TRAFFIC_RING 512
#define LOG_FILE_MAX (8 * 1024 * 1024)
#define LOG_FILES_KEPT 4

typedef struct entry {
    int64_t seq, time_ms;
    pf_level level;
    char source[32];
    char *msg;
} entry;

typedef struct tentry {
    int64_t seq;
    char *json; /* rendered once, when the request ends */
    char site[64];
    int status;
} tentry;

static struct {
    pf_mutex lock;
    entry ring[LOG_RING];
    int64_t seq;
    pf_file file;
    char path[PF_PATH_MAX];
    int64_t written;
    pf_level min;
    bool json, console, ready;
    tentry traffic[TRAFFIC_RING];
    int64_t tseq;
} g;

static const char *const NAMES[] = {"debug", "info", "warn", "error"};

const char *pf_level_name(pf_level lv) { return NAMES[lv]; }

bool pf_level_parse(const char *s, pf_level *out)
{
    for (int i = 0; i < 4; i++)
        if (pf_ieq(s, NAMES[i])) {
            *out = (pf_level)i;
            return true;
        }
    return false;
}

pf_level pf_level_guess(const char *line)
{
    static const char *const err[] = {"fatal", "[error]", " error", "severe", "exception", "parse error"};
    static const char *const warn[] = {"warn", "deprecated", "notice"};
    for (size_t i = 0; i < PF_COUNT(err); i++)
        if (pf_ifind(line, err[i])) return PF_ERROR;
    for (size_t i = 0; i < PF_COUNT(warn); i++)
        if (pf_ifind(line, warn[i])) return PF_WARN;
    return PF_INFO;
}

void pf_log_init(const char *file, bool json_file, pf_level min, bool console)
{
    if (!g.ready) {
        pf_mutex_init(&g.lock);
        g.file = PF_BAD_FILE;
        g.ready = true;
    }
    pf_mutex_lock(&g.lock);
    pf_file_close(g.file);
    g.file = PF_BAD_FILE;
    g.min = min;
    g.json = json_file;
    g.console = console;
    if (file && pf_copy(g.path, sizeof g.path, file)) {
        pf_statinfo st;
        g.file = pf_file_open(file, PF_OPEN_APPEND);
        g.written = pf_stat(file, &st) ? st.size : 0;
    }
    pf_mutex_unlock(&g.lock);
}

void pf_log_options(bool json_file, pf_level min)
{
    pf_mutex_lock(&g.lock);
    g.json = json_file;
    g.min = min;
    pf_mutex_unlock(&g.lock);
}

void pf_log_shutdown(void)
{
    if (!g.ready) return;
    pf_mutex_lock(&g.lock);
    pf_file_close(g.file);
    g.file = PF_BAD_FILE;
    for (size_t i = 0; i < LOG_RING; i++) free(g.ring[i].msg);
    for (size_t i = 0; i < TRAFFIC_RING; i++) free(g.traffic[i].json);
    memset(g.ring, 0, sizeof g.ring);
    memset(g.traffic, 0, sizeof g.traffic);
    pf_mutex_unlock(&g.lock);
}

static void rotate(void)
{
    char from[PF_PATH_MAX], to[PF_PATH_MAX];
    pf_file_close(g.file);
    for (int i = LOG_FILES_KEPT - 1; i >= 0; i--) {
        bool ok = i == 0 ? pf_copy(from, sizeof from, g.path) : pf_fmt(from, sizeof from, "%s.%d", g.path, i);
        if (ok && pf_fmt(to, sizeof to, "%s.%d", g.path, i + 1) && pf_exists(from)) pf_rename_replace(from, to);
    }
    g.file = pf_file_open(g.path, PF_OPEN_APPEND);
    g.written = 0;
}

static void entry_json(pf_buf *b, const entry *e)
{
    char when[32];
    pf_iso_time(e->time_ms, when);
    pf_json_obj(b);
    pf_json_kv_int(b, "seq", e->seq);
    pf_json_kv_str(b, "time", when);
    pf_json_kv_str(b, "level", NAMES[e->level]);
    pf_json_kv_str(b, "source", e->source);
    pf_json_kv_str(b, "message", e->msg ? e->msg : "");
    pf_json_end_obj(b);
}

void pf_log(pf_level lv, const char *source, const char *fmt, ...)
{
    pf_buf text = {0};
    char when[32];
    va_list ap, ap2;
    if (!g.ready || lv < g.min) return;

    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n > 8192) n = 8192;
    if (n >= 0 && pf_buf_reserve(&text, (size_t)n)) {
        vsnprintf(text.data, (size_t)n + 1, fmt, ap2);
        text.len = strlen(text.data);
    }
    va_end(ap2);
    /* One event is one line: input cannot forge extra log entries. */
    for (size_t i = 0; i < text.len; i++)
        if ((unsigned char)text.data[i] < 0x20 && text.data[i] != '\t') text.data[i] = ' ';

    pf_mutex_lock(&g.lock);
    entry *e = &g.ring[g.seq % LOG_RING];
    free(e->msg);
    e->seq = ++g.seq;
    e->time_ms = pf_unix_ms();
    e->level = lv;
    pf_copy(e->source, sizeof e->source, source);
    e->msg = text.data;
    pf_iso_time(e->time_ms, when);
    if (g.console) {
        fprintf(stderr, "%s %-5s [%s] %s\n", when, NAMES[lv], e->source, pf_buf_str(&text));
        fflush(stderr);
    }
    if (g.file != PF_BAD_FILE) {
        pf_buf line = {0};
        if (g.json) entry_json(&line, e);
        else pf_buf_printf(&line, "%s %-5s [%s] %s", when, NAMES[lv], e->source, pf_buf_str(&text));
        pf_buf_putc(&line, '\n');
        if (!line.failed) {
            pf_file_write(g.file, line.data, line.len);
            g.written += (int64_t)line.len;
        }
        pf_buf_free(&line);
        if (g.written > LOG_FILE_MAX) rotate();
    }
    pf_mutex_unlock(&g.lock);
}

void pf_log_line(pf_level lv, const char *source, const char *text)
{
    if (!g.ready || lv < g.min) return;
    char *copy = pf_strdup(text);
    for (char *p = copy; p && *p; p++)
        if ((unsigned char)*p < 0x20 && *p != '\t') *p = ' ';
    pf_mutex_lock(&g.lock);
    entry *e = &g.ring[g.seq % LOG_RING];
    free(e->msg);
    e->seq = ++g.seq;
    e->time_ms = pf_unix_ms();
    e->level = lv;
    pf_copy(e->source, sizeof e->source, source);
    e->msg = copy;
    pf_mutex_unlock(&g.lock);
}

void pf_log_query(int64_t after_seq, pf_level min, const char *source, int limit, pf_buf *out)
{
    pf_json_obj(out);
    if (!g.ready) {
        pf_json_end_obj(out);
        return;
    }
    pf_mutex_lock(&g.lock);
    int64_t first = g.seq > LOG_RING ? g.seq - LOG_RING + 1 : 1;
    if (after_seq > g.seq) after_seq = 0; /* the server restarted */
    if (after_seq + 1 > first) first = after_seq + 1;
    if (limit > 0 && g.seq - first + 1 > limit && !*source && min == PF_DEBUG) first = g.seq - limit + 1;
    pf_json_kv_int(out, "next", g.seq);
    pf_json_key(out, "entries");
    pf_json_arr(out);
    for (int64_t s = first; s <= g.seq; s++) {
        const entry *e = &g.ring[(s - 1) % LOG_RING];
        if (e->seq != s || e->level < min) continue;
        if (*source && !pf_starts(e->source, source)) continue;
        entry_json(out, e);
    }
    pf_json_end_arr(out);
    pf_mutex_unlock(&g.lock);
    pf_json_end_obj(out);
}

/* ---- traffic ------------------------------------------------------------ */
bool pf_header_is_secret(const char *name)
{
    static const char *const secret[] = {"authorization", "proxy-authorization", "cookie", "set-cookie",
                                         "x-api-key", "x-portforge-token", "x-csrf-token"};
    for (size_t i = 0; i < PF_COUNT(secret); i++)
        if (pf_ieq(name, secret[i])) return true;
    return false;
}

static void header_lines(pf_buf *b, const char *key, const char *lines)
{
    pf_json_key(b, key);
    pf_json_arr(b);
    while (lines && *lines) {
        size_t n = strcspn(lines, "\n");
        pf_json_str_n(b, lines, n);
        lines += n;
        if (*lines) lines++;
    }
    pf_json_end_arr(b);
}

void pf_traffic_add(const pf_traffic *t)
{
    pf_buf b = {0};
    char when[32];
    if (!g.ready) return;
    pf_iso_time(t->time_ms, when);
    /* "seq" is added on output, once the slot is known. */
    pf_json_kv_str(&b, "time", when);
    pf_json_kv_str(&b, "client", t->client);
    pf_json_kv_str(&b, "method", t->method);
    pf_json_kv_str(&b, "host", t->host);
    pf_json_kv_str(&b, "target", t->target);
    pf_json_kv_str(&b, "site", t->site);
    pf_json_kv_str(&b, "runtime", t->runtime);
    pf_json_kv_int(&b, "status", t->status);
    pf_json_kv_int(&b, "latencyUs", t->latency_us);
    pf_json_kv_int(&b, "bytesIn", t->bytes_in);
    pf_json_kv_int(&b, "bytesOut", t->bytes_out);
    header_lines(&b, "requestHeaders", t->request_headers);
    header_lines(&b, "responseHeaders", t->response_headers);
    if (b.failed) {
        pf_buf_free(&b);
        return;
    }
    pf_mutex_lock(&g.lock);
    tentry *e = &g.traffic[g.tseq % TRAFFIC_RING];
    free(e->json);
    e->seq = ++g.tseq;
    e->json = b.data;
    e->status = t->status;
    pf_copy(e->site, sizeof e->site, t->site);
    pf_mutex_unlock(&g.lock);
}

void pf_traffic_query(int64_t after_seq, const char *site, int min_status, int limit, pf_buf *out)
{
    pf_json_obj(out);
    if (!g.ready) {
        pf_json_end_obj(out);
        return;
    }
    pf_mutex_lock(&g.lock);
    int64_t first = g.tseq > TRAFFIC_RING ? g.tseq - TRAFFIC_RING + 1 : 1;
    if (after_seq > g.tseq) after_seq = 0;
    if (after_seq + 1 > first) first = after_seq + 1;
    if (limit > 0 && g.tseq - first + 1 > limit) first = g.tseq - limit + 1;
    pf_json_kv_int(out, "next", g.tseq);
    pf_json_key(out, "entries");
    pf_json_arr(out);
    for (int64_t s = first; s <= g.tseq; s++) {
        const tentry *e = &g.traffic[(s - 1) % TRAFFIC_RING];
        if (e->seq != s || e->status < min_status) continue;
        if (*site && strcmp(site, e->site) != 0) continue;
        pf_json_obj(out);
        pf_json_kv_int(out, "seq", s);
        pf_buf_printf(out, ",%s", e->json);
        pf_json_end_obj(out);
    }
    pf_json_end_arr(out);
    pf_mutex_unlock(&g.lock);
    pf_json_end_obj(out);
}
