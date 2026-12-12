#include "workpool.h"
#include "gc.h"
#include "vm.h"
#include "eval.h"
#include "builtins.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <stdatomic.h>
#ifdef __APPLE__
#  include <sys/sysctl.h>
#else
#  include <unistd.h>
#endif

/* ── hardware concurrency ──────────────────────────────────────────────── */

int pool_hw_concurrency(void) {
#ifdef __APPLE__
    int n = 4; size_t sz = sizeof(n);
    sysctlbyname("hw.logicalcpu", &n, &sz, NULL, 0);
    return n;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return (n > 0) ? (int)n : 4;
#endif
}

/* ── Chase-Lev deque ────────────────────────────────────────────────────── */

static void deque_init(WSDeque *d) {
    d->buf = gc_alloc_raw_pinned(DEQUE_CAP * sizeof(WorkItem *));
    atomic_init(&d->bottom, 0);
    atomic_init(&d->top,    0);
    pthread_mutex_init(&d->owner_mutex, NULL);
}

/* Pushed by the dispatching thread (pool_submit's caller), popped by the
 * deque's own worker thread -- two different threads, so both must
 * serialize on owner_mutex (see WSDeque's comment in workpool.h). */
static bool deque_push(WSDeque *d, WorkItem *item) {
    pthread_mutex_lock(&d->owner_mutex);
    int64_t b = atomic_load_explicit(&d->bottom, memory_order_relaxed);
    int64_t t = atomic_load_explicit(&d->top,    memory_order_acquire);
    if ((b - t) >= DEQUE_CAP - 1) {               /* full — caller falls back */
        pthread_mutex_unlock(&d->owner_mutex);
        return false;
    }
    d->buf[b & (DEQUE_CAP - 1)] = item;
    atomic_thread_fence(memory_order_release);
    atomic_store_explicit(&d->bottom, b + 1, memory_order_relaxed);
    pthread_mutex_unlock(&d->owner_mutex);
    return true;
}

/* Owner pops from bottom (LIFO — favours cache-warm work). */
static WorkItem *deque_pop(WSDeque *d) {
    pthread_mutex_lock(&d->owner_mutex);
    int64_t b = atomic_load_explicit(&d->bottom, memory_order_relaxed) - 1;
    atomic_store_explicit(&d->bottom, b, memory_order_relaxed);
    atomic_thread_fence(memory_order_seq_cst);
    int64_t t = atomic_load_explicit(&d->top, memory_order_relaxed);

    if (b < t) {
        atomic_store_explicit(&d->bottom, t, memory_order_relaxed);
        pthread_mutex_unlock(&d->owner_mutex);
        return NULL;
    }
    WorkItem *item = d->buf[b & (DEQUE_CAP - 1)];
    if (b > t) {
        pthread_mutex_unlock(&d->owner_mutex);
        return item;   /* more than one item — no race with thieves */
    }

    /* Exactly one item left: race with a potential thief. */
    int64_t expected = t;
    bool won = atomic_compare_exchange_strong_explicit(
                   &d->top, &expected, t + 1,
                   memory_order_seq_cst, memory_order_relaxed);
    atomic_store_explicit(&d->bottom, t + 1, memory_order_relaxed);
    pthread_mutex_unlock(&d->owner_mutex);
    return won ? item : NULL;
}

/* Thief steals from top (FIFO — steals the oldest, least-cache-warm work).
 * Also serialized on owner_mutex: with push/pop now running on two
 * different threads (see WSDeque's comment), bottom is no longer written
 * by a single owner thread the way classic Chase-Lev assumes, so a bare
 * fence + acquire-load of bottom is no longer a reliable enough
 * synchronization edge for the buf[] read below (TSan-confirmed race
 * against a concurrent deque_push). Locking here costs a little of
 * steal's usual lock-freedom, but steal only runs on an otherwise-idle
 * worker scanning for work, not on any per-item hot path. */
static WorkItem *deque_steal(WSDeque *d) {
    pthread_mutex_lock(&d->owner_mutex);
    int64_t t = atomic_load_explicit(&d->top,    memory_order_acquire);
    int64_t b = atomic_load_explicit(&d->bottom, memory_order_acquire);
    if (t >= b) {
        pthread_mutex_unlock(&d->owner_mutex);
        return NULL;
    }

    WorkItem *item = d->buf[t & (DEQUE_CAP - 1)];
    int64_t expected = t;
    if (!atomic_compare_exchange_strong_explicit(
            &d->top, &expected, t + 1,
            memory_order_seq_cst, memory_order_relaxed)) {
        pthread_mutex_unlock(&d->owner_mutex);
        return NULL;   /* another thief won the race */
    }
    pthread_mutex_unlock(&d->owner_mutex);
    return item;
}

/* ── pool ────────────────────────────────────────────────────────────────── */

static WorkPool *global_pool = NULL;

CURRY_THREAD_LOCAL bool pool_is_worker = false;

static void execute_item(WorkItem *item) {
    ExnHandler h;
    h.saved_jit_depth = jit_depth_save();
    /* A raise inside the work item longjmps here from wherever it was in
     * the worker's VM; rewind the VM (and close captured variables) the
     * way SCM_PROTECT does, or every error leaves the worker's stack
     * deeper until parallel map fails for good (#292 review). */
    int   saved_fc; void *saved_sp, *saved_uv;
    vm_exn_state_save(&saved_fc, &saved_sp, &saved_uv);
    h.handler_proc = V_FALSE; CTL_LINK_HANDLER(h);

    /* Run under the submitting thread's parameterize bindings (#504), and put
     * this worker's own back afterwards, on an error too. A C task runs no
     * Scheme code. */
    val_t saved_params = vm->param_bindings;
    if (item->kind != WORK_TASK) vm->param_bindings = item->params;

    if (setjmp(h.jmp) == 0) {
        switch (item->kind) {
        case WORK_MAP:
            for (int i = item->start; i < item->end; i++) {
                item->results[i] = apply(item->fn,
                                         scm_cons(item->elems[i], V_NIL));
            }
            break;
        case WORK_FOREACH:
            for (int i = item->start; i < item->end; i++) {
                apply(item->fn, scm_cons(item->elems[i], V_NIL));
            }
            break;
        case WORK_TASK:
            item->task(item->task_arg);
            break;
        case WORK_REDUCE: {
            val_t acc = item->elems[item->start];
            for (int i = item->start + 1; i < item->end; i++) {
                acc = apply(item->fn,
                            scm_cons(acc, scm_cons(item->elems[i], V_NIL)));
            }
            item->result = acc;
            break;
        }
        }
        CTL_UNLINK_HANDLER(h);
    } else {
        CTL_UNLINK_HANDLER(h);
        jit_depth_restore(h.saved_jit_depth);
        vm_exn_state_restore(saved_fc, saved_sp, saved_uv);
        item->error = true;
        item->exn   = h.exn;
    }
    vm->param_bindings = saved_params;


    /* Signal one completion to the dispatcher (a task signals for itself). */
    if (item->kind == WORK_TASK) return;
    pthread_mutex_lock(item->done_mutex);
    atomic_fetch_add(item->n_done, 1);
    pthread_cond_signal(item->done_cond);
    pthread_mutex_unlock(item->done_mutex);
}

#define STEAL_ATTEMPTS 3

static WorkItem *try_steal(int my_id) {
    int n = global_pool->n_workers;
    for (int a = 0; a < STEAL_ATTEMPTS; a++) {
        /* Rotate starting victim each attempt to spread load. */
        int start = (my_id + 1 + a * 7) % n;
        for (int i = 0; i < n - 1; i++) {
            int victim = (start + i) % n;
            if (victim == my_id) continue;
            WorkItem *item = deque_steal(&global_pool->deques[victim]);
            if (item) return item;
        }
    }
    return NULL;
}

static void *worker_loop(void *arg) {
    int id = (int)(intptr_t)arg;
    pool_is_worker = true;
    gc_register_thread();
    vm_init();

    while (!atomic_load_explicit(&global_pool->shutdown, memory_order_relaxed)) {
        WorkItem *item = deque_pop(&global_pool->deques[id]);
        if (!item) item = try_steal(id);

        if (item) {
            execute_item(item);
            continue;
        }

        /* Nothing to do — park until work arrives.
         * Re-check under the lock to close the window between "found nothing"
         * and "parked" in which the dispatcher might broadcast and be missed. */
        pthread_mutex_lock(&global_pool->park_mutex);
        item = deque_pop(&global_pool->deques[id]);
        if (!item) item = try_steal(id);
        if (item) {
            pthread_mutex_unlock(&global_pool->park_mutex);
            execute_item(item);
        } else {
            atomic_fetch_add(&global_pool->n_parked, 1);
            /* Can block indefinitely with no work arriving: gc-park so a
             * collector does not wait on this thread (see gc.h on
             * gc_thread_park/unpark; distinct from this function's own
             * "parked" terminology for idle workers). */
            gc_thread_park();
            pthread_cond_wait(&global_pool->park_cond, &global_pool->park_mutex);
            gc_thread_unpark();
            atomic_fetch_sub(&global_pool->n_parked, 1);
            pthread_mutex_unlock(&global_pool->park_mutex);
        }
    }
    /* Symmetric with gc_register_thread() above. */
    gc_unregister_thread();
    vm_free();
    return NULL;
}

void pool_init(void) {
    if (global_pool) return;

    int n = pool_hw_concurrency();
    /* WorkPool lives for the process lifetime; the global `global_pool`
     * keeps it (and the deques and work items it points to) reachable. */
    global_pool = gc_alloc_raw_pinned(sizeof(WorkPool));
    global_pool->n_workers = n;
    global_pool->threads   = gc_alloc_raw_pinned(n * sizeof(pthread_t));
    global_pool->deques    = gc_alloc_raw_pinned(n * sizeof(WSDeque));
    atomic_init(&global_pool->shutdown, false);
    atomic_init(&global_pool->n_parked, 0);
    pthread_mutex_init(&global_pool->park_mutex, NULL);
    pthread_cond_init(&global_pool->park_cond,   NULL);

    /* Every worker's steal loop scans ALL deques (see deque_steal calls in
     * worker_loop), not just its own — so initializing deque i and then
     * immediately starting thread i in the same iteration (as this used
     * to do) let thread i (or any earlier-started thread) race a steal
     * attempt against deque_init() for a not-yet-reached index j > i.
     * TSan-confirmed; currently benign only because the backing memory
     * happens to come back zeroed. Initialize every deque first, only
     * then start any thread, so no worker can observe a partially
     * constructed WSDeque. */
    for (int i = 0; i < n; i++)
        deque_init(&global_pool->deques[i]);
    /* Explicit 8MB stack, matching actors.c's own convention -- a worker
     * runs arbitrary user map/reduce/for-each/par callbacks, which can
     * include ordinary non-tail recursion through the tree-walker
     * (eval()'s own stack-depth guard sizes its safe threshold from each
     * thread's real stack, but a worker spawned with the platform
     * default (NULL attr; 512KB on macOS) still only has room for a very
     * shallow call depth before that guard has to fire -- independent
     * security review found this crashed the process outright before
     * eval()'s guard existed, and even now leaves worker threads far
     * more constrained than every other thread in the process for no
     * reason other than never having requested more). */
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 8 * 1024 * 1024);
    for (int i = 0; i < n; i++)
        pthread_create(&global_pool->threads[i], &attr,
                       worker_loop, (void *)(intptr_t)i);
    pthread_attr_destroy(&attr);
}

/* ── dispatch ────────────────────────────────────────────────────────────── */

static void wake_workers(void) {
    /* The lock must be held while checking n_parked to close the race where a
     * worker increments n_parked and then calls cond_wait between our load and
     * the broadcast. */
    pthread_mutex_lock(&global_pool->park_mutex);
    if (atomic_load_explicit(&global_pool->n_parked, memory_order_relaxed) > 0)
        pthread_cond_broadcast(&global_pool->park_cond);
    pthread_mutex_unlock(&global_pool->park_mutex);
}

bool pool_submit_task(void (*task)(void *), void *arg) {
    if (!global_pool) return false;
    static atomic_uint next_deque = 0;
    int nw = global_pool->n_workers;
    /* Reachable through the deque's buf[] (GC memory, via global_pool). */
    WorkItem *item = gc_alloc_raw_pinned(sizeof(WorkItem));
    *item = (WorkItem){ .kind = WORK_TASK, .result = V_VOID, .exn = V_FALSE,
                        .task = task, .task_arg = arg,
                        .params = V_NIL };
    unsigned first = atomic_fetch_add(&next_deque, 1);
    for (int i = 0; i < nw; i++) {
        if (deque_push(&global_pool->deques[(first + (unsigned)i) % (unsigned)nw], item)) {
            wake_workers();
            return true;
        }
    }
    return false;
}

#define OVERSUBSCRIPTION 4

WorkItem **pool_submit(WorkKind kind, val_t fn,
                       val_t *elems, val_t *results, int n,
                       int *nchunks_out,
                       atomic_int *n_done,
                       pthread_mutex_t *done_mutex,
                       pthread_cond_t  *done_cond) {
    int nw      = global_pool->n_workers;
    int nchunks = n < nw ? n : (n < nw * OVERSUBSCRIPTION
                                    ? n : nw * OVERSUBSCRIPTION);
    *nchunks_out = nchunks;

    WorkItem **items = gc_alloc_raw_pinned(nchunks * sizeof(WorkItem *));

    /* One copy for every chunk of this call. */
    val_t params = vm_param_snapshot();

    int pos = 0;
    for (int c = 0; c < nchunks; c++) {
        int sz = (n - pos) / (nchunks - c);
        /* Reachable through the deque's buf[] (GC memory, via global_pool). */
        WorkItem *item = gc_alloc_raw_pinned(sizeof(WorkItem));
        *item = (WorkItem){
            .kind       = kind,
            .fn         = fn,
            .elems      = elems,
            .results    = results,
            .result     = V_VOID,
            .start      = pos,
            .end        = pos + sz,
            .error      = false,
            .exn        = V_FALSE,
            .n_done     = n_done,
            .done_mutex = done_mutex,
            .done_cond  = done_cond,
            .params     = params,
        };
        items[c] = item;

        /* Distribute across worker deques round-robin.
         * If a deque is unexpectedly full, execute inline (safety valve). */
        if (!deque_push(&global_pool->deques[c % nw], item)) {
            execute_item(item);
        }
        pos += sz;
    }

    /* Wake any parked workers. */
    wake_workers();

    return items;
}
