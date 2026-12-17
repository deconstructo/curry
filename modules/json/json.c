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
#include "numeric.h"   /* num_flonum_to_shortest_cstr */
#include "reader.h"    /* parse_number */
#include "eval.h"      /* c_stack_exhausted */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <math.h>

/* Both the parser and the writer recurse once per level of nesting. */
#define JSON_MAX_DEPTH 10000

/* Errors are recorded and unwound by hand, not raised from inside: the callers
 * hold malloc'd buffers. */
typedef struct { int depth; const char *err; } Json;

static bool json_enter(Json *j) {
    if (j->depth >= JSON_MAX_DEPTH || c_stack_exhausted()) {
        j->err = "nested too deeply";
        return false;
    }
    j->depth++;
    return true;
}

/* ---- Forward declarations ---- */
static curry_val json_parse_value(const char **p, Json *j);
static void      json_write_value(curry_val v, char **out, size_t *len, size_t *cap, Json *j);

/* ---- Parser helpers ---- */

static void skip_ws(const char **p) {
    while (**p && isspace((unsigned char)**p)) (*p)++;
}

static curry_val json_parse_string(const char **p) {
    (*p)++;  /* skip opening " */
    size_t cap = 64, len = 0;
    char *buf = malloc(cap);
    while (**p && **p != '"') {
        if (**p == '\\') {
            (*p)++;
            /* A trailing backslash at the very end of the input (no
             * character follows) previously fell through to read/advance
             * past the NUL terminator unconditionally below — an
             * out-of-bounds read past the string's allocated buffer.
             * Stop cleanly instead; the unterminated string is malformed
             * input either way. */
            if (!**p) break;
            char esc = **p; (*p)++;
            switch (esc) {
            case '"':  buf[len++] = '"'; break;
            case '\\': buf[len++] = '\\'; break;
            case '/':  buf[len++] = '/'; break;
            case 'n':  buf[len++] = '\n'; break;
            case 'r':  buf[len++] = '\r'; break;
            case 't':  buf[len++] = '\t'; break;
            case 'b':  buf[len++] = '\b'; break;
            case 'f':  buf[len++] = '\f'; break;
            case 'u': {
                /* Read up to 4 hex digits, stopping at the NUL terminator
                 * if the escape is truncated (previously read/advanced 4
                 * bytes unconditionally, which could run past the
                 * string's end). A short escape yields fewer significant
                 * digits, same as strtoul would produce from a
                 * NUL-padded buffer. */
                char hex[5] = {0,0,0,0,0};
                int hn = 0;
                while (hn < 4 && (*p)[hn]) { hex[hn] = (*p)[hn]; hn++; }
                (*p) += hn;
                uint32_t cp = (uint32_t)strtoul(hex, NULL, 16);
                /* Encode as UTF-8 */
                if (cp < 0x80) { buf[len++]=(char)cp; }
                else if (cp < 0x800) { buf[len++]=(char)(0xC0|(cp>>6)); buf[len++]=(char)(0x80|(cp&0x3F)); }
                else { buf[len++]=(char)(0xE0|(cp>>12)); buf[len++]=(char)(0x80|((cp>>6)&0x3F)); buf[len++]=(char)(0x80|(cp&0x3F)); }
                break;
            }
            default: buf[len++] = esc;
            }
        } else {
            buf[len++] = **p; (*p)++;
        }
        if (len + 8 >= cap) { cap *= 2; buf = realloc(buf, cap); }
    }
    if (**p == '"') (*p)++;
    buf[len] = '\0';
    curry_val s = curry_make_string(buf);
    free(buf);
    return s;
}

static curry_val json_parse_number(const char **p) {
    /* Scan the token's extent first, then copy exactly that many bytes: a
     * fixed buffer overflowed on a long digit string from untrusted input. */
    const char *start = *p;
    bool is_float = false;
    if (**p == '-') (*p)++;
    while (isdigit((unsigned char)**p)) (*p)++;
    if (**p == '.') { is_float = true; (*p)++; while (isdigit((unsigned char)**p)) (*p)++; }
    if (**p == 'e' || **p == 'E') {
        is_float = true; (*p)++;
        if (**p == '+' || **p == '-') (*p)++;
        while (isdigit((unsigned char)**p)) (*p)++;
    }
    size_t n = (size_t)(*p - start);
    char *buf = malloc(n + 1);
    if (!buf) return curry_eof();
    memcpy(buf, start, n);
    buf[n] = '\0';
    curry_val v;
    if (is_float) {
        v = curry_make_float(atof(buf));
    } else {
        /* parse_number returns a fixnum or, past 62 bits, a bignum. atol
         * saturated at LONG_MAX and curry_make_fixnum wrapped a value that
         * does not fit a fixnum, so 12345678901234567890 read back as -1. */
        v = parse_number(buf, 10, false, false);
        if (v == V_FALSE) v = curry_make_fixnum(0);   /* a bare "-" */
    }
    free(buf);
    return v;
}

/* The members of an object, the '{' already read, as an alist ((key . val) ...). */
static curry_val json_parse_object(const char **p, Json *j) {
    curry_val alist = curry_nil();
    skip_ws(p);
    if (**p == '}') { (*p)++; return alist; }
    while (**p) {
        /* json_parse_string steps over the quote: there must be one */
        if (**p != '"') { j->err = "malformed object"; break; }
        curry_val key = json_parse_string(p);
        skip_ws(p);
        if (**p == ':') (*p)++;
        curry_val val = json_parse_value(p, j);
        if (j->err) break;
        alist = curry_make_pair(curry_make_pair(key, val), alist);
        skip_ws(p);
        if (**p == ',') { (*p)++; skip_ws(p); }
        if (**p == '}') { (*p)++; break; }
    }
    return alist;
}

/* The elements of an array, the '[' already read, as a vector. */
static curry_val json_parse_array(const char **p, Json *j) {
    skip_ws(p);
    if (**p == ']') { (*p)++; return curry_nil(); }
    curry_val rev = curry_nil();   /* a list, where the collector sees it */
    uint32_t n = 0;
    while (**p) {
        const char *before = *p;
        curry_val e = json_parse_value(p, j);
        if (j->err) break;
        /* nothing read and no separator: the loop would not move */
        if (*p == before && **p != ',' && **p != ']') { j->err = "malformed array"; break; }
        if (n == UINT32_MAX) { j->err = "array too long"; break; }
        rev = curry_make_pair(e, rev);
        n++;
        skip_ws(p);
        if (**p == ',') { (*p)++; continue; }
        if (**p == ']') { (*p)++; break; }
    }
    curry_val v = curry_make_vector(n, curry_void());
    for (uint32_t i = n; i-- > 0; rev = curry_cdr(rev)) curry_vector_set(v, i, curry_car(rev));
    return v;
}

static curry_val json_parse_value(const char **p, Json *j) {
    skip_ws(p);
    if (!**p) return curry_eof();

    if (**p == '"') return json_parse_string(p);
    if (**p == '{' || **p == '[') {
        if (!json_enter(j)) return curry_eof();
        curry_val v = *(*p)++ == '{' ? json_parse_object(p, j) : json_parse_array(p, j);
        j->depth--;
        return v;
    }
    if (strncmp(*p, "true", 4) == 0)  { *p += 4; return curry_make_bool(true); }
    if (strncmp(*p, "false", 5) == 0) { *p += 5; return curry_make_bool(false); }
    if (strncmp(*p, "null", 4) == 0)  { *p += 4; return curry_make_bool(false); }
    if (**p == '-' || isdigit((unsigned char)**p)) return json_parse_number(p);

    return curry_eof();
}

/* ---- Stringify ---- */

static void sb_char(char **out, size_t *len, size_t *cap, char c) {
    if (*len + 2 >= *cap) { *cap *= 2; *out = realloc(*out, *cap); }
    (*out)[(*len)++] = c;
}
static void sb_str(char **out, size_t *len, size_t *cap, const char *s) {
    while (*s) sb_char(out, len, cap, *s++);
}

/* A proper list where every element is a (key . val) pair whose key is
 * a string or symbol -- the shape json-parse produces for a JSON
 * object (json_parse_string keys). "Is the element a pair" alone is
 * NOT sufficient: in Scheme a plain 2+-element list like (1 2) is
 * itself a pair (1 . (2 . ())), so a list-of-lists such as
 * ((1 2) (3 4)) would otherwise misclassify as an alist and silently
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

static void write_json_string(const char *s, char **out, size_t *len, size_t *cap) {
    sb_char(out,len,cap,'"');
    while (*s) {
        if (*s=='"') sb_str(out,len,cap,"\\\"");
        else if (*s=='\\') sb_str(out,len,cap,"\\\\");
        else if (*s=='\n') sb_str(out,len,cap,"\\n");
        else if (*s=='\t') sb_str(out,len,cap,"\\t");
        else sb_char(out,len,cap,*s);
        s++;
    }
    sb_char(out,len,cap,'"');
}

/* Is the cdr chain of v a loop? The depth limit ends loops through cars and
 * vector elements, not this one. */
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

static void json_write_value(curry_val v, char **out, size_t *len, size_t *cap, Json *j) {
    char buf[64];
    if (j->err) return;
    if (curry_is_nil(v)) { sb_str(out,len,cap,"null"); return; }
    if (curry_is_bool(v)) { sb_str(out,len,cap,curry_bool(v)?"true":"false"); return; }
    if (curry_is_fixnum(v)) { snprintf(buf,sizeof(buf),"%ld",(long)curry_fixnum(v)); sb_str(out,len,cap,buf); return; }
    /* JSON has no spelling for +inf.0, -inf.0 or +nan.0 ("inf"/"nan" are not
     * valid JSON); write null, as JSON.stringify does. */
    if (curry_is_float(v)) {
        double d = curry_float(v);
        if (!isfinite(d)) { sb_str(out,len,cap,"null"); return; }
        /* Shortest text that reads back as the same double; %g keeps only
         * 6 significant digits and silently changes the value. */
        num_flonum_to_shortest_cstr(d, buf, sizeof(buf)); sb_str(out,len,cap,buf); return;
    }
    /* An integer beyond the fixnum range: write every digit, as json-parse
     * reads them back exactly. JSON's grammar has no size limit, but some
     * consumers (JavaScript's JSON.parse) turn a long integer into a double. */
    if (curry_is_number(v) && num_is_integer(v)) {   /* fixnums and floats were handled above */
        sb_str(out,len,cap,curry_string(num_to_string(v, 10)));
        return;
    }
    /* Any other numeric-tower value (exact rational, complex —
     * JSON's own number type is just IEEE double, so there's nowhere
     * more precise to put these): convert rather than silently falling
     * through to the generic "unrecognized value" null case below, which
     * would make a real number indistinguishable from a genuinely absent
     * field. Must come after the fixnum/float checks above, which handle
     * those two cases exactly rather than through this lossy path. */
    if (curry_is_number(v)) {
        double d = curry_number_to_double(v);
        if (!isfinite(d)) { sb_str(out,len,cap,"null"); return; }   /* e.g. a huge bignum */
        num_flonum_to_shortest_cstr(d, buf, sizeof(buf)); sb_str(out,len,cap,buf); return;
    }
    if (curry_is_string(v)) { write_json_string(curry_string(v), out, len, cap); return; }
    /* A symbol used as an alist key (looks_like_alist now permits this,
     * matching how such an alist would actually be built) must still
     * serialize as a proper JSON string key, not fall through to null. */
    if (curry_is_symbol(v)) { write_json_string(curry_symbol(v), out, len, cap); return; }
    if (curry_is_pair(v) && cdr_circular(v)) { j->err = "circular list"; return; }
    if ((curry_is_vector(v) || curry_is_pair(v)) && !json_enter(j)) return;
    if (curry_is_vector(v)) {
        /* Vector -> JSON array */
        uint32_t n = curry_vector_length(v);
        sb_char(out,len,cap,'[');
        for (uint32_t i = 0; i < n; i++) {
            if (i) sb_char(out,len,cap,',');
            json_write_value(curry_vector_ref(v, i), out, len, cap, j);
            if (j->err) break;
        }
        sb_char(out,len,cap,']'); j->depth--; return;
    }
    if (curry_is_pair(v) && !looks_like_alist(v)) {
        /* Plain list -> JSON array, matching how vectors already map to arrays. */
        sb_char(out,len,cap,'[');
        bool first = true;
        while (curry_is_pair(v) && !j->err) {
            if (!first) sb_char(out,len,cap,',');
            json_write_value(curry_car(v), out, len, cap, j);
            first = false;
            v = curry_cdr(v);
        }
        sb_char(out,len,cap,']'); j->depth--; return;
    }
    if (curry_is_pair(v)) {
        /* Alist -> JSON object */
        sb_char(out,len,cap,'{');
        bool first = true;
        while (curry_is_pair(v) && !j->err) {
            curry_val kv = curry_car(v);
            if (!first) sb_char(out,len,cap,',');
            json_write_value(curry_car(kv), out, len, cap, j);
            sb_char(out,len,cap,':');
            json_write_value(curry_cdr(kv), out, len, cap, j);
            first = false;
            v = curry_cdr(v);
        }
        sb_char(out,len,cap,'}'); j->depth--; return;
    }
    sb_str(out,len,cap,"null");
}

/* ---- Primitives ---- */

/* Parse text, then free buf (if not NULL) before raising any error. */
static curry_val parse_text(const char *text, char *buf, const char *who) {
    const char *p = text;
    Json j = { 0, NULL };
    curry_val result = json_parse_value(&p, &j);
    free(buf);
    if (j.err) curry_error("%s: %s", who, j.err);
    return result;
}

/* v as JSON text, to be freed by the caller; raises if it has no JSON form. */
static char *stringify(curry_val v, size_t *len, const char *who) {
    size_t cap = 256;
    char *buf = malloc(cap);
    *len = 0;
    Json j = { 0, NULL };
    json_write_value(v, &buf, len, &cap, &j);
    if (j.err) { free(buf); curry_error("%s: %s", who, j.err); }
    buf[*len] = '\0';
    return buf;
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
    int b;
    while ((b = curry_port_read_byte(port)) >= 0) {
        if (len + 2 >= cap) { cap *= 2; buf = realloc(buf, cap); }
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
    curry_port_write_string(argv[1], buf);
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
    size_t n;
    while ((n = fread(buf + len, 1, cap - len, fp)) > 0) {
        len += n;
        if (len + 4096 >= cap) { cap *= 2; buf = realloc(buf, cap); }
    }
    fclose(fp);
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
    fwrite(buf, 1, len, fp);
    fclose(fp);
    free(buf);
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
