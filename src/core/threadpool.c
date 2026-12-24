#include "core/threadpool.h"

#include <stdlib.h>

typedef struct job {
    pf_job_fn fn;
    void *arg;
} job;

struct pf_pool {
    pf_mutex lock;
    pf_cond ready;
    job *queue;
    int cap, head, count, busy, workers;
    bool stopping;
    pf_thread *threads;
};

static void worker(void *arg)
{
    pf_pool *p = arg;
    pf_mutex_lock(&p->lock);
    for (;;) {
        while (p->count == 0 && !p->stopping) pf_cond_wait(&p->ready, &p->lock, -1);
        if (p->count == 0) break; /* stopping and drained */
        job j = p->queue[p->head];
        p->head = (p->head + 1) % p->cap;
        p->count--;
        p->busy++;
        pf_mutex_unlock(&p->lock);
        j.fn(j.arg);
        pf_mutex_lock(&p->lock);
        p->busy--;
    }
    pf_mutex_unlock(&p->lock);
}

pf_pool *pf_pool_create(int workers, int queue_size)
{
    if (workers < 1 || queue_size < 1) return NULL;
    pf_pool *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    pf_mutex_init(&p->lock);
    pf_cond_init(&p->ready);
    p->cap = queue_size;
    p->queue = calloc((size_t)queue_size, sizeof *p->queue);
    p->threads = calloc((size_t)workers, sizeof *p->threads);
    if (p->queue && p->threads)
        while (p->workers < workers && pf_thread_start(&p->threads[p->workers], worker, p)) p->workers++;
    if (p->workers < workers) {
        pf_pool_destroy(p);
        return NULL;
    }
    return p;
}

bool pf_pool_submit(pf_pool *p, pf_job_fn fn, void *arg)
{
    pf_mutex_lock(&p->lock);
    bool ok = !p->stopping && p->count < p->cap;
    if (ok) {
        job *j = &p->queue[(p->head + p->count) % p->cap];
        j->fn = fn;
        j->arg = arg;
        p->count++;
        pf_cond_signal(&p->ready);
    }
    pf_mutex_unlock(&p->lock);
    return ok;
}

void pf_pool_destroy(pf_pool *p)
{
    if (!p) return;
    pf_mutex_lock(&p->lock);
    p->stopping = true;
    pf_cond_broadcast(&p->ready);
    pf_mutex_unlock(&p->lock);
    for (int i = 0; i < p->workers; i++) pf_thread_join(p->threads[i]);
    pf_cond_destroy(&p->ready);
    pf_mutex_destroy(&p->lock);
    free(p->threads);
    free(p->queue);
    free(p);
}

int pf_pool_busy(pf_pool *p)
{
    pf_mutex_lock(&p->lock);
    int n = p->busy;
    pf_mutex_unlock(&p->lock);
    return n;
}

int pf_pool_queued(pf_pool *p)
{
    pf_mutex_lock(&p->lock);
    int n = p->count;
    pf_mutex_unlock(&p->lock);
    return n;
}

int pf_pool_size(const pf_pool *p) { return p->workers; }
