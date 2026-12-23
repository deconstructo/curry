/*
 * curry_neo4j — Neo4j graph database module, raw Bolt 4.x/5.x protocol.
 *
 * No external C dependencies; talks directly to Neo4j over TCP sockets using
 * the Bolt binary protocol and PackStream encoding.  Modelled on the Redis
 * module (modules/redis/redis.c), including its TLS pattern: when built with
 * OpenSSL present, HAVE_NEO4J_TLS is defined and neo4j-connect-tls wraps the
 * socket in a TLS session (SSL_connect) before the Bolt handshake bytes are
 * ever sent, so credentials (and everything else) never cross the wire in
 * cleartext for connections that opt into it. Plain neo4j-connect is
 * unchanged and still sends HELLO/LOGON in cleartext — Neo4j servers with
 * TLS disabled (a common local-dev default) don't support the alternative.
 *
 * Scheme API:
 *   (neo4j-connect host port)               -> conn
 *   (neo4j-connect host port user password) -> conn
 *   (neo4j-connect-tls host port)                     -> conn  (requires OpenSSL at build time)
 *   (neo4j-connect-tls host port user password)       -> conn  (AUTH over TLS)
 *   (neo4j-connect-tls host port user password ca)    -> conn  (custom CA cert file)
 *   (neo4j-disconnect conn)                 -> void
 *   (neo4j-run conn cypher)                 -> list of row-alists
 *   (neo4j-run conn cypher params-alist)    -> list of row-alists
 *   (neo4j-begin-tx conn)                   -> tx
 *   (neo4j-commit tx)                       -> void
 *   (neo4j-rollback tx)                     -> void
 *
 * Result type mapping (PackStream → Scheme):
 *   Null       → '()
 *   Boolean    → #t / #f
 *   Integer    → fixnum
 *   Float      → flonum
 *   String     → string
 *   Bytes      → bytevector
 *   List       → list
 *   Map        → alist  ((key . val) ...)
 *   Node       → alist  ((id . N) (labels . (str ...)) (properties . alist))
 *   Rel        → alist  ((id . N) (type . str) (start . N) (end . N) (properties . alist))
 *   Path       → list of alternating nodes/rels
 */

#include <curry.h>
#include <curry_checked_args.h>
#include "gc.h"
#include "eval.h"    /* wind_push_cleanup, SCM_PROTECT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <errno.h>
#include <math.h>

#ifdef HAVE_NEO4J_TLS
#  include <openssl/ssl.h>
#  include <openssl/err.h>
#endif

#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  pragma comment(lib, "ws2_32.lib")
typedef SOCKET sock_t;
#  define SOCK_INVALID  INVALID_SOCKET
#  define sock_close    closesocket
#  define sock_write(fd,b,n)  send((fd),(b),(int)(n),0)
#  define sock_read(fd,b,n)   recv((fd),(b),(int)(n),0)
#else
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <netdb.h>
#  include <unistd.h>
typedef int sock_t;
#  define SOCK_INVALID  (-1)
#  define sock_close    close
#  ifdef MSG_NOSIGNAL   /* a server that has gone away is an error, not SIGPIPE */
#    define sock_write(fd,b,n)  send((fd),(b),(n),MSG_NOSIGNAL)
#  else                  /* macOS: SO_NOSIGPIPE, set in bolt_connect */
#    define sock_write  write
#  endif
#  define sock_read     read
#endif

/* ---- Connection handle --------------------------------------------------*/

#define NET_BUF 65536

typedef struct {
    sock_t  fd;
#ifdef HAVE_NEO4J_TLS
    SSL_CTX *ssl_ctx;  /* NULL for plain TCP connections */
    SSL     *ssl;
#endif
    uint8_t net[NET_BUF];
    size_t  nlen, npos;
    int     bolt_major, bolt_minor;
    bool    broken;   /* a message was cut off part-way: where the next one starts is unknown */
    bool    busy;     /* a request was sent and has not ended well: RESET is needed */
    int     requests; /* requests now between request_begin and request_end */
    bool    closed;   /* disconnected during a request: the last of them frees this */
    int     pending;  /* requests whose last reply (SUCCESS, FAILURE, IGNORED) is unread */
    enum { TX_NONE, TX_OPEN, TX_LOST } tx;  /* TX_LOST: an error ended it, not the program */
    intptr_t tx_serial;                     /* number of the newest transaction */
} NeoConn;

/* Largest message sent or accepted. A parameter whose parts are shared grows to 2^n
 * parts when it is written out (#898), and a server can send chunks without end (#902). */
#define MSG_MAX ((size_t)256 << 20)

/* The core makes and checks the handle (curry_handle_*): the pointer is accepted only
 * if neo4j-connect made it and neo4j-disconnect has not released it (#165, #828). A
 * transaction handle is an alias of its connection's with the transaction's number:
 * it is good while the connection is, and tx_check compares the number. */
static curry_val tx_box(NeoConn *c) {
    return curry_make_pair(curry_handle_alias("neo4j-tx", c), curry_make_fixnum(c->tx_serial));
}
static bool is_tx(curry_val v) { return curry_is_pair(v) && curry_is_fixnum(curry_cdr(v)); }

static NeoConn *conn_unbox(curry_val v, const char *ctx) {
    if (curry_handle_is(v, "neo4j-conn")) return (NeoConn *)curry_handle_get(v, "neo4j-conn", ctx);
    return (NeoConn *)curry_handle_get_via(is_tx(v) ? curry_car(v) : curry_nil(), "neo4j-tx", "neo4j-conn", ctx);
}

/* ---- Network I/O --------------------------------------------------------*/

static void net_write(NeoConn *c, const uint8_t *buf, size_t len) {
    while (len > 0) {
        ssize_t n;
#ifdef HAVE_NEO4J_TLS
        if (c->ssl)
            n = (ssize_t)SSL_write(c->ssl, buf, (int)len);
        else
#endif
            n = (ssize_t)sock_write(c->fd, (const char *)buf, len);
        if (n <= 0) curry_error("neo4j: write failed: %s", strerror(errno));
        buf += n; len -= (size_t)n;
    }
}

static uint8_t net_byte(NeoConn *c) {
    if (c->npos >= c->nlen) {
        ssize_t n;
#ifdef HAVE_NEO4J_TLS
        if (c->ssl)
            n = (ssize_t)SSL_read(c->ssl, c->net, NET_BUF);
        else
#endif
            n = (ssize_t)sock_read(c->fd, (char *)c->net, NET_BUF);
        if (n <= 0) curry_error("neo4j: connection closed");
        c->nlen = (size_t)n; c->npos = 0;
    }
    return c->net[c->npos++];
}

/* ---- PackStream writer --------------------------------------------------*/

/* A message being built. Its bytes are GC memory (atomic: no pointers), not
 * malloc'd: an error raised while a message is encoded or sent jumps past
 * any free, and malloc'd buffers leaked, one per failed call (#892, #898). */
typedef struct { uint8_t *data; size_t len, cap; } PSBuf;

static void ps_grow(PSBuf *b, size_t need) {
    if (need > MSG_MAX - b->len)
        curry_error("neo4j: the query and its parameters are larger than %d MB", (int)(MSG_MAX >> 20));
    if (b->len + need <= b->cap) return;
    size_t nc = b->cap ? b->cap * 2 : 256;
    while (nc < b->len + need) nc *= 2;
    uint8_t *nd = gc_alloc_atomic(nc);
    if (!nd) curry_error("neo4j: out of memory");
    if (b->len) memcpy(nd, b->data, b->len);
    b->data = nd;
    b->cap = nc;
}

static void ps_byte(PSBuf *b, uint8_t v) {
    ps_grow(b, 1); b->data[b->len++] = v;
}

static void ps_u16be(PSBuf *b, uint16_t v) {
    ps_byte(b, (uint8_t)(v >> 8)); ps_byte(b, (uint8_t)v);
}
static void ps_u32be(PSBuf *b, uint32_t v) {
    ps_u16be(b, (uint16_t)(v >> 16)); ps_u16be(b, (uint16_t)v);
}
static void ps_u64be(PSBuf *b, uint64_t v) {
    ps_u32be(b, (uint32_t)(v >> 32)); ps_u32be(b, (uint32_t)v);
}

static void ps_int(PSBuf *b, int64_t v) {
    if (v >= -16 && v <= 127) { ps_byte(b, (uint8_t)(v & 0xFF)); }
    else if (v >= -128 && v <= 127) { ps_byte(b, 0xC8); ps_byte(b, (uint8_t)(v & 0xFF)); }
    else if (v >= -32768 && v <= 32767) { ps_byte(b, 0xC9); ps_u16be(b, (uint16_t)(v & 0xFFFF)); }
    else if (v >= -2147483648LL && v <= 2147483647LL) { ps_byte(b, 0xCA); ps_u32be(b, (uint32_t)(v & 0xFFFFFFFF)); }
    else { ps_byte(b, 0xCB); ps_u64be(b, (uint64_t)v); }
}

static void ps_float(PSBuf *b, double d) {
    uint64_t bits; memcpy(&bits, &d, 8);
    ps_byte(b, 0xC1); ps_u64be(b, bits);
}

static void ps_null(PSBuf *b) { ps_byte(b, 0xC0); }
static void ps_bool(PSBuf *b, bool v) { ps_byte(b, v ? 0xC3 : 0xC2); }

static void ps_string_hdr(PSBuf *b, size_t n) {
    if (n <= 15)       { ps_byte(b, (uint8_t)(0x80 | n)); }
    else if (n <= 255) { ps_byte(b, 0xD0); ps_byte(b, (uint8_t)n); }
    else if (n <= 65535) { ps_byte(b, 0xD1); ps_u16be(b, (uint16_t)n); }
    else { ps_byte(b, 0xD2); ps_u32be(b, (uint32_t)n); }
}

static void ps_bytes_str(PSBuf *b, const char *s, size_t n) {
    ps_string_hdr(b, n);
    ps_grow(b, n); memcpy(b->data + b->len, s, n); b->len += n;
}

static void ps_cstr(PSBuf *b, const char *s) { ps_bytes_str(b, s, strlen(s)); }

/* A Scheme string with its length: strlen stopped at the first NUL, so
 * "a\0b" was sent as "a". */
static void ps_scm_str(PSBuf *b, curry_val v) {
    uint32_t n;
    const char *s = curry_string_view(v, &n);
    ps_bytes_str(b, s, n);
}

static void ps_list_hdr(PSBuf *b, size_t n) {
    if (n <= 15)       { ps_byte(b, (uint8_t)(0x90 | n)); }
    else if (n <= 255) { ps_byte(b, 0xD4); ps_byte(b, (uint8_t)n); }
    else if (n <= 65535) { ps_byte(b, 0xD5); ps_u16be(b, (uint16_t)n); }
    else { ps_byte(b, 0xD6); ps_u32be(b, (uint32_t)n); }
}

static void ps_map_hdr(PSBuf *b, size_t n) {
    if (n <= 15)       { ps_byte(b, (uint8_t)(0xA0 | n)); }
    else if (n <= 255) { ps_byte(b, 0xD8); ps_byte(b, (uint8_t)n); }
    else if (n <= 65535) { ps_byte(b, 0xD9); ps_u16be(b, (uint16_t)n); }
    else { ps_byte(b, 0xDA); ps_u32be(b, (uint32_t)n); }
}

static void ps_struct_hdr(PSBuf *b, uint8_t tag, size_t fields) {
    if (fields <= 15) { ps_byte(b, (uint8_t)(0xB0 | fields)); }
    else if (fields <= 255) { ps_byte(b, 0xDC); ps_byte(b, (uint8_t)fields); }
    else { ps_byte(b, 0xDD); ps_u16be(b, (uint16_t)fields); }
    ps_byte(b, tag);
}

static void ps_from_scheme(PSBuf *b, curry_val v);

/* #892: the count goes into the message header before the elements, so a
 * circular list (which hung the plain loop) is refused, and every walk that
 * writes elements stops at the count. */
static int scheme_list_len(curry_val lst) {
    int n = curry_list_length(lst);
    if (n < 0) curry_error("neo4j: expected a proper list");
    return n;
}

/* Nested lists and alists deeper than this are refused: a list that holds
 * itself through its car ((set-car! l l)) recursed until the C stack
 * overflowed (#892). */
#define PS_MAX_DEPTH 256

/* The elements of the proper list v, copied into a vector before anything is
 * written: the map or list header carries the count, so the elements written
 * after it must be exactly those (another thread may change the list while
 * it is encoded) (#892). */
static curry_val ps_snapshot(curry_val v) {
    int n = scheme_list_len(v);
    curry_val vec = curry_make_vector((uint32_t)n, curry_nil());
    uint32_t i = 0;
    for (curry_val p = v; i < (uint32_t)n && curry_is_pair(p); p = curry_cdr(p), i++)
        curry_vector_set(vec, i, curry_car(p));
    if (i < (uint32_t)n) curry_error("neo4j: a list changed while it was encoded");
    return vec;
}

static void ps_from_scheme_d(PSBuf *b, curry_val v, int depth) {
    if (curry_is_nil(v))    { ps_null(b); return; }
    if (curry_is_bool(v))   { ps_bool(b, curry_bool(v)); return; }
    if (curry_is_fixnum(v)) { ps_int(b, (int64_t)curry_fixnum(v)); return; }
    if (curry_is_float(v))  { ps_float(b, curry_float(v)); return; }
    if (curry_is_string(v)) { ps_scm_str(b, v); return; }
    if (curry_is_symbol(v)) { ps_cstr(b, curry_symbol(v)); return; }
    if (curry_is_pair(v)) {
        if (depth >= PS_MAX_DEPTH)
            curry_error("neo4j: a parameter is nested more than %d deep", PS_MAX_DEPTH);
        curry_val vec = ps_snapshot(v);
        uint32_t n = curry_vector_length(vec);
        /* alist detection: every element is a pair whose car is a symbol or a
         * string, the only keys a PackStream map can have. A list of lists
         * such as ((1 2) (3 4)) is a list: taken as an alist it was sent as
         * a map with integer keys, which the server refuses. */
        bool is_alist = true;
        for (uint32_t i = 0; i < n; i++) {
            curry_val e = curry_vector_ref(vec, i);
            if (!curry_is_pair(e) || !(curry_is_symbol(curry_car(e)) || curry_is_string(curry_car(e))))
                { is_alist = false; break; }
        }
        if (is_alist) {
            ps_map_hdr(b, (size_t)n);
            for (uint32_t i = 0; i < n; i++) {
                curry_val kv = curry_vector_ref(vec, i);
                curry_val k = curry_car(kv), val2 = curry_cdr(kv);
                if (curry_is_symbol(k)) ps_cstr(b, curry_symbol(k));
                else ps_scm_str(b, k);
                ps_from_scheme_d(b, val2, depth + 1);
            }
        } else {
            ps_list_hdr(b, (size_t)n);
            for (uint32_t i = 0; i < n; i++)
                ps_from_scheme_d(b, curry_vector_ref(vec, i), depth + 1);
        }
        return;
    }
    curry_error("neo4j: cannot encode Scheme value as PackStream parameter");
}

static void ps_from_scheme(PSBuf *b, curry_val v) { ps_from_scheme_d(b, v, 0); }

/* ---- Bolt chunked framing -----------------------------------------------*/

/* Send a complete message wrapped in Bolt chunks. The connection counts as broken
 * until all of it is sent. */
static void bolt_send(NeoConn *c, PSBuf *msg) {
    c->busy = c->broken = true;
    size_t off = 0;
    while (off < msg->len) {
        size_t chunk = msg->len - off;
        if (chunk > 65535) chunk = 65535;
        uint8_t hdr[2] = { (uint8_t)(chunk >> 8), (uint8_t)chunk };
        net_write(c, hdr, 2);
        net_write(c, msg->data + off, chunk);
        off += chunk;
    }
    uint8_t end[2] = { 0, 0 };
    net_write(c, end, 2);
    c->broken = false;
    c->pending++;
}

/* Read one complete message (all chunks until 0x0000) into a GC buffer
   (atomic: an error while it is read or decoded leaves nothing to free).
   *out_len is set to the assembled length. An error leaves the connection broken. */
static uint8_t *bolt_recv(NeoConn *c, size_t *out_len) {
    c->broken = true;
    size_t cap = 4096, len = 0;
    uint8_t *buf = gc_alloc_atomic(cap);
    if (!buf) curry_error("neo4j: out of memory");
    for (;;) {
        uint8_t h0 = net_byte(c), h1 = net_byte(c);
        size_t chunk = ((size_t)h0 << 8) | h1;
        if (chunk == 0 && len == 0) continue;  /* the server's keep-alive, between messages */
        if (chunk == 0) break;  /* end-of-message */
        if (chunk > MSG_MAX - len)
            curry_error("neo4j: the server sent a message larger than %d MB", (int)(MSG_MAX >> 20));
        if (len + chunk > cap) {
            while (cap < len + chunk) cap *= 2;
            uint8_t *nb = gc_alloc_atomic(cap);
            if (!nb) curry_error("neo4j: out of memory");
            memcpy(nb, buf, len);
            buf = nb;
        }
        for (size_t i = 0; i < chunk; i++)
            buf[len++] = net_byte(c);
    }
    c->broken = false;
    *out_len = len;
    return buf;
}

/* ---- PackStream reader --------------------------------------------------*/

typedef struct { const uint8_t *data; size_t pos, len; int depth; } PSCur;

/* Lists, maps and structures in a reply may be nested this deep: without a limit a
 * message of a few hundred kB overflowed the C stack (#902). */
#define PS_MAX_REPLY_DEPTH 1000

static uint8_t cur_byte(PSCur *c) {
    if (c->pos >= c->len) curry_error("neo4j: truncated PackStream message");
    return c->data[c->pos++];
}
static uint16_t cur_u16(PSCur *c) { uint8_t a=cur_byte(c),b=cur_byte(c); return (uint16_t)((a<<8)|b); }
static uint32_t cur_u32(PSCur *c) { uint16_t a=cur_u16(c),b=cur_u16(c); return ((uint32_t)a<<16)|b; }
static uint64_t cur_u64(PSCur *c) { uint32_t a=cur_u32(c),b=cur_u32(c); return ((uint64_t)a<<32)|b; }

static curry_val ps_decode(PSCur *c);

static curry_val ps_read_string(PSCur *c, size_t n) {
    if (n > c->len - c->pos) curry_error("neo4j: string overrun in message");
    /* with its length: a NUL in the string no longer ends it */
    curry_val r = curry_make_string_n((const char *)c->data + c->pos, (uint32_t)n);
    c->pos += n;
    return r;
}

static curry_val ps_read_list(PSCur *c, size_t n) {
    /* build forward list */
    /* Every PackStream value is at least 1 byte, so a claimed element
     * count greater than the remaining buffer is never valid — reject it
     * before the allocation below, rather than letting an attacker-
     * controlled n (up to ~4 billion for the 4-byte-length list marker)
     * force a huge premature malloc. */
    if (n > c->len - c->pos) curry_error("neo4j: list overrun in message");
    /* GC memory, which Boehm scans: in malloc'd memory the elements decoded
     * so far were invisible to it, and a collection during the rest of the
     * list freed them and reused their memory (wrong elements, no error). */
    curry_val *elems = gc_alloc((n ? n : 1) * sizeof(curry_val));
    if (!elems) curry_error("neo4j: out of memory");
    for (size_t i = 0; i < n; i++) elems[i] = ps_decode(c);
    curry_val lst = curry_nil();
    for (size_t i = n; i-- > 0;) lst = curry_make_pair(elems[i], lst);
    return lst;
}

static curry_val ps_read_map(PSCur *c, size_t n) {
    curry_val alist = curry_nil();
    for (size_t i = 0; i < n; i++) {
        curry_val k = ps_decode(c);
        curry_val v = ps_decode(c);
        alist = curry_make_pair(curry_make_pair(k, v), alist);
    }
    /* reverse to preserve order */
    curry_val rev = curry_nil();
    while (curry_is_pair(alist)) { rev = curry_make_pair(curry_car(alist), rev); alist = curry_cdr(alist); }
    return rev;
}

static curry_val ps_read_struct(PSCur *c, size_t n) {
    uint8_t tag = cur_byte(c);
    switch (tag) {
    case 0x4E: { /* Node: id, labels, properties */
        curry_val id    = ps_decode(c);
        curry_val labs  = ps_decode(c);
        curry_val props = ps_decode(c);
        /* Optional element_id (Bolt 5.x field) */
        if (n >= 4) { curry_val _eid = ps_decode(c); (void)_eid; }
        return curry_make_pair(curry_make_pair(curry_make_symbol("id"), id),
               curry_make_pair(curry_make_pair(curry_make_symbol("labels"), labs),
               curry_make_pair(curry_make_pair(curry_make_symbol("properties"), props),
               curry_nil())));
    }
    case 0x52: { /* Relationship: id, start_id, end_id, type, properties */
        curry_val id    = ps_decode(c);
        curry_val sid   = ps_decode(c);
        curry_val eid   = ps_decode(c);
        curry_val type  = ps_decode(c);
        curry_val props = ps_decode(c);
        /* Optional element_id fields (Bolt 5.x) */
        for (size_t i = 5; i < n; i++) { curry_val _x = ps_decode(c); (void)_x; }
        return curry_make_pair(curry_make_pair(curry_make_symbol("id"), id),
               curry_make_pair(curry_make_pair(curry_make_symbol("type"), type),
               curry_make_pair(curry_make_pair(curry_make_symbol("start"), sid),
               curry_make_pair(curry_make_pair(curry_make_symbol("end"), eid),
               curry_make_pair(curry_make_pair(curry_make_symbol("properties"), props),
               curry_nil())))));
    }
    case 0x72: { /* UnboundRelationship */
        curry_val id    = ps_decode(c);
        curry_val type  = ps_decode(c);
        curry_val props = ps_decode(c);
        for (size_t i = 3; i < n; i++) { curry_val _x = ps_decode(c); (void)_x; }
        return curry_make_pair(curry_make_pair(curry_make_symbol("id"), id),
               curry_make_pair(curry_make_pair(curry_make_symbol("type"), type),
               curry_make_pair(curry_make_pair(curry_make_symbol("properties"), props),
               curry_nil())));
    }
    case 0x50: { /* Path: nodes, rels, sequence */
        curry_val nodes = ps_decode(c);
        curry_val rels  = ps_decode(c);
        curry_val seq   = ps_decode(c);
        /* Reconstruct path as list of alternating nodes/rels */
        (void)nodes; (void)rels; (void)seq;
        /* Return raw for now — full reconstruction is complex */
        return curry_make_pair(curry_make_symbol("path"),
               curry_make_pair(nodes, curry_make_pair(rels, curry_make_pair(seq, curry_nil()))));
    }
    default: {
        /* Decode remaining fields and return a tagged list */
        curry_val fields = curry_nil();
        for (size_t i = 0; i < n; i++) {
            curry_val f = ps_decode(c);
            fields = curry_make_pair(f, fields);
        }
        /* Reverse */
        curry_val rev = curry_nil();
        while (curry_is_pair(fields)) { rev = curry_make_pair(curry_car(fields), rev); fields = curry_cdr(fields); }
        char tag_str[16]; snprintf(tag_str, sizeof(tag_str), "struct#%02X", tag);
        return curry_make_pair(curry_make_symbol(tag_str), rev);
    }
    }
}

static curry_val ps_read_bytes(PSCur *c, size_t n) {
    /* checked before the memory is allocated; pos + n could wrap (#902) */
    if (n > c->len - c->pos) curry_error("neo4j: bytes overrun in message");
    curry_val bv = curry_make_bytevector((uint32_t)n, 0);
    for (size_t i = 0; i < n; i++) curry_bytevector_set(bv, (uint32_t)i, cur_byte(c));
    return bv;
}

static curry_val ps_decode_1(PSCur *c);

static curry_val ps_decode(PSCur *c) {
    if (c->depth >= PS_MAX_REPLY_DEPTH)
        curry_error("neo4j: a reply is nested more than %d deep", PS_MAX_REPLY_DEPTH);
    c->depth++;
    curry_val v = ps_decode_1(c);
    c->depth--;
    return v;
}

static curry_val ps_decode_1(PSCur *c) {
    uint8_t b = cur_byte(c);

    /* Tiny positive integer */
    if (b <= 0x7F) return curry_make_fixnum((intptr_t)b);
    /* Tiny negative integer */
    if (b >= 0xF0) return curry_make_fixnum((intptr_t)(int8_t)b);

    switch (b) {
    case 0xC0: return curry_nil();
    case 0xC2: return curry_make_bool(false);
    case 0xC3: return curry_make_bool(true);
    case 0xC1: { uint64_t bits = cur_u64(c); double d; memcpy(&d,&bits,8); return curry_make_float(d); }
    case 0xC8: { int8_t  v = (int8_t) cur_byte(c); return curry_make_fixnum(v); }
    case 0xC9: { int16_t v = (int16_t)cur_u16(c);  return curry_make_fixnum(v); }
    case 0xCA: { int32_t v = (int32_t)cur_u32(c);  return curry_make_fixnum(v); }
    case 0xCB: { int64_t v = (int64_t)cur_u64(c);  return curry_make_fixnum((intptr_t)v); }

    /* Bytes */
    case 0xCC: return ps_read_bytes(c, cur_byte(c));
    case 0xCD: return ps_read_bytes(c, cur_u16(c));
    case 0xCE: return ps_read_bytes(c, cur_u32(c));

    /* Strings */
    case 0xD0: return ps_read_string(c, cur_byte(c));
    case 0xD1: return ps_read_string(c, cur_u16(c));
    case 0xD2: return ps_read_string(c, cur_u32(c));

    /* Lists */
    case 0xD4: return ps_read_list(c, cur_byte(c));
    case 0xD5: return ps_read_list(c, cur_u16(c));
    case 0xD6: return ps_read_list(c, cur_u32(c));

    /* Maps */
    case 0xD8: return ps_read_map(c, cur_byte(c));
    case 0xD9: return ps_read_map(c, cur_u16(c));
    case 0xDA: return ps_read_map(c, cur_u32(c));

    /* Structs (extended) */
    case 0xDC: return ps_read_struct(c, cur_byte(c));
    case 0xDD: return ps_read_struct(c, cur_u16(c));

    default:
        /* Tiny forms: 0x80-0x8F string, 0x90-0x9F list, 0xA0-0xAF map, 0xB0-0xBF struct */
        if (b >= 0xB0 && b <= 0xBF) return ps_read_struct(c, b & 0x0F);
        if (b >= 0xA0 && b <= 0xAF) return ps_read_map(c, b & 0x0F);
        if (b >= 0x90 && b <= 0x9F) return ps_read_list(c, b & 0x0F);
        if (b >= 0x80 && b <= 0x8F) return ps_read_string(c, b & 0x0F);
        curry_error("neo4j: unknown PackStream marker 0x%02X", b);
    }
}

/* ---- Bolt message helpers -----------------------------------------------*/

/* HELLO {user_agent, scheme, principal, credentials} for Bolt 4.x
   HELLO {user_agent} + LOGON {scheme, principal, credentials} for Bolt 5.1+ */
static void build_hello(PSBuf *msg, const char *user, const char *password, int bolt_major, int bolt_minor) {
    bool needs_logon = (bolt_major > 5) || (bolt_major == 5 && bolt_minor >= 1);
    if (!needs_logon) {
        /* Combined HELLO with auth (Bolt 4.x, Bolt 5.0) */
        int fields = (user && password) ? 4 : 1;
        ps_struct_hdr(msg, 0x01, 1);
        ps_map_hdr(msg, (size_t)fields);
        ps_cstr(msg, "user_agent"); ps_cstr(msg, "curry-neo4j/1.0");
        if (user && password) {
            ps_cstr(msg, "scheme");      ps_cstr(msg, "basic");
            ps_cstr(msg, "principal");   ps_cstr(msg, user);
            ps_cstr(msg, "credentials"); ps_cstr(msg, password);
        }
    } else {
        /* Bolt 5.1+: HELLO without auth. From Bolt 5.3 the server requires
         * bolt_agent, a map of strings with at least "product"; without it
         * neo4j refuses the connection ("Illegal value for field bolt_agent"). */
        bool agent = (bolt_major > 5) || (bolt_major == 5 && bolt_minor >= 3);
        ps_struct_hdr(msg, 0x01, 1);
        ps_map_hdr(msg, agent ? 2 : 1);
        ps_cstr(msg, "user_agent"); ps_cstr(msg, "curry-neo4j/1.0");
        if (agent) {
            ps_cstr(msg, "bolt_agent");
            ps_map_hdr(msg, 1);
            ps_cstr(msg, "product"); ps_cstr(msg, "curry-neo4j/1.0");
        }
    }
}

static void build_logon(PSBuf *msg, const char *user, const char *password) {
    ps_struct_hdr(msg, 0x6A, 1);  /* LOGON tag 0x6A */
    if (user && password) {
        ps_map_hdr(msg, 3);
        ps_cstr(msg, "scheme");      ps_cstr(msg, "basic");
        ps_cstr(msg, "principal");   ps_cstr(msg, user);
        ps_cstr(msg, "credentials"); ps_cstr(msg, password);
    } else {
        ps_map_hdr(msg, 1);
        ps_cstr(msg, "scheme"); ps_cstr(msg, "none");
    }
}

/* Response message types */
#define BOLT_SUCCESS  0x70
#define BOLT_FAILURE  0x7F
#define BOLT_IGNORED  0x7E
#define BOLT_RECORD   0x71

typedef struct {
    uint8_t   type;       /* BOLT_SUCCESS / BOLT_FAILURE / BOLT_RECORD / BOLT_IGNORED */
    curry_val payload;    /* decoded PackStream value */
} BoltMsg;

/* The next message, not decoded. Whatever happens to its contents afterwards, the
 * connection knows which replies are still to come. */
static uint8_t *bolt_recv_raw(NeoConn *c, size_t *mlen) {
    uint8_t *raw = bolt_recv(c, mlen);
    uint8_t type = *mlen < 2 ? 0 : raw[1];
    if (*mlen < 2 || raw[0] < 0xB0 || raw[0] > 0xBF ||
        (type != BOLT_SUCCESS && type != BOLT_FAILURE && type != BOLT_IGNORED && type != BOLT_RECORD)) {
        c->broken = true;
        curry_error("neo4j: the server sent something that is not a Bolt reply");
    }
    if (type != BOLT_RECORD) c->pending--;
    return raw;
}

static BoltMsg bolt_recv_msg(NeoConn *c) {
    size_t mlen;
    uint8_t *raw = bolt_recv_raw(c, &mlen);
    BoltMsg m = { raw[1], curry_nil() };
    if (mlen > 2) {
        /* Parse the payload (single value = the struct's only field) */
        PSCur cur = { raw, 2, mlen, 0 };
        m.payload = ps_decode(&cur);
    }
    return m;
}

/* RESET ends whatever the server was doing, an open transaction included. It answers
 * the requests before it first: pass over those replies, or the next request would
 * take them for its own (#902). */
static void bolt_reset(NeoConn *c) {
    PSBuf reset = {0};
    ps_struct_hdr(&reset, 0x0F, 0);
    bolt_send(c, &reset);
    uint8_t type = 0;
    while (c->pending > 0) {
        size_t mlen;
        type = bolt_recv_raw(c, &mlen)[1];
    }
    if (type != BOLT_SUCCESS) curry_error("neo4j: RESET failed");
}

/* If an error left a request unfinished, put the connection right. */
static void conn_recover(NeoConn *c) {
    if (!c->busy) return;
    if (c->tx == TX_OPEN) c->tx = TX_LOST;
    if (!c->broken) {
        /* The error being raised is the one to report: this one is not shown to
         * handler-bind handlers either, which run before anything unwinds. */
        CondHandler *outer = current_cond_handler;
        current_cond_handler = NULL;
        ExnHandler h;
        SCM_PROTECT(h, bolt_reset(c), c->broken = true);
        current_cond_handler = outer;
    }
    c->busy = false;
}

static void conn_close(NeoConn *c) {
#ifdef HAVE_NEO4J_TLS
    if (c->ssl) {
        if (!c->broken) SSL_shutdown(c->ssl);
        SSL_free(c->ssl);
        SSL_CTX_free(c->ssl_ctx);
    }
#endif
    sock_close(c->fd);
    free(c);
}

/* Runs when a request is left, whether it returned or an error was raised. */
static void request_cleanup(void *arg) {
    NeoConn *c = arg;
    if (!c->closed) conn_recover(c);
    if (--c->requests == 0 && c->closed) { c->broken = true; conn_close(c); }
}

/* Every request is between these two. A handler-bind handler runs inside the request
 * whose error it handles, and can make another request or disconnect. The caller keeps
 * the frame in a volatile variable: only that keeps the GC from freeing it, and after
 * a direct call of curry_error an ordinary variable is no longer needed. request_end
 * can free c. */
static WindFrame *request_begin(NeoConn *c) {
    conn_recover(c);
    if (c->broken)
        curry_error("neo4j: an earlier error left this connection unusable; disconnect and connect again");
    WindFrame *wf = wind_push_cleanup(request_cleanup, c);
    c->requests++;
    return wf;
}
static void request_end(NeoConn *c, WindFrame *wf) {
    c->busy = false;
    wind_pop_cleanup(wf);
}

/* v is what the caller gave: a transaction handle, or its connection's. A request for a
 * transaction that is over must not reach the server: a query would be done, and
 * committed, on its own, or be part of the next transaction. */
static void tx_check(NeoConn *c, curry_val v, const char *ctx) {
    if (is_tx(v) && curry_fixnum(curry_cdr(v)) != c->tx_serial)
        curry_error("%s: this transaction has ended, and a later one was started", ctx);
    if (c->tx == TX_LOST) curry_error("%s: an earlier error ended this transaction", ctx);
    if (c->tx == TX_NONE) curry_error("%s: no transaction is open", ctx);
}

/* Raise the server's message, "neo4j: code: message". */
static void bolt_raise_failure(BoltMsg m) {
    const char *code = "Unknown", *msg = "Unknown error";
    for (curry_val p = m.payload; curry_is_pair(p); p = curry_cdr(p)) {
        curry_val kv = curry_car(p);
        if (!curry_is_pair(kv) || !curry_is_string(curry_car(kv)) || !curry_is_string(curry_cdr(kv))) continue;
        if (strcmp(curry_string(curry_car(kv)), "code") == 0)    code = curry_string(curry_cdr(kv));
        if (strcmp(curry_string(curry_car(kv)), "message") == 0) msg  = curry_string(curry_cdr(kv));
    }
    curry_error("neo4j: %s: %s", code, msg);
}

static void bolt_expect_success(NeoConn *c) {
    BoltMsg m = bolt_recv_msg(c);
    if (m.type == BOLT_FAILURE) bolt_raise_failure(m);
    if (m.type != BOLT_SUCCESS) curry_error("neo4j: the server ignored the request");
}

/* Extract a string list from a SUCCESS metadata alist by key */
static curry_val alist_get(curry_val alist, const char *key) {
    curry_val p = alist;
    while (curry_is_pair(p)) {
        curry_val kv = curry_car(p);
        if (curry_is_pair(kv)) {
            curry_val k = curry_car(kv);
            if (curry_is_string(k) && strcmp(curry_string(k), key) == 0)
                return curry_cdr(kv);
        }
        p = curry_cdr(p);
    }
    return curry_make_bool(false);
}

/* On leaving bolt_connect: arg points to the connection, or to NULL once it is good */
static void connect_cleanup(void *arg) {
    NeoConn *c = *(NeoConn **)arg;
    if (c) { c->broken = true; conn_close(c); }
}

/* ---- Bolt handshake + connect -------------------------------------------*/

static NeoConn *bolt_connect(const char *host, int port,
                              const char *user, const char *password,
                              bool use_tls, const char *ca_cert) {
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);

    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family   = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port_str, &hints, &res) != 0)
        curry_error("neo4j-connect: cannot resolve %s", host);

    sock_t fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd == SOCK_INVALID) { freeaddrinfo(res); curry_error("neo4j-connect: socket()"); }
    /* A message is several small writes: without this TCP can hold back the last ones
     * until the server confirms the first, about 40 ms for each message. */
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&(int){1}, sizeof(int));
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &(int){1}, sizeof(int));
#endif
    if (connect(fd, res->ai_addr, (socklen_t)res->ai_addrlen) != 0) {
        sock_close(fd); freeaddrinfo(res);
        curry_error("neo4j-connect: connect to %s:%d: %s", host, port, strerror(errno));
    }
    freeaddrinfo(res);

    NeoConn *c = calloc(1, sizeof(NeoConn));
    if (!c) { sock_close(fd); curry_error("neo4j-connect: out of memory"); }
    c->fd = fd;

    if (use_tls) {
#ifdef HAVE_NEO4J_TLS
        /* Wrap the raw socket in a TLS session before a single Bolt byte
         * (magic preamble, HELLO/LOGON credentials, query text/results, ...)
         * goes over the wire — everything downstream of this point routes
         * through net_write/net_byte, which check c->ssl. */
        SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
        if (!ctx) { sock_close(fd); free(c); curry_error("neo4j-connect-tls: SSL_CTX_new failed"); }
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
        if (ca_cert) {
            if (SSL_CTX_load_verify_locations(ctx, ca_cert, NULL) != 1) {
                SSL_CTX_free(ctx); sock_close(fd); free(c);
                curry_error("neo4j-connect-tls: cannot load CA cert: %s", ca_cert);
            }
        } else {
            SSL_CTX_set_default_verify_paths(ctx);
        }
        SSL *ssl = SSL_new(ctx);
        if (!ssl) { SSL_CTX_free(ctx); sock_close(fd); free(c); curry_error("neo4j-connect-tls: SSL_new failed"); }
        SSL_set_fd(ssl, (int)fd);
        SSL_set_tlsext_host_name(ssl, host);  /* SNI */
        /* SSL_VERIFY_PEER above only checks the certificate chain is
         * trusted, not that it was issued for this host — without this,
         * any cert the attacker holds for any domain (or a compromised CA)
         * would pass, defeating the point of verifying at all. */
        if (SSL_set1_host(ssl, host) != 1) {
            SSL_free(ssl); SSL_CTX_free(ctx); sock_close(fd); free(c);
            curry_error("neo4j-connect-tls: SSL_set1_host failed");
        }
        if (SSL_connect(ssl) != 1) {
            char errbuf[256];
            ERR_error_string_n(ERR_get_error(), errbuf, sizeof errbuf);
            SSL_free(ssl); SSL_CTX_free(ctx); sock_close(fd); free(c);
            curry_error("neo4j-connect-tls: TLS handshake failed: %s", errbuf);
        }
        c->ssl_ctx = ctx;
        c->ssl = ssl;
#else
        free(c); sock_close(fd);
        curry_error("neo4j-connect-tls: this build of curry was compiled without OpenSSL support");
#endif
    }

    NeoConn *unfinished = c;   /* an error from here on closes it */
    WindFrame *volatile wf = wind_push_cleanup(connect_cleanup, &unfinished);

    /* Bolt handshake: magic + 4 version proposals */
    static const uint8_t handshake[20] = {
        0x60, 0x60, 0xB0, 0x17,   /* magic preamble */
        0x00, 0x00, 0x04, 0x05,   /* Bolt 5.4 */
        0x00, 0x04, 0x04, 0x04,   /* Bolt 4.0-4.4 (range proposal) */
        0x00, 0x00, 0x00, 0x05,   /* Bolt 5.0 */
        0x00, 0x00, 0x00, 0x00,   /* no version */
    };
    net_write(c, handshake, 20);

    /* Read agreed version: [reserved][range][minor][major] */
    uint8_t ver[4];
    for (int i = 0; i < 4; i++) ver[i] = net_byte(c);
    int major = ver[3], minor = ver[2];
    if (major == 0) curry_error("neo4j-connect: no compatible Bolt version");
    c->bolt_major = major;
    c->bolt_minor = minor;

    /* HELLO */
    PSBuf msg = {0};
    build_hello(&msg, user, password, major, minor);
    bolt_send(c, &msg);
    bolt_expect_success(c);

    /* LOGON for Bolt 5.1+ */
    bool needs_logon = (major > 5) || (major == 5 && minor >= 1);
    if (needs_logon) {
        PSBuf lmsg = {0};
        build_logon(&lmsg, user, password);
        bolt_send(c, &lmsg);
        bolt_expect_success(c);
    }

    c->busy = false;
    unfinished = NULL;
    wind_pop_cleanup(wf);
    return c;
}

/* ---- Query execution ---------------------------------------------------*/

/*
 * Execute a Cypher query and return a list of row alists.
 * Field names come from the SUCCESS response after RUN.
 * Each RECORD becomes an alist ((fieldname . value) ...).
 */
static curry_val neo4j_exec(NeoConn *c, const char *cypher, curry_val params_alist, curry_val handle) {
    /* Count params */
    curry_val params = ps_snapshot(params_alist);   /* #892: the header's count */
    int nparams = (int)curry_vector_length(params);

    /* Build RUN message: struct(3) tag=0x10 {cypher, params_map, metadata_map} */
    PSBuf run_buf = {0};
    PSBuf *run = &run_buf;
    ps_struct_hdr(run, 0x10, 3);
    ps_cstr(run, cypher);
    /* params */
    ps_map_hdr(run, (size_t)nparams);
    for (int i = 0; i < nparams; i++) {
        curry_val kv = curry_vector_ref(params, (uint32_t)i);
        if (!curry_is_pair(kv)) curry_error("neo4j-run: params must be an alist of (name . value) pairs");
        curry_val k = curry_car(kv), v = curry_cdr(kv);
        if (curry_is_symbol(k))      ps_cstr(run, curry_symbol(k));
        else if (curry_is_string(k)) ps_scm_str(run, k);
        else curry_error("neo4j-run: param key must be symbol or string");
        ps_from_scheme(run, v);
    }
    /* metadata (empty) */
    ps_map_hdr(run, 0);
    WindFrame *volatile wf = request_begin(c);
    if (is_tx(handle)) tx_check(c, handle, "neo4j-run");
    bolt_send(c, run);

    /* Read SUCCESS from RUN to get field names */
    BoltMsg run_resp = bolt_recv_msg(c);
    if (run_resp.type == BOLT_FAILURE) {
        const char *msg = "query error";
        curry_val mv = alist_get(run_resp.payload, "message");
        if (curry_is_string(mv)) msg = curry_string(mv);
        curry_error("neo4j-run: %s", msg);
    }
    if (run_resp.type != BOLT_SUCCESS) curry_error("neo4j-run: the server ignored the request");

    /* fields = list of strings */
    curry_val fields = alist_get(run_resp.payload, "fields");

    /* Build PULL {n: -1} */
    PSBuf pull = {0};
    ps_struct_hdr(&pull, 0x3F, 1);
    ps_map_hdr(&pull, 1);
    ps_cstr(&pull, "n"); ps_int(&pull, -1);
    bolt_send(c, &pull);

    /* Collect RECORD messages until SUCCESS or FAILURE */
    curry_val rows = curry_nil();
    for (;;) {
        BoltMsg m = bolt_recv_msg(c);
        if (m.type == BOLT_SUCCESS) break;
        if (m.type == BOLT_FAILURE) {
            const char *msg2 = "pull error";
            curry_val mv2 = alist_get(m.payload, "message");
            if (curry_is_string(mv2)) msg2 = curry_string(mv2);
            curry_error("neo4j-run: %s", msg2);
        }
        if (m.type != BOLT_RECORD) curry_error("neo4j-run: the server ignored the request");

        /* m.payload is the list of field values */
        curry_val vals = m.payload;
        curry_val row = curry_nil();
        curry_val fnames = fields;
        while (curry_is_pair(vals) && curry_is_pair(fnames)) {
            curry_val fname = curry_car(fnames);
            curry_val fval  = curry_car(vals);
            curry_val key = curry_is_string(fname) ? curry_make_symbol(curry_string(fname)) : fname;
            row = curry_make_pair(curry_make_pair(key, fval), row);
            vals = curry_cdr(vals); fnames = curry_cdr(fnames);
        }
        /* Reverse row to preserve column order */
        curry_val rrow = curry_nil();
        while (curry_is_pair(row)) { rrow = curry_make_pair(curry_car(row), rrow); row = curry_cdr(row); }
        rows = curry_make_pair(rrow, rows);
    }

    request_end(c, wf);

    /* Reverse rows (we built them in reverse) */
    curry_val result = curry_nil();
    while (curry_is_pair(rows)) { result = curry_make_pair(curry_car(rows), result); rows = curry_cdr(rows); }
    return result;
}

/* ---- Scheme-facing functions -------------------------------------------*/

static curry_val fn_connect(int ac, curry_val *av, void *ud) {
    (void)ud;
    const char *host     = checked_string(av[0], 1, "neo4j-connect");
    int         port     = (int)checked_fixnum(av[1], 2, "neo4j-connect");
    const char *user     = (ac >= 4 && curry_is_string(av[2])) ? checked_string(av[2], 3, "neo4j-connect") : "neo4j";
    const char *password = (ac >= 4 && curry_is_string(av[3])) ? checked_string(av[3], 4, "neo4j-connect") : "";
    NeoConn *c = bolt_connect(host, port, user, password, false, NULL);
    return curry_handle_make("neo4j-conn", c);
}

#ifdef HAVE_NEO4J_TLS
static curry_val fn_connect_tls(int ac, curry_val *av, void *ud) {
    (void)ud;
    const char *host     = checked_string(av[0], 1, "neo4j-connect-tls");
    int         port     = (int)checked_fixnum(av[1], 2, "neo4j-connect-tls");
    const char *user     = (ac >= 4 && curry_is_string(av[2])) ? checked_string(av[2], 3, "neo4j-connect-tls") : "neo4j";
    const char *password = (ac >= 4 && curry_is_string(av[3])) ? checked_string(av[3], 4, "neo4j-connect-tls") : "";
    const char *ca_cert  = (ac >= 5 && curry_is_string(av[4])) ? checked_string(av[4], 5, "neo4j-connect-tls") : NULL;
    NeoConn *c = bolt_connect(host, port, user, password, true, ca_cert);
    return curry_handle_make("neo4j-conn", c);
}
#endif

static curry_val fn_disconnect(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    NeoConn *c = (NeoConn *)curry_handle_release(av[0], "neo4j-conn", "neo4j-disconnect");   /* a transaction handle no longer ends the connection */
    if (c->requests > 0) { c->closed = true; return curry_void(); }   /* request_cleanup closes it */
    /* GOODBYE, which has no reply. The server may have gone away: that is no error here,
     * and the socket must be closed all the same. */
    static const uint8_t bye[] = { 0, 2, 0xB0, 0x02, 0, 0 };
    if (!c->broken) {
#ifdef HAVE_NEO4J_TLS
        if (c->ssl) (void)SSL_write(c->ssl, bye, sizeof bye);
        else
#endif
        { ssize_t n = sock_write(c->fd, (const char *)bye, sizeof bye); (void)n; }
    }
    conn_close(c);
    return curry_void();
}

static curry_val fn_run(int ac, curry_val *av, void *ud) {
    (void)ud;
    NeoConn *c       = conn_unbox(av[0], "neo4j-run");
    const char *cyph = checked_string(av[1], 2, "neo4j-run");
    curry_val params = (ac >= 3) ? av[2] : curry_nil();
    return neo4j_exec(c, cyph, params, av[0]);
}

static curry_val fn_begin_tx(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    NeoConn *c = conn_unbox(av[0], "neo4j-begin-tx");
    PSBuf begin = {0};
    ps_struct_hdr(&begin, 0x11, 1);
    ps_map_hdr(&begin, 0);  /* empty metadata */
    WindFrame *volatile wf = request_begin(c);
    if (c->tx == TX_OPEN) curry_error("neo4j-begin-tx: a transaction is already open");
    bolt_send(c, &begin);
    bolt_expect_success(c);
    c->tx = TX_OPEN;
    /* One count for all connections: a new one can have the address of a closed one. */
    static atomic_long serials;
    c->tx_serial = (intptr_t)atomic_fetch_add(&serials, 1) + 1;
    curry_val tx = tx_box(c);
    request_end(c, wf);
    return tx;
}

static curry_val fn_commit(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    NeoConn *c = conn_unbox(av[0], "neo4j-commit");
    PSBuf msg = {0}; ps_struct_hdr(&msg, 0x12, 0);
    WindFrame *volatile wf = request_begin(c);
    tx_check(c, av[0], "neo4j-commit");
    bolt_send(c, &msg);
    bolt_expect_success(c);
    c->tx = TX_NONE;
    request_end(c, wf);
    return curry_void();
}

static curry_val fn_rollback(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    NeoConn *c = conn_unbox(av[0], "neo4j-rollback");
    PSBuf msg = {0}; ps_struct_hdr(&msg, 0x13, 0);
    WindFrame *volatile wf = request_begin(c);
    if (c->tx == TX_LOST && !(is_tx(av[0]) && curry_fixnum(curry_cdr(av[0])) != c->tx_serial)) {
        c->tx = TX_NONE;   /* already undone */
        request_end(c, wf);
        return curry_void();
    }
    tx_check(c, av[0], "neo4j-rollback");
    bolt_send(c, &msg);
    bolt_expect_success(c);
    c->tx = TX_NONE;
    request_end(c, wf);
    return curry_void();
}

/* ---- Module entry point ------------------------------------------------*/

void curry_module_init(CurryVM *vm) {
    curry_define_fn(vm, "neo4j-connect",    fn_connect,    2, 4, NULL);
#ifdef HAVE_NEO4J_TLS
    curry_define_fn(vm, "neo4j-connect-tls", fn_connect_tls, 2, 5, NULL);
#endif
    curry_define_fn(vm, "neo4j-disconnect", fn_disconnect, 1, 1, NULL);
    curry_define_fn(vm, "neo4j-run",        fn_run,        2, 3, NULL);
    curry_define_fn(vm, "neo4j-begin-tx",   fn_begin_tx,   1, 1, NULL);
    curry_define_fn(vm, "neo4j-commit",     fn_commit,     1, 1, NULL);
    curry_define_fn(vm, "neo4j-rollback",   fn_rollback,   1, 1, NULL);
}
