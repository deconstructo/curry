#include "port.h"
#include "expand/scope.h"
#include "spinlock.h"
#include "object.h"
#include "gc.h"
#include "numeric.h"
#include "symbol.h"
#include "eval.h"
#include "vm.h"
#include "reader.h"
#include "spinor.h"
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <assert.h>
#include <inttypes.h>
#include <math.h>

extern void scm_raise(val_t kind, const char *fmt, ...) __attribute__((noreturn));

val_t PORT_STDIN, PORT_STDOUT, PORT_STDERR;

/* Every port_* entry point below takes a caller-supplied val_t and used to
 * cast it straight to a Port* via as_port() with no type check -- the same
 * unchecked-as_TYPE()-cast hazard as #166/#170/#172, just at this layer
 * instead of a builtins.c prim_* wrapper. Fixing it here once, rather than
 * at each of the dozen-plus builtins.c call sites into this file, is what
 * closed the gap that let call-with-port slip through even after #170
 * fixed close-port's own builtins.c wrapper (issue #173). */
static Port *checked_port(val_t v, const char *who) {
    if (!vis_port(v)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not a port", who);
    return as_port(v);
}

/* R7RS: reading from a closed port, reading from an output port and writing
 * to a closed port or an input port are errors. They used to return EOF or do
 * nothing, so a program that wrote to the wrong port lost its output (#752). */
static Port *checked_input_port(val_t v, const char *who) {
    Port *p = checked_port(v, who);
    if (p->flags & PORT_CLOSED) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: port is closed", who);
    if (!(p->flags & PORT_INPUT)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not an input port", who);
    return p;
}
static Port *checked_output_port(val_t v, const char *who) {
    Port *p = checked_port(v, who);
    if (p->flags & PORT_CLOSED) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: port is closed", who);
    if (!(p->flags & PORT_OUTPUT)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not an output port", who);
    return p;
}

static val_t make_port(int flags) {
    Port *p = CURRY_NEW(Port);
    p->hdr.type  = T_PORT;
    p->hdr.flags = 0;
    p->flags     = (uint8_t)flags;
    p->peeked_cp = -2;   /* -2 = lookahead empty; -1 = EOF; ≥0 = codepoint */
    p->line      = 1;
    p->lock      = 0;
    return vptr(p);
}

val_t PORT_PARAM_IN = 0, PORT_PARAM_OUT = 0, PORT_PARAM_ERR = 0;

static val_t port_current(val_t param, val_t fallback) {
    if (param) {
        val_t b = vm_param_binding(param);
        if (vis_pair(b)) return vcdr(b);
    }
    return fallback;
}
val_t port_current_in(void)  { return port_current(PORT_PARAM_IN,  PORT_STDIN);  }
val_t port_current_out(void) { return port_current(PORT_PARAM_OUT, PORT_STDOUT); }
val_t port_current_err(void) { return port_current(PORT_PARAM_ERR, PORT_STDERR); }

val_t *port_param_global(uint32_t kind) {
    switch (kind) {
        case PARAM_PORT_IN:  return &PORT_STDIN;
        case PARAM_PORT_OUT: return &PORT_STDOUT;
        case PARAM_PORT_ERR: return &PORT_STDERR;
        default:             return NULL;
    }
}

void port_init(void) {
    PORT_STDIN  = port_wrap_file(stdin,  PORT_INPUT);
    PORT_STDOUT = port_wrap_file(stdout, PORT_OUTPUT);
    PORT_STDERR = port_wrap_file(stderr, PORT_OUTPUT);
}

val_t port_wrap_file(FILE *fp, int flags) {
    val_t v = make_port(flags);
    GC_WB_PTR(as_port(v), u.fp, fp);
    return v;
}

static void port_gc_finalize(void *obj, void *cd) {
    (void)cd;
    Port *p = (Port *)obj;
    if (!(p->flags & PORT_CLOSED) && !(p->flags & PORT_STRING) &&
        p->u.fp && p->u.fp != stdin && p->u.fp != stdout && p->u.fp != stderr) {
        fclose(p->u.fp);
        GC_WB_PTR_AT(p->u.fp, NULL);
        p->flags |= PORT_CLOSED;
    }
}

/* Wrap an already-open FILE* (any kind — plain fd, funopen/fopencookie
 * custom stream, etc.) as a port and register the auto-close finalizer,
 * same as port_open_file's own bookkeeping. The single place that owns
 * "this port is responsible for eventually fclose()-ing its FILE*". */
val_t port_wrap_file_owned(FILE *fp, int flags) {
    val_t v = make_port(flags);
    GC_WB_PTR(as_port(v), u.fp, fp);
    gc_finalizer(as_port(v), port_gc_finalize, NULL);
    return v;
}

static const char *mode_str(int flags) {
    if ((flags & PORT_BINARY))
        return (flags & PORT_OUTPUT) ? "wb" : "rb";
    return (flags & PORT_OUTPUT) ? "w" : "r";
}

val_t port_open_file(const char *path, int flags) {
    FILE *fp = fopen(path, mode_str(flags));
    if (!fp) return V_FALSE;
    return port_wrap_file_owned(fp, flags);
}

val_t port_wrap_fd(int fd, int flags) {
    FILE *fp = fdopen(fd, mode_str(flags));
    if (!fp) return V_FALSE;
    return port_wrap_file_owned(fp, flags);
}

val_t port_open_input_string(const char *str, uint32_t len) {
    val_t v = make_port(PORT_INPUT | PORT_STRING);
    Port *p = as_port(v);
    GC_WB_PTR_AT(p->u.str.buf, (char *)gc_alloc_atomic((size_t)len + 1));   /* len may be UINT32_MAX */
    memcpy(p->u.str.buf, str, len);
    p->u.str.buf[len] = '\0';
    p->u.str.pos = 0;
    p->u.str.len = len;
    p->u.str.cap = len;
    return v;
}

val_t port_open_output_string(void) {
    val_t v = make_port(PORT_OUTPUT | PORT_STRING);
    Port *p = as_port(v);
    p->u.str.cap = 64;
    GC_WB_PTR_AT(p->u.str.buf, (char *)gc_alloc_atomic(64));
    p->u.str.buf[0] = '\0';  /* gc_alloc_atomic doesn't zero memory */
    p->u.str.pos = 0;
    p->u.str.len = 0;
    return v;
}

bool port_is_input(val_t p)  { return !!(as_port(p)->flags & PORT_INPUT);  }
bool port_is_output(val_t p) { return !!(as_port(p)->flags & PORT_OUTPUT); }
bool port_is_binary(val_t p) { return !!(as_port(p)->flags & PORT_BINARY); }
bool port_is_open(val_t p)   { return !(as_port(p)->flags & PORT_CLOSED);  }

/* ---- Read/write UTF-8 char (encoded as codepoint) ---- */

static int read_utf8_codepoint(Port *p) {
    int c;
    if (p->flags & PORT_STRING) {
        if (p->u.str.pos >= p->u.str.len) return -1;
        c = (unsigned char)p->u.str.buf[p->u.str.pos++];
    } else {
        c = fgetc(p->u.fp);
        if (c == EOF) return -1;
    }
    /* Decode multi-byte UTF-8 */
    uint32_t cp = (uint32_t)c;
    int extra = 0;
    if      (c < 0x80)               { cp = (uint32_t)c; }
    else if ((c & 0xE0) == 0xC0)    { cp = (uint32_t)(c & 0x1F); extra = 1; }
    else if ((c & 0xF0) == 0xE0)    { cp = (uint32_t)(c & 0x0F); extra = 2; }
    else if ((c & 0xF8) == 0xF0)    { cp = (uint32_t)(c & 0x07); extra = 3; }
    for (int i = 0; i < extra; i++) {
        int b;
        if (p->flags & PORT_STRING) {
            if (p->u.str.pos >= p->u.str.len) return -1;
            b = (unsigned char)p->u.str.buf[p->u.str.pos++];
        } else {
            b = fgetc(p->u.fp);
            if (b == EOF) return -1;
        }
        cp = (cp << 6) | ((uint32_t)(b & 0x3F));
    }
    return (int)cp;
}

int port_read_char(val_t v) {
    Port *p = checked_input_port(v, "read-char");
    int cp;
    /* Drain the one-codepoint lookahead if present */
    if (p->peeked_cp != -2) {
        cp = p->peeked_cp;
        p->peeked_cp = -2;
    } else {
        cp = read_utf8_codepoint(p);
    }
    if (cp == '\n') p->line++;
    return cp;  /* -1 (EOF) or the codepoint */
}

int port_line(val_t v) { return checked_port(v, "port-line")->line; }

int port_peek_char(val_t v) {
    Port *p = checked_input_port(v, "peek-char");
    /* If lookahead is already filled, return it without consuming */
    if (p->peeked_cp != -2) return p->peeked_cp;
    /* Read and buffer a full codepoint */
    if (p->flags & PORT_STRING) {
        if (p->u.str.pos >= p->u.str.len) { p->peeked_cp = -1; return -1; }
        size_t saved = p->u.str.pos;
        int c = read_utf8_codepoint(p);
        p->u.str.pos = saved;          /* restore — no lookahead needed for strings */
        return c;                       /* string ports can restore position directly */
    }
    /* File port: read a full UTF-8 codepoint into the lookahead */
    p->peeked_cp = read_utf8_codepoint(p);
    return p->peeked_cp;
}

/* Bytes the C library has already read from the descriptor into the stream's
 * own buffer and not handed out yet, or -1 if this C library does not let us
 * look. They do not show up as readable on the descriptor, so a readiness
 * check on the descriptor alone misses them (issue #366). Compile with
 * -DCURRY_PORT_NO_FILE_INTERNALS to take the -1 path on any platform. */
static long fp_buffered_input(FILE *fp) {
#if defined(CURRY_PORT_NO_FILE_INTERNALS)
    (void)fp; return -1;
#elif defined(__GLIBC__)
    return (long)(fp->_IO_read_end - fp->_IO_read_ptr);
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || \
      defined(__OpenBSD__) || defined(__DragonFly__)
    return (long)fp->_r;
#else
    (void)fp; return -1;
#endif
}

/* For a C library whose buffer we cannot inspect: try to read one byte with
 * the descriptor in non-blocking mode and push it back. Called by
 * port_char_ready only once poll() has found nothing to read on the
 * descriptor, so any byte it finds is in the stream buffer; and by
 * port_buffered_input, which does not poll first.
 *
 * Limit: O_NONBLOCK belongs to the open file description, which another
 * thread (or a process that inherited the descriptor) may share. For the few
 * microseconds it is set, a blocking read by that other party gets EAGAIN,
 * which stdio reports as end of file or an error; no data is lost. This path
 * is used only on a C library other than glibc and the BSDs. */
static bool fp_probe_nonblocking(FILE *fp, int fd) {
    int fl = fcntl(fd, F_GETFL);
    if (fl < 0) return true;                        /* cannot tell */
    bool changed = !(fl & O_NONBLOCK);
    if (changed && fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) return true;
    int saved_errno = errno;
    errno = 0;
    int c = getc(fp);
    bool ready;
    if (c != EOF)         { ungetc(c, fp); ready = true; }
    else if (feof(fp))    { ready = true; }         /* end of file: a read returns at once */
    else { ready = !(errno == EAGAIN || errno == EWOULDBLOCK); clearerr(fp); }
    if (changed) fcntl(fd, F_SETFL, fl);
    errno = saved_errno;
    return ready;
}

/* True if this input port already holds data that polling its descriptor
 * would not show: a peeked character or bytes in the stream buffer. */
bool port_buffered_input(val_t v) {
    if (!vis_port(v)) return false;
    Port *p = as_port(v);
    if (p->flags & PORT_CLOSED) return false;
    if (p->peeked_cp != -2) return true;
    if (p->flags & PORT_STRING) return p->u.str.pos < p->u.str.len;
    if (!(p->flags & PORT_INPUT) || !p->u.fp) return false;   /* nothing to read from */
    long buffered = fp_buffered_input(p->u.fp);
    if (buffered >= 0) return buffered > 0;
    /* This C library does not let us look at its buffer: probe it. */
    int fd = fileno(p->u.fp);
    return fd >= 0 && fp_probe_nonblocking(p->u.fp, fd);
}

bool port_char_ready(val_t v) {
    Port *p = checked_port(v, "char-ready?");
    if (p->flags & PORT_STRING) return p->u.str.pos < p->u.str.len;
    /* Reading from a closed port, or from one that is not an input port,
     * does not block: it returns the end of file or raises. */
    if ((p->flags & PORT_CLOSED) || !(p->flags & PORT_INPUT) || !p->u.fp) return true;
    if (p->peeked_cp != -2) return true;
    FILE *fp = p->u.fp;
    long buffered = fp_buffered_input(fp);
    if (buffered > 0) return true;
    int fd = fileno(fp);
    if (fd < 0) return true;     /* not backed by a descriptor (a TLS port): cannot tell */
    struct pollfd pfd;
    pfd.fd = fd; pfd.events = POLLIN; pfd.revents = 0;
    int r;
    do { r = poll(&pfd, 1, 0); } while (r < 0 && errno == EINTR);
    if (r != 0) return true;     /* data, end of file, hang-up or error: a read will not block;
                                    or poll failed, and we cannot tell */
    if (buffered < 0) return fp_probe_nonblocking(fp, fd);
    return false;
}

/* Append to a string output port. Several threads may write one port (a
 * parallel map, actors): the buffer grows, and its capacity and pointer change
 * together, so the whole append is one critical section (#453). */
/* The most a string output port holds: what one string or bytevector can
 * (a uint32_t length, less one for a string's NUL). get-output-string and
 * get-output-bytevector rely on it (#754). */
#define STR_PORT_MAX ((size_t)UINT32_MAX - 1)

static void str_append(Port *p, const void *data, size_t len) {
    spin_lock(&p->lock);
    if (p->u.str.len > STR_PORT_MAX || len > STR_PORT_MAX - p->u.str.len) {
        spin_unlock(&p->lock);
        scm_raise_code(EC_INDEX_OUT_OF_RANGE,
                       "write: a string port holds at most %zu bytes", STR_PORT_MAX);
    }
    if (p->u.str.len + len + 1 >= p->u.str.cap) {
        size_t cap = p->u.str.cap < 16 ? 16 : p->u.str.cap;
        while (p->u.str.len + len + 1 >= cap) cap *= 2;
        char *nb = (char *)gc_alloc_atomic(cap);
        memcpy(nb, p->u.str.buf, p->u.str.len);
        GC_WB_PTR_AT(p->u.str.buf, nb);
        p->u.str.cap = cap;
    }
    memcpy(p->u.str.buf + p->u.str.len, data, len);
    p->u.str.len += len;
    p->u.str.buf[p->u.str.len] = '\0';
    spin_unlock(&p->lock);
}

void port_write_char(val_t v, int cp) {
    Port *p = checked_output_port(v, "write-char");
    /* Encode as UTF-8 */
    char buf[5]; int len;
    uint32_t u = (uint32_t)cp;
    if      (u < 0x80)    { buf[0]=(char)u; len=1; }
    else if (u < 0x800)   { buf[0]=(char)(0xC0|(u>>6)); buf[1]=(char)(0x80|(u&0x3F)); len=2; }
    else if (u < 0x10000) { buf[0]=(char)(0xE0|(u>>12)); buf[1]=(char)(0x80|((u>>6)&0x3F)); buf[2]=(char)(0x80|(u&0x3F)); len=3; }
    else { buf[0]=(char)(0xF0|(u>>18)); buf[1]=(char)(0x80|((u>>12)&0x3F)); buf[2]=(char)(0x80|((u>>6)&0x3F)); buf[3]=(char)(0x80|(u&0x3F)); len=4; }
    buf[len] = '\0';
    if (p->flags & PORT_STRING) {
        str_append(p, buf, (size_t)len);
    } else {
        fwrite(buf, 1, (size_t)len, p->u.fp);
    }
}

void port_write_string(val_t v, const char *s, uint32_t len) {
    Port *p = checked_port(v, "write-string");
    if (p->flags & PORT_CLOSED) return;
    /* An input string port took the bytes onto its own text (#890). */
    if (!(p->flags & PORT_OUTPUT)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "write-string: not an output port");
    if (p->flags & PORT_STRING) {
        str_append(p, s, len);
    } else {
        fwrite(s, 1, len, p->u.fp);
    }
}

val_t port_read_line(val_t v) {
    Port *p = checked_port(v, "read-line");
    if (p->flags & PORT_CLOSED || p->flags & PORT_BINARY) return V_EOF;
    /* Read until newline or EOF */
    val_t out = port_open_output_string();
    int cp;
    bool any = false;
    /* Drain a pending one-codepoint lookahead from a prior peek-char
     * first, exactly like port_read_char does. read_utf8_codepoint
     * always reads fresh from the underlying stream (it has no idea
     * peeked_cp exists), so calling it directly here — as this used
     * to — silently dropped whatever character a preceding peek-char
     * had already buffered, AND left peeked_cp stale forever
     * afterward (nothing else ever clears it for a file port), so a
     * later peek-char kept reporting that same stale character
     * indefinitely, never reaching eof-object? even long after the
     * real stream was exhausted — an infinite loop for any code using
     * the ordinary "peek-char to check eof?, then read-line" idiom
     * (e.g. (curry schematic format)'s format-scheme). */
    if (p->peeked_cp != -2) {
        cp = p->peeked_cp;
        p->peeked_cp = -2;
    } else {
        cp = read_utf8_codepoint(p);
    }
    while (cp != -1) {
        if (cp == '\n') break;
        port_write_char(out, cp);
        any = true;
        cp = read_utf8_codepoint(p);
    }
    if (!any && cp == -1) return V_EOF;
    return port_get_output_string(out);
}

int port_read_byte(val_t v) {
    Port *p = checked_port(v, "read-u8");
    if (p->flags & PORT_CLOSED) return -1;
    if (p->flags & PORT_STRING) {
        if (p->u.str.pos >= p->u.str.len) return -1;
        return (unsigned char)p->u.str.buf[p->u.str.pos++];
    }
    int c = fgetc(p->u.fp);
    return c == EOF ? -1 : (unsigned char)c;
}

int port_peek_byte(val_t v) {
    Port *p = checked_port(v, "peek-u8");
    if (p->flags & PORT_CLOSED) return -1;
    if (p->flags & PORT_STRING) {
        if (p->u.str.pos >= p->u.str.len) return -1;
        return (unsigned char)p->u.str.buf[p->u.str.pos];
    }
    int c = fgetc(p->u.fp);
    if (c != EOF) ungetc(c, p->u.fp);
    return c == EOF ? -1 : (unsigned char)c;
}

void port_write_byte(val_t v, uint8_t b) {
    Port *p = checked_port(v, "write-u8");
    if (p->flags & PORT_CLOSED) return;
    if (!(p->flags & PORT_OUTPUT)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "write-u8: not an output port");
    if (p->flags & PORT_STRING) {
        /* Binary string port: append raw byte without UTF-8 encoding. */
        if (p->flags & PORT_BINARY) {
            str_append(p, &b, 1);
        } else {
            port_write_char(v, b);
        }
    } else {
        fputc(b, p->u.fp);
    }
}

void port_close(val_t v) {
    Port *p = checked_port(v, "close-port");
    if (p->flags & PORT_CLOSED) return;
    if (!(p->flags & PORT_STRING) && p->u.fp &&
        p->u.fp != stdin && p->u.fp != stdout && p->u.fp != stderr) {
        fclose(p->u.fp);
        GC_WB_PTR_AT(p->u.fp, NULL);
    }
    p->flags |= PORT_CLOSED;
}

val_t port_open_input_bytevector(const uint8_t *data, uint32_t len) {
    val_t v = make_port(PORT_INPUT | PORT_BINARY | PORT_STRING);
    Port *p = as_port(v);
    GC_WB_PTR_AT(p->u.str.buf, (char *)gc_alloc_atomic((size_t)len + 1));   /* len may be UINT32_MAX */
    memcpy(p->u.str.buf, data, len);
    p->u.str.buf[len] = '\0';
    p->u.str.pos = 0;
    p->u.str.len = len;
    p->u.str.cap = len;
    return v;
}

val_t port_open_output_bytevector(void) {
    val_t v = make_port(PORT_OUTPUT | PORT_BINARY | PORT_STRING);
    Port *p = as_port(v);
    p->u.str.cap = 64;
    GC_WB_PTR_AT(p->u.str.buf, (char *)gc_alloc_atomic(64));
    p->u.str.buf[0] = '\0';
    p->u.str.pos = 0;
    p->u.str.len = 0;
    return v;
}

/* Room for a snapshot of now bytes, with some to spare for writes made
 * meanwhile. Clamped to UINT32_MAX: str_append keeps a port within
 * STR_PORT_MAX, and an input string port is at most UINT32_MAX, so the
 * result is never below now and the loops below end (#754: it wrapped at
 * about 3.4 GB, and the loop allocated forever). */
static uint32_t snapshot_cap(size_t now) {
    uint64_t cap = (uint64_t)now + now / 4 + 16;
    return cap > UINT32_MAX ? UINT32_MAX : (uint32_t)cap;
}

val_t port_get_output_string(val_t v) {
    Port *p = checked_port(v, "get-output-string");
    /* An output port only: an input port's text can be longer than
     * STR_PORT_MAX, which the snapshot below relies on (#754). */
    if (!(p->flags & PORT_STRING) || !(p->flags & PORT_OUTPUT))
        scm_raise(V_FALSE, "get-output-string: not a string output port");
    /* Allocate outside the lock for the length seen, then copy under it what
     * the port holds. Only if it has grown past the allocation go round again
     * (a reader that waited for an unchanged length could starve while others
     * keep writing). */
    String *s = NULL;
    uint32_t cap = 0;
    for (;;) {
        spin_lock(&p->lock);
        size_t now = p->u.str.len;
        if (s && now <= cap) {
            memcpy(s->data, p->u.str.buf, now + 1);
            spin_unlock(&p->lock);
            s->ilen = (uint32_t)now;
            s->orig_cap = (uint32_t)now;
            return vptr(s);
        }
        spin_unlock(&p->lock);
        cap = snapshot_cap(now);
        s = (String *)gc_alloc_atomic(sizeof(String) + cap + 1);
        s->hdr.type  = T_STRING;
        s->hdr.flags = 0;
        s->hash = 0;
        s->ext = NULL;
    }
}

val_t port_get_output_bytevector(val_t v) {
    Port *p = checked_port(v, "get-output-bytevector");
    if (!(p->flags & PORT_STRING) || !(p->flags & PORT_BINARY) || !(p->flags & PORT_OUTPUT))
        scm_raise(V_FALSE, "get-output-bytevector: not a binary output port");
    Bytevector *bv = NULL;
    uint32_t cap = 0;
    for (;;) {
        spin_lock(&p->lock);
        size_t now = p->u.str.len;
        if (bv && now <= cap) {
            memcpy(bv->data, p->u.str.buf, now);
            spin_unlock(&p->lock);
            bv->len = (uint32_t)now;
            return vptr(bv);
        }
        spin_unlock(&p->lock);
        cap = snapshot_cap(now);
        bv = (Bytevector *)gc_alloc_atomic(sizeof(Bytevector) + cap);
        bv->hdr.type  = T_BYTEVECTOR;
        bv->hdr.flags = 0;
    }
}

/* ---- Display / Write ---- */

static void write_string_escaped(val_t port, const char *s, uint32_t len) {
    /* Scans byte-by-byte (safe: every UTF-8 continuation/lead byte is
       >= 0x80, so it can never be mistaken for one of the ASCII escape
       triggers below), but a pass-through byte must reach the port as a
       raw byte via port_write_string, not via port_write_char — the
       latter treats its argument as a full Unicode codepoint and
       UTF-8-encodes it, which double-encodes any multi-byte character
       one raw byte at a time. */
    port_write_char(port, '"');
    for (uint32_t i = 0; i < len; i++) {
        char c = s[i];
        if      (c == '"')  { port_write_string(port, "\\\"", 2); }
        else if (c == '\\') { port_write_string(port, "\\\\", 2); }
        else if (c == '\n') { port_write_string(port, "\\n", 2);  }
        else if (c == '\r') { port_write_string(port, "\\r", 2);  }
        else if (c == '\t') { port_write_string(port, "\\t", 2);  }
        else                { port_write_string(port, s + i, 1);  }
    }
    port_write_char(port, '"');
}

/* Would name, written as it is, read back as something else? */
static bool symbol_needs_bars(const char *name, uint32_t len) {
    if (len == 0 || (len == 1 && name[0] == '.')) return true;
    /* #:keyword reads back as it is; any other # does not */
    bool keyword = len > 2 && name[0] == '#' && name[1] == ':';
    if ((name[0] == '#' && !keyword) || name[0] == '\'' || name[0] == '`' || name[0] == ',') return true;
    for (uint32_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c <= ' ' || c == 0x7f || strchr("()[]\";|\\", c)) return true;
    }
    const char *p = name;
    int first = sex_decode_cp(&p);
    if (SEX_IS_CUNEIFORM((uint32_t)first)) {
        /* a cuneiform token ends before a cuneiform sign that follows some
         * other character, and reads as a number if it can */
        bool other = false;
        while (*p) {
            int cp = sex_decode_cp(&p);
            if (cp < 0) return true;   /* bad UTF-8: p has not advanced */
            if (SEX_IS_CUNEIFORM((uint32_t)cp)) { if (other) return true; }
            else other = true;
        }
        return !reader_is_akkadian_cuneiform(name) && !vis_false(sex_parse_cuneiform(name));
    }
    /* i, j and k start quaternion units: i+k is a number */
    if ((first >= '0' && first <= '9') || (first < 0x80 && first > 0 && strchr("+-.ijkIJK", first)))
        return !vis_false(parse_number(name, 10, false, false));
    return false;
}

static void write_symbol(val_t port, const char *name, uint32_t len) {
    if (!symbol_needs_bars(name, len)) { port_write_string(port, name, len); return; }
    port_write_char(port, '|');
    for (uint32_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if      (c == '|')  port_write_string(port, "\\|", 2);
        else if (c == '\\') port_write_string(port, "\\\\", 2);
        else if (c == '\n') port_write_string(port, "\\n", 2);
        else if (c == '\r') port_write_string(port, "\\r", 2);
        else if (c == '\t') port_write_string(port, "\\t", 2);
        else if (c < ' ' || c == 0x7f) {
            char hb[8]; int n = snprintf(hb, sizeof hb, "\\x%x;", c);
            port_write_string(port, hb, (uint32_t)n);
        }
        else port_write_string(port, name + i, 1);
    }
    port_write_char(port, '|');
}

/* Write a number val (fixnum/bignum/rational/flonum) respecting current-number-notation. */
static void write_number_notation(val_t v, val_t port, bool in_container) {
    if (g_number_notation != 0 && vis_symbol(g_number_notation)) {
        const char *note = as_sym(g_number_notation)->data;
        val_t s = V_FALSE;
        bool cuneiform = false;
        if (strcmp(note, "neugebauer") == 0 || strcmp(note, "Neugebauer") == 0)
            s = sex_to_neugebauer(v, -1);
        else if (strcmp(note, "cuneiform") == 0) {
            s = sex_to_cuneiform(v);
            cuneiform = true;
        }
        if (!vis_false(s)) {
            /* Inside a list or vector the reader ends a cuneiform token at
             * a space (issue #354), so a number whose cuneiform text holds
             * a space (several places, or a fraction) would read back as
             * separate elements, and one that is also an Akkadian keyword
             * (𒁹 = 1 is `define`, 𒌋 = 10 is `and`) would read back as that
             * symbol, and a negative one (-𒁹) is read as a symbol too. An
             * inexact number is always written in decimal in a container,
             * so it stays inexact. Write an exact number as the #s literal
             * the reader accepts anywhere; an inexact one in plain decimal,
             * so it stays inexact. */
            if (cuneiform && in_container
                && (vis_flonum(v) || str_data(as_str(s))[0] == '-'
                    || strchr(str_data(as_str(s)), ' ')
                    || reader_is_akkadian_cuneiform(str_data(as_str(s))))) {
                if (!vis_flonum(v)) {
                    val_t n = sex_to_neugebauer(v, -1);
                    if (!vis_false(n)) {
                        port_write_string(port, "#s", 2);
                        { uint32_t n_; const char *d_ = str_view(as_str(n), &n_); port_write_string(port, d_, n_); }
                        return;
                    }
                }
                /* fall through to the decimal fallback below */
            } else {
                { uint32_t n_; const char *d_ = str_view(as_str(s), &n_); port_write_string(port, d_, n_); }
                return;
            }
        }
    }
    /* Fallback: decimal */
    char buf[64];
    if (vis_fixnum(v))   { int n=snprintf(buf,sizeof(buf),"%ld",(long)vunfix(v)); port_write_string(port,buf,(uint32_t)n); }
    else if (vis_bignum(v))   { char *s=mpz_get_str(NULL,10,as_big(v)->z); port_write_string(port,s,(uint32_t)strlen(s)); free(s); }
    else if (vis_rational(v)) { char *s=mpq_get_str(NULL,10,as_rat(v)->q); port_write_string(port,s,(uint32_t)strlen(s)); free(s); }
    else if (vis_flonum(v))   { int n=num_flonum_to_shortest_cstr(vfloat(v),buf,sizeof(buf)); port_write_string(port,buf,(uint32_t)n); }
}

static void scm_write_ctx(val_t v, val_t port, bool in_container);
static void scm_display_ctx(val_t v, val_t port, bool in_container);

void scm_write(val_t v, val_t port) { scm_write_ctx(v, port, false); }

static void scm_write_ctx(val_t v, val_t port, bool in_container) {
    /* Issue #133: this plain (non-cycle-safe) writer -- reached
     * directly by write-simple and by the debugger's own value
     * printing (debug.c), bypassing scm_write_shared/ws_write's own
     * guard entirely -- has the identical unbounded car-recursion in
     * its own pair-writing branch below. Guarded at this function's
     * single entry point since scm_write recurses into itself (both
     * directly for a nested pair's car, and indirectly for a nested
     * pair's own tail via the cdr loop's per-element calls). */
    check_c_stack_depth("write");
    char buf[64];
    if (vis_nil(v))      { port_write_string(port, "()", 2); return; }
    /* Alone, the unspecified value writes nothing (the REPL and `(display (if #f #f))`
     * stay quiet). Inside a list or vector it writes #<unspecified>: as nothing,
     * (list (if #f #f)) looked like () and (list (if #f #f) 1) like ( 1) (#752). */
    if (vis_void(v))     { if (in_container) port_write_string(port, "#<unspecified>", 14); return; }
    if (vis_eof(v))      { port_write_string(port, "#<eof>", 6); return; }
    if (v == V_FALSE)    { port_write_string(port, "#f", 2); return; }
    if (v == V_TRUE)     { port_write_string(port, "#t", 2); return; }
    if (vis_fixnum(v))   { write_number_notation(v, port, in_container); return; }
    if (vis_char(v))     {
        uint32_t cp = vunchr(v);
        port_write_string(port, "#\\", 2);
        if      (cp == ' ')  { port_write_string(port, "space", 5);   }
        else if (cp == '\n') { port_write_string(port, "newline", 7); }
        else if (cp == '\t') { port_write_string(port, "tab", 3);     }
        /* The other R7RS names, and #\xHH for any other control character:
         * the raw byte did not read back (#554). */
        else if (cp == '\r') { port_write_string(port, "return", 6);  }
        else if (cp == 0)    { port_write_string(port, "null", 4);      }
        else if (cp == 7)    { port_write_string(port, "alarm", 5);     }
        else if (cp == 8)    { port_write_string(port, "backspace", 9); }
        else if (cp == 0x7f) { port_write_string(port, "delete", 6);    }
        else if (cp == 0x1b) { port_write_string(port, "escape", 6);    }
        else if (cp < 0x20)  { char hb[8]; int n = snprintf(hb, sizeof hb, "x%x", (unsigned)cp);
                               port_write_string(port, hb, (uint32_t)n); }
        else                 { port_write_char(port, (int)cp);          }
        return;
    }
    if (vis_string(v))   { { uint32_t n_; const char *d_ = str_view(as_str(v), &n_); write_string_escaped(port, d_, n_); } return; }
    if (vis_symbol(v))   { write_symbol(port, as_sym(v)->data, as_sym(v)->len); return; }
    if (vis_type(v, T_STX)) {   /* the new expander's syntax object (src/expand/scope.h) */
        port_write_string(port, "#<syntax ", 9);
        scm_write_ctx(as_stx(v)->datum, port, true);
        port_write_string(port, ">", 1);
        return;
    }
    if (vis_flonum(v))   { write_number_notation(v, port, in_container); return; }
    if (vis_bignum(v))   { write_number_notation(v, port, in_container); return; }
    if (vis_rational(v)) { write_number_notation(v, port, in_container); return; }
    if (vis_mpfr(v)) {
        val_t s = num_to_string(v, 10);
        { uint32_t n_; const char *d_ = str_view(as_str(s), &n_); port_write_string(port, d_, n_); }
        return;
    }
    if (vis_ival(v)) {
        port_write_string(port, "#<interval ", 11);
        scm_write(as_ival(v)->lo, port);
        port_write_string(port, " ", 1);
        scm_write(as_ival(v)->hi, port);
        port_write_string(port, ">", 1);
        return;
    }
    if (vis_complex(v)) {
        scm_write(as_cpx(v)->real, port);
        val_t im = as_cpx(v)->imag;
        if (vis_mpfr(im)) {
            /* An MPFR part's text has its own sign when it is +nan.0, an
             * infinity or -0 (it was written ++nan.0i, ++inf.0i, +-0.0i):
             * a '+' only where the text does not start with one. */
            uint32_t n_; const char *d_ = str_view(as_str(num_to_string(im, 10)), &n_);
            if (n_ == 0 || (d_[0] != '+' && d_[0] != '-')) port_write_char(port, '+');
            port_write_string(port, d_, n_);
            port_write_char(port, 'i');
            return;
        }
        /* +inf.0 / -inf.0 / +nan.0 and -0.0 already carry their own sign. */
        bool im_has_sign = vis_flonum(im) &&
            (isinf(vfloat(im)) || isnan(vfloat(im)) || signbit(vfloat(im)));
        if (!im_has_sign && !num_is_negative(im)) port_write_char(port, '+');
        scm_write(im, port);
        port_write_char(port, 'i');
        return;
    }
    if (vis_quat(v)) {
        /* Each part in its shortest round-tripping spelling, +nan.0 and
         * +inf.0/-inf.0 included (#549: %g kept 6 digits and wrote nan and
         * inf). A part that does not start with a sign gets a '+'. */
        Quaternion *q = as_quat(v);
        double parts[4] = { q->a, q->b, q->c, q->d };
        static const char unit[4] = { 0, 'i', 'j', 'k' };
        for (int k = 0; k < 4; k++) {
            int n = num_double_to_shortest_part(parts[k], buf, sizeof(buf));
            if (k > 0 && buf[0] != '+' && buf[0] != '-') port_write_char(port, '+');
            port_write_string(port, buf, (uint32_t)n);
            if (unit[k]) port_write_char(port, unit[k]);
        }
        return;
    }
    if (vis_oct(v)) {
        Octonion *o = as_oct(v);
        /* Space-separated parts in their shortest round-tripping spelling,
         * which the reader takes back (#554: "%g" and commas, unreadable). */
        port_write_string(port, "#oct(", 5);
        for (int i = 0; i < 8; i++) {
            if (i) port_write_char(port, ' ');
            int n = num_double_to_shortest_part(o->e[i], buf, sizeof(buf));
            port_write_string(port, buf, (uint32_t)n);
        }
        port_write_char(port, ')'); return;
    }
    if (vis_pair(v)) {
        port_write_char(port, '(');
        scm_write_ctx(vcar(v), port, true);
        val_t rest = vcdr(v);
        while (vis_pair(rest)) {
            port_write_char(port, ' ');
            scm_write_ctx(vcar(rest), port, true);
            rest = vcdr(rest);
        }
        if (!vis_nil(rest)) {
            port_write_string(port, " . ", 3);
            scm_write_ctx(rest, port, true);
        }
        port_write_char(port, ')');
        return;
    }
    if (vis_vector(v)) {
        Vector *vec = as_vec(v);
        port_write_string(port, "#(", 2);
        for (uint32_t i = 0; i < vec->len; i++) {
            if (i) port_write_char(port, ' ');
            scm_write_ctx(vec->data[i], port, true);
        }
        port_write_char(port, ')'); return;
    }
    if (vis_prim(v))   { int n=snprintf(buf,sizeof(buf),"#<primitive %s>",as_prim(v)->name); port_write_string(port,buf,(uint32_t)n); return; }
    if (vis_type(v, T_BCCLOSURE)) {
        const char *nm = as_bcclosure(v)->chunk->name;
        int n = nm && *nm ? snprintf(buf, sizeof(buf), "#<procedure %s>", nm) : snprintf(buf, sizeof(buf), "#<procedure>");
        if (n >= (int)sizeof(buf)) n = (int)sizeof(buf) - 1;
        port_write_string(port, buf, (uint32_t)n); return;
    }
    if (vis_actor(v))  { int n=snprintf(buf,sizeof(buf),"#<actor %"PRIu64">",as_actor(v)->id); port_write_string(port,buf,(uint32_t)n); return; }
    if (vis_port(v))   { port_write_string(port, "#<port>", 7); return; }
    if (vis_error(v))  { port_write_string(port, "#<error>", 8); return; }
    if (vis_promise(v)){ port_write_string(port, "#<promise>", 10); return; }
    if (vis_symbolic(v)) { extern void sx_write(val_t, val_t); sx_write(v, port); return; }
    if (vis_quantum(v))  { extern void quantum_write(val_t, val_t); quantum_write(v, port); return; }
    if (vis_surreal(v))  { extern void sur_write(val_t, val_t); sur_write(v, port); return; }
    if (vis_mv(v))       { extern void mv_write(val_t, val_t); mv_write(v, port); return; }
    if (vis_matrix(v))  { extern void mat_write(val_t, val_t); mat_write(v, port); return; }
    if (vis_tensor(v))  { extern void tensor_write(val_t, val_t); tensor_write(v, port); return; }
    if (vis_f64vec(v)) {
        F64Vec *fv = as_f64v(v);
        port_write_string(port, "#f64(", 5);
        for (uint32_t i = 0; i < fv->len; i++) {
            if (i) port_write_char(port, ' ');
            int n = num_flonum_to_shortest_cstr(fv->data[i], buf, sizeof(buf));
            port_write_string(port, buf, (uint32_t)n);
        }
        port_write_char(port, ')');
        return;
    }
    if (vis_typedvec(v)) {
        /* SRFI-4 typed vectors (modules/typedvec/typedvec.c) -- printed
         * directly from the raw bytes here in core rather than calling
         * back into the module (a loadable .so, not linked against by
         * port.c). Values are formatted straight as long/unsigned long
         * (both exactly 64 bits on every platform curry supports), not
         * routed through the numeric tower/bignum promotion the module's
         * own tv_get does for Scheme-visible access -- printing never
         * needs a val_t, just correct signed/unsigned text.
         *
         * Deliberately NOT "#u8(...)"/"#s8(...)"/etc (i.e. NOT the bare
         * TAG_INFO prefix used everywhere else, e.g. procedure names):
         * the reader already treats "#u8(" as R7RS bytevector syntax
         * (read_bytevector in reader.c) and "#s" followed by digits as
         * a sexagesimal number literal (sex_parse_neugebauer) -- reusing
         * either prefix bare would make write/read silently round-trip
         * to the WRONG TYPE (a u8vector reading back as a bytevector) or
         * corrupt the read stream (an s8vector's "(1 2 3)" silently
         * swallowed as unconsumed sexagesimal-literal trailing text).
         * The "vec" suffix guarantees neither reader path's literal
         * character match succeeds, so an attempt to read one of these
         * back raises a clean read-error instead -- not yet a true
         * reader literal (matching the pre-existing #f64(...) above,
         * which has the same limitation), but no longer type-confusing
         * or silently corrupting on read. */
        TypedVec *tv = as_typedvec(v);
        static const char *tv_prefix[8] = {
            "u8vec","s8vec","u16vec","s16vec","u32vec","s32vec","u64vec","s64vec"
        };
        TVKind k = (TVKind)tv->hdr.flags;
        port_write_char(port, '#');
        port_write_string(port, tv_prefix[k], (uint32_t)strlen(tv_prefix[k]));
        port_write_char(port, '(');
        for (uint32_t i = 0; i < tv->len; i++) {
            if (i) port_write_char(port, ' ');
            const uint8_t *p = tv->data + (size_t)i * tv_elem_size(k);
            int n;
            switch (k) {
                case TV_U8:  n = snprintf(buf, sizeof(buf), "%u",  *(const uint8_t  *)p); break;
                case TV_S8:  n = snprintf(buf, sizeof(buf), "%d",  *(const int8_t   *)p); break;
                case TV_U16: { uint16_t x; memcpy(&x,p,2); n = snprintf(buf, sizeof(buf), "%u",  x); break; }
                case TV_S16: { int16_t  x; memcpy(&x,p,2); n = snprintf(buf, sizeof(buf), "%d",  x); break; }
                case TV_U32: { uint32_t x; memcpy(&x,p,4); n = snprintf(buf, sizeof(buf), "%u",  x); break; }
                case TV_S32: { int32_t  x; memcpy(&x,p,4); n = snprintf(buf, sizeof(buf), "%d",  x); break; }
                case TV_U64: { uint64_t x; memcpy(&x,p,8); n = snprintf(buf, sizeof(buf), "%llu", (unsigned long long)x); break; }
                case TV_S64: { int64_t  x; memcpy(&x,p,8); n = snprintf(buf, sizeof(buf), "%lld", (long long)x); break; }
                default: n = 0; break;
            }
            port_write_string(port, buf, (uint32_t)n);
        }
        port_write_char(port, ')');
        return;
    }
    if (vis_traced(v)) {
        Traced *t = as_traced(v);
        if (vis_symbol(t->name)) {
            int n = snprintf(buf, sizeof(buf), "#<traced-procedure %s>", as_sym(t->name)->data);
            port_write_string(port, buf, (uint32_t)n);
        } else {
            port_write_string(port, "#<traced-procedure>", 19);
        }
        return;
    }
    if (vis_tuple(v)) {
        Tuple *t = as_tuple(v);
        const char *tag = vis_up(v) ? "(up" : "(down";
        port_write_string(port, tag, (uint32_t)strlen(tag));
        for (uint32_t i = 0; i < t->len; i++) {
            port_write_char(port, ' ');
            scm_write(t->data[i], port);
        }
        port_write_char(port, ')');
        return;
    }
    if (vis_bytes(v)) {
        Bytevector *bv = as_bytes(v);
        port_write_string(port, "#u8(", 4);
        for (uint32_t i = 0; i < bv->len; i++) {
            if (i) port_write_char(port, ' ');
            int n = snprintf(buf, sizeof(buf), "%u", bv->data[i]);
            port_write_string(port, buf, (uint32_t)n);
        }
        port_write_char(port, ')');
        return;
    }
    if (vis_spinor(v)) {   /* #939 */
        spinor_write(v, port);
        return;
    }
    if (vis_condition(v)) {
        Condition *c = as_condition(v);
        const char *name = vis_symbol(c->type_sym) ? as_sym(c->type_sym)->data : "condition";
        int n = snprintf(buf, sizeof(buf), "#<condition %s>", name);
        port_write_string(port, buf, (uint32_t)n);
        return;
    }
    /* fallback */
    int n = snprintf(buf, sizeof(buf), "#<object %u>", vtype(v));
    port_write_string(port, buf, (uint32_t)n);
}

/* ---- write-shared: write with datum labels for shared/cyclic structure ---- */

/*
 * Two-pass algorithm:
 *   Pass 1: walk the structure; for each heap compound (pair, vector, string,
 *           bytevector), count references.  Objects seen more than once get a
 *           label.
 *   Pass 2: write, emitting "#N=" before the first occurrence of a labeled
 *           object and "#N#" for subsequent references.
 *
 * We only label compound mutable objects (pairs, vectors, strings, bytevectors).
 * Symbols are unique by interning; immediates are value-equal, never shared.
 */

#define WSHARED_CAP_INIT 32

typedef struct {
    val_t  key;    /* heap pointer; 0 = empty */
    int    count;  /* reference count (pass 1) */
    int    label;  /* -1 = unlabeled, >= 0 = assigned label (pass 2) */
    bool   active; /* cycles-only pass: on the current traversal path */
} WSharedEntry;

typedef struct {
    WSharedEntry *entries;
    int           cap;
    int           count;
    int           next_label;
} WSharedMap;

static WSharedMap *ws_new(void) {
    WSharedMap *m = (WSharedMap *)gc_alloc_scratch(sizeof(WSharedMap));
    m->cap = WSHARED_CAP_INIT;
    m->entries = (WSharedEntry *)gc_alloc_scratch(m->cap * sizeof(WSharedEntry));
    memset(m->entries, 0, (size_t)m->cap * sizeof(WSharedEntry));
    m->count = 0;
    m->next_label = 0;
    return m;
}

static WSharedEntry *ws_find(WSharedMap *m, val_t key) {
    int h = (int)((uint64_t)(uintptr_t)key % (unsigned)m->cap);
    for (int i = 0; i < m->cap; i++) {
        int idx = (h + i) % m->cap;
        if (m->entries[idx].key == 0) return NULL;
        if (m->entries[idx].key == key) return &m->entries[idx];
    }
    return NULL;
}

static WSharedEntry *ws_insert(WSharedMap *m, val_t key) {
    if (m->count * 2 >= m->cap) {
        int old_cap = m->cap;
        WSharedEntry *old = m->entries;
        m->cap *= 2;
        m->entries = (WSharedEntry *)gc_alloc_scratch(m->cap * sizeof(WSharedEntry));
        memset(m->entries, 0, (size_t)m->cap * sizeof(WSharedEntry));
        for (int i = 0; i < old_cap; i++) {
            if (old[i].key) {
                int h2 = (int)((uint64_t)(uintptr_t)old[i].key % (unsigned)m->cap);
                for (int j = 0; j < m->cap; j++) {
                    int idx = (h2 + j) % m->cap;
                    if (!m->entries[idx].key) { m->entries[idx] = old[i]; break; }
                }
            }
        }
    }
    int h = (int)((uint64_t)(uintptr_t)key % (unsigned)m->cap);
    for (int i = 0; i < m->cap; i++) {
        int idx = (h + i) % m->cap;
        if (!m->entries[idx].key) {
            m->entries[idx].key   = key;
            m->entries[idx].count = 0;
            m->entries[idx].label = -1;
            m->entries[idx].active = false;
            m->count++;
            return &m->entries[idx];
        }
        if (m->entries[idx].key == key) return &m->entries[idx];
    }
    return NULL;
}

static bool ws_is_compound(val_t v) {
    return vis_pair(v) || vis_vector(v) || vis_string(v) || vis_bytes(v);
}

/* Iterative over the cdr chain (recursing only into car and vector
 * elements) so a long flat list doesn't consume one C stack frame per
 * element -- mirrors ws_write_list's own cdr loop below. A recursive
 * ws_count_refs(vcdr(v), m) call here previously made an ordinary long
 * list (no cycle, no sharing) overflow the C stack on write()/display(),
 * since those now route through this pass unconditionally. */
static void ws_count_refs(val_t v, WSharedMap *m) {
    /* Issue #133: the cdr-chain loop above is already iterative (see
     * this function's own header comment), but the car recursion just
     * below is not -- a deeply CAR-nested structure built at runtime
     * (e.g. repeated `(list x)`-wrapping in a loop, never going through
     * the reader) recurses once per nesting level with no bound, the
     * same unbounded-C-recursion class #125/#129 already fixed for
     * ir_emit and the reader. Shares check_c_stack_depth (runtime.c)
     * with those, for the same reason ir_emit shares it with eval(). */
    check_c_stack_depth("write");
    while (ws_is_compound(v)) {
        WSharedEntry *e = ws_find(m, v);
        if (e) { e->count++; return; }
        e = ws_insert(m, v);
        e->count = 1;
        if (vis_pair(v)) {
            ws_count_refs(vcar(v), m);
            v = vcdr(v);
            continue;
        }
        if (vis_vector(v)) {
            Vector *vec = as_vec(v);
            for (uint32_t i = 0; i < vec->len; i++) ws_count_refs(vec->data[i], m);
        }
        /* strings and bytevectors have no sub-values */
        return;
    }
}

/* Cycles-only variant of ws_count_refs, for write and display (R7RS 6.13.3:
 * datum labels are needed only for cycles, and "must not be used if there
 * are no cycles"). A node gets count 2, and so a label, only when it is
 * reached again while it is still on the path from the root: that is the
 * target of a back edge, and every cycle has one. Shared structure that is
 * not part of a cycle keeps count 1 and is written in full, each time.
 * The cdr chain is iterative as in ws_count_refs, so its nodes stay active
 * until the chain ends; they are cleared by walking the chain again. */
static void ws_count_cycles(val_t v, WSharedMap *m) {
    check_c_stack_depth("write");
    val_t start = v;
    size_t chain = 0;                 /* pairs made active by this call */
    while (ws_is_compound(v)) {
        WSharedEntry *e = ws_find(m, v);
        if (e) { if (e->active) e->count = 2; break; }
        e = ws_insert(m, v);
        e->count = 1;
        if (vis_pair(v)) {
            e->active = true;
            chain++;
            ws_count_cycles(vcar(v), m);
            v = vcdr(v);
            continue;
        }
        if (vis_vector(v)) {
            Vector *vec = as_vec(v);
            e->active = true;
            for (uint32_t i = 0; i < vec->len; i++) ws_count_cycles(vec->data[i], m);
            e = ws_find(m, v);
            e->active = false;
        }
        break;                        /* a vector, string or bytevector ends the chain */
    }
    /* another thread may have changed a cdr since the walk above: stop at a non-pair */
    for (val_t p = start; chain > 0 && vis_pair(p); chain--, p = vcdr(p)) {
        WSharedEntry *e = ws_find(m, p);
        if (e) e->active = false;
    }
}

static void ws_write(val_t v, val_t port, WSharedMap *m, bool as_display, bool in_container);

static void ws_write_list(val_t v, val_t port, WSharedMap *m, bool as_display) {
    /* every element written here is inside a list */
    port_write_char(port, '(');
    ws_write(vcar(v), port, m, as_display, true);
    val_t rest = vcdr(v);
    while (vis_pair(rest)) {
        WSharedEntry *e2 = ws_find(m, rest);
        if (e2 && e2->count > 1) {
            port_write_string(port, " . ", 3);
            ws_write(rest, port, m, as_display, true);
            port_write_char(port, ')');
            return;
        }
        port_write_char(port, ' ');
        ws_write(vcar(rest), port, m, as_display, true);
        rest = vcdr(rest);
    }
    if (!vis_nil(rest)) { port_write_string(port, " . ", 3); ws_write(rest, port, m, as_display, true); }
    port_write_char(port, ')');
}

static void ws_write(val_t v, val_t port, WSharedMap *m, bool as_display, bool in_container) {
    /* See ws_count_refs's identical comment (issue #133) -- ws_write and
     * ws_write_list are mutually recursive once per level of CAR
     * nesting (ws_write_list's own cdr loop is already iterative, but
     * its per-element ws_write(vcar(...)) call is not); guarding this
     * single entry point covers the whole recursive tree, the same way
     * ir_emit's own single guarded entry covers ir_emit_inline_call. */
    check_c_stack_depth("write");
    if (!ws_is_compound(v)) { if (as_display) scm_display_ctx(v, port, in_container); else scm_write_ctx(v, port, in_container); return; }
    WSharedEntry *e = ws_find(m, v);
    if (e && e->count > 1) {
        if (e->label >= 0) {
            char buf[32]; int n = snprintf(buf, sizeof(buf), "#%d#", e->label);
            port_write_string(port, buf, (uint32_t)n);
            return;
        }
        e->label = m->next_label++;
        char buf[32]; int n = snprintf(buf, sizeof(buf), "#%d=", e->label);
        port_write_string(port, buf, (uint32_t)n);
    }
    if (vis_pair(v))   { ws_write_list(v, port, m, as_display); return; }
    if (vis_vector(v)) {
        Vector *vec = as_vec(v);
        port_write_string(port, "#(", 2);
        for (uint32_t i = 0; i < vec->len; i++) {
            if (i) port_write_char(port, ' ');
            ws_write(vec->data[i], port, m, as_display, true);
        }
        port_write_char(port, ')');
        return;
    }
    if (as_display) scm_display_ctx(v, port, in_container); else scm_write_ctx(v, port, in_container);
}

void scm_write_shared(val_t v, val_t port) {
    if (!ws_is_compound(v)) { scm_write(v, port); return; }
    WSharedMap *m = ws_new();
    ws_count_refs(v, m);
    ws_write(v, port, m, false, false);
}

/* write: datum labels for cycles only (R7RS 6.13.3). */
void scm_write_cyclic(val_t v, val_t port) {
    if (!ws_is_compound(v)) { scm_write(v, port); return; }
    WSharedMap *m = ws_new();
    ws_count_cycles(v, m);
    ws_write(v, port, m, false, false);
}

/* display: the same, with strings and characters unquoted. */
void scm_display_cyclic(val_t v, val_t port) {
    if (!ws_is_compound(v)) { scm_display(v, port); return; }
    WSharedMap *m = ws_new();
    ws_count_cycles(v, m);
    ws_write(v, port, m, true, false);
}

/*
 * Cycle-safe display: same two-pass shared/cyclic-structure tracking as
 * write-shared, but atoms are printed via scm_display (strings/chars
 * unquoted) rather than scm_write. This is what plain display() uses --
 * R7RS requires write/display (unlike write-simple) to not loop forever
 * on circular structure; write-shared's existing machinery already does
 * that correctly; only display's own naive fallback for the atom case
 * differs from write's.
 */
void scm_display_shared(val_t v, val_t port) {
    if (!ws_is_compound(v)) { scm_display(v, port); return; }
    WSharedMap *m = ws_new();
    ws_count_refs(v, m);
    ws_write(v, port, m, true, false);
}

void scm_display(val_t v, val_t port) { scm_display_ctx(v, port, false); }

static void scm_display_ctx(val_t v, val_t port, bool in_container) {
    /* Like write but strings/chars printed without quotes/escapes */
    if (vis_string(v)) {
        { uint32_t n_; const char *d_ = str_view(as_str(v), &n_); port_write_string(port, d_, n_); }
        return;
    }
    if (vis_char(v)) {
        port_write_char(port, (int)vunchr(v));
        return;
    }
    if (vis_symbol(v)) {
        port_write_string(port, as_sym(v)->data, as_sym(v)->len);
        return;
    }
    scm_write_ctx(v, port, in_container);
}

void scm_newline(val_t port) {
    port_write_char(port, '\n');
}
