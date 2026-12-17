#include "reader.h"
#include "builtins.h"
#include "object.h"
#include "port.h"
#include "symbol.h"
#include "numeric.h"
#include "gc.h"
#include "eval.h"
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <math.h>
#include <assert.h>
#include <errno.h>

/* ---- Akkadian cuneiform symbol table ----
 * Cuneiform glyphs overlap with sexagesimal digits (e.g. 𒁹=1 and 𒌋=10 are
 * also used as synonyms for `define` and `and`).  Before parsing a cuneiform
 * token as a sexagesimal number, check whether it is a known Akkadian synonym;
 * if so, return it as an interned symbol and let eval/builtins handle it. */
static const char *_akk_cuneiform_table[] = {
#define AKK(e,t,c)
#define AKK_SF(e,t,c) c,
#define AKK_PR(e,t,c) c,
#include "akkadian_names.h"
#undef AKK
    NULL
};

static bool akk_is_cuneiform_sym(const char *s) {
    for (int i = 0; _akk_cuneiform_table[i]; i++)
        if (strcmp(_akk_cuneiform_table[i], s) == 0) return true;
    return false;
}

bool reader_is_akkadian_cuneiform(const char *s) { return akk_is_cuneiform_sym(s); }

/* How many list / vector / bytevector reads enclose the datum being read.
 * Inside one, a space always ends a cuneiform token: the space that
 * separates the place groups of a sexagesimal literal at top level
 * (`𒁹 𒌋𒁹` is 71) would otherwise merge neighbouring elements, so that
 * `(𒁹 𒌋)` read as `(70)` and a list of numerals could not be read back
 * (issue #354). A multi-place number inside a container is written
 * `#s1,11` (see write_number_notation in port.c). The public read
 * entry points reset this to 0, so a read that raised partway through
 * cannot leave it stuck. */
static _Thread_local int g_read_container_depth = 0;

/* ---- Error handling ---- */
/* Defined in eval.c; raises a read-error exception */
extern void scm_raise(val_t kind, const char *fmt, ...) __attribute__((noreturn));

static void __attribute__((noreturn)) read_error(const char *msg) {
    scm_raise(S_READ_ERROR, "read-error: %s", msg);
}

/* ---- Low-level character helpers ---- */

static int next_char(val_t port) { return port_read_char(port); }
static int peek_char_port(val_t port) { return port_peek_char(port); }

static void skip_whitespace(val_t port) {
    int c;
    while ((c = peek_char_port(port)) != -1) {
        if (c == ';') {
            /* Line comment: skip to end of line */
            while ((c = next_char(port)) != -1 && c != '\n') {}
        } else if (c >= 0 && c <= 127 && isspace((unsigned char)c)) {
            next_char(port);
        } else {
            break;
        }
    }
}

/* ---- Dynamic string builder ---- */
typedef struct { char *buf; size_t len; size_t cap; } StrBuf;

static void sb_init(StrBuf *sb) {
    sb->cap = 64; sb->len = 0;
    sb->buf = (char *)gc_alloc_atomic(sb->cap);
}
static void sb_push(StrBuf *sb, char c) {
    if (sb->len + 1 >= sb->cap) {
        sb->cap *= 2;
        char *nb = (char *)gc_alloc_atomic(sb->cap);
        memcpy(nb, sb->buf, sb->len);
        sb->buf = nb;
    }
    sb->buf[sb->len++] = c;
}
static void sb_push_utf8(StrBuf *sb, uint32_t cp) {
    if (cp < 0x80)   { sb_push(sb, (char)cp); }
    else if (cp < 0x800) {
        sb_push(sb, (char)(0xC0 | (cp>>6)));
        sb_push(sb, (char)(0x80 | (cp&0x3F)));
    } else if (cp < 0x10000) {
        sb_push(sb, (char)(0xE0 | (cp>>12)));
        sb_push(sb, (char)(0x80 | ((cp>>6)&0x3F)));
        sb_push(sb, (char)(0x80 | (cp&0x3F)));
    } else {
        sb_push(sb, (char)(0xF0 | (cp>>18)));
        sb_push(sb, (char)(0x80 | ((cp>>12)&0x3F)));
        sb_push(sb, (char)(0x80 | ((cp>>6)&0x3F)));
        sb_push(sb, (char)(0x80 | (cp&0x3F)));
    }
}

/* ---- Number parsing ---- */

static bool is_delimiter(int c) {
    /* isspace only below 128: c is a decoded codepoint, and isspace of a
     * value past 255 is undefined (glibc reads past its table). */
    return c == -1 || (c >= 0 && c < 128 && isspace(c)) || c == '(' || c == ')' || c == '"' || c == ';' || c == '[' || c == ']';
}

/* True if every character of s is a digit in the given radix (and s is not
 * empty): the denominator of a ratio. */
static bool all_radix_digits(const char *s, int radix) {
    if (*s == '\0') return false;
    for (; *s; s++) {
        int c = tolower((unsigned char)*s), d;
        if (c >= '0' && c <= '9')      d = c - '0';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
        else return false;
        if (d >= radix) return false;
    }
    return true;
}

/* The exact value of a plain decimal real: [+-]digits[.digits][e[+-]digits],
 * so "1.1" is 11/10, not the double nearest to 1.1. #f if the text is not of
 * that shape; #<void> if it is but its exponent is beyond what is worth
 * building an exact number for. */
static val_t exact_decimal(const char *s) {
    size_t n = strlen(s);
    char *digits = (char *)gc_alloc_atomic(n + 1);
    size_t nd = 0;
    bool neg = false, seen_dot = false;
    long frac = 0, ex = 0;
    const char *p = s;
    if (*p == '+' || *p == '-') { neg = (*p == '-'); p++; }
    for (; *p && *p != 'e' && *p != 'E'; p++) {
        if (*p == '.' && !seen_dot) { seen_dot = true; continue; }
        if (!isdigit((unsigned char)*p)) return V_FALSE;
        digits[nd++] = *p;
        if (seen_dot) frac++;
    }
    if (nd == 0) return V_FALSE;
    digits[nd] = '\0';
    if (*p == 'e' || *p == 'E') {
        p++;
        bool eneg = false;
        if (*p == '+' || *p == '-') { eneg = (*p == '-'); p++; }
        if (!isdigit((unsigned char)*p)) return V_FALSE;
        for (; *p; p++) {
            if (!isdigit((unsigned char)*p)) return V_FALSE;
            ex = ex * 10 + (*p - '0');
            if (ex > 100000) return V_VOID;
        }
        if (eneg) ex = -ex;
    }
    long scale = ex - frac;
    if (scale > 10000 || scale < -10000) return V_VOID;
    val_t m = parse_number(digits, 10, false, false);
    if (vis_false(m)) return V_FALSE;
    if (neg) m = num_neg(m);
    if (scale >= 0) return num_mul(m, num_expt(vfix(10), vfix(scale)));
    return num_div(m, num_expt(vfix(10), vfix(-scale)));
}

/* A number with R7RS 6.2.1 prefixes in front: #b #o #d #x set the radix, #e
 * #i the exactness, at most one of each, in either order ("#x#e10",
 * "#e#x10"). The prefix wins over `radix`. Returns #f when the text is not a
 * number, the same as parse_number. Used by string->number; the reader
 * handles its own prefixes while it reads the token. */
val_t parse_number_prefixed(const char *s, int radix) {
    bool radix_seen = false, exact = false, inexact = false;
    while (s[0] == '#') {
        switch (s[1]) {
        case 'b': case 'B': case 'o': case 'O':
        case 'd': case 'D': case 'x': case 'X':
            if (radix_seen) return V_FALSE;
            radix_seen = true;
            radix = (s[1] == 'b' || s[1] == 'B') ? 2
                  : (s[1] == 'o' || s[1] == 'O') ? 8
                  : (s[1] == 'd' || s[1] == 'D') ? 10 : 16;
            break;
        case 'e': case 'E':
            if (exact || inexact) return V_FALSE;
            exact = true;
            break;
        case 'i': case 'I':
            if (exact || inexact) return V_FALSE;
            inexact = true;
            break;
        default:
            return V_FALSE;
        }
        s += 2;
    }
    val_t v = parse_number(s, radix, exact, inexact);
    /* parse_number's inexact flag only reaches integers, not ratios. */
    if (inexact && !vis_false(v)) v = num_inexact(v);
    return v;
}

/* True if the n characters at p are an unsigned decimal number as far as their
 * characters go: a digit or '.' first, then digits, '.', and an exponent with
 * its sign. Used before strtod, which accepts much more. */
static bool plain_decimal(const char *p, int n) {
    if (n <= 0 || !(isdigit((unsigned char)p[0]) || p[0] == '.')) return false;
    bool digit = false;
    for (int i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        if (isdigit(c)) { digit = true; continue; }
        if (c == '.' || c == 'e' || c == 'E') continue;
        if ((c == '+' || c == '-') && i > 0 && (p[i-1] == 'e' || p[i-1] == 'E')) continue;
        return false;
    }
    return digit;
}

val_t parse_number(const char *s, int radix, bool exact_force, bool inexact_force) {
    /* Case does not matter in number text (R7RS 7.1.1): 1+2I, +INF.0 and
     * 1+INF.0k are numbers (#554). Digits are case-insensitive already and
     * every marker below (e, i, j, k, inf, nan) is lower case, so upper
     * case is lowered once here. */
    for (const char *q = s; *q; q++)
        if (*q >= 'A' && *q <= 'Z') {
            size_t n = strlen(s);
            char *low = (char *)gc_alloc_atomic(n + 1);
            for (size_t k = 0; k <= n; k++)
                low[k] = (s[k] >= 'A' && s[k] <= 'Z') ? (char)(s[k] - 'A' + 'a') : s[k];
            return parse_number(low, radix, exact_force, inexact_force);
        }
    /* The empty string is never a valid number literal (R7RS). Without this,
     * strtol("", &end, radix) sets end == s (consumes nothing) and returns 0
     * with errno untouched, which the fixnum-range check below can't tell
     * apart from a genuine "0" -- (string->number "") silently returned 0
     * instead of #f. This also correctly rejects an empty numerator/
     * denominator/real/imaginary substring reached via this function's own
     * recursive calls below (e.g. "3/" or "+i" splitting to an empty part). */
    if (*s == '\0') return V_FALSE;
    /* strtol and strtod, used below, accept more than Scheme number syntax
     * (#410): leading white space, and a C "0x" prefix (strtol in radix 16,
     * strtod as a hexadecimal float in radix 10), so " 5" was 5 and "0x10"
     * was 16.0. Neither is a number here. In a radix above 33 'x' is a
     * digit, and "0x10" is an ordinary number. */
    if (isspace((unsigned char)*s)) return V_FALSE;
    { const char *d = (*s == '+' || *s == '-') ? s + 1 : s;
      if (radix < 34 && d[0] == '0' && (d[1] == 'x' || d[1] == 'X')) return V_FALSE; }
    /* The non-finite literals (R7RS 6.2.6). The reader checks these before
     * calling here, but string->number reaches this function directly. */
    if (radix == 10 && !exact_force) {
        if (!strcmp(s, "+inf.0")) return num_make_float(1.0/0.0);
        if (!strcmp(s, "-inf.0")) return num_make_float(-1.0/0.0);
        if (!strcmp(s, "+nan.0") || !strcmp(s, "-nan.0"))
            return num_make_float(0.0/0.0);
    }
    /* Try integer */
    char *end;
    errno = 0;
    /* Try fixnum range first */
    long i = strtol(s, &end, radix);
    if (errno == 0 && *end == '\0') {
        val_t v = in_fixnum_range(i) ? vfix(i) : num_make_bignum_i(i);
        return inexact_force ? num_inexact(v) : v;
    }
    /* Try bignum, or a ratio a/b. The denominator must be plain digits: in
     * "1/2+3i" the text after the slash is "2+3i", the imaginary part of a
     * complex number whose real part is the ratio 1/2, not a denominator
     * (#387). Such a token falls through to the complex literal case. */
    if (*end == '\0' || (*end == '/' && all_radix_digits(end + 1, radix))) {
        /* Try rational a/b */
        const char *slash = strchr(s, '/');
        if (slash) {
            char *num_part = (char *)gc_alloc_atomic((size_t)(slash - s) + 1);
            memcpy(num_part, s, (size_t)(slash - s));
            num_part[slash-s] = '\0';
            val_t n = parse_number(num_part, radix, false, false);
            val_t d = parse_number(slash + 1, radix, false, false);
            if (!vis_number(n) || !vis_number(d)) return V_FALSE;
            /* 1/0 is not a number. mpq canonicalization divides by the
             * denominator: SIGFPE, which killed the process for a token as
             * ordinary as `1/0` in source. */
            if (vis_fixnum(d) && vunfix(d) == 0) return V_FALSE;
            return num_make_rational(n, d);
        }
        /* GMP bignum */
        return num_make_bignum_str(s, radix);
    }
    /* Try float. Guard against libc strtod's own C99-mandated leniency
     * first: strtod("nan", ...), strtod("inf", ...), strtod("infinity",
     * ...) (case-insensitive, and "nan" additionally accepts an
     * arbitrary parenthesized suffix like "nan(0x1)") all succeed and
     * consume the whole string, despite none of those spellings being a
     * valid R7RS numeric literal (only the exact tokens "+inf.0",
     * "-inf.0", "+nan.0", "-nan.0" are, already handled above, before
     * this function is ever reached) -- an ordinary Scheme identifier
     * spelled `nan`, `inf`, `Infinity`, etc. must still read back as a
     * symbol. Every genuinely valid float token (leading sign/dot
     * aside) contains at least one digit; "nan"/"inf"/"infinity" never
     * do, so requiring one digit rejects exactly the strtod-only cases
     * without narrowing normal float parsing at all (confirmed: this
     * was a real, reproducible bug -- `(define (f who nan) ...)` failed
     * to compile with "lambda param must be symbol" because `nan` alone
     * read as a NaN float instead of the symbol `nan`). */
    /* Decimal points and exponents exist only in radix 10 (R7RS 6.2.4):
     * "2" in radix 2 is not the float 2.0. */
    if (radix != 10) goto not_a_float;
    { bool has_digit = false;
      for (const char *p = s; *p && *p != '('; p++)
          if (isdigit((unsigned char)*p)) { has_digit = true; break; }
      /* Stop the scan at '(' rather than scanning the whole token: C99
       * strtod's "nan" spelling additionally accepts an arbitrary
       * parenthesized n-char-sequence suffix (e.g. "nan(123)"), which
       * would otherwise satisfy a naive "does this string contain a
       * digit anywhere" check while still not being valid R7RS numeric
       * syntax -- found by review as a real, if narrow, escape hatch:
       * only reachable via (string->number "nan(123)") in practice,
       * since an ordinary read() call already treats '(' as a token
       * delimiter and never includes it in the token buffer, but
       * string->number hands parse_number the full user-supplied
       * string with no such delimiting. */
      if (!has_digit) goto not_a_float; }
    { double d = strtod(s, &end);
      if (*end == '\0') {
          if (!exact_force) return num_make_float(d);
          /* Digit by digit, so "1.1" is 11/10 and not the double nearest it.
           * This is also the path every real/imaginary part of an exact
           * complex literal takes. */
          val_t e = exact_decimal(s);
          if (e == V_VOID) return V_FALSE;
          if (!vis_false(e)) return e;
          /* Not plain decimal text. An infinity or NaN has no exact value:
           * not a number here, rather than an error out of string->number. */
          if (!isfinite(d)) return V_FALSE;
          return num_exact(num_make_float(d));
      } }
    not_a_float: ;
    /* Polar notation, magnitude@angle (R7RS, #522): both parts real. An
     * exact zero angle gives the magnitude itself; otherwise the value is
     * computed in doubles, as make-polar does, and #e makes it exact. */
    {
        const char *at = strchr(s, '@');
        if (at) {
            if (at == s || at[1] == '\0' || strchr(at + 1, '@')) return V_FALSE;
            size_t ml = (size_t)(at - s);
            char *mstr = (char *)gc_alloc_atomic(ml + 1);
            memcpy(mstr, s, ml); mstr[ml] = '\0';
            /* The parts are read as written; #e/#i apply to the result, so
             * #i1@0 is 1.0 whether it comes through the reader or through
             * string->number. */
            val_t mag = parse_number(mstr, radix, false, false);
            val_t ang = parse_number(at + 1, radix, false, false);
            if (vis_false(mag) || vis_false(ang) || !num_is_complex_part(mag) ||
                !num_is_complex_part(ang) || vis_surreal(mag) || vis_surreal(ang) ||
                vis_symbolic(mag) || vis_symbolic(ang))
                return V_FALSE;
            if (vis_fixnum(ang) && vunfix(ang) == 0) {
                if (exact_force) {
                    if (vis_flonum(mag) && !isfinite(vfloat(mag))) return V_FALSE;
                    return num_exact(mag);
                }
                return inexact_force ? num_inexact(mag) : mag;
            }
            double r = num_to_double(mag), th = num_to_double(ang);
            double re = r * cos(th), im = r * sin(th);
            if (exact_force) {
                if (!isfinite(re) || !isfinite(im)) return V_FALSE;
                return num_make_complex(num_exact(num_make_float(re)), num_exact(num_make_float(im)));
            }
            return num_make_complex(num_make_float(re), num_make_float(im));
        }
    }
    /* Try complex literal: ends with 'i', e.g. +2i, 3+4i, 3-4i, +i, -i */
    size_t slen = strlen(s);
    if (slen >= 2 && s[slen-1] == 'i') {
        char *buf = (char *)gc_alloc_atomic(slen+1);
        memcpy(buf, s, slen - 1);
        buf[slen - 1] = '\0';
        /* Pure +i / -i */
        if (strcmp(buf, "+") == 0) return num_make_complex(vfix(0), vfix(1));
        if (strcmp(buf, "-") == 0) return num_make_complex(vfix(0), vfix(-1));
        /* Find split: rightmost + or - not at pos 0 and not after e/E */
        int split = -1;
        for (int k = (int)slen - 2; k > 0; k--) {
            char prev = buf[k - 1];
            /* A sign after e/E is an exponent's, where e is not a digit:
             * from radix 15 on it is ("#x1e+2i" is 30+2i, #521). */
            bool exp_sign = radix < 15 && (prev == 'e' || prev == 'E');
            if ((buf[k] == '+' || buf[k] == '-') && !exp_sign) {
                split = k;
                break;
            }
        }
        if (split > 0) {
            char *rstr = (char *)gc_alloc_atomic((size_t)split + 1);
            memcpy(rstr, buf, (size_t)split);
            rstr[split] = '\0';
            const char *istr = buf + split;
            /* Each part is a real number (#513): text ending in 'i' is
             * itself complex ("1+2i+3i" read as a complex with a complex
             * real part, nested once per term, and parsing it recursed once
             * per term too). Refused before parsing, so no recursion. From
             * radix 19 on 'i' is a digit, and the vis_complex checks below
             * are what refuse a complex part. */
            if (radix < 19 && (rstr[split - 1] == 'i' || buf[slen - 2] == 'i')) return V_FALSE;
            /* From radix 19 on there is no exponent marker either ('e' is a
             * digit), so a part has a sign only at its start; one further in
             * would make the part complex text again ("1+1i+1i" in radix
             * 36), parsed by recursion once per term. */
            if (radix >= 19 && (strpbrk(rstr + 1, "+-") || strpbrk(istr + 1, "+-"))) return V_FALSE;
            val_t re = parse_number(rstr, radix, exact_force, inexact_force);
            if (vis_false(re) || vis_complex(re)) return V_FALSE;
            val_t im;
            if (strcmp(istr, "+") == 0)      im = vfix(1);
            else if (strcmp(istr, "-") == 0) im = vfix(-1);
            else { im = parse_number(istr, radix, exact_force, inexact_force); }
            if (vis_false(im) || vis_complex(im)) return V_FALSE;
            return num_make_complex(re, im);
        } else {
            /* Pure imaginary, no real part */
            if (radix < 19 && buf[slen - 2] == 'i') return V_FALSE;   /* "2ii": not a real part */
            val_t im = parse_number(buf, radix, exact_force, inexact_force);
            if (vis_false(im) || vis_complex(im)) return V_FALSE;
            return num_make_complex(vfix(0), im);
        }
    }
    /* Try quaternion literal: ends with 'k', e.g. 4k, 1+2i+3j+4k, +k, -k
     * Terms: a (real), bi, cj, dk — any subset, in order.
     * Bare unit suffixes (+k, -j) get coefficient 1. */
    /* From radix 19 on i, j and k are digits: quaternion text would be
     * ambiguous there, so it is not taken (#531). */
    /* A quaternion holds doubles, so #e on its text gives no number (#534;
     * it gave an inexact quaternion). */
    if (slen >= 2 && s[slen-1] == 'k' && radix < 19 && !exact_force) {
        char *buf = (char *)gc_alloc_atomic(slen + 1);
        memcpy(buf, s, slen);
        buf[slen] = '\0';
        /* collect positions where a new signed term starts: at most four
         * terms (real, i, j, k); text with more is not a quaternion (#534:
         * splits past the eighth were dropped) */
        int splits[5]; int nsplits = 0;
        splits[nsplits++] = 0;
        for (int ki = 1; ki < (int)slen; ki++) {
            if ((buf[ki] == '+' || buf[ki] == '-') &&
                !(radix < 15 && (buf[ki-1] == 'e' || buf[ki-1] == 'E'))) {   /* #521 */
                if (nsplits == 4) return V_FALSE;
                splits[nsplits++] = ki;
            }
        }
        double qa = 0, qb = 0, qc = 0, qd = 0;
        bool ok = true;
        int last_part = -1;   /* 0 real, 1 i, 2 j, 3 k: each once, in this order (#534) */
        for (int t = 0; t < nsplits && ok; t++) {
            int ts = splits[t];
            int te = (t + 1 < nsplits) ? splits[t+1] : (int)slen;
            char suffix = buf[te-1];
            char sign = '+';
            int ns = ts;
            if (buf[ts] == '+' || buf[ts] == '-') { sign = buf[ts]; ns++; }
            int nl = (te - ns) - (suffix=='i' || suffix=='j' || suffix=='k' ? 1 : 0);
            int part = suffix == 'i' ? 1 : suffix == 'j' ? 2 : suffix == 'k' ? 3 : 0;
            /* Each part once, in the order real, i, j, k ("1j+2i+3k" and
             * "1k+2k" are not quaternions), and a real part has digits: an
             * empty term ("5++2k") is not a real part of 1 (#534). */
            if (part <= last_part || (part == 0 && nl <= 0) || ns >= te) { ok = false; break; }
            last_part = part;
            double val = 1.0;
            /* +inf.0, -inf.0, +nan.0 (R7RS: the sign is part of the
             * spelling), as the writer prints a non-finite part (#549). */
            bool signed_term = buf[ts] == '+' || buf[ts] == '-';
            if (signed_term && nl == 5 && !memcmp(buf + ns, "inf.0", 5)) {
                val = 1.0 / 0.0;
            } else if (signed_term && nl == 5 && !memcmp(buf + ns, "nan.0", 5)) {
                val = 0.0 / 0.0;
                sign = '+';   /* a NaN has no sign in curry's output */
            } else if (nl > 0 && radix != 10) {
                /* The coefficient in the literal's radix (#531): it was read
                 * as decimal whatever the radix (#x10+2j+3k was 10+0i+2j+3k).
                 * A coefficient ending in i/j/k is not one, refused before
                 * parsing so that "1kkk..." does not recurse per letter. */
                char last = buf[ns + nl - 1];
                if (last == 'i' || last == 'j' || last == 'k') { ok = false; break; }
                char *term = (char *)gc_alloc_atomic((size_t)nl + 1);
                memcpy(term, buf + ns, (size_t)nl); term[nl] = '\0';
                val_t tv = parse_number(term, radix, false, false);
                /* An integer, as in radix 10 (which takes decimal digits and
                 * no ratio): #x1/2+3k is not a quaternion either. */
                if (!(vis_fixnum(tv) || vis_bignum(tv))) {
                    ok = false; break;
                }
                val = num_to_double(tv);
            } else if (nl > 0) {
                /* strtod takes more than a decimal number: white space, a C
                 * hex float, "inf", "nan". "1+ 5k", "1+0x10k" and the
                 * identifier nank were quaternions (#410). */
                if (!plain_decimal(buf + ns, nl)) { ok = false; break; }
                char *ep;
                val = strtod(buf + ns, &ep);
                if (ep != buf + ns + nl) { ok = false; break; }
            }
            if (sign == '-') val = -val;
            if      (suffix == 'i') qb = val;
            else if (suffix == 'j') qc = val;
            else if (suffix == 'k') qd = val;
            else                    qa = val;
        }
        if (ok) return num_make_quat(qa, qb, qc, qd);
    }
    return V_FALSE; /* not a number */
}

/* ---- String reading ---- */

/* #538: text of n hex digits naming a Unicode scalar value (at most U+10FFFF,
 * not a surrogate). */
static bool hex_scalar_value(const char *d, int n, uint32_t *out) {
    if (n <= 0) return false;
    /* Leading zeros do not count toward the length (R7RS sets no limit). */
    int z = 0;
    while (z < n - 1 && d[z] == '0') z++;
    d += z; n -= z;
    if (n > 6) {   /* more than U+10FFFF, if they are hex digits at all */
        for (int i = 0; i < n; i++) if (!isxdigit((unsigned char)d[i])) return false;
        return false;
    }
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        int c = (unsigned char)d[i], h;
        if (c >= '0' && c <= '9') h = c - '0';
        else if (c >= 'a' && c <= 'f') h = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') h = c - 'A' + 10;
        else return false;
        v = v * 16 + (uint32_t)h;
    }
    if (v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return false;
    *out = v;
    return true;
}

/* The rest of a \xHHHH; escape (the x already read), in a string or a
 * |symbol|: hex digits, then ';' (#538: it read up to the next ';' wherever
 * that was, even past the closing quote, and took any text as hex). */
static void read_hex_escape(val_t port, StrBuf *sb) {
    int c;
    char hex[16]; int nh = 0; bool any = false;
    while ((c = peek_char_port(port)) != -1 && c < 128 && isxdigit(c)) {
        any = true;
        if (!(nh == 0 && c == '0')) {   /* leading zeros are not kept */
            if (nh < (int)sizeof hex - 1) hex[nh] = (char)c;
            nh++;
        }
        next_char(port);
    }
    if (any && nh == 0) hex[nh++] = '0';   /* \x0; \x000; */
    if (peek_char_port(port) != ';')
        read_error("\\x escape: hex digits must end with ';'");
    next_char(port);
    uint32_t cp;
    if (nh >= (int)sizeof hex || !hex_scalar_value(hex, nh, &cp))
        read_error("\\x escape: not a Unicode scalar value");
    sb_push_utf8(sb, cp);
}

/* |a symbol| (R7RS 7.1.1), the opening bar already read. Never case-folded. */
static val_t read_bar_symbol(val_t port) {
    StrBuf sb; sb_init(&sb);
    int c;
    while ((c = next_char(port)) != -1 && c != '|') {
        if (c != '\\') { sb_push_utf8(&sb, (uint32_t)c); continue; }
        switch (next_char(port)) {
        case 'a':  sb_push(&sb, '\a'); break;
        case 'b':  sb_push(&sb, '\b'); break;
        case 't':  sb_push(&sb, '\t'); break;
        case 'n':  sb_push(&sb, '\n'); break;
        case 'r':  sb_push(&sb, '\r'); break;
        case '|':  sb_push(&sb, '|');  break;
        case '"':  sb_push(&sb, '"');  break;
        case '\\': sb_push(&sb, '\\'); break;
        case 'x':  read_hex_escape(port, &sb); break;
        default:   read_error("unknown escape in |symbol|");
        }
    }
    if (c == -1) read_error("unterminated |symbol|");
    sb.buf[sb.len] = '\0';
    return sym_intern(sb.buf, (uint32_t)sb.len);
}

static val_t read_string(val_t port) {
    StrBuf sb; sb_init(&sb);
    int c;
    while ((c = next_char(port)) != -1 && c != '"') {
        if (c == '\\') {
            int esc = next_char(port);
            switch (esc) {
            case 'n':  sb_push(&sb, '\n'); break;
            case 't':  sb_push(&sb, '\t'); break;
            case 'r':  sb_push(&sb, '\r'); break;
            case '"':  sb_push(&sb, '"');  break;
            case '\\': sb_push(&sb, '\\'); break;
            case '0':  sb_push(&sb, '\0'); break;
            case 'a':  sb_push(&sb, '\a'); break;
            case 'b':  sb_push(&sb, '\b'); break;
            case 'x': read_hex_escape(port, &sb); break;
            case '\n': /* line continuation: skip whitespace */
                while (isspace(peek_char_port(port))) next_char(port);
                break;
            default:
                read_error("unknown escape in string");
            }
        } else {
            sb_push_utf8(&sb, (uint32_t)c);
        }
    }
    if (c == -1) read_error("unterminated string literal");
    sb.buf[sb.len] = '\0';
    String *str = (String *)gc_alloc_atomic(sizeof(String) + sb.len + 1);
    str->hdr.type  = T_STRING;
    str->hdr.flags = 0;
    str->ilen = (uint32_t)sb.len;
    str->hash = 0;
    str->orig_cap = (uint32_t)sb.len; str->ext = NULL;
    memcpy(str->data, sb.buf, sb.len + 1);
    return vptr(str);
}

/* ---- Character reading ---- */

static val_t read_char_literal(val_t port) {
    /* #\ has been consumed.  Read the rest of the name. */
    StrBuf sb; sb_init(&sb);
    int c = next_char(port);
    if (c == -1) read_error("unexpected EOF in character literal");
    int first_cp = c;   /* next_char() already decodes full UTF-8 codepoints;
                          * sb_push below truncates to a byte, so the single-
                          * character case (sb.len == 1) must return this,
                          * not a byte reconstructed from the truncated
                          * buffer — named literals ("space", "newline", ...)
                          * and \xHHHH escapes are ASCII-only and unaffected. */
    sb_push(&sb, (char)c);
    bool non_ascii = c >= 0x80;
    /* Peek: if more non-delimiter chars follow, it's a named char */
    while (!is_delimiter(peek_char_port(port))) {
        c = next_char(port); sb_push(&sb, (char)c);
        if (c >= 0x80) non_ascii = true;
    }
    sb.buf[sb.len] = '\0';

    if (sb.len == 1)              return vchr((uint32_t)first_cp);
    if (as_port(port)->flags & PORT_FOLD_CASE)   /* names are ASCII (#550) */
        for (uint32_t k = 0; k < sb.len; k++) sb.buf[k] = (char)tolower((unsigned char)sb.buf[k]);
    /* Names and #\x digits are ASCII; sb keeps only the low byte of each
     * character, so #\x1\u0141 read as #\x1A and a name could match by
     * its low bytes (#538 review). */
    if (non_ascii)                read_error("unknown character name");
    if (!strcmp(sb.buf,"space"))  return vchr(' ');
    if (!strcmp(sb.buf,"newline"))return vchr('\n');
    if (!strcmp(sb.buf,"tab"))    return vchr('\t');
    if (!strcmp(sb.buf,"return")) return vchr('\r');
    if (!strcmp(sb.buf,"null"))   return vchr(0);
    if (!strcmp(sb.buf,"escape")) return vchr(27);
    if (!strcmp(sb.buf,"delete")) return vchr(127);
    if (!strcmp(sb.buf,"alarm"))  return vchr(7);
    if (!strcmp(sb.buf,"backspace")) return vchr(8);
    if (sb.buf[0] == 'x' && sb.len > 1) {
        /* #538: only hex digits naming a Unicode scalar value (#\xZZZZ was
         * U+0000, #\x110000 and the surrogate #\xD800 were characters). */
        uint32_t cp;
        if (!hex_scalar_value(sb.buf + 1, (int)sb.len - 1, &cp))
            read_error("#\\x: not a Unicode scalar value");
        return vchr(cp);
    }
    read_error("unknown character name");
}

/* ---- List reading ---- */

/* Forward declarations (mutually recursive: read_list_tail's non-dot case
 * defers to read_list for the next element; read_list defers to
 * read_list_tail for everything after its own head element). */
static val_t read_datum(val_t port);

/* #554: what a comment (#; #| #! directive) is followed by. A comment just
 * before a closing parenthesis or the end of input leaves no datum; the
 * reader returns this marker, which the list reader takes as no element
 * and scm_read as "read again". It never ends up in data: wrap1, a dotted
 * tail and #e/#i refuse it. (a #;b) and (a #!fold-case) raised. */
static struct { Hdr hdr; } g_comment_mark_obj __attribute__((aligned(16)));
#define COMMENT_MARK (vptr(&g_comment_mark_obj))

static val_t read_after_comment(val_t port) {
    skip_whitespace(port);
    int c = peek_char_port(port);
    /* '.' too: in a list, a dot after a comment ((a #;b . c)) is the list's
     * dot, which only the list reader handles; read_datum took it as the
     * symbol |.| (#554 review). */
    if (c == ')' || c == ']' || c == -1 || c == '.') return COMMENT_MARK;
    return read_datum(port);
}

static val_t datum_or_error(val_t v, const char *what) {
    if (v == COMMENT_MARK) read_error(what);
    return v;
}

/* ---- Datum labels: #n= and #n# (R7RS 2.4) ----
 *
 * Every #n#, before or after its datum is complete, reads as the label's
 * placeholder. read_top() then replaces each placeholder by its datum. It
 * starts from the result and also from every label's datum, since one defined
 * in discarded data (#;) is reachable only through references to it. Labels
 * are local to one outermost datum. */

/* An open-addressing map from a nonzero-tagged key to a value; key 0 is free.
 * Label numbers and addresses both come from the input or the heap, so the
 * hash is seeded with an address. */
typedef struct { uint64_t key; val_t val; } MapSlot;
typedef struct { MapSlot *v; size_t len, cap; } Map;

static size_t map_index(const Map *m, uint64_t key) {
    uint64_t h = key ^ (uint64_t)(uintptr_t)m->v;
    h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9u;
    h = (h ^ (h >> 27)) * 0x94d049bb133111ebu;
    size_t i = (size_t)(h ^ (h >> 31)) & (m->cap - 1);
    while (m->v[i].key && m->v[i].key != key) i = (i + 1) & (m->cap - 1);
    return i;
}

/* The slot for key, which is added with value V_UNDEF if it is not there. */
static MapSlot *map_slot(Map *m, uint64_t key, bool *added) {
    if (2 * (m->len + 1) > m->cap) {
        Map big = { NULL, m->len, m->cap ? m->cap * 2 : 16 };
        big.v = (MapSlot *)gc_alloc(big.cap * sizeof(MapSlot));
        memset(big.v, 0, big.cap * sizeof(MapSlot));
        for (size_t i = 0; i < m->cap; i++)
            if (m->v[i].key) big.v[map_index(&big, m->v[i].key)] = m->v[i];
        *m = big;
    }
    MapSlot *s = &m->v[map_index(m, key)];
    *added = !s->key;
    if (*added) { s->key = key; s->val = V_UNDEF; m->len++; }
    return s;
}

typedef struct {
    Map  map;               /* label number + 1 -> placeholder */
    bool used;              /* some #n# was read, so there is something to patch */
} LabelTable;

/* Points at the table on read_top's stack, where the collector sees it. Only
 * followed during the read that set it, so a read that raises may leave it. */
static _Thread_local LabelTable *g_labels;

/* A placeholder is a pair (mark . datum); the mark is in no user data. */
static struct { Hdr hdr; } g_label_mark_obj __attribute__((aligned(16)));
#define LABEL_MARK (vptr(&g_label_mark_obj))

static bool is_placeholder(val_t v) { return vis_pair(v) && vcar(v) == LABEL_MARK; }

/* The datum a placeholder stands for, through any chain of labels, or the
 * placeholder whose datum is still being read. Chains are shortened, so that a
 * long one is walked once. */
static val_t label_value(val_t v) {
    val_t d = v;
    while (is_placeholder(d) && as_pair(d)->cdr != V_UNDEF) d = as_pair(d)->cdr;
    while (v != d && is_placeholder(v)) {
        val_t next = as_pair(v)->cdr; as_pair(v)->cdr = d; v = next;
    }
    return d;
}

static val_t read_label(val_t port, int first_digit) {
    uint64_t n = (uint64_t)(first_digit - '0');
    int c;
    while ((c = peek_char_port(port)) >= '0' && c <= '9') {
        if (n > (UINT64_MAX - 9) / 10) read_error("datum label too large");
        n = n * 10 + (uint64_t)(next_char(port) - '0');
    }
    if (c != '=' && c != '#') read_error("unknown # syntax");
    next_char(port);
    LabelTable *t = g_labels;
    bool added;
    if (c == '#') {
        MapSlot *slot = map_slot(&t->map, n + 1, &added);
        if (added) read_error("reference to an undefined datum label");
        t->used = true;
        return slot->val;
    }
    MapSlot *slot = map_slot(&t->map, n + 1, &added);
    if (!added) read_error("datum label defined twice");
    Pair *ph = CURRY_NEW(Pair);
    ph->hdr.type = T_PAIR; ph->hdr.flags = 0;
    ph->car = LABEL_MARK; ph->cdr = V_UNDEF;
    slot->val = vptr(ph);      /* slot is not used again: the map may grow */
    as_port(port)->flags |= PORT_HAS_LABELS;

    val_t datum = read_datum(port);
    if (datum == COMMENT_MARK || vis_eof(datum)) read_error("expected a datum after a datum label");
    /* #1=#0# names another label's datum, which may not be complete yet; a
     * chain that leads back here names nothing. */
    if (label_value(datum) == vptr(ph)) read_error("datum label refers only to itself");
    ph->cdr = datum;
    return datum;
}

typedef struct { Map seen; val_t *v; size_t len, cap; } Patch;

/* Queue a pair or vector, once. */
static void patch_queue(Patch *p, val_t v) {
    if (!vis_pair(v) && !vis_vector(v)) return;
    bool added;
    map_slot(&p->seen, (uint64_t)v, &added);
    if (!added) return;
    if (p->len == p->cap) {
        size_t cap = p->cap ? p->cap * 2 : 64;
        val_t *nv = (val_t *)gc_alloc(cap * sizeof(val_t));
        if (p->len) memcpy(nv, p->v, p->len * sizeof(val_t));
        p->v = nv; p->cap = cap;
    }
    p->v[p->len++] = v;
}

static void patch_slot(Patch *p, val_t *slot) {
    if (is_placeholder(*slot)) *slot = label_value(*slot);
    patch_queue(p, *slot);
}

/* Replace every placeholder in the result and in the labels' data, returning
 * the result, which may be one itself. */
static val_t patch_labels(const LabelTable *t, val_t root) {
    Patch p = { { NULL, 0, 0 }, NULL, 0, 0 };
    patch_slot(&p, &root);
    for (size_t i = 0; i < t->map.cap; i++) {
        if (!t->map.v[i].key) continue;
        val_t datum = label_value(t->map.v[i].val);
        patch_queue(&p, datum);
    }
    while (p.len) {
        val_t v = p.v[--p.len];
        if (vis_pair(v)) {
            patch_slot(&p, &as_pair(v)->car);
            patch_slot(&p, &as_pair(v)->cdr);
        } else {
            Vector *vec = as_vec(v);
            for (uint32_t i = 0; i < vec->len; i++) patch_slot(&p, &vec->data[i]);
        }
    }
    return root;
}

/* One outermost datum, with its own labels. */
static val_t read_top(val_t port) {
    LabelTable table = { { NULL, 0, 0 }, false };
    LabelTable *outer = g_labels;
    g_labels = &table;
    val_t result = read_datum(port);
    while (result == COMMENT_MARK) result = read_datum(port);   /* #554 */
    if (table.used) result = patch_labels(&table, result);
    g_labels = outer;
    return result;
}

static val_t read_list(val_t port, int close_ch);
static val_t read_list_at(val_t port, int close_ch, bool first);

/* A list element whose token starts with '.': a decimal with no digits
 * before the point (".3", ".5e2" -- R7RS 7.1.1) is a number, anything
 * else (e.g. "...", ".foo") a symbol. Only a bare "." is a dot marker,
 * and callers handle that before building the token. */
/* A token that is not a number, as a symbol: folded first when the port has
 * read #!fold-case (#550). Case does not matter in number text either
 * (R7RS 7.1.1), so the folded text is tried as a number again: +INF.0 and
 * 1+2I were interned as symbols spelled like numbers (#550 review). */
static val_t token_symbol(val_t port, const char *buf, uint32_t len) {
    if (!(as_port(port)->flags & PORT_FOLD_CASE)) return sym_intern(buf, len);
    val_t f = scm_string_foldcase_bytes(buf, len);
    uint32_t fl;
    const char *fb = str_view(as_str(f), &fl);
    if (strlen(fb) == fl) {
        if (!strcmp(fb, "+inf.0")) return num_make_float(1.0/0.0);
        if (!strcmp(fb, "-inf.0")) return num_make_float(-1.0/0.0);
        if (!strcmp(fb, "+nan.0") || !strcmp(fb, "-nan.0")) return num_make_float(0.0/0.0);
        val_t num = parse_number(fb, 10, false, false);
        if (!vis_false(num)) return num;
    }
    return sym_intern(fb, fl);
}

static val_t dot_token_datum(val_t port, const char *buf, uint32_t len) {
    /* parse_number reads a C string, so a NUL inside the token would
     * silently truncate it; such a token is never a number. */
    if (strlen(buf) == len) {
        val_t num = parse_number(buf, 10, false, false);
        if (!vis_false(num)) return num;
    }
    return token_symbol(port, buf, len);   /* folded too (#550 review) */
}

/* Given the reader is positioned right after one list element (post-
 * skip_whitespace), determines and returns the *rest* of the list: a
 * dotted-pair tail if "." is immediately followed by a delimiter (read one
 * more datum, then require close_ch); an ordinary element if "." starts a
 * longer token instead (e.g. the ellipsis identifier "..."), read as this
 * list's next element via the same dot-vs-symbol check applied to
 * whatever follows *it*; or, if the current character isn't "." at all,
 * an ordinary recursive read_list continuation.
 *
 * This one function is used both right after read_list's own head element
 * and, recursively, right after a "starts with '.'" element it reads
 * itself — previously that second case unconditionally called read_list,
 * which (having no way to know a real dotted-pair "." might immediately
 * follow) would read that dot as a *fresh* bare "." symbol rather than
 * recognizing the dotted tail, e.g. misreading "(a ... . tail)" as
 * (a ... (. tail)) instead of (a ... . tail) — because "..." itself is
 * only reachable via the "starts with '.'" branch (its own first
 * character is a literal '.'), and nothing re-checked for a genuine
 * dotted tail immediately following it. */
static val_t read_list_tail(val_t port, int close_ch) {
    /* Issue #129: read_list_tail and read_list (below) are mutually
     * recursive once per list element -- a flat list of tens of
     * thousands of elements, or a chain of dot-prefixed-symbol
     * elements specifically (this function's own direct self-
     * recursion just below, for "..."/".foo"-style tokens), previously
     * exhausted the real C stack with no bound at all and SIGSEGVed,
     * well before either of #125's own guards (eval()/ir_emit(), both
     * compile-time) are ever reached -- read happens first. Shares
     * check_c_stack_depth (src/runtime.c) with those two, the same way
     * ir_emit() shares it with eval() rather than each guarding a
     * private copy: it's the same real stack, the same "how close to
     * the top" answer regardless of which caller asks. */
    check_c_stack_depth("read");
    skip_whitespace(port);
    int elem_line = port_line(port);
    int c = peek_char_port(port);
    if (c == '.') {
        next_char(port);
        if (is_delimiter(peek_char_port(port))) {
            /* Dotted pair: this IS the list's improper tail. */
            skip_whitespace(port);
            val_t cdr = datum_or_error(read_datum(port), "expected a datum after dot");
            skip_whitespace(port);
            /* only a comment may stand between the tail and the closing
             * parenthesis: (a . b #;c) is (a . b) (#554) */
            if (peek_char_port(port) != close_ch && read_datum(port) != COMMENT_MARK)
                read_error("expected closing paren after dot");
            skip_whitespace(port);
            if (next_char(port) != close_ch) read_error("expected closing paren after dot");
            return cdr;
        }
        /* A symbol starting with '.' (e.g. "..."); read it as this list's
         * next element and continue — checking again for a dotted tail
         * (or another such symbol) after it, not assuming a plain datum
         * comes next. */
        StrBuf sb; sb_init(&sb);
        sb_push(&sb, '.');
        while (!is_delimiter(peek_char_port(port))) {
            sb_push_utf8(&sb, (uint32_t)next_char(port));
        }
        sb.buf[sb.len] = '\0';
        val_t sym = dot_token_datum(port, sb.buf, (uint32_t)sb.len);
        val_t rest = read_list_tail(port, close_ch);
        Pair *p = CURRY_NEW(Pair);
        p->hdr.type = T_PAIR; p->hdr.flags = (uint32_t)elem_line;
        p->car = sym; p->cdr = rest;
        return vptr(p);
    }
    return read_list_at(port, close_ch, false);
}

static val_t read_list(val_t port, int close_ch) {
    return read_list_at(port, close_ch, true);
}

/* first: this is the list's first element (a dot here is an error); else
 * an element after it, where read_list_tail handles a dot. */
static val_t read_list_at(val_t port, int close_ch, bool first) {
    /* See read_list_tail's identical comment just above (issue #129) --
     * this function is the other half of the same mutually-recursive
     * pair, called once per list element in both directions. */
    check_c_stack_depth("read");
    skip_whitespace(port);
    int c = peek_char_port(port);
    if (c == close_ch) { next_char(port); return V_NIL; }
    if (c == -1)  read_error("unexpected EOF in list");

    /* Source line of this element, stamped on its cons cell's hdr.flags
       (pairs never use flags otherwise) for compiler line tracking. */
    int elem_line = port_line(port);

    /* A dot cannot be the very first token of a list: R7RS's grammar is
     * "(datum*)" or "(datum+ . datum)" -- at least one datum must precede
     * the dot, so "(. r)" matches neither production and is invalid,
     * unlike "(a . r)" or a bare "r". Only read_list_tail (consulted for
     * every element AFTER the first) has ever checked for this -- this
     * function previously read its own head element via a plain
     * read_datum call with no dot-awareness at all, so "(. r)" read "."
     * itself as an ordinary one-character symbol token for the head, then
     * "r" as an unrelated second element, silently producing the
     * 2-element list (|.| r) instead of rejecting the input (confirmed:
     * (pair? '(. r)) => #t, (length '(. r)) => 2).
     *
     * Handled with the exact same technique read_list_tail already uses
     * for its own "starts with '.'" case just below (build the token
     * manually via sb_push, rather than trying to "un-read" the dot back
     * onto the port -- port_unread_char is declared in port.h but was
     * never actually implemented anywhere, confirmed by this fix
     * initially trying to call it and failing to link), so "..."/".foo"
     * (a symbol merely starting with '.') read correctly as the head
     * element here too, not just after read_list_tail; only a BARE "."
     * with nothing else in the token is ever treated as a dot marker. */
    val_t head;
    if (c == '.') {
        next_char(port);
        if (is_delimiter(peek_char_port(port)))
            read_error("unexpected dot at start of list -- a datum must precede '.' in a dotted pair");
        StrBuf sb; sb_init(&sb);
        sb_push(&sb, '.');
        while (!is_delimiter(peek_char_port(port)))
            sb_push_utf8(&sb, (uint32_t)next_char(port));
        sb.buf[sb.len] = '\0';
        head = dot_token_datum(port, sb.buf, (uint32_t)sb.len);
    } else {
        head = read_datum(port);
        /* a comment just before the closing parenthesis: no element */
        if (head == COMMENT_MARK)
            return first ? read_list_at(port, close_ch, true) : read_list_tail(port, close_ch);
    }
    val_t rest = read_list_tail(port, close_ch);
    Pair *p = CURRY_NEW(Pair);
    p->hdr.type = T_PAIR; p->hdr.flags = (uint32_t)elem_line;
    p->car = head; p->cdr = rest;
    return vptr(p);
}

/* ---- Vector / bytevector ---- */

static val_t read_vector(val_t port) {
    /* Read a list then convert to vector */
    g_read_container_depth++;
    val_t lst = read_list(port, ')');
    g_read_container_depth--;
    uint32_t len = 0;
    val_t tmp = lst;
    while (vis_pair(tmp) && !is_placeholder(tmp)) { len++; tmp = vcdr(tmp); }
    Vector *v = CURRY_NEW_FLEX(Vector, len);
    v->hdr.type = T_VECTOR; v->hdr.flags = 0; v->len = len;
    for (uint32_t i = 0; i < len; i++) { v->data[i] = vcar(lst); lst = vcdr(lst); }
    return vptr(v);
}

static val_t read_bytevector(val_t port) {
    g_read_container_depth++;
    val_t lst = read_list(port, ')');
    g_read_container_depth--;
    uint32_t len = 0;
    val_t tmp = lst;
    while (vis_pair(tmp) && !is_placeholder(tmp)) { len++; tmp = vcdr(tmp); }
    Bytevector *bv = CURRY_NEW_FLEX_ATOM(Bytevector, len);
    bv->hdr.type = T_BYTEVECTOR; bv->hdr.flags = 0; bv->len = len;
    for (uint32_t i = 0; i < len; i++) {
        val_t e = label_value(vcar(lst));   /* #u8(#0=1 #0#) */
        intptr_t byte = vis_fixnum(e) ? vunfix(e) : -1;
        if (byte < 0 || byte > 255) read_error("bytevector element out of range");
        bv->data[i] = (uint8_t)byte;
        lst = vcdr(lst);
    }
    return vptr(bv);
}

/* ---- Shorthand wrappers ---- */

static val_t wrap1(val_t sym, val_t v) {
    datum_or_error(v, "expected a datum after a quote prefix");
    if (vis_eof(v)) read_error("expected a datum after a quote prefix");   /* ' at the end */
    Pair *inner = CURRY_NEW(Pair);
    inner->hdr.type = T_PAIR; inner->hdr.flags = 0;
    inner->car = v; inner->cdr = V_NIL;
    Pair *outer = CURRY_NEW(Pair);
    outer->hdr.type = T_PAIR; outer->hdr.flags = 0;
    outer->car = sym; outer->cdr = vptr(inner);
    return vptr(outer);
}

/* ---- Main reader ---- */

static val_t read_after_hash(val_t port);
/* #oct(e0 ... e7), with "#o" read and 'c' next: an octonion, as the writer
 * prints one (#554). */
static val_t read_octonion(val_t port) {
    next_char(port);   /* c */
    if (next_char(port) != 't' || next_char(port) != '(')
        read_error("expected #oct(");
    g_read_container_depth++;   /* as #( does: cuneiform numerals separate */
    val_t parts = read_list(port, ')');
    g_read_container_depth--;
    double e[8]; int n = 0;
    for (val_t p = parts; vis_pair(p); p = vcdr(p)) {
        val_t x = vcar(p);
        if (n == 8 || !(vis_fixnum(x) || vis_bignum(x) || vis_rational(x) || vis_flonum(x)))
            read_error("#oct( needs eight real numbers");
        e[n++] = num_to_double(x);
    }
    if (n != 8) read_error("#oct( needs eight real numbers");
    return num_make_oct(e);
}

/* After #e or #i (pfx is 'e' or 'i'). Number text is parsed as text, so
 * that #e1.1 is 11/10 and not the double nearest 1.1 turned exact, and a
 * second radix or exactness prefix goes to parse_number_prefixed (#i#e1 is
 * an error, as #e#i1.5 is: #554). A '#' that starts no such prefix (#s1;30,
 * #oct(...)) and anything that does not start like a number (a cuneiform
 * numeral) is read as a datum, which must be a number, and converted. */
static val_t read_exactness_prefixed(val_t port, char pfx) {
    const char *err = pfx == 'e' ? "invalid number after #e" : "invalid number after #i";
    int nx = peek_char_port(port);
    /* #e then white space, a comment, a closing parenthesis or the end is no
     * number (#550: it read the datum on the next line). */
    if (nx == -1 || nx == ')' || nx == ']' || nx == ';' || (nx < 128 && isspace(nx)))
        read_error(err);
    bool text = (nx >= '0' && nx <= '9') || nx == '+' || nx == '-' || nx == '.';
    val_t v;
    if (nx == '#') {
        next_char(port);
        int c2 = peek_char_port(port);
        if (c2 != -1 && c2 < 128 && strchr("xXbBoOdDeEiI", c2)) {
            StrBuf sb; sb_init(&sb);
            sb_push(&sb, '#'); sb_push(&sb, pfx); sb_push(&sb, '#');
            if (c2 == 'o' || c2 == 'O') {       /* #o..., or #oct( */
                sb_push(&sb, (char)next_char(port));
                if (peek_char_port(port) == 'c') {
                    val_t o = read_octonion(port);
                    return pfx == 'e' ? num_exact(o) : num_inexact(o);
                }
            }
            while (!is_delimiter(peek_char_port(port)) && peek_char_port(port) < 128)
                sb_push(&sb, (char)next_char(port));
            sb.buf[sb.len] = '\0';
            v = parse_number_prefixed(sb.buf, 10);
            if (vis_false(v)) read_error(err);
            return v;
        }
        v = datum_or_error(read_after_hash(port), err);   /* #s1;30, #oct(...) */
    } else if (text) {
        StrBuf sb; sb_init(&sb);
        sb_push(&sb, '#'); sb_push(&sb, pfx);
        while (!is_delimiter(peek_char_port(port)) && peek_char_port(port) < 128)
            sb_push(&sb, (char)next_char(port));
        sb.buf[sb.len] = '\0';
        v = parse_number_prefixed(sb.buf, 10);
        if (vis_false(v)) read_error(err);
        return v;
    } else {
        v = datum_or_error(read_datum(port), err);
    }
    /* #e(1 2), #e"1", #ex returned the datum unchanged (#554) */
    if (!vis_number(v)) read_error(err);
    return pfx == 'e' ? num_exact(v) : num_inexact(v);
}

/* What follows a '#' (the '#' itself already read): the read_datum case,
 * also used by #e and #i for a '#' that starts no number prefix (#554). */
static val_t read_after_hash(val_t port) {
        /* '#' followed by white space or the end of input is no syntax. Not
         * consumed, so a REPL that drops the rest of the line after a read
         * error does not drop the next line too (#540 review). */
        int h = peek_char_port(port);
        if (h == -1 || (h < 128 && isspace(h))) read_error("unknown # syntax");
        next_char(port);
        if (h >= '0' && h <= '9') return read_label(port, h);
        switch (h) {
        /* R6RS syntax abbreviations: #'x #`x #,x #,@x */
        case '\'': return wrap1(S_SYNTAX,     read_datum(port));
        case '`':  return wrap1(S_QUASISYNTAX, read_datum(port));
        case ',': {
            int next = peek_char_port(port);
            if (next == '@') { next_char(port); return wrap1(S_UNSYNTAX_SPLICING, read_datum(port)); }
            return wrap1(S_UNSYNTAX, read_datum(port));
        }
        case 't': case 'T': case 'f': case 'F': {
            /* #t #true #f #false, in any case (R7RS 2.1, #554). The whole
             * word is read: it consumed "rue"/"alse" unchecked, so #tXY was
             * #t followed by the symbol Y. */
            char w[8]; int n = 0;
            w[n++] = (char)tolower(h);
            int p;
            while ((p = peek_char_port(port)) != -1 && !is_delimiter(p) && p < 0x80 && n < 7) {
                w[n++] = (char)tolower(p); next_char(port);
            }
            w[n] = '\0';
            if (!is_delimiter(peek_char_port(port))) read_error("unknown # syntax");
            if (!strcmp(w, "t") || !strcmp(w, "true"))  return V_TRUE;
            if (!strcmp(w, "f") || !strcmp(w, "false")) return V_FALSE;
            read_error("unknown # syntax");
        }
        case '\\': return read_char_literal(port);
        case '(':  return read_vector(port);
        case 'u': case 'U':  {
            /* #u8( (#U8( too, #554) */
            /* Peek before taking each: a newline after #u is left unread, so
             * a REPL that drops the rest of the line keeps the next one. */
            if (peek_char_port(port) != '8') read_error("expected #u8(");
            next_char(port);
            if (peek_char_port(port) != '(') read_error("expected #u8(");
            next_char(port);
            return read_bytevector(port);
        }
        case '|': {
            /* Block comment #| ... |# (nestable) */
            int depth = 1, prev = 0;
            while (depth > 0) {
                int ch = next_char(port);
                if (ch == -1) read_error("unterminated block comment");
                if (prev == '#' && ch == '|') depth++;
                if (prev == '|' && ch == '#') depth--;
                prev = ch;
            }
            return read_after_comment(port); /* continue reading */
        }
        case '!': {
            /* #!fold-case and #!no-fold-case are directives (R7RS 2.1): they
             * set how the rest of the port's identifiers and character names
             * are read, and the datum after them on the same line is read
             * as usual (#550: the whole line was dropped). Any other #! is a
             * shebang line, skipped to its end. */
            StrBuf dw; sb_init(&dw);
            int ch;
            /* ASCII only: sb_push keeps one byte of a character, and a
             * non-ASCII one could match by its low byte (#550 review). */
            while ((ch = peek_char_port(port)) != -1 && !is_delimiter(ch) && ch < 0x80 && dw.len < 16) {
                sb_push(&dw, (char)ch); next_char(port);
            }
            dw.buf[dw.len] = '\0';
            if (is_delimiter(peek_char_port(port)) && peek_char_port(port) < 0x80) {
                if (!strcmp(dw.buf, "fold-case")) {
                    as_port(port)->flags |= PORT_FOLD_CASE;
                    return read_after_comment(port);
                }
                if (!strcmp(dw.buf, "no-fold-case")) {
                    as_port(port)->flags &= (uint8_t)~PORT_FOLD_CASE;
                    return read_after_comment(port);
                }
            }
            while ((ch = next_char(port)) != -1 && ch != '\n') {}
            return read_after_comment(port);
        }
        case ';': /* datum comment: skip next datum */
            datum_or_error(read_datum(port), "expected a datum after #;");
            return read_after_comment(port);
        case ':': {
            /* #:keyword — Guile/Racket-style keyword symbol, interned as "#:name" */
            StrBuf sb; sb_init(&sb);
            sb_push(&sb, '#'); sb_push(&sb, ':');
            while (!is_delimiter(peek_char_port(port)))
                sb_push_utf8(&sb, (uint32_t)next_char(port));
            sb.buf[sb.len] = '\0';
            return sym_intern(sb.buf, (uint32_t)sb.len);
        }
        /* Numeric prefixes */
        case 'b': case 'B': {
            /* binary number follows */
            StrBuf sb; sb_init(&sb);
            while (!is_delimiter(peek_char_port(port))) sb_push(&sb, (char)next_char(port));
            sb.buf[sb.len]='\0';
            { val_t v = parse_number_prefixed(sb.buf, 2);
              /* not a number in this radix: an error, not the value #f */
              if (vis_false(v)) read_error("invalid number after #b");
              return v; }
        }
        case 'o': case 'O': {
            /* #oct(e0 ... e7): an octonion, as the writer prints one (#554).
             * 'c' is no octal digit, so this does not take any octal text. */
            if (peek_char_port(port) == 'c') return read_octonion(port);
            StrBuf sb; sb_init(&sb);
            while (!is_delimiter(peek_char_port(port))) sb_push(&sb, (char)next_char(port));
            sb.buf[sb.len]='\0';
            { val_t v = parse_number_prefixed(sb.buf, 8);
              /* not a number in this radix: an error, not the value #f */
              if (vis_false(v)) read_error("invalid number after #o");
              return v; }
        }
        case 'd': case 'D': {
            StrBuf sb; sb_init(&sb);
            while (!is_delimiter(peek_char_port(port))) sb_push(&sb, (char)next_char(port));
            sb.buf[sb.len]='\0';
            { val_t v = parse_number_prefixed(sb.buf, 10);
              /* not a number in this radix: an error, not the value #f */
              if (vis_false(v)) read_error("invalid number after #d");
              return v; }
        }
        case 'x': case 'X': {
            StrBuf sb; sb_init(&sb);
            while (!is_delimiter(peek_char_port(port))) sb_push(&sb, (char)next_char(port));
            sb.buf[sb.len]='\0';
            { val_t v = parse_number_prefixed(sb.buf, 16);
              /* not a number in this radix: an error, not the value #f */
              if (vis_false(v)) read_error("invalid number after #x");
              return v; }
        }
        case 'e': case 'E': return read_exactness_prefixed(port, 'e');
        case 'i': case 'I': return read_exactness_prefixed(port, 'i');
        case 's': case 'S': {
            /* #s — Neugebauer/sexagesimal literal: digits,commas[;frac,digits]
             * ';' is the Neugebauer radix point, but only ONE is allowed per
             * literal (everything after a second ';' is a Scheme line comment).
             * Read until whitespace or list-punctuation; stop at ';' once the
             * radix-point semicolon has already been consumed. */
            StrBuf sb; sb_init(&sb);
            bool seen_semi = false;
            int ch;
            while ((ch = peek_char_port(port)) != -1
                   && !isspace((unsigned char)ch)
                   && ch != '(' && ch != ')' && ch != '"'
                   && ch != '[' && ch != ']'
                   && !(ch == ';' && seen_semi)) {
                if (ch == ';') seen_semi = true;
                sb_push(&sb, (char)next_char(port));
            }
            if (sb.len == 0)
                read_error("empty sexagesimal literal after #s");
            sb.buf[sb.len] = '\0';
            /* An optional sign: #s-1,10 is -70 (the writer emits this form
             * for a negative multi-place number inside a list). */
            bool negative = (sb.buf[0] == '-');
            const char *digits = (negative || sb.buf[0] == '+') ? sb.buf + 1 : sb.buf;
            val_t result = *digits ? sex_parse_neugebauer(digits) : V_FALSE;
            if (vis_false(result))
                read_error("invalid sexagesimal literal after #s");
            return negative ? num_neg(result) : result;
        }
        default:
            read_error("unknown # syntax");
        }
        return V_FALSE;   /* not reached: read_error does not return */
}

static val_t read_datum(val_t port) {
    /* Issue #129: a long chain of prefix reader macros (a few thousand
     * nested `'`/`` ` ``/`,`/`,@`) recurses through this function's own
     * quote/quasiquote/unquote cases below with no bound, the same
     * unguarded-recursion class as read_list/read_list_tail's own
     * per-element recursion (see their identical comment). */
    check_c_stack_depth("read");
    skip_whitespace(port);
    int c = next_char(port);
    if (c == -1) return V_EOF;

    switch (c) {
    case '(':  { g_read_container_depth++;
                 val_t l = read_list(port, ')');
                 g_read_container_depth--; return l; }
    case '[':  { g_read_container_depth++;
                 val_t l = read_list(port, ']');
                 g_read_container_depth--; return l; }
    case ')': case ']': read_error("unexpected closing delimiter");
    case '"':  return read_string(port);
    case '|':  return read_bar_symbol(port);
    case '\'': return wrap1(S_QUOTE,            read_datum(port));
    case '`':  return wrap1(S_QUASIQUOTE,       read_datum(port));
    case ',': {
        int next = peek_char_port(port);
        if (next == '@') { next_char(port); return wrap1(S_UNQUOTE_SPLICING, read_datum(port)); }
        return wrap1(S_UNQUOTE, read_datum(port));
    }
    case '#': return read_after_hash(port);
    default: {
        /* Cuneiform token: if first codepoint is in the Cuneiform Unicode block,
         * read additional glyphs (and inter-group spaces if the next group is also
         * cuneiform), then any trailing non-delimiter ASCII (e.g. '?' in 𒈷?),
         * then resolve: Akkadian synonym → symbol; otherwise sexagesimal number.
         *
         * space_consumed tracks whether we tentatively consumed a space that turned
         * out to NOT precede another cuneiform group; in that case the next char
         * is already a real token delimiter so we must NOT read trailing ASCII. */
        if (SEX_IS_CUNEIFORM((uint32_t)c)) {
            StrBuf sb; sb_init(&sb);
            sb_push_utf8(&sb, (uint32_t)c);
            bool space_consumed = false;
            while (true) {
                int nxt = peek_char_port(port);
                if (nxt == -1) break;
                if (SEX_IS_CUNEIFORM((uint32_t)nxt)) {
                    sb_push_utf8(&sb, (uint32_t)next_char(port));
                    space_consumed = false;
                } else if (nxt == ' ' && g_read_container_depth == 0) {
                    /* Inter-group spaces are only valid inside sexagesimal
                     * number literals (e.g. 𒁹 𒌋𒁹 = 71), where every
                     * glyph accumulated so far is a digit: CP_ASH (𒁹),
                     * CP_U (𒌋), or CP_SHAR2 (𒑊).  Any other cuneiform
                     * glyph means this is an Akkadian symbol — stop here
                     * so adjacent symbols separated by a space tokenize
                     * as two distinct tokens (e.g. 𒈷𒅆 𒆠𒉡𒆠 = map then
                     * exact->inexact, not a single unknown token). */
                    sb.buf[sb.len] = '\0';
                    const char *_p = sb.buf;
                    bool _sex_only = true;
                    while (*_p) {
                        int _cp = sex_decode_cp(&_p);
                        if (_cp == ' ') continue;     /* a group separator already read */
                        if (_cp != (int)0x12079u &&   /* CP_ASH  = 𒁹 */
                            _cp != (int)0x1230Bu &&   /* CP_U    = 𒌋 */
                            _cp != (int)0x1244Au) {   /* CP_SHAR2= 𒑊 */
                            _sex_only = false; break;
                        }
                    }
                    if (!_sex_only) { space_consumed = false; break; }
                    next_char(port);                  /* tentatively eat space */
                    int after = peek_char_port(port);
                    if (SEX_IS_CUNEIFORM((uint32_t)after)) {
                        sb_push(&sb, ' ');            /* inter-group space */
                        space_consumed = false;
                    } else {
                        space_consumed = true;        /* space before real delimiter */
                        break;
                    }
                } else {
                    space_consumed = false;           /* broke at adjacent non-cuneiform */
                    break;
                }
            }
            /* Append trailing non-delimiter chars (e.g. '?', '!', or a
             * multi-byte codepoint like the cuneiform-notation "·" radix
             * separator or "𒄿"/"𒂊" markers) only when the last thing read
             * was cuneiform (not a space before another token). next_char()
             * returns a decoded Unicode codepoint, not a raw byte -- must
             * re-encode with sb_push_utf8 (as the cuneiform-glyph loop above
             * already does), not truncate to (char). A codepoint like U+00B7
             * (183) fits an unsigned char numerically but is not valid UTF-8
             * on its own; writing it as a single raw byte produced malformed
             * UTF-8 that crashed later processing (confirmed: segfault) --
             * this doesn't make such trailing text parse as a NUMBER (that
             * still requires going through string->number; see docs), it
             * just stops it from corrupting the token. */
            if (!space_consumed) {
                int nxt;
                while (nxt = peek_char_port(port),
                       !is_delimiter(nxt) && !SEX_IS_CUNEIFORM((uint32_t)nxt)) {
                    sb_push_utf8(&sb, (uint32_t)next_char(port));
                }
            }
            sb.buf[sb.len] = '\0';
            if (akk_is_cuneiform_sym(sb.buf))
                return sym_intern(sb.buf, (uint32_t)sb.len);
            val_t result = sex_parse_cuneiform(sb.buf);
            if (!vis_false(result)) return result;
            /* Unknown cuneiform token — intern as symbol */
            return sym_intern(sb.buf, (uint32_t)sb.len);
        }

        /* Symbol or number */
        StrBuf sb; sb_init(&sb);
        sb_push_utf8(&sb, (uint32_t)c);
        while (!is_delimiter(peek_char_port(port))) {
            sb_push_utf8(&sb, (uint32_t)next_char(port));
        }
        sb.buf[sb.len] = '\0';

        /* Special symbol literals */
        if (!strcmp(sb.buf, "+inf.0")) return num_make_float(1.0/0.0);
        if (!strcmp(sb.buf, "-inf.0")) return num_make_float(-1.0/0.0);
        if (!strcmp(sb.buf, "+nan.0") || !strcmp(sb.buf, "-nan.0"))
            return num_make_float(0.0/0.0);

        /* Try number */
        val_t num = parse_number(sb.buf, 10, false, false);
        if (!vis_false(num)) return num;

        /* Symbol (folded after #!fold-case, #550) */
        return token_symbol(port, sb.buf, (uint32_t)sb.len);
    }
    }
    return V_UNDEF;
}

/* Line the most recent top-level scm_read() call's datum started on
   (1-based; after skipping leading whitespace/comments). Read by the
   compiler to stamp backtrace line numbers on freshly-read forms. */
CURRY_THREAD_LOCAL int g_reader_last_line = 0;

val_t scm_read(val_t port) {
    g_read_container_depth = 0;
    skip_whitespace(port);
    g_reader_last_line = port_line(port);
    return read_top(port);
}

val_t scm_read_cstr(const char *src) {
    val_t p = port_open_input_string(src, (uint32_t)strlen(src));
    g_read_container_depth = 0;
    return read_top(p);
}

val_t scm_read_all(val_t port) {
    /* Build list of all datums in reverse, then reverse */
    g_read_container_depth = 0;
    val_t head = V_NIL;
    val_t v;
    while (!vis_eof((v = read_top(port)))) {
        Pair *p = CURRY_NEW(Pair);
        p->hdr.type = T_PAIR; p->hdr.flags = 0;
        p->car = v; p->cdr = head;
        head = vptr(p);
    }
    /* Reverse */
    val_t result = V_NIL;
    while (vis_pair(head)) {
        Pair *p = CURRY_NEW(Pair);
        p->hdr.type = T_PAIR; p->hdr.flags = 0;
        p->car = vcar(head); p->cdr = result;
        result = vptr(p); head = vcdr(head);
    }
    return result;
}
