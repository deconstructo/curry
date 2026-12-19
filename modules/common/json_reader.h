/*
 * json_reader.h — the one JSON reader that (curry json), (curry mcp),
 * (curry lsp) and (curry graphql) share (#790, #806). Each of them had its
 * own copy, and the copies disagreed: one decoded \u escapes and the others
 * did not, one accepted "[1,]", two looped for ever on a long number, and so
 * on. It is a header, with static functions, so each module stays one shared
 * library with nothing to link; it uses only the public API (curry.h).
 *
 * It reads RFC 8259 JSON and nothing else:
 *   - white space is space, tab, line feed and carriage return;
 *   - numbers follow the grammar (no leading zero, no "1.", no ".5", no "+1");
 *   - strings have no raw control characters, only the escapes the grammar
 *     has, \u escapes with their surrogate pairs combined (a lone surrogate
 *     is an error), and valid UTF-8; \u0000 is an error unless allow_nul is
 *     set: the C code of mcp, lsp and graphql compares names with strcmp,
 *     where "tool\u0000x" would equal "tool". (curry json) sets it, because its
 *     strings go to Scheme, which keeps the length;
 *   - "[1,]", "[1 2]", "{\"a\":}", "{\"a\" 1}", "{a:1}" and text after the
 *     value are errors, and so is a nesting deeper than max_depth.
 *
 * Errors are recorded in JsonRd.err and the reader returns, it never raises
 * from inside: the callers may hold malloc'd buffers. The value returned after
 * an error is the empty list and should be ignored.
 *
 * What it builds: an object is an alist ((key . value) ...) in reverse order
 * of the text, an array is a vector or a list (vectors), null is null_value.
 *
 * The including file may define, before including this header:
 *   JR_PARSE_INTEGER(text)  -> curry_val, for an integer token of any size
 *                              (default: a fixnum, or a float past 62 bits)
 *   JR_STACK_EXHAUSTED()    -> true when the C stack is nearly used up
 *                              (default: never)
 */
#ifndef CURRY_JSON_READER_H
#define CURRY_JSON_READER_H

#include <curry.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef JR_STACK_EXHAUSTED
#define JR_STACK_EXHAUSTED() 0
#endif

typedef struct {
    const char *err;       /* the first error; NULL while there is none */
    int         depth;
    int         max_depth; /* containers nested deeper than this are an error */
    bool        vectors;   /* arrays are vectors; else lists */
    bool        allow_nul; /* a string may hold a NUL (\u0000); off unless the caller asks */
    curry_val   null_value;
} JsonRd;

static inline void jr_init(JsonRd *j, bool vectors, curry_val null_value, int max_depth) {
    j->err = NULL; j->depth = 0; j->max_depth = max_depth;
    j->vectors = vectors; j->null_value = null_value;
    j->allow_nul = false;
}

static curry_val jr_value(const char **p, JsonRd *j);

static inline void jr_fail(JsonRd *j, const char *what) { if (!j->err) j->err = what; }

#ifndef JR_PARSE_INTEGER
/* A fixnum has 62 bits; anything larger becomes a float here. */
static curry_val jr_default_integer(const char *text) {
    char *end;
    long long v = strtoll(text, &end, 10);
    if (v >= -(1LL << 61) && v < (1LL << 61) && *end == '\0' && text[0] != '\0')
        return curry_make_fixnum((intptr_t)v);
    return curry_make_float(strtod(text, NULL));
}
#define JR_PARSE_INTEGER(text) jr_default_integer(text)
#endif

static inline void jr_ws(const char **p) {
    while (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r') (*p)++;
}

/* The four hex digits of a \u escape, *p just after the 'u'. */
static bool jr_hex4(const char **p, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        char c = (*p)[i];
        uint32_t d;
        if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (uint32_t)(c - 'A' + 10);
        else return false;
        v = v * 16 + d;
    }
    *p += 4;
    *out = v;
    return true;
}

/* The bytes of one UTF-8 sequence that starts at p (lead byte >= 0x80): its
 * length, or 0 when it is not well formed (a stray continuation byte, an
 * overlong form, a surrogate, a code point above U+10FFFF, a cut-off end). */
static int jr_utf8_len(const unsigned char *p) {
    unsigned char c = p[0];
    int n;
    if (c >= 0xC2 && c <= 0xDF) n = 2;
    else if (c >= 0xE0 && c <= 0xEF) n = 3;
    else if (c >= 0xF0 && c <= 0xF4) n = 4;
    else return 0;
    for (int i = 1; i < n; i++)
        if ((p[i] & 0xC0) != 0x80) return 0;   /* also stops at the NUL */
    if (c == 0xE0 && p[1] < 0xA0) return 0;    /* overlong */
    if (c == 0xED && p[1] > 0x9F) return 0;    /* a surrogate */
    if (c == 0xF0 && p[1] < 0x90) return 0;    /* overlong */
    if (c == 0xF4 && p[1] > 0x8F) return 0;    /* above U+10FFFF */
    return n;
}

static size_t jr_put_utf8(char *buf, uint32_t cp) {
    if (cp < 0x80)    { buf[0] = (char)cp; return 1; }
    if (cp < 0x800)   { buf[0] = (char)(0xC0 | (cp >> 6));
                        buf[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) { buf[0] = (char)(0xE0 | (cp >> 12));
                        buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
                        buf[2] = (char)(0x80 | (cp & 0x3F)); return 3; }
    buf[0] = (char)(0xF0 | (cp >> 18));
    buf[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    buf[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    buf[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* *p is at the opening quote. */
static curry_val jr_string(const char **pp, JsonRd *j) {
    const char *p = *pp + 1;
    size_t cap = 64, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) { jr_fail(j, "out of memory"); return curry_nil(); }
    for (;;) {
        unsigned char c = (unsigned char)*p;
        if (c == '\0') { jr_fail(j, "unterminated string"); break; }
        p++;
        if (c == '"') {
            if (len > UINT32_MAX) { jr_fail(j, "string too long"); break; }
            curry_val s = curry_make_string_n(buf, (uint32_t)len);
            free(buf);
            *pp = p;
            return s;
        }
        if (cap - len < 8) {   /* room for one more escape or sequence */
            size_t ncap = cap * 2;
            char *nb = (char *)realloc(buf, ncap);
            if (!nb) { jr_fail(j, "out of memory"); break; }
            buf = nb; cap = ncap;
        }
        if (c < 0x20) { jr_fail(j, "control character in a string"); break; }
        if (c == '\\') {
            char e = *p;
            if (e == '\0') { jr_fail(j, "unterminated string"); break; }
            p++;
            switch (e) {
            case '"':  buf[len++] = '"';  break;
            case '\\': buf[len++] = '\\'; break;
            case '/':  buf[len++] = '/';  break;
            case 'b':  buf[len++] = '\b'; break;
            case 'f':  buf[len++] = '\f'; break;
            case 'n':  buf[len++] = '\n'; break;
            case 'r':  buf[len++] = '\r'; break;
            case 't':  buf[len++] = '\t'; break;
            case 'u': {
                uint32_t cp;
                if (!jr_hex4(&p, &cp)) { jr_fail(j, "bad \\u escape"); goto fail; }
                if (cp >= 0xD800 && cp <= 0xDBFF) {          /* a high surrogate: a low one must follow */
                    uint32_t lo;
                    if (p[0] != '\\' || p[1] != 'u') { jr_fail(j, "lone surrogate in a string"); goto fail; }
                    p += 2;
                    if (!jr_hex4(&p, &lo)) { jr_fail(j, "bad \\u escape"); goto fail; }
                    if (lo < 0xDC00 || lo > 0xDFFF) { jr_fail(j, "lone surrogate in a string"); goto fail; }
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    jr_fail(j, "lone surrogate in a string"); goto fail;
                }
                if (cp == 0 && !j->allow_nul) { jr_fail(j, "NUL in a string"); goto fail; }
                len += jr_put_utf8(buf + len, cp);
                break;
            }
            default: jr_fail(j, "bad escape in a string"); goto fail;
            }
        } else if (c >= 0x80) {
            int n = jr_utf8_len((const unsigned char *)p - 1);
            if (n == 0) { jr_fail(j, "invalid UTF-8 in a string"); break; }
            memcpy(buf + len, p - 1, (size_t)n);
            len += (size_t)n; p += n - 1;
        } else {
            buf[len++] = (char)c;
        }
    }
fail:
    free(buf);
    return curry_nil();
}

static curry_val jr_number(const char **pp, JsonRd *j) {
    const char *p = *pp, *start = p;
    bool is_float = false;
    if (*p == '-') p++;
    if (*p == '0') p++;
    else if (*p >= '1' && *p <= '9') { while (*p >= '0' && *p <= '9') p++; }
    else { jr_fail(j, "bad number"); return curry_nil(); }
    if (*p == '.') {
        is_float = true; p++;
        if (!(*p >= '0' && *p <= '9')) { jr_fail(j, "bad number"); return curry_nil(); }
        while (*p >= '0' && *p <= '9') p++;
    }
    if (*p == 'e' || *p == 'E') {
        is_float = true; p++;
        if (*p == '+' || *p == '-') p++;
        if (!(*p >= '0' && *p <= '9')) { jr_fail(j, "bad number"); return curry_nil(); }
        while (*p >= '0' && *p <= '9') p++;
    }
    size_t n = (size_t)(p - start);
    char *text = (char *)malloc(n + 1);
    if (!text) { jr_fail(j, "out of memory"); return curry_nil(); }
    memcpy(text, start, n);
    text[n] = '\0';
    curry_val v;
    if (is_float) {
        double d = strtod(text, NULL);
        if (!isfinite(d)) { free(text); jr_fail(j, "number out of range"); return curry_nil(); }
        v = curry_make_float(d);
    } else {
        v = JR_PARSE_INTEGER(text);
    }
    free(text);
    *pp = p;
    return v;
}

static bool jr_enter(JsonRd *j) {
    if (j->depth >= j->max_depth || JR_STACK_EXHAUSTED()) {
        jr_fail(j, "nested too deeply");
        return false;
    }
    j->depth++;
    return true;
}

/* *p is just after the '{'. */
static curry_val jr_object(const char **p, JsonRd *j) {
    curry_val alist = curry_nil();
    jr_ws(p);
    if (**p == '}') { (*p)++; return alist; }
    for (;;) {
        jr_ws(p);
        if (**p != '"') { jr_fail(j, "expected a string as the name of a member"); break; }
        curry_val key = jr_string(p, j);
        if (j->err) break;
        jr_ws(p);
        if (**p != ':') { jr_fail(j, "expected ':' after the name of a member"); break; }
        (*p)++;
        curry_val val = jr_value(p, j);
        if (j->err) break;
        alist = curry_make_pair(curry_make_pair(key, val), alist);
        jr_ws(p);
        if (**p == ',') { (*p)++; continue; }
        if (**p == '}') { (*p)++; return alist; }
        jr_fail(j, "expected ',' or '}' in an object");
        break;
    }
    return curry_nil();
}

/* *p is just after the '['. */
static curry_val jr_array(const char **p, JsonRd *j) {
    curry_val rev = curry_nil();   /* consed in reverse where the collector sees it, turned round below */
    uint32_t n = 0;
    jr_ws(p);
    if (**p == ']') {
        (*p)++;
        return j->vectors ? curry_make_vector(0, curry_void()) : curry_nil();
    }
    for (;;) {
        curry_val e = jr_value(p, j);
        if (j->err) return curry_nil();
        if (n == UINT32_MAX) { jr_fail(j, "array too long"); return curry_nil(); }
        rev = curry_make_pair(e, rev);
        n++;
        jr_ws(p);
        if (**p == ',') { (*p)++; continue; }
        if (**p == ']') { (*p)++; break; }
        jr_fail(j, "expected ',' or ']' in an array");
        return curry_nil();
    }
    if (j->vectors) {
        curry_val v = curry_make_vector(n, curry_void());
        for (uint32_t i = n; i-- > 0; rev = curry_cdr(rev)) curry_vector_set(v, i, curry_car(rev));
        return v;
    }
    curry_val lst = curry_nil();
    for (; curry_is_pair(rev); rev = curry_cdr(rev)) lst = curry_make_pair(curry_car(rev), lst);
    return lst;
}

/* A literal must not run into more name characters: "trueish" is not true. */
static bool jr_literal(const char **p, const char *word) {
    size_t n = strlen(word);
    if (strncmp(*p, word, n) != 0) return false;
    char next = (*p)[n];
    if ((next >= 'a' && next <= 'z') || (next >= 'A' && next <= 'Z') ||
        (next >= '0' && next <= '9') || next == '_') return false;
    *p += n;
    return true;
}

static curry_val jr_value(const char **p, JsonRd *j) {
    jr_ws(p);
    char c = **p;
    if (c == '\0') { jr_fail(j, "unexpected end of input"); return curry_nil(); }
    if (c == '"') return jr_string(p, j);
    if (c == '{' || c == '[') {
        if (!jr_enter(j)) return curry_nil();
        (*p)++;
        curry_val v = c == '{' ? jr_object(p, j) : jr_array(p, j);
        j->depth--;
        return v;
    }
    if (c == '-' || (c >= '0' && c <= '9')) return jr_number(p, j);
    if (jr_literal(p, "true"))  return curry_make_bool(true);
    if (jr_literal(p, "false")) return curry_make_bool(false);
    if (jr_literal(p, "null"))  return j->null_value;
    jr_fail(j, "unexpected character");
    return curry_nil();
}

/* One JSON text: a value, then nothing but white space. *p ends after it. */
static curry_val jr_document(const char **p, JsonRd *j) {
    curry_val v = jr_value(p, j);
    if (j->err) return curry_nil();
    jr_ws(p);
    if (**p != '\0') { jr_fail(j, "unexpected text after the value"); return curry_nil(); }
    return v;
}

#endif /* CURRY_JSON_READER_H */
