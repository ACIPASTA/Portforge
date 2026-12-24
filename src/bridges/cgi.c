#include "bridges/cgi.h"

#include "debug/log.h"
#include "portforge/version.h"
#include "supervisor/service.h"

#include <stdlib.h>
#include <string.h>

void pf_cgi_vars(pf_conn *c, const pf_request *req, const pf_script *s, int64_t body_len, pf_var_sink put, void *ctx)
{
    char num[32], path[PF_PATH_MAX];
    put(ctx, "GATEWAY_INTERFACE", "CGI/1.1");
    put(ctx, "SERVER_SOFTWARE", "PortForge/" PF_VERSION);
    put(ctx, "SERVER_PROTOCOL", req->minor ? "HTTP/1.1" : "HTTP/1.0");
    put(ctx, "REQUEST_METHOD", req->method_name);
    put(ctx, "REQUEST_URI", req->target);
    put(ctx, "QUERY_STRING", req->query);
    put(ctx, "DOCUMENT_ROOT", s->root);
    put(ctx, "SCRIPT_FILENAME", s->file);
    put(ctx, "SCRIPT_NAME", s->name);
    put(ctx, "REDIRECT_STATUS", "200"); /* php-cgi refuses to run without it */
    put(ctx, "REMOTE_ADDR", pf_conn_ip(c));
    put(ctx, "SERVER_NAME", req->host[0] ? req->host : "localhost");
    pf_fmt(num, sizeof num, "%u", (unsigned)pf_conn_local_port(c));
    put(ctx, "SERVER_PORT", num);
    put(ctx, "REQUEST_SCHEME", pf_conn_is_tls(c) ? "https" : "http");
    if (pf_conn_is_tls(c)) put(ctx, "HTTPS", "on");
    if (pf_fmt(path, sizeof path, "%s%s", s->name, s->path_info)) put(ctx, "PHP_SELF", path);
    if (s->path_info[0]) put(ctx, "PATH_INFO", s->path_info);
    if (body_len >= 0) {
        pf_fmt(num, sizeof num, "%lld", (long long)body_len);
        put(ctx, "CONTENT_LENGTH", num);
    }
    const char *type = pf_request_header(req, "Content-Type");
    if (type) put(ctx, "CONTENT_TYPE", type);

    for (int i = 0; i < req->header_count; i++) {
        const char *k = req->headers[i].name;
        char name[256] = "HTTP_";
        size_t n = strlen(k);
        /* "Proxy" would become HTTP_PROXY and reroute the script's own
         * requests; "X_Real" would be indistinguishable from "X-Real". */
        if (pf_ieq(k, "Proxy") || pf_ieq(k, "Content-Type") || pf_ieq(k, "Content-Length") || strchr(k, '_') ||
            pf_http_hop_by_hop(k) || n + 6 > sizeof name)
            continue;
        bool first = true;
        for (int j = 0; j < i; j++) first &= !pf_ieq(req->headers[j].name, k);
        if (!first) continue; /* merged into the first occurrence below */
        for (size_t j = 0; j <= n; j++) {
            char ch = k[j];
            name[5 + j] = ch == '-' ? '_' : (ch >= 'a' && ch <= 'z') ? (char)(ch - 32) : ch;
        }
        pf_buf v = {0};
        pf_buf_puts(&v, req->headers[i].value);
        for (int j = i + 1; j < req->header_count; j++)
            if (pf_ieq(req->headers[j].name, k))
                pf_buf_printf(&v, "%s%s", pf_ieq(k, "Cookie") ? "; " : ", ", req->headers[j].value);
        put(ctx, name, pf_buf_str(&v));
        pf_buf_free(&v);
    }
}

/* ---- output --------------------------------------------------------------------- */
void pf_cgi_out_init(pf_cgi_out *o, pf_conn *c)
{
    memset(o, 0, sizeof *o);
    o->conn = c;
    o->head.max = 65536;
}

/* Offset past the blank line that ends the headers, or 0. */
static size_t head_end(const char *s, size_t n)
{
    for (size_t i = 0; i + 1 < n; i++) {
        if (s[i] != '\n') continue;
        if (s[i + 1] == '\n') return i + 2;
        if (i + 2 < n && s[i + 1] == '\r' && s[i + 2] == '\n') return i + 3;
    }
    return 0;
}

static bool start_response(pf_cgi_out *o, size_t end)
{
    pf_header h[PF_MAX_HEADERS];
    int status = 200;
    int64_t length = -1;
    int n = pf_http_split_headers(o->head.data, end, h, PF_MAX_HEADERS, true);
    if (n < 0) return false;
    for (int i = 0; i < n; i++)
        if (pf_ieq(h[i].name, "Location")) status = 302;
    for (int i = 0; i < n; i++) {
        if (pf_ieq(h[i].name, "Status")) {
            int64_t v;
            char code[4];
            pf_copy_n(code, sizeof code, h[i].value, 3);
            if (!pf_parse_i64(code, 200, 599, &v)) return false;
            status = (int)v;
        } else if (pf_ieq(h[i].name, "Content-Length")) {
            if (!pf_parse_i64(h[i].value, 0, INT64_MAX / 2, &length)) length = -1;
        }
    }
    pf_resp_begin(o->conn, status);
    bool type = false;
    for (int i = 0; i < n; i++) {
        if (pf_ieq(h[i].name, "Status") || pf_ieq(h[i].name, "Content-Length")) continue;
        if (pf_ieq(h[i].name, "Content-Type")) type = true;
        pf_resp_header(o->conn, h[i].name, h[i].value);
    }
    if (!type && status != 204 && status != 304) pf_resp_header(o->conn, "Content-Type", "text/html; charset=utf-8");
    o->left = length;
    if (!pf_resp_start(o->conn, length)) o->client_gone = true;
    return true;
}

void pf_cgi_out_feed(pf_cgi_out *o, const char *data, size_t len)
{
    if (o->bad || o->client_gone || len == 0) return;
    if (!o->in_body) {
        if (!pf_buf_put(&o->head, data, len)) {
            o->bad = true;
            return;
        }
        size_t end = head_end(o->head.data, o->head.len);
        if (end == 0) return;
        if (!start_response(o, end)) {
            o->bad = true;
            return;
        }
        o->in_body = true;
        if (o->client_gone) return;
        data = o->head.data + end;
        len = o->head.len - end;
    }
    /* A script that prints more than its Content-Length announced: the rest
     * must not reach the client, which would read it as the next response. */
    if (o->left >= 0) {
        if ((int64_t)len > o->left) len = (size_t)o->left;
        o->left -= (int64_t)len;
    }
    if (len && !pf_resp_write(o->conn, data, len)) o->client_gone = true;
}

bool pf_cgi_out_finish(pf_cgi_out *o)
{
    if (o->client_gone) return true;
    if (o->bad || !o->in_body) return false;
    pf_resp_finish(o->conn);
    return true;
}

void pf_cgi_out_free(pf_cgi_out *o) { pf_buf_free(&o->head); }

void pf_script_errors(const char *source, const char *where, const char *text, size_t len)
{
    while (len > 0) {
        const char *nl = memchr(text, '\n', len);
        size_t n = nl ? (size_t)(nl - text) : len, k = n;
        while (k > 0 && (text[k - 1] == '\r' || text[k - 1] == ' ')) k--;
        if (k > 0) {
            char line[4096];
            pf_copy_n(line, sizeof line, text, k);
            pf_log(pf_level_guess(line), source, "%s [%s]", line, where);
        }
        if (!nl) break;
        text = nl + 1;
        len -= n + 1;
    }
}

/* ---- plain CGI --------------------------------------------------------------------- */
static void put_env(void *ctx, const char *name, const char *value)
{
    pf_cmd *cmd = ctx;
    if (cmd->envc + 2 < (int)PF_COUNT(cmd->env)) pf_cmd_envf(cmd, "%s=%s", name, value);
}

void pf_cgi_handle(pf_conn *c, const pf_request *req, const pf_script *s, const char *program,
                   const char *const *args, const char *tmp_dir, int64_t max_body, int timeout_ms)
{
    pf_cmd cmd = {0};
    pf_proc_spec spec;
    pf_proc p;
    pf_cgi_out out;
    pf_buf errors = {0};
    char err[512] = "", chunk[16384];
    pf_file in = PF_BAD_FILE, err_file = PF_BAD_FILE, rd = PF_BAD_FILE, wr = PF_BAD_FILE;
    int64_t body = 0;
    int st = 0;

    /* Input and error output go through files: with three pipes and one
     * thread, a chatty script and a large upload would block each other. */
    err_file = pf_temp_file(tmp_dir);
    if (pf_request_has_body(req)) {
        in = pf_temp_file(tmp_dir);
        for (;;) {
            int64_t n = pf_body_read(c, chunk, sizeof chunk, &st);
            if (n == 0) break;
            body += n > 0 ? n : 0;
            if (n < 0 || body > max_body || in == PF_BAD_FILE || !pf_file_write(in, chunk, (size_t)n)) {
                pf_file_close(in);
                pf_file_close(err_file);
                pf_resp_error(c, n < 0 ? (st ? st : 400) : body > max_body ? 413 : 500, NULL);
                return;
            }
        }
        pf_file_seek(in, 0);
    }
    pf_cmd_arg(&cmd, program);
    for (size_t i = 0; args && args[i]; i++) pf_cmd_arg(&cmd, args[i]);
    pf_cgi_vars(c, req, s, body, put_env, &cmd);
    pf_dirname(s->file, cmd.cwd, sizeof cmd.cwd);
    pf_proc_spec_init(&spec);
    spec.argv = (const char *const *)cmd.argv;
    spec.env = (const char *const *)cmd.env;
    spec.clean_env = true; /* scripts have no business with our environment */
    spec.cwd = cmd.cwd;
    bool ok = !cmd.failed && err_file != PF_BAD_FILE && pf_pipe(&rd, &wr);
    if (ok) {
        spec.in = in;
        spec.out = wr;
        spec.err = err_file;
        ok = pf_proc_spawn(&spec, &p, err, sizeof err);
    }
    pf_file_close(wr);
    pf_file_close(in);
    pf_cmd_free(&cmd);
    if (!ok) {
        pf_log(PF_ERROR, "cgi", "%s", err[0] ? err : "cannot start the script");
        pf_file_close(rd);
        pf_file_close(err_file);
        pf_resp_error(c, 502, err);
        return;
    }
    pf_cgi_out_init(&out, c);
    int64_t deadline = pf_now_ms() + timeout_ms;
    bool timed_out = false;
    while (!out.client_gone && !out.bad) {
        int64_t left = deadline - pf_now_ms();
        int n = left > 0 ? pf_pipe_read(rd, chunk, sizeof chunk, (int)left) : PF_IO_TIMEOUT;
        if (n > 0) {
            pf_cgi_out_feed(&out, chunk, (size_t)n);
            continue;
        }
        timed_out = n == PF_IO_TIMEOUT;
        break;
    }
    pf_file_close(rd);
    if (timed_out || out.client_gone || !pf_proc_wait(&p, 5000)) pf_proc_kill(&p);
    pf_proc_wait(&p, 5000);
    pf_file_seek(err_file, 0);
    int64_t n = pf_file_read(err_file, chunk, sizeof chunk);
    if (n > 0) pf_script_errors("php", s->name, chunk, (size_t)n);
    pf_file_close(err_file);
    if (timed_out) pf_log(PF_ERROR, "cgi", "%s ran longer than %d s and was ended", s->name, timeout_ms / 1000);
    bool complete = pf_cgi_out_finish(&out);
    if (timed_out && pf_resp_started(c)) pf_resp_abort(c);
    else if (!complete)
        pf_resp_error(c, timed_out ? 504 : 502, timed_out ? "The script took too long." : "The script sent no valid response. See the log for details.");
    pf_buf_free(&errors);
    pf_cgi_out_free(&out);
    pf_proc_close(&p);
}
