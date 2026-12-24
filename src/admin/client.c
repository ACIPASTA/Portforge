#include "admin/client.h"

#include "core/http.h"

#include <stdio.h>
#include <string.h>

typedef struct control {
    char ip[46], token[65];
    unsigned port;
} control;

static bool read_control(const char *home, control *ctl)
{
    char path[PF_PATH_MAX];
    pf_buf b = {0};
    bool ok = pf_fmt(path, sizeof path, "%s/run/control.token", home) && pf_read_file(path, 256, &b) &&
              sscanf(b.data, "%45s %5u %64s", ctl->ip, &ctl->port, ctl->token) == 3 && ctl->port > 0 && ctl->port < 65536;
    pf_buf_free(&b);
    return ok;
}

bool pf_client_url(const char *home, char *out, size_t cap)
{
    control ctl;
    return read_control(home, &ctl) && pf_fmt(out, cap, "http://%s:%u/", ctl.ip, ctl.port);
}

bool pf_client_call(const char *home, const char *path, const char *body, int timeout_ms, int *status, pf_buf *out)
{
    control ctl;
    pf_neterr e;
    pf_buf msg = {0}, in = {0};
    int64_t deadline = pf_now_ms() + timeout_ms;
    *status = 0;
    if (!read_control(home, &ctl)) return false;
    pf_sock s = pf_sock_connect(ctl.ip, (uint16_t)ctl.port, 3000, &e);
    if (s == PF_BAD_SOCK) return false;
    pf_buf_printf(&msg, "%s %s HTTP/1.1\r\nHost: %s:%u\r\nX-PortForge-Token: %s\r\nConnection: close\r\n",
                  body ? "POST" : "GET", path, ctl.ip, ctl.port, ctl.token);
    if (body) pf_buf_printf(&msg, "Content-Type: application/json\r\nContent-Length: %llu\r\n", (unsigned long long)strlen(body));
    pf_buf_puts(&msg, "\r\n");
    if (body) pf_buf_puts(&msg, body);
    size_t off = 0;
    while (off < msg.len) {
        int n = pf_sock_send(s, msg.data + off, msg.len - off, 5000);
        if (n <= 0) break;
        off += (size_t)n;
    }
    while (off == msg.len) {
        char chunk[8192];
        int64_t left = deadline - pf_now_ms();
        int n = left > 0 ? pf_sock_recv(s, chunk, sizeof chunk, (int)left) : 0;
        if (n <= 0) break;
        pf_buf_put(&in, chunk, (size_t)n);
    }
    pf_sock_close(s);
    size_t scan = 0, head = pf_http_head_end(pf_buf_str(&in), in.len, &scan);
    if (head > 0) {
        char line[128];
        int minor;
        pf_copy_n(line, sizeof line, in.data, strcspn(in.data, "\r\n"));
        *status = pf_http_parse_status(line, &minor);
        if (out) pf_buf_put(out, in.data + head, in.len - head);
    }
    memset(msg.data, 0, msg.len);
    pf_buf_free(&msg);
    pf_buf_free(&in);
    return *status == 200;
}
