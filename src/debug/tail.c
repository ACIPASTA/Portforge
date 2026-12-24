#include "debug/tail.h"

#include <stdlib.h>
#include <string.h>

#define MAX_FILES 80
#define MAX_STEP (256 * 1024)
#define LINE_MAX_LEN 2000

typedef struct followed {
    char path[PF_PATH_MAX], source[32];
    int64_t off;
    pf_level last; /* stack traces continue the entry above */
} followed;

struct pf_tail {
    followed f[MAX_FILES];
    int n;
};

pf_tail *pf_tail_create(void) { return calloc(1, sizeof(pf_tail)); }
void pf_tail_free(pf_tail *t) { free(t); }

void pf_tail_add(pf_tail *t, const char *path, const char *source)
{
    pf_statinfo st;
    for (int i = 0; i < t->n; i++)
        if (strcmp(t->f[i].path, path) == 0) return;
    if (t->n == MAX_FILES) return;
    followed *f = &t->f[t->n++];
    pf_copy(f->path, sizeof f->path, path);
    pf_copy(f->source, sizeof f->source, source);
    f->off = pf_stat(path, &st) ? st.size : 0;
    f->last = PF_INFO;
}

static void line(followed *f, char *text, size_t n)
{
    bool more = text[0] == '\t' || text[0] == ' ' || pf_starts(text, "Caused by:") || pf_starts(text, "Stack trace:") ||
                text[0] == '#';
    if (n > LINE_MAX_LEN) n = LINE_MAX_LEN;
    text[n] = 0;
    while (n > 0 && (text[n - 1] == '\r' || text[n - 1] == ' ')) text[--n] = 0;
    if (n == 0) return;
    if (!more) f->last = pf_level_guess(text);
    pf_log_line(f->last, f->source, text);
}

static void follow(followed *f, char *chunk)
{
    pf_statinfo st;
    if (!pf_stat(f->path, &st) || st.size == f->off) return;
    if (st.size < f->off) f->off = 0; /* rotated or emptied */
    if (st.size - f->off > 16 * MAX_STEP) f->off = st.size - MAX_STEP; /* a flood: skip ahead */
    pf_file h = pf_file_open(f->path, PF_OPEN_READ);
    if (h == PF_BAD_FILE) return;
    int64_t n = pf_file_pread(h, chunk, MAX_STEP, f->off);
    pf_file_close(h);
    size_t used = 0;
    while (n > 0 && used < (size_t)n) {
        char *nl = memchr(chunk + used, '\n', (size_t)n - used);
        size_t len = nl ? (size_t)(nl - (chunk + used)) : (size_t)n - used;
        if (!nl && len < LINE_MAX_LEN) break; /* half a line: wait for the rest */
        size_t step = nl ? len + 1 : len;
        line(f, chunk + used, len);
        used += step;
    }
    f->off += (int64_t)used;
}

void pf_tail_poll(pf_tail *t)
{
    char *chunk = malloc(MAX_STEP + 1);
    if (!chunk) return;
    for (int i = 0; i < t->n; i++) follow(&t->f[i], chunk);
    free(chunk);
}
