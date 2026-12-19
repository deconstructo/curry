/*
 * curry_graphql — GraphQL client module.
 *
 * GraphQL is JSON over HTTP POST. No special library needed beyond libcurl.
 * Requires: libcurl4-openssl-dev
 *
 * Scheme API:
 *   (graphql-client url [headers-alist])     -> client
 *     headers-alist: e.g. '(("Authorization" . "Bearer token"))
 *   (graphql-query client query [variables]) -> value  ; returns parsed JSON
 *   (graphql-mutate client mutation [variables]) -> value
 *   (graphql-subscribe client query proc)    -> void  ; proc called on each event (SSE)
 *
 * Results are Scheme values parsed from JSON:
 *   JSON object -> association list ((key . value) ...)
 *   JSON array  -> vector
 *   JSON string -> string
 *   JSON number -> fixnum or flonum
 *   JSON bool   -> #t / #f
 *   JSON null   -> '()
 *
 * Example:
 *   (define gql (graphql-client "https://api.example.com/graphql"
 *                               '(("Authorization" . "Bearer my-token"))))
 *   (define result (graphql-query gql
 *     "query { user(id: 1) { name email } }"
 *     '()))
 *   (display (cdr (assoc "user" result)))
 */

#include <curry.h>
#include <curry_checked_args.h>
#include <math.h>
#include <ctype.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <curl/curl.h>
#include <pthread.h>

/* Issue #156: curl_global_init is not safe to call concurrently from
 * multiple threads (libcurl's own documentation). This call site had no
 * guard at all -- called unconditionally on every graphql-client
 * construction -- so two actors both constructing their first client
 * concurrently raced on it directly. pthread_once guarantees the
 * wrapped call runs exactly once, thread-safely, regardless of how many
 * threads race to call it at the same time. Same pattern as
 * modules/http/http.c's identical fix. */
static pthread_once_t g_curl_init_once = PTHREAD_ONCE_INIT;
static void curl_init_once_fn(void) { curl_global_init(CURL_GLOBAL_ALL); }

/* ---- Response buffer ---- */

typedef struct { char *data; size_t len; size_t cap; } Buf;

static size_t buf_write(const void *ptr, size_t sz, size_t n, void *ud) {
    Buf *b = (Buf *)ud;
    size_t total = sz * n;
    if (b->len + total + 1 > b->cap) {
        b->cap = (b->len + total + 1) * 2;
        b->data = realloc(b->data, b->cap);
    }
    memcpy(b->data + b->len, ptr, total);
    b->len += total;
    b->data[b->len] = '\0';
    return total;
}

static Buf buf_new(void) { Buf b = {malloc(4096),0,4096}; b.data[0]='\0'; return b; }
static void buf_free(Buf *b) { free(b->data); b->data=NULL; }

/* ---- Client state ---- */

typedef struct {
    char *url;
    struct curl_slist *headers;  /* persistent header list */
} GQLClient;

static curry_val gql_to_val(GQLClient *c) {
    curry_val bv = curry_make_bytevector(sizeof(GQLClient *), 0);
    for (size_t i = 0; i < sizeof(GQLClient *); i++)
        curry_bytevector_set(bv, (uint32_t)i, ((uint8_t *)&c)[i]);
    return curry_make_pair(curry_make_symbol("graphql-client"), bv);
}

static GQLClient *val_to_gql(curry_val v) {
    /* Issue #165: this checked NOTHING at all -- not even a tag, let
     * alone that the cdr was really a pointer-holding bytevector.
     * Confirmed reproducible SIGSEGV via
     * (graphql-query (cons 'graphql-client 42) "{x}"). */
    if (!curry_is_pair(v) || !curry_is_symbol(curry_car(v)) ||
        strcmp(curry_symbol(curry_car(v)), "graphql-client") != 0)
        curry_error("graphql: not a graphql client handle");
    curry_val bv = curry_cdr(v);
    if (!curry_is_bytevector(bv) || curry_bytevector_length(bv) != sizeof(GQLClient *))
        curry_error("graphql: not a graphql client handle");
    GQLClient *c;
    for (size_t i = 0; i < sizeof(GQLClient *); i++)
        ((uint8_t *)&c)[i] = curry_bytevector_ref(bv, (uint32_t)i);
    return c;
}

/* ---- Minimal JSON serialiser for variables ---- */

static void json_escape(const char *s, Buf *out) {
    buf_write("\"", 1, 1, out);
    for (; *s; s++) {
        if (*s == '"')       buf_write("\\\"", 1, 2, out);
        else if (*s == '\\') buf_write("\\\\", 1, 2, out);
        else if (*s == '\n') buf_write("\\n",  1, 2, out);
        else if (*s == '\r') buf_write("\\r",  1, 2, out);
        else if (*s == '\t') buf_write("\\t",  1, 2, out);
        else                 buf_write(s, 1, 1, out);
    }
    buf_write("\"", 1, 1, out);
}

static void val_to_json(curry_val v, Buf *out);

/* Checks a variables value before any of it is written (#789). val_to_json
 * recursed with no depth limit, so a deeply nested value overflowed the
 * stack; looped for ever on a circular list; and called curry_car on whatever
 * ended an improper list. Checking first also means an error leaks no buffer.
 * The node count bounds a value that shares sublists: written out in full it
 * can be exponentially larger than it looks. */
#define GQL_MAX_NODES 10000000L
#define GQL_MAX_DEPTH 500
static void gql_check_value(curry_val v, int depth, long *budget) {
    if (--*budget < 0) curry_error("graphql: variables are too large or circular");
    if (depth > GQL_MAX_DEPTH) curry_error("graphql: variables are nested too deeply");
    if (!curry_is_pair(v)) return;
    curry_val head = curry_car(v);
    bool alist = curry_is_pair(head) && curry_is_string(curry_car(head));
    for (curry_val l = v; !curry_is_nil(l); l = curry_cdr(l)) {
        if (!curry_is_pair(l)) curry_error("graphql: variables must be a proper list");
        if (--*budget < 0) curry_error("graphql: variables are too large or circular");
        curry_val item = curry_car(l);
        if (alist) {
            if (!curry_is_pair(item) || !curry_is_string(curry_car(item)))
                curry_error("graphql: variables must be an alist of (string . value) pairs");
            gql_check_value(curry_cdr(item), depth + 1, budget);
        } else {
            gql_check_value(item, depth + 1, budget);
        }
    }
}

/* Issue #192: val_to_json's caller only verifies the FIRST element looks
 * like an (string . value) pair before routing here -- every later
 * element's shape went unchecked, so a vars argument like
 * (list (cons "a" 1) 42) wild-cast on the second element's
 * curry_car/curry_string, the same class #189 fixed for direct scalar
 * arguments. */
static void alist_to_json(curry_val v, Buf *out) {
    buf_write("{", 1, 1, out);
    bool first = true;
    while (!curry_is_nil(v)) {
        if (!curry_is_pair(v)) curry_error("graphql: variables must be a proper list");
        curry_val pair = curry_car(v);
        if (!curry_is_pair(pair) || !curry_is_string(curry_car(pair)))
            curry_error("graphql: variables must be an alist of (string . value) pairs");
        if (!first) buf_write(",", 1, 1, out);
        json_escape(curry_string(curry_car(pair)), out);
        buf_write(":", 1, 1, out);
        val_to_json(curry_cdr(pair), out);
        first = false;
        v = curry_cdr(v);
    }
    buf_write("}", 1, 1, out);
}

static void val_to_json(curry_val v, Buf *out) {
    if (curry_is_bool(v)) {
        buf_write(curry_bool(v) ? "true" : "false", 1, curry_bool(v) ? 4 : 5, out);
    } else if (curry_is_nil(v)) {
        buf_write("null", 1, 4, out);
    } else if (curry_is_fixnum(v)) {
        char tmp[32]; snprintf(tmp, sizeof(tmp), "%ld", (long)curry_fixnum(v));
        buf_write(tmp, 1, strlen(tmp), out);
    } else if (curry_is_float(v)) {
        double d = curry_float(v);
        char tmp[64];
        /* JSON has no spelling for inf or nan; write null instead. */
        if (isfinite(d)) snprintf(tmp, sizeof(tmp), "%.17g", d);
        else             snprintf(tmp, sizeof(tmp), "null");
        buf_write(tmp, 1, strlen(tmp), out);
    } else if (curry_is_string(v)) {
        json_escape(curry_string(v), out);
    } else if (curry_is_pair(v)) {
        /* Distinguish alist from list: if car is a pair with symbol car → object */
        curry_val head = curry_car(v);
        if (curry_is_pair(head) && curry_is_string(curry_car(head))) {
            alist_to_json(v, out);
        } else {
            buf_write("[", 1, 1, out);
            bool first = true;
            for (curry_val l = v; !curry_is_nil(l); l = curry_cdr(l)) {
                if (!first) buf_write(",", 1, 1, out);
                val_to_json(curry_car(l), out);
                first = false;
            }
            buf_write("]", 1, 1, out);
        }
    } else {
        buf_write("null", 1, 4, out);
    }
}

/* ---- Minimal JSON parser ---- */
/* Reads a server response. The response is NUL-terminated and comes from the
 * network, so every read checks for the NUL, nothing has a fixed size, and
 * input that is not JSON raises instead of being half read (#789). */

/* Per thread, and reset by gql_execute before each parse: a raise from deep
 * inside the parser leaves the count raised. */
static _Thread_local int g_gql_depth = 0;

static const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

static void gql_bad_json(const char *what) {
    curry_error("graphql: the response is not valid JSON (%s)", what);
}

static curry_val parse_json(const char **pp);

static curry_val parse_string(const char **pp) {
    const char *p = *pp;
    if (*p != '"') gql_bad_json("expected a string");
    p++;
    size_t cap = 64, n = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) curry_error("graphql: out of memory");
    for (;;) {
        char c = *p;
        if (!c) { free(buf); gql_bad_json("unterminated string"); }
        p++;
        if (c == '"') break;
        if (c == '\\') {
            c = *p;
            /* A backslash that ends the input has nothing to escape. */
            if (!c) { free(buf); gql_bad_json("unterminated string"); }
            p++;
            switch (c) {
                case 'n': c = '\n'; break; case 't': c = '\t'; break;
                case 'r': c = '\r'; break; case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                default: break;   /* \" \\ \/ stand for themselves */
            }
        }
        if (n + 2 > cap) {
            size_t ncap = cap * 2;
            char *nb = (char *)realloc(buf, ncap);
            if (!nb) { free(buf); curry_error("graphql: out of memory"); }
            buf = nb; cap = ncap;
        }
        buf[n++] = c;
    }
    buf[n] = '\0';
    *pp = p;
    curry_val r = curry_make_string(buf);
    free(buf);
    return r;
}

static curry_val parse_object(const char **pp) {
    (*pp)++;   /* { */
    curry_val result = curry_nil();
    *pp = skip_ws(*pp);
    if (**pp == '}') { (*pp)++; return result; }
    for (;;) {
        *pp = skip_ws(*pp);
        curry_val key = parse_string(pp);
        *pp = skip_ws(*pp);
        if (**pp != ':') gql_bad_json("expected ':' after a key");
        (*pp)++;
        curry_val val = parse_json(pp);
        result = curry_make_pair(curry_make_pair(key, val), result);
        *pp = skip_ws(*pp);
        if (**pp == ',') { (*pp)++; continue; }
        if (**pp == '}') { (*pp)++; return result; }
        gql_bad_json("expected ',' or '}' in an object");
    }
}

static curry_val parse_array(const char **pp) {
    (*pp)++;   /* [ */
    curry_val rev = curry_nil();
    *pp = skip_ws(*pp);
    if (**pp == ']') { (*pp)++; return curry_nil(); }
    for (;;) {
        rev = curry_make_pair(parse_json(pp), rev);
        *pp = skip_ws(*pp);
        if (**pp == ',') { (*pp)++; continue; }
        if (**pp == ']') { (*pp)++; break; }
        gql_bad_json("expected ',' or ']' in an array");
    }
    curry_val lst = curry_nil();
    for (; curry_is_pair(rev); rev = curry_cdr(rev)) lst = curry_make_pair(curry_car(rev), lst);
    return lst;
}

static curry_val parse_json(const char **pp) {
    *pp = skip_ws(*pp);
    char c = **pp;
    if (c == '"') return parse_string(pp);
    if (c == '{' || c == '[') {
        if (g_gql_depth >= GQL_MAX_DEPTH) gql_bad_json("nested too deeply");
        g_gql_depth++;
        curry_val r = (c == '{') ? parse_object(pp) : parse_array(pp);
        g_gql_depth--;
        return r;
    }
    if (c == 't' && strncmp(*pp,"true",4)==0)  { *pp+=4; return curry_make_bool(true);  }
    if (c == 'f' && strncmp(*pp,"false",5)==0) { *pp+=5; return curry_make_bool(false); }
    if (c == 'n' && strncmp(*pp,"null",4)==0)  { *pp+=4; return curry_nil(); }
    /* Number: strtod alone would also take "inf", "nan" and hex, and consume
     * nothing at all on "x", which looped forever inside an array. */
    if (c != '-' && !isdigit((unsigned char)c)) gql_bad_json("expected a value");
    char *end; double d = strtod(*pp, &end);
    if (end == *pp) gql_bad_json("expected a number");
    for (const char *q = *pp; q < end; q++)
        if (!isdigit((unsigned char)*q) && *q != '-' && *q != '+' && *q != '.' && *q != 'e' && *q != 'E')
            gql_bad_json("not a JSON number");
    *pp = end;
    if (fabs(d) < 9.2e18 && d == floor(d)) return curry_make_fixnum((intptr_t)d);
    return curry_make_float(d);
}

/* ---- HTTP POST ---- */

static Buf gql_post(GQLClient *c, const char *body_json) {
    CURL *curl = curl_easy_init();
    if (!curl) curry_error("graphql: cannot init curl");

    Buf resp = buf_new();
    struct curl_slist *headers = c->headers;
    headers = curl_slist_append(headers, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, c->url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body_json);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, buf_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

    CURLcode rc = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) curry_error("graphql: %s", curl_easy_strerror(rc));
    if (code < 200 || code >= 300) curry_error("graphql: HTTP %ld", code);
    return resp;
}

static curry_val fn_graphql_client(int ac, curry_val *av, void *ud) {
    (void)ud;
    const char *url = checked_string(av[0], 1, "graphql-client");

    /* Issue #192: same unguarded alist-of-pairs pattern as http.c's
     * do_request -- neither the list-spine nor each element's shape was
     * checked before curry_car/curry_string wild-cast. Built before
     * allocating GQLClient so a rejected headers argument doesn't leak
     * the struct and its strdup'd url on every call. */
    struct curl_slist *headers = NULL;
    if (ac > 1 && !curry_is_bool(av[1])) {
        for (curry_val l = av[1]; !curry_is_nil(l); l = curry_cdr(l)) {
            if (!curry_is_pair(l)) curry_error("graphql-client: headers must be a proper list");
            const char *name, *val;
            checked_string_pair(curry_car(l), "graphql-client: headers", &name, &val);
            /* Reject headers containing CR or LF to prevent header injection */
            if (strchr(name, '\r') || strchr(name, '\n') ||
                strchr(val,  '\r') || strchr(val,  '\n'))
                curry_error("graphql: header name or value contains CR/LF — injection rejected");
            char hdr[512];
            snprintf(hdr, sizeof(hdr), "%s: %s", name, val);
            headers = curl_slist_append(headers, hdr);
        }
    }

    GQLClient *c = calloc(1, sizeof(GQLClient));
    c->url = strdup(url);
    c->headers = headers;
    pthread_once(&g_curl_init_once, curl_init_once_fn);
    return gql_to_val(c);
}

static curry_val gql_execute(GQLClient *c, const char *operation, curry_val vars) {
    /* Build { "query": "...", "variables": {...} } */
    long budget = GQL_MAX_NODES;
    gql_check_value(vars, 0, &budget);
    Buf body = buf_new();
    buf_write("{\"query\":", 1, 9, &body);
    json_escape(operation, &body);
    buf_write(",\"variables\":", 1, 13, &body);
    val_to_json(vars, &body);
    buf_write("}", 1, 1, &body);

    Buf resp = gql_post(c, body.data);
    buf_free(&body);

    /* The parser raises on input that is not JSON, and a raise does not return
     * here to free anything. So the response is moved into a string the
     * collector owns, and the malloc'd buffer is freed before the parse. */
    if (resp.len >= UINT32_MAX) { buf_free(&resp); curry_error("graphql: the response is too large"); }
    volatile curry_val text = curry_make_string_n(resp.data, (uint32_t)resp.len);
    buf_free(&resp);
    const char *p = curry_string(text);
    g_gql_depth = 0;
    curry_val result = parse_json(&p);
    (void)text;   /* read after the parse, so the string stays reachable while p points into it */

    /* Unwrap { "data": ..., "errors": [...] } */
    if (curry_is_pair(result)) {
        curry_val errors = curry_nil();
        curry_val data   = curry_nil();
        for (curry_val l = result; !curry_is_nil(l); l = curry_cdr(l)) {
            curry_val pair = curry_car(l);
            /* An array of other values is also a list: only a pair whose car is a
             * string is a member of an object. */
            if (!curry_is_pair(pair) || !curry_is_string(curry_car(pair))) continue;
            const char *k = curry_string(curry_car(pair));
            if (strcmp(k, "errors") == 0) errors = curry_cdr(pair);
            if (strcmp(k, "data")   == 0) data   = curry_cdr(pair);
        }
        if (!curry_is_nil(errors))
            curry_error("graphql: server returned errors");
        return data;
    }
    return result;
}

static curry_val fn_graphql_query(int ac, curry_val *av, void *ud) {
    (void)ud;
    GQLClient *c  = val_to_gql(av[0]);
    const char *q = checked_string(av[1], 2, "graphql-query");
    curry_val vars = (ac > 2) ? av[2] : curry_nil();
    return gql_execute(c, q, vars);
}

static curry_val fn_graphql_mutate(int ac, curry_val *av, void *ud) {
    return fn_graphql_query(ac, av, ud);  /* same wire format */
}

void curry_module_init(CurryVM *vm) {
    curry_define_fn(vm, "graphql-client",  fn_graphql_client,  1, 2, NULL);
    curry_define_fn(vm, "graphql-query",   fn_graphql_query,   2, 3, NULL);
    curry_define_fn(vm, "graphql-mutate",  fn_graphql_mutate,  2, 3, NULL);
}
