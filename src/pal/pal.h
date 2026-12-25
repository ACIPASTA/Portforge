/*
 * Platform Abstraction Layer.
 *
 * One contract, two implementations: pal_win32.c and pal_posix.c. Nothing
 * outside src/pal (and the Win32-only tray) includes an OS header directly.
 *
 * Conventions
 *  - Every path and string is UTF-8. '/' is accepted as separator everywhere.
 *  - Every socket is non-blocking and never inherited by child processes.
 *    Blocking behaviour comes from explicit timeouts.
 *  - Functions return true / >= 0 on success unless stated otherwise.
 */
#ifndef PF_PAL_H
#define PF_PAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET pf_sock;
typedef SRWLOCK pf_mutex;
typedef CONDITION_VARIABLE pf_cond;
typedef HANDLE pf_thread;
typedef HANDLE pf_file;
typedef WSAPOLLFD pf_pollfd;
#define PF_BAD_SOCK INVALID_SOCKET
#define PF_BAD_FILE INVALID_HANDLE_VALUE
#else
#include <poll.h>
#include <pthread.h>
#include <sys/types.h>
typedef int pf_sock;
typedef pthread_mutex_t pf_mutex;
typedef pthread_cond_t pf_cond;
typedef pthread_t pf_thread;
typedef int pf_file;
typedef struct pollfd pf_pollfd;
#define PF_BAD_SOCK (-1)
#define PF_BAD_FILE (-1)
#endif

#define PF_PATH_MAX 1024

#if defined(__GNUC__) || defined(__clang__)
#if defined(__MINGW32__)
#define PF_PRINTF(a, b) __attribute__((format(__gnu_printf__, a, b)))
#else
#define PF_PRINTF(a, b) __attribute__((format(printf, a, b)))
#endif
#else
#define PF_PRINTF(a, b)
#endif

/* ---- lifecycle -------------------------------------------------------- */
bool pf_pal_init(void);
void pf_pal_cleanup(void);

/* ---- atomics ---------------------------------------------------------- */
typedef struct pf_atomic {
    volatile int64_t v;
} pf_atomic;
int64_t pf_atomic_add(pf_atomic *a, int64_t delta); /* returns the new value */
int64_t pf_atomic_get(pf_atomic *a);
void pf_atomic_set(pf_atomic *a, int64_t value);

/* ---- threads ---------------------------------------------------------- */
typedef void (*pf_thread_fn)(void *arg);
bool pf_thread_start(pf_thread *t, pf_thread_fn fn, void *arg);
void pf_thread_join(pf_thread t);
void pf_mutex_init(pf_mutex *m);
void pf_mutex_destroy(pf_mutex *m);
void pf_mutex_lock(pf_mutex *m);
void pf_mutex_unlock(pf_mutex *m);
void pf_cond_init(pf_cond *c);
void pf_cond_destroy(pf_cond *c);
/* timeout_ms < 0 waits forever; returns false on timeout. */
bool pf_cond_wait(pf_cond *c, pf_mutex *m, int timeout_ms);
void pf_cond_signal(pf_cond *c);
void pf_cond_broadcast(pf_cond *c);
void pf_sleep_ms(int ms);

/* ---- time and randomness ---------------------------------------------- */
int64_t pf_now_us(void);  /* monotonic */
int64_t pf_now_ms(void);  /* monotonic */
int64_t pf_unix_ms(void); /* wall clock */
bool pf_random_bytes(void *out, size_t len);

/* ---- sockets ---------------------------------------------------------- */
#define PF_IO_ERROR (-1)
#define PF_IO_TIMEOUT (-2)
#define PF_IO_WOULDBLOCK (-3)

/* err receives one of these so callers can explain failures to the user. */
typedef enum pf_neterr {
    PF_NET_OK = 0,
    PF_NET_IN_USE,
    PF_NET_DENIED,
    PF_NET_BAD_ADDR,
    PF_NET_REFUSED,
    PF_NET_TIMEOUT,
    PF_NET_OTHER
} pf_neterr;

pf_sock pf_sock_listen(const char *ip, uint16_t port, int backlog, pf_neterr *err);
pf_sock pf_sock_accept(pf_sock ls, char *ip, size_t ip_len, uint16_t *port);
pf_sock pf_sock_connect(const char *host, uint16_t port, int timeout_ms, pf_neterr *err);
/* path must start with '/'; always fails on Windows. */
pf_sock pf_sock_connect_unix(const char *path, int timeout_ms, pf_neterr *err);
void pf_sock_close(pf_sock s);
void pf_sock_shutdown_write(pf_sock s);
void pf_sock_shutdown_both(pf_sock s);
uint16_t pf_sock_local_port(pf_sock s);
/* > 0 bytes, 0 peer closed, or a PF_IO_* code. timeout 0 never waits. */
int pf_sock_recv(pf_sock s, void *buf, size_t len, int timeout_ms);
int pf_sock_send(pf_sock s, const void *buf, size_t len, int timeout_ms);
bool pf_sock_wait(pf_sock s, bool for_write, int timeout_ms);
int pf_poll(pf_pollfd *fds, size_t n, int timeout_ms);

typedef struct pf_wakeup {
    pf_sock rd, wr;
} pf_wakeup;
bool pf_wakeup_open(pf_wakeup *w);
void pf_wakeup_signal(pf_wakeup *w);
void pf_wakeup_drain(pf_wakeup *w);
void pf_wakeup_close(pf_wakeup *w);

typedef struct pf_port_owner {
    bool found;
    int64_t pid; /* 0 when it exists but belongs to another user */
    char name[128];
} pf_port_owner;
void pf_find_port_owner(uint16_t port, pf_port_owner *out);
/* Cheap check whether anything accepts connections on a local port. */
bool pf_port_listening(uint16_t port);
/* Parses an IP literal: returns 4 or 16 bytes written, 0 when it is not one. */
int pf_parse_ip(const char *text, uint8_t out[16]);
/* Writes up to max IPv4 LAN addresses; returns how many. */
int pf_lan_addresses(char out[][46], int max);

/* ---- files ------------------------------------------------------------ */
/* UPDATE writes into an existing file without emptying or replacing it. */
typedef enum pf_open_mode { PF_OPEN_READ, PF_OPEN_TRUNC, PF_OPEN_APPEND, PF_OPEN_UPDATE } pf_open_mode;

typedef struct pf_statinfo {
    bool is_dir, is_file;
    int64_t size;
    int64_t mtime; /* seconds */
    int64_t mtime_ns; /* full resolution, for ETags */
} pf_statinfo;

pf_file pf_file_open(const char *path, pf_open_mode mode);
void pf_file_close(pf_file f);
int64_t pf_file_read(pf_file f, void *buf, size_t len);
int64_t pf_file_pread(pf_file f, void *buf, size_t len, int64_t off);
bool pf_file_write(pf_file f, const void *buf, size_t len);
bool pf_file_seek(pf_file f, int64_t off);
bool pf_file_truncate(pf_file f, int64_t size);
bool pf_file_sync(pf_file f);
bool pf_file_stat(pf_file f, pf_statinfo *st);
/* Real path of an already opened file: closes the symlink race that
 * check-then-open would leave. */
bool pf_file_realpath(pf_file f, char *out, size_t len);

bool pf_stat(const char *path, pf_statinfo *st);
bool pf_exists(const char *path);
bool pf_is_dir(const char *path);
bool pf_realpath(const char *path, char *out, size_t len);
bool pf_rename_replace(const char *from, const char *to);
bool pf_remove(const char *path);
bool pf_remove_dir(const char *path);
bool pf_mkdirs(const char *path);
/* Only the current user (and the system) may read or write the file. */
bool pf_restrict_to_owner(const char *path);
/* Return false from the callback to stop early. */
typedef bool (*pf_dir_cb)(void *ctx, const char *name, const pf_statinfo *st);
bool pf_list_dir(const char *path, pf_dir_cb cb, void *ctx);
int64_t pf_disk_free(const char *path);
/* Exclusive, released automatically if the process dies. */
pf_file pf_lock_file(const char *path);
/* Anonymous spool file that disappears when closed. */
pf_file pf_temp_file(const char *dir);

/* ---- processes -------------------------------------------------------- */
typedef struct pf_proc {
    int64_t pid;
#ifdef _WIN32
    HANDLE handle, job;
#else
    bool is_child;
#endif
    bool exited;
    int exit_code; /* POSIX: 128 + signal number when killed by a signal */
} pf_proc;

typedef struct pf_proc_spec {
    const char *const *argv; /* argv[0] is the program's path */
    const char *const *env;  /* extra "KEY=VALUE" entries, may be NULL */
    bool clean_env;          /* start from a minimal environment */
    const char *cwd;
    pf_file in, out, err;    /* PF_BAD_FILE means the null device */
    /* A detached process outlives the core. Everything else is killed by the
     * operating system when the core dies for any reason. */
    bool detached;
} pf_proc_spec;

void pf_proc_spec_init(pf_proc_spec *spec);
bool pf_proc_spawn(const pf_proc_spec *spec, pf_proc *out, char *err, size_t err_len);
bool pf_proc_adopt(int64_t pid, pf_proc *out);
/* True once the process has ended (exit_code is then valid). */
bool pf_proc_has_exited(pf_proc *p);
bool pf_proc_wait(pf_proc *p, int timeout_ms);
/* Asks for a clean exit: SIGTERM, or MariaDB/MySQL's shutdown event on
 * Windows. False when the platform offers no such channel for the process. */
bool pf_proc_request_stop(pf_proc *p);
void pf_proc_kill(pf_proc *p); /* whole process tree */
void pf_proc_close(pf_proc *p);
bool pf_pipe(pf_file *rd, pf_file *wr);
/* Like pf_sock_recv but for a pipe's read end. */
int pf_pipe_read(pf_file f, void *buf, size_t len, int timeout_ms);

typedef struct pf_proc_usage {
    uint64_t rss_bytes;
    uint64_t cpu_ms;
} pf_proc_usage;
bool pf_proc_get_usage(int64_t pid, pf_proc_usage *u);
bool pf_proc_name(int64_t pid, char *out, size_t len);
int64_t pf_self_pid(void);

typedef struct pf_sys_usage {
    uint64_t mem_total, mem_used;
    uint64_t cpu_busy, cpu_total; /* ever-growing ticks; compare two samples */
} pf_sys_usage;
bool pf_sys_get_usage(pf_sys_usage *u);
int pf_cpu_count(void);

/* ---- environment ------------------------------------------------------ */
bool pf_getenv(const char *name, char *out, size_t len);
bool pf_exe_path(char *out, size_t len);
bool pf_default_home(char *out, size_t len);
bool pf_hosts_path(char *out, size_t len);
bool pf_find_program(const char *name, char *out, size_t len);
/* Starts this program again with administrator rights; the system asks the
 * user first. False where there is no such prompt (POSIX). */
bool pf_run_elevated(const char *args);
/* Opens an address in the default browser. */
bool pf_open_url(const char *url);
/* Command line as UTF-8. On POSIX this returns the arguments unchanged. */
char **pf_utf8_args(int *argc, char **argv);

/* ---- shutdown --------------------------------------------------------- */
/* Routes Ctrl+C, SIGTERM, console close, logoff and system shutdown into one
 * flag. The OS is held off until pf_shutdown_complete() so the database can
 * finish flushing. */
#ifdef _WIN32
#define PF_SESSION_WINDOW L"PortForgeSession" /* hears that Windows signs out */
#endif
void pf_shutdown_install(void);
void pf_shutdown_request(void);
bool pf_shutdown_wait(int timeout_ms);
void pf_shutdown_complete(void);

#endif
