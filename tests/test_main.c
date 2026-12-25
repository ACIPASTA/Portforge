#include "test.h"

#include <stdio.h>

static int g_failed, g_test_failed;
static bool g_skipped;
static char g_dir[PF_PATH_MAX], g_program[PF_PATH_MAX];
static pf_atomic g_limit; /* when it counts as hanging; 0 = no test runs, -1 = all done */

void test_fail(const char *file, int line, const char *fmt, ...)
{
    va_list ap;
    g_test_failed++;
    if (g_test_failed > 20) return;
    printf("    %s:%d: ", pf_basename(file), line);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

/* Ends the program when a test hangs, and says which one it was. */
static void watch(void *arg)
{
    (void)arg;
    while (pf_atomic_get(&g_limit) >= 0) {
        int64_t limit = pf_atomic_get(&g_limit);
        if (limit > 0 && pf_now_ms() > limit) {
            printf("HANGS\n");
            fflush(stdout);
            _Exit(3);
        }
        pf_sleep_ms(50);
    }
}

void test_skip(const char *why)
{
    printf("    skipped: %s\n", why);
    g_skipped = true;
}

/* ---- scratch folder ------------------------------------------------------------ */
typedef struct tree {
    const char *dir;
} tree;

static void remove_tree(const char *dir);

static bool remove_entry(void *ctx, const char *name, const pf_statinfo *st)
{
    tree *t = ctx;
    char path[PF_PATH_MAX];
    if (!pf_fmt(path, sizeof path, "%s/%s", t->dir, name)) return true;
    if (st->is_dir) remove_tree(path);
    else pf_remove(path);
    return true;
}

static void remove_tree(const char *dir)
{
    tree t = {dir};
    pf_list_dir(dir, remove_entry, &t);
    pf_remove_dir(dir);
}

const char *test_dir(void)
{
    char tag[9], base[PF_PATH_MAX], path[PF_PATH_MAX];
    if (g_dir[0]) return g_dir;
    if (!pf_getenv("PF_TEST_TMP", base, sizeof base)) {
        pf_exe_path(path, sizeof path);
        pf_dirname(path, base, sizeof base);
    }
    pf_random_hex(tag, sizeof tag, 4);
    /* The odd characters are on purpose: user names look like this. The last
     * one is in no character set of Windows, whatever its language. */
    if (!pf_fmt(path, sizeof path, "%s/tmp %s \xC3\xBC\xC4\x9F\xE2\xB4\xB0", base, tag) || !pf_mkdirs(path) ||
        !pf_realpath(path, g_dir, sizeof g_dir)) {
        printf("cannot create a test folder in %s\n", base);
        exit(2);
    }
    return g_dir;
}

const char *test_program(const char *name)
{
    char path[PF_PATH_MAX], dir[PF_PATH_MAX];
    pf_exe_path(path, sizeof path);
    pf_dirname(path, dir, sizeof dir);
#ifdef _WIN32
    pf_fmt(g_program, sizeof g_program, "%s/%s.exe", dir, name);
#else
    pf_fmt(g_program, sizeof g_program, "%s/%s", dir, name);
#endif
    return g_program;
}

int main(int argc, char **argv)
{
    int run = 0, skipped = 0;
    int64_t seconds = 180;
    char text[16];
    pf_thread watcher;
    char **args = pf_utf8_args(&argc, argv);
    if (!pf_pal_init()) return 2;
    if (pf_getenv("PF_TEST_SECONDS", text, sizeof text)) pf_parse_i64(text, 1, 86400, &seconds);
    if (!pf_thread_start(&watcher, watch, NULL)) return 2;
    for (const pf_test *t = pf_tests; t->name; t++) {
        bool wanted = argc < 2;
        for (int i = 1; i < argc; i++) wanted = wanted || strstr(t->name, args[i]);
        if (!wanted) continue;
        int64_t start = pf_now_ms();
        g_test_failed = 0;
        g_skipped = false;
        printf("  %-44s", t->name);
        fflush(stdout);
        pf_atomic_set(&g_limit, start + seconds * 1000);
        t->fn();
        pf_atomic_set(&g_limit, 0);
        run++;
        if (g_skipped && !g_test_failed) skipped++;
        else printf("%s  %lld ms\n", g_test_failed ? "FAILED" : "ok", (long long)(pf_now_ms() - start));
        if (g_test_failed) g_failed++;
        if (g_dir[0]) remove_tree(g_dir);
        g_dir[0] = 0;
        fflush(stdout);
    }
    pf_atomic_set(&g_limit, -1);
    pf_thread_join(watcher);
    printf("%d tests, %d failed, %d skipped\n", run, g_failed, skipped);
    pf_pal_cleanup();
    return g_failed ? 1 : 0;
}
