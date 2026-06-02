#include "crackle.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <errno.h>

/* ── Utility ────────────────────────────────────────────────── */

uint64_t crackle_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/* ── Task helpers ───────────────────────────────────────────── */

CrackleTask *crackle_task_create(uint64_t id, CrackleTaskFn fn, void *ctx, int priority) {
    CrackleTask *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->id          = id;
    t->state       = CRACKLE_PENDING;
    t->priority    = priority;
    t->fn          = fn;
    t->fn_ctx      = ctx;
    t->enqueued_at_ms = crackle_now_ms();
    return t;
}

void crackle_task_destroy(CrackleTask *t) {
    while (t) {
        CrackleTask *next = t->next;
        free(t);
        t = next;
    }
}

CrackleTask *crackle_task_chain(CrackleTask *first, CrackleTask *second) {
    if (!first) return second;
    CrackleTask *cur = first;
    while (cur->next) cur = cur->next;
    cur->next = second;
    return first;
}

/* ── Queue ──────────────────────────────────────────────────── */
/* Queue operations are NOT thread-safe on their own.
 * Callers must hold the executor mutex when accessing the queue. */

void crackle_queue_init(CrackleQueue *q) {
    memset(q, 0, sizeof(*q));
}

void crackle_queue_destroy(CrackleQueue *q) {
    free(q->items);
}

static void queue_grow(CrackleQueue *q) {
    size_t newcap = q->cap ? q->cap * 2 : 16;
    q->items = realloc(q->items, newcap * sizeof(*q->items));
    q->cap = newcap;
}

void crackle_queue_enqueue(CrackleQueue *q, CrackleTask *t) {
    /* Caller must hold the executor mutex */
    if (q->len == q->cap) queue_grow(q);
    /* insert in sorted order by priority desc, then fifo */
    size_t i = q->len;
    for (size_t j = 0; j < q->len; j++) {
        if (t->priority > q->items[j]->priority) {
            i = j;
            break;
        }
    }
    memmove(&q->items[i + 1], &q->items[i], (q->len - i) * sizeof(*q->items));
    q->items[i] = t;
    q->len++;
}

CrackleTask *crackle_queue_dequeue(CrackleQueue *q) {
    /* Caller must hold the executor mutex */
    if (q->len == 0) return NULL;
    CrackleTask *t = q->items[0];
    memmove(&q->items[0], &q->items[1], (q->len - 1) * sizeof(*q->items));
    q->len--;
    return t;
}

size_t crackle_queue_len(CrackleQueue *q) {
    /* Caller must hold the executor mutex */
    return q->len;
}

/* ── Executor internals ─────────────────────────────────────── */

/* ── Executor internals ─────────────────────────────────────── */

/* Context for running a task fn with timeout in a child thread */
typedef struct {
    CrackleTaskFn fn;
    void         *fn_ctx;
    int           rc;
    bool          done;
    pthread_mutex_t mtx;
    pthread_cond_t  cond;
} TaskRunCtx;

static void *task_run_thread(void *arg) {
    TaskRunCtx *c = arg;
    c->rc = c->fn(c->fn_ctx);
    pthread_mutex_lock(&c->mtx);
    c->done = true;
    pthread_cond_signal(&c->cond);
    pthread_mutex_unlock(&c->mtx);
    return NULL;
}

static void store_result(CrackleExecutor *ex, CrackleResult *r) {
    pthread_mutex_lock(&ex->results_mtx);
    if (ex->results_len == ex->results_cap) {
        size_t nc = ex->results_cap ? ex->results_cap * 2 : 16;
        ex->results = realloc(ex->results, nc * sizeof(*ex->results));
        ex->results_cap = nc;
    }
    ex->results[ex->results_len++] = *r;
    pthread_mutex_unlock(&ex->results_mtx);
}

static void *worker(void *arg) {
    CrackleExecutor *ex = arg;
    for (;;) {
        pthread_mutex_lock(&ex->mtx);
        while (ex->queue.len == 0 && ex->running)
            pthread_cond_wait(&ex->cond, &ex->mtx);
        if (!ex->running && ex->queue.len == 0) {
            pthread_mutex_unlock(&ex->mtx);
            break;
        }
        CrackleTask *t = crackle_queue_dequeue(&ex->queue);
        if (t) {
            ex->inflight++;
        }
        pthread_mutex_unlock(&ex->mtx);
        if (!t) continue;

        /* check cancellation */
        if (t->cancel) {
            t->state = CRACKLE_CANCELLED;
            t->result.present = true;
            snprintf(t->result.error, sizeof(t->result.error), "cancelled");
            store_result(ex, &t->result);
            if (t->next) {
                t->next->priority = t->priority;
                crackle_executor_submit(ex, t->next);
                t->next = NULL;
            }
            free(t);
            pthread_mutex_lock(&ex->mtx);
            ex->inflight--;
            pthread_cond_broadcast(&ex->drain_cond);
            pthread_mutex_unlock(&ex->mtx);
            continue;
        }

        t->state = CRACKLE_RUNNING;

        if (t->timeout_ms > 0) {
            /* Run task in a child thread with real timeout */
            TaskRunCtx rcx = {
                .fn = t->fn,
                .fn_ctx = t->fn_ctx,
                .rc = 0,
                .done = false,
            };
            pthread_mutex_init(&rcx.mtx, NULL);
            pthread_cond_init(&rcx.cond, NULL);

            pthread_t task_thr;
            pthread_create(&task_thr, NULL, task_run_thread, &rcx);

            struct timespec abstime;
            clock_gettime(CLOCK_REALTIME, &abstime);
            abstime.tv_nsec += (t->timeout_ms % 1000) * 1000000;
            abstime.tv_sec  += t->timeout_ms / 1000 + abstime.tv_nsec / 1000000000;
            abstime.tv_nsec %= 1000000000;

            bool timed_out = false;
            pthread_mutex_lock(&rcx.mtx);
            while (!rcx.done) {
                if (pthread_cond_timedwait(&rcx.cond, &rcx.mtx, &abstime) == ETIMEDOUT) {
                    timed_out = true;
                    break;
                }
            }
            pthread_mutex_unlock(&rcx.mtx);

            if (timed_out) {
                pthread_cancel(task_thr);
                pthread_join(task_thr, NULL);
                t->state = CRACKLE_CANCELLED;
                snprintf(t->result.error, sizeof(t->result.error), "timeout");
            } else {
                pthread_join(task_thr, NULL);
                int rc = rcx.rc;
                if (rc != 0) {
                    t->state = CRACKLE_FAILED;
                    snprintf(t->result.error, sizeof(t->result.error), "fn returned %d", rc);
                } else {
                    t->state = CRACKLE_COMPLETED;
                    t->result.present = true;
                    t->result.value = 0;
                }
            }
            pthread_mutex_destroy(&rcx.mtx);
            pthread_cond_destroy(&rcx.cond);
        } else {
            /* No timeout: run directly */
            int rc = t->fn(t->fn_ctx);
            if (t->cancel) {
                t->state = CRACKLE_CANCELLED;
            } else if (rc != 0) {
                t->state = CRACKLE_FAILED;
                snprintf(t->result.error, sizeof(t->result.error), "fn returned %d", rc);
            } else {
                t->state = CRACKLE_COMPLETED;
                t->result.present = true;
                t->result.value = 0;
            }
        }

        store_result(ex, &t->result);

        /* chain next task */
        if (t->next) {
            t->next->priority = t->priority;
            crackle_executor_submit(ex, t->next);
            t->next = NULL;
        }
        free(t);

        pthread_mutex_lock(&ex->mtx);
        ex->inflight--;
        pthread_cond_broadcast(&ex->drain_cond);
        pthread_mutex_unlock(&ex->mtx);
    }
    return NULL;
}

/* ── Executor public ────────────────────────────────────────── */

void crackle_executor_init(CrackleExecutor *ex, size_t concurrency) {
    memset(ex, 0, sizeof(*ex));
    ex->concurrency = concurrency < 1 ? 1 : concurrency;
    ex->running = false;
    ex->phase = CRACKLE_PHASE_WARMUP;
    ex->inflight = 0;
    crackle_queue_init(&ex->queue);
    pthread_mutex_init(&ex->mtx, NULL);
    pthread_cond_init(&ex->cond, NULL);
    pthread_cond_init(&ex->drain_cond, NULL);
    pthread_mutex_init(&ex->results_mtx, NULL);
}

void crackle_executor_destroy(CrackleExecutor *ex) {
    crackle_queue_destroy(&ex->queue);
    free(ex->threads);
    free(ex->results);
    pthread_mutex_destroy(&ex->mtx);
    pthread_cond_destroy(&ex->cond);
    pthread_cond_destroy(&ex->drain_cond);
    pthread_mutex_destroy(&ex->results_mtx);
}

void crackle_executor_start(CrackleExecutor *ex) {
    ex->running = true;
    ex->threads = calloc(ex->concurrency, sizeof(pthread_t));
    for (size_t i = 0; i < ex->concurrency; i++)
        pthread_create(&ex->threads[i], NULL, worker, ex);
}

void crackle_executor_submit(CrackleExecutor *ex, CrackleTask *t) {
    pthread_mutex_lock(&ex->mtx);
    crackle_queue_enqueue(&ex->queue, t);
    pthread_mutex_unlock(&ex->mtx);
    pthread_cond_signal(&ex->cond);
}

void crackle_executor_cancel(CrackleExecutor *ex, uint64_t task_id) {
    pthread_mutex_lock(&ex->mtx);
    for (size_t i = 0; i < ex->queue.len; i++) {
        if (ex->queue.items[i]->id == task_id) {
            ex->queue.items[i]->cancel = true;
            break;
        }
    }
    pthread_mutex_unlock(&ex->mtx);
}

void crackle_executor_set_phase(CrackleExecutor *ex, CracklePhase phase) {
    pthread_mutex_lock(&ex->mtx);
    ex->phase = phase;
    pthread_mutex_unlock(&ex->mtx);
}

CracklePhase crackle_executor_phase(CrackleExecutor *ex) {
    pthread_mutex_lock(&ex->mtx);
    CracklePhase p = ex->phase;
    pthread_mutex_unlock(&ex->mtx);
    return p;
}

void crackle_executor_drain(CrackleExecutor *ex) {
    pthread_mutex_lock(&ex->mtx);
    while (ex->queue.len > 0 || ex->inflight > 0)
        pthread_cond_wait(&ex->drain_cond, &ex->mtx);
    pthread_mutex_unlock(&ex->mtx);
}

size_t crackle_executor_collect(CrackleExecutor *ex, CrackleResult **out) {
    pthread_mutex_lock(&ex->results_mtx);
    size_t n = ex->results_len;
    if (n > 0 && out) {
        *out = malloc(n * sizeof(CrackleResult));
        memcpy(*out, ex->results, n * sizeof(CrackleResult));
    }
    pthread_mutex_unlock(&ex->results_mtx);
    return n;
}

void crackle_executor_shutdown(CrackleExecutor *ex) {
    pthread_mutex_lock(&ex->mtx);
    ex->running = false;
    pthread_mutex_unlock(&ex->mtx);
    pthread_cond_broadcast(&ex->cond);
    for (size_t i = 0; i < ex->concurrency; i++)
        pthread_join(ex->threads[i], NULL);
}

/* ── Aggregation ────────────────────────────────────────────── */

int64_t crackle_aggregate_sum(CrackleResult *r, size_t len) {
    int64_t s = 0;
    for (size_t i = 0; i < len; i++)
        if (r[i].present) s += r[i].value;
    return s;
}

double crackle_aggregate_avg(CrackleResult *r, size_t len) {
    int64_t s = 0;
    size_t n = 0;
    for (size_t i = 0; i < len; i++)
        if (r[i].present) { s += r[i].value; n++; }
    return n ? (double)s / n : 0.0;
}

int64_t crackle_aggregate_max(CrackleResult *r, size_t len) {
    int64_t m = INT64_MIN;
    for (size_t i = 0; i < len; i++)
        if (r[i].present && r[i].value > m) m = r[i].value;
    return m;
}

int64_t crackle_aggregate_min(CrackleResult *r, size_t len) {
    int64_t m = INT64_MAX;
    for (size_t i = 0; i < len; i++)
        if (r[i].present && r[i].value < m) m = r[i].value;
    return m;
}
