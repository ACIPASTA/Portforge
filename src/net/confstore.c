#include "net/confstore.h"

#include "core/json.h"

#include <stdlib.h>
#include <string.h>

#define STAMP_LEN 19 /* 20260131-120000-123 */
#define MAX_FOUND 500

static bool stamp_ok(const char *s)
{
    if (strlen(s) != STAMP_LEN) return false;
    for (int i = 0; i < STAMP_LEN; i++)
        if (i == 8 || i == 15 ? s[i] != '-' : s[i] < '0' || s[i] > '9') return false;
    return true;
}

typedef struct found {
    char stamp[STAMP_LEN + 1];
    int64_t size;
} found;

typedef struct search {
    const char *prefix; /* "my.ini." */
    found v[MAX_FOUND];
    int n;
} search;

static bool collect(void *ctx, const char *name, const pf_statinfo *st)
{
    search *s = ctx;
    size_t n = strlen(s->prefix);
    if (!st->is_file || !pf_starts(name, s->prefix) || !stamp_ok(name + n)) return true;
    pf_copy(s->v[s->n].stamp, sizeof s->v[0].stamp, name + n);
    s->v[s->n].size = st->size;
    return ++s->n < MAX_FOUND;
}

static int newest_first(const void *a, const void *b) { return strcmp(((const found *)b)->stamp, ((const found *)a)->stamp); }

static search *versions(const char *path, const char *dir, char *prefix, size_t cap)
{
    search *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    pf_fmt(prefix, cap, "%s.", pf_basename(path));
    s->prefix = prefix;
    pf_list_dir(dir, collect, s);
    qsort(s->v, (size_t)s->n, sizeof s->v[0], newest_first);
    return s;
}

static bool version_path(const char *path, const char *dir, const char *version, char *out, size_t cap)
{
    return stamp_ok(version) && pf_fmt(out, cap, "%s/%s.%s", dir, pf_basename(path), version);
}

bool pf_conf_archive(const char *path, const char *dir)
{
    char prefix[128], stamp[24], to[PF_PATH_MAX];
    pf_buf now = {0}, last = {0};
    if (!pf_exists(path)) return true;
    bool ok = pf_mkdirs(dir) && pf_read_file(path, PF_CONF_MAX, &now);
    search *s = ok ? versions(path, dir, prefix, sizeof prefix) : NULL;
    if (!s) {
        pf_buf_free(&now);
        return false;
    }
    /* Saving the same content again must not push older versions out. */
    bool same = s->n > 0 && version_path(path, dir, s->v[0].stamp, to, sizeof to) &&
                pf_read_file(to, PF_CONF_MAX, &last) && last.len == now.len && memcmp(last.data, now.data, now.len) == 0;
    if (!same) {
        pf_stamp(pf_unix_ms(), stamp);
        ok = version_path(path, dir, stamp, to, sizeof to) && pf_write_file(to, now.data, now.len, true);
        for (int i = PF_CONF_VERSIONS - 1; ok && i < s->n; i++)
            if (version_path(path, dir, s->v[i].stamp, to, sizeof to)) pf_remove(to);
    }
    free(s);
    pf_buf_free(&now);
    pf_buf_free(&last);
    return ok;
}

bool pf_conf_save(const char *path, const char *dir, const char *text, size_t len)
{
    return len <= PF_CONF_MAX && pf_conf_archive(path, dir) && pf_write_file(path, text, len, true);
}

void pf_conf_versions_json(const char *path, const char *dir, pf_buf *out)
{
    char prefix[128];
    search *s = versions(path, dir, prefix, sizeof prefix);
    pf_json_arr(out);
    for (int i = 0; s && i < s->n; i++) {
        const char *t = s->v[i].stamp;
        char iso[32];
        pf_fmt(iso, sizeof iso, "%.4s-%.2s-%.2sT%.2s:%.2s:%.2s.%.3sZ", t, t + 4, t + 6, t + 9, t + 11, t + 13, t + 16);
        pf_json_obj(out);
        pf_json_kv_str(out, "version", t);
        pf_json_kv_str(out, "time", iso);
        pf_json_kv_int(out, "size", s->v[i].size);
        pf_json_end_obj(out);
    }
    pf_json_end_arr(out);
    free(s);
}

bool pf_conf_read_version(const char *path, const char *dir, const char *version, pf_buf *out)
{
    char from[PF_PATH_MAX];
    return version_path(path, dir, version, from, sizeof from) && pf_read_file(from, PF_CONF_MAX, out);
}
