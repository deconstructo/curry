/*
 * builtins_r7rs.c: builtins from R7RS-large that are not in R7RS-small.
 *
 * R7RS-large adopts SRFIs in editions (Red 2016, Tangerine 2019). Each
 * procedure here names its SRFI, its R7RS-large library and the edition.
 * R7RS-small builtins are in builtins.c; see the list of files in builtins.h.
 */
#include "builtins_internal.h"

/* Bitwise */
static val_t prim_bitand(int ac, val_t *av, void *ud) {(void)ud; val_t r=ac?av[0]:vfix(-1); for(int i=1;i<ac;i++) r=num_bitand(r,av[i]); return r;}

static val_t prim_bitior(int ac, val_t *av, void *ud) {(void)ud; val_t r=vfix(0); for(int i=0;i<ac;i++) r=num_bitor(r,av[i]); return r;}

static val_t prim_bitxor(int ac, val_t *av, void *ud) {(void)ud; val_t r=vfix(0); for(int i=0;i<ac;i++) r=num_bitxor(r,av[i]); return r;}

static val_t prim_bitnot(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_bitnot(av[0]);}

void bits_need_int(val_t v, const char *who) {
    if (!vis_fixnum(v) && !vis_bignum(v))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not an exact integer", who);
}

/* A count that does not fit an int is not passed on truncated (#744). Shifting right that far
 * leaves only the sign; shifting a nonzero value left that far cannot be represented. */
val_t bits_arith_shift(val_t x, val_t n, const char *who) {
    if (!vis_fixnum(n) && !vis_bignum(n))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: count must be an exact integer", who);
    if (vis_fixnum(n) && vunfix(n) >= -INT_MAX && vunfix(n) <= INT_MAX)
        return num_shl(x, (int)vunfix(n));
    bits_need_int(x, who);
    if (num_is_negative(n)) return vfix(num_is_negative(x) ? -1 : 0);
    if (num_is_zero(x)) return vfix(0);
    scm_raise_code(EC_INDEX_OUT_OF_RANGE, "%s: result too large", who);
}

static val_t prim_shl(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    return bits_arith_shift(av[0], av[1], "arithmetic-shift");
}

static val_t prim_bit_count(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    bits_need_int(av[0], "bit-count");
    return num_bit_count(av[0]);
}

static val_t prim_integer_length(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    bits_need_int(av[0], "integer-length");
    return num_integer_length(av[0]);
}

static val_t prim_filter(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud; val_t pred=av[0], lst=av[1], r=V_NIL;
    scm_check_list_arg("filter", lst);
    while(vis_pair(lst)) { if(vis_true(apply(pred,scm_cons(vcar(lst),V_NIL)))) r=scm_cons(vcar(lst),r); lst=vcdr(lst); }
    return scm_reverse(r);
}

static val_t prim_fold_right(int ac, val_t *av, void *ud) {
    /* fold-right: (proc element acc), last element first. Walks a reversed
     * copy of the list in a loop: one C call per element, with no stack
     * check, was a segmentation fault on a long list (#418). */
    (void)ac;(void)ud; val_t proc=av[0], acc=av[1];
    scm_check_list_arg("fold-right", av[2]);
    for (val_t r = scm_reverse(av[2]); vis_pair(r); r = vcdr(r))
        acc = apply(proc, scm_cons(vcar(r), scm_cons(acc, V_NIL)));
    return acc;
}

void builtins_r7rs_register(val_t env) {
    /* SRFI 151, (scheme bitwise), Tangerine edition; bitwise-ior is also
     * R6RS and SRFI 60. */
    DEF("bitwise-and",prim_bitand,0,-1); DEF("bitwise-ior",prim_bitior,0,-1);
    DEF("bitwise-xor",prim_bitxor,0,-1); DEF("bitwise-not",prim_bitnot,1,1);
    DEF("arithmetic-shift",prim_shl,2,2);
    DEF("bit-count",prim_bit_count,1,1); DEF("integer-length",prim_integer_length,1,1);
    /* The rest of SRFI 151 is a Scheme library: lib/curry/modules/srfi/151.sld. */
    /* bitwise-or: curry's old name for bitwise-ior, which no standard uses.
     * Deprecated in the release after 1.42.0; removed in the one after that.
     * Bound to the same procedure, so eq? and procedure-name see one. */
    env_define(env, sym_intern_cstr("bitwise-or"), env_lookup(env, sym_intern_cstr("bitwise-ior")));

    /* SRFI 1, (scheme list), Red edition. fold-right takes one list only;
     * SRFI 1 allows several. */
    DEF("filter",prim_filter,2,2); DEF("fold-right",prim_fold_right,3,3);
}
