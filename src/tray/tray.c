/* Notification-area controller for Windows.
 *
 * It holds no logic of its own: every command goes through the same local API
 * as the control panel. The core keeps running when the tray is closed. */
#include "admin/app.h"
#include "admin/client.h"
#include "core/json.h"

#include <shellapi.h>
#include <string.h>

#define WM_TRAY (WM_APP + 1)
#define WM_STATE (WM_APP + 2)
#define CLASS_NAME L"PortForgeTray"

enum { CMD_OPEN = 100, CMD_START_CORE, CMD_STOP_CORE, CMD_SITES, CMD_EXIT, CMD_SHOW, CMD_SERVICE = 200 };
typedef enum text_id {
    T_OPEN,
    T_START_CORE,
    T_STOP_CORE,
    T_SITES,
    T_EXIT,
    T_START,
    T_STOP,
    T_RESTART,
    T_ALL,
    T_RUNNING,
    T_STOPPED,
    T_FAILED,
    T_DATABASE,
    T_WEB,
    T_COUNT
} text_id;

static const wchar_t *const EN[T_COUNT] = {
    L"Open control panel", L"Start PortForge", L"Stop PortForge", L"Open sites folder", L"Close this icon", L"Start",
    L"Stop", L"Restart", L"All services", L"PortForge is running", L"PortForge is stopped",
    L"PortForge did not start. Run \"portforge run\" in a terminal to see why.", L"Database", L"Web server"};
static const wchar_t *const TR[T_COUNT] = {
    L"Kontrol panelini a\u00e7", L"PortForge'u ba\u015flat", L"PortForge'u durdur", L"Siteler klas\u00f6r\u00fcn\u00fc a\u00e7",
    L"Bu simgeyi kapat", L"Ba\u015flat", L"Durdur", L"Yeniden ba\u015flat", L"T\u00fcm servisler",
    L"PortForge \u00e7al\u0131\u015f\u0131yor", L"PortForge durduruldu",
    L"PortForge ba\u015flat\u0131lamad\u0131. Nedenini g\u00f6rmek i\u00e7in terminalde \"portforge run\" \u00e7al\u0131\u015ft\u0131r\u0131n.",
    L"Veritaban\u0131", L"Web sunucusu"};

static const char *const SERVICES[] = {"http", "php", "java", "database", "all"};
static const char *const ACTIONS[] = {"start", "stop", "restart"};

static const wchar_t *const *g_text = EN;
static HWND g_window;
static NOTIFYICONDATAW g_icon;
static char g_home[PF_PATH_MAX];
static bool g_up, g_open_when_up;
static UINT g_taskbar_created;

/* ---- work that may take a while runs on its own thread --------------------------------- */
typedef struct job {
    char path[64], body[128];
} job;

static void run_job(void *arg)
{
    job *j = arg;
    int status;
    pf_client_call(g_home, j->path, j->body, 180000, &status, NULL);
    free(j);
}

static void send_command(const char *path, const char *body)
{
    pf_thread t;
    job *j = calloc(1, sizeof *j);
    if (!j) return;
    pf_copy(j->path, sizeof j->path, path);
    pf_copy(j->body, sizeof j->body, body);
    if (pf_thread_start(&t, run_job, j)) CloseHandle(t);
    else free(j);
}

static void poll_state(void *arg)
{
    (void)arg;
    for (;;) {
        int status;
        bool up = pf_client_call(g_home, "/api/session", NULL, 3000, &status, NULL);
        PostMessageW(g_window, WM_STATE, up, 0);
        pf_sleep_ms(3000);
    }
}

static void balloon(text_id id)
{
    g_icon.uFlags = NIF_INFO;
    wcsncpy_s(g_icon.szInfoTitle, PF_COUNT(g_icon.szInfoTitle), L"PortForge", _TRUNCATE);
    wcsncpy_s(g_icon.szInfo, PF_COUNT(g_icon.szInfo), g_text[id], _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &g_icon);
}

static void wait_for_core(void *arg)
{
    (void)arg;
    for (int i = 0; i < 60; i++) {
        int status;
        if (pf_client_call(g_home, "/api/session", NULL, 2000, &status, NULL)) {
            PostMessageW(g_window, WM_STATE, 1, 0);
            return;
        }
        pf_sleep_ms(500);
    }
    PostMessageW(g_window, WM_STATE, 2, 0);
}

/* The core gets no window; its log is in the panel. */
static void start_core(void)
{
    char exe[PF_PATH_MAX], dir[PF_PATH_MAX], line[PF_PATH_MAX * 2 + 64];
    wchar_t wide[PF_PATH_MAX * 2 + 64];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    pf_thread t;
    if (!pf_exe_path(exe, sizeof exe)) return;
    pf_dirname(exe, dir, sizeof dir);
    if (!pf_fmt(line, sizeof line, "\"%s/portforge.exe\" run --quiet --home \"%s\"", dir, g_home)) return;
    for (char *p = line; *p; p++)
        if (*p == '/') *p = '\\';
    if (!MultiByteToWideChar(CP_UTF8, 0, line, -1, wide, PF_COUNT(wide))) return;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessW(NULL, wide, NULL, NULL, FALSE, CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP, NULL, NULL, &si, &pi)) {
        balloon(T_FAILED);
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (pf_thread_start(&t, wait_for_core, NULL)) CloseHandle(t);
}

/* ---- icon and menu --------------------------------------------------------------------------- */
static void show_state(void)
{
    g_icon.uFlags = NIF_TIP;
    wcsncpy_s(g_icon.szTip, PF_COUNT(g_icon.szTip), g_text[g_up ? T_RUNNING : T_STOPPED], _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &g_icon);
}

static void add_icon(void)
{
    memset(&g_icon, 0, sizeof g_icon);
    g_icon.cbSize = sizeof g_icon;
    g_icon.hWnd = g_window;
    g_icon.uID = 1;
    g_icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_icon.uCallbackMessage = WM_TRAY;
    g_icon.hIcon = LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                              GetSystemMetrics(SM_CYSMICON), 0);
    Shell_NotifyIconW(NIM_ADD, &g_icon);
    show_state();
}

static void menu(void)
{
    const wchar_t *const names[] = {g_text[T_WEB], L"PHP", L"Java", g_text[T_DATABASE], g_text[T_ALL]};
    HMENU m = CreatePopupMenu();
    POINT at;
    if (!m) return;
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, g_text[g_up ? T_RUNNING : T_STOPPED]);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, g_up ? MF_STRING : MF_STRING | MF_GRAYED, CMD_OPEN, g_text[T_OPEN]);
    AppendMenuW(m, MF_STRING, CMD_SITES, g_text[T_SITES]);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    for (UINT i = 0; g_up && i < PF_COUNT(SERVICES); i++) {
        HMENU sub = CreatePopupMenu();
        for (UINT k = 0; k < PF_COUNT(ACTIONS); k++) AppendMenuW(sub, MF_STRING, CMD_SERVICE + i * 10 + k, g_text[T_START + k]);
        AppendMenuW(m, MF_POPUP, (UINT_PTR)sub, names[i]);
    }
    if (g_up) AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, g_up ? CMD_STOP_CORE : CMD_START_CORE, g_text[g_up ? T_STOP_CORE : T_START_CORE]);
    AppendMenuW(m, MF_STRING, CMD_EXIT, g_text[T_EXIT]);
    SetMenuDefaultItem(m, g_up ? CMD_OPEN : CMD_START_CORE, FALSE);
    GetCursorPos(&at);
    SetForegroundWindow(g_window); /* otherwise the menu stays open */
    TrackPopupMenu(m, TPM_RIGHTBUTTON, at.x, at.y, 0, g_window, NULL);
    DestroyMenu(m);
}

static void open_panel(void)
{
    char url[128];
    if (pf_client_url(g_home, url, sizeof url)) pf_open_url(url);
}

static void on_command(UINT id)
{
    if (id == CMD_OPEN) {
        open_panel();
    } else if (id == CMD_START_CORE) {
        start_core();
    } else if (id == CMD_STOP_CORE) {
        send_command("/api/shutdown", "{}");
    } else if (id == CMD_SITES) {
        char dir[PF_PATH_MAX];
        if (pf_fmt(dir, sizeof dir, "%s/sites", g_home) && pf_mkdirs(dir)) pf_open_url(dir);
    } else if (id == CMD_SHOW) { /* from the Start menu: whatever it takes to see the panel */
        if (g_up) open_panel();
        else if (!g_open_when_up) {
            g_open_when_up = true;
            start_core();
        }
    } else if (id == CMD_EXIT) {
        DestroyWindow(g_window);
    } else if (id >= CMD_SERVICE) {
        UINT service = (id - CMD_SERVICE) / 10, action = (id - CMD_SERVICE) % 10;
        char body[128];
        if (service < PF_COUNT(SERVICES) && action < PF_COUNT(ACTIONS) &&
            pf_fmt(body, sizeof body, "{\"name\":\"%s\",\"action\":\"%s\"}", SERVICES[service], ACTIONS[action]))
            send_command("/api/service", body);
    }
}

static LRESULT CALLBACK on_message(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == g_taskbar_created && msg != 0) { /* Explorer restarted */
        add_icon();
        return 0;
    }
    switch (msg) {
    case WM_TRAY:
        if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) menu();
        else if (LOWORD(lp) == WM_LBUTTONDBLCLK) on_command(g_up ? CMD_OPEN : CMD_START_CORE);
        return 0;
    case WM_STATE:
        if (wp == 2) {
            g_open_when_up = false;
            balloon(T_FAILED);
        } else if (g_up != (wp != 0)) {
            g_up = wp != 0;
            show_state();
        }
        if (g_up && g_open_when_up) {
            g_open_when_up = false;
            open_panel();
        }
        return 0;
    case WM_COMMAND:
        on_command(LOWORD(wp));
        return 0;
    case WM_DESTROY:
        Shell_NotifyIconW(NIM_DELETE, &g_icon);
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(w, msg, wp, lp);
    }
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR line, int show)
{
    WNDCLASSW wc;
    MSG msg;
    pf_thread t;
    int argc = 0;
    (void)prev;
    (void)show;
    (void)line;
    if (!pf_pal_init()) return 1;
    char **argv = pf_utf8_args(&argc, NULL);
    const char *home = "";
    bool start = false, open = argc < 2; /* a double click should show something */
    for (int i = 1; argv && i < argc; i++) {
        if (strcmp(argv[i], "--home") == 0 && i + 1 < argc) home = argv[++i];
        else if (strcmp(argv[i], "--start") == 0) start = true;
        else if (strcmp(argv[i], "--open") == 0) open = true;
    }
    HWND other = FindWindowW(CLASS_NAME, NULL);
    if (other) { /* one icon is enough */
        DWORD pid = 0;
        GetWindowThreadProcessId(other, &pid);
        AllowSetForegroundWindow(pid);
        if (open) PostMessageW(other, WM_COMMAND, CMD_SHOW, 0);
        return 0;
    }
    if (!pf_app_find_home(home, g_home, sizeof g_home)) return 1;
    if (PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_TURKISH) g_text = TR;

    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = on_message;
    wc.hInstance = inst;
    wc.lpszClassName = CLASS_NAME;
    if (!RegisterClassW(&wc)) return 1;
    g_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    g_window = CreateWindowExW(0, CLASS_NAME, L"PortForge", 0, 0, 0, 0, 0, NULL, NULL, inst, NULL);
    if (!g_window) return 1;
    add_icon();
    int status;
    g_up = pf_client_call(g_home, "/api/session", NULL, 2000, &status, NULL);
    show_state();
    if (open) on_command(CMD_SHOW);
    else if (start && !g_up) start_core();
    if (pf_thread_start(&t, poll_state, NULL)) CloseHandle(t);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0; /* the polling thread ends with the process */
}
