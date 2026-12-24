/* The portforge program: runs the stack, or controls a running one. */
#include "admin/app.h"
#include "admin/client.h"
#include "core/json.h"
#include "net/hosts.h"
#include "portforge/version.h"
#ifdef _WIN32
#include "winservice.h"
#endif

#include <stdlib.h>
#include <string.h>

static const char USAGE[] =
    "PortForge " PF_VERSION " - local and network web development stack\n"
    "\n"
    "Usage: portforge [command] [--home FOLDER]\n"
    "\n"
    "  run                 start in this window; Ctrl+C stops cleanly (default)\n"
    "  status              show the services of the running instance\n"
    "  open                open the control panel in the browser\n"
    "  start|stop|restart SERVICE\n"
    "                      SERVICE is http, php, java, database or all\n"
    "  shutdown            stop the running instance and all its services\n"
    "  check               validate the configuration file\n"
    "  hosts show|apply|remove\n"
    "                      entries for local domains in the system's hosts file\n"
#ifdef _WIN32
    "  service install|uninstall\n"
    "                      run at system start (needs administrator rights)\n"
#endif
    "  version, help\n"
    "\n"
    "Without --home, PORTFORGE_HOME, a portforge.portable file next to the program,\n"
    "or the per-user default folder decides where everything is stored.\n";

static int fail(const char *msg)
{
    fprintf(stderr, "portforge: %s\n", msg);
    return 1;
}

static int not_running(void)
{
    fputs("PortForge is not running.\n", stderr);
    return 3;
}

static int run(const char *home, bool quiet)
{
    char err[1024];
    pf_shutdown_install();
    pf_app *a = pf_app_start(home, !quiet, err, sizeof err);
    if (!a) {
        pf_shutdown_complete();
        return fail(err);
    }
    if (!quiet) {
        fprintf(stderr, "\n  Control panel: http://127.0.0.1:%u\n  Ctrl+C stops everything cleanly.\n\n", (unsigned)a->admin_port);
        fflush(stderr);
    }
    pf_shutdown_wait(-1);
    pf_app_stop(a);
    pf_shutdown_complete();
    return 0;
}

static int status(const char *home)
{
    pf_buf out = {0};
    int st;
    if (!pf_client_call(home, "/api/status", NULL, 10000, &st, &out)) {
        pf_buf_free(&out);
        return not_running();
    }
    pf_json *j = pf_json_parse(pf_buf_str(&out), out.len);
    const pf_json *http = pf_json_get(j, "http"), *db = pf_json_get(j, "database"), *list = pf_json_get(j, "services");
    char url[64] = "";
    pf_client_url(home, url, sizeof url);
    printf("PortForge %s, %s mode\n%s\n\n", pf_json_get_str(j, "version", "?"), pf_json_get_str(j, "mode", "?"), url);
    printf("%-16s %-10s port %lld %s\n", "http", pf_json_get_str(http, "state", "?"), (long long)pf_json_get_int(http, "port", 0),
           pf_json_get_str(http, "error", ""));
    for (const pf_json *s = list ? list->child : NULL; s; s = s->next)
        printf("%-16s %-10s process %lld, restarts %lld %s\n", pf_json_get_str(s, "name", "?"), pf_json_get_str(s, "state", "?"),
               (long long)pf_json_get_int(s, "pid", 0), (long long)pf_json_get_int(s, "restarts", 0), pf_json_get_str(s, "error", ""));
    if (!pf_json_get_bool(db, "installed", false)) printf("\nNo MariaDB or MySQL installation was found.\n");
    pf_json_free(j);
    pf_buf_free(&out);
    return 0;
}

static int command(const char *home, const char *path, const char *body, int timeout_ms)
{
    pf_buf out = {0};
    int st;
    bool ok = pf_client_call(home, path, body, timeout_ms, &st, &out);
    if (!ok && st) {
        pf_json *j = pf_json_parse(pf_buf_str(&out), out.len);
        fail(pf_json_get_str(j, "error", "the request failed"));
        pf_json_free(j);
    }
    pf_buf_free(&out);
    return ok ? 0 : st ? 1 : not_running();
}

static int service_command(const char *home, const char *action, const char *name)
{
    pf_buf body = {0};
    pf_json_obj(&body);
    pf_json_kv_str(&body, "name", name);
    pf_json_kv_str(&body, "action", action);
    pf_json_end_obj(&body);
    int rc = command(home, "/api/service", pf_buf_str(&body), 180000);
    pf_buf_free(&body);
    return rc;
}

static int stop_instance(const char *home)
{
    char lock[PF_PATH_MAX];
    int rc = command(home, "/api/shutdown", "{}", 10000);
    if (rc != 0 || !pf_fmt(lock, sizeof lock, "%s/run/portforge.lock", home)) return rc;
    /* The lock is released last, after the database has flushed. */
    for (int i = 0; i < 1500; i++) {
        pf_file f = pf_lock_file(lock);
        if (f != PF_BAD_FILE) {
            pf_file_close(f);
            puts("PortForge has stopped.");
            return 0;
        }
        pf_sleep_ms(100);
    }
    return fail("still shutting down");
}

static pf_config *read_config(const pf_paths *p, pf_buf *problems)
{
    pf_buf text = {0};
    pf_config *cfg = malloc(sizeof *cfg);
    bool ok = false;
    if (cfg && !pf_read_file(p->ini, 1024 * 1024, &text)) pf_buf_printf(problems, "cannot read %s\n", p->ini);
    else if (cfg) ok = pf_config_parse(cfg, pf_buf_str(&text), text.len, problems);
    pf_buf_free(&text);
    if (ok) return cfg;
    free(cfg);
    return NULL;
}

static int check(const char *home)
{
    pf_paths p;
    pf_buf problems = {0};
    pf_app_paths(home, &p);
    pf_config *cfg = read_config(&p, &problems);
    if (cfg) printf("%s is valid (%d sites).\n", p.ini, cfg->site_count);
    else fputs(pf_buf_str(&problems), stderr);
    int rc = cfg ? 0 : 1;
    free(cfg);
    pf_buf_free(&problems);
    return rc;
}

static int hosts_done(pf_hosts_result r, const char *err)
{
    if (r != PF_HOSTS_OK && r != PF_HOSTS_UNCHANGED) return fail(err);
    puts(r == PF_HOSTS_OK ? "The hosts file was updated." : "The hosts file is already up to date.");
    return 0;
}

static int hosts_remove(const char *home)
{
    char err[512] = "";
    pf_paths p;
    pf_app_paths(home, &p);
    return hosts_done(pf_hosts_apply(p.hosts, p.backups, "", err, sizeof err), err);
}

static int hosts(const char *home, bool apply)
{
    char err[512] = "";
    pf_paths p;
    pf_buf problems = {0}, names = {0};
    pf_app_paths(home, &p);
    pf_config *cfg = read_config(&p, &problems);
    int rc = 1;
    if (!cfg) {
        fputs(pf_buf_str(&problems), stderr);
    } else {
        pf_hosts_names(cfg, &names);
        if (!apply) {
            printf("%s\nLocal domains: %s\n%s\n", p.hosts, names.len ? names.data : "(none)",
                   pf_hosts_current(p.hosts, pf_buf_str(&names)) ? "The file is up to date." : "The file needs an update: portforge hosts apply");
            rc = 0;
        } else {
            rc = hosts_done(pf_hosts_apply(p.hosts, p.backups, pf_buf_str(&names), err, sizeof err), err);
        }
    }
    free(cfg);
    pf_buf_free(&problems);
    pf_buf_free(&names);
    return rc;
}

static int panel(const char *home)
{
    char url[128];
    int st;
    if (!pf_client_url(home, url, sizeof url) || !pf_client_call(home, "/api/session", NULL, 5000, &st, NULL)) return not_running();
    puts(url);
    return pf_open_url(url) ? 0 : 1;
}

static int dispatch(int argc, char **argv)
{
    const char *home_arg = "", *words[3] = {"run", "", ""};
    char home[PF_PATH_MAX];
    int n = 0;
    bool quiet = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--home") == 0 && i + 1 < argc) home_arg = argv[++i];
        else if (strcmp(argv[i], "--quiet") == 0) quiet = true;
        else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) words[0] = "help";
        else if (strcmp(argv[i], "--version") == 0) words[0] = "version";
        else if (argv[i][0] != '-' && n < 3) words[n++] = argv[i];
        else {
            fprintf(stderr, "portforge: unexpected argument \"%s\"\n\n%s", argv[i], USAGE);
            return 2;
        }
    }
    const char *cmd = words[0];
    if (strcmp(cmd, "help") == 0) {
        fputs(USAGE, stdout);
        return 0;
    }
    if (strcmp(cmd, "version") == 0) {
        puts("PortForge " PF_VERSION);
        return 0;
    }
#ifdef _WIN32
    if (strcmp(cmd, "service") == 0) return pf_winservice(words[1], home_arg);
#endif
    if (!pf_app_find_home(home_arg, home, sizeof home)) return fail("the home folder cannot be used");
    if (strcmp(cmd, "run") == 0) return run(home, quiet);
    if (strcmp(cmd, "status") == 0) return status(home);
    if (strcmp(cmd, "open") == 0) return panel(home);
    if (strcmp(cmd, "shutdown") == 0) return stop_instance(home);
    if (strcmp(cmd, "check") == 0) return check(home);
    if (strcmp(cmd, "hosts") == 0 && (strcmp(words[1], "show") == 0 || strcmp(words[1], "apply") == 0))
        return hosts(home, strcmp(words[1], "apply") == 0);
    if (strcmp(cmd, "hosts") == 0 && strcmp(words[1], "remove") == 0) return hosts_remove(home);
    if ((strcmp(cmd, "start") == 0 || strcmp(cmd, "stop") == 0 || strcmp(cmd, "restart") == 0) && words[1][0])
        return service_command(home, cmd, words[1]);
    fputs(USAGE, stderr);
    return 2;
}

int main(int argc, char **argv)
{
    char **args = pf_utf8_args(&argc, argv);
    if (!pf_pal_init()) return fail("the system could not be initialised");
    int rc = dispatch(argc, args);
    pf_pal_cleanup();
    return rc;
}
