/* Synchronisation primitives module for Curry Scheme.
 * Provides mutex, condition variable, semaphore, read-write lock, once and
 * barrier bindings over pthreads.
 * Uses public curry.h API only.
 *
 * Handles are tagged pairs: ("mutex" . bv), ("condvar" . bv), ("semaphore" . bv),
 * ("rwlock" . bv), ("once" . bv), ("barrier" . bv)
 * where bv is a bytevector holding the malloc'd C struct pointer.
 * Call (mutex-destroy! mx), (condvar-destroy! cv), (semaphore-destroy! sem),
 * (rwlock-destroy! rw), (once-destroy! o), (barrier-destroy! b)
 * before releasing handles to avoid resource leaks.
 *
 * Intentionally does NOT expose pthread_create — use Curry's actor model
 * (spawn / send! / receive) as the preferred concurrency primitive.
 */

#include <curry.h>
#include <curry_checked_args.h>
#include "eval.h"
#include <pthread.h>
#include <setjmp.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

/* ---- generic pointer packing ---- */
static curry_val pack_ptr(void *ptr) {
    curry_val bv = curry_make_bytevector(sizeof(void *), 0);
    for (size_t i = 0; i < sizeof(void *); i++)
        curry_bytevector_set(bv, (uint32_t)i, ((uint8_t *)&ptr)[i]);
    return bv;
}
static void *unpack_ptr(curry_val bv) {
    void *ptr = NULL;
    for (size_t i = 0; i < sizeof(void *); i++)
        ((uint8_t *)&ptr)[i] = curry_bytevector_ref(bv, (uint32_t)i);
    return ptr;
}

/* ---- live handles (#828) ----
 * A handle is a pair (tag . 8 bytes holding the C pointer), and a program can
 * build one with any 8 bytes, or keep one after the object was destroyed. So
 * the tag and the length are not enough: every pointer made by a make-*
 * procedure is recorded here with its kind, and a handle is accepted only if
 * its pointer is recorded with the tag it carries. A destroy removes the entry
 * before it frees, so a second destroy or a use after it raises. The check does
 * not make a use that races a destroy on another thread safe: as with pthreads,
 * the caller must not destroy an object another thread may still be using. */
typedef struct HandleEntry { void *p; const char *kind; struct HandleEntry *next; } HandleEntry;
#define HANDLE_BUCKETS 512
static HandleEntry *handle_tab[HANDLE_BUCKETS];
static pthread_mutex_t handle_lock = PTHREAD_MUTEX_INITIALIZER;
static size_t handle_hash(void *p) { return ((uintptr_t)p >> 4) % HANDLE_BUCKETS; }

static void handle_register(void *p, const char *kind) {
    HandleEntry *e = malloc(sizeof *e);
    if (!e) curry_error("%s: out of memory", kind);
    e->p = p; e->kind = kind;
    pthread_mutex_lock(&handle_lock);
    size_t h = handle_hash(p);
    e->next = handle_tab[h]; handle_tab[h] = e;
    pthread_mutex_unlock(&handle_lock);
}
static bool handle_live(void *p, const char *kind) {
    bool found = false;
    pthread_mutex_lock(&handle_lock);
    for (HandleEntry *e = handle_tab[handle_hash(p)]; e; e = e->next)
        if (e->p == p) { found = strcmp(e->kind, kind) == 0; break; }
    pthread_mutex_unlock(&handle_lock);
    return found;
}
/* True when this call removed the entry: of two threads destroying the same
 * object at once, only one gets true and may free it. A destroy that cannot go
 * on (the object is in use) puts the entry back with handle_register. */
static bool handle_unregister(void *p) {
    bool removed = false;
    pthread_mutex_lock(&handle_lock);
    for (HandleEntry **pp = &handle_tab[handle_hash(p)]; *pp; pp = &(*pp)->next)
        if ((*pp)->p == p) { HandleEntry *e = *pp; *pp = e->next; free(e); removed = true; break; }
    pthread_mutex_unlock(&handle_lock);
    return removed;
}
/* The destroys take the entry first: a second destroy, or a use that starts
 * after it, then fails the lookup. They give it back if the object is busy. */
static void handle_take(void *p, const char *kind, const char *ctx) {
    if (!handle_unregister(p)) curry_error("%s: not a live %s (destroyed, or not made by make-%s)", ctx, kind, kind);
}
static void handle_busy(void *p, const char *kind, const char *ctx, const char *why) {
    handle_register(p, kind);
    curry_error("%s: %s", ctx, why);
}

/* The predicates (mutex?, condvar?, ...) ask the same question without raising. */
static int is_live_handle(curry_val v, const char *tag);

/* ---- tag check helper ---- */
static int has_tag(curry_val v, const char *tag) {
    return curry_is_pair(v) &&
           curry_is_symbol(curry_car(v)) &&
           strcmp(curry_symbol(curry_car(v)), tag) == 0;
}

static int is_live_handle(curry_val v, const char *tag) {
    if (!has_tag(v, tag)) return 0;
    curry_val bv = curry_cdr(v);
    if (!curry_is_bytevector(bv) || curry_bytevector_length(bv) != sizeof(void *)) return 0;
    return handle_live(unpack_ptr(bv), tag);
}

/* Issue #165: has_tag checked the car, but every get_mutex/get_cond/
 * get_sem below passed curry_cdr(v) straight to unpack_ptr() with no
 * curry_is_bytevector/length check -- a forged handle like
 * (cons 'mutex 42) has the right tag but a non-bytevector cdr, and
 * curry_bytevector_ref's own unchecked as_bytes() cast then dereferences
 * the fixnum's raw bit pattern as a pointer. Confirmed reproducible
 * SIGSEGV via (mutex-lock! (cons 'mutex 42)). */
static void *checked_unpack_ptr(curry_val v, const char *tag, const char *ctx) {
    if (!has_tag(v, tag)) curry_error("%s: expected %s", ctx, tag);
    curry_val bv = curry_cdr(v);
    if (!curry_is_bytevector(bv) || curry_bytevector_length(bv) != sizeof(void *))
        curry_error("%s: expected %s", ctx, tag);
    void *p = unpack_ptr(bv);
    if (!handle_live(p, tag))
        curry_error("%s: not a live %s (destroyed, or not made by make-%s)", ctx, tag, tag);
    return p;
}

/* ---- Mutex ---- */
static curry_val wrap_mutex(pthread_mutex_t *m) {
    handle_register(m, "mutex");
    return curry_make_pair(curry_make_symbol("mutex"), pack_ptr(m));
}
static pthread_mutex_t *get_mutex(curry_val v, const char *ctx) {
    return (pthread_mutex_t *)checked_unpack_ptr(v, "mutex", ctx);
}

static curry_val fn_mutex_make(int ac, curry_val *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    pthread_mutex_t *m = malloc(sizeof(pthread_mutex_t));
    if (!m) curry_error("make-mutex: out of memory");
    /* An error-checking mutex: unlocking one the thread does not hold, locking
     * one it already holds, and destroying a locked one fail with an error code
     * where a default mutex has undefined behaviour (#828). */
    pthread_mutexattr_t attr;
    if (pthread_mutexattr_init(&attr) != 0) { free(m); curry_error("make-mutex: pthread_mutexattr_init failed"); }
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
    int irc = pthread_mutex_init(m, &attr);
    pthread_mutexattr_destroy(&attr);
    if (irc != 0) {
        free(m); curry_error("make-mutex: pthread_mutex_init failed");
    }
    return wrap_mutex(m);
}
static curry_val fn_mutex_destroy(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    pthread_mutex_t *m = get_mutex(av[0], "mutex-destroy!");
    handle_take(m, "mutex", "mutex-destroy!");
    if (pthread_mutex_destroy(m) == EBUSY) handle_busy(m, "mutex", "mutex-destroy!", "the mutex is locked");
    free(m);
    return curry_void();
}
static curry_val fn_mutex_lock(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    int rc = pthread_mutex_lock(get_mutex(av[0], "mutex-lock!"));
    if (rc == EDEADLK) curry_error("mutex-lock!: this thread already holds the mutex");
    if (rc != 0) curry_error("mutex-lock!: error %d", rc);
    return curry_void();
}
static curry_val fn_mutex_unlock(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    int rc = pthread_mutex_unlock(get_mutex(av[0], "mutex-unlock!"));
    if (rc == EPERM) curry_error("mutex-unlock!: this thread does not hold the mutex");
    if (rc != 0) curry_error("mutex-unlock!: error %d", rc);
    return curry_void();
}
static curry_val fn_mutex_trylock(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    int rc = pthread_mutex_trylock(get_mutex(av[0], "mutex-trylock!"));
    if (rc == 0)     return curry_make_bool(true);
    if (rc == EBUSY) return curry_make_bool(false);
    curry_error("mutex-trylock!: error %d", rc);
}
static curry_val fn_mutex_p(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    return curry_make_bool(is_live_handle(av[0], "mutex"));
}

static void unlock_mutex_cleanup(void *m) { pthread_mutex_unlock((pthread_mutex_t *)m); }

/* Call thunk with `cleanup(arg)` on the wind list, so it runs on a normal
 * return, on an exception (re-raised afterwards) and on a continuation escape
 * (#428). `on_ok`, if not NULL, runs after a normal return and before the
 * cleanup. The lock it undoes is taken by the caller, before this call. */
static curry_val call_with_cleanup(curry_val thunk, void (*cleanup)(void *), void *arg,
                                   void (*on_ok)(void *)) {
    WindFrame *wf = wind_push_cleanup(cleanup, arg);
    curry_val result = curry_apply(thunk, 0, NULL);
    if (on_ok) on_ok(arg);
    wind_pop_cleanup(wf);
    return result;
}

/* (with-mutex mutex thunk) — lock, call thunk, always unlock: on a normal
 * return, an exception, or a continuation escape (#428) */
static curry_val fn_with_mutex(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    pthread_mutex_t *m = get_mutex(av[0], "with-mutex");
    if (!curry_is_procedure(av[1])) curry_error("with-mutex: expected procedure");
    int lrc = pthread_mutex_lock(m);
    if (lrc == EDEADLK) curry_error("with-mutex: this thread already holds the mutex");
    if (lrc != 0) curry_error("with-mutex: error %d", lrc);
    return call_with_cleanup(av[1], unlock_mutex_cleanup, m, NULL);
}

/* ---- Condition variable ---- */
static curry_val wrap_cond(pthread_cond_t *cv) {
    handle_register(cv, "condvar");
    return curry_make_pair(curry_make_symbol("condvar"), pack_ptr(cv));
}
static pthread_cond_t *get_cond(curry_val v, const char *ctx) {
    return (pthread_cond_t *)checked_unpack_ptr(v, "condvar", ctx);
}

static curry_val fn_cond_make(int ac, curry_val *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    pthread_cond_t *cv = malloc(sizeof(pthread_cond_t));
    if (!cv) curry_error("make-condvar: out of memory");
    if (pthread_cond_init(cv, NULL) != 0) {
        free(cv); curry_error("make-condvar: pthread_cond_init failed");
    }
    return wrap_cond(cv);
}
static curry_val fn_cond_destroy(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    pthread_cond_t *cv = get_cond(av[0], "condvar-destroy!");
    handle_take(cv, "condvar", "condvar-destroy!");
    if (pthread_cond_destroy(cv) == EBUSY) handle_busy(cv, "condvar", "condvar-destroy!", "a thread is waiting on it");
    free(cv);
    return curry_void();
}
static curry_val fn_cond_wait(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    pthread_cond_t  *cv = get_cond(av[0], "cond-wait!");
    pthread_mutex_t *m  = get_mutex(av[1], "cond-wait!");
    /* Issue #200 Phase A: an untimed wait can block indefinitely -- park
     * so a future GC safepoint doesn't wait on this thread meanwhile. */
    curry_gc_thread_park();
    int rc = pthread_cond_wait(cv, m);
    curry_gc_thread_unpark();
    if (rc != 0) curry_error("cond-wait!: error %d (does this thread hold the mutex?)", rc);
    return curry_void();
}
/* (cond-wait-timeout! cv mutex seconds) → #t signalled, #f timed out */
static curry_val fn_cond_wait_timeout(int ac, curry_val *av, void *ud) {
    (void)ud;
    pthread_cond_t  *cv = get_cond(av[0], "cond-wait-timeout!");
    pthread_mutex_t *m  = get_mutex(av[1], "cond-wait-timeout!");
    double secs = curry_is_fixnum(av[2]) ? (double)checked_fixnum(av[2], 3, "cond-wait-timeout!") : checked_float(av[2], 3, "cond-wait-timeout!");
    (void)ac;
    if (secs < 0) secs = 0;     /* a negative interval would make tv_nsec negative: EINVAL */
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec  += (time_t)secs;
    ts.tv_nsec += (long)((secs - (long)secs) * 1e9);
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    /* Issue #200 Phase A: bounded by the timeout, but that can still be
     * arbitrarily long -- see fn_cond_wait's identical comment. */
    curry_gc_thread_park();
    int rc = pthread_cond_timedwait(cv, m, &ts);
    curry_gc_thread_unpark();
    if (rc != 0 && rc != ETIMEDOUT) curry_error("cond-wait-timeout!: error %d (does this thread hold the mutex?)", rc);
    return curry_make_bool(rc != ETIMEDOUT);
}
static curry_val fn_cond_signal(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    pthread_cond_signal(get_cond(av[0], "cond-signal!"));
    return curry_void();
}
static curry_val fn_cond_broadcast(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    pthread_cond_broadcast(get_cond(av[0], "cond-broadcast!"));
    return curry_void();
}
static curry_val fn_cond_p(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    return curry_make_bool(is_live_handle(av[0], "condvar"));
}

/* ---- Counting semaphore (mutex+condvar — portable; avoids sem_init which
 *      is unimplemented on macOS for unnamed semaphores) ---- */
typedef struct { pthread_mutex_t mtx; pthread_cond_t cnd; unsigned count; } ScmSem;

static curry_val wrap_sem(ScmSem *s) {
    handle_register(s, "semaphore");
    return curry_make_pair(curry_make_symbol("semaphore"), pack_ptr(s));
}
static ScmSem *get_sem(curry_val v, const char *ctx) {
    return (ScmSem *)checked_unpack_ptr(v, "semaphore", ctx);
}

static curry_val fn_sem_make(int ac, curry_val *av, void *ud) {
    (void)ud;
    unsigned initial = (ac >= 1 && curry_is_fixnum(av[0])) ? (unsigned)checked_fixnum(av[0], 1, "make-semaphore") : 0;
    ScmSem *s = malloc(sizeof(ScmSem));
    if (!s) curry_error("make-semaphore: out of memory");
    if (pthread_mutex_init(&s->mtx, NULL) != 0) { free(s); curry_error("make-semaphore: mutex init failed"); }
    if (pthread_cond_init(&s->cnd, NULL)  != 0) { pthread_mutex_destroy(&s->mtx); free(s); curry_error("make-semaphore: cond init failed"); }
    s->count = initial;
    return wrap_sem(s);
}
static curry_val fn_sem_destroy(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    ScmSem *s = get_sem(av[0], "semaphore-destroy!");
    handle_take(s, "semaphore", "semaphore-destroy!");
    if (pthread_cond_destroy(&s->cnd) == EBUSY) handle_busy(s, "semaphore", "semaphore-destroy!", "a thread is waiting on it");
    pthread_mutex_destroy(&s->mtx);
    free(s);
    return curry_void();
}
static curry_val fn_sem_wait(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    ScmSem *s = get_sem(av[0], "sem-wait!");
    pthread_mutex_lock(&s->mtx);
    if (s->count == 0) {
        /* Issue #200 Phase A: can block indefinitely -- see fn_cond_wait's
         * identical comment. */
        curry_gc_thread_park();
        while (s->count == 0) pthread_cond_wait(&s->cnd, &s->mtx);
        curry_gc_thread_unpark();
    }
    s->count--;
    pthread_mutex_unlock(&s->mtx);
    return curry_void();
}
static curry_val fn_sem_post(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    ScmSem *s = get_sem(av[0], "sem-post!");
    pthread_mutex_lock(&s->mtx);
    s->count++;
    pthread_cond_signal(&s->cnd);
    pthread_mutex_unlock(&s->mtx);
    return curry_void();
}
static curry_val fn_sem_trywait(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    ScmSem *s = get_sem(av[0], "sem-trywait!");
    pthread_mutex_lock(&s->mtx);
    int ok = (s->count > 0);
    if (ok) s->count--;
    pthread_mutex_unlock(&s->mtx);
    return curry_make_bool(ok);
}
static curry_val fn_sem_value(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    ScmSem *s = get_sem(av[0], "sem-value");
    pthread_mutex_lock(&s->mtx);
    unsigned val = s->count;
    pthread_mutex_unlock(&s->mtx);
    return curry_make_fixnum((intptr_t)val);
}
static curry_val fn_sem_p(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    return curry_make_bool(is_live_handle(av[0], "semaphore"));
}

/* ---- Read-write lock ----
 * Any number of readers or one writer (pthread_rwlock_t). Not recursive: a
 * thread that takes a lock it already holds for writing gets an error where the
 * platform reports it (macOS, glibc) and otherwise deadlocks. The try variants
 * answer #f. Unlocking a lock the thread does not hold is an error where the
 * platform reports it. */
static curry_val wrap_rwlock(pthread_rwlock_t *l) {
    handle_register(l, "rwlock");
    return curry_make_pair(curry_make_symbol("rwlock"), pack_ptr(l));
}
static pthread_rwlock_t *get_rwlock(curry_val v, const char *ctx) {
    return (pthread_rwlock_t *)checked_unpack_ptr(v, "rwlock", ctx);
}
static curry_val fn_rwlock_make(int ac, curry_val *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    pthread_rwlock_t *l = malloc(sizeof(pthread_rwlock_t));
    if (!l) curry_error("make-rwlock: out of memory");
    if (pthread_rwlock_init(l, NULL) != 0) {
        free(l); curry_error("make-rwlock: pthread_rwlock_init failed");
    }
    return wrap_rwlock(l);
}
static curry_val fn_rwlock_destroy(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    pthread_rwlock_t *l = get_rwlock(av[0], "rwlock-destroy!");
    /* a lock a thread holds (with-read-lock keeps the pointer in its cleanup) must not go */
    handle_take(l, "rwlock", "rwlock-destroy!");
    int trc = pthread_rwlock_trywrlock(l);
    if (trc != 0) handle_busy(l, "rwlock", "rwlock-destroy!", "the lock is held");
    pthread_rwlock_unlock(l);
    pthread_rwlock_destroy(l); free(l);
    return curry_void();
}
static void rwlock_fail(int rc, const char *ctx) __attribute__((noreturn));
static void rwlock_fail(int rc, const char *ctx) {
    if (rc == EDEADLK) curry_error("%s: this thread already holds the lock (it is not recursive)", ctx);
    curry_error("%s: error %d", ctx, rc);
}
/* Try first; park for the collector only when it has to block (see fn_cond_wait). */
static void rwlock_acquire(pthread_rwlock_t *l, bool write, const char *ctx) {
    int rc = write ? pthread_rwlock_trywrlock(l) : pthread_rwlock_tryrdlock(l);
    if (rc == 0) return;
    if (rc != EBUSY) rwlock_fail(rc, ctx);   /* EDEADLK: this thread holds it for writing */
    curry_gc_thread_park();
    rc = write ? pthread_rwlock_wrlock(l) : pthread_rwlock_rdlock(l);
    curry_gc_thread_unpark();
    if (rc != 0) rwlock_fail(rc, ctx);
}
static curry_val fn_rwlock_read_lock(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    rwlock_acquire(get_rwlock(av[0], "rwlock-read-lock!"), false, "rwlock-read-lock!");
    return curry_void();
}
static curry_val fn_rwlock_write_lock(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    rwlock_acquire(get_rwlock(av[0], "rwlock-write-lock!"), true, "rwlock-write-lock!");
    return curry_void();
}
static curry_val fn_rwlock_try_read_lock(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    int rc = pthread_rwlock_tryrdlock(get_rwlock(av[0], "rwlock-try-read-lock!"));
    if (rc == 0)     return curry_make_bool(true);
    if (rc == EBUSY || rc == EDEADLK) return curry_make_bool(false);   /* EDEADLK: macOS, this thread holds it for writing */
    rwlock_fail(rc, "rwlock-try-read-lock!");
}
static curry_val fn_rwlock_try_write_lock(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    int rc = pthread_rwlock_trywrlock(get_rwlock(av[0], "rwlock-try-write-lock!"));
    if (rc == 0)     return curry_make_bool(true);
    if (rc == EBUSY || rc == EDEADLK) return curry_make_bool(false);
    rwlock_fail(rc, "rwlock-try-write-lock!");
}
static curry_val fn_rwlock_unlock(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    int rc = pthread_rwlock_unlock(get_rwlock(av[0], "rwlock-unlock!"));
    if (rc != 0) curry_error("rwlock-unlock!: the lock is not held by this thread (error %d)", rc);
    return curry_void();
}
static curry_val fn_rwlock_p(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    return curry_make_bool(is_live_handle(av[0], "rwlock"));
}
static void unlock_rwlock_cleanup(void *l) { pthread_rwlock_unlock((pthread_rwlock_t *)l); }
/* (with-read-lock rwlock thunk) and (with-write-lock rwlock thunk): take the
 * lock, call thunk, release it on a return, an exception or an escape. */
static curry_val with_rwlock(curry_val *av, bool write, const char *ctx) {
    pthread_rwlock_t *l = get_rwlock(av[0], ctx);
    if (!curry_is_procedure(av[1])) curry_error("%s: expected procedure", ctx);
    rwlock_acquire(l, write, ctx);
    return call_with_cleanup(av[1], unlock_rwlock_cleanup, l, NULL);
}
static curry_val fn_with_read_lock(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    return with_rwlock(av, false, "with-read-lock");
}
static curry_val fn_with_write_lock(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    return with_rwlock(av, true, "with-write-lock");
}

/* ---- Once ----
 * (once! o thunk) runs thunk the first time any thread calls it; other callers
 * wait until it has finished. If the thunk raises or escapes, the once is not
 * used up: the next caller runs its own thunk. */
enum { ONCE_NEW, ONCE_RUNNING, ONCE_DONE };
typedef struct {
    pthread_mutex_t mtx;
    pthread_cond_t  cnd;
    int             state;
    pthread_t       owner;     /* the running thread, for the recursion check */
} ScmOnce;

static curry_val wrap_once(ScmOnce *o) {
    handle_register(o, "once");
    return curry_make_pair(curry_make_symbol("once"), pack_ptr(o));
}
static ScmOnce *get_once(curry_val v, const char *ctx) {
    return (ScmOnce *)checked_unpack_ptr(v, "once", ctx);
}
static curry_val fn_once_make(int ac, curry_val *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    ScmOnce *o = malloc(sizeof(ScmOnce));
    if (!o) curry_error("make-once: out of memory");
    if (pthread_mutex_init(&o->mtx, NULL) != 0) { free(o); curry_error("make-once: mutex init failed"); }
    if (pthread_cond_init(&o->cnd, NULL)  != 0) { pthread_mutex_destroy(&o->mtx); free(o); curry_error("make-once: cond init failed"); }
    o->state = ONCE_NEW;
    return wrap_once(o);
}
static curry_val fn_once_destroy(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    ScmOnce *o = get_once(av[0], "once-destroy!");
    /* once! keeps the pointer in its cleanup while the thunk runs */
    pthread_mutex_lock(&o->mtx);
    int running = (o->state == ONCE_RUNNING);
    pthread_mutex_unlock(&o->mtx);
    if (running) curry_error("once-destroy!: its thunk is running");
    handle_take(o, "once", "once-destroy!");
    if (pthread_cond_destroy(&o->cnd) == EBUSY) handle_busy(o, "once", "once-destroy!", "a thread is waiting on it");
    pthread_mutex_destroy(&o->mtx);
    free(o);
    return curry_void();
}
static void once_ok(void *arg) {
    ScmOnce *o = (ScmOnce *)arg;
    pthread_mutex_lock(&o->mtx);
    o->state = ONCE_DONE;
    pthread_mutex_unlock(&o->mtx);
}
/* Runs after the thunk however it was left: a thunk that did not finish
 * (state still RUNNING) gives the once back, and every waiter wakes. */
static void once_cleanup(void *arg) {
    ScmOnce *o = (ScmOnce *)arg;
    pthread_mutex_lock(&o->mtx);
    if (o->state == ONCE_RUNNING) o->state = ONCE_NEW;
    pthread_cond_broadcast(&o->cnd);
    pthread_mutex_unlock(&o->mtx);
}
/* → #t if this call ran the thunk, #f if the once was already used up */
static curry_val fn_once_run(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    ScmOnce *o = get_once(av[0], "once!");
    if (!curry_is_procedure(av[1])) curry_error("once!: expected procedure");
    pthread_mutex_lock(&o->mtx);
    for (;;) {
        if (o->state == ONCE_DONE) { pthread_mutex_unlock(&o->mtx); return curry_make_bool(false); }
        if (o->state == ONCE_NEW) break;
        if (pthread_equal(o->owner, pthread_self())) {
            pthread_mutex_unlock(&o->mtx);
            curry_error("once!: called again from inside its own thunk");
        }
        curry_gc_thread_park();         /* the thunk can take any time */
        pthread_cond_wait(&o->cnd, &o->mtx);
        curry_gc_thread_unpark();
    }
    o->state = ONCE_RUNNING;
    o->owner = pthread_self();
    pthread_mutex_unlock(&o->mtx);
    call_with_cleanup(av[1], once_cleanup, o, once_ok);
    return curry_make_bool(true);
}
static curry_val fn_once_done_p(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    ScmOnce *o = get_once(av[0], "once-done?");
    pthread_mutex_lock(&o->mtx);
    int done = (o->state == ONCE_DONE);
    pthread_mutex_unlock(&o->mtx);
    return curry_make_bool(done);
}
static curry_val fn_once_p(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    return curry_make_bool(is_live_handle(av[0], "once"));
}

/* ---- Barrier ----
 * (make-barrier n): (barrier-wait! b) blocks until n threads have called it,
 * then releases all of them and the barrier is ready again. One of the n gets
 * #t, the others #f (the "serial" thread, as pthread_barrier_wait). Built on a
 * mutex, a condition variable and a generation count: macOS has no
 * pthread_barrier_t. */
typedef struct {
    pthread_mutex_t mtx;
    pthread_cond_t  cnd;
    unsigned        parties, waiting;
    unsigned long   generation;
} ScmBarrier;

static curry_val wrap_barrier(ScmBarrier *b) {
    handle_register(b, "barrier");
    return curry_make_pair(curry_make_symbol("barrier"), pack_ptr(b));
}
static ScmBarrier *get_barrier(curry_val v, const char *ctx) {
    return (ScmBarrier *)checked_unpack_ptr(v, "barrier", ctx);
}
static curry_val fn_barrier_make(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    intptr_t n = checked_fixnum(av[0], 1, "make-barrier");
    if (n < 1 || n > (1 << 20)) curry_error("make-barrier: the number of threads must be from 1 to %d", 1 << 20);
    ScmBarrier *b = malloc(sizeof(ScmBarrier));
    if (!b) curry_error("make-barrier: out of memory");
    if (pthread_mutex_init(&b->mtx, NULL) != 0) { free(b); curry_error("make-barrier: mutex init failed"); }
    if (pthread_cond_init(&b->cnd, NULL)  != 0) { pthread_mutex_destroy(&b->mtx); free(b); curry_error("make-barrier: cond init failed"); }
    b->parties = (unsigned)n; b->waiting = 0; b->generation = 0;
    return wrap_barrier(b);
}
static curry_val fn_barrier_destroy(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    ScmBarrier *b = get_barrier(av[0], "barrier-destroy!");
    handle_take(b, "barrier", "barrier-destroy!");
    if (pthread_cond_destroy(&b->cnd) == EBUSY) handle_busy(b, "barrier", "barrier-destroy!", "a thread is waiting at it");
    pthread_mutex_destroy(&b->mtx);
    free(b);
    return curry_void();
}
static curry_val fn_barrier_wait(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    ScmBarrier *b = get_barrier(av[0], "barrier-wait!");
    pthread_mutex_lock(&b->mtx);
    unsigned long gen = b->generation;
    if (++b->waiting == b->parties) {
        b->waiting = 0;
        b->generation++;
        pthread_cond_broadcast(&b->cnd);
        pthread_mutex_unlock(&b->mtx);
        return curry_make_bool(true);
    }
    curry_gc_thread_park();             /* waits for the other threads */
    while (gen == b->generation) pthread_cond_wait(&b->cnd, &b->mtx);
    curry_gc_thread_unpark();
    pthread_mutex_unlock(&b->mtx);
    return curry_make_bool(false);
}
static curry_val fn_barrier_parties(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    return curry_make_fixnum((intptr_t)get_barrier(av[0], "barrier-parties")->parties);
}
static curry_val fn_barrier_p(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    return curry_make_bool(is_live_handle(av[0], "barrier"));
}

/* ---- Module init ---- */
void curry_module_init(CurryVM *vm) {
#define DEF(n, f, mn, mx) curry_define_fn(vm, n, f, mn, mx, NULL)
    /* Mutex */
    DEF("make-mutex",         fn_mutex_make,        0, 0);
    DEF("mutex-destroy!",     fn_mutex_destroy,     1, 1);
    DEF("mutex-lock!",        fn_mutex_lock,        1, 1);
    DEF("mutex-unlock!",      fn_mutex_unlock,      1, 1);
    DEF("mutex-trylock!",     fn_mutex_trylock,     1, 1);
    DEF("mutex?",             fn_mutex_p,           1, 1);
    DEF("with-mutex",         fn_with_mutex,        2, 2);
    /* Condition variable */
    DEF("make-condvar",       fn_cond_make,         0, 0);
    DEF("condvar-destroy!",   fn_cond_destroy,      1, 1);
    DEF("cond-wait!",         fn_cond_wait,         2, 2);
    DEF("cond-wait-timeout!", fn_cond_wait_timeout, 3, 3);
    DEF("cond-signal!",       fn_cond_signal,       1, 1);
    DEF("cond-broadcast!",    fn_cond_broadcast,    1, 1);
    DEF("condvar?",           fn_cond_p,            1, 1);
    /* Semaphore */
    DEF("make-semaphore",     fn_sem_make,          0, 1);
    DEF("semaphore-destroy!", fn_sem_destroy,       1, 1);
    DEF("sem-wait!",          fn_sem_wait,          1, 1);
    DEF("sem-post!",          fn_sem_post,          1, 1);
    DEF("sem-trywait!",       fn_sem_trywait,       1, 1);
    DEF("sem-value",          fn_sem_value,         1, 1);
    DEF("semaphore?",         fn_sem_p,             1, 1);
    /* Read-write lock */
    DEF("make-rwlock",            fn_rwlock_make,           0, 0);
    DEF("rwlock-destroy!",        fn_rwlock_destroy,        1, 1);
    DEF("rwlock-read-lock!",      fn_rwlock_read_lock,      1, 1);
    DEF("rwlock-write-lock!",     fn_rwlock_write_lock,     1, 1);
    DEF("rwlock-try-read-lock!",  fn_rwlock_try_read_lock,  1, 1);
    DEF("rwlock-try-write-lock!", fn_rwlock_try_write_lock, 1, 1);
    DEF("rwlock-unlock!",         fn_rwlock_unlock,         1, 1);
    DEF("rwlock?",                fn_rwlock_p,              1, 1);
    DEF("with-read-lock",         fn_with_read_lock,        2, 2);
    DEF("with-write-lock",        fn_with_write_lock,       2, 2);
    /* Once */
    DEF("make-once",              fn_once_make,             0, 0);
    DEF("once-destroy!",          fn_once_destroy,          1, 1);
    DEF("once!",                  fn_once_run,              2, 2);
    DEF("once-done?",             fn_once_done_p,           1, 1);
    DEF("once?",                  fn_once_p,                1, 1);
    /* Barrier */
    DEF("make-barrier",           fn_barrier_make,          1, 1);
    DEF("barrier-destroy!",       fn_barrier_destroy,       1, 1);
    DEF("barrier-wait!",          fn_barrier_wait,          1, 1);
    DEF("barrier-parties",        fn_barrier_parties,       1, 1);
    DEF("barrier?",               fn_barrier_p,             1, 1);
#undef DEF
}
