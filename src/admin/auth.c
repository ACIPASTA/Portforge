#include "admin/app.h"

#include <stdlib.h>
#include <string.h>

#define MAX_SESSIONS 64
#define IDLE_MS (12LL * 3600 * 1000)
#define MAX_CLIENTS 256
#define FREE_TRIES 5

typedef struct session {
    pf_session_info info;
    int64_t used_ms;
} session;

typedef struct client {
    char ip[46];
    int failures;
    int64_t until_ms, seen_ms;
} client;

struct pf_auth {
    pf_mutex lock;
    session s[MAX_SESSIONS];
    client c[MAX_CLIENTS];
};

pf_auth *pf_auth_create(void)
{
    pf_auth *a = calloc(1, sizeof *a);
    if (a) pf_mutex_init(&a->lock);
    return a;
}

void pf_auth_free(pf_auth *a)
{
    if (!a) return;
    pf_mutex_destroy(&a->lock);
    free(a);
}

bool pf_auth_open(pf_auth *a, pf_session_info *out)
{
    if (!pf_random_hex(out->token, sizeof out->token, 32) || !pf_random_hex(out->csrf, sizeof out->csrf, 32)) return false;
    pf_mutex_lock(&a->lock);
    session *slot = &a->s[0]; /* the one unused for longest makes room */
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (!a->s[i].info.token[0]) {
            slot = &a->s[i];
            break;
        }
        if (a->s[i].used_ms < slot->used_ms) slot = &a->s[i];
    }
    slot->info = *out;
    slot->used_ms = pf_now_ms();
    pf_mutex_unlock(&a->lock);
    return true;
}

bool pf_auth_check(pf_auth *a, const char *token, pf_session_info *out)
{
    bool ok = false;
    int64_t now = pf_now_ms();
    if (strlen(token) != 64) return false;
    pf_mutex_lock(&a->lock);
    for (int i = 0; i < MAX_SESSIONS; i++) {
        session *s = &a->s[i];
        if (!s->info.token[0]) continue;
        if (now - s->used_ms > IDLE_MS) {
            memset(s, 0, sizeof *s);
        } else if (pf_const_eq(s->info.token, token, 64)) {
            s->used_ms = now;
            *out = s->info;
            ok = true;
        }
    }
    pf_mutex_unlock(&a->lock);
    return ok;
}

void pf_auth_close(pf_auth *a, const char *token)
{
    pf_mutex_lock(&a->lock);
    for (int i = 0; i < MAX_SESSIONS; i++)
        if (!token || (strlen(token) == 64 && pf_const_eq(a->s[i].info.token, token, 64))) memset(&a->s[i], 0, sizeof a->s[i]);
    pf_mutex_unlock(&a->lock);
}

static client *client_of(pf_auth *a, const char *ip)
{
    client *oldest = &a->c[0];
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (strcmp(a->c[i].ip, ip) == 0) return &a->c[i];
        if (a->c[i].seen_ms < oldest->seen_ms) oldest = &a->c[i];
    }
    memset(oldest, 0, sizeof *oldest);
    pf_copy(oldest->ip, sizeof oldest->ip, ip);
    return oldest;
}

int pf_auth_wait(pf_auth *a, const char *ip)
{
    pf_mutex_lock(&a->lock);
    int64_t left = client_of(a, ip)->until_ms - pf_now_ms();
    pf_mutex_unlock(&a->lock);
    return left > 0 ? (int)(left / 1000) + 1 : 0;
}

void pf_auth_result(pf_auth *a, const char *ip, bool good)
{
    pf_mutex_lock(&a->lock);
    client *c = client_of(a, ip);
    c->seen_ms = pf_now_ms();
    c->failures = good ? 0 : c->failures + 1;
    c->until_ms = 0;
    if (c->failures >= FREE_TRIES) { /* 2, 4, 8 ... seconds, at most 15 minutes */
        int64_t wait = 2000;
        for (int i = FREE_TRIES; i < c->failures && wait < 900000; i++) wait *= 2;
        c->until_ms = c->seen_ms + (wait > 900000 ? 900000 : wait);
    }
    pf_mutex_unlock(&a->lock);
}
