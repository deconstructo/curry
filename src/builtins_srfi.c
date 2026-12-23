/*
 * builtins_srfi.c: builtins from SRFIs that R7RS-large has not adopted.
 *
 * A SRFI adopted by R7RS-large goes in builtins_r7rs.c instead. Each
 * procedure names its SRFI. See the list of files in builtins.h.
 */
#include "builtins_internal.h"
#include "gc.h"

/* xoshiro256+ PRNG state — global, seeded lazily. Curry has real OS-thread
   actors that can all call random-real/random-integer concurrently, so
   every access to rng_s/rng_seeded below goes through rng_mutex — found
   as a genuine data race (no prior synchronization at all) while adding
   deterministic seeding for (curry gillespie)'s test suite, whose whole
   multi-cell design is "each cell is an actor drawing its own random
   waiting times" -- exactly the scenario that would have hit this hardest. */
static uint64_t rng_s[4] = { 0x123456789abcdef0ULL, 0xdeadbeefcafeULL,
                              0x0123456789ULL,        0xfedcba9876543210ULL };

static bool rng_seeded = false;

static pthread_mutex_t rng_mutex = PTHREAD_MUTEX_INITIALIZER;

static uint64_t rng_rotl(const uint64_t x, int k) {
    return (x << k) | (x >> (64 - k));
}

/* Caller must hold rng_mutex. */
static uint64_t rng_next_locked(void) {
    const uint64_t result = rng_s[0] + rng_s[3];
    const uint64_t t = rng_s[1] << 17;
    rng_s[2] ^= rng_s[0]; rng_s[3] ^= rng_s[1];
    rng_s[1] ^= rng_s[2]; rng_s[0] ^= rng_s[3];
    rng_s[2] ^= t;
    rng_s[3] = rng_rotl(rng_s[3], 45);
    return result;
}

/* Caller must hold rng_mutex. */
static void rng_seed_from_os_locked(void) {
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) {
        (void)fread(rng_s, sizeof(rng_s), 1, f);
        fclose(f);
    } else {
        uint64_t t = (uint64_t)time(NULL);
        rng_s[0] ^= t; rng_s[1] ^= t * 6364136223846793005ULL;
        rng_s[2] ^= ~t; rng_s[3] ^= t ^ (t >> 33);
    }
    rng_seeded = true;
}

/* splitmix64 -- used only to expand a small integer seed into four
   well-mixed 64-bit words for xoshiro256+'s state, same construction
   xoshiro's own reference implementation recommends for seeding from a
   single small value. Caller must hold rng_mutex. */
static uint64_t rng_splitmix64_locked(uint64_t *state) {
    uint64_t z = (*state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/* Caller must hold rng_mutex. */
static void rng_seed_deterministic_locked(uint64_t i, uint64_t j) {
    uint64_t sm_state = i ^ (j * 0x9E3779B97F4A7C15ULL);
    for (int k = 0; k < 4; k++) rng_s[k] = rng_splitmix64_locked(&sm_state);
    rng_seeded = true;
}

static val_t prim_random_real(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    pthread_mutex_lock(&rng_mutex);
    if (!rng_seeded) rng_seed_from_os_locked();
    uint64_t bits = (rng_next_locked() >> 11) | 0x3FF0000000000000ULL;
    pthread_mutex_unlock(&rng_mutex);
    double d;
    memcpy(&d, &bits, sizeof(d));
    return num_make_float(d - 1.0);
}

/* random-source-randomize! -- reseed unpredictably from the OS. */
static val_t prim_random_seed(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    pthread_mutex_lock(&rng_mutex);
    rng_seed_from_os_locked();
    pthread_mutex_unlock(&rng_mutex);
    return V_VOID;
}

/* random-source-pseudo-randomize! source i j -- SRFI-27's deterministic
   reseed: the same (i, j) always produces the same subsequent sequence.
   Previously bound to the same prim_random_seed as the line above, so it
   silently reseeded from the OS instead -- every value it claimed to make
   reproducible was actually still random. */
static val_t prim_random_pseudo_seed(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    uint64_t i = (uint64_t)(int64_t)vunfix(av[1]);
    uint64_t j = (uint64_t)(int64_t)vunfix(av[2]);
    pthread_mutex_lock(&rng_mutex);
    rng_seed_deterministic_locked(i, j);
    pthread_mutex_unlock(&rng_mutex);
    return V_VOID;
}

static val_t prim_make_random_source(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    return sym_intern_cstr("default-random-source");
}

static val_t prim_random_source_p(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    return vis_symbol(av[0]) ? V_TRUE : V_FALSE;
}

/* random-source-state-ref source -- SRFI 27 leaves the state object's
   representation entirely up to the implementation (it's opaque, only
   meant to round-trip through random-source-state-set!); a 4-element
   list of exact integers, one per xoshiro256+ state word, is as good a
   choice as any. Each word is reinterpreted as a signed int64 for
   num_make_bignum_i (which itself falls back to a plain fixnum when the
   value fits, in_fixnum_range) -- decoding does the reverse
   reinterpretation via num_to_long, so the round-trip preserves the
   exact original bit pattern regardless of whether a given word's top
   bit happens to be set. */
static val_t prim_random_source_state_ref(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    val_t words[4];
    pthread_mutex_lock(&rng_mutex);
    for (int i = 0; i < 4; i++) words[i] = num_make_bignum_i((long)(int64_t)rng_s[i]);
    pthread_mutex_unlock(&rng_mutex);
    val_t lst = V_NIL;
    for (int i = 3; i >= 0; i--) lst = scm_cons(words[i], lst);
    return lst;
}

static val_t prim_random_source_state_set(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t lst = av[1];
    uint64_t words[4];
    for (int i = 0; i < 4; i++) {
        if (!vis_pair(lst)) scm_raise(V_FALSE, "random-source-state-set!: state list too short");
        words[i] = (uint64_t)(int64_t)num_to_long(vcar(lst));
        lst = vcdr(lst);
    }
    pthread_mutex_lock(&rng_mutex);
    for (int i = 0; i < 4; i++) rng_s[i] = words[i];
    rng_seeded = true;
    pthread_mutex_unlock(&rng_mutex);
    return V_VOID;
}

static val_t prim_random_source_to_real(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    return env_lookup(GLOBAL_ENV, sym_intern_cstr("random-real"));
}

/* random-source->random-integer -- SRFI 27 says this returns a procedure
   of one argument n producing an integer in [0, n). Previously bound to
   the same prim_random_source_to_real above, so it returned the
   random-real generator instead -- calling the result with an integer
   bound would have applied random-real (which takes zero arguments) to
   one argument and raised an arity error, rather than ever producing an
   integer. */
static val_t prim_random_source_to_integer(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    return env_lookup(GLOBAL_ENV, sym_intern_cstr("random-integer"));
}

static val_t prim_random_integer(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_fixnum(av[0]) && !vis_bignum(av[0]))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "random-integer: not an exact integer");
    if (!num_is_positive(av[0])) return vfix(0);
    /* A fixnum: one draw. A bignum: 64 bits more than it has, so that no result is
     * noticeably more likely than another. */
    size_t words = vis_fixnum(av[0]) ? 1 : mpz_sizeinbase(as_big(av[0])->z, 2) / 64 + 2;
    uint64_t one, *r = words == 1 ? &one : gc_alloc_atomic(words * sizeof *r);
    pthread_mutex_lock(&rng_mutex);
    if (!rng_seeded) rng_seed_from_os_locked();
    for (size_t i = 0; i < words; i++) r[i] = rng_next_locked();
    pthread_mutex_unlock(&rng_mutex);
    if (words == 1) return vfix((intptr_t)(one % (uint64_t)vunfix(av[0])));
    mpz_t z;
    mpz_init(z);
    mpz_import(z, words, -1, sizeof *r, 0, 0, r);
    mpz_mod(z, z, as_big(av[0])->z);
    val_t v = make_big_from_mpz(z);
    mpz_clear(z);
    return v;
}

void builtins_srfi_register(val_t env) {
    /* SRFI 27, sources of random bits. random-source->random-real and
     * random-source->random-integer are curry's additions; SRFI 27 has
     * random-source-make-reals and random-source-make-integers. */
    DEF("random-real",                    prim_random_real,           0,0);
    DEF("random-integer",                 prim_random_integer,        1,1);
    DEF("make-random-source",             prim_make_random_source,    0,0);
    DEF("random-source?",                 prim_random_source_p,       1,1);
    DEF("random-source-state-ref",        prim_random_source_state_ref, 1,1);
    DEF("random-source-state-set!",       prim_random_source_state_set, 2,2);
    DEF("random-source-randomize!",       prim_random_seed,           1,1);
    DEF("random-source-pseudo-randomize!",prim_random_pseudo_seed,    3,3);
    DEF("random-source->random-real",     prim_random_source_to_real, 1,1);
    DEF("random-source->random-integer",  prim_random_source_to_integer, 1,1);
}
