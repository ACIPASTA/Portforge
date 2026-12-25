/* Linux and macOS implementation of the platform layer. */
#include "pal/pal.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <limits.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __APPLE__
#include <libproc.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <sys/sysctl.h>
#else
#include <sys/prctl.h>
#endif

extern char **environ;

/* ---- descriptors and fork() -------------------------------------------- */
/* A new process holds a copy of every descriptor until it runs its program,
 * also of a listener that the core closes in the meantime. The lock is held
 * for that long, so that nobody opens a port again too early.
 *
 * That leaves a moment at the end. The system closes the copies one by one,
 * macOS from the highest number down, and the pipe that reports the start goes
 * before the older listeners. So right after a start "in use" may still mean
 * such a copy, and pf_sock_listen() asks again until LETTING_GO_MS are over. */
enum { LETTING_GO_MS = 1000, ASK_AGAIN_MS = 5 };
static pthread_mutex_t g_spawning = PTHREAD_MUTEX_INITIALIZER;
static int64_t g_spawned_ms = -LETTING_GO_MS; /* guarded by g_spawning */

#ifdef __linux__
/* The system sets close-on-exec in the same step as it opens something. */
static void descriptors_lock(void) {}
static void descriptors_unlock(void) {}
#else
/* Here that is a second step, and no fork() may fall between the two: the
 * child would keep the descriptor, and its reader would never see the end. */
static pthread_mutex_t g_descriptors = PTHREAD_MUTEX_INITIALIZER;
static void descriptors_lock(void) { pthread_mutex_lock(&g_descriptors); }
static void descriptors_unlock(void) { pthread_mutex_unlock(&g_descriptors); }
#endif

static bool open_pipe(int p[2])
{
#ifdef __linux__
    return pipe2(p, O_CLOEXEC) == 0;
#else
    descriptors_lock();
    bool ok = pipe(p) == 0;
    if (ok) {
        fcntl(p[0], F_SETFD, FD_CLOEXEC);
        fcntl(p[1], F_SETFD, FD_CLOEXEC);
    }
    descriptors_unlock();
    return ok;
#endif
}

/* ---- lifecycle -------------------------------------------------------- */
bool pf_pal_init(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &sa, NULL);
    return true;
}

void pf_pal_cleanup(void) {}

/* ---- atomics ---------------------------------------------------------- */
int64_t pf_atomic_add(pf_atomic *a, int64_t delta) { return __atomic_add_fetch(&a->v, delta, __ATOMIC_SEQ_CST); }
int64_t pf_atomic_get(pf_atomic *a) { return __atomic_load_n(&a->v, __ATOMIC_SEQ_CST); }
void pf_atomic_set(pf_atomic *a, int64_t value) { __atomic_store_n(&a->v, value, __ATOMIC_SEQ_CST); }

/* ---- threads ---------------------------------------------------------- */
typedef struct thread_start {
    pf_thread_fn fn;
    void *arg;
} thread_start;

static void *thread_main(void *p)
{
    thread_start ts = *(thread_start *)p;
    free(p);
    ts.fn(ts.arg);
    return NULL;
}

/* macOS gives a thread 512 KB and musl even less; Windows and glibc more. */
#define STACK_BYTES ((size_t)2 << 20)

bool pf_thread_start(pf_thread *t, pf_thread_fn fn, void *arg)
{
    thread_start *ts = malloc(sizeof *ts);
    pthread_attr_t a;
    size_t have = 0;
    if (!ts) return false;
    ts->fn = fn;
    ts->arg = arg;
    pthread_attr_init(&a);
    if (pthread_attr_getstacksize(&a, &have) != 0 || have < STACK_BYTES) pthread_attr_setstacksize(&a, STACK_BYTES);
    bool ok = pthread_create(t, &a, thread_main, ts) == 0;
    pthread_attr_destroy(&a);
    if (!ok) free(ts);
    return ok;
}

void pf_thread_join(pf_thread t) { pthread_join(t, NULL); }
void pf_mutex_init(pf_mutex *m) { pthread_mutex_init(m, NULL); }
void pf_mutex_destroy(pf_mutex *m) { pthread_mutex_destroy(m); }
void pf_mutex_lock(pf_mutex *m) { pthread_mutex_lock(m); }
void pf_mutex_unlock(pf_mutex *m) { pthread_mutex_unlock(m); }

void pf_cond_init(pf_cond *c)
{
#ifdef __APPLE__
    pthread_cond_init(c, NULL);
#else
    /* Monotonic, so changing the wall clock cannot stall a waiter. */
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(c, &a);
    pthread_condattr_destroy(&a);
#endif
}

void pf_cond_destroy(pf_cond *c) { pthread_cond_destroy(c); }

bool pf_cond_wait(pf_cond *c, pf_mutex *m, int timeout_ms)
{
    if (timeout_ms < 0) return pthread_cond_wait(c, m) == 0;
    struct timespec ts;
#ifdef __APPLE__
    ts.tv_sec = timeout_ms / 1000;
    ts.tv_nsec = (long)(timeout_ms % 1000) * 1000000L;
    return pthread_cond_timedwait_relative_np(c, m, &ts) == 0;
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    return pthread_cond_timedwait(c, m, &ts) == 0;
#endif
}

void pf_cond_signal(pf_cond *c) { pthread_cond_signal(c); }
void pf_cond_broadcast(pf_cond *c) { pthread_cond_broadcast(c); }

void pf_sleep_ms(int ms)
{
    struct timespec ts;
    if (ms <= 0) return;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

/* ---- time and randomness ---------------------------------------------- */
int64_t pf_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

int64_t pf_now_ms(void) { return pf_now_us() / 1000; }

int64_t pf_unix_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

bool pf_random_bytes(void *out, size_t len)
{
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    char *p = out;
    if (fd < 0) return false;
    while (len > 0) {
        ssize_t n = read(fd, p, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        p += n;
        len -= (size_t)n;
    }
    close(fd);
    return len == 0;
}

/* ---- sockets ---------------------------------------------------------- */
static pf_neterr map_neterr(int e)
{
    switch (e) {
    case EADDRINUSE: return PF_NET_IN_USE;
    case EACCES:
    case EPERM: return PF_NET_DENIED;
    case EADDRNOTAVAIL: return PF_NET_BAD_ADDR;
    case ECONNREFUSED: return PF_NET_REFUSED;
    case ETIMEDOUT: return PF_NET_TIMEOUT;
    default: return PF_NET_OTHER;
    }
}

static void set_err(pf_neterr *err, pf_neterr v)
{
    if (err) *err = v;
}

static void prepare_fd(int fd)
{
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
}

static int new_socket(int family, int type)
{
#ifdef SOCK_CLOEXEC
    type |= SOCK_CLOEXEC;
#endif
    descriptors_lock();
    int fd = socket(family, type, 0);
    if (fd >= 0) prepare_fd(fd);
    descriptors_unlock();
    return fd;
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
    int on = 1;
    set_err(err, PF_NET_OK);
    if (!resolve(ip, port, true, &ai)) {
        set_err(err, PF_NET_BAD_ADDR);
        return PF_BAD_SOCK;
    }
    int s;
    for (int tries = 1;; tries++) {
        s = new_socket(ai->ai_family, SOCK_STREAM);
        if (s < 0) {
            set_err(err, PF_NET_OTHER);
            break;
        }
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
        if (ai->ai_family == AF_INET6) setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &on, sizeof on);
        pthread_mutex_lock(&g_spawning);
        int e = bind(s, ai->ai_addr, ai->ai_addrlen) != 0 || listen(s, backlog) != 0 ? errno : 0;
        bool again = e == EADDRINUSE && tries < LETTING_GO_MS / ASK_AGAIN_MS && pf_now_ms() - g_spawned_ms < LETTING_GO_MS;
        pthread_mutex_unlock(&g_spawning);
        if (e == 0) break;
        close(s); /* bind() may have worked and listen() not: the next try needs a new one */
        s = -1;
        if (!again) {
            set_err(err, map_neterr(e));
            break;
        }
        pf_sleep_ms(ASK_AGAIN_MS);
    }
    freeaddrinfo(ai);
    return s;
}

static void addr_to_text(const struct sockaddr_storage *ss, char *ip, size_t ip_len, uint16_t *port)
{
    if (ip_len) ip[0] = 0;
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in *a = (const struct sockaddr_in *)ss;
        inet_ntop(AF_INET, &a->sin_addr, ip, (socklen_t)ip_len);
        if (port) *port = ntohs(a->sin_port);
    } else if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)ss;
        inet_ntop(AF_INET6, &a->sin6_addr, ip, (socklen_t)ip_len);
        if (port) *port = ntohs(a->sin6_port);
    }
}

static void tune(int s)
{
    int on = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
}

pf_sock pf_sock_accept(pf_sock ls, char *ip, size_t ip_len, uint16_t *port)
{
    struct sockaddr_storage ss;
    socklen_t n = sizeof ss;
    descriptors_lock();
#ifdef __linux__
    int s = accept4(ls, (struct sockaddr *)&ss, &n, SOCK_CLOEXEC);
#else
    int s = accept(ls, (struct sockaddr *)&ss, &n);
#endif
    if (s >= 0) prepare_fd(s);
    descriptors_unlock();
    if (s < 0) return PF_BAD_SOCK;
    tune(s);
    addr_to_text(&ss, ip, ip_len, port);
    return s;
}

static int finish_connect(int s, const struct sockaddr *sa, socklen_t len, int timeout_ms)
{
    if (connect(s, sa, len) == 0) return 0;
    if (errno != EINPROGRESS) return errno;
    if (!pf_sock_wait(s, true, timeout_ms)) return ETIMEDOUT;
    int e = 0;
    socklen_t n = sizeof e;
    getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &n);
    return e;
}

pf_sock pf_sock_connect(const char *host, uint16_t port, int timeout_ms, pf_neterr *err)
{
    struct addrinfo *list = NULL;
    set_err(err, PF_NET_OK);
    if (!resolve(host, port, false, &list)) {
        set_err(err, PF_NET_BAD_ADDR);
        return PF_BAD_SOCK;
    }
    int result = -1;
    int64_t deadline = pf_now_ms() + timeout_ms;
    for (struct addrinfo *ai = list; ai && result < 0; ai = ai->ai_next) {
        int s = new_socket(ai->ai_family, SOCK_STREAM);
        if (s < 0) continue;
        int64_t left = deadline - pf_now_ms();
        int e = finish_connect(s, ai->ai_addr, ai->ai_addrlen, left < 0 ? 0 : (int)left);
        if (e == 0) {
            result = s;
        } else {
            set_err(err, map_neterr(e));
            close(s);
        }
    }
    freeaddrinfo(list);
    if (result >= 0) {
        set_err(err, PF_NET_OK);
        tune(result);
    }
    return result;
}

pf_sock pf_sock_connect_unix(const char *path, int timeout_ms, pf_neterr *err)
{
    struct sockaddr_un a;
    size_t n = strlen(path);
    set_err(err, PF_NET_OK);
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    if (n == 0 || n >= sizeof a.sun_path) {
        set_err(err, PF_NET_BAD_ADDR);
        return PF_BAD_SOCK;
    }
    memcpy(a.sun_path, path, n + 1);
    int s = new_socket(AF_UNIX, SOCK_STREAM);
    if (s < 0) {
        set_err(err, PF_NET_OTHER);
        return PF_BAD_SOCK;
    }
    int e = finish_connect(s, (struct sockaddr *)&a, sizeof a, timeout_ms);
    if (e != 0) {
        set_err(err, map_neterr(e));
        close(s);
        return PF_BAD_SOCK;
    }
    return s;
}

void pf_sock_close(pf_sock s)
{
    if (s != PF_BAD_SOCK) close(s);
}

void pf_sock_shutdown_write(pf_sock s) { shutdown(s, SHUT_WR); }
void pf_sock_shutdown_both(pf_sock s) { shutdown(s, SHUT_RDWR); }

uint16_t pf_sock_local_port(pf_sock s)
{
    struct sockaddr_storage ss;
    socklen_t n = sizeof ss;
    char ip[64];
    uint16_t port = 0;
    if (getsockname(s, (struct sockaddr *)&ss, &n) == 0) addr_to_text(&ss, ip, sizeof ip, &port);
    return port;
}

int pf_poll(pf_pollfd *fds, size_t n, int timeout_ms)
{
    int r;
    do {
        r = poll(fds, (nfds_t)n, timeout_ms);
    } while (r < 0 && errno == EINTR);
    return r;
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
        ssize_t n = recv(s, buf, len, 0);
        if (n >= 0) return (int)n;
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) return PF_IO_ERROR;
        if (timeout_ms == 0) return PF_IO_WOULDBLOCK;
        if (!pf_sock_wait(s, false, timeout_ms)) return PF_IO_TIMEOUT;
    }
}

int pf_sock_send(pf_sock s, const void *buf, size_t len, int timeout_ms)
{
#ifdef MSG_NOSIGNAL
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    if (len > INT_MAX) len = INT_MAX;
    for (;;) {
        ssize_t n = send(s, buf, len, flags);
        if (n >= 0) return (int)n;
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) return PF_IO_ERROR;
        if (timeout_ms == 0) return PF_IO_WOULDBLOCK;
        if (!pf_sock_wait(s, true, timeout_ms)) return PF_IO_TIMEOUT;
    }
}

bool pf_wakeup_open(pf_wakeup *w)
{
    int p[2];
    if (!open_pipe(p)) return false;
    prepare_fd(p[0]);
    prepare_fd(p[1]);
    w->rd = p[0];
    w->wr = p[1];
    return true;
}

void pf_wakeup_signal(pf_wakeup *w)
{
    ssize_t n = write(w->wr, "x", 1);
    (void)n; /* a full pipe already means "wake up" */
}

void pf_wakeup_drain(pf_wakeup *w)
{
    char b[64];
    while (read(w->rd, b, sizeof b) > 0) {
    }
}

void pf_wakeup_close(pf_wakeup *w)
{
    pf_sock_close(w->rd);
    pf_sock_close(w->wr);
    w->rd = w->wr = PF_BAD_SOCK;
}

#ifdef __APPLE__
static bool listens_on(pid_t pid, uint16_t port)
{
    int bytes = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, NULL, 0);
    if (bytes <= 0) return false; /* gone, or another user's program */
    struct proc_fdinfo *fds = malloc((size_t)bytes);
    bool found = false;
    int n = fds ? proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fds, bytes) / (int)sizeof *fds : 0;
    for (int i = 0; i < n && !found; i++) {
        struct socket_fdinfo si;
        if (fds[i].proc_fdtype != PROX_FDTYPE_SOCKET) continue;
        if (proc_pidfdinfo(pid, fds[i].proc_fd, PROC_PIDFDSOCKETINFO, &si, sizeof si) < (int)sizeof si) continue;
        if (si.psi.soi_kind != SOCKINFO_TCP) continue;
        const struct tcp_sockinfo *t = &si.psi.soi_proto.pri_tcp;
        found = t->tcpsi_state == TSI_S_LISTEN && ntohs((uint16_t)t->tcpsi_ini.insi_lport) == port;
    }
    free(fds);
    return found;
}

void pf_find_port_owner(uint16_t port, pf_port_owner *out)
{
    memset(out, 0, sizeof *out);
    int bytes = proc_listpids(PROC_ALL_PIDS, 0, NULL, 0);
    if (bytes <= 0) return;
    pid_t *pids = calloc(1, (size_t)bytes);
    if (!pids) return;
    int n = proc_listpids(PROC_ALL_PIDS, 0, pids, bytes) / (int)sizeof *pids;
    for (int i = 0; i < n && !out->found; i++) {
        if (pids[i] <= 0 || !listens_on(pids[i], port)) continue;
        out->found = true;
        out->pid = pids[i];
        pf_proc_name(pids[i], out->name, sizeof out->name);
    }
    free(pids);
}

bool pf_port_listening(uint16_t port)
{
    /* Connecting would be simpler, but php-cgi would have to answer it and
     * count it as one of the requests after which it ends. Our own children
     * are asked first, because they are almost always the ones meant. */
    pid_t children[256];
    int n = proc_listpids(PROC_PPID_ONLY, (uint32_t)getpid(), children, sizeof children) / (int)sizeof *children;
    for (int i = 0; i < n; i++)
        if (children[i] > 0 && listens_on(children[i], port)) return true;
    pf_port_owner o;
    pf_find_port_owner(port, &o);
    return o.found;
}
#else
static bool inode_for_port(const char *table, uint16_t port, unsigned long *inode)
{
    char line[512];
    bool found = false;
    FILE *f = fopen(table, "re");
    if (!f) return false;
    while (!found && fgets(line, sizeof line, f)) {
        unsigned lport = 0, state = 0;
        unsigned long ino = 0;
        if (sscanf(line, " %*d: %*[0-9A-Fa-f]:%x %*[0-9A-Fa-f]:%*x %x %*s %*s %*s %*u %*d %lu", &lport,
                   &state, &ino) == 3 &&
            state == 0x0A && lport == port) {
            *inode = ino;
            found = true;
        }
    }
    fclose(f);
    return found;
}

bool pf_port_listening(uint16_t port)
{
    unsigned long inode;
    return inode_for_port("/proc/net/tcp", port, &inode) || inode_for_port("/proc/net/tcp6", port, &inode);
}

void pf_find_port_owner(uint16_t port, pf_port_owner *out)
{
    unsigned long inode = 0;
    char want[64];
    memset(out, 0, sizeof *out);
    if (!inode_for_port("/proc/net/tcp", port, &inode) && !inode_for_port("/proc/net/tcp6", port, &inode))
        return;
    out->found = true;
    snprintf(want, sizeof want, "socket:[%lu]", inode);
    DIR *proc = opendir("/proc");
    struct dirent *e;
    while (proc && out->pid == 0 && (e = readdir(proc)) != NULL) {
        long pid = strtol(e->d_name, NULL, 10);
        char dir[64];
        if (pid <= 0) continue;
        snprintf(dir, sizeof dir, "/proc/%ld/fd", pid);
        DIR *fds = opendir(dir);
        struct dirent *fe;
        while (fds && (fe = readdir(fds)) != NULL) {
            char link[352], target[64];
            snprintf(link, sizeof link, "%s/%s", dir, fe->d_name);
            ssize_t n = readlink(link, target, sizeof target - 1);
            if (n <= 0) continue;
            target[n] = 0;
            if (strcmp(target, want) == 0) {
                out->pid = pid;
                pf_proc_name(pid, out->name, sizeof out->name);
                break;
            }
        }
        if (fds) closedir(fds);
    }
    if (proc) closedir(proc);
}
#endif

int pf_parse_ip(const char *text, uint8_t out[16])
{
    if (inet_pton(AF_INET, text, out) == 1) return 4;
    return inet_pton(AF_INET6, text, out) == 1 ? 16 : 0;
}

int pf_lan_addresses(char out[][46], int max)
{
    struct ifaddrs *list = NULL;
    int n = 0;
    if (getifaddrs(&list) != 0) return 0;
    for (struct ifaddrs *a = list; a && n < max; a = a->ifa_next) {
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET) continue;
        if (!(a->ifa_flags & IFF_UP) || (a->ifa_flags & IFF_LOOPBACK)) continue;
        inet_ntop(AF_INET, &((struct sockaddr_in *)(void *)a->ifa_addr)->sin_addr, out[n], 46);
        if (strncmp(out[n], "169.254.", 8) != 0) n++;
    }
    freeifaddrs(list);
    return n;
}

/* ---- files ------------------------------------------------------------ */
pf_file pf_file_open(const char *path, pf_open_mode mode)
{
    if (mode == PF_OPEN_UPDATE) return open(path, O_RDWR | O_CLOEXEC);
    /* O_NONBLOCK: opening a FIFO in a web root must not hang a worker. */
    int flags = mode == PF_OPEN_READ ? O_RDONLY | O_NONBLOCK
                : mode == PF_OPEN_TRUNC ? O_RDWR | O_CREAT | O_TRUNC
                                        : O_WRONLY | O_CREAT | O_APPEND;
    int fd = open(path, flags | O_CLOEXEC, 0640);
    if (fd >= 0 && mode == PF_OPEN_READ) {
        struct stat st;
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            close(fd);
            return PF_BAD_FILE;
        }
    }
    return fd;
}

void pf_file_close(pf_file f)
{
    if (f != PF_BAD_FILE) close(f);
}

int64_t pf_file_read(pf_file f, void *buf, size_t len)
{
    ssize_t n;
    do {
        n = read(f, buf, len);
    } while (n < 0 && errno == EINTR);
    return n;
}

int64_t pf_file_pread(pf_file f, void *buf, size_t len, int64_t off)
{
    ssize_t n;
    do {
        n = pread(f, buf, len, (off_t)off);
    } while (n < 0 && errno == EINTR);
    return n;
}

bool pf_file_write(pf_file f, const void *buf, size_t len)
{
    const char *p = buf;
    while (len > 0) {
        ssize_t n = write(f, p, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

bool pf_file_seek(pf_file f, int64_t off) { return lseek(f, (off_t)off, SEEK_SET) >= 0; }

bool pf_file_truncate(pf_file f, int64_t size) { return ftruncate(f, (off_t)size) == 0; }

bool pf_file_sync(pf_file f)
{
#ifdef __APPLE__
    /* fsync() on macOS stops at the drive's cache. */
    if (fcntl(f, F_FULLFSYNC) == 0) return true;
#endif
    return fsync(f) == 0;
}

static void fill_stat(pf_statinfo *out, const struct stat *st)
{
    out->is_dir = S_ISDIR(st->st_mode);
    out->is_file = S_ISREG(st->st_mode);
    out->size = (int64_t)st->st_size;
    out->mtime = (int64_t)st->st_mtime;
#ifdef __APPLE__
    out->mtime_ns = (int64_t)st->st_mtimespec.tv_sec * 1000000000LL + st->st_mtimespec.tv_nsec;
#else
    out->mtime_ns = (int64_t)st->st_mtim.tv_sec * 1000000000LL + st->st_mtim.tv_nsec;
#endif
}

bool pf_file_stat(pf_file f, pf_statinfo *out)
{
    struct stat st;
    if (fstat(f, &st) != 0) return false;
    fill_stat(out, &st);
    return true;
}

bool pf_stat(const char *path, pf_statinfo *out)
{
    struct stat st;
    if (stat(path, &st) != 0) return false;
    fill_stat(out, &st);
    return true;
}

bool pf_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

bool pf_is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool copy_out(const char *s, char *out, size_t len)
{
    size_t n = strlen(s);
    if (n >= len) return false;
    memcpy(out, s, n + 1);
    return true;
}

bool pf_realpath(const char *path, char *out, size_t len)
{
    char tmp[PATH_MAX];
    return realpath(path, tmp) != NULL && copy_out(tmp, out, len);
}

bool pf_file_realpath(pf_file f, char *out, size_t len)
{
#ifdef __APPLE__
    char tmp[PATH_MAX];
    return fcntl(f, F_GETPATH, tmp) == 0 && copy_out(tmp, out, len);
#else
    char link[64];
    snprintf(link, sizeof link, "/proc/self/fd/%d", f);
    ssize_t n = readlink(link, out, len);
    if (n <= 0 || (size_t)n >= len) return false;
    out[n] = 0;
    return true;
#endif
}

static void sync_parent(const char *path)
{
    char dir[PF_PATH_MAX];
    const char *slash = strrchr(path, '/');
    size_t n = slash ? (size_t)(slash - path) : 0;
    if (n >= sizeof dir) return;
    if (!slash) {
        dir[0] = '.';
        n = 1;
    } else if (n == 0) {
        dir[0] = '/';
        n = 1;
    } else {
        memcpy(dir, path, n);
    }
    dir[n] = 0;
    int fd = open(dir, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        fsync(fd);
        close(fd);
    }
}

bool pf_rename_replace(const char *from, const char *to)
{
    if (rename(from, to) != 0) return false;
    sync_parent(to);
    return true;
}

bool pf_remove(const char *path) { return unlink(path) == 0; }
bool pf_remove_dir(const char *path) { return rmdir(path) == 0; }

bool pf_mkdirs(const char *path)
{
    char tmp[PF_PATH_MAX];
    if (!copy_out(path, tmp, sizeof tmp) || !tmp[0]) return false;
    for (char *p = tmp + 1;; p++) {
        if (*p != '/' && *p != 0) continue;
        char keep = *p;
        *p = 0;
        if (mkdir(tmp, 0750) != 0 && errno != EEXIST) return pf_is_dir(path);
        *p = keep;
        if (keep == 0) break;
    }
    return pf_is_dir(path);
}

bool pf_restrict_to_owner(const char *path) { return chmod(path, 0600) == 0; }

bool pf_list_dir(const char *path, pf_dir_cb cb, void *ctx)
{
    DIR *d = opendir(path);
    struct dirent *e;
    if (!d) return false;
    while ((e = readdir(d)) != NULL) {
        char full[PF_PATH_MAX];
        pf_statinfo st;
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        if (snprintf(full, sizeof full, "%s/%s", path, e->d_name) >= (int)sizeof full) continue;
        if (!pf_stat(full, &st)) continue;
        if (!cb(ctx, e->d_name, &st)) break;
    }
    closedir(d);
    return true;
}

int64_t pf_disk_free(const char *path)
{
    struct statvfs v;
    if (statvfs(path, &v) != 0) return -1;
    return (int64_t)v.f_bavail * (int64_t)v.f_frsize;
}

pf_file pf_lock_file(const char *path)
{
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return PF_BAD_FILE;
    }
    return fd;
}

pf_file pf_temp_file(const char *dir)
{
    char path[PF_PATH_MAX];
    if (snprintf(path, sizeof path, "%s/spool-XXXXXX", dir) >= (int)sizeof path) return PF_BAD_FILE;
    int fd = mkostemp(path, O_CLOEXEC);
    if (fd >= 0) unlink(path);
    return fd;
}

/* ---- processes -------------------------------------------------------- */
void pf_proc_spec_init(pf_proc_spec *spec)
{
    memset(spec, 0, sizeof *spec);
    spec->in = spec->out = spec->err = PF_BAD_FILE;
}

static bool key_equal(const char *a, const char *b)
{
    while (*a && *a == *b && *a != '=') {
        a++;
        b++;
    }
    return *a == '=' && *b == '=';
}

static char **build_env(const pf_proc_spec *spec)
{
    static const char *const keep[] = {"PATH=", "HOME=", "LANG=", "TMPDIR=", "TZ=", "JAVA_HOME="};
    size_t base = 0, extra = 0, n = 0;
    while (environ[base]) base++;
    while (spec->env && spec->env[extra]) extra++;
    char **out = calloc(base + extra + 1, sizeof *out);
    if (!out) return NULL;
    for (size_t i = 0; i < base; i++) {
        bool take = !spec->clean_env;
        for (size_t k = 0; !take && k < sizeof keep / sizeof *keep; k++) take = key_equal(environ[i], keep[k]);
        for (size_t k = 0; take && k < extra; k++)
            if (key_equal(environ[i], spec->env[k])) take = false;
        if (take) out[n++] = environ[i];
    }
    for (size_t k = 0; k < extra; k++) out[n++] = (char *)(uintptr_t)spec->env[k];
    return out;
}

#ifdef __linux__
/* PR_SET_PDEATHSIG does this job, see spawn(). */
static int start_watcher(void) { return -1; }
static void forget_child(pid_t pid) { (void)pid; }
#else
/* When the core dies for whatever reason, its children must not live on and
 * keep ports and files. macOS cannot be told so. Instead a small process of
 * our own reads from a pipe that nobody but the core holds open. The end of
 * that pipe means that the core is gone, and the watcher then ends every
 * process group still on its list.
 *
 * A message is a process id when a child starts, and minus that id once it has
 * ended. g_spawning guards the variable. */
static int g_watcher = -1;

/* Runs in a fork of a threaded program: system calls only, no libc state.
 * Closes ready when it holds nothing of the core's any more. */
static void watch(int rd, int ready)
{
    static pid_t list[1024];
    struct sigaction sa;
    int n = 0, limit = getdtablesize();
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_IGN;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    setsid(); /* Ctrl+C is meant for the core */
    for (int fd = 0; fd < limit; fd++) /* its ports, locks and output, too */
        if (fd != rd && fd != ready) close(fd);
    close(ready);
    for (;;) {
        int32_t message = 0;
        ssize_t got = read(rd, &message, sizeof message);
        if (got < 0 && errno == EINTR) continue;
        if (got != (ssize_t)sizeof message) break;
        if (message > 0 && n < (int)(sizeof list / sizeof *list)) list[n++] = message;
        for (int i = 0; message < 0 && i < n; i++) {
            if (list[i] != -message) continue;
            list[i] = list[--n];
            break;
        }
    }
    while (n > 0) kill(-list[--n], SIGKILL);
    _exit(0);
}

/* Returns where children announce themselves. Called with g_spawning held. */
static int start_watcher(void)
{
    int p[2], ready[2];
    char c;
    if (g_watcher >= 0 || !open_pipe(p)) return g_watcher;
    if (!open_pipe(ready)) {
        close(p[0]);
        close(p[1]);
        return -1;
    }
    descriptors_lock();
    pid_t pid = fork();
    if (pid == 0) watch(p[0], ready[1]);
    descriptors_unlock();
    close(p[0]);
    close(ready[1]);
    while (pid > 0 && read(ready[0], &c, 1) < 0 && errno == EINTR) {}
    close(ready[0]);
    if (pid < 0) close(p[1]);
    else g_watcher = p[1];
    return g_watcher;
}

/* Called with g_spawning held, after the child has been collected. */
static void forget_child(pid_t pid)
{
    int32_t message = -(int32_t)pid;
    if (g_watcher < 0 || write(g_watcher, &message, sizeof message) == (ssize_t)sizeof message) return;
    close(g_watcher); /* somebody ended the watcher: the next child gets a new one */
    g_watcher = -1;
}
#endif

/* Called with g_spawning held until the child runs its own program. */
static bool spawn(const pf_proc_spec *spec, pf_proc *out, char *err, size_t err_len)
{
    int report[2];
    if (!open_pipe(report)) return false;

    /* Everything that allocates happens before fork(): another thread may
     * hold the malloc lock at that moment. */
    char **env = build_env(spec);
    int null_fd = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (!env || null_fd < 0) {
        free(env);
        if (null_fd >= 0) close(null_fd);
        close(report[0]);
        close(report[1]);
        return false;
    }
    int fds[3] = {spec->in >= 0 ? spec->in : null_fd, spec->out >= 0 ? spec->out : null_fd,
                  spec->err >= 0 ? spec->err : null_fd};
    pid_t parent = getpid();
    int watcher = spec->detached ? -1 : start_watcher();

    descriptors_lock();
    pid_t pid = fork();
    if (pid == 0) {
        struct sigaction sa;
        sigset_t none;
        if (spec->detached) {
            setsid();
        } else {
            setpgid(0, 0);
#ifdef __linux__
            prctl(PR_SET_PDEATHSIG, SIGKILL);
            if (getppid() != parent) _exit(127);
#endif
        }
        if (watcher >= 0) { /* before the core could die without having told */
            int32_t me = (int32_t)getpid();
            ssize_t w = write(watcher, &me, sizeof me);
            (void)w;
        }
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = SIG_DFL;
        sigaction(SIGPIPE, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGHUP, &sa, NULL);
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        /* Move the sources out of 0..2 first so dup2 cannot clobber one. */
        for (int i = 0; i < 3; i++) {
            int fd = fcntl(fds[i], F_DUPFD, 3);
            if (fd < 0) goto fail;
            fds[i] = fd;
        }
        for (int i = 0; i < 3; i++) {
            int fl = fcntl(fds[i], F_GETFL, 0);
            if (fl >= 0) fcntl(fds[i], F_SETFL, fl & ~O_NONBLOCK);
            if (dup2(fds[i], i) < 0) goto fail;
            close(fds[i]);
        }
        if (spec->cwd && chdir(spec->cwd) != 0) goto fail;
        execve(spec->argv[0], (char *const *)(uintptr_t)spec->argv, env);
    fail:;
        int e = errno;
        ssize_t w = write(report[1], &e, sizeof e);
        (void)w;
        _exit(127);
    }
    int fork_errno = errno;
    descriptors_unlock();
    (void)parent;
    close(report[1]);
    close(null_fd);
    free(env);

    int child_errno = 0;
    if (pid < 0) {
        child_errno = fork_errno;
    } else {
        ssize_t n;
        do {
            n = read(report[0], &child_errno, sizeof child_errno);
        } while (n < 0 && errno == EINTR);
        if (n != (ssize_t)sizeof child_errno) {
            child_errno = 0; /* exec closed the pipe: success */
        } else {
            waitpid(pid, NULL, 0);
            forget_child(pid);
        }
    }
    close(report[0]);
    if (child_errno != 0) {
        char msg[128] = "";
#if defined(__GLIBC__) && defined(_GNU_SOURCE)
        const char *m = strerror_r(child_errno, msg, sizeof msg);
#else
        strerror_r(child_errno, msg, sizeof msg);
        const char *m = msg;
#endif
        if (err_len) snprintf(err, err_len, "cannot start %s: %s", spec->argv[0], m);
        return false;
    }
    if (!spec->detached) setpgid(pid, pid);
    out->pid = pid;
    out->is_child = true;
    return true;
}

bool pf_proc_spawn(const pf_proc_spec *spec, pf_proc *out, char *err, size_t err_len)
{
    memset(out, 0, sizeof *out);
    if (err_len) err[0] = 0;
    pthread_mutex_lock(&g_spawning);
    bool ok = spawn(spec, out, err, err_len);
    g_spawned_ms = pf_now_ms();
    pthread_mutex_unlock(&g_spawning);
    return ok;
}

bool pf_proc_adopt(int64_t pid, pf_proc *out)
{
    memset(out, 0, sizeof *out);
    if (pid <= 1 || pid > INT_MAX) return false;
    if (kill((pid_t)pid, 0) != 0 && errno != EPERM) return false;
    out->pid = pid;
    return true;
}

bool pf_proc_has_exited(pf_proc *p)
{
    int st = 0;
    if (p->exited || p->pid <= 0) return true;
    if (!p->is_child) {
        if (kill((pid_t)p->pid, 0) != 0 && errno == ESRCH) p->exited = true;
        return p->exited;
    }
    pid_t r = waitpid((pid_t)p->pid, &st, WNOHANG);
    if (r == 0 || (r < 0 && errno == EINTR)) return false;
    p->exited = true;
    if (r > 0) {
        p->exit_code = WIFSIGNALED(st) ? 128 + WTERMSIG(st) : WEXITSTATUS(st);
        pthread_mutex_lock(&g_spawning);
        forget_child((pid_t)p->pid);
        pthread_mutex_unlock(&g_spawning);
    }
    return true;
}

bool pf_proc_wait(pf_proc *p, int timeout_ms)
{
    int64_t deadline = pf_now_ms() + timeout_ms;
    int pause = 1;
    while (!pf_proc_has_exited(p)) {
        if (timeout_ms >= 0 && pf_now_ms() >= deadline) return false;
        pf_sleep_ms(pause);
        if (pause < 20) pause *= 2;
    }
    return true;
}

bool pf_proc_request_stop(pf_proc *p)
{
    return p->pid > 1 && !p->exited && kill((pid_t)p->pid, SIGTERM) == 0;
}

void pf_proc_kill(pf_proc *p)
{
    if (p->pid <= 1) return;
    /* The leader may be gone while its children still run. */
    if (p->is_child) kill(-(pid_t)p->pid, SIGKILL);
    if (!p->exited) kill((pid_t)p->pid, SIGKILL);
}

void pf_proc_close(pf_proc *p) { memset(p, 0, sizeof *p); }

bool pf_pipe(pf_file *rd, pf_file *wr)
{
    int p[2];
    if (!open_pipe(p)) return false;
    *rd = p[0];
    *wr = p[1];
    return true;
}

int pf_pipe_read(pf_file f, void *buf, size_t len, int timeout_ms)
{
    if (!pf_sock_wait(f, false, timeout_ms)) return PF_IO_TIMEOUT;
    int64_t n = pf_file_read(f, buf, len > 0x100000 ? 0x100000 : len);
    return n < 0 ? PF_IO_ERROR : (int)n;
}

#ifdef __APPLE__
bool pf_proc_get_usage(int64_t pid, pf_proc_usage *u)
{
    struct proc_taskinfo ti;
    static mach_timebase_info_data_t tb;
    if (proc_pidinfo((int)pid, PROC_PIDTASKINFO, 0, &ti, sizeof ti) < (int)sizeof ti) return false;
    if (tb.denom == 0) mach_timebase_info(&tb);
    u->rss_bytes = ti.pti_resident_size;
    u->cpu_ms = (ti.pti_total_user + ti.pti_total_system) / 1000000 * tb.numer / tb.denom;
    return true;
}

bool pf_proc_name(int64_t pid, char *out, size_t len)
{
    if (len) out[0] = 0;
    return proc_name((int)pid, out, (uint32_t)len) > 0;
}

bool pf_sys_get_usage(pf_sys_usage *u)
{
    host_cpu_load_info_data_t cpu;
    vm_statistics64_data_t vm;
    mach_msg_type_number_t n = HOST_CPU_LOAD_INFO_COUNT;
    uint64_t mem = 0;
    size_t len = sizeof mem;
    mach_port_t host = mach_host_self();
    if (host_statistics(host, HOST_CPU_LOAD_INFO, (host_info_t)&cpu, &n) != KERN_SUCCESS) return false;
    n = HOST_VM_INFO64_COUNT;
    if (host_statistics64(host, HOST_VM_INFO64, (host_info64_t)&vm, &n) != KERN_SUCCESS) return false;
    if (sysctlbyname("hw.memsize", &mem, &len, NULL, 0) != 0) return false;
    uint64_t busy = (uint64_t)cpu.cpu_ticks[CPU_STATE_USER] + cpu.cpu_ticks[CPU_STATE_SYSTEM] +
                    cpu.cpu_ticks[CPU_STATE_NICE];
    u->cpu_busy = busy;
    u->cpu_total = busy + cpu.cpu_ticks[CPU_STATE_IDLE];
    u->mem_total = mem;
    u->mem_used = ((uint64_t)vm.active_count + vm.wire_count + vm.compressor_page_count) *
                  (uint64_t)sysconf(_SC_PAGESIZE);
    return true;
}
#else
bool pf_proc_get_usage(int64_t pid, pf_proc_usage *u)
{
    char path[64], buf[1024];
    long pages = 0;
    unsigned long ut = 0, st = 0;
    snprintf(path, sizeof path, "/proc/%lld/statm", (long long)pid);
    FILE *f = fopen(path, "re");
    if (!f) return false;
    bool ok = fscanf(f, "%*s %ld", &pages) == 1;
    fclose(f);
    snprintf(path, sizeof path, "/proc/%lld/stat", (long long)pid);
    f = fopen(path, "re");
    if (!ok || !f) {
        if (f) fclose(f);
        return false;
    }
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    /* The command name may itself contain spaces and parentheses. */
    const char *p = strrchr(buf, ')');
    if (!p || sscanf(p + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &ut, &st) != 2) return false;
    u->rss_bytes = (uint64_t)pages * (uint64_t)sysconf(_SC_PAGESIZE);
    u->cpu_ms = (uint64_t)(ut + st) * 1000u / (uint64_t)sysconf(_SC_CLK_TCK);
    return true;
}

bool pf_proc_name(int64_t pid, char *out, size_t len)
{
    char path[64];
    if (!len) return false;
    out[0] = 0;
    snprintf(path, sizeof path, "/proc/%lld/comm", (long long)pid);
    FILE *f = fopen(path, "re");
    if (!f) return false;
    bool ok = fgets(out, (int)len, f) != NULL;
    fclose(f);
    out[strcspn(out, "\n")] = 0;
    return ok;
}

bool pf_sys_get_usage(pf_sys_usage *u)
{
    unsigned long long us, ni, sy, id, io, irq, sirq, total = 0, avail = 0, v;
    char line[256];
    FILE *f = fopen("/proc/stat", "re");
    if (!f) return false;
    int n = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu", &us, &ni, &sy, &id, &io, &irq, &sirq);
    fclose(f);
    if (n != 7) return false;
    f = fopen("/proc/meminfo", "re");
    if (!f) return false;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "MemTotal: %llu", &v) == 1) total = v * 1024;
        else if (sscanf(line, "MemAvailable: %llu", &v) == 1) avail = v * 1024;
    }
    fclose(f);
    u->cpu_busy = us + ni + sy + irq + sirq;
    u->cpu_total = u->cpu_busy + id + io;
    u->mem_total = total;
    u->mem_used = total > avail ? total - avail : 0;
    return true;
}
#endif

int64_t pf_self_pid(void) { return getpid(); }

int pf_cpu_count(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
}

/* ---- environment ------------------------------------------------------ */
bool pf_getenv(const char *name, char *out, size_t len)
{
    const char *v = getenv(name);
    if (len) out[0] = 0;
    return v && *v && copy_out(v, out, len);
}

bool pf_exe_path(char *out, size_t len)
{
#ifdef __APPLE__
    char tmp[PATH_MAX];
    uint32_t n = sizeof tmp;
    return _NSGetExecutablePath(tmp, &n) == 0 && pf_realpath(tmp, out, len);
#else
    ssize_t n = readlink("/proc/self/exe", out, len);
    if (n <= 0 || (size_t)n >= len) return false;
    out[n] = 0;
    return true;
#endif
}

bool pf_default_home(char *out, size_t len)
{
    char base[PF_PATH_MAX];
#ifndef __APPLE__
    if (pf_getenv("XDG_DATA_HOME", base, sizeof base) && base[0] == '/')
        return snprintf(out, len, "%s/portforge", base) < (int)len;
#endif
    if (!pf_getenv("HOME", base, sizeof base)) return false;
#ifdef __APPLE__
    return snprintf(out, len, "%s/Library/Application Support/PortForge", base) < (int)len;
#else
    return snprintf(out, len, "%s/.local/share/portforge", base) < (int)len;
#endif
}

bool pf_hosts_path(char *out, size_t len) { return copy_out("/etc/hosts", out, len); }

bool pf_find_program(const char *name, char *out, size_t len)
{
    char env[PF_PATH_MAX * 3], path[PF_PATH_MAX * 4];
    if (!pf_getenv("PATH", env, sizeof env)) env[0] = 0;
    snprintf(path, sizeof path, "%s:/usr/bin:/bin:/usr/sbin:/usr/local/sbin:/usr/local/bin:/opt/homebrew/bin:/opt/homebrew/sbin", env);
    char *save = NULL;
    for (char *d = strtok_r(path, ":", &save); d; d = strtok_r(NULL, ":", &save)) {
        struct stat st;
        if (d[0] != '/') continue; /* never relative to the current directory */
        if (snprintf(out, len, "%s/%s", d, name) >= (int)len) continue;
        if (stat(out, &st) == 0 && S_ISREG(st.st_mode) && access(out, X_OK) == 0) return true;
    }
    if (len) out[0] = 0;
    return false;
}

bool pf_run_elevated(const char *args)
{
    (void)args; /* the caller shows the sudo command instead */
    return false;
}

bool pf_open_url(const char *url)
{
#ifdef __APPLE__
    static const char opener[] = "open";
#else
    static const char opener[] = "xdg-open";
#endif
    char program[PF_PATH_MAX], err[128];
    pf_proc_spec spec;
    pf_proc p;
    if (!pf_find_program(opener, program, sizeof program)) return false;
    const char *argv[] = {program, url, NULL};
    pf_proc_spec_init(&spec);
    spec.argv = argv;
    spec.detached = true;
    if (!pf_proc_spawn(&spec, &p, err, sizeof err)) return false;
    pf_proc_wait(&p, 3000);
    pf_proc_close(&p);
    return true;
}

char **pf_utf8_args(int *argc, char **argv)
{
    (void)argc;
    return argv;
}

/* ---- shutdown --------------------------------------------------------- */
static int g_stop_pipe[2] = {-1, -1};

static void on_signal(int sig)
{
    int saved = errno;
    (void)sig;
    ssize_t n = write(g_stop_pipe[1], "s", 1);
    (void)n;
    errno = saved;
}

void pf_shutdown_install(void)
{
    struct sigaction sa;
    if (g_stop_pipe[0] >= 0 || !open_pipe(g_stop_pipe)) return;
    prepare_fd(g_stop_pipe[0]);
    prepare_fd(g_stop_pipe[1]);
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
}

void pf_shutdown_request(void)
{
    if (g_stop_pipe[1] >= 0) on_signal(0);
}

/* The byte stays in the pipe, so every later wait returns at once. */
bool pf_shutdown_wait(int timeout_ms) { return pf_sock_wait(g_stop_pipe[0], false, timeout_ms); }

void pf_shutdown_complete(void) {}
