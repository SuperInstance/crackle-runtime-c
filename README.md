# crackle-runtime-c

A C port of the crackle-runtime async task execution framework. No external dependencies beyond standard C11 and pthreads.

## Features

- **Task spawning** — create tasks with IDs, priorities, and custom functions
- **Task states** — Pending, Running, Completed, Failed, Cancelled
- **Priority queue** — higher-priority tasks execute first
- **Configurable concurrency** — thread-pool executor with N worker threads
- **Phase system** — Warmup → Firing → Cooling → Cold
- **Task composition** — chain tasks: `task_a → task_b → task_c`
- **Timeout & cancellation** — per-task timeout, cancel by ID
- **Result collection** — gather results and aggregate (sum, avg, min, max)

## Build

```bash
make
```

## Test

```bash
make test
```

## Usage

```c
#include "crackle.h"

int my_task(void *ctx) {
    /* do work */
    return 0;  /* 0 = success */
}

int main(void) {
    CrackleExecutor ex;
    crackle_executor_init(&ex, 4);       /* 4 worker threads */
    crackle_executor_start(&ex);

    crackle_executor_submit(&ex,
        crackle_task_create(1, my_task, NULL, 5));

    crackle_executor_drain(&ex);
    crackle_executor_shutdown(&ex);

    CrackleResult *results = NULL;
    size_t n = crackle_executor_collect(&ex, &results);
    printf("Got %zu results, sum=%ld\n", n, crackle_aggregate_sum(results, n));

    free(results);
    crackle_executor_destroy(&ex);
    return 0;
}
```

## License

MIT
