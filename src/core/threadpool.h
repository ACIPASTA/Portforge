/* Fixed set of workers with a bounded queue. A full queue is reported to the
 * caller instead of growing, so overload turns into quick 503s, not memory use. */
#ifndef PF_THREADPOOL_H
#define PF_THREADPOOL_H

#include "pal/pal.h"

typedef struct pf_pool pf_pool;
typedef void (*pf_job_fn)(void *arg);

pf_pool *pf_pool_create(int workers, int queue_size);
bool pf_pool_submit(pf_pool *p, pf_job_fn fn, void *arg);
/* Finishes queued jobs, then stops the workers and frees the pool. */
void pf_pool_destroy(pf_pool *p);
int pf_pool_busy(pf_pool *p);
int pf_pool_queued(pf_pool *p);
int pf_pool_size(const pf_pool *p);

#endif
