/*
 * curry_json — JSON encode/decode module for Curry Scheme.
 *
 * Scheme API:
 *   (json-parse string)         -> Scheme value
 *   (json-stringify value)      -> string
 *   (json-read port)            -> Scheme value
 *   (json-write value port)     -> unspecified
 *   (json-load-file path)       -> Scheme value
 *   (json-dump-file value path) -> unspecified
 *
 * json-read/json-write go through curry_port_read_byte/
 * curry_port_write_string (include/curry.h) so they work on any port —
 * string, bytevector, or file. json-load-file/json-dump-file use plain
 * fopen/fread/fwrite/fclose directly rather than the port API, so the file
 * is flushed and closed deterministically on return, not whenever the
 * port's GC finalizer happens to run.
 *
 * Mapping:
 *   JSON null        -> #f  (or (json-null) sentinel — configurable)
 *   JSON true/false  -> #t / #f
 *   JSON number      -> exact or inexact number
 *   JSON string      -> Scheme string
 *   JSON array       -> vector
 *   JSON object      -> hash-table (string keys)
 */

#include <curry.h>
#include "numeric.h"   /* num_flonum_to_shortest_cstr, num_is_real */
#include "reader.h"    /* parse_number */
#include "eval.h"      /* c_stack_exhausted */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <math.h>

/* The reader is shared with (curry mcp), (curry lsp) and (curry graphql)
 * (#790, #806); this module gives it exact integers of any size and stops it
 * before the C stack is used up. */
#define JR_PARSE_INTEGER(text) json_integer(text)
#define JR_STACK_EXHAUSTED()   c_stack_exhausted()
static curry_val json_integer(const char *text);
#include "../common/json_reader.h"

/* parse_number returns a fixnum or, past 62 bits, a bignum. atol saturated at
 * LONG_MAX and curry_make_fixnum wrapped a value that does not fit a fixnum,
 * so 12345678901234567890 once read back as -1. */
static curry_val json_integer(const char *text) {
    curry_val v = parse_number(text, 10, false, false);
    return v == V_FALSE ? curry_make_fixnum(0) : v;
}

/* Both the reader and the writer recurse once per level of nesting. */
#define JSON_MAX_DEPTH 10000

/* ---- Writer ----
 * Errors are recorded and unwound by hand, not raised from inside: the callers
 * hold malloc'd buffers. */

typedef struct {
    char  *buf;
    size_t len, cap;
    int    depth;
    const char *err;
    curry_val *path;      /* the containers being written, outermost first */
    int        path_len, path_cap;
} Out;

static void out_fail(Out *o, const char *what) { if (!o->err) o->err = what; }

static void out_reserve(Out *o, size_t more) {
    if (o->err) return;
    if (o->len + more + 1 <= o->cap) return;
    size_t ncap = o->cap * 2;
    while (ncap < o->len + more + 1) ncap *= 2;
    char *nb = (char *)realloc(o->buf, ncap);
    if (!nb) { out_fail(o, "out of memory"); return; }
    o->buf = nb; o->cap = ncap;
}
static void out_char(Out *o, char c) {
    out_reserve(o, 1);
    if (!o->err) o->buf[o->len++] = c;
}
static void out_bytes(Out *o, const char *s, size_t n) {
    out_reserve(o, n);
    if (!o->err) { memcpy(o->buf + o->len, s, n); o->len += n; }
}
static void out_str(Out *o, const char *s) { out_bytes(o, s, strlen(s)); }

/* A proper list where every element is a (key . val) pair whose key is
 * a string or symbol -- the shape json-parse produces for a JSON
 * object. "Is the element a pair" alone is NOT sufficient: in Scheme a plain
 * 2+-element list like (1 2) is itself a pair (1 . (2 . ())), so a list-of-lists
 * such as ((1 2) (3 4)) would otherwise misclassify as an alist and
 * stringify as {1:[2],3:[4]} instead of [[1,2],[3,4]]. Requiring a
 * string/symbol key is what actually distinguishes a genuine
 * association from an ordinary nested list. */
static bool looks_like_alist(curry_val v) {
    while (curry_is_pair(v)) {   /* the caller has checked for a cycle */
        curry_val kv = curry_car(v);
        if (!curry_is_pair(kv)) return false;
        curry_val key = curry_car(kv);
        if (!curry_is_string(key) && !curry_is_symbol(key)) return false;
        v = curry_cdr(v);
    }
    return curry_is_nil(v);
}

/* The text of a string as a JSON string: the quote, the backslash and every
 * control character below U+0020 escaped (RFC 8259 7). */
static void write_json_string(const char *s, size_t n, Out *o) {
    static const char hex[] = "0123456789abcdef";
    out_char(o, '"');
    for (size_t i = 0; i < n && !o->err; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"':  out_str(o, "\\\""); break;
        case '\\': out_str(o, "\\\\"); break;
        case '\n': out_str(o, "\\n");  break;
        case '\r': out_str(o, "\\r");  break;
        case '\t': out_str(o, "\\t");  break;
        case '\b': out_str(o, "\\b");  break;
        case '\f': out_str(o, "\\f");  break;
        default:
            if (c < 0x20) {
                char esc[7] = { '\\', 'u', '0', '0', hex[c >> 4], hex[c & 15], 0 };
                out_str(o, esc);
            } else {
                out_char(o, (char)c);
            }
        }
    }
    out_char(o, '"');
}

/* Is the cdr chain of v a loop? */
static bool cdr_circular(curry_val v) {
    curry_val slow = v;
    bool step = false;
    while (curry_is_pair(v)) {
        v = curry_cdr(v);
        if (step) slow = curry_cdr(slow);
        step = !step;
        if (v == slow && curry_is_pair(v)) return true;
    }
    return false;
}

/* A container is entered once: if it is already one of those being written,
 * the value reaches itself through a car or a vector element. The depth limit
 * alone only ended that after a long time and much memory (12 s for a list of
 * 20,000 elements, #790). */
static bool out_enter(Out *o, curry_val v) {
    if (o->depth >= JSON_MAX_DEPTH || c_stack_exhausted()) { out_fail(o, "nested too deeply"); return false; }
    for (int i = 0; i < o->path_len; i++)
        if (o->path[i] == v) { out_fail(o, "circular value"); return false; }
    if (o->path_len == o->path_cap) {
        int ncap = o->path_cap ? o->path_cap * 2 : 64;
        curry_val *np = (curry_val *)realloc(o->path, (size_t)ncap * sizeof(curry_val));
        if (!np) { out_fail(o, "out of memory"); return false; }
        o->path = np; o->path_cap = ncap;
    }
    o->path[o->path_len++] = v;
    o->depth++;
    return true;
}
static void out_leave(Out *o) { o->path_len--; o->depth--; }

static void json_write_value(curry_val v, Out *o) {
    char buf[64];
    if (o->err) return;
    if (curry_is_nil(v)) { out_str(o, "null"); return; }
    if (curry_is_bool(v)) { out_str(o, curry_bool(v) ? "true" : "false"); return; }
    if (curry_is_fixnum(v)) { snprintf(buf, sizeof(buf), "%ld", (long)curry_fixnum(v)); out_str(o, buf); return; }
    /* JSON has no spelling for +inf.0, -inf.0 or +nan.0 ("inf"/"nan" are not
     * valid JSON); write null, as JSON.stringify does. */
    if (curry_is_float(v)) {
        double d = curry_float(v);
        if (!isfinite(d)) { out_str(o, "null"); return; }
        /* Shortest text that reads back as the same double; %g keeps only
         * 6 significant digits and silently changes the value. */
        num_flonum_to_shortest_cstr(d, buf, sizeof(buf)); out_str(o, buf); return;
    }
    /* An integer beyond the fixnum range: write every digit, as json-parse
     * reads them back exactly. JSON's grammar has no size limit, but some
     * consumers (JavaScript's JSON.parse) turn a long integer into a double. */
    if (curry_is_number(v) && num_is_integer(v)) {   /* fixnums and floats were handled above */
        out_str(o, curry_string(num_to_string(v, 10)));
        return;
    }
    if (curry_is_number(v)) {
        /* JSON's number is a real: an exact ratio goes to the nearest double,
         * and a complex or other non-real number has no JSON form. It used to be
         * written as its real part, silently. */
        if (!num_is_real(v)) { out_fail(o, "a complex number has no JSON form"); return; }
        double d = curry_number_to_double(v);
        if (!isfinite(d)) { out_str(o, "null"); return; }   /* e.g. a huge bignum */
        num_flonum_to_shortest_cstr(d, buf, sizeof(buf)); out_str(o, buf); return;
    }
    if (curry_is_string(v)) {
        uint32_t n; const char *s = curry_string_view(v, &n);
        write_json_string(s, n, o);
        return;
    }
    /* A symbol used as an alist key serializes as a JSON string key. */
    if (curry_is_symbol(v)) { const char *s = curry_symbol(v); write_json_string(s, strlen(s), o); return; }
    if (curry_is_pair(v) && cdr_circular(v)) { out_fail(o, "circular list"); return; }
    if ((curry_is_vector(v) || curry_is_pair(v)) && !out_enter(o, v)) return;
    if (curry_is_vector(v)) {
        /* Vector -> JSON array */
        uint32_t n = curry_vector_length(v);
        out_char(o, '[');
        for (uint32_t i = 0; i < n && !o->err; i++) {
            if (i) out_char(o, ',');
            json_write_value(curry_vector_ref(v, i), o);
        }
        out_char(o, ']'); out_leave(o); return;
    }
    if (curry_is_pair(v) && !looks_like_alist(v)) {
        /* Plain list -> JSON array, matching how vectors already map to arrays. */
        out_char(o, '[');
        bool first = true;
        while (curry_is_pair(v) && !o->err) {
            if (!first) out_char(o, ',');
            json_write_value(curry_car(v), o);
            first = false;
            v = curry_cdr(v);
        }
        out_char(o, ']'); out_leave(o); return;
    }
    if (curry_is_pair(v)) {
        /* Alist -> JSON object */
        out_char(o, '{');
        bool first = true;
        while (curry_is_pair(v) && !o->err) {
            curry_val kv = curry_car(v);
            if (!first) out_char(o, ',');
            json_write_value(curry_car(kv), o);
            out_char(o, ':');
            json_write_value(curry_cdr(kv), o);
            first = false;
            v = curry_cdr(v);
        }
        out_char(o, '}'); out_leave(o); return;
    }
    out_str(o, "null");
}

/* ---- Primitives ---- */

/* Parse text, then free buf (if not NULL) before raising any error. */
static curry_val parse_text(const char *text, char *buf, const char *who) {
    const char *p = text;
    JsonRd j;
    jr_init(&j, true, curry_make_bool(false), JSON_MAX_DEPTH);
    j.allow_nul = true;   /* Scheme strings keep their length */
    curry_val result = jr_document(&p, &j);
    free(buf);
    if (j.err) curry_error("%s: %s", who, j.err);
    return result;
}

/* v as JSON text, to be freed by the caller; raises if it has no JSON form. */
static char *stringify(curry_val v, size_t *len, const char *who) {
    Out o = { malloc(256), 0, 256, 0, NULL, NULL, 0, 0 };
    if (!o.buf) curry_error("%s: out of memory", who);
    json_write_value(v, &o);
    free(o.path);
    if (o.err) { free(o.buf); curry_error("%s: %s", who, o.err); }
    o.buf[o.len] = '\0';
    *len = o.len;
    return o.buf;
}

static curry_val fn_json_parse(int argc, curry_val *argv, void *ud) {
    (void)ud; (void)argc;
    if (!curry_is_string(argv[0])) curry_error("json-parse: not a string");
    return parse_text(curry_string(argv[0]), NULL, "json-parse");
}

static curry_val fn_json_stringify(int argc, curry_val *argv, void *ud) {
    (void)ud; (void)argc;
    size_t len;
    char *buf = stringify(argv[0], &len, "json-stringify");
    curry_val r = curry_make_string(buf);
    free(buf);
    return r;
}

/* Reads a whole port to a growable buffer via curry_port_read_byte. Used
 * by both json-read and json-load-file's in-memory equivalent — JSON's
 * structure (nested objects/arrays) means json_parse_value needs to look
 * ahead arbitrarily anyway, so there's no genuine incremental-parsing win
 * from feeding it one byte at a time instead of one contiguous buffer. */
static char *slurp_port(curry_val port, size_t *out_len) {
    size_t cap = 256, len = 0;
    char *buf = malloc(cap);
    if (!buf) curry_error("json-read: out of memory");
    int b;
    while ((b = curry_port_read_byte(port)) >= 0) {
        if (len + 2 >= cap) {
            char *nb = realloc(buf, cap * 2);
            if (!nb) { free(buf); curry_error("json-read: out of memory"); }
            buf = nb; cap *= 2;
        }
        buf[len++] = (char)b;
    }
    buf[len] = '\0';
    if (out_len) *out_len = len;
    return buf;
}

static curry_val fn_json_read(int argc, curry_val *argv, void *ud) {
    (void)ud; (void)argc;
    if (!curry_is_port(argv[0])) curry_error("json-read: not a port");
    char *buf = slurp_port(argv[0], NULL);
    return parse_text(buf, buf, "json-read");
}

static curry_val fn_json_write(int argc, curry_val *argv, void *ud) {
    (void)ud; (void)argc;
    if (!curry_is_port(argv[1])) curry_error("json-write: not a port");
    size_t len;
    char *buf = stringify(argv[0], &len, "json-write");
    curry_port_write_string(argv[1], buf);   /* a NUL cannot be inside: the writer escapes it */
    free(buf);
    return curry_void();
}

/* json-load-file/json-dump-file use plain C file I/O rather than the
 * port API — deterministic fopen/fclose on every call, rather than
 * leaving an intermediate port's flush/close timing to whenever its GC
 * finalizer happens to run. */
static curry_val fn_json_load_file(int argc, curry_val *argv, void *ud) {
    (void)ud; (void)argc;
    if (!curry_is_string(argv[0])) curry_error("json-load-file: not a string");
    const char *path = curry_string(argv[0]);
    FILE *fp = fopen(path, "rb");
    if (!fp) curry_error("json-load-file: cannot open '%s'", path);
    size_t cap = 4096, len = 0;
    char *buf = malloc(cap);
    if (!buf) { fclose(fp); curry_error("json-load-file: out of memory"); }
    size_t n;
    while ((n = fread(buf + len, 1, cap - len, fp)) > 0) {
        len += n;
        if (len + 4096 >= cap) {
            char *nb = realloc(buf, cap * 2);
            if (!nb) { free(buf); fclose(fp); curry_error("json-load-file: out of memory"); }
            buf = nb; cap *= 2;
        }
    }
    bool read_failed = ferror(fp) != 0;
    fclose(fp);
    if (read_failed) { free(buf); curry_error("json-load-file: cannot read '%s'", path); }
    buf[len] = '\0';
    return parse_text(buf, buf, "json-load-file");
}

static curry_val fn_json_dump_file(int argc, curry_val *argv, void *ud) {
    (void)ud; (void)argc;
    if (!curry_is_string(argv[1])) curry_error("json-dump-file: not a string");
    const char *path = curry_string(argv[1]);
    /* Build the text first: opening truncates the file, which a value that
     * cannot be written must not do. */
    size_t len;
    char *buf = stringify(argv[0], &len, "json-dump-file");
    FILE *fp = fopen(path, "wb");
    if (!fp) { free(buf); curry_error("json-dump-file: cannot open '%s' for writing", path); }
    /* a short write, or a close that fails to flush, is an error: the file would
     * be cut off and look like JSON that ended early */
    bool ok = fwrite(buf, 1, len, fp) == len;
    if (fclose(fp) != 0) ok = false;
    free(buf);
    if (!ok) curry_error("json-dump-file: cannot write '%s'", path);
    return curry_void();
}

void curry_module_init(CurryVM *vm) {
    curry_define_fn(vm, "json-parse",     fn_json_parse,     1, 1, NULL);
    curry_define_fn(vm, "json-stringify", fn_json_stringify, 1, 1, NULL);
    curry_define_fn(vm, "json-read",      fn_json_read,      1, 1, NULL);
    curry_define_fn(vm, "json-write",     fn_json_write,     2, 2, NULL);
    curry_define_fn(vm, "json-load-file", fn_json_load_file, 1, 1, NULL);
    curry_define_fn(vm, "json-dump-file", fn_json_dump_file, 2, 2, NULL);
}
