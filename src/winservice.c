#include "winservice.h"

#include "admin/app.h"

#include <string.h>

#define NAME L"PortForge"
/* Twice, because Microsoft's compiler refuses to join wide and narrow text. */
#define ACCOUNT "NT SERVICE\\PortForge"
#define ACCOUNT_W L"NT SERVICE\\PortForge"

static SERVICE_STATUS_HANDLE g_handle;
static SERVICE_STATUS g_status;
static char g_home[PF_PATH_MAX];

static int fail(const char *what)
{
    DWORD e = GetLastError();
    fprintf(stderr, "portforge: %s (error %lu)%s\n", what, e,
            e == ERROR_ACCESS_DENIED ? ". Run this from an administrator prompt." : "");
    return 1;
}

static bool to_wide(const char *s, wchar_t *out, int cap) { return MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap) > 0; }

/* The default lives in ProgramData, which belongs to no particular user. */
static bool service_home(const char *home, char *out, size_t cap)
{
    char base[PF_PATH_MAX];
    if (*home) return pf_app_find_home(home, out, cap);
    return pf_getenv("ProgramData", base, sizeof base) && pf_fmt(out, cap, "%s/PortForge", base) && pf_mkdirs(out);
}

/* ---- running ----------------------------------------------------------------------- */
static void report(DWORD state, DWORD code, DWORD hint_ms)
{
    g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_status.dwCurrentState = state;
    g_status.dwWin32ExitCode = code;
    g_status.dwWaitHint = hint_ms;
    g_status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_PRESHUTDOWN : 0;
    g_status.dwCheckPoint = state == SERVICE_RUNNING || state == SERVICE_STOPPED ? 0 : g_status.dwCheckPoint + 1;
    SetServiceStatus(g_handle, &g_status);
}

static DWORD WINAPI control(DWORD code, DWORD type, LPVOID data, LPVOID ctx)
{
    (void)type;
    (void)data;
    (void)ctx;
    if (code == SERVICE_CONTROL_STOP || code == SERVICE_CONTROL_PRESHUTDOWN) {
        report(SERVICE_STOP_PENDING, 0, 150000);
        pf_shutdown_request();
        return NO_ERROR;
    }
    return code == SERVICE_CONTROL_INTERROGATE ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
}

static void keep_reporting(void *arg)
{
    pf_atomic *stop = arg;
    while (!pf_atomic_get(stop)) {
        for (int i = 0; i < 20 && !pf_atomic_get(stop); i++) pf_sleep_ms(100);
        if (!pf_atomic_get(stop)) report(SERVICE_STOP_PENDING, 0, 30000);
    }
}

static void WINAPI service_main(DWORD argc, LPWSTR *argv)
{
    char err[1024];
    pf_atomic stopped = {0};
    pf_thread t;
    (void)argc;
    (void)argv;
    g_handle = RegisterServiceCtrlHandlerExW(NAME, control, NULL);
    if (!g_handle) return;
    report(SERVICE_START_PENDING, 0, 60000);
    pf_shutdown_install();
    pf_app *a = pf_app_start(g_home, false, err, sizeof err);
    if (!a) {
        report(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR, 0);
        return;
    }
    report(SERVICE_RUNNING, 0, 0);
    pf_shutdown_wait(-1);
    report(SERVICE_STOP_PENDING, 0, 30000);
    /* A large database may need minutes to flush; tell the system we live. */
    bool reporting = pf_thread_start(&t, keep_reporting, &stopped);
    pf_app_stop(a);
    pf_atomic_set(&stopped, 1);
    if (reporting) pf_thread_join(t);
    report(SERVICE_STOPPED, 0, 0);
}

static int run_service(const char *home)
{
    static wchar_t name[] = NAME;
    SERVICE_TABLE_ENTRYW table[] = {{name, service_main}, {NULL, NULL}};
    if (!service_home(home, g_home, sizeof g_home)) return 1;
    return StartServiceCtrlDispatcherW(table) ? 0 : fail("this command is for the Windows service manager");
}

/* ---- installing --------------------------------------------------------------------------- */
/* Administrators, the system, the service and the person who installs it may
 * use the folder. Other accounts get nothing: it holds database files. */
static bool protect(const char *home)
{
    char root[PF_PATH_MAX], user[256], err[256];
    wchar_t who[256], domain[256], full[600];
    DWORD n = PF_COUNT(who), d = GetEnvironmentVariableW(L"USERDOMAIN", domain, PF_COUNT(domain));
    pf_cmd cmd = {0};
    pf_buf out = {0};
    pf_run r;
    if (!pf_getenv("SystemRoot", root, sizeof root)) return false;
    pf_cmd_argf(&cmd, "%s/System32/icacls.exe", root);
    pf_cmd_arg(&cmd, home);
    pf_cmd_arg(&cmd, "/inheritance:r");
    pf_cmd_arg(&cmd, "/grant:r");
    pf_cmd_arg(&cmd, "*S-1-5-18:(OI)(CI)F");
    pf_cmd_arg(&cmd, "*S-1-5-32-544:(OI)(CI)F");
    pf_cmd_arg(&cmd, ACCOUNT ":(OI)(CI)M");
    if (GetUserNameW(who, &n) && d > 0 && d < PF_COUNT(domain) && _wcsicmp(who, L"SYSTEM") != 0) {
        swprintf(full, PF_COUNT(full), L"%ls\\%ls:(OI)(CI)M", domain, who);
        if (WideCharToMultiByte(CP_UTF8, 0, full, -1, user, sizeof user, NULL, NULL) > 0) pf_cmd_arg(&cmd, user);
    }
    out.max = 65536;
    bool ok = pf_cmd_run(&cmd, PF_BAD_FILE, PF_BAD_FILE, &out, 60000, &r, err, sizeof err) && r.exit_code == 0;
    if (!ok) fprintf(stderr, "%s", pf_buf_str(&out));
    pf_cmd_free(&cmd);
    pf_buf_free(&out);
    return ok;
}

static int install(const char *home)
{
    char exe[PF_PATH_MAX], dir[PF_PATH_MAX], line[PF_PATH_MAX * 3];
    wchar_t wide[PF_PATH_MAX * 3];
    if (!service_home(home, dir, sizeof dir) || !pf_exe_path(exe, sizeof exe) ||
        !pf_fmt(line, sizeof line, "\"%s\" service run --home \"%s\"", exe, dir))
        return fail("the folder cannot be used");
    for (char *p = line; *p; p++)
        if (*p == '/') *p = '\\';
    if (!to_wide(line, wide, PF_COUNT(wide))) return fail("the path is too long");
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CREATE_SERVICE);
    if (!scm) return fail("cannot reach the service manager");
    SC_HANDLE s = CreateServiceW(scm, NAME, L"PortForge", SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
                                 SERVICE_ERROR_NORMAL, wide, NULL, NULL, NULL, ACCOUNT_W, NULL);
    int rc = 0;
    if (!s) {
        rc = GetLastError() == ERROR_SERVICE_EXISTS ? (fputs("The service is already installed.\n", stderr), 1) : fail("cannot create the service");
    } else {
        static wchar_t text[] = L"Local web development stack: web server, PHP, Java and database supervision.";
        SERVICE_DESCRIPTIONW desc = {text};
        SERVICE_DELAYED_AUTO_START_INFO delayed = {TRUE};
        SERVICE_PRESHUTDOWN_INFO pre = {150000};
        SC_ACTION again[] = {{SC_ACTION_RESTART, 5000}, {SC_ACTION_RESTART, 30000}, {SC_ACTION_NONE, 0}};
        SERVICE_FAILURE_ACTIONSW failure = {3600, NULL, NULL, 3, again};
        ChangeServiceConfig2W(s, SERVICE_CONFIG_DESCRIPTION, &desc);
        ChangeServiceConfig2W(s, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &delayed);
        ChangeServiceConfig2W(s, SERVICE_CONFIG_PRESHUTDOWN_INFO, &pre);
        ChangeServiceConfig2W(s, SERVICE_CONFIG_FAILURE_ACTIONS, &failure);
        if (!protect(dir)) rc = fail("the folder's permissions could not be set");
        else if (!StartServiceW(s, 0, NULL)) rc = fail("the service was installed but did not start");
        else printf("The service was installed and started. Its folder is %s\n", dir);
        CloseServiceHandle(s);
    }
    CloseServiceHandle(scm);
    return rc;
}

static int uninstall(void)
{
    SERVICE_STATUS st;
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    SC_HANDLE s = scm ? OpenServiceW(scm, NAME, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE) : NULL;
    if (!s) {
        int rc = GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST ? 0 : fail("cannot open the service");
        if (scm) CloseServiceHandle(scm);
        return rc;
    }
    ControlService(s, SERVICE_CONTROL_STOP, &st);
    for (int i = 0; i < 1500 && QueryServiceStatus(s, &st) && st.dwCurrentState != SERVICE_STOPPED; i++) pf_sleep_ms(100);
    int rc = DeleteService(s) ? 0 : fail("cannot remove the service");
    if (rc == 0) puts("The service was removed. Its data was kept.");
    CloseServiceHandle(s);
    CloseServiceHandle(scm);
    return rc;
}

int pf_winservice(const char *action, const char *home)
{
    if (strcmp(action, "install") == 0) return install(home);
    if (strcmp(action, "uninstall") == 0) return uninstall();
    if (strcmp(action, "run") == 0) return run_service(home);
    fputs("Usage: portforge service install|uninstall [--home FOLDER]\n", stderr);
    return 2;
}
