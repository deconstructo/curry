/*
 * curry_redis — Redis client module for Curry Scheme.
 *
 * Implements the RESP2 wire protocol directly; no hiredis dependency.
 * When built with OpenSSL present, HAVE_REDIS_TLS is defined and TLS
 * connections are available via redis-connect-tls.
 *
 * Scheme API:
 *   ; Plain TCP connection
 *   (redis-connect host port)                  -> client
 *   (redis-connect host port password)         -> client  (AUTH)
 *
 *   ; TLS connection (requires OpenSSL at build time)
 *   (redis-connect-tls host port)              -> client
 *   (redis-connect-tls host port password)     -> client  (AUTH over TLS)
 *   (redis-connect-tls host port password ca)  -> client  (custom CA cert file)
 *
 *   (redis-close!  client)                     -> void
 *   (redis-ping    client)                     -> #t
 *   (redis-select  client db-index)            -> void
 *   (redis-command client cmd arg ...)         -> value   (raw)
 *
 *   ; Strings
 *   (redis-set!    client key value)           -> void
 *   (redis-set!    client key value ttl-secs)  -> void    (SET EX)
 *   (redis-get     client key)                 -> string | #f
 *   (redis-del!    client key ...)             -> integer (deleted count)
 *   (redis-exists? client key)                 -> bool
 *   (redis-incr!   client key)                 -> integer
 *   (redis-incrby! client key delta)           -> integer
 *   (redis-expire! client key seconds)         -> bool
 *   (redis-ttl     client key)                 -> integer (-1=none, -2=missing)
 *   (redis-keys    client pattern)             -> list of strings
 *
 *   ; Hashes
 *   (redis-hset!   client key field value ...) -> integer
 *   (redis-hget    client key field)           -> string | #f
 *   (redis-hgetall client key)                 -> alist ((field . value) ...)
 *   (redis-hdel!   client key field ...)       -> integer
 *   (redis-hkeys   client key)                 -> list
 *   (redis-hvals   client key)                 -> list
 *   (redis-hexists? client key field)          -> bool
 *
 *   ; Lists
 *   (redis-lpush!  client key value ...)       -> integer (new length)
 *   (redis-rpush!  client key value ...)       -> integer
 *   (redis-lpop    client key)                 -> string | #f
 *   (redis-rpop    client key)                 -> string | #f
 *   (redis-llen    client key)                 -> integer
 *   (redis-lrange  client key start stop)      -> list
 *
 *   ; Sets
 *   (redis-sadd!     client key member ...)    -> integer
 *   (redis-srem!     client key member ...)    -> integer
 *   (redis-smembers  client key)               -> list
 *   (redis-sismember client key member)        -> bool
 *   (redis-scard     client key)               -> integer
 *
 *   ; Sorted sets
 *   (redis-zadd!  client key score member)     -> integer
 *   (redis-zrange client key start stop)       -> list of strings
 *   (redis-zrange-withscores client key start stop) -> alist ((member . score) ...)
 *   (redis-zscore client key member)           -> flonum | #f
 *   (redis-zcard  client key)                  -> integer
 *   (redis-zrank  client key member)           -> integer | #f
 *
 *   ; Pub/Sub (simple fire-and-forget publish)
 *   (redis-publish client channel message)     -> integer (subscribers)
 *
 *   ; Server
 *   (redis-flushdb  client)                    -> void
 *   (redis-dbsize   client)                    -> integer
 *   (redis-info     client)                    -> string
 */

#include <curry.h>
#include <curry_checked_args.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <limits.h>

#ifdef HAVE_REDIS_TLS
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
#  define sock_write(fd, buf, n) send((fd), (buf), (int)(n), 0)
#  define sock_read(fd, buf, n)  recv((fd), (buf), (int)(n), 0)
#else
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <netdb.h>
#  include <unistd.h>
typedef int sock_t;
#  define SOCK_INVALID  (-1)
#  define sock_close    close
#  define sock_write    write
#  define sock_read     read
#endif

/* ---- Connection handle ---- */

#define RBUF_SIZE 65536

typedef struct {
    sock_t  fd;
#ifdef HAVE_REDIS_TLS
    SSL_CTX *ssl_ctx;  /* NULL for plain TCP connections */
    SSL     *ssl;
#endif
    char    rbuf[RBUF_SIZE];
    size_t  rlen;   /* bytes in rbuf */
    size_t  rpos;   /* read cursor */
    char    line[RBUF_SIZE]; /* per-connection line buffer for rbuf_readline */
} RedisConn;

/* The core makes and checks the handle (curry_handle_*): Scheme code can build a pair
 * that looks like one, so the pointer is accepted only if redis-connect made it and
 * redis-close! has not released it (#165, #828). */
static curry_val conn_to_val(RedisConn *c) { return curry_handle_make("redis-conn", c); }

static RedisConn *val_to_conn(curry_val v) {
    return (RedisConn *)curry_handle_get(v, "redis-conn", "redis");
}

/* ---- RESP writer ---- */

static void write_all(RedisConn *c, const char *buf, size_t len) {
    while (len > 0) {
        ssize_t n;
#ifdef HAVE_REDIS_TLS
        if (c->ssl)
            n = (ssize_t)SSL_write(c->ssl, buf, len > INT_MAX ? INT_MAX : (int)len);
        else
#endif
            n = (ssize_t)sock_write(c->fd, buf, len);
        if (n <= 0) curry_error("redis: write failed: %s", strerror(errno));
        buf += n; len -= (size_t)n;
    }
}

/* A command is put together in memory, and resp_call sends it when it is complete. An
 * argument that is refused halfway therefore leaves nothing on the connection: the start of
 * the command used to be there already, and the server took the next command for the rest of
 * it (#930). The buffer is a bytevector, held by the C stack: nothing has to be released
 * after an error, and actors that wrongly share a connection do not share the buffer. */
typedef struct {
    RedisConn *c;
    curry_val  buf;
    uint32_t   len, cap;
} Cmd;

static void put(Cmd *m, const char *s, size_t len) {
    if (len > m->cap - m->len) {
        if (len > UINT32_MAX - m->len) curry_error("redis: the command is larger than 4 GB");
        uint32_t need = m->len + (uint32_t)len;
        uint32_t cap  = need > UINT32_MAX / 2 ? UINT32_MAX : need + need / 2;
        curry_val buf = curry_make_bytevector(cap, 0);
        memcpy((char *)curry_bytevector_data(buf), curry_bytevector_data(m->buf), m->len);
        m->buf = buf; m->cap = cap;
    }
    if (len) memcpy((char *)curry_bytevector_data(m->buf) + m->len, s, len);
    m->len += (uint32_t)len;
}

static void resp_start(Cmd *m, RedisConn *c, int argc) {
    char hdr[32];
    int n = snprintf(hdr, sizeof(hdr), "*%d\r\n", argc);
    m->c = c; m->len = 0; m->cap = 256;
    m->buf = curry_make_bytevector(m->cap, 0);
    put(m, hdr, (size_t)n);
}

static void resp_arg(Cmd *m, const char *s, size_t len) {
    char hdr[32];
    int n = snprintf(hdr, sizeof(hdr), "$%zu\r\n", len);
    put(m, hdr, (size_t)n);
    put(m, s, len);
    put(m, "\r\n", 2);
}

static void resp_arg_cstr(Cmd *m, const char *s) {
    resp_arg(m, s, strlen(s));
}

/* Length-aware: use for any curry_val that came from Scheme (a key,
 * value, channel name, etc.), never resp_arg_cstr (strlen-based). Curry
 * strings are length-prefixed, not NUL-terminated at the language level —
 * (string #\a (integer->char 0) #\b) is a real 3-byte string — and
 * resp_arg_cstr silently truncated at the first embedded NUL with no
 * error, corrupting data instead of failing loudly. resp_arg_cstr is
 * still correct (and fine) for our OWN literal ASCII command names like
 * "SET"/"GET", which can never contain one. */
static void resp_arg_val(Cmd *m, curry_val v) {
    uint32_t n;
    const char *s = curry_string_view(v, &n);   /* one consistent pair (#754) */
    resp_arg(m, s, n);
}

static void resp_arg_int(Cmd *m, long long n) {
    char buf[32];
    int len = snprintf(buf, sizeof(buf), "%lld", n);
    resp_arg(m, buf, (size_t)len);
}

/* ---- RESP reader ---- */

static int rbuf_getc(RedisConn *c) {
    if (c->rpos >= c->rlen) {
        ssize_t n;
#ifdef HAVE_REDIS_TLS
        if (c->ssl)
            n = (ssize_t)SSL_read(c->ssl, c->rbuf, RBUF_SIZE);
        else
#endif
            n = (ssize_t)sock_read(c->fd, c->rbuf, RBUF_SIZE);
        if (n <= 0) curry_error("redis: connection closed or read error");
        c->rlen = (size_t)n;
        c->rpos = 0;
    }
    return (unsigned char)c->rbuf[c->rpos++];
}

/* Read until \r\n, return content (without CRLF) in a per-connection buffer */
static const char *rbuf_readline(RedisConn *c) {
    size_t pos = 0;
    for (;;) {
        int ch = rbuf_getc(c);
        if (ch == '\r') {
            rbuf_getc(c);  /* consume \n */
            c->line[pos] = '\0';
            return c->line;
        }
        if (pos < sizeof(c->line) - 1) c->line[pos++] = (char)ch;
    }
}

/* Forward declaration */
static curry_val resp_read(RedisConn *c);

static curry_val resp_read(RedisConn *c) {
    int type = rbuf_getc(c);
    const char *line;

    switch (type) {
    case '+':  /* simple string */
        line = rbuf_readline(c);
        return curry_make_string(line);

    case '-':  /* error */
        line = rbuf_readline(c);
        curry_error("redis: %s", line);

    case ':':  /* integer */
        line = rbuf_readline(c);
        return curry_make_int64(atoll(line));

    case '$': {  /* bulk string */
        line = rbuf_readline(c);
        long long len = atoll(line);
        if (len < 0) return curry_make_bool(false);   /* nil bulk string */
        if (len > UINT32_MAX) curry_error("redis: bulk string too large (%lld bytes)", len);
        char *buf = malloc((size_t)len + 1);
        if (!buf) curry_error("redis: out of memory");
        size_t got = 0;
        while (got < (size_t)len) {
            int ch = rbuf_getc(c);
            buf[got++] = (char)ch;
        }
        buf[len] = '\0';
        rbuf_getc(c);  /* \r */
        rbuf_getc(c);  /* \n */
        /* curry_make_string_n, not curry_make_string: `buf` is read using
         * RESP's own length prefix and may contain embedded NUL bytes —
         * curry_make_string (strlen-based) would silently truncate at the
         * first one instead of returning the full value actually stored. */
        curry_val result = curry_make_string_n(buf, (uint32_t)len);
        free(buf);
        return result;
    }

    case '*': {  /* array */
        line = rbuf_readline(c);
        long long count = atoll(line);
        if (count < 0) return curry_make_bool(false);   /* nil array */
        /* Build list in reverse, then reverse */
        curry_val lst = curry_nil();
        for (long long i = 0; i < count; i++) {
            curry_val elem = resp_read(c);
            lst = curry_make_pair(elem, lst);
        }
        /* Reverse */
        curry_val rev = curry_nil();
        while (curry_is_pair(lst)) {
            rev = curry_make_pair(curry_car(lst), rev);
            lst = curry_cdr(lst);
        }
        return rev;
    }

    default:
        curry_error("redis: unexpected RESP type byte 0x%02x", type);
    }
}

/* Send the command and return the parsed reply. */
static curry_val resp_call(Cmd *m) {
    write_all(m->c, (const char *)curry_bytevector_data(m->buf), m->len);
    return resp_read(m->c);
}

/* ---- Generic command sender ---- */

/* Send a command of C strings and return the parsed reply. */
static curry_val redis_call(RedisConn *c, int argc, ...) {
    va_list ap;
    Cmd m;
    va_start(ap, argc);
    resp_start(&m, c, argc);
    for (int i = 0; i < argc; i++) {
        const char *arg = va_arg(ap, const char *);
        resp_arg_cstr(&m, arg);
    }
    va_end(ap);
    return resp_call(&m);
}

/* ---- Connection ---- */

static curry_val fn_connect(int ac, curry_val *av, void *ud) {
    (void)ud;
    const char *host = checked_string(av[0], 1, "redis-connect");
    int port = (int)checked_fixnum(av[1], 2, "redis-connect");
    bool has_password = ac >= 3 && curry_is_string(av[2]);

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);

    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family   = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port_str, &hints, &res) != 0)
        curry_error("redis-connect: cannot resolve %s", host);

    sock_t fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd == SOCK_INVALID) { freeaddrinfo(res); curry_error("redis-connect: socket()"); }
    if (connect(fd, res->ai_addr, (socklen_t)res->ai_addrlen) != 0) {
        sock_close(fd); freeaddrinfo(res);
        curry_error("redis-connect: connect to %s:%d failed: %s", host, port, strerror(errno));
    }
    freeaddrinfo(res);

    RedisConn *c = calloc(1, sizeof(RedisConn));
    Cmd m;
    if (!c) { sock_close(fd); curry_error("redis-connect: out of memory"); }
    c->fd = fd;

    if (has_password) {
        resp_start(&m, c, 2);
        resp_arg_cstr(&m, "AUTH");
        resp_arg_val(&m, av[2]);
        curry_val r = resp_call(&m);
        (void)r;
    }

    return conn_to_val(c);
}

static curry_val fn_close(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = (RedisConn *)curry_handle_release(av[0], "redis-conn", "redis-close!");
    /* Best-effort QUIT, via raw send()/SSL_write() rather than
     * resp_start/resp_arg_cstr/resp_read (write_all() calls curry_error —
     * a longjmp — on any write/read failure). If the connection is
     * already broken when redis-close! is called, that longjmp would skip
     * every line below it, leaking the fd and the ~128KB of buffers
     * embedded in this RedisConn. Closing an already-dead connection is
     * an ordinary, expected outcome here, not an error worth raising —
     * so a failed goodbye is silently ignored and cleanup always runs. */
    static const char quit_cmd[] = "*1\r\n$4\r\nQUIT\r\n";
    size_t sent = 0;
    while (sent < sizeof(quit_cmd) - 1) {
        ssize_t n;
#ifdef HAVE_REDIS_TLS
        if (c->ssl)
            n = (ssize_t)SSL_write(c->ssl, quit_cmd + sent, (int)(sizeof(quit_cmd) - 1 - sent));
        else
#endif
            n = (ssize_t)sock_write(c->fd, quit_cmd + sent, sizeof(quit_cmd) - 1 - sent);
        if (n <= 0) break;
        sent += (size_t)n;
    }
#ifdef HAVE_REDIS_TLS
    if (c->ssl) {
        SSL_shutdown(c->ssl);
        SSL_free(c->ssl);
        SSL_CTX_free(c->ssl_ctx);
    }
#endif
    sock_close(c->fd);
    free(c);
    return curry_void();
}

static curry_val fn_ping(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    curry_val r = redis_call(c, 1, "PING");
    (void)r;
    return curry_make_bool(true);
}

static curry_val fn_select(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    long long db = (long long)checked_fixnum(av[1], 2, "redis-select");
    resp_start(&m, c, 2);
    resp_arg_cstr(&m, "SELECT");
    resp_arg_int(&m, db);
    resp_call(&m);
    return curry_void();
}

/* Raw command: (redis-command client "GET" "key") */
static curry_val fn_command(int ac, curry_val *av, void *ud) {
    (void)ud;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    int n = ac - 1;   /* arguments after client */
    resp_start(&m, c, n);
    for (int i = 1; i < ac; i++)
        resp_arg_val(&m, av[i]);
    return resp_call(&m);
}

/* ---- String commands ---- */

static curry_val fn_set(int ac, curry_val *av, void *ud) {
    (void)ud;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    if (ac >= 4) {
        /* SET key value EX ttl */
        long long ttl = (long long)checked_int64(av[3], 4, "redis-set!");
        resp_start(&m, c, 5);
        resp_arg_cstr(&m, "SET");
        resp_arg_val(&m, av[1]);
        resp_arg_val(&m, av[2]);
        resp_arg_cstr(&m, "EX");
        resp_arg_int(&m, ttl);
    } else {
        resp_start(&m, c, 3);
        resp_arg_cstr(&m, "SET");
        resp_arg_val(&m, av[1]);
        resp_arg_val(&m, av[2]);
    }
    resp_call(&m);
    return curry_void();
}

static curry_val fn_get(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 2);
    resp_arg_cstr(&m, "GET");
    resp_arg_val(&m, av[1]);
    return resp_call(&m);
}

static curry_val fn_del(int ac, curry_val *av, void *ud) {
    (void)ud;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    int n = ac - 1;
    resp_start(&m, c, n + 1);
    resp_arg_cstr(&m, "DEL");
    for (int i = 1; i < ac; i++) resp_arg_val(&m, av[i]);
    return resp_call(&m);
}

static curry_val fn_exists(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 2);
    resp_arg_cstr(&m, "EXISTS");
    resp_arg_val(&m, av[1]);
    curry_val r = resp_call(&m);
    return curry_make_bool(curry_fixnum(r) > 0);
}

static curry_val fn_incr(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 2);
    resp_arg_cstr(&m, "INCR");
    resp_arg_val(&m, av[1]);
    return resp_call(&m);
}

static curry_val fn_incrby(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 3);
    resp_arg_cstr(&m, "INCRBY");
    resp_arg_val(&m, av[1]);
    resp_arg_int(&m, (long long)checked_int64(av[2], 3, "redis-incrby!"));
    return resp_call(&m);
}

static curry_val fn_expire(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 3);
    resp_arg_cstr(&m, "EXPIRE");
    resp_arg_val(&m, av[1]);
    resp_arg_int(&m, (long long)checked_int64(av[2], 3, "redis-expire!"));
    curry_val r = resp_call(&m);
    return curry_make_bool(curry_fixnum(r) == 1);
}

static curry_val fn_ttl(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 2);
    resp_arg_cstr(&m, "TTL");
    resp_arg_val(&m, av[1]);
    return resp_call(&m);
}

static curry_val fn_keys(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 2);
    resp_arg_cstr(&m, "KEYS");
    resp_arg_val(&m, av[1]);
    return resp_call(&m);
}

/* ---- Hash commands ---- */

/* (redis-hset! client key field value ...) — must be even number of field/value pairs */
static curry_val fn_hset(int ac, curry_val *av, void *ud) {
    (void)ud;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    int n = ac - 2;   /* field/value args */
    resp_start(&m, c, 2 + n);
    resp_arg_cstr(&m, "HSET");
    resp_arg_val(&m, av[1]);
    for (int i = 2; i < ac; i++) resp_arg_val(&m, av[i]);
    return resp_call(&m);
}

static curry_val fn_hget(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 3);
    resp_arg_cstr(&m, "HGET");
    resp_arg_val(&m, av[1]);
    resp_arg_val(&m, av[2]);
    return resp_call(&m);
}

/* HGETALL returns flat (field val field val ...) list; convert to alist */
static curry_val fn_hgetall(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 2);
    resp_arg_cstr(&m, "HGETALL");
    resp_arg_val(&m, av[1]);
    curry_val flat = resp_call(&m);

    curry_val alist = curry_nil();
    while (curry_is_pair(flat) && curry_is_pair(curry_cdr(flat))) {
        curry_val field = curry_car(flat);
        curry_val value = curry_car(curry_cdr(flat));
        flat = curry_cdr(curry_cdr(flat));
        alist = curry_make_pair(curry_make_pair(field, value), alist);
    }
    /* Reverse to preserve order */
    curry_val rev = curry_nil();
    while (curry_is_pair(alist)) {
        rev = curry_make_pair(curry_car(alist), rev);
        alist = curry_cdr(alist);
    }
    return rev;
}

static curry_val fn_hdel(int ac, curry_val *av, void *ud) {
    (void)ud;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, ac);
    resp_arg_cstr(&m, "HDEL");
    for (int i = 1; i < ac; i++) resp_arg_val(&m, av[i]);
    return resp_call(&m);
}

static curry_val fn_hkeys(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 2);
    resp_arg_cstr(&m, "HKEYS");
    resp_arg_val(&m, av[1]);
    return resp_call(&m);
}

static curry_val fn_hvals(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 2);
    resp_arg_cstr(&m, "HVALS");
    resp_arg_val(&m, av[1]);
    return resp_call(&m);
}

static curry_val fn_hexists(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 3);
    resp_arg_cstr(&m, "HEXISTS");
    resp_arg_val(&m, av[1]);
    resp_arg_val(&m, av[2]);
    curry_val r = resp_call(&m);
    return curry_make_bool(curry_fixnum(r) == 1);
}

/* ---- List commands ---- */

static curry_val fn_lpush(int ac, curry_val *av, void *ud) {
    (void)ud;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, ac);
    resp_arg_cstr(&m, "LPUSH");
    for (int i = 1; i < ac; i++) resp_arg_val(&m, av[i]);
    return resp_call(&m);
}

static curry_val fn_rpush(int ac, curry_val *av, void *ud) {
    (void)ud;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, ac);
    resp_arg_cstr(&m, "RPUSH");
    for (int i = 1; i < ac; i++) resp_arg_val(&m, av[i]);
    return resp_call(&m);
}

static curry_val fn_lpop(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 2);
    resp_arg_cstr(&m, "LPOP");
    resp_arg_val(&m, av[1]);
    return resp_call(&m);
}

static curry_val fn_rpop(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 2);
    resp_arg_cstr(&m, "RPOP");
    resp_arg_val(&m, av[1]);
    return resp_call(&m);
}

static curry_val fn_llen(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 2);
    resp_arg_cstr(&m, "LLEN");
    resp_arg_val(&m, av[1]);
    return resp_call(&m);
}

static curry_val fn_lrange(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 4);
    resp_arg_cstr(&m, "LRANGE");
    resp_arg_val(&m, av[1]);
    resp_arg_int(&m, (long long)checked_int64(av[2], 3, "redis-lrange"));
    resp_arg_int(&m, (long long)checked_int64(av[3], 4, "redis-lrange"));
    return resp_call(&m);
}

/* ---- Set commands ---- */

static curry_val fn_sadd(int ac, curry_val *av, void *ud) {
    (void)ud;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, ac);
    resp_arg_cstr(&m, "SADD");
    for (int i = 1; i < ac; i++) resp_arg_val(&m, av[i]);
    return resp_call(&m);
}

static curry_val fn_srem(int ac, curry_val *av, void *ud) {
    (void)ud;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, ac);
    resp_arg_cstr(&m, "SREM");
    for (int i = 1; i < ac; i++) resp_arg_val(&m, av[i]);
    return resp_call(&m);
}

static curry_val fn_smembers(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 2);
    resp_arg_cstr(&m, "SMEMBERS");
    resp_arg_val(&m, av[1]);
    return resp_call(&m);
}

static curry_val fn_sismember(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 3);
    resp_arg_cstr(&m, "SISMEMBER");
    resp_arg_val(&m, av[1]);
    resp_arg_val(&m, av[2]);
    curry_val r = resp_call(&m);
    return curry_make_bool(curry_fixnum(r) == 1);
}

static curry_val fn_scard(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 2);
    resp_arg_cstr(&m, "SCARD");
    resp_arg_val(&m, av[1]);
    return resp_call(&m);
}

/* ---- Sorted set commands ---- */

static curry_val fn_zadd(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    double score = curry_is_fixnum(av[2]) ? (double)checked_fixnum(av[2], 3, "redis-zadd!") : checked_float(av[2], 3, "redis-zadd!");
    char score_str[64];
    snprintf(score_str, sizeof(score_str), "%.17g", score);
    resp_start(&m, c, 4);
    resp_arg_cstr(&m, "ZADD");
    resp_arg_val(&m, av[1]);
    resp_arg_cstr(&m, score_str);
    resp_arg_val(&m, av[3]);
    return resp_call(&m);
}

static curry_val fn_zrange(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 4);
    resp_arg_cstr(&m, "ZRANGE");
    resp_arg_val(&m, av[1]);
    resp_arg_int(&m, (long long)checked_int64(av[2], 3, "redis-zrange"));
    resp_arg_int(&m, (long long)checked_int64(av[3], 4, "redis-zrange"));
    return resp_call(&m);
}

/* Returns alist ((member . score) ...) */
static curry_val fn_zrange_withscores(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 5);
    resp_arg_cstr(&m, "ZRANGE");
    resp_arg_val(&m, av[1]);
    resp_arg_int(&m, (long long)checked_int64(av[2], 3, "redis-zrange-withscores"));
    resp_arg_int(&m, (long long)checked_int64(av[3], 4, "redis-zrange-withscores"));
    resp_arg_cstr(&m, "WITHSCORES");
    curry_val flat = resp_call(&m);

    curry_val alist = curry_nil();
    while (curry_is_pair(flat) && curry_is_pair(curry_cdr(flat))) {
        curry_val member = curry_car(flat);
        curry_val score_str = curry_car(curry_cdr(flat));
        flat = curry_cdr(curry_cdr(flat));
        double score = atof(curry_string(score_str));
        alist = curry_make_pair(curry_make_pair(member, curry_make_float(score)), alist);
    }
    curry_val rev = curry_nil();
    while (curry_is_pair(alist)) { rev = curry_make_pair(curry_car(alist), rev); alist = curry_cdr(alist); }
    return rev;
}

static curry_val fn_zscore(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 3);
    resp_arg_cstr(&m, "ZSCORE");
    resp_arg_val(&m, av[1]);
    resp_arg_val(&m, av[2]);
    curry_val r = resp_call(&m);
    if (!curry_is_string(r)) return curry_make_bool(false);
    return curry_make_float(atof(curry_string(r)));
}

static curry_val fn_zcard(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 2);
    resp_arg_cstr(&m, "ZCARD");
    resp_arg_val(&m, av[1]);
    return resp_call(&m);
}

static curry_val fn_zrank(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 3);
    resp_arg_cstr(&m, "ZRANK");
    resp_arg_val(&m, av[1]);
    resp_arg_val(&m, av[2]);
    return resp_call(&m);
}

/* ---- Pub/Sub — publish only ---- */

static curry_val fn_publish(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 3);
    resp_arg_cstr(&m, "PUBLISH");
    resp_arg_val(&m, av[1]);
    resp_arg_val(&m, av[2]);
    return resp_call(&m);
}

/* ---- Server commands ---- */

static curry_val fn_flushdb(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 1); resp_arg_cstr(&m, "FLUSHDB");
    resp_call(&m);
    return curry_void();
}

static curry_val fn_dbsize(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 1); resp_arg_cstr(&m, "DBSIZE");
    return resp_call(&m);
}

static curry_val fn_info(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    RedisConn *c = val_to_conn(av[0]);
    Cmd m;
    resp_start(&m, c, 1); resp_arg_cstr(&m, "INFO");
    return resp_call(&m);
}

/* ---- TLS connection ---- */

#ifdef HAVE_REDIS_TLS
static curry_val fn_connect_tls(int ac, curry_val *av, void *ud) {
    (void)ud;
    const char *host     = checked_string(av[0], 1, "redis-connect-tls");
    int         port     = (int)checked_fixnum(av[1], 2, "redis-connect-tls");
    bool        has_password = ac >= 3 && curry_is_string(av[2]);
    const char *ca_cert  = (ac >= 4 && curry_is_string(av[3])) ? checked_string(av[3], 4, "redis-connect-tls") : NULL;

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);
    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family   = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port_str, &hints, &res) != 0)
        curry_error("redis-connect-tls: cannot resolve %s", host);
    sock_t fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd == SOCK_INVALID) { freeaddrinfo(res); curry_error("redis-connect-tls: socket()"); }
    if (connect(fd, res->ai_addr, (socklen_t)res->ai_addrlen) != 0) {
        sock_close(fd); freeaddrinfo(res);
        curry_error("redis-connect-tls: connect to %s:%d failed: %s", host, port, strerror(errno));
    }
    freeaddrinfo(res);

    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) { sock_close(fd); curry_error("redis-connect-tls: SSL_CTX_new failed"); }

    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
    if (ca_cert) {
        if (SSL_CTX_load_verify_locations(ctx, ca_cert, NULL) != 1) {
            SSL_CTX_free(ctx); sock_close(fd);
            curry_error("redis-connect-tls: cannot load CA cert: %s", ca_cert);
        }
    } else {
        SSL_CTX_set_default_verify_paths(ctx);
    }

    SSL *ssl = SSL_new(ctx);
    if (!ssl) { SSL_CTX_free(ctx); sock_close(fd); curry_error("redis-connect-tls: SSL_new failed"); }
    SSL_set_fd(ssl, (int)fd);
    SSL_set_tlsext_host_name(ssl, host);  /* SNI */
    /* SSL_VERIFY_PEER above only checks the certificate chain is trusted,
     * not that it was issued for this host — without this, any cert the
     * attacker holds for any domain (or a compromised CA) would pass,
     * defeating the point of verifying at all. */
    if (SSL_set1_host(ssl, host) != 1) {
        SSL_free(ssl); SSL_CTX_free(ctx); sock_close(fd);
        curry_error("redis-connect-tls: SSL_set1_host failed");
    }

    if (SSL_connect(ssl) != 1) {
        char errbuf[256];
        ERR_error_string_n(ERR_get_error(), errbuf, sizeof(errbuf));
        SSL_free(ssl); SSL_CTX_free(ctx); sock_close(fd);
        curry_error("redis-connect-tls: TLS handshake failed: %s", errbuf);
    }

    RedisConn *c = calloc(1, sizeof(RedisConn));
    Cmd m;
    if (!c) { SSL_free(ssl); SSL_CTX_free(ctx); sock_close(fd); curry_error("redis-connect-tls: out of memory"); }
    c->fd      = fd;
    c->ssl_ctx = ctx;
    c->ssl     = ssl;

    if (has_password) {
        resp_start(&m, c, 2);
        resp_arg_cstr(&m, "AUTH");
        resp_arg_val(&m, av[2]);
        curry_val r = resp_call(&m);
        (void)r;
    }

    return conn_to_val(c);
}
#endif  /* HAVE_REDIS_TLS */

/* ---- Module entry point ---- */

void curry_module_init(CurryVM *vm) {
    /* Connection */
    curry_define_fn(vm, "redis-connect",  fn_connect,  2, 3, NULL);
#ifdef HAVE_REDIS_TLS
    curry_define_fn(vm, "redis-connect-tls", fn_connect_tls, 2, 4, NULL);
#endif
    curry_define_fn(vm, "redis-close!",   fn_close,    1, 1, NULL);
    curry_define_fn(vm, "redis-ping",     fn_ping,     1, 1, NULL);
    curry_define_fn(vm, "redis-select",   fn_select,   2, 2, NULL);
    curry_define_fn(vm, "redis-command",  fn_command,  2, -1, NULL);

    /* Strings */
    curry_define_fn(vm, "redis-set!",     fn_set,      3, 4, NULL);
    curry_define_fn(vm, "redis-get",      fn_get,      2, 2, NULL);
    curry_define_fn(vm, "redis-del!",     fn_del,      2, -1, NULL);
    curry_define_fn(vm, "redis-exists?",  fn_exists,   2, 2, NULL);
    curry_define_fn(vm, "redis-incr!",    fn_incr,     2, 2, NULL);
    curry_define_fn(vm, "redis-incrby!",  fn_incrby,   3, 3, NULL);
    curry_define_fn(vm, "redis-expire!",  fn_expire,   3, 3, NULL);
    curry_define_fn(vm, "redis-ttl",      fn_ttl,      2, 2, NULL);
    curry_define_fn(vm, "redis-keys",     fn_keys,     2, 2, NULL);

    /* Hashes */
    curry_define_fn(vm, "redis-hset!",    fn_hset,     4, -1, NULL);
    curry_define_fn(vm, "redis-hget",     fn_hget,     3, 3, NULL);
    curry_define_fn(vm, "redis-hgetall",  fn_hgetall,  2, 2, NULL);
    curry_define_fn(vm, "redis-hdel!",    fn_hdel,     3, -1, NULL);
    curry_define_fn(vm, "redis-hkeys",    fn_hkeys,    2, 2, NULL);
    curry_define_fn(vm, "redis-hvals",    fn_hvals,    2, 2, NULL);
    curry_define_fn(vm, "redis-hexists?", fn_hexists,  3, 3, NULL);

    /* Lists */
    curry_define_fn(vm, "redis-lpush!",   fn_lpush,    3, -1, NULL);
    curry_define_fn(vm, "redis-rpush!",   fn_rpush,    3, -1, NULL);
    curry_define_fn(vm, "redis-lpop",     fn_lpop,     2, 2, NULL);
    curry_define_fn(vm, "redis-rpop",     fn_rpop,     2, 2, NULL);
    curry_define_fn(vm, "redis-llen",     fn_llen,     2, 2, NULL);
    curry_define_fn(vm, "redis-lrange",   fn_lrange,   4, 4, NULL);

    /* Sets */
    curry_define_fn(vm, "redis-sadd!",     fn_sadd,      3, -1, NULL);
    curry_define_fn(vm, "redis-srem!",     fn_srem,      3, -1, NULL);
    curry_define_fn(vm, "redis-smembers",  fn_smembers,  2, 2, NULL);
    curry_define_fn(vm, "redis-sismember", fn_sismember, 3, 3, NULL);
    curry_define_fn(vm, "redis-scard",     fn_scard,     2, 2, NULL);

    /* Sorted sets */
    curry_define_fn(vm, "redis-zadd!",             fn_zadd,             4, 4, NULL);
    curry_define_fn(vm, "redis-zrange",             fn_zrange,           4, 4, NULL);
    curry_define_fn(vm, "redis-zrange-withscores",  fn_zrange_withscores,4, 4, NULL);
    curry_define_fn(vm, "redis-zscore",             fn_zscore,           3, 3, NULL);
    curry_define_fn(vm, "redis-zcard",              fn_zcard,            2, 2, NULL);
    curry_define_fn(vm, "redis-zrank",              fn_zrank,            3, 3, NULL);

    /* Pub/Sub */
    curry_define_fn(vm, "redis-publish",  fn_publish,  3, 3, NULL);

    /* Server */
    curry_define_fn(vm, "redis-flushdb",  fn_flushdb,  1, 1, NULL);
    curry_define_fn(vm, "redis-dbsize",   fn_dbsize,   1, 1, NULL);
    curry_define_fn(vm, "redis-info",     fn_info,     1, 1, NULL);
}
