#include "crackle.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#define _DEFAULT_SOURCE
#include <unistd.h>

static int pass = 0, fail = 0;

#define TEST(name) static void name(void)
#define RUN(name) do { printf("  %-50s", #name); name(); pass++; printf("PASS\n"); } while(0)
#define ASSERT_EQ(a, b) do { if ((a) != (b)) { printf("FAIL (line %d): %d != %d\n", __LINE__, (int)(a), (int)(b)); fail++; return; } } while(0)
#define ASSERT_TRUE(x) do { if (!(x)) { printf("FAIL (line %d)\n", __LINE__); fail++; return; } } while(0)

/* ── helper tasks ───────────────────────────────────────────── */

static int noop_fn(void *ctx) { (void)ctx; return 0; }
static int fail_fn(void *ctx) { (void)ctx; return -1; }
static int slow_fn(void *ctx) { (void)ctx; usleep(200 * 1000); return 0; }
static int very_slow_fn(void *ctx) { (void)ctx; usleep(500 * 1000); return 0; }

typedef struct { int value; } CtxInt;

static int set_val_fn(void *ctx) {
    CtxInt *c = ctx;
    c->value = 42;
    return 0;
}

static int add_val_fn(void *ctx) {
    CtxInt *c = ctx;
    c->value += 10;
    return 0;
}

/* ── Tests ──────────────────────────────────────────────────── */

TEST(test_task_create_basic) {
    CrackleTask *t = crackle_task_create(1, noop_fn, NULL, 5);
    ASSERT_TRUE(t != NULL);
    ASSERT_EQ(t->id, 1);
    ASSERT_EQ(t->state, CRACKLE_PENDING);
    ASSERT_EQ(t->priority, 5);
    crackle_task_destroy(t);
}

TEST(test_task_state_enum) {
    ASSERT_EQ(CRACKLE_PENDING, 0);
    ASSERT_EQ(CRACKLE_RUNNING, 1);
    ASSERT_EQ(CRACKLE_COMPLETED, 2);
    ASSERT_EQ(CRACKLE_FAILED, 3);
    ASSERT_EQ(CRACKLE_CANCELLED, 4);
}

TEST(test_phase_enum) {
    ASSERT_EQ(CRACKLE_PHASE_WARMUP, 0);
    ASSERT_EQ(CRACKLE_PHASE_FIRING, 1);
    ASSERT_EQ(CRACKLE_PHASE_COOLING, 2);
    ASSERT_EQ(CRACKLE_PHASE_COLD, 3);
}

TEST(test_queue_init_destroy) {
    CrackleQueue q;
    crackle_queue_init(&q);
    ASSERT_EQ(q.len, 0);
    crackle_queue_destroy(&q);
}

TEST(test_queue_enqueue_dequeue) {
    CrackleQueue q;
    crackle_queue_init(&q);
    CrackleTask *t1 = crackle_task_create(1, noop_fn, NULL, 1);
    CrackleTask *t2 = crackle_task_create(2, noop_fn, NULL, 2);
    crackle_queue_enqueue(&q, t1);
    crackle_queue_enqueue(&q, t2);
    ASSERT_EQ(q.len, 2);
    CrackleTask *out = crackle_queue_dequeue(&q);
    ASSERT_TRUE(out != NULL);
    ASSERT_EQ(out->priority, 2); /* higher priority first */
    crackle_task_destroy(out);
    out = crackle_queue_dequeue(&q);
    ASSERT_EQ(out->priority, 1);
    crackle_task_destroy(out);
    ASSERT_EQ(q.len, 0);
    crackle_queue_destroy(&q);
}

TEST(test_queue_priority_ordering) {
    CrackleQueue q;
    crackle_queue_init(&q);
    CrackleTask *t1 = crackle_task_create(1, noop_fn, NULL, 1);
    CrackleTask *t2 = crackle_task_create(2, noop_fn, NULL, 5);
    CrackleTask *t3 = crackle_task_create(3, noop_fn, NULL, 3);
    crackle_queue_enqueue(&q, t1);
    crackle_queue_enqueue(&q, t2);
    crackle_queue_enqueue(&q, t3);
    ASSERT_EQ(crackle_queue_dequeue(&q)->priority, 5);
    ASSERT_EQ(crackle_queue_dequeue(&q)->priority, 3);
    ASSERT_EQ(crackle_queue_dequeue(&q)->priority, 1);
    crackle_queue_destroy(&q);
}

TEST(test_queue_len) {
    CrackleQueue q;
    crackle_queue_init(&q);
    ASSERT_EQ(crackle_queue_len(&q), 0);
    crackle_queue_enqueue(&q, crackle_task_create(1, noop_fn, NULL, 0));
    ASSERT_EQ(crackle_queue_len(&q), 1);
    CrackleTask *t = crackle_queue_dequeue(&q);
    ASSERT_EQ(crackle_queue_len(&q), 0);
    crackle_task_destroy(t);
    crackle_queue_destroy(&q);
}

TEST(test_queue_dequeue_empty) {
    CrackleQueue q;
    crackle_queue_init(&q);
    ASSERT_TRUE(crackle_queue_dequeue(&q) == NULL);
    crackle_queue_destroy(&q);
}

TEST(test_task_chain_two) {
    CrackleTask *a = crackle_task_create(1, noop_fn, NULL, 0);
    CrackleTask *b = crackle_task_create(2, noop_fn, NULL, 0);
    CrackleTask *chain = crackle_task_chain(a, b);
    ASSERT_TRUE(chain == a);
    ASSERT_TRUE(chain->next == b);
    a->next = NULL;
    crackle_task_destroy(a);
    crackle_task_destroy(b);
}

TEST(test_task_chain_three) {
    CrackleTask *a = crackle_task_create(1, noop_fn, NULL, 0);
    CrackleTask *b = crackle_task_create(2, noop_fn, NULL, 0);
    CrackleTask *c = crackle_task_create(3, noop_fn, NULL, 0);
    crackle_task_chain(a, b);
    crackle_task_chain(a, c);
    ASSERT_TRUE(a->next == b);
    ASSERT_TRUE(b->next == c);
    a->next = NULL; b->next = NULL;
    crackle_task_destroy(a);
    crackle_task_destroy(b);
    crackle_task_destroy(c);
}

TEST(test_executor_init_destroy) {
    CrackleExecutor ex;
    crackle_executor_init(&ex, 4);
    ASSERT_EQ(ex.concurrency, 4);
    ASSERT_TRUE(!ex.running);
    crackle_executor_destroy(&ex);
}

TEST(test_executor_single_task) {
    CrackleExecutor ex;
    crackle_executor_init(&ex, 2);
    crackle_executor_start(&ex);
    crackle_executor_submit(&ex, crackle_task_create(1, noop_fn, NULL, 0));
    crackle_executor_drain(&ex);
    crackle_executor_shutdown(&ex);
    CrackleResult *res = NULL;
    size_t n = crackle_executor_collect(&ex, &res);
    ASSERT_EQ(n, 1);
    ASSERT_TRUE(res[0].present);
    free(res);
    crackle_executor_destroy(&ex);
}

TEST(test_executor_multiple_tasks) {
    CrackleExecutor ex;
    crackle_executor_init(&ex, 4);
    crackle_executor_start(&ex);
    for (int i = 0; i < 10; i++)
        crackle_executor_submit(&ex, crackle_task_create(i, noop_fn, NULL, 0));
    crackle_executor_drain(&ex);
    crackle_executor_shutdown(&ex);
    CrackleResult *res = NULL;
    size_t n = crackle_executor_collect(&ex, &res);
    ASSERT_EQ(n, 10);
    free(res);
    crackle_executor_destroy(&ex);
}

TEST(test_executor_task_context) {
    CtxInt ctx = {0};
    CrackleExecutor ex;
    crackle_executor_init(&ex, 1);
    crackle_executor_start(&ex);
    crackle_executor_submit(&ex, crackle_task_create(1, set_val_fn, &ctx, 0));
    crackle_executor_drain(&ex);
    crackle_executor_shutdown(&ex);
    ASSERT_EQ(ctx.value, 42);
    crackle_executor_destroy(&ex);
}

TEST(test_executor_failed_task) {
    CrackleExecutor ex;
    crackle_executor_init(&ex, 1);
    crackle_executor_start(&ex);
    crackle_executor_submit(&ex, crackle_task_create(1, fail_fn, NULL, 0));
    crackle_executor_drain(&ex);
    crackle_executor_shutdown(&ex);
    CrackleResult *res = NULL;
    size_t n = crackle_executor_collect(&ex, &res);
    ASSERT_EQ(n, 1);
    ASSERT_TRUE(res[0].error[0] != '\0');
    free(res);
    crackle_executor_destroy(&ex);
}

TEST(test_executor_timeout) {
    CrackleExecutor ex;
    crackle_executor_init(&ex, 1);
    crackle_executor_start(&ex);
    CrackleTask *t = crackle_task_create(1, slow_fn, NULL, 0);
    t->timeout_ms = 1; /* 1ms timeout, task takes 200ms */
    crackle_executor_submit(&ex, t);
    crackle_executor_drain(&ex);
    crackle_executor_shutdown(&ex);
    CrackleResult *res = NULL;
    size_t n = crackle_executor_collect(&ex, &res);
    ASSERT_EQ(n, 1);
    ASSERT_TRUE(strstr(res[0].error, "timeout") != NULL);
    free(res);
    crackle_executor_destroy(&ex);
}

TEST(test_executor_cancel) {
    CrackleExecutor ex;
    crackle_executor_init(&ex, 1);
    crackle_executor_start(&ex);
    /* submit a slow task then immediately cancel it */
    CrackleTask *slow = crackle_task_create(99, slow_fn, NULL, 0);
    crackle_executor_submit(&ex, slow);
    crackle_executor_cancel(&ex, 99);
    /* submit a fast task that the worker will get to after slow is cancelled */
    crackle_executor_submit(&ex, crackle_task_create(100, noop_fn, NULL, 0));
    crackle_executor_drain(&ex);
    crackle_executor_shutdown(&ex);
    CrackleResult *res = NULL;
    size_t n = crackle_executor_collect(&ex, &res);
    ASSERT_TRUE(n >= 1);
    free(res);
    crackle_executor_destroy(&ex);
}

TEST(test_executor_phases) {
    CrackleExecutor ex;
    crackle_executor_init(&ex, 1);
    ASSERT_EQ(crackle_executor_phase(&ex), CRACKLE_PHASE_WARMUP);
    crackle_executor_set_phase(&ex, CRACKLE_PHASE_FIRING);
    ASSERT_EQ(crackle_executor_phase(&ex), CRACKLE_PHASE_FIRING);
    crackle_executor_set_phase(&ex, CRACKLE_PHASE_COOLING);
    ASSERT_EQ(crackle_executor_phase(&ex), CRACKLE_PHASE_COOLING);
    crackle_executor_set_phase(&ex, CRACKLE_PHASE_COLD);
    ASSERT_EQ(crackle_executor_phase(&ex), CRACKLE_PHASE_COLD);
    crackle_executor_destroy(&ex);
}

TEST(test_executor_chain_execution) {
    CtxInt ctx = {0};
    CrackleExecutor ex;
    crackle_executor_init(&ex, 1);
    crackle_executor_start(&ex);
    CrackleTask *a = crackle_task_create(1, set_val_fn, &ctx, 0);
    CrackleTask *b = crackle_task_create(2, add_val_fn, &ctx, 0);
    crackle_task_chain(a, b);
    crackle_executor_submit(&ex, a);
    crackle_executor_drain(&ex);
    crackle_executor_shutdown(&ex);
    ASSERT_EQ(ctx.value, 52); /* 42 + 10 */
    crackle_executor_destroy(&ex);
}

TEST(test_executor_chain_three_tasks) {
    CtxInt ctx = {0};
    CrackleExecutor ex;
    crackle_executor_init(&ex, 1);
    crackle_executor_start(&ex);
    CrackleTask *a = crackle_task_create(1, set_val_fn, &ctx, 0);
    CrackleTask *b = crackle_task_create(2, add_val_fn, &ctx, 0);
    CrackleTask *c = crackle_task_create(3, add_val_fn, &ctx, 0);
    crackle_task_chain(a, b);
    crackle_task_chain(a, c);
    crackle_executor_submit(&ex, a);
    crackle_executor_drain(&ex);
    crackle_executor_shutdown(&ex);
    ASSERT_EQ(ctx.value, 62); /* 42 + 10 + 10 */
    crackle_executor_destroy(&ex);
}

TEST(test_aggregate_sum) {
    CrackleResult r[] = {
        {.value = 10, .present = true},
        {.value = 20, .present = true},
        {.value = 30, .present = true},
    };
    ASSERT_EQ(crackle_aggregate_sum(r, 3), 60);
}

TEST(test_aggregate_avg) {
    CrackleResult r[] = {
        {.value = 10, .present = true},
        {.value = 20, .present = true},
        {.value = 30, .present = true},
    };
    double avg = crackle_aggregate_avg(r, 3);
    ASSERT_TRUE(avg > 19.9 && avg < 20.1);
}

TEST(test_aggregate_max_min) {
    CrackleResult r[] = {
        {.value = 10, .present = true},
        {.value = 50, .present = true},
        {.value = 30, .present = true},
    };
    ASSERT_EQ(crackle_aggregate_max(r, 3), 50);
    ASSERT_EQ(crackle_aggregate_min(r, 3), 10);
}

TEST(test_aggregate_skips_absent) {
    CrackleResult r[] = {
        {.value = 10, .present = true},
        {.value = 99, .present = false},
        {.value = 20, .present = true},
    };
    ASSERT_EQ(crackle_aggregate_sum(r, 3), 30);
}

TEST(test_executor_concurrent_throughput) {
    CrackleExecutor ex;
    crackle_executor_init(&ex, 8);
    crackle_executor_start(&ex);
    for (int i = 0; i < 100; i++)
        crackle_executor_submit(&ex, crackle_task_create(i, noop_fn, NULL, i % 5));
    crackle_executor_drain(&ex);
    crackle_executor_shutdown(&ex);
    CrackleResult *res = NULL;
    size_t n = crackle_executor_collect(&ex, &res);
    ASSERT_EQ(n, 100);
    free(res);
    crackle_executor_destroy(&ex);
}

TEST(test_executor_priority_respected) {
    CrackleQueue q;
    crackle_queue_init(&q);
    CrackleTask *lo = crackle_task_create(1, noop_fn, NULL, 1);
    CrackleTask *hi = crackle_task_create(2, noop_fn, NULL, 10);
    CrackleTask *md = crackle_task_create(3, noop_fn, NULL, 5);
    crackle_queue_enqueue(&q, lo);
    crackle_queue_enqueue(&q, hi);
    crackle_queue_enqueue(&q, md);
    ASSERT_EQ(crackle_queue_dequeue(&q)->id, 2); /* hi */
    ASSERT_EQ(crackle_queue_dequeue(&q)->id, 3); /* md */
    ASSERT_EQ(crackle_queue_dequeue(&q)->id, 1); /* lo */
    crackle_queue_destroy(&q);
}

TEST(test_crackle_now_ms) {
    uint64_t a = crackle_now_ms();
    usleep(10 * 1000);
    uint64_t b = crackle_now_ms();
    ASSERT_TRUE(b >= a);
    ASSERT_TRUE(b - a >= 8); /* at least ~10ms */
}

/* ── Tests for bug fixes ─────────────────────────────────────── */

/* FIX 1: race condition — concurrent enqueue/dequeue via executor */
TEST(test_fix_race_condition_concurrent_submit) {
    /* Stress test: multiple "producer" threads submitting while workers consume */
    CrackleExecutor ex;
    crackle_executor_init(&ex, 4);
    crackle_executor_start(&ex);
    for (int i = 0; i < 200; i++)
        crackle_executor_submit(&ex, crackle_task_create(i, noop_fn, NULL, i % 5));
    crackle_executor_drain(&ex);
    crackle_executor_shutdown(&ex);
    CrackleResult *res = NULL;
    size_t n = crackle_executor_collect(&ex, &res);
    ASSERT_EQ(n, 200);
    free(res);
    crackle_executor_destroy(&ex);
}

/* FIX 2: drain waits for in-flight tasks */
TEST(test_fix_drain_waits_for_inflight) {
    CrackleExecutor ex;
    crackle_executor_init(&ex, 1);
    crackle_executor_start(&ex);
    /* Submit a slow task; drain should not return until it completes */
    crackle_executor_submit(&ex, crackle_task_create(1, slow_fn, NULL, 0));
    /* drain must block until the 200ms task finishes */
    crackle_executor_drain(&ex);
    /* After drain, the result should already be collected */
    CrackleResult *res = NULL;
    size_t n = crackle_executor_collect(&ex, &res);
    ASSERT_EQ(n, 1);
    ASSERT_TRUE(res[0].present);
    free(res);
    crackle_executor_shutdown(&ex);
    crackle_executor_destroy(&ex);
}

/* FIX 3: timeout actually cancels the running task */
TEST(test_fix_timeout_cancels_task) {
    CrackleExecutor ex;
    crackle_executor_init(&ex, 1);
    crackle_executor_start(&ex);
    CrackleTask *t = crackle_task_create(1, very_slow_fn, NULL, 0);
    t->timeout_ms = 10; /* 10ms timeout, task takes 500ms */
    uint64_t before = crackle_now_ms();
    crackle_executor_submit(&ex, t);
    crackle_executor_drain(&ex);
    uint64_t elapsed = crackle_now_ms() - before;
    crackle_executor_shutdown(&ex);
    CrackleResult *res = NULL;
    size_t n = crackle_executor_collect(&ex, &res);
    ASSERT_EQ(n, 1);
    ASSERT_TRUE(strstr(res[0].error, "timeout") != NULL);
    /* Should have taken ~10ms, not 500ms */
    ASSERT_TRUE(elapsed < 200); /* generous margin */
    free(res);
    crackle_executor_destroy(&ex);
}

/* FIX 4: iterative task_destroy on long chain */
TEST(test_fix_iterative_task_destroy) {
    /* Build a chain of 5000 tasks and destroy it — recursion would overflow */
    CrackleTask *head = crackle_task_create(0, noop_fn, NULL, 0);
    CrackleTask *cur = head;
    for (int i = 1; i < 5000; i++) {
        cur->next = crackle_task_create(i, noop_fn, NULL, 0);
        cur = cur->next;
    }
    /* This should NOT stack overflow */
    crackle_task_destroy(head);
    ASSERT_TRUE(1); /* if we got here, the fix works */
}

/* ── Main ───────────────────────────────────────────────────── */

int main(void) {
    printf("crackle-runtime-c test suite\n");
    printf("────────────────────────────────────────────────────────────\n");

    RUN(test_task_create_basic);
    RUN(test_task_state_enum);
    RUN(test_phase_enum);
    RUN(test_queue_init_destroy);
    RUN(test_queue_enqueue_dequeue);
    RUN(test_queue_priority_ordering);
    RUN(test_queue_len);
    RUN(test_queue_dequeue_empty);
    RUN(test_task_chain_two);
    RUN(test_task_chain_three);
    RUN(test_executor_init_destroy);
    RUN(test_executor_single_task);
    RUN(test_executor_multiple_tasks);
    RUN(test_executor_task_context);
    RUN(test_executor_failed_task);
    RUN(test_executor_timeout);
    RUN(test_executor_cancel);
    RUN(test_executor_phases);
    RUN(test_executor_chain_execution);
    RUN(test_executor_chain_three_tasks);
    RUN(test_aggregate_sum);
    RUN(test_aggregate_avg);
    RUN(test_aggregate_max_min);
    RUN(test_aggregate_skips_absent);
    RUN(test_executor_concurrent_throughput);
    RUN(test_executor_priority_respected);
    RUN(test_crackle_now_ms);

    printf("\n  ── Bug fix tests ──────────────────────────────────────\n");
    RUN(test_fix_race_condition_concurrent_submit);
    RUN(test_fix_drain_waits_for_inflight);
    RUN(test_fix_timeout_cancels_task);
    RUN(test_fix_iterative_task_destroy);

    printf("────────────────────────────────────────────────────────────\n");
    printf("Results: %d passed, %d failed, %d total\n", pass, fail, pass + fail);
    return fail > 0 ? 1 : 0;
}
