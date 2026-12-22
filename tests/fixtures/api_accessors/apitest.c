/* Test module for #762: each function passes its arguments straight to one
 * accessor of the module API, with no checks of its own, as a careless module
 * would. With the accessors checking, a wrong argument raises an error that
 * names the accessor; before, it crashed curry or read the wrong memory. */
#include "curry.h"

static curry_val f_car(int ac, curry_val *av, void *ud) { (void)ac; (void)ud; return curry_car(av[0]); }
static curry_val f_cdr(int ac, curry_val *av, void *ud) { (void)ac; (void)ud; return curry_cdr(av[0]); }
static curry_val f_fixnum(int ac, curry_val *av, void *ud) { (void)ac; (void)ud; return curry_make_fixnum(curry_fixnum(av[0])); }
static curry_val f_float(int ac, curry_val *av, void *ud) { (void)ac; (void)ud; return curry_make_float(curry_float(av[0])); }
static curry_val f_char(int ac, curry_val *av, void *ud) { (void)ac; (void)ud; return curry_make_fixnum(curry_char(av[0])); }
static curry_val f_string(int ac, curry_val *av, void *ud) { (void)ac; (void)ud; return curry_make_string(curry_string(av[0])); }
/* #754: the bytes and the length from one call, returned as (length . first-byte). */
static curry_val f_string_view(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    uint32_t n;
    const char *s = curry_string_view(av[0], &n);
    return curry_make_pair(curry_make_fixnum(n), curry_make_fixnum(n ? (unsigned char)s[0] : -1));
}
static curry_val f_string_length(int ac, curry_val *av, void *ud) { (void)ac; (void)ud; return curry_make_fixnum(curry_string_length(av[0])); }
static curry_val f_symbol(int ac, curry_val *av, void *ud) { (void)ac; (void)ud; return curry_make_string(curry_symbol(av[0])); }
static curry_val f_vector_ref(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud; return curry_vector_ref(av[0], (uint32_t)curry_fixnum(av[1]));
}
static curry_val f_vector_set(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud; curry_vector_set(av[0], (uint32_t)curry_fixnum(av[1]), av[2]); return curry_void();
}
static curry_val f_vector_length(int ac, curry_val *av, void *ud) { (void)ac; (void)ud; return curry_make_fixnum(curry_vector_length(av[0])); }
static curry_val f_bytevector_ref(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud; return curry_make_fixnum(curry_bytevector_ref(av[0], (uint32_t)curry_fixnum(av[1])));
}
static curry_val f_bytevector_set(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud; curry_bytevector_set(av[0], (uint32_t)curry_fixnum(av[1]), (uint8_t)curry_fixnum(av[2])); return curry_void();
}
static curry_val f_bytevector_length(int ac, curry_val *av, void *ud) { (void)ac; (void)ud; return curry_make_fixnum(curry_bytevector_length(av[0])); }
static curry_val f_bytevector_data(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud; return curry_make_fixnum(curry_bytevector_data(av[0])[0]);
}
/* The unchecked forms on correct arguments: same results. */
static curry_val f_car_unchecked(int ac, curry_val *av, void *ud) { (void)ac; (void)ud; return curry_car_unchecked(av[0]); }
static curry_val f_vector_ref_unchecked(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud; return curry_vector_ref_unchecked(av[0], (uint32_t)curry_fixnum_unchecked(av[1]));
}

void curry_module_init(CurryVM *vm) {
    curry_define_fn(vm, "api-car", f_car, 1, 1, NULL);
    curry_define_fn(vm, "api-cdr", f_cdr, 1, 1, NULL);
    curry_define_fn(vm, "api-fixnum", f_fixnum, 1, 1, NULL);
    curry_define_fn(vm, "api-float", f_float, 1, 1, NULL);
    curry_define_fn(vm, "api-char", f_char, 1, 1, NULL);
    curry_define_fn(vm, "api-string", f_string, 1, 1, NULL);
    curry_define_fn(vm, "api-string-length", f_string_length, 1, 1, NULL);
    curry_define_fn(vm, "api-string-view", f_string_view, 1, 1, NULL);
    curry_define_fn(vm, "api-symbol", f_symbol, 1, 1, NULL);
    curry_define_fn(vm, "api-vector-ref", f_vector_ref, 2, 2, NULL);
    curry_define_fn(vm, "api-vector-set", f_vector_set, 3, 3, NULL);
    curry_define_fn(vm, "api-vector-length", f_vector_length, 1, 1, NULL);
    curry_define_fn(vm, "api-bytevector-ref", f_bytevector_ref, 2, 2, NULL);
    curry_define_fn(vm, "api-bytevector-set", f_bytevector_set, 3, 3, NULL);
    curry_define_fn(vm, "api-bytevector-length", f_bytevector_length, 1, 1, NULL);
    curry_define_fn(vm, "api-bytevector-data", f_bytevector_data, 1, 1, NULL);
    curry_define_fn(vm, "api-car-unchecked", f_car_unchecked, 1, 1, NULL);
    curry_define_fn(vm, "api-vector-ref-unchecked", f_vector_ref_unchecked, 2, 2, NULL);
}
