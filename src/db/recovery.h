/* Deciding what happened to the database before starting it again.
 *
 * The rule throughout: detect, explain, and only repair what the MariaDB
 * documentation describes as safe - after copying the files involved. Nothing
 * here ever deletes data or forces InnoDB recovery on its own. */
#ifndef PF_RECOVERY_H
#define PF_RECOVERY_H

#include "core/util.h"

typedef enum pf_finding {
    PF_F_CRASH_RECOVERY = 1 << 0,   /* InnoDB replayed its log: normal after a power cut */
    PF_F_INNODB_CORRUPT = 1 << 1,
    PF_F_ARIA_FAILED = 1 << 2,      /* repairable with aria_chk */
    PF_F_TABLES_CRASHED = 1 << 3,
    PF_F_LOCKED = 1 << 4,           /* another server uses the data directory */
    PF_F_DISK_FULL = 1 << 5,
    PF_F_PORT_IN_USE = 1 << 6,
    PF_F_BAD_OPTION = 1 << 7,
    PF_F_READY = 1 << 8,
    PF_F_CLEAN_SHUTDOWN = 1 << 9
} pf_finding;

/* Reads a piece of MariaDB/MySQL error log. */
unsigned pf_recovery_scan(const char *log);
/* One sentence per finding, for people. */
void pf_recovery_explain(unsigned findings, pf_buf *out);

typedef struct pf_stale {
    bool unclean;      /* the last run did not end properly */
    bool pid_file;     /* a pid file was left behind */
    int64_t pid;       /* its content */
    bool alive;        /* and that process is a running database server */
    int removed;       /* stale files deleted */
} pf_stale;

/* Looks at pid, socket and marker files. Files are only removed when their
 * process is certainly gone. */
void pf_recovery_check_stale(const char *pid_file, const char *socket_file, const char *marker, pf_stale *out);

/* Repairs Aria tables the documented way: copies the logs to save_dir, runs
 * aria_chk on every table, then moves the logs away so that new ones are made. */
bool pf_recovery_fix_aria(const char *aria_chk, const char *data_dir, const char *save_dir, pf_buf *report);

#endif
