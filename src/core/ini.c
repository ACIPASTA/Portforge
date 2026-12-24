#include "core/ini.h"

#include <stdlib.h>
#include <string.h>

static void line_free(pf_ini_line *l)
{
    free(l->section);
    free(l->key);
    free(l->value);
    free(l->raw);
}

/* Takes ownership of the strings inside l, even when it fails. */
static bool insert(pf_ini *ini, size_t at, pf_ini_line l)
{
    if (ini->count == ini->cap) {
        size_t cap = ini->cap ? ini->cap * 2 : 64;
        pf_ini_line *p = realloc(ini->lines, cap * sizeof *p);
        if (!p) {
            line_free(&l);
            return false;
        }
        ini->lines = p;
        ini->cap = cap;
    }
    memmove(ini->lines + at + 1, ini->lines + at, (ini->count - at) * sizeof *ini->lines);
    ini->lines[at] = l;
    ini->count++;
    return true;
}

static bool name_ok(const char *s)
{
    if (!*s) return false;
    for (; *s; s++)
        if ((unsigned char)*s < 0x20 || strchr("[]=\"", *s)) return false;
    return true;
}

static bool parse_line(pf_ini *ini, char *section, size_t section_cap, const char *text, size_t n, int number,
                       char *err, size_t err_len)
{
    char *copy = pf_strndup(text, n);
    if (!copy) return false;
    pf_ini_line l = {0};
    l.raw = pf_strdup(copy);
    l.number = number;
    char *s = pf_trim(copy);
    bool ok = true;
    if (*s == 0 || *s == ';' || *s == '#') {
        l.section = pf_strdup(section);
    } else if (*s == '[') {
        size_t m = strlen(s);
        if (s[m - 1] != ']') {
            pf_fmt(err, err_len, "line %d: section header without ]", number);
            ok = false;
        } else {
            s[m - 1] = 0;
            s = pf_trim(s + 1);
            if (!name_ok(s) || !pf_copy(section, section_cap, s)) {
                pf_fmt(err, err_len, "line %d: invalid section name", number);
                ok = false;
            }
            l.section = pf_strdup(section);
            l.header = true;
        }
    } else {
        char *eq = strchr(s, '=');
        if (!eq) {
            pf_fmt(err, err_len, "line %d: expected key = value", number);
            ok = false;
        } else {
            *eq = 0;
            char *k = pf_trim(s), *v = pf_trim(eq + 1);
            size_t vn = strlen(v);
            if (!name_ok(k)) {
                pf_fmt(err, err_len, "line %d: invalid key", number);
                ok = false;
            }
            if (vn >= 2 && v[0] == '"' && v[vn - 1] == '"') {
                v[vn - 1] = 0;
                v++;
            }
            l.section = pf_strdup(section);
            l.key = pf_strdup(k);
            l.value = pf_strdup(v);
            if (ok && pf_ini_get(ini, section, k)) {
                pf_fmt(err, err_len, "line %d: duplicate key \"%s\"", number, k);
                ok = false;
            }
        }
    }
    free(copy);
    if (!ok) {
        line_free(&l);
        return false;
    }
    return insert(ini, ini->count, l);
}

bool pf_ini_parse(pf_ini *ini, const char *text, size_t len, char *err, size_t err_len)
{
    char section[128] = "";
    int number = 1;
    memset(ini, 0, sizeof *ini);
    if (err_len) err[0] = 0;
    if (len >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0) {
        text += 3; /* Notepad's byte-order mark */
        len -= 3;
    }
    if (memchr(text, 0, len) || !pf_utf8_valid(text, len)) {
        pf_fmt(err, err_len, "file is not valid UTF-8 text");
        return false;
    }
    while (len > 0) {
        const char *nl = memchr(text, '\n', len);
        size_t n = nl ? (size_t)(nl - text) : len;
        size_t body = n > 0 && text[n - 1] == '\r' ? n - 1 : n;
        if (!parse_line(ini, section, sizeof section, text, body, number++, err, err_len)) {
            if (err_len && !err[0]) pf_fmt(err, err_len, "out of memory");
            pf_ini_free(ini);
            return false;
        }
        if (!nl) break;
        text = nl + 1;
        len -= n + 1;
    }
    return true;
}

void pf_ini_free(pf_ini *ini)
{
    for (size_t i = 0; i < ini->count; i++) line_free(&ini->lines[i]);
    free(ini->lines);
    memset(ini, 0, sizeof *ini);
}

static pf_ini_line *find(const pf_ini *ini, const char *section, const char *key)
{
    for (size_t i = 0; i < ini->count; i++) {
        pf_ini_line *l = &ini->lines[i];
        if (l->key && strcmp(l->section, section) == 0 && pf_ieq(l->key, key)) return l;
    }
    return NULL;
}

const char *pf_ini_get(const pf_ini *ini, const char *section, const char *key)
{
    const pf_ini_line *l = find(ini, section, key);
    return l ? l->value : NULL;
}

bool pf_ini_has_section(const pf_ini *ini, const char *section)
{
    for (size_t i = 0; i < ini->count; i++)
        if (ini->lines[i].header && strcmp(ini->lines[i].section, section) == 0) return true;
    return false;
}

bool pf_ini_set(pf_ini *ini, const char *section, const char *key, const char *value)
{
    if (!name_ok(section) || !name_ok(key) || strpbrk(value, "\r\n")) return false;
    pf_ini_line *l = find(ini, section, key);
    if (l) {
        char *v = pf_strdup(value);
        if (!v) return false;
        free(l->value);
        free(l->raw);
        l->value = v;
        l->raw = NULL;
        return true;
    }
    if (!pf_ini_has_section(ini, section)) {
        if (ini->count > 0) {
            pf_ini_line blank = {0};
            blank.section = pf_strdup(section);
            blank.raw = pf_strdup("");
            if (!insert(ini, ini->count, blank)) return false;
        }
        pf_ini_line h = {0};
        h.section = pf_strdup(section);
        h.header = true;
        if (!insert(ini, ini->count, h)) return false;
    }
    /* After the section's last key, before trailing blank lines. */
    size_t at = 0;
    for (size_t i = 0; i < ini->count; i++) {
        const pf_ini_line *x = &ini->lines[i];
        if ((x->header || x->key) && strcmp(x->section, section) == 0) at = i + 1;
    }
    pf_ini_line n = {0};
    n.section = pf_strdup(section);
    n.key = pf_strdup(key);
    n.value = pf_strdup(value);
    return insert(ini, at, n);
}

bool pf_ini_remove_section(pf_ini *ini, const char *section)
{
    size_t w = 0;
    bool removed = false;
    for (size_t i = 0; i < ini->count; i++) {
        if (ini->lines[i].section[0] && strcmp(ini->lines[i].section, section) == 0) {
            line_free(&ini->lines[i]);
            removed = true;
        } else {
            ini->lines[w++] = ini->lines[i];
        }
    }
    ini->count = w;
    return removed;
}

bool pf_ini_write(const pf_ini *ini, pf_buf *out)
{
    for (size_t i = 0; i < ini->count; i++) {
        const pf_ini_line *l = &ini->lines[i];
        if (l->raw) {
            pf_buf_puts(out, l->raw);
        } else if (l->header) {
            pf_buf_printf(out, "[%s]", l->section);
        } else {
            size_t n = strlen(l->value);
            bool quote = n > 0 && (l->value[0] == ' ' || l->value[n - 1] == ' ' || l->value[0] == '"');
            pf_buf_printf(out, quote ? "%s = \"%s\"" : "%s = %s", l->key, l->value);
        }
        pf_buf_putc(out, '\n');
    }
    return !out->failed;
}
