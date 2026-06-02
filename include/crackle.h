#ifndef CRACKLE_H
#define CRACKLE_H

#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>

/* ── Task State ─────────────────────────────────────────────── */

typedef enum {
    CRACKLE_PENDING   = 0,
    CRACKLE_RUNNING   = 1,
    CRACKLE_COMPLETED = 2,
    CRACKLE_FAILED    = 3,
    CRACKLE_CANCELLED = 4,
} CrackleTaskState;

/* ── Phase ──────────────────────────────────────────────────── */

typedef enum {
    CRACKLE_PHASE_WARMUP = 0,
    CRACKLE_PHASE_FIRING = 1,
    CRACKLE_PHASE_COOLING = 2,
    CRACKLE_PHASE_COLD   = 3,
} CracklePhase;

/* ── Result ─────────────────────────────────────────────────── */

typedef struct {
    int64_t value;
    bool    present;
    char    error[256];
} CrackleResult;

/* ── Task ───────────────────────────────────────────────────── */

typedef struct CrackleTask CrackleTask;
typedef int (*CrackleTaskFn)(void *ctx);

struct CrackleTask {
    uint64_t          id;
    CrackleTaskState  state;
    int               priority;        /* higher = sooner */
    CrackleTaskFn     fn;
    void             *fn_ctx;
    CrackleResult     result;
    uint64_t          timeout_ms;      /* 0 = no timeout */
    bool              cancel;
    CrackleTask      *next;            /* chain: next task to run on completion */
    int64_t           enqueued_at_ms;  /* timestamp for priority ordering */
};

/* ── Task Queue (priority queue) ────────────────────────────── */

typedef struct {
    CrackleTask      **items;
    size_t             cap;
    size_t             len;
} CrackleQueue;

void     crackle_queue_init(CrackleQueue *q);
void     crackle_queue_destroy(CrackleQueue *q);
void     crackle_queue_enqueue(CrackleQueue *q, CrackleTask *t);
CrackleTask *crackle_queue_dequeue(CrackleQueue *q);
size_t   crackle_queue_len(CrackleQueue *q);

/* ── Task helpers ───────────────────────────────────────────── */

CrackleTask *crackle_task_create(uint64_t id, CrackleTaskFn fn, void *ctx, int priority);
void         crackle_task_destroy(CrackleTask *t);
CrackleTask *crackle_task_chain(CrackleTask *first, CrackleTask *second);

/* ── Executor ───────────────────────────────────────────────── */

typedef struct {
    CrackleQueue     queue;
    pthread_t       *threads;
    size_t           concurrency;
    volatile bool    running;
    size_t           inflight;        /* tasks currently being executed */
    pthread_mutex_t  mtx;
    pthread_cond_t   cond;
    pthread_cond_t   drain_cond;      /* signalled when inflight drops to 0 and queue empty */
    CracklePhase     phase;

    /* result collection */
    CrackleResult   *results;
    size_t           results_cap;
    size_t           results_len;
    pthread_mutex_t  results_mtx;
} CrackleExecutor;

void     crackle_executor_init(CrackleExecutor *ex, size_t concurrency);
void     crackle_executor_destroy(CrackleExecutor *ex);
void     crackle_executor_start(CrackleExecutor *ex);
void     crackle_executor_submit(CrackleExecutor *ex, CrackleTask *t);
void     crackle_executor_cancel(CrackleExecutor *ex, uint64_t task_id);
void     crackle_executor_set_phase(CrackleExecutor *ex, CracklePhase phase);
CracklePhase crackle_executor_phase(CrackleExecutor *ex);
void     crackle_executor_drain(CrackleExecutor *ex);
size_t   crackle_executor_collect(CrackleExecutor *ex, CrackleResult **out);
void     crackle_executor_shutdown(CrackleExecutor *ex);

/* ── Aggregation ────────────────────────────────────────────── */

int64_t  crackle_aggregate_sum(CrackleResult *results, size_t len);
double   crackle_aggregate_avg(CrackleResult *results, size_t len);
int64_t  crackle_aggregate_max(CrackleResult *results, size_t len);
int64_t  crackle_aggregate_min(CrackleResult *results, size_t len);

/* ── Utility ────────────────────────────────────────────────── */

uint64_t crackle_now_ms(void);

#endif /* CRACKLE_H */
