#include "net/hosts.h"

#include <string.h>

#define BEGIN "# BEGIN PortForge"
#define END "# END PortForge"
#define HOSTS_MAX (8 * 1024 * 1024)

bool pf_hosts_wanted(const char *d)
{
    static const char *const endings[] = {".local", ".test", ".localhost", ".internal", ".lan", ".home.arpa", ".example"};
    uint8_t ip[16];
    if (d[0] == '*' || strcmp(d, "localhost") == 0 || pf_parse_ip(d, ip) || !pf_domain_ok(d)) return false;
    if (!strchr(d, '.')) return true;
    for (size_t i = 0; i < PF_COUNT(endings); i++)
        if (pf_ends_i(d, endings[i])) return true;
    return false;
}

static void collect(void *ctx, const char *d)
{
    pf_buf *b = ctx;
    if (!pf_hosts_wanted(d)) return;
    if (b->len) pf_buf_putc(b, ',');
    pf_buf_puts(b, d);
}

void pf_hosts_names(const pf_config *cfg, pf_buf *out)
{
    for (int i = 0; i < cfg->site_count; i++)
        if (cfg->sites[i].enabled) pf_each_item(cfg->sites[i].domains, collect, out);
}

typedef struct render {
    pf_buf *out;
    const char *eol;
} render;

static void add_name(void *ctx, const char *name)
{
    render *r = ctx;
    if (!pf_hosts_wanted(name)) return;
    pf_buf_printf(r->out, "127.0.0.1 %s%s", name, r->eol);
    pf_buf_printf(r->out, "::1 %s%s", name, r->eol);
}

static bool line_is(const char *p, size_t n, const char *want)
{
    size_t k = strlen(want);
    while (n > 0 && (p[n - 1] == '\r' || p[n - 1] == '\n' || p[n - 1] == ' ')) n--;
    return n == k && memcmp(p, want, k) == 0;
}

void pf_hosts_render(const char *old, size_t len, const char *names, pf_buf *out)
{
    const char *p = old, *end = old + len, *block = NULL;
    render r = {out, len == 0 || memchr(old, '\r', len) ? "\r\n" : "\n"};
#ifndef _WIN32
    if (len == 0) r.eol = "\n";
#endif
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t n = nl ? (size_t)(nl - p) + 1 : (size_t)(end - p);
        if (line_is(p, n, BEGIN)) {
            /* A second start without an end: the first one was damaged. */
            if (block) pf_buf_put(out, block, (size_t)(p - block));
            block = p;
        } else if (block) {
            if (line_is(p, n, END)) block = NULL;
        } else {
            pf_buf_put(out, p, n);
        }
        p += n;
    }
    /* No end marker: somebody edited the block, so nothing of it is dropped. */
    if (block) pf_buf_put(out, block, (size_t)(end - block));
    pf_buf body = {0};
    render b = {&body, r.eol};
    pf_each_item(names, add_name, &b);
    if (body.len) {
        if (out->len && out->data[out->len - 1] != '\n') pf_buf_puts(out, r.eol);
        pf_buf_printf(out, "%s%s%s%s%s", BEGIN, r.eol, body.data, END, r.eol);
    }
    pf_buf_free(&body);
}

bool pf_hosts_current(const char *path, const char *names)
{
    pf_buf old = {0}, now = {0};
    bool ok = pf_read_file(path, HOSTS_MAX, &old);
    if (ok) {
        pf_hosts_render(old.data, old.len, names, &now);
        ok = now.len == old.len && memcmp(pf_buf_str(&now), old.data, old.len) == 0;
    }
    pf_buf_free(&old);
    pf_buf_free(&now);
    return ok;
}

pf_hosts_result pf_hosts_apply(const char *path, const char *backup_dir, const char *names, char *err, size_t err_len)
{
    pf_buf old = {0}, now = {0}, check = {0};
    char backup[PF_PATH_MAX], stamp[24];
    pf_hosts_result res = PF_HOSTS_FAILED;
    if (!pf_read_file(path, HOSTS_MAX, &old)) {
        pf_fmt(err, err_len, "cannot read %s", path);
        goto done;
    }
    if (old.len && memchr(old.data, 0, old.len)) {
        pf_fmt(err, err_len, "%s is not a plain text file, so it was not changed", path);
        goto done;
    }
    pf_hosts_render(old.data, old.len, names, &now);
    if (now.failed) {
        pf_fmt(err, err_len, "out of memory");
        goto done;
    }
    if (now.len == old.len && memcmp(pf_buf_str(&now), old.data, old.len) == 0) {
        res = PF_HOSTS_UNCHANGED;
        goto done;
    }
    pf_stamp(pf_unix_ms(), stamp);
    if (!pf_mkdirs(backup_dir) || !pf_fmt(backup, sizeof backup, "%s/hosts-%s.bak", backup_dir, stamp) ||
        !pf_write_file(backup, old.data, old.len, false)) {
        pf_fmt(err, err_len, "cannot save a copy of the hosts file, so it was not changed");
        goto done;
    }
    /* Written in place: the file keeps its permissions, and in containers it is
     * a mount point that cannot be renamed over. The copy covers a power cut. */
    pf_file f = pf_file_open(path, PF_OPEN_UPDATE);
    if (f == PF_BAD_FILE) {
        pf_remove(backup);
        pf_fmt(err, err_len, "administrator rights are needed to change %s", path);
        res = PF_HOSTS_DENIED;
        goto done;
    }
    bool ok = pf_file_write(f, pf_buf_str(&now), now.len) && pf_file_truncate(f, (int64_t)now.len) && pf_file_sync(f);
    pf_file_close(f);
    ok = ok && pf_read_file(path, HOSTS_MAX, &check) && check.len == now.len &&
         memcmp(pf_buf_str(&check), pf_buf_str(&now), now.len) == 0;
    if (ok) {
        res = PF_HOSTS_OK;
    } else {
        f = pf_file_open(path, PF_OPEN_UPDATE);
        if (f != PF_BAD_FILE) {
            pf_file_write(f, old.data, old.len);
            pf_file_truncate(f, (int64_t)old.len);
            pf_file_sync(f);
            pf_file_close(f);
        }
        pf_fmt(err, err_len, "writing %s failed; the original is kept as %s", path, backup);
    }
done:
    pf_buf_free(&old);
    pf_buf_free(&now);
    pf_buf_free(&check);
    return res;
}
