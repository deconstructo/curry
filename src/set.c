#include "set.h"
#include "object.h"
#include "gc.h"
#include "numeric.h"
#include "mpfr_num.h"
#include "symbolic.h"
#include "symbol.h"
#include "eval.h"
#include <string.h>
#include <stdlib.h>
#include <assert.h>
#include "spinlock.h"
#include "expand/scope.h"

/* ---- Locking (#452) ----
 * A set or hash table is shared by every thread that can reach it: actors,
 * futures, and the parallel map/for-each/par (which runs a lambda on the pool
 * without the caller asking). A rehash replaces the arrays while another
 * thread probes them, which looped for ever or read past the end. Each table
 * therefore has a lock word, held for one operation at a time (never across a
 * call into Scheme, and never across more than one table). A compound update
 * ("read, then set") is still two operations: use a mutex from (curry sync).
 *
 * The hash of the key is taken before the lock where that is possible. What
 * can still raise inside a section (stack-overflow while rehashing a deep stored
 * key, or comparing one) releases the lock first; see spinlock.h. */
#define table_lock   spin_lock
#define table_unlock spin_unlock

uint32_t spin_next_token = 1;
CURRY_THREAD_LOCAL uint32_t spin_my_token = 0;
CURRY_THREAD_LOCAL uint32_t *spin_held = NULL;

/* Every set_* entry point below used to cast a caller-supplied val_t
 * straight to a Set* via as_set() with no type check -- the exact same
 * unchecked-as_TYPE()-cast hazard #170 closed for hash-table's Hashtable*,
 * hash-table's own sibling structure in this same file, just left
 * unguarded (issue #173). Fixed once here rather than at every builtins.c
 * prim_set_* call site, mirroring how #173 fixed the port.c layer. */
static Set *checked_set(val_t v, const char *who) {
    if (!vis_set(v)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not a set", who);
    return as_set(v);
}

/* ---- Equality predicates ---- */

bool scm_eq(val_t a, val_t b) {
    return a == b;
}

/* eqv? on flonums is "same value and same sign of zero" (R7RS 6.1:
 * (eqv? 0.0 -0.0) is #f), so compare the bits, not with ==. This also makes
 * a NaN eqv to a NaN of the same bits, which == never did. */
static bool same_double(double x, double y) {
    return memcmp(&x, &y, sizeof x) == 0;
}

/* A surreal with no term, or only a term of exponent 0, is an ordinary number that happens
 * to carry the surreal type (w - w is 0, (w + 1) - w is 1): eqv? and hashing see the number
 * (#688). Anything else is returned as it is. */
static val_t sur_plain(val_t v) {
    for (;;) {
        if (!vis_surreal(v)) return v;
        Surreal *s = as_surreal(v);
        if (s->nterms == 0) return vfix(0);
        if (s->nterms == 1 && vis_number(s->data[0]) && num_is_zero(s->data[0])) v = s->data[1];   /* a coefficient may itself be a surreal */
        else return v;
    }
}

/* Everything scm_eqv below does not settle itself. */
static __attribute__((noinline)) bool eqv_slow(val_t a, val_t b) {
    /* Same-type numeric comparisons */
    if (vis_flonum(a) && vis_flonum(b)) return same_double(vfloat(a), vfloat(b));
    if (vis_bignum(a) && vis_bignum(b)) return mpz_cmp(as_big(a)->z, as_big(b)->z) == 0;
    if (vis_rational(a) && vis_rational(b)) return mpq_equal(as_rat(a)->q, as_rat(b)->q);
    /* Two MPFR values are eqv? when they have the same precision and the same
     * value (a NaN is eqv to a NaN; +0 and -0 differ, as for flonums) (#439). */
    if (vis_mpfr(a) && vis_mpfr(b)) {
        mpfr_srcptr x = as_mpfr(a)->x, y = as_mpfr(b)->x;
        if (mpfr_get_prec(x) != mpfr_get_prec(y)) return false;
        if (mpfr_nan_p(x) || mpfr_nan_p(y)) return mpfr_nan_p(x) && mpfr_nan_p(y);
        return mpfr_equal_p(x, y) && mpfr_signbit(x) == mpfr_signbit(y);
    }
    if (vis_complex(a) && vis_complex(b)) {
        check_c_stack_depth("eqv?");   /* parts may be complex, nested deeply */
        return scm_eqv(as_cpx(a)->real, as_cpx(b)->real) &&
               scm_eqv(as_cpx(a)->imag, as_cpx(b)->imag);
    }
    if (vis_quat(a) && vis_quat(b)) {
        Quaternion *qa = as_quat(a), *qb = as_quat(b);
        return same_double(qa->a, qb->a) && same_double(qa->b, qb->b) &&
               same_double(qa->c, qb->c) && same_double(qa->d, qb->d);
    }
    if (vis_oct(a) && vis_oct(b)) {       /* as the quaternion case: all eight parts */
        for (int i = 0; i < 8; i++)
            if (!same_double(as_oct(a)->e[i], as_oct(b)->e[i])) return false;
        return true;
    }
    if (vis_surreal(a) || vis_surreal(b)) {
        val_t pa = sur_plain(a), pb = sur_plain(b);
        if (pa != a || pb != b) return scm_eqv(pa, pb);
    }
    /* Two surreals are eqv? when their terms are: the terms are kept sorted and merged, so
     * equal values have equal term lists (#688). */
    if (vis_surreal(a) && vis_surreal(b)) {
        Surreal *sa = as_surreal(a), *sb = as_surreal(b);
        if (sa->nterms != sb->nterms) return false;
        check_c_stack_depth("eqv?");
        for (int i = 0; i < 2 * sa->nterms; i++)
            if (!scm_eqv(sa->data[i], sb->data[i])) return false;
        return true;
    }
    if (vis_char(a) && vis_char(b)) return vunchr(a) == vunchr(b);
    if (vis_symbol(a) && vis_symbol(b)) return a == b; /* interned, so pointer eq */
    return false;
}

/* memv and assv call this once per element. It is split so that the
 * two common answers cost no prologue: with eqv_slow inlined, clang saved
 * three registers on every call, and assv took 40% longer than under gcc. */
bool scm_eqv(val_t a, val_t b) {
    if (a == b) return true;
    if (vis_fixnum(a) && vis_fixnum(b)) return false;   /* unequal fixnums */
    return eqv_slow(a, b);
}

/* equal? (#519). R7RS: it must terminate on circular structure.
 *
 * The walk does not recurse in C: what is still to compare is kept in a
 * growable stack (#652), so how deeply data may nest does not depend on the
 * compiler's frame size or on the thread's C stack.
 *
 * Phase 1 is the plain walk. It gives up when it is EQUAL_DEPTH levels deep
 * in cars or elements (a cycle through one goes deeper without end) or after
 * EQUAL_BUDGET pairs and elements (a circular cdr spine, or structure shared
 * very many times). Both limits are what cyclic data costs before phase 2, so
 * they bound its time and memory; deeper acyclic data is compared there.
 * Phase 2 then compares again with union-find over the containers met (Adams
 * and Dybvig, "Efficient nondestructive equality checking for trees and
 * graphs"): two containers already found in one class are taken as equal, so
 * a cycle is entered once. The result is #t for structures that unfold to the
 * same (possibly infinite) tree. */
#define EQUAL_BUDGET 10000000
#define EQUAL_DEPTH     10000

/* Comparisons that do not look inside containers: 1 equal, 0 not equal, -1
 * when a and b are containers of the same kind whose elements are still to
 * compare. One int, not a flag through a pointer, which would need a stack
 * slot in the caller's frame. */
static __attribute__((noinline)) int equal_leaf(val_t a, val_t b) {
    if (scm_eqv(a, b)) return true;
    if (vis_pair(a) && vis_pair(b)) return -1;
    if (vis_vector(a) && vis_vector(b)) {
        if (as_vec(a)->len != as_vec(b)->len) return false;
        return -1;
    }
    if (vis_tuple(a) && vis_tuple(b)) {
        Tuple *ta = as_tuple(a), *tb = as_tuple(b);
        if (ta->hdr.type != tb->hdr.type || ta->len != tb->len) return false;
        return -1;
    }
    if (vis_string(a) && vis_string(b)) {
        String *sa = as_str(a), *sb = as_str(b);
        return str_equal(sa, sb);
    }
    if (vis_bytes(a) && vis_bytes(b)) {
        Bytevector *ba = as_bytes(a), *bb = as_bytes(b);
        return ba->len == bb->len && memcmp(ba->data, bb->data, ba->len) == 0;
    }
    if (vis_synobj(a) && vis_synobj(b))
        return as_synobj(a)->name == as_synobj(b)->name &&
               as_synobj(a)->mark == as_synobj(b)->mark;
    /* identifiers of the new expander: bound-identifier=?, as the old
     * syntax objects compare by name and mark */
    if (stx_is_identifier(a) && stx_is_identifier(b))
        return as_stx(a)->datum == as_stx(b)->datum && sset_equal(as_stx(a)->scopes, as_stx(b)->scopes);
    if (vis_symbolic(a) && vis_symbolic(b))
        return sx_equal(a, b);
    if (vis_f64vec(a) && vis_f64vec(b)) {
        F64Vec *fa = as_f64v(a), *fb = as_f64v(b);
        return fa->len == fb->len &&
               memcmp(fa->data, fb->data, fa->len * sizeof(double)) == 0;
    }
    return false;
}

/* Elements of a vector or tuple (both are a len plus a data array). */
static uint32_t container_len(val_t v) {
    return vis_vector(v) ? as_vec(v)->len : as_tuple(v)->len;
}
static val_t container_ref(val_t v, uint32_t i) {
    return vis_vector(v) ? as_vec(v)->data[i] : as_tuple(v)->data[i];
}

/* Union-find over containers: container -> parent, in a private open-
 * addressing table keyed by address. Not a curry hash table: scm_equal runs
 * inside the operations of equal?-keyed tables, with that table's spinlock
 * held, and a thread holds one such lock at a time (spinlock.h). */
typedef struct { val_t *key, *val; size_t cap, n; } UfMap;

static size_t uf_slot(const UfMap *m, val_t k) {
    size_t i = (size_t)(((uint64_t)k * 0x9e3779b97f4a7c15ULL) >> 20) & (m->cap - 1);
    while (m->key[i] && m->key[i] != k) i = (i + 1) & (m->cap - 1);
    return i;
}
static val_t uf_get(const UfMap *m, val_t k) {
    size_t i = uf_slot(m, k);
    return m->key[i] ? m->val[i] : V_VOID;
}
static void uf_put(UfMap *m, val_t k, val_t v) {
    if (2 * (m->n + 1) > m->cap) {            /* keep it at most half full */
        UfMap old = *m;
        m->cap = old.cap * 2; m->n = 0;
        m->key = gc_alloc_scratch(m->cap * sizeof(val_t));
        m->val = gc_alloc_scratch(m->cap * sizeof(val_t));
        for (size_t i = 0; i < old.cap; i++)
            if (old.key[i]) { size_t s2 = uf_slot(m, old.key[i]); m->key[s2] = old.key[i]; m->val[s2] = old.val[i]; m->n++; }
    }
    size_t i = uf_slot(m, k);
    if (!m->key[i]) { m->key[i] = k; m->n++; }
    m->val[i] = v;
}
static val_t uf_find(UfMap *m, val_t x) {
    val_t root = x;
    for (;;) {
        val_t p = uf_get(m, root);
        if (p == V_VOID || p == root) break;
        root = p;
    }
    while (x != root) {                       /* path compression */
        val_t p = uf_get(m, x);
        if (p == V_VOID || p == root) break;
        uf_put(m, x, root);
        x = p;
    }
    return root;
}

/* What is left to compare: the elements from i on of two vectors or tuples
 * of length n, or, when n is 0, the two containers a and b themselves (a pair
 * of cdrs set aside while their cars are compared). depth is the nesting level
 * to go back to. */
typedef struct { val_t a, b; uint32_t i, n; size_t depth; } EqFrame;

#define EQUAL_LOCAL_FRAMES 16

/* a and b are containers of the same kind. m is NULL in phase 1.
 * Returns 1 equal, 0 not equal, -1 phase 1 gave up. */
static int equal_walk(val_t a, val_t b, UfMap *m) {
    /* The frames hold GC pointers: on the C stack or in a scanned block. */
    EqFrame local[EQUAL_LOCAL_FRAMES], *stack = local;
    size_t cap = EQUAL_LOCAL_FRAMES, sp = 0, depth = 0;
    long budget = EQUAL_BUDGET;

#define PUSH_FRAME(fa, fb, len)                                          \
    do {                                                                 \
        if (sp == cap) {                                                 \
            EqFrame *grown = gc_alloc_scratch(2 * cap * sizeof(EqFrame)); \
            memcpy(grown, stack, cap * sizeof(EqFrame));                 \
            stack = grown; cap *= 2;                                     \
        }                                                                \
        stack[sp++] = (EqFrame){ (fa), (fb), 0, (len), depth };          \
    } while (0)

    for (;;) {                  /* a, b: containers still to compare */
        if (!m) {
            if (--budget < 0 || depth > EQUAL_DEPTH) return -1;
        } else {
            val_t ra = uf_find(m, a), rb = uf_find(m, b);
            if (ra == rb) goto next;          /* already taken as equal */
            uf_put(m, ra, rb);                /* assume equal while comparing */
        }
        if (vis_pair(a)) {
            val_t x = vcar(a), y = vcar(b), u = vcdr(a), v = vcdr(b);
            int c = equal_leaf(x, y);
            if (c == 0) return 0;
            int d = equal_leaf(u, v);
            if (d == 0) return 0;
            if (c < 0) {
                if (d < 0) PUSH_FRAME(u, v, 0);
                a = x; b = y; depth++;
                continue;
            }
            if (d < 0) { a = u; b = v; continue; }  /* along the spine */
        } else {
            uint32_t n = container_len(a);
            if (!m && (budget -= n) < 0) return -1;
            if (n) PUSH_FRAME(a, b, n);
        }
    next:                       /* find the next two containers */
        for (;;) {
            if (sp == 0) return 1;
            EqFrame *f = &stack[sp - 1];
            depth = f->depth;
            if (f->n == 0) { a = f->a; b = f->b; sp--; break; }
            int c = 1;
            val_t x = V_VOID, y = V_VOID;
            while (c == 1 && f->i < f->n) {
                x = container_ref(f->a, f->i);
                y = container_ref(f->b, f->i);
                f->i++;
                c = equal_leaf(x, y);
            }
            if (c == 0) return 0;
            if (f->i == f->n) sp--;           /* the last element needs no frame */
            if (c < 0) { a = x; b = y; depth++; break; }
        }
    }
#undef PUSH_FRAME
}

bool scm_equal(val_t a, val_t b) {
    int r = equal_leaf(a, b);
    if (r >= 0) return r;
    r = equal_walk(a, b, NULL);
    if (r >= 0) return r;
    UfMap m = { .cap = 1024, .n = 0 };
    m.key = gc_alloc_scratch(m.cap * sizeof(val_t));
    m.val = gc_alloc_scratch(m.cap * sizeof(val_t));
    return equal_walk(a, b, &m);
}

/* ---- Hashing ---- */

static uint32_t hash_u64(uint64_t x) {
    x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27; x *= 0x94d049bb133111ebULL;
    return (uint32_t)(x ^ (x >> 31));
}

static uint32_t hash_combine(uint32_t a, uint32_t b) {
    return hash_u64(((uint64_t)a << 32) | (uint64_t)b);
}

static uint32_t hash_bytes(const void *data, size_t len) {
    /* FNV-1a, same algorithm as the string case below. */
    uint32_t h = 2166136261u;
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static uint32_t hash_mpz(mpz_srcptr z) {
    /* Hash the digit string rather than the internal limb array directly —
     * slower, but reuses an already-correct, already-used-elsewhere GMP
     * entry point (see e.g. port.c's number printing) instead of relying
     * on GMP's internal limb layout, and mpz values are not a hot-path
     * hash target. */
    char *s = mpz_get_str(NULL, 16, z);
    uint32_t h = hash_bytes(s, strlen(s));
    free(s);
    return h;
}

/* Structural hash for any value, used under SET_CMP_EQUAL (and, for the
 * numeric-tower cases, SET_CMP_EQV — see the dispatch below) so that
 * scm_equal(a, b) implies val_hash(a) == val_hash(b), matching what
 * scm_equal/scm_eqv actually compare structurally rather than by
 * identity. Recurses through pairs/vectors, so a deeply nested or very
 * large structure costs proportionally more to hash than to compare for
 * inequality at the first differing element — an accepted tradeoff, same
 * as every other Scheme's equal-hash implementation. */
/* An equal? hash looks at a bounded part of a value (#529), and the part is
 * chosen so that keys that differ only deep inside or at the end still tend
 * to hash apart:
 *  - a list mixes in its length (or a tag for a circular one: circular lists
 *    of different periods are equal? and must hash alike), its last element
 *    and its tail, then its elements from the front;
 *  - a vector or tuple mixes in its length and its last and middle elements,
 *    then its elements from the front;
 *  - each element gets half of what is left of the budget, so one large
 *    element cannot use it all;
 *  - past HASH_DEPTH levels the walk follows the first element down in a
 *    loop, so the bottom of a deep chain is still seen.
 * It used to recurse into car and cdr without a bound, so a circular, very
 * long or very deep key raised a stack-overflow from hash-table-set!/ref.
 * Every choice depends only on the unfolded tree and the budget, so two
 * equal? values hash the same. */
#define HASH_DEPTH   64
#define HASH_BUDGET  4096
#define HASH_LEN_CAP (1L << 22)

static uint32_t hash_walk(val_t v, int cmp_type, long *budget, int depth);

/* Hash a child with half of what is left (at least one unit). */
static uint32_t hash_child(val_t v, int cmp_type, long *budget, int depth) {
    long child = *budget / 2 + 1, before = child;
    uint32_t h = hash_walk(v, cmp_type, &child, depth);
    *budget -= (before - child) + 1;
    return h;
}

/* Past HASH_DEPTH: follow the first element down, in a loop. */
static uint32_t hash_descend(val_t v, int cmp_type, long *budget) {
    uint32_t h = 0x2545f491u;
    for (; *budget > 0; (*budget)--) {
        if (vis_pair(v)) { h = hash_combine(h, 1); v = vcar(v); continue; }
        if (vis_vector(v) && as_vec(v)->len > 0) {
            h = hash_combine(h, 2 + as_vec(v)->len); v = as_vec(v)->data[0]; continue;
        }
        if (vis_tuple(v) && as_tuple(v)->len > 0) {
            h = hash_combine(h, 3 + as_tuple(v)->len); v = as_tuple(v)->data[0]; continue;
        }
        return hash_combine(h, hash_walk(v, cmp_type, budget, 0));   /* not a container */
    }
    return h;
}

static uint32_t hash_walk(val_t v, int cmp_type, long *budget, int depth) {
    if (*budget <= 0) return 0x9e3779b9u;              /* past the part hashed */
    if (cmp_type == SET_CMP_EQ || vis_imm(v) || vis_fixnum(v) || vis_char(v))
        return hash_u64((uint64_t)v);
    if (vis_flonum(v)) {
        uint64_t bits; memcpy(&bits, &as_flo(v)->value, 8);
        return hash_u64(bits);
    }
    if (vis_string(v)) {
        String *s = as_str(v);
        { uint32_t n; const char *d = str_view(s, &n); return hash_bytes(d, n); }
    }
    if (vis_symbol(v)) return as_sym(v)->hash;
    if (vis_synobj(v))
        return hash_combine(as_sym(as_synobj(v)->name)->hash,
                            hash_u64((uint64_t)as_synobj(v)->mark));
    if (stx_is_identifier(v))   /* equal sets have equal hashes (scope.h) */
        return hash_combine(as_sym(as_stx(v)->datum)->hash, as_stx(v)->scopes->hash);
    /* scm_eqv/scm_equal both compare bignums/rationals/complex/quaternions
     * by value regardless of cmp_type (scm_equal delegates to scm_eqv for
     * these), so they must hash by value under SET_CMP_EQV too, not just
     * SET_CMP_EQUAL. */
    if (vis_mpfr(v)) {       /* by value and precision, as scm_eqv compares them */
        mpfr_srcptr x = as_mpfr(v)->x;
        double d = mpfr_nan_p(x) ? 0.0 : mpfr_get_d(x, MPFR_RNDN);
        uint64_t bits; memcpy(&bits, &d, 8);
        return hash_combine(hash_u64(bits), hash_u64((uint64_t)mpfr_get_prec(x)
                                                      + (mpfr_nan_p(x) ? 1 : 0)));
    }
    if (vis_bignum(v))   return hash_mpz(as_big(v)->z);
    if (vis_rational(v)) return hash_combine(hash_mpz(mpq_numref(as_rat(v)->q)),
                                              hash_mpz(mpq_denref(as_rat(v)->q)));
    if (vis_complex(v))  return hash_combine(hash_walk(as_cpx(v)->real, cmp_type, budget, depth + 1),
                                              hash_walk(as_cpx(v)->imag, cmp_type, budget, depth + 1));
    if (vis_surreal(v) && sur_plain(v) != v) return hash_walk(sur_plain(v), cmp_type, budget, depth + 1);
    if (vis_surreal(v)) {    /* by term, as scm_eqv compares them */
        Surreal *sv = as_surreal(v);
        check_c_stack_depth("hash");   /* a coefficient may be a surreal, nested deeply */
        uint32_t h = hash_u64((uint64_t)sv->nterms);
        for (int i = 0; i < 2 * sv->nterms; i++)
            h = hash_combine(h, hash_walk(sv->data[i], cmp_type, budget, depth + 1));
        return h;
    }
    if (vis_oct(v)) {
        uint64_t bits;
        memcpy(&bits, &as_oct(v)->e[0], 8);
        uint32_t h = hash_u64(bits);
        for (int i = 1; i < 8; i++) { memcpy(&bits, &as_oct(v)->e[i], 8); h = hash_combine(h, hash_u64(bits)); }
        return h;
    }
    if (vis_quat(v)) {
        Quaternion *q = as_quat(v);
        uint64_t bits[4];
        memcpy(&bits[0], &q->a, 8); memcpy(&bits[1], &q->b, 8);
        memcpy(&bits[2], &q->c, 8); memcpy(&bits[3], &q->d, 8);
        uint32_t h = hash_u64(bits[0]);
        for (int i = 1; i < 4; i++) h = hash_combine(h, hash_u64(bits[i]));
        return h;
    }
    if (cmp_type != SET_CMP_EQUAL) return hash_u64((uint64_t)v);
    bool container = vis_pair(v) || vis_vector(v) || vis_tuple(v);
    if (container && depth > HASH_DEPTH) return hash_descend(v, cmp_type, budget);
    if (vis_pair(v)) {
        /* Length (to a cap), last element and tail, with a tortoise for a
         * circular spine; then the elements from the front, the spine in a
         * loop. */
        long len = 0; val_t p = v, slow = v, last = V_VOID; bool circular = false;
        while (vis_pair(p) && len < HASH_LEN_CAP) {
            last = vcar(p); p = vcdr(p); len++;
            if (!(len & 1)) slow = vcdr(slow);
            if (p == slow && vis_pair(p)) { circular = true; break; }
        }
        uint32_t h = hash_u64(circular ? 0xC1C1C1C1u : (uint64_t)len);
        if (!circular && len < HASH_LEN_CAP) {
            h = hash_combine(h, hash_child(last, cmp_type, budget, depth + 1));
            h = hash_combine(h, hash_child(p, cmp_type, budget, depth + 1));   /* the tail */
        }
        for (; vis_pair(v) && *budget > 0; v = vcdr(v)) {
            (*budget)--;
            h = hash_combine(h, hash_child(vcar(v), cmp_type, budget, depth + 1));
        }
        return h;
    }
    if (vis_vector(v) || vis_tuple(v)) {
        uint32_t n = container_len(v);
        uint32_t h = vis_vector(v) ? hash_u64(0x5ec7u + n)
                                   : hash_combine(hash_u64(as_tuple(v)->hdr.type), n);
        if (n > 0) {
            h = hash_combine(h, hash_child(container_ref(v, n - 1), cmp_type, budget, depth + 1));
            h = hash_combine(h, hash_child(container_ref(v, n / 2), cmp_type, budget, depth + 1));
        }
        for (uint32_t i = 0; i < n && *budget > 0; i++) {
            (*budget)--;
            h = hash_combine(h, hash_child(container_ref(v, i), cmp_type, budget, depth + 1));
        }
        return h;
    }
    if (vis_bytes(v)) {
        Bytevector *bv = as_bytes(v);
        return hash_bytes(bv->data, bv->len);
    }
    if (vis_f64vec(v)) {
        F64Vec *fv = as_f64v(v);
        return hash_bytes(fv->data, fv->len * sizeof(double));
    }
    /* Symbolic (CAS) expression trees: scm_equal delegates to sx_equal, a
     * much larger subsystem with its own node-equality rules (canonical
     * ordering, etc.) — not given a matching structural hash here. Falls
     * back to identity hashing, a known, narrow gap: two sx_equal-but-
     * distinct-allocation symbolic expressions used as SET_CMP_EQUAL keys
     * may not find each other. Not hit by any use of val_hash elsewhere in
     * the codebase today (sets/hash-tables of raw symbolic expressions
     * aren't a normal usage pattern), flagged rather than silently left. */
    return hash_u64((uint64_t)v);
}

uint32_t val_hash(val_t v, int cmp_type) {
    long budget = HASH_BUDGET;
    return hash_walk(v, cmp_type, &budget, 0);
}

/* ---- Open-addressing hash set ---- */

#define EMPTY_SLOT  V_UNDEF
#define DEAD_SLOT   V_EOF   /* tombstone */
#define LOAD_NUM    3
#define LOAD_DEN    4       /* max 75% load */

static bool slot_matches(val_t a, val_t b, int cmp) {
    if (cmp == SET_CMP_EQ)    return scm_eq(a, b);
    if (cmp == SET_CMP_EQV)   return scm_eqv(a, b);
    return scm_equal(a, b);
}

/* Rehash target: grow when live entries fill at least half the table;
 * otherwise (mostly tombstones) rebuild at the same capacity, which just
 * drops the tombstones. */
static uint32_t rehash_cap(uint32_t cap, uint32_t live) {
    if (cap == 0) return 16;
    return (live * 2 >= cap) ? cap * 2 : cap;
}

static void set_rehash(Set *s) {
    uint32_t new_cap = rehash_cap(s->cap, s->size);
    val_t *new_bkt   = (val_t *)gc_alloc(new_cap * sizeof(val_t));
    for (uint32_t i = 0; i < new_cap; i++) new_bkt[i] = EMPTY_SLOT;
    uint32_t mask = new_cap - 1;
    for (uint32_t i = 0; i < s->cap; i++) {
        val_t e = s->buckets[i];
        if (e == EMPTY_SLOT || e == DEAD_SLOT) continue;
        uint32_t idx = val_hash(e, s->cmp) & mask;
        while (new_bkt[idx] != EMPTY_SLOT) idx = (idx + 1) & mask;
        gc_wb_slot(&new_bkt[idx], e);
    }
    GC_WB_PTR(s, buckets, new_bkt);
    s->cap = new_cap;
    s->used = s->size;
}

val_t set_make(int cmp_type) {
    Set *s = CURRY_NEW(Set);
    s->hdr.type=T_SET; s->hdr.flags=0;
    s->size=0; s->used=0; s->cap=0; s->buckets=NULL; s->cmp=cmp_type; s->lock=0;
    set_rehash(s);
    return vptr(s);
}

/* The probe loops below run with the table's lock held. */
static bool set_find_locked(Set *s, val_t elem, uint32_t h) {
    uint32_t mask = s->cap - 1;
    uint32_t idx  = h & mask;
    while (1) {
        val_t e = s->buckets[idx];
        if (e == EMPTY_SLOT) return false;
        if (e != DEAD_SLOT && slot_matches(e, elem, s->cmp)) return true;
        idx = (idx + 1) & mask;
    }
}

bool set_member(val_t sv, val_t elem) {
    Set *s = checked_set(sv, "set-member?");
    uint32_t h = val_hash(elem, s->cmp);
    table_lock(&s->lock);
    bool found = set_find_locked(s, elem, h);
    table_unlock(&s->lock);
    return found;
}

void set_add_mut(val_t sv, val_t elem) {
    Set *s = checked_set(sv, "set-add!");
    uint32_t h = val_hash(elem, s->cmp);
    table_lock(&s->lock);
    if (set_find_locked(s, elem, h)) { table_unlock(&s->lock); return; }
    if (s->used * LOAD_DEN >= s->cap * LOAD_NUM) set_rehash(s);
    uint32_t mask = s->cap - 1;
    uint32_t idx  = h & mask;
    while (s->buckets[idx] != EMPTY_SLOT && s->buckets[idx] != DEAD_SLOT)
        idx = (idx + 1) & mask;
    if (s->buckets[idx] == EMPTY_SLOT) s->used++;
    gc_wb_slot(&s->buckets[idx], elem);
    s->size++;
    table_unlock(&s->lock);
}

void set_delete_mut(val_t sv, val_t elem) {
    Set *s = checked_set(sv, "set-delete!");
    uint32_t h = val_hash(elem, s->cmp);
    table_lock(&s->lock);
    uint32_t mask = s->cap - 1;
    uint32_t idx  = h & mask;
    while (1) {
        val_t e = s->buckets[idx];
        if (e == EMPTY_SLOT) break;
        if (e != DEAD_SLOT && slot_matches(e, elem, s->cmp)) {
            gc_wb_slot(&s->buckets[idx], DEAD_SLOT);
            s->size--;
            break;
        }
        idx = (idx + 1) & mask;
    }
    table_unlock(&s->lock);
}

val_t set_add(val_t sv, val_t elem) {
    /* Copy and add */
    val_t nv = set_make(checked_set(sv, "set-add")->cmp);
    for (val_t l = set_to_list(sv); vis_pair(l); l = vcdr(l)) set_add_mut(nv, vcar(l));
    set_add_mut(nv, elem);
    return nv;
}

val_t set_to_list(val_t sv) {
    Set *s = checked_set(sv, "set->list");
    val_t lst = V_NIL;
    table_lock(&s->lock);
    for (uint32_t i = 0; i < s->cap; i++) {
        val_t e = s->buckets[i];
        if (e == EMPTY_SLOT || e == DEAD_SLOT) continue;
        Pair *p = CURRY_NEW_PAIR();
        p->car=e; p->cdr=lst;
        lst = vptr(p);
    }
    table_unlock(&s->lock);
    return lst;
}

val_t list_to_set(val_t lst, int cmp_type) {
    val_t s = set_make(cmp_type);
    while (vis_pair(lst)) { set_add_mut(s, vcar(lst)); lst = vcdr(lst); }
    return s;
}

uint32_t set_size(val_t sv) { return __atomic_load_n(&checked_set(sv, "set-size")->size, __ATOMIC_RELAXED); }

val_t set_union(val_t a, val_t b) {
    val_t r = set_make(checked_set(a, "set-union")->cmp);
    val_t la = set_to_list(a), lb = set_to_list(b);
    while (vis_pair(la)) { set_add_mut(r, vcar(la)); la = vcdr(la); }
    while (vis_pair(lb)) { set_add_mut(r, vcar(lb)); lb = vcdr(lb); }
    return r;
}

val_t set_intersection(val_t a, val_t b) {
    val_t r = set_make(checked_set(a, "set-intersection")->cmp);
    checked_set(b, "set-intersection");
    val_t la = set_to_list(a);
    while (vis_pair(la)) { if (set_member(b, vcar(la))) set_add_mut(r, vcar(la)); la = vcdr(la); }
    return r;
}

val_t set_difference(val_t a, val_t b) {
    val_t r = set_make(checked_set(a, "set-difference")->cmp);
    checked_set(b, "set-difference");
    val_t la = set_to_list(a);
    while (vis_pair(la)) { if (!set_member(b, vcar(la))) set_add_mut(r, vcar(la)); la = vcdr(la); }
    return r;
}

bool set_subset(val_t a, val_t b) {
    /* checked_set(a, ...) happens transitively via set_to_list(a) below, but
     * b is only ever touched inside the loop via set_member(b, ...) -- if a
     * is a valid EMPTY set, that loop body never runs, so b's type was never
     * validated at all (confirmed: (set-subset? (make-set) 42) silently
     * returned #t instead of raising). Check both explicitly up front. */
    checked_set(a, "set-subset?");
    checked_set(b, "set-subset?");
    val_t la = set_to_list(a);
    while (vis_pair(la)) { if (!set_member(b, vcar(la))) return false; la = vcdr(la); }
    return true;
}

bool set_equal(val_t a, val_t b) {
    return set_size(a) == set_size(b) && set_subset(a, b);
}

val_t set_copy(val_t sv) {
    return list_to_set(set_to_list(sv), checked_set(sv, "set-copy")->cmp);
}

val_t set_sym_diff(val_t a, val_t b) {
    return set_union(set_difference(a, b), set_difference(b, a));
}

/* ---- Hash table ---- */

static void hash_rehash(Hashtable *h) {
    uint32_t new_cap = rehash_cap(h->cap, h->size);
    val_t *nk = (val_t *)gc_alloc(new_cap * sizeof(val_t));
    val_t *nv = (val_t *)gc_alloc(new_cap * sizeof(val_t));
    for (uint32_t i = 0; i < new_cap; i++) { gc_wb_slot(&nk[i], EMPTY_SLOT); gc_wb_slot(&nv[i], V_VOID); }
    uint32_t mask = new_cap - 1;
    for (uint32_t i = 0; i < h->cap; i++) {
        if (h->keys[i] == EMPTY_SLOT || h->keys[i] == DEAD_SLOT) continue;
        uint32_t idx = val_hash(h->keys[i], h->cmp) & mask;
        while (nk[idx] != EMPTY_SLOT) idx = (idx + 1) & mask;
        gc_wb_slot(&nk[idx], h->keys[i]); gc_wb_slot(&nv[idx], h->vals[i]);
    }
    GC_WB_PTR(h, keys, nk); GC_WB_PTR(h, vals, nv); h->cap = new_cap;
    h->used = h->size;
}

val_t hash_make(int cmp_type) {
    Hashtable *h = CURRY_NEW(Hashtable);
    h->hdr.type=T_HASHTABLE; h->hdr.flags=0;
    h->size=0; h->used=0; h->cap=0; h->keys=NULL; h->vals=NULL; h->cmp=cmp_type; h->lock=0;
    hash_rehash(h);
    return vptr(h);
}

void hash_set(val_t hv, val_t key, val_t val) {
    Hashtable *h = as_hash(hv);
    uint32_t hc = val_hash(key, h->cmp);
    table_lock(&h->lock);
    if (h->used * LOAD_DEN >= h->cap * LOAD_NUM) hash_rehash(h);
    uint32_t mask = h->cap - 1;
    uint32_t idx  = hc & mask;
    /* Walk the whole probe chain (to the first EMPTY slot) looking for the
     * key, remembering the first tombstone: the key may live past a
     * tombstone, and only if it is absent may the tombstone be reused. */
    bool have_dead = false;
    uint32_t dead_idx = 0;
    while (h->keys[idx] != EMPTY_SLOT) {
        if (h->keys[idx] == DEAD_SLOT) {
            if (!have_dead) { have_dead = true; dead_idx = idx; }
        } else if (slot_matches(h->keys[idx], key, h->cmp)) {
            gc_wb_slot(&h->vals[idx], val);
            table_unlock(&h->lock);
            return;
        }
        idx = (idx + 1) & mask;
    }
    if (have_dead) idx = dead_idx; else h->used++;
    gc_wb_slot(&h->keys[idx], key); gc_wb_slot(&h->vals[idx], val); h->size++;
    table_unlock(&h->lock);
}

val_t hash_ref(val_t hv, val_t key, val_t def) {
    Hashtable *h = as_hash(hv);
    uint32_t hc = val_hash(key, h->cmp);
    table_lock(&h->lock);
    uint32_t mask = h->cap - 1;
    uint32_t idx  = hc & mask;
    val_t r = def;
    while (h->keys[idx] != EMPTY_SLOT) {
        if (h->keys[idx] != DEAD_SLOT && slot_matches(h->keys[idx], key, h->cmp)) {
            r = h->vals[idx];
            break;
        }
        idx = (idx + 1) & mask;
    }
    table_unlock(&h->lock);
    return r;
}

bool hash_has(val_t hv, val_t key) {
    return hash_ref(hv, key, V_UNDEF) != V_UNDEF;
}

void hash_delete(val_t hv, val_t key) {
    Hashtable *h = as_hash(hv);
    uint32_t hc = val_hash(key, h->cmp);
    table_lock(&h->lock);
    uint32_t mask = h->cap - 1;
    uint32_t idx  = hc & mask;
    while (h->keys[idx] != EMPTY_SLOT) {
        if (h->keys[idx] != DEAD_SLOT && slot_matches(h->keys[idx], key, h->cmp)) {
            gc_wb_slot(&h->keys[idx], DEAD_SLOT); h->size--;
            break;
        }
        idx = (idx + 1) & mask;
    }
    table_unlock(&h->lock);
}

/* One pass over the live entries under the lock; what to put in the list is
 * chosen by `what`: 0 = (key . value) pairs, 1 = keys, 2 = values. */
static val_t hash_list(val_t hv, int what) {
    Hashtable *h = as_hash(hv);
    val_t lst = V_NIL;
    table_lock(&h->lock);
    for (uint32_t i = 0; i < h->cap; i++) {
        if (h->keys[i]==EMPTY_SLOT || h->keys[i]==DEAD_SLOT) continue;
        val_t item;
        if (what == 0) {
            Pair *pair = CURRY_NEW_PAIR(); 
            pair->car=h->keys[i]; pair->cdr=h->vals[i];
            item = vptr(pair);
        } else {
            item = what == 1 ? h->keys[i] : h->vals[i];
        }
        Pair *cons = CURRY_NEW_PAIR(); 
        cons->car=item; cons->cdr=lst;
        lst = vptr(cons);
    }
    table_unlock(&h->lock);
    return lst;
}

val_t hash_to_alist(val_t hv) { return hash_list(hv, 0); }
val_t hash_keys(val_t hv)     { return hash_list(hv, 1); }
val_t hash_values(val_t hv)   { return hash_list(hv, 2); }

uint32_t hash_size(val_t hv) { return __atomic_load_n(&as_hash(hv)->size, __ATOMIC_RELAXED); }
