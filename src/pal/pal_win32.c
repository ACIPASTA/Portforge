/* Windows implementation of the platform layer (Winsock2 + Win32). */
#include "pal/pal.h"

#include <aclapi.h>
#include <bcrypt.h>
#include <iphlpapi.h>
#include <limits.h>
#include <mstcpip.h>
#include <process.h>
#include <psapi.h>
#include <shellapi.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

/* ---- lifecycle -------------------------------------------------------- */
bool pf_pal_init(void)
{
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
    /* No "program has stopped working" dialogs: they would block restarts. */
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    SetConsoleOutputCP(CP_UTF8);
    return true;
}

void pf_pal_cleanup(void)
{
    WSACleanup();
}

/* ---- UTF-8 <-> UTF-16 ------------------------------------------------- */
static wchar_t *to_wide(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = malloc((size_t)n * sizeof *w);
    if (w && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n) <= 0) {
        free(w);
        w = NULL;
    }
    return w;
}

static bool to_utf8(const wchar_t *w, char *out, size_t len)
{
    if (len == 0 || len > INT_MAX) return false;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)len, NULL, NULL);
    if (n <= 0) {
        out[0] = 0;
        return false;
    }
    return true;
}

/* Converts a path, using the \\?\ form once it gets long. */
static wchar_t *path_wide(const char *path)
{
    wchar_t *w = to_wide(path);
    if (!w) return NULL;
    size_t n = wcslen(w);
    for (size_t i = 0; i < n; i++)
        if (w[i] == L'/') w[i] = L'\\';
    if (n >= 240 && w[1] == L':') {
        wchar_t *lw = malloc((n + 5) * sizeof *lw);
        if (lw) {
            memcpy(lw, L"\\\\?\\", 4 * sizeof *lw);
            memcpy(lw + 4, w, (n + 1) * sizeof *lw);
        }
        free(w);
        return lw;
    }
    return w;
}

static void slashes(char *s)
{
    for (; *s; s++)
        if (*s == '\\') *s = '/';
}

/* ---- atomics ---------------------------------------------------------- */
int64_t pf_atomic_add(pf_atomic *a, int64_t delta)
{
    return InterlockedExchangeAdd64((volatile LONG64 *)&a->v, delta) + delta;
}

int64_t pf_atomic_get(pf_atomic *a)
{
    return InterlockedCompareExchange64((volatile LONG64 *)&a->v, 0, 0);
}

void pf_atomic_set(pf_atomic *a, int64_t value)
{
    InterlockedExchange64((volatile LONG64 *)&a->v, value);
}

/* ---- threads ---------------------------------------------------------- */
typedef struct thread_start {
    pf_thread_fn fn;
    void *arg;
} thread_start;

static unsigned __stdcall thread_main(void *p)
{
    thread_start ts = *(thread_start *)p;
    free(p);
    ts.fn(ts.arg);
    return 0;
}

bool pf_thread_start(pf_thread *t, pf_thread_fn fn, void *arg)
{
    thread_start *ts = malloc(sizeof *ts);
    if (!ts) return false;
    ts->fn = fn;
    ts->arg = arg;
    uintptr_t h = _beginthreadex(NULL, 0, thread_main, ts, 0, NULL);
    if (h == 0) {
        free(ts);
        return false;
    }
    *t = (HANDLE)h;
    return true;
}

void pf_thread_join(pf_thread t)
{
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
}

void pf_mutex_init(pf_mutex *m) { InitializeSRWLock(m); }
void pf_mutex_destroy(pf_mutex *m) { (void)m; }
void pf_mutex_lock(pf_mutex *m) { AcquireSRWLockExclusive(m); }
void pf_mutex_unlock(pf_mutex *m) { ReleaseSRWLockExclusive(m); }
void pf_cond_init(pf_cond *c) { InitializeConditionVariable(c); }
void pf_cond_destroy(pf_cond *c) { (void)c; }

bool pf_cond_wait(pf_cond *c, pf_mutex *m, int timeout_ms)
{
    DWORD t = timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms;
    return SleepConditionVariableSRW(c, m, t, 0) != 0;
}

void pf_cond_signal(pf_cond *c) { WakeConditionVariable(c); }
void pf_cond_broadcast(pf_cond *c) { WakeAllConditionVariable(c); }
void pf_sleep_ms(int ms) { Sleep(ms < 0 ? 0 : (DWORD)ms); }

/* ---- time and randomness ---------------------------------------------- */
int64_t pf_now_us(void)
{
    LARGE_INTEGER f, c; /* the frequency is fixed at boot and cheap to read */
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return c.QuadPart / f.QuadPart * 1000000 + c.QuadPart % f.QuadPart * 1000000 / f.QuadPart;
}

int64_t pf_now_ms(void) { return pf_now_us() / 1000; }

static int64_t filetime_100ns(FILETIME ft)
{
    return (int64_t)(((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
}

#define EPOCH_DIFF_100NS 116444736000000000LL

int64_t pf_unix_ms(void)
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return (filetime_100ns(ft) - EPOCH_DIFF_100NS) / 10000;
}

bool pf_random_bytes(void *out, size_t len)
{
    if (len > ULONG_MAX) return false;
    return BCryptGenRandom(NULL, out, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

/* ---- sockets ---------------------------------------------------------- */
static pf_neterr map_neterr(int e)
{
    switch (e) {
    case WSAEADDRINUSE: return PF_NET_IN_USE;
    case WSAEACCES: return PF_NET_DENIED;
    case WSAEADDRNOTAVAIL: return PF_NET_BAD_ADDR;
    case WSAECONNREFUSED: return PF_NET_REFUSED;
    case WSAETIMEDOUT: return PF_NET_TIMEOUT;
    default: return PF_NET_OTHER;
    }
}

static void set_err(pf_neterr *err, pf_neterr v)
{
    if (err) *err = v;
}

static pf_sock new_socket(int family, int type)
{
    pf_sock s = WSASocketW(family, type, 0, NULL, 0,
                           WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) return s;
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
    return s;
}

static bool resolve(const char *host, uint16_t port, bool numeric, struct addrinfo **out)
{
    struct addrinfo hints;
    char svc[8];
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = numeric ? AI_NUMERICHOST | AI_PASSIVE : 0;
    snprintf(svc, sizeof svc, "%u", (unsigned)port);
    return getaddrinfo(host, svc, &hints, out) == 0;
}

pf_sock pf_sock_listen(const char *ip, uint16_t port, int backlog, pf_neterr *err)
{
    struct addrinfo *ai = NULL;
    set_err(err, PF_NET_OK);
    if (!resolve(ip, port, true, &ai)) {
        set_err(err, PF_NET_BAD_ADDR);
        return PF_BAD_SOCK;
    }
    pf_sock s = new_socket(ai->ai_family, SOCK_STREAM);
    if (s != PF_BAD_SOCK) {
        /* Without this another process could bind the same port on Windows. */
        BOOL on = TRUE;
        setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&on, sizeof on);
        if (ai->ai_family == AF_INET6)
            setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&on, sizeof on);
        if (bind(s, ai->ai_addr, (int)ai->ai_addrlen) != 0 || listen(s, backlog) != 0) {
            set_err(err, map_neterr(WSAGetLastError()));
            closesocket(s);
            s = PF_BAD_SOCK;
        }
    } else {
        set_err(err, PF_NET_OTHER);
    }
    freeaddrinfo(ai);
    return s;
}

static void addr_to_text(const struct sockaddr_storage *ss, char *ip, size_t ip_len, uint16_t *port)
{
    if (ip_len) ip[0] = 0;
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in *a = (const struct sockaddr_in *)ss;
        inet_ntop(AF_INET, &a->sin_addr, ip, ip_len);
        if (port) *port = ntohs(a->sin_port);
    } else if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)ss;
        inet_ntop(AF_INET6, &a->sin6_addr, ip, ip_len);
        if (port) *port = ntohs(a->sin6_port);
    }
}

static void tune(pf_sock s)
{
    BOOL on = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof on);
}

pf_sock pf_sock_accept(pf_sock ls, char *ip, size_t ip_len, uint16_t *port)
{
    struct sockaddr_storage ss;
    int n = sizeof ss;
    pf_sock s = accept(ls, (struct sockaddr *)&ss, &n);
    if (s == INVALID_SOCKET) return PF_BAD_SOCK;
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
    SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
    tune(s);
    addr_to_text(&ss, ip, ip_len, port);
    return s;
}

pf_sock pf_sock_connect(const char *host, uint16_t port, int timeout_ms, pf_neterr *err)
{
    struct addrinfo *list = NULL;
    set_err(err, PF_NET_OK);
    if (!resolve(host, port, false, &list)) {
        set_err(err, PF_NET_BAD_ADDR);
        return PF_BAD_SOCK;
    }
    pf_sock result = PF_BAD_SOCK;
    int64_t deadline = pf_now_ms() + timeout_ms;
    for (struct addrinfo *ai = list; ai && result == PF_BAD_SOCK; ai = ai->ai_next) {
        pf_sock s = new_socket(ai->ai_family, SOCK_STREAM);
        if (s == PF_BAD_SOCK) continue;
        if (ai->ai_family == AF_INET || ai->ai_family == AF_INET6) {
            /* Loopback refusals otherwise take about two seconds. */
            TCP_INITIAL_RTO_PARAMETERS rto = {TCP_INITIAL_RTO_UNSPECIFIED_RTT,
                                              TCP_INITIAL_RTO_NO_SYN_RETRANSMISSIONS};
            DWORD got = 0;
            if (_stricmp(host, "127.0.0.1") == 0 || _stricmp(host, "::1") == 0 ||
                _stricmp(host, "localhost") == 0)
                WSAIoctl(s, SIO_TCP_INITIAL_RTO, &rto, sizeof rto, NULL, 0, &got, NULL, NULL);
        }
        if (connect(s, ai->ai_addr, (int)ai->ai_addrlen) == 0) {
            result = s;
            break;
        }
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK) {
            int64_t left = deadline - pf_now_ms();
            if (left < 0) left = 0;
            fd_set wr, ex;
            FD_ZERO(&wr);
            FD_ZERO(&ex);
            FD_SET(s, &wr);
            FD_SET(s, &ex);
            struct timeval tv = {(long)(left / 1000), (long)((left % 1000) * 1000)};
            int r = select(0, NULL, &wr, &ex, &tv);
            if (r > 0 && FD_ISSET(s, &wr)) {
                result = s;
                break;
            }
            e = WSAETIMEDOUT;
            if (r > 0) {
                int n = sizeof e;
                getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&e, &n);
            }
        }
        set_err(err, map_neterr(e));
        closesocket(s);
    }
    freeaddrinfo(list);
    if (result != PF_BAD_SOCK) {
        set_err(err, PF_NET_OK);
        tune(result);
    }
    return result;
}

pf_sock pf_sock_connect_unix(const char *path, int timeout_ms, pf_neterr *err)
{
    (void)path;
    (void)timeout_ms;
    set_err(err, PF_NET_BAD_ADDR);
    return PF_BAD_SOCK;
}

void pf_sock_close(pf_sock s)
{
    if (s != PF_BAD_SOCK) closesocket(s);
}

void pf_sock_shutdown_write(pf_sock s) { shutdown(s, SD_SEND); }
void pf_sock_shutdown_both(pf_sock s) { shutdown(s, SD_BOTH); }

uint16_t pf_sock_local_port(pf_sock s)
{
    struct sockaddr_storage ss;
    int n = sizeof ss;
    char ip[64];
    uint16_t port = 0;
    if (getsockname(s, (struct sockaddr *)&ss, &n) == 0) addr_to_text(&ss, ip, sizeof ip, &port);
    return port;
}

int pf_poll(pf_pollfd *fds, size_t n, int timeout_ms)
{
    return WSAPoll(fds, (ULONG)n, timeout_ms);
}

bool pf_sock_wait(pf_sock s, bool for_write, int timeout_ms)
{
    pf_pollfd p;
    p.fd = s;
    p.events = for_write ? POLLOUT : POLLIN;
    p.revents = 0;
    return pf_poll(&p, 1, timeout_ms) > 0;
}

int pf_sock_recv(pf_sock s, void *buf, size_t len, int timeout_ms)
{
    if (len > INT_MAX) len = INT_MAX;
    for (;;) {
        int n = recv(s, buf, (int)len, 0);
        if (n >= 0) return n;
        if (WSAGetLastError() != WSAEWOULDBLOCK) return PF_IO_ERROR;
        if (timeout_ms == 0) return PF_IO_WOULDBLOCK;
        if (!pf_sock_wait(s, false, timeout_ms)) return PF_IO_TIMEOUT;
    }
}

int pf_sock_send(pf_sock s, const void *buf, size_t len, int timeout_ms)
{
    if (len > INT_MAX) len = INT_MAX;
    for (;;) {
        int n = send(s, buf, (int)len, 0);
        if (n >= 0) return n;
        if (WSAGetLastError() != WSAEWOULDBLOCK) return PF_IO_ERROR;
        if (timeout_ms == 0) return PF_IO_WOULDBLOCK;
        if (!pf_sock_wait(s, true, timeout_ms)) return PF_IO_TIMEOUT;
    }
}

/* A UDP socket connected to itself: only its own datagrams are accepted. */
bool pf_wakeup_open(pf_wakeup *w)
{
    struct sockaddr_in a;
    int n = sizeof a;
    w->rd = w->wr = new_socket(AF_INET, SOCK_DGRAM);
    if (w->rd == PF_BAD_SOCK) return false;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(w->rd, (struct sockaddr *)&a, sizeof a) != 0 ||
        getsockname(w->rd, (struct sockaddr *)&a, &n) != 0 ||
        connect(w->rd, (struct sockaddr *)&a, sizeof a) != 0) {
        closesocket(w->rd);
        w->rd = w->wr = PF_BAD_SOCK;
        return false;
    }
    return true;
}

void pf_wakeup_signal(pf_wakeup *w) { send(w->wr, "x", 1, 0); }

void pf_wakeup_drain(pf_wakeup *w)
{
    char b[64];
    while (recv(w->rd, b, sizeof b, 0) > 0) {
    }
}

void pf_wakeup_close(pf_wakeup *w)
{
    pf_sock_close(w->rd);
    w->rd = w->wr = PF_BAD_SOCK;
}

static bool owner_from_table(ULONG family, uint16_t port, DWORD *pid)
{
    ULONG size = 0;
    void *buf = NULL;
    DWORD rc = ERROR_INSUFFICIENT_BUFFER;
    bool found = false;
    for (int i = 0; i < 5; i++) {
        rc = GetExtendedTcpTable(buf, &size, FALSE, family, TCP_TABLE_OWNER_PID_LISTENER, 0);
        if (rc != ERROR_INSUFFICIENT_BUFFER) break;
        free(buf);
        buf = malloc(size);
        if (!buf) return false;
    }
    if (buf && rc == NO_ERROR) {
        if (family == AF_INET) {
            MIB_TCPTABLE_OWNER_PID *t = buf;
            for (DWORD i = 0; i < t->dwNumEntries && !found; i++)
                if (ntohs((u_short)t->table[i].dwLocalPort) == port) {
                    *pid = t->table[i].dwOwningPid;
                    found = true;
                }
        } else {
            MIB_TCP6TABLE_OWNER_PID *t = buf;
            for (DWORD i = 0; i < t->dwNumEntries && !found; i++)
                if (ntohs((u_short)t->table[i].dwLocalPort) == port) {
                    *pid = t->table[i].dwOwningPid;
                    found = true;
                }
        }
    }
    free(buf);
    return found;
}

bool pf_port_listening(uint16_t port)
{
    DWORD pid;
    return owner_from_table(AF_INET, port, &pid) || owner_from_table(AF_INET6, port, &pid);
}

void pf_find_port_owner(uint16_t port, pf_port_owner *out)
{
    DWORD pid = 0;
    memset(out, 0, sizeof *out);
    if (!owner_from_table(AF_INET, port, &pid) && !owner_from_table(AF_INET6, port, &pid)) return;
    out->found = true;
    out->pid = pid;
    if (!pf_proc_name(pid, out->name, sizeof out->name))
        snprintf(out->name, sizeof out->name, "%s", pid == 4 ? "System (HTTP.sys / IIS)" : "?");
}

int pf_parse_ip(const char *text, uint8_t out[16])
{
    if (inet_pton(AF_INET, text, out) == 1) return 4;
    return inet_pton(AF_INET6, text, out) == 1 ? 16 : 0;
}

int pf_lan_addresses(char out[][46], int max)
{
    ULONG size = 32 * 1024;
    int n = 0;
    IP_ADAPTER_ADDRESSES *list = malloc(size);
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    if (!list) return 0;
    ULONG rc = GetAdaptersAddresses(AF_INET, flags, NULL, list, &size);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        free(list);
        list = malloc(size);
        if (!list) return 0;
        rc = GetAdaptersAddresses(AF_INET, flags, NULL, list, &size);
    }
    if (rc == NO_ERROR) {
        for (IP_ADAPTER_ADDRESSES *a = list; a && n < max; a = a->Next) {
            if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            for (IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u && n < max; u = u->Next) {
                struct sockaddr_in *sa = (struct sockaddr_in *)u->Address.lpSockaddr;
                inet_ntop(AF_INET, &sa->sin_addr, out[n], 46);
                if (strncmp(out[n], "169.254.", 8) != 0) n++;
            }
        }
    }
    free(list);
    return n;
}

/* ---- files ------------------------------------------------------------ */
pf_file pf_file_open(const char *path, pf_open_mode mode)
{
    wchar_t *w = path_wide(path);
    if (!w) return PF_BAD_FILE;
    DWORD access = mode == PF_OPEN_READ ? GENERIC_READ
                   : mode == PF_OPEN_APPEND ? FILE_APPEND_DATA | SYNCHRONIZE
                                            : GENERIC_READ | GENERIC_WRITE;
    DWORD disp = mode == PF_OPEN_READ || mode == PF_OPEN_UPDATE ? OPEN_EXISTING
                 : mode == PF_OPEN_TRUNC ? CREATE_ALWAYS
                                         : OPEN_ALWAYS;
    HANDLE h = CreateFileW(w, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           disp, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_DISK) {
        /* CON, NUL, COM1 and friends are not files we want to serve. */
        CloseHandle(h);
        return PF_BAD_FILE;
    }
    return h;
}

void pf_file_close(pf_file f)
{
    if (f != PF_BAD_FILE) CloseHandle(f);
}

int64_t pf_file_read(pf_file f, void *buf, size_t len)
{
    DWORD got = 0;
    if (len > 0x7fffffff) len = 0x7fffffff;
    if (!ReadFile(f, buf, (DWORD)len, &got, NULL)) return GetLastError() == ERROR_BROKEN_PIPE ? 0 : -1;
    return got;
}

int64_t pf_file_pread(pf_file f, void *buf, size_t len, int64_t off)
{
    OVERLAPPED ov;
    DWORD got = 0;
    memset(&ov, 0, sizeof ov);
    ov.Offset = (DWORD)((uint64_t)off & 0xffffffffu);
    ov.OffsetHigh = (DWORD)((uint64_t)off >> 32);
    if (len > 0x7fffffff) len = 0x7fffffff;
    if (!ReadFile(f, buf, (DWORD)len, &got, &ov)) return GetLastError() == ERROR_HANDLE_EOF ? 0 : -1;
    return got;
}

bool pf_file_write(pf_file f, const void *buf, size_t len)
{
    const char *p = buf;
    while (len > 0) {
        DWORD put = 0;
        DWORD chunk = len > 0x40000000 ? 0x40000000 : (DWORD)len;
        if (!WriteFile(f, p, chunk, &put, NULL) || put == 0) return false;
        p += put;
        len -= put;
    }
    return true;
}

bool pf_file_seek(pf_file f, int64_t off)
{
    LARGE_INTEGER li;
    li.QuadPart = off;
    return SetFilePointerEx(f, li, NULL, FILE_BEGIN) != 0;
}

bool pf_file_truncate(pf_file f, int64_t size) { return pf_file_seek(f, size) && SetEndOfFile(f); }

bool pf_file_sync(pf_file f) { return FlushFileBuffers(f) != 0; }

static void fill_stat(pf_statinfo *st, DWORD attr, DWORD hi, DWORD lo, FILETIME mtime)
{
    int64_t t = filetime_100ns(mtime) - EPOCH_DIFF_100NS;
    st->is_dir = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    st->is_file = !st->is_dir && (attr & FILE_ATTRIBUTE_DEVICE) == 0;
    st->size = (int64_t)(((uint64_t)hi << 32) | lo);
    st->mtime = t / 10000000;
    st->mtime_ns = t * 100;
}

bool pf_file_stat(pf_file f, pf_statinfo *st)
{
    BY_HANDLE_FILE_INFORMATION i;
    if (!GetFileInformationByHandle(f, &i)) return false;
    fill_stat(st, i.dwFileAttributes, i.nFileSizeHigh, i.nFileSizeLow, i.ftLastWriteTime);
    return true;
}

static bool final_path(HANDLE h, char *out, size_t len)
{
    wchar_t w[PF_PATH_MAX + 8];
    DWORD n = GetFinalPathNameByHandleW(h, w, PF_PATH_MAX + 8, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (n == 0 || n >= PF_PATH_MAX + 8) return false;
    const wchar_t *p = w;
    if (wcsncmp(p, L"\\\\?\\UNC\\", 8) == 0) {
        w[6] = L'\\'; /* \\?\UNC\host -> \\host */
        p = w + 6;
    } else if (wcsncmp(p, L"\\\\?\\", 4) == 0) {
        p += 4;
    }
    if (!to_utf8(p, out, len)) return false;
    slashes(out);
    return true;
}

bool pf_file_realpath(pf_file f, char *out, size_t len) { return final_path(f, out, len); }

bool pf_stat(const char *path, pf_statinfo *st)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    wchar_t *w = path_wide(path);
    if (!w) return false;
    BOOL ok = GetFileAttributesExW(w, GetFileExInfoStandard, &d);
    free(w);
    if (!ok) return false;
    fill_stat(st, d.dwFileAttributes, d.nFileSizeHigh, d.nFileSizeLow, d.ftLastWriteTime);
    return true;
}

bool pf_exists(const char *path)
{
    pf_statinfo st;
    return pf_stat(path, &st);
}

bool pf_is_dir(const char *path)
{
    pf_statinfo st;
    return pf_stat(path, &st) && st.is_dir;
}

bool pf_realpath(const char *path, char *out, size_t len)
{
    wchar_t *w = path_wide(path);
    if (!w) return false;
    HANDLE h = CreateFileW(w, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = final_path(h, out, len);
    CloseHandle(h);
    return ok;
}

bool pf_rename_replace(const char *from, const char *to)
{
    wchar_t *a = path_wide(from), *b = path_wide(to);
    bool ok = false;
    if (a && b) {
        /* Virus scanners and sync clients hold files open for a moment. */
        for (int i = 0; i < 20 && !ok; i++) {
            ok = MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
            if (!ok) {
                DWORD e = GetLastError();
                if (e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION) break;
                Sleep(25);
            }
        }
    }
    free(a);
    free(b);
    return ok;
}

bool pf_remove(const char *path)
{
    wchar_t *w = path_wide(path);
    bool ok = w && DeleteFileW(w);
    free(w);
    return ok;
}

bool pf_remove_dir(const char *path)
{
    wchar_t *w = path_wide(path);
    bool ok = w && RemoveDirectoryW(w);
    free(w);
    return ok;
}

bool pf_mkdirs(const char *path)
{
    char tmp[PF_PATH_MAX];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof tmp) return false;
    memcpy(tmp, path, n + 1);
    slashes(tmp);
    for (size_t i = 1; i <= n; i++) {
        if (tmp[i] != '/' && tmp[i] != 0) continue;
        if (i == 2 && tmp[1] == ':') continue;
        char keep = tmp[i];
        tmp[i] = 0;
        wchar_t *w = path_wide(tmp);
        if (w) CreateDirectoryW(w, NULL);
        free(w);
        tmp[i] = keep;
    }
    return pf_is_dir(path);
}

bool pf_restrict_to_owner(const char *path)
{
    HANDLE token = NULL;
    BYTE user_buf[256], admin_buf[SECURITY_MAX_SID_SIZE], sys_buf[SECURITY_MAX_SID_SIZE];
    DWORD n = 0, admin_n = sizeof admin_buf, sys_n = sizeof sys_buf;
    PACL acl = NULL;
    bool ok = false;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    if (GetTokenInformation(token, TokenUser, user_buf, sizeof user_buf, &n) &&
        CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, admin_buf, &admin_n) &&
        CreateWellKnownSid(WinLocalSystemSid, NULL, sys_buf, &sys_n)) {
        PSID sids[3];
        EXPLICIT_ACCESSW ea[3];
        sids[0] = ((TOKEN_USER *)(void *)user_buf)->User.Sid;
        sids[1] = admin_buf;
        sids[2] = sys_buf;
        memset(ea, 0, sizeof ea);
        for (int i = 0; i < 3; i++) {
            ea[i].grfAccessPermissions = GENERIC_ALL;
            ea[i].grfAccessMode = SET_ACCESS;
            ea[i].grfInheritance = NO_INHERITANCE;
            ea[i].Trustee.TrusteeForm = TRUSTEE_IS_SID;
            ea[i].Trustee.ptstrName = (LPWSTR)sids[i];
        }
        if (SetEntriesInAclW(3, ea, NULL, &acl) == ERROR_SUCCESS) {
            wchar_t *w = path_wide(path);
            ok = w && SetNamedSecurityInfoW(w, SE_FILE_OBJECT,
                                            DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                            NULL, NULL, acl, NULL) == ERROR_SUCCESS;
            free(w);
        }
    }
    if (acl) LocalFree(acl);
    CloseHandle(token);
    return ok;
}

bool pf_list_dir(const char *path, pf_dir_cb cb, void *ctx)
{
    char pattern[PF_PATH_MAX + 4];
    if (snprintf(pattern, sizeof pattern, "%s/*", path) >= (int)sizeof pattern) return false;
    wchar_t *w = path_wide(pattern);
    if (!w) return false;
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileExW(w, FindExInfoBasic, &d, FindExSearchNameMatch, NULL, 0);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        char name[MAX_PATH * 3];
        pf_statinfo st;
        if (wcscmp(d.cFileName, L".") == 0 || wcscmp(d.cFileName, L"..") == 0) continue;
        if (!to_utf8(d.cFileName, name, sizeof name)) continue;
        fill_stat(&st, d.dwFileAttributes, d.nFileSizeHigh, d.nFileSizeLow, d.ftLastWriteTime);
        if (!cb(ctx, name, &st)) break;
    } while (FindNextFileW(h, &d));
    FindClose(h);
    return true;
}

int64_t pf_disk_free(const char *path)
{
    ULARGE_INTEGER avail;
    wchar_t *w = path_wide(path);
    BOOL ok = w && GetDiskFreeSpaceExW(w, &avail, NULL, NULL);
    free(w);
    return ok ? (int64_t)avail.QuadPart : -1;
}

pf_file pf_lock_file(const char *path)
{
    wchar_t *w = path_wide(path);
    if (!w) return PF_BAD_FILE;
    HANDLE h = CreateFileW(w, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    free(w);
    return h;
}

pf_file pf_temp_file(const char *dir)
{
    unsigned char r[8];
    char path[PF_PATH_MAX];
    if (!pf_random_bytes(r, sizeof r)) return PF_BAD_FILE;
    if (snprintf(path, sizeof path, "%s/spool-%02x%02x%02x%02x%02x%02x%02x%02x.tmp", dir, r[0], r[1],
                 r[2], r[3], r[4], r[5], r[6], r[7]) >= (int)sizeof path)
        return PF_BAD_FILE;
    wchar_t *w = path_wide(path);
    if (!w) return PF_BAD_FILE;
    HANDLE h = CreateFileW(w, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
                           CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    free(w);
    return h;
}

/* ---- processes -------------------------------------------------------- */
void pf_proc_spec_init(pf_proc_spec *spec)
{
    memset(spec, 0, sizeof *spec);
    spec->in = spec->out = spec->err = PF_BAD_FILE;
}

typedef struct wbuf {
    wchar_t *p;
    size_t n, cap;
    bool bad;
} wbuf;

static void wput(wbuf *b, const wchar_t *s, size_t n)
{
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = (b->n + n + 1) * 2;
        wchar_t *p = realloc(b->p, cap * sizeof *p);
        if (!p) {
            b->bad = true;
            return;
        }
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n * sizeof *s);
    b->n += n;
    b->p[b->n] = 0;
}

/* Quotes one argument the way CommandLineToArgvW and the CRT undo it. */
static void wput_arg(wbuf *b, const char *arg)
{
    wchar_t *w = to_wide(arg);
    if (!w) {
        b->bad = true;
        return;
    }
    if (b->n) wput(b, L" ", 1);
    if (*w && !wcspbrk(w, L" \t\n\v\"")) {
        wput(b, w, wcslen(w));
        free(w);
        return;
    }
    wput(b, L"\"", 1);
    for (const wchar_t *p = w;; p++) {
        size_t slash = 0;
        while (*p == L'\\') {
            p++;
            slash++;
        }
        if (*p == 0) {
            for (size_t i = 0; i < slash * 2; i++) wput(b, L"\\", 1);
            break;
        }
        if (*p == L'"') slash = slash * 2 + 1;
        for (size_t i = 0; i < slash; i++) wput(b, L"\\", 1);
        wput(b, p, 1);
    }
    wput(b, L"\"", 1);
    free(w);
}

static bool same_key(const wchar_t *a, const wchar_t *b)
{
    while (*a && *b && *a != L'=' && towupper(*a) == towupper(*b)) {
        a++;
        b++;
    }
    return *a == L'=' && *b == L'=';
}

static wchar_t *build_env(const pf_proc_spec *spec)
{
    static const wchar_t *const keep[] = {L"SystemRoot=", L"SystemDrive=", L"windir=", L"TEMP=",
                                          L"TMP=",        L"PATH=",        L"COMSPEC=", L"PATHEXT=",
                                          L"NUMBER_OF_PROCESSORS=", L"USERPROFILE=", L"ProgramData="};
    wbuf b = {0};
    size_t extra = 0;
    wchar_t **ex = NULL;
    while (spec->env && spec->env[extra]) extra++;
    if (extra) {
        ex = calloc(extra, sizeof *ex);
        if (!ex) return NULL;
        for (size_t i = 0; i < extra; i++) {
            ex[i] = to_wide(spec->env[i]);
            if (!ex[i]) b.bad = true;
        }
    }
    wchar_t *base = GetEnvironmentStringsW();
    for (wchar_t *p = base; p && *p && !b.bad; p += wcslen(p) + 1) {
        bool take = !spec->clean_env;
        for (size_t i = 0; !take && i < sizeof keep / sizeof *keep; i++) take = same_key(p, keep[i]);
        for (size_t i = 0; take && i < extra; i++)
            if (same_key(p, ex[i])) take = false;
        if (take) wput(&b, p, wcslen(p) + 1);
    }
    if (base) FreeEnvironmentStringsW(base);
    for (size_t i = 0; i < extra; i++) {
        if (ex[i] && !b.bad) wput(&b, ex[i], wcslen(ex[i]) + 1);
        free(ex[i]);
    }
    free(ex);
    wput(&b, L"\0", 1);
    if (b.bad) {
        free(b.p);
        return NULL;
    }
    return b.p;
}

static HANDLE inheritable(HANDLE h, DWORD access)
{
    HANDLE out = NULL;
    if (h == INVALID_HANDLE_VALUE) {
        SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
        out = CreateFileW(L"NUL", access, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
        return out == INVALID_HANDLE_VALUE ? NULL : out;
    }
    if (!DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &out, 0, TRUE, DUPLICATE_SAME_ACCESS))
        return NULL;
    return out;
}

bool pf_proc_spawn(const pf_proc_spec *spec, pf_proc *out, char *err, size_t err_len)
{
    wbuf cmd = {0};
    STARTUPINFOEXW si;
    PROCESS_INFORMATION pi;
    HANDLE std[3];
    SIZE_T attr_size = 0;
    bool ok = false;
    DWORD last = 0;

    memset(out, 0, sizeof *out);
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    if (err_len) err[0] = 0;

    for (size_t i = 0; spec->argv[i]; i++) wput_arg(&cmd, spec->argv[i]);
    wchar_t *app = path_wide(spec->argv[0]);
    wchar_t *cwd = spec->cwd ? path_wide(spec->cwd) : NULL;
    wchar_t *env = build_env(spec);
    std[0] = inheritable(spec->in, GENERIC_READ);
    std[1] = inheritable(spec->out, GENERIC_WRITE);
    std[2] = inheritable(spec->err, GENERIC_WRITE);

    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = std[0];
    si.StartupInfo.hStdOutput = std[1];
    si.StartupInfo.hStdError = std[2];
    InitializeProcThreadAttributeList(NULL, 1, 0, &attr_size);
    si.lpAttributeList = malloc(attr_size);

    if (!cmd.bad && cmd.p && app && env && std[0] && std[1] && std[2] && si.lpAttributeList &&
        (!spec->cwd || cwd) &&
        InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &attr_size)) {
        /* Exactly these three handles are inherited. Otherwise MariaDB would
         * keep our listening sockets open after a core crash. */
        UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, std,
                                  sizeof std, NULL, NULL);
        DWORD flags = CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP | CREATE_UNICODE_ENVIRONMENT |
                      EXTENDED_STARTUPINFO_PRESENT;
        if (spec->detached) {
            ok = CreateProcessW(app, cmd.p, NULL, NULL, TRUE, flags | CREATE_BREAKAWAY_FROM_JOB, env,
                                cwd, &si.StartupInfo, &pi) != 0;
            /* The surrounding job (a terminal, a CI runner) may forbid it. */
            if (!ok && GetLastError() == ERROR_ACCESS_DENIED)
                ok = CreateProcessW(app, cmd.p, NULL, NULL, TRUE, flags, env, cwd, &si.StartupInfo,
                                    &pi) != 0;
        } else {
            ok = CreateProcessW(app, cmd.p, NULL, NULL, TRUE, flags | CREATE_SUSPENDED, env, cwd,
                                &si.StartupInfo, &pi) != 0;
        }
        if (!ok) last = GetLastError();
        DeleteProcThreadAttributeList(si.lpAttributeList);
    } else {
        last = ERROR_INVALID_PARAMETER;
    }

    if (ok) {
        out->pid = pi.dwProcessId;
        out->handle = pi.hProcess;
        if (!spec->detached) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
            memset(&li, 0, sizeof li);
            li.BasicLimitInformation.LimitFlags =
                JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
            out->job = CreateJobObjectW(NULL, NULL);
            if (out->job) {
                SetInformationJobObject(out->job, JobObjectExtendedLimitInformation, &li, sizeof li);
                AssignProcessToJobObject(out->job, pi.hProcess);
            }
            ResumeThread(pi.hThread);
        }
        CloseHandle(pi.hThread);
    } else if (err_len) {
        wchar_t msg[256] = L"";
        char text[600] = "";
        FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, last,
                       MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), msg, 256, NULL);
        for (wchar_t *p = msg; *p; p++)
            if (*p == L'\r' || *p == L'\n') *p = 0;
        to_utf8(msg, text, sizeof text);
        snprintf(err, err_len, "cannot start %s: %s (code %lu)", spec->argv[0],
                 text[0] ? text : "system error", (unsigned long)last);
    }

    for (int i = 0; i < 3; i++)
        if (std[i]) CloseHandle(std[i]);
    free(si.lpAttributeList);
    free(cmd.p);
    free(app);
    free(cwd);
    free(env);
    return ok;
}

bool pf_proc_adopt(int64_t pid, pf_proc *out)
{
    memset(out, 0, sizeof *out);
    if (pid <= 0 || pid > 0xffffffffLL) return false;
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE,
                           (DWORD)pid);
    if (!h) return false;
    if (WaitForSingleObject(h, 0) != WAIT_TIMEOUT) {
        CloseHandle(h);
        return false;
    }
    out->pid = pid;
    out->handle = h;
    return true;
}

bool pf_proc_wait(pf_proc *p, int timeout_ms)
{
    if (p->exited) return true;
    if (!p->handle) return true;
    if (WaitForSingleObject(p->handle, timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms) != WAIT_OBJECT_0)
        return false;
    DWORD code = 0;
    GetExitCodeProcess(p->handle, &code);
    p->exit_code = (int)code;
    p->exited = true;
    return true;
}

bool pf_proc_has_exited(pf_proc *p) { return pf_proc_wait(p, 0); }

bool pf_proc_request_stop(pf_proc *p)
{
    /* mysqld and mariadbd listen on this event for a clean shutdown. */
    wchar_t name[64];
    swprintf(name, 64, L"MySQLShutdown%lu", (unsigned long)p->pid);
    HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, name);
    if (!ev) return false;
    BOOL ok = SetEvent(ev);
    CloseHandle(ev);
    return ok != 0;
}

void pf_proc_kill(pf_proc *p)
{
    if (p->job) TerminateJobObject(p->job, 137);
    if (p->handle && !p->exited) TerminateProcess(p->handle, 137);
}

void pf_proc_close(pf_proc *p)
{
    if (p->job) CloseHandle(p->job);
    if (p->handle) CloseHandle(p->handle);
    memset(p, 0, sizeof *p);
}

bool pf_pipe(pf_file *rd, pf_file *wr)
{
    return CreatePipe(rd, wr, NULL, 64 * 1024) != 0;
}

int pf_pipe_read(pf_file f, void *buf, size_t len, int timeout_ms)
{
    int64_t deadline = pf_now_ms() + timeout_ms;
    DWORD pause = 1;
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(f, NULL, 0, NULL, &avail, NULL)) return 0; /* writer gone */
        if (avail > 0) {
            int64_t n = pf_file_read(f, buf, len > 0x100000 ? 0x100000 : len);
            return n < 0 ? PF_IO_ERROR : (int)n;
        }
        if (pf_now_ms() >= deadline) return PF_IO_TIMEOUT;
        Sleep(pause);
        if (pause < 8) pause *= 2;
    }
}

bool pf_proc_get_usage(int64_t pid, pf_proc_usage *u)
{
    PROCESS_MEMORY_COUNTERS mc;
    FILETIME c, e, k, us;
    bool ok = false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!h) return false;
    if (GetProcessMemoryInfo(h, &mc, sizeof mc) && GetProcessTimes(h, &c, &e, &k, &us)) {
        u->rss_bytes = mc.WorkingSetSize;
        u->cpu_ms = (uint64_t)(filetime_100ns(k) + filetime_100ns(us)) / 10000;
        ok = true;
    }
    CloseHandle(h);
    return ok;
}

bool pf_proc_name(int64_t pid, char *out, size_t len)
{
    wchar_t w[PF_PATH_MAX];
    DWORD n = PF_PATH_MAX;
    if (len) out[0] = 0;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!h) return false;
    BOOL ok = QueryFullProcessImageNameW(h, 0, w, &n);
    CloseHandle(h);
    if (!ok) return false;
    wchar_t *base = wcsrchr(w, L'\\');
    return to_utf8(base ? base + 1 : w, out, len);
}

int64_t pf_self_pid(void) { return GetCurrentProcessId(); }

bool pf_sys_get_usage(pf_sys_usage *u)
{
    MEMORYSTATUSEX ms;
    FILETIME idle, kernel, user;
    ms.dwLength = sizeof ms;
    if (!GlobalMemoryStatusEx(&ms) || !GetSystemTimes(&idle, &kernel, &user)) return false;
    u->mem_total = ms.ullTotalPhys;
    u->mem_used = ms.ullTotalPhys - ms.ullAvailPhys;
    u->cpu_total = (uint64_t)(filetime_100ns(kernel) + filetime_100ns(user));
    u->cpu_busy = u->cpu_total - (uint64_t)filetime_100ns(idle);
    return true;
}

int pf_cpu_count(void)
{
    DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return n ? (int)n : 1;
}

/* ---- environment ------------------------------------------------------ */
bool pf_getenv(const char *name, char *out, size_t len)
{
    wchar_t *w = to_wide(name);
    wchar_t v[PF_PATH_MAX * 4];
    if (len) out[0] = 0;
    if (!w) return false;
    DWORD n = GetEnvironmentVariableW(w, v, PF_PATH_MAX * 4);
    free(w);
    if (n == 0 || n >= PF_PATH_MAX * 4) return false;
    return to_utf8(v, out, len);
}

bool pf_exe_path(char *out, size_t len)
{
    wchar_t w[PF_PATH_MAX];
    DWORD n = GetModuleFileNameW(NULL, w, PF_PATH_MAX);
    if (n == 0 || n >= PF_PATH_MAX || !to_utf8(w, out, len)) return false;
    slashes(out);
    return true;
}

bool pf_default_home(char *out, size_t len)
{
    char base[PF_PATH_MAX];
    if (!pf_getenv("LOCALAPPDATA", base, sizeof base) && !pf_getenv("ProgramData", base, sizeof base))
        return false;
    slashes(base);
    return snprintf(out, len, "%s/PortForge", base) < (int)len;
}

bool pf_hosts_path(char *out, size_t len)
{
    char root[PF_PATH_MAX];
    if (!pf_getenv("SystemRoot", root, sizeof root)) return false;
    slashes(root);
    return snprintf(out, len, "%s/System32/drivers/etc/hosts", root) < (int)len;
}

bool pf_find_program(const char *name, char *out, size_t len)
{
    wchar_t *w = to_wide(name);
    wchar_t path[PF_PATH_MAX * 4], found[PF_PATH_MAX];
    if (!w) return false;
    /* Search PATH only: never the current directory, which may be a project. */
    DWORD n = GetEnvironmentVariableW(L"PATH", path, PF_PATH_MAX * 4);
    if (n > 0 && n < PF_PATH_MAX * 4) n = SearchPathW(path, w, L".exe", PF_PATH_MAX, found, NULL);
    else n = 0;
    free(w);
    if (n == 0 || n >= PF_PATH_MAX || !to_utf8(found, out, len)) return false;
    slashes(out);
    return true;
}

bool pf_run_elevated(const char *args)
{
    char exe[PF_PATH_MAX];
    SHELLEXECUTEINFOW si;
    DWORD code = 1;
    if (!pf_exe_path(exe, sizeof exe)) return false;
    wchar_t *file = to_wide(exe), *params = to_wide(args);
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    si.lpVerb = L"runas";
    si.lpFile = file;
    si.lpParameters = params;
    si.nShow = SW_HIDE;
    if (file && params && ShellExecuteExW(&si) && si.hProcess) {
        if (WaitForSingleObject(si.hProcess, 60000) == WAIT_OBJECT_0) GetExitCodeProcess(si.hProcess, &code);
        CloseHandle(si.hProcess);
    }
    free(file);
    free(params);
    return code == 0;
}

bool pf_open_url(const char *url)
{
    wchar_t *w = to_wide(url);
    INT_PTR r = w ? (INT_PTR)ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL) : 0;
    free(w);
    return r > 32;
}

char **pf_utf8_args(int *argc, char **argv)
{
    int n = 0;
    LPWSTR *w = CommandLineToArgvW(GetCommandLineW(), &n);
    if (!w) return argv;
    char **out = calloc((size_t)n + 1, sizeof *out);
    if (!out) {
        LocalFree(w);
        return argv;
    }
    for (int i = 0; i < n; i++) {
        size_t cap = wcslen(w[i]) * 3 + 1;
        out[i] = malloc(cap);
        if (!out[i] || !to_utf8(w[i], out[i], cap)) {
            LocalFree(w);
            return argv; /* start-up only: the few bytes do not matter */
        }
    }
    LocalFree(w);
    *argc = n;
    return out;
}

/* ---- shutdown --------------------------------------------------------- */
static HANDLE g_stop_event, g_done_event;

/* Windows tells only windows about the end of a session: console handlers are
 * left out as soon as a program has loaded user32.dll, as this one has. */
static LRESULT CALLBACK session_message(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    bool turkish = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_TURKISH;
    if (msg == WM_QUERYENDSESSION) { /* somebody else may still say no */
        ShutdownBlockReasonCreate(w, turkish ? L"PortForge veritaban\u0131n\u0131 kapat\u0131yor."
                                             : L"PortForge is closing the database.");
        return TRUE;
    }
    if (msg == WM_ENDSESSION) {
        if (wp) { /* the process may be gone as soon as this returns */
            SetEvent(g_stop_event);
            WaitForSingleObject(g_done_event, 10 * 60 * 1000);
        }
        ShutdownBlockReasonDestroy(w);
        return 0;
    }
    if (msg == WM_CLOSE) { /* taskkill without /F */
        SetEvent(g_stop_event);
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static void session_window(void *arg)
{
    WNDCLASSW wc;
    MSG msg;
    (void)arg;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = session_message;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = PF_SESSION_WINDOW;
    /* Never shown, but not a message-only window: those are not told either. */
    if (!RegisterClassW(&wc) || !CreateWindowExW(0, PF_SESSION_WINDOW, L"PortForge", 0, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL)) return;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) DispatchMessageW(&msg);
}

static BOOL WINAPI console_handler(DWORD type)
{
    if (type == CTRL_LOGOFF_EVENT) return TRUE; /* only services get it, and they go on */
    SetEvent(g_stop_event);
    if (type == CTRL_CLOSE_EVENT || type == CTRL_SHUTDOWN_EVENT) {
        /* Windows ends the process when this returns, so hold it here until
         * the services are down. The database is detached and has already
         * been told to stop, so it finishes even if Windows loses patience. */
        WaitForSingleObject(g_done_event, 60000);
    }
    return TRUE;
}

/* False for services: nobody signs out of their session. */
static bool session_visible(void)
{
    USEROBJECTFLAGS f = {0};
    return GetUserObjectInformationW(GetProcessWindowStation(), UOI_FLAGS, &f, sizeof f, NULL) && (f.dwFlags & WSF_VISIBLE);
}

void pf_shutdown_install(void)
{
    pf_thread t;
    if (g_stop_event) return;
    g_stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_done_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    SetConsoleCtrlHandler(console_handler, TRUE);
    /* Windows ends programs from the highest number to the lowest. PHP and the
     * database have 0x280 like everybody else, so they still run when it is our
     * turn to stop them properly. Services are told in another way. */
    SetProcessShutdownParameters(0x3FF, 0);
    if (session_visible() && pf_thread_start(&t, session_window, NULL)) CloseHandle(t);
}

void pf_shutdown_request(void)
{
    if (g_stop_event) SetEvent(g_stop_event);
}

bool pf_shutdown_wait(int timeout_ms)
{
    return WaitForSingleObject(g_stop_event, timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms) == WAIT_OBJECT_0;
}

void pf_shutdown_complete(void)
{
    if (g_done_event) SetEvent(g_done_event);
}
