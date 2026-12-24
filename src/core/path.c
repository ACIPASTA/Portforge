#include "core/path.h"

#include <string.h>

static bool dos_device(const char *seg, size_t n)
{
    static const char *const names[] = {"con", "prn", "aux", "nul", "conin$", "conout$", "clock$"};
    size_t base = 0;
    while (base < n && seg[base] != '.') base++;
    while (base > 0 && seg[base - 1] == ' ') base--;
    for (size_t i = 0; i < PF_COUNT(names); i++)
        if (strlen(names[i]) == base && pf_ieq_n(seg, names[i], base)) return true;
    /* COM1..COM9, LPT1..LPT9 and the superscript digits Windows also accepts */
    if (base >= 4 && (pf_ieq_n(seg, "com", 3) || pf_ieq_n(seg, "lpt", 3))) {
        if (base == 4 && seg[3] >= '0' && seg[3] <= '9') return true;
        if (base == 5 && (unsigned char)seg[3] == 0xC2 &&
            ((unsigned char)seg[4] == 0xB9 || (unsigned char)seg[4] == 0xB2 || (unsigned char)seg[4] == 0xB3))
            return true;
    }
    return false;
}

/* 8.3 aliases such as "SECRET~1.TXT" would reach a file whose long name we
 * refuse to serve. Longer names like "chunk~1a2b3c4d.js" are ordinary. */
static bool short_name(const char *seg, size_t n)
{
    size_t base = 0, i;
    while (base < n && seg[base] != '.') base++;
    if (base > 8 || n - base > 4) return false;
    for (i = base; i > 0 && seg[i - 1] >= '0' && seg[i - 1] <= '9'; i--) {
    }
    return i < base && i > 0 && seg[i - 1] == '~';
}

static bool segment_ok(const char *seg, size_t n)
{
    if (n == 0 || n > 255) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)seg[i];
        if (c < 0x20 || c == 0x7f || strchr("\\:*?\"<>|", c)) return false;
    }
    if (seg[n - 1] == '.' || seg[n - 1] == ' ') return false;
    return !dos_device(seg, n) && !short_name(seg, n);
}

bool pf_path_from_url(const char *raw, size_t len, char *out, size_t cap)
{
    char dec[PF_PATH_MAX];
    size_t o = 0;
    if (len == 0 || raw[0] != '/' || cap < 2) return false;
    int n = pf_url_decode(raw, len, dec, sizeof dec, false);
    if (n < 0 || !pf_utf8_valid(dec, (size_t)n)) return false;
    const char *p = dec, *end = dec + n;
    while (p < end) {
        while (p < end && *p == '/') p++;
        const char *seg = p;
        while (p < end && *p != '/') p++;
        size_t k = (size_t)(p - seg);
        if (k == 0 || (k == 1 && seg[0] == '.')) continue;
        if (k == 2 && seg[0] == '.' && seg[1] == '.') {
            /* Browsers resolve ".." themselves; seeing one here is hostile. */
            return false;
        }
        if (!segment_ok(seg, k) || o + k + 2 > cap) return false;
        out[o++] = '/';
        memcpy(out + o, seg, k);
        o += k;
    }
    if (o == 0 || dec[n - 1] == '/') {
        if (o + 2 > cap) return false;
        out[o++] = '/';
    }
    out[o] = 0;
    return true;
}

bool pf_path_is_hidden(const char *url_path)
{
    static const char *const suffixes[] = {".bak", ".swp", ".swo", ".orig", ".old", "~", ".sql",
                                           ".sqlite", ".pem", ".key", ".pfx", ".p12"};
    if (pf_starts(url_path, "/.well-known/")) url_path += strlen("/.well-known");
    for (const char *p = url_path; *p; p++)
        if (p[0] == '/' && p[1] == '.') return true;
    for (size_t i = 0; i < PF_COUNT(suffixes); i++)
        if (pf_ends_i(url_path, suffixes[i])) return true;
    return false;
}

bool pf_path_inside(const char *root, const char *child)
{
    size_t n = strlen(root);
    while (n > 0 && root[n - 1] == '/') n--;
    if (strlen(child) < n) return false;
#ifdef _WIN32
    if (!pf_ieq_n(root, child, n)) return false;
#else
    if (strncmp(root, child, n) != 0) return false;
#endif
    return child[n] == 0 || child[n] == '/';
}

pf_file pf_path_open(const char *root_real, const char *url_path, char *real, size_t real_cap)
{
    char full[PF_PATH_MAX];
    size_t n = strlen(root_real);
    while (n > 0 && root_real[n - 1] == '/') n--;
    if (!pf_copy_n(full, sizeof full, root_real, n) || !pf_append(full, sizeof full, url_path))
        return PF_BAD_FILE;
    pf_file f = pf_file_open(full, PF_OPEN_READ);
    if (f == PF_BAD_FILE) return PF_BAD_FILE;
    if (!pf_file_realpath(f, real, real_cap) || !pf_path_inside(root_real, real)) {
        pf_file_close(f);
        return PF_BAD_FILE;
    }
    return f;
}
