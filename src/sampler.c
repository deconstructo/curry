#include "sampler.h"
#include "vm.h"
#include "chunk.h"
#include "object.h"
#include "symbol.h"
#include "gc.h"
#include <pthread.h>
#include <signal.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- Thread registry ------------------------------------------------- */

/* One sample: the frames of one thread, outermost first. */
#define S_MAXDEPTH 128   /* innermost frames kept per sample */
#define S_NAMELEN   64   /* bytes kept per procedure name, with the NUL */

typedef struct {
    int  n;
    bool truncated;                      /* outer frames were dropped */
    char name[S_MAXDEPTH][S_NAMELEN];
} SampleBuf;

/* One node per thread that has a VM. Nodes are never freed: a signal can
 * arrive after its thread was unregistered, and the handler walks the list,
 * so every node it can reach must stay valid memory. A node whose thread has
 * gone (vm == NULL) is reused by the next thread that registers. Each node
 * has its own sample buffer, so a handler that answers after the helper gave
 * up on it cannot overwrite another thread's sample. */
typedef struct RegNode {
    struct RegNode  *next;        /* set before the node is published, then fixed */
    _Atomic(struct VM *) vm;      /* NULL while the node is free                   */
    pthread_t        tid;
    int              id;
    atomic_bool      requested;   /* the helper wants a sample from this thread    */
    atomic_bool      done;        /* the handler has filled buf                    */
    SampleBuf       *buf;
} RegNode;

static _Atomic(RegNode *) reg_head;
static int                reg_next_id;
/* Protects the list and the nodes' vm, tid and id. The helper holds it while
 * it sends the signals and again while it collects the samples, not while it
 * waits, so starting and ending threads are not held up by a slow one. */
static pthread_mutex_t    reg_mutex = PTHREAD_MUTEX_INITIALIZER;

void sampler_register_vm(struct VM *v) {
    if (!v) return;
    pthread_mutex_lock(&reg_mutex);
    RegNode *n = atomic_load(&reg_head);
    while (n && atomic_load(&n->vm)) n = n->next;
    bool fresh = (n == NULL);
    if (fresh) {
        n = calloc(1, sizeof *n);
        if (n) n->buf = calloc(1, sizeof *n->buf);
        if (!n || !n->buf) { free(n); pthread_mutex_unlock(&reg_mutex); return; }
        n->next = atomic_load(&reg_head);
    }
    n->tid = pthread_self();
    n->id  = reg_next_id++;
    atomic_store(&n->requested, false);
    atomic_store(&n->done, false);
    atomic_store(&n->vm, v);                 /* publishes the fields above */
    if (fresh) atomic_store(&reg_head, n);   /* a new node goes to the front */
    pthread_mutex_unlock(&reg_mutex);
}

/* A thread that ends must not do so while a signal is on its way to it:
 * pthread_kill on a finished thread is undefined. The signal is sent under
 * the lock, so by the time this thread sees its node it either is not asked
 * or has a request pending. The handler runs on this thread, so waiting for
 * it is short; if SIGPROF is blocked here, the helper gives up on the request
 * at its deadline and clears it. The lock is not held while waiting. */
void sampler_unregister_vm(struct VM *v) {
    if (!v) return;
    for (;;) {
        pthread_mutex_lock(&reg_mutex);
        RegNode *n = atomic_load(&reg_head);
        while (n && atomic_load(&n->vm) != v) n = n->next;
        if (!n) { pthread_mutex_unlock(&reg_mutex); return; }
        if (atomic_load(&n->requested) && !atomic_load(&n->done)) {
            pthread_mutex_unlock(&reg_mutex);
            struct timespec ts = { 0, 20000 };
            nanosleep(&ts, NULL);
            continue;
        }
        atomic_store(&n->requested, false);
        atomic_store(&n->vm, NULL);
        pthread_mutex_unlock(&reg_mutex);
        return;
    }
}

/* ---- Signal handler -------------------------------------------------- */

/* Copy a frame's procedure name into out, replacing the characters that
 * would break a collapsed-stack line. Async-signal-safe: byte reads and
 * writes only. */
static void frame_name(const CallFrame *fr, char *out) {
    const char *s = NULL;
    const BcClosure *cl = fr->closure;
    if (cl && cl->hdr.type == T_BCCLOSURE && cl->chunk) s = cl->chunk->name;
    else s = "<?>";
    if (!s || !*s) s = "<anonymous>";
    int i = 0;
    for (; i < S_NAMELEN - 1 && s[i]; i++) {
        char c = s[i];
        out[i] = (c == ';') ? ':' : (c == ' ') ? '_' : ((unsigned char)c < 32) ? '?' : c;
    }
    /* Cut inside a multi-byte character (cuneiform names are 4 bytes a
     * letter) and the name would be invalid UTF-8: back up to its start. */
    if (s[i]) while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
    out[i] = 0;
}

static void on_sigprof(int sig) {
    (void)sig;
    int saved_errno = errno;
    pthread_t me = pthread_self();
    /* Find this thread's node. Only a node the helper asked a sample from
     * answers, so a stray SIGPROF, or one that arrives after the sampler
     * stopped, does nothing. */
    for (RegNode *n = atomic_load_explicit(&reg_head, memory_order_acquire); n; n = n->next) {
        if (!atomic_load_explicit(&n->requested, memory_order_acquire)) continue;
        struct VM *v = atomic_load_explicit(&n->vm, memory_order_acquire);
        if (!v || !pthread_equal(n->tid, me)) continue;
        SampleBuf *sbuf = n->buf;
        int cnt = v->frame_count;
        if (cnt < 0) cnt = 0;
        if (cnt > v->frames_max) cnt = v->frames_max;
        int lo = cnt > S_MAXDEPTH ? cnt - S_MAXDEPTH : 0;
        int k = 0;
        for (int i = lo; i < cnt; i++) frame_name(&v->frames[i], sbuf->name[k++]);
        sbuf->truncated = lo > 0;
        sbuf->n = k;
        atomic_store_explicit(&n->done, true, memory_order_release);
        break;
    }
    errno = saved_errno;
}

/* ---- Aggregation ------------------------------------------------------ */

typedef struct { char *key; uint64_t self, incl, last; } Ent;
typedef struct { Ent *e; size_t cap, n; } Tab;

#define MAX_KEYS 100000   /* per table; later new keys are dropped */

static Tab flat, stacks;
static uint64_t total_samples, lost_samples, dropped_keys, serial;
static int      interval_ms_used = SAMPLER_DEFAULT_MS;
static pthread_mutex_t agg_mutex = PTHREAD_MUTEX_INITIALIZER;

static uint64_t hash_str(const char *s) {
    uint64_t h = 1469598103934665603ULL;
    for (; *s; s++) { h ^= (unsigned char)*s; h *= 1099511628211ULL; }
    return h;
}

static bool tab_grow(Tab *t) {
    size_t nc = t->cap ? t->cap * 2 : 256;
    Ent *ne = calloc(nc, sizeof *ne);
    if (!ne) return false;
    for (size_t i = 0; i < t->cap; i++) {
        if (!t->e[i].key) continue;
        size_t j = hash_str(t->e[i].key) & (nc - 1);
        while (ne[j].key) j = (j + 1) & (nc - 1);
        ne[j] = t->e[i];
    }
    free(t->e);
    t->e = ne; t->cap = nc;
    return true;
}

/* The entry for key, created if absent; NULL if the table is full. */
static Ent *tab_get(Tab *t, const char *key) {
    if (t->cap) {
        size_t j = hash_str(key) & (t->cap - 1);
        while (t->e[j].key) {
            if (!strcmp(t->e[j].key, key)) return &t->e[j];
            j = (j + 1) & (t->cap - 1);
        }
    }
    if (t->n >= MAX_KEYS) { dropped_keys++; return NULL; }
    if ((t->n + 1) * 2 > t->cap && !tab_grow(t)) return NULL;
    size_t j = hash_str(key) & (t->cap - 1);
    while (t->e[j].key) j = (j + 1) & (t->cap - 1);
    char *k = strdup(key);
    if (!k) return NULL;
    t->e[j].key = k;
    t->n++;
    return &t->e[j];
}

static void tab_clear(Tab *t) {
    for (size_t i = 0; i < t->cap; i++) free(t->e[i].key);
    free(t->e);
    t->e = NULL; t->cap = t->n = 0;
}

/* Append s to the NUL-terminated key, cutting it if it does not fit, so pos
 * never passes the end of the buffer. */
static void key_add(char *key, size_t cap, size_t *pos, const char *s) {
    size_t room = cap - 1 - *pos;
    size_t len = strlen(s);
    if (len > room) len = room;
    memcpy(key + *pos, s, len);
    *pos += len;
    key[*pos] = 0;
}

/* Fold one thread's sample into the tables. */
static void fold(int thread_id, SampleBuf *sbuf) {
    static char key[32 + S_MAXDEPTH * S_NAMELEN];
    int n = sbuf->n;
    if (n < 0) n = 0;
    if (n > S_MAXDEPTH) n = S_MAXDEPTH;

    char head[32];
    snprintf(head, sizeof head, "thread-%d", thread_id);
    size_t pos = 0;
    key[0] = 0;
    key_add(key, sizeof key, &pos, head);
    if (sbuf->truncated && n > 0) key_add(key, sizeof key, &pos, ";...");

    /* A thread with no frames is idle (a pool worker waiting for work, or
     * the main thread between forms). Counting it would drown the report. */
    if (n == 0) return;

    pthread_mutex_lock(&agg_mutex);
    serial++;
    total_samples++;
    for (int i = 0; i < n; i++) {
        sbuf->name[i][S_NAMELEN - 1] = 0;   /* a torn sample must still end */
        Ent *e = tab_get(&flat, sbuf->name[i]);
        if (e) {
            if (e->last != serial) { e->incl++; e->last = serial; }
            if (i == n - 1) e->self++;
        }
        key_add(key, sizeof key, &pos, ";");
        key_add(key, sizeof key, &pos, sbuf->name[i]);
    }
    Ent *s = tab_get(&stacks, key);
    if (s) s->self++;
    pthread_mutex_unlock(&agg_mutex);
}

/* ---- Helper thread ----------------------------------------------------- */

static pthread_t        helper;
static atomic_bool      helper_run;
static bool             helper_started;
static bool             handler_installed;
static pthread_mutex_t  ctl_mutex = PTHREAD_MUTEX_INITIALIZER;   /* start/stop */

static void sleep_ms(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/* Ask every thread for a sample at once, then wait one shared deadline. A
 * thread that is slow to get the CPU delays only its own sample, not those of
 * the threads after it in the list. The registry lock is taken to send the
 * signals and to collect the samples, and is free during the wait. */
static void tick(void) {
    pthread_mutex_lock(&reg_mutex);
    int asked = 0;
    for (RegNode *n = atomic_load(&reg_head); n; n = n->next) {
        if (!atomic_load(&n->vm)) continue;
        atomic_store(&n->done, false);
        atomic_store(&n->requested, true);
        if (pthread_kill(n->tid, SIGPROF) != 0) atomic_store(&n->requested, false);
        else asked++;
    }
    pthread_mutex_unlock(&reg_mutex);

    for (int w = 0; w < 400 && asked > 0; w++) {       /* up to about 20 ms */
        int pending = 0;
        for (RegNode *n = atomic_load(&reg_head); n; n = n->next)
            if (atomic_load(&n->requested) && !atomic_load(&n->done)) pending++;
        if (!pending) break;
        struct timespec ts = { 0, 50000 };
        nanosleep(&ts, NULL);
    }

    pthread_mutex_lock(&reg_mutex);
    for (RegNode *n = atomic_load(&reg_head); n; n = n->next) {
        if (!atomic_load(&n->requested)) continue;   /* none asked, or its thread ended */
        bool got = atomic_load_explicit(&n->done, memory_order_acquire);
        atomic_store(&n->requested, false);
        if (got) {
            fold(n->id, n->buf);
        } else {
            pthread_mutex_lock(&agg_mutex);
            lost_samples++;
            pthread_mutex_unlock(&agg_mutex);
        }
    }
    pthread_mutex_unlock(&reg_mutex);
}

static void *helper_main(void *arg) {
    int ms = (int)(intptr_t)arg;
    while (atomic_load(&helper_run)) {
        tick();
        for (int left = ms; left > 0 && atomic_load(&helper_run); ) {
            int slice = left < 10 ? left : 10;
            sleep_ms(slice);
            left -= slice;
        }
    }
    return NULL;
}

/* fork() copies only the calling thread, so the child has no helper and may
 * have copied a lock that another thread held. Take every lock around the
 * fork, and in the child forget the helper and every thread but this one. */
static void atfork_prepare(void) {
    pthread_mutex_lock(&ctl_mutex);
    pthread_mutex_lock(&reg_mutex);
    pthread_mutex_lock(&agg_mutex);
}
static void atfork_parent(void) {
    pthread_mutex_unlock(&agg_mutex);
    pthread_mutex_unlock(&reg_mutex);
    pthread_mutex_unlock(&ctl_mutex);
}
static void atfork_child(void) {
    helper_started = false;
    atomic_store(&helper_run, false);
    pthread_t me = pthread_self();
    for (RegNode *n = atomic_load(&reg_head); n; n = n->next) {
        atomic_store(&n->requested, false);
        if (!pthread_equal(n->tid, me)) atomic_store(&n->vm, NULL);
    }
    atfork_parent();
}

bool sampler_start(int interval_ms) {
    if (interval_ms < SAMPLER_MIN_MS) interval_ms = SAMPLER_MIN_MS;
    if (interval_ms > SAMPLER_MAX_MS) interval_ms = SAMPLER_MAX_MS;
    pthread_mutex_lock(&ctl_mutex);
    if (helper_started) { pthread_mutex_unlock(&ctl_mutex); return false; }
    if (!handler_installed) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_sigprof;
        sa.sa_flags = SA_RESTART;
        sigemptyset(&sa.sa_mask);
        if (sigaction(SIGPROF, &sa, NULL) != 0) { pthread_mutex_unlock(&ctl_mutex); return false; }
        pthread_atfork(atfork_prepare, atfork_parent, atfork_child);
        handler_installed = true;
    }
    interval_ms_used = interval_ms;
    atomic_store(&helper_run, true);
    bool ok = pthread_create(&helper, NULL, helper_main, (void *)(intptr_t)interval_ms) == 0;
    if (ok) helper_started = true; else atomic_store(&helper_run, false);
    pthread_mutex_unlock(&ctl_mutex);
    return ok;
}

void sampler_stop(void) {
    pthread_mutex_lock(&ctl_mutex);
    if (helper_started) {
        atomic_store(&helper_run, false);
        pthread_join(helper, NULL);
        helper_started = false;
        /* The handler stays installed. A thread that missed its window may
         * still have SIGPROF pending, and with the default action that
         * would end the process. With both targets NULL the handler does
         * nothing. */
    }
    pthread_mutex_unlock(&ctl_mutex);
}

bool sampler_running(void) { return helper_started; }

void sampler_reset(void) {
    pthread_mutex_lock(&agg_mutex);
    tab_clear(&flat);
    tab_clear(&stacks);
    total_samples = lost_samples = dropped_keys = serial = 0;
    pthread_mutex_unlock(&agg_mutex);
}

uint64_t sampler_samples(void) {
    pthread_mutex_lock(&agg_mutex);
    uint64_t n = total_samples;
    pthread_mutex_unlock(&agg_mutex);
    return n;
}

uint64_t sampler_lost(void) {
    pthread_mutex_lock(&agg_mutex);
    uint64_t n = lost_samples;
    pthread_mutex_unlock(&agg_mutex);
    return n;
}

/* ---- Reports ----------------------------------------------------------- */

static int cmp_self_desc(const void *a, const void *b) {
    const Ent *x = a, *y = b;
    if (x->self != y->self) return x->self < y->self ? 1 : -1;
    if (x->incl != y->incl) return x->incl < y->incl ? 1 : -1;
    return strcmp(x->key, y->key);
}

/* A malloc'd, sorted copy of the flat table with its own copies of the
 * names; the caller frees both. Taken under the lock so that building a
 * Scheme list afterwards does not hold the helper thread up. */
static Ent *flat_snapshot(size_t *count) {
    pthread_mutex_lock(&agg_mutex);
    Ent *out = flat.n ? malloc(flat.n * sizeof *out) : NULL;
    size_t k = 0;
    if (out) {
        for (size_t i = 0; i < flat.cap; i++) {
            if (!flat.e[i].key) continue;
            out[k] = flat.e[i];
            out[k].key = strdup(flat.e[i].key);
            if (out[k].key) k++;
        }
    }
    pthread_mutex_unlock(&agg_mutex);
    if (out) qsort(out, k, sizeof *out, cmp_self_desc);
    *count = k;
    return out;
}

static void snapshot_free(Ent *s, size_t n) {
    for (size_t i = 0; i < n; i++) free(s[i].key);
    free(s);
}

static val_t cons(val_t a, val_t d) {
    Pair *p = CURRY_NEW_PAIR();
    p->hdr.type = T_PAIR; p->hdr.flags = 0;
    p->car = a; p->cdr = d;
    return vptr(p);
}

val_t sampler_report(int top_n) {
    size_t all;
    Ent *s = flat_snapshot(&all);
    size_t n = (top_n > 0 && all > (size_t)top_n) ? (size_t)top_n : all;
    val_t result = V_NIL;
    for (size_t i = n; i-- > 0; ) {
        val_t counts = cons(vfix((intptr_t)s[i].self), vfix((intptr_t)s[i].incl));
        result = cons(cons(sym_intern_cstr(s[i].key), counts), result);
    }
    snapshot_free(s, all);
    return result;
}

void sampler_print_report(FILE *f, int top_n) {
    size_t n;
    Ent *s = flat_snapshot(&n);   /* n stays the full count, for the free */
    uint64_t total = sampler_samples(), lost = sampler_lost();
    pthread_mutex_lock(&agg_mutex);
    uint64_t dropped = dropped_keys;
    pthread_mutex_unlock(&agg_mutex);
    fprintf(f, "\nsampling profile: %llu samples, every %d ms, %llu missed\n",
            (unsigned long long)total, interval_ms_used, (unsigned long long)lost);
    if (dropped)
        fprintf(f, "  warning: %llu new procedures or stacks were not recorded (table full)\n",
                (unsigned long long)dropped);
    if (n == 0) { fprintf(f, "  (no samples)\n"); free(s); return; }
    fprintf(f, "  %7s %8s %8s  %s\n", "self%", "self", "total", "procedure");
    size_t shown = (top_n > 0 && n > (size_t)top_n) ? (size_t)top_n : n;
    for (size_t i = 0; i < shown; i++)
        fprintf(f, "  %6.1f%% %8llu %8llu  %s\n",
                total ? 100.0 * (double)s[i].self / (double)total : 0.0,
                (unsigned long long)s[i].self, (unsigned long long)s[i].incl, s[i].key);
    snapshot_free(s, n);
}

bool sampler_write_collapsed(const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return false;
    bool ok = true;
    pthread_mutex_lock(&agg_mutex);
    for (size_t i = 0; i < stacks.cap; i++)
        if (stacks.e[i].key &&
            fprintf(f, "%s %llu\n", stacks.e[i].key,
                    (unsigned long long)stacks.e[i].self) < 0)
            ok = false;
    pthread_mutex_unlock(&agg_mutex);
    if (fclose(f) != 0) ok = false;
    return ok;
}
