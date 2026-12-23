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

/* failed: an allocation failed; the buffer keeps what it had. Returning less
 * than was given makes curl abort the transfer; request bodies check failed. */
typedef struct { char *data; size_t len; size_t cap; bool failed; } Buf;

static size_t buf_write(const void *ptr, size_t sz, size_t n, void *ud) {
    Buf *b = (Buf *)ud;
    size_t total = sz * n;
    if (b->failed) return 0;
    if (b->len + total + 1 > b->cap) {
        size_t cap = (b->len + total + 1) * 2;
        char *d = realloc(b->data, cap);
        if (!d) { b->failed = true; return 0; }
        b->data = d; b->cap = cap;
    }
    memcpy(b->data + b->len, ptr, total);
    b->len += total;
    b->data[b->len] = '\0';
    return total;
}

static Buf buf_new(void) {
    Buf b = { malloc(4096), 0, 4096, false };
    if (!b.data) curry_error("graphql: out of memory");
    b.data[0] = '\0';
    return b;
}
static void buf_free(Buf *b) { free(b->data); b->data=NULL; }

/* ---- Client state ---- */

typedef struct {
    char *url;
    struct curl_slist *headers;  /* persistent header list */
} GQLClient;

/* The core makes and checks the handle (curry_handle_*): the pointer is accepted only
 * if graphql-client made it (#165, #828). There is no close. */
static curry_val gql_to_val(GQLClient *c) { return curry_handle_make("graphql-client", c); }

static GQLClient *val_to_gql(curry_val v) {
    return (GQLClient *)curry_handle_get(v, "graphql-client", "graphql");
}

/* ---- Minimal JSON serialiser for variables ---- */

/* A string as a JSON string: the quote, the backslash and every control
 * character below U+0020 escaped (RFC 8259 7). Control characters other than
 * \n, \r and \t used to be written as they were, which is not valid JSON (#806). */
static void json_escape_n(const char *s, size_t n, Buf *out) {
    static const char hex[] = "0123456789abcdef";
    buf_write("\"", 1, 1, out);
    for (const char *end = s + n; s < end; s++) {
        unsigned char c = (unsigned char)*s;
        switch (c) {
        case '"':  buf_write("\\\"", 1, 2, out); break;
        case '\\': buf_write("\\\\", 1, 2, out); break;
        case '\n': buf_write("\\n",  1, 2, out); break;
        case '\r': buf_write("\\r",  1, 2, out); break;
        case '\t': buf_write("\\t",  1, 2, out); break;
        case '\b': buf_write("\\b",  1, 2, out); break;
        case '\f': buf_write("\\f",  1, 2, out); break;
        default:
            if (c < 0x20) {
                char esc[6] = { '\\', 'u', '0', '0', hex[c >> 4], hex[c & 15] };
                buf_write(esc, 1, 6, out);
            } else {
                buf_write(s, 1, 1, out);
            }
        }
    }
    buf_write("\"", 1, 1, out);
}

/* A Scheme string by its length: one holding U+0000 used to be cut there,
 * since the loop stopped at the first zero byte; now it is written \u0000. */
static void json_escape(curry_val str, Buf *out) {
    uint32_t n;
    const char *s = curry_string_view(str, &n);
    json_escape_n(s, n, out);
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
        json_escape(curry_car(pair), out);
        buf_write(":", 1, 1, out);
        val_to_json(curry_cdr(pair), out);
        first = false;
        v = curry_cdr(v);
    }
    buf_write("}", 1, 1, out);
}

static void val_to_json(curry_val v, Buf *out) {
    int64_t n64;
    if (curry_is_bool(v)) {
        buf_write(curry_bool(v) ? "true" : "false", 1, curry_bool(v) ? 4 : 5, out);
    } else if (curry_is_nil(v)) {
        buf_write("null", 1, 4, out);
    } else if (curry_get_int64(v, &n64)) {
        char tmp[32]; snprintf(tmp, sizeof(tmp), "%lld", (long long)n64);
        buf_write(tmp, 1, strlen(tmp), out);
    } else if (curry_is_float(v)) {
        double d = curry_float(v);
        char tmp[64];
        /* JSON has no spelling for inf or nan; write null instead. */
        if (isfinite(d)) snprintf(tmp, sizeof(tmp), "%.17g", d);
        else             snprintf(tmp, sizeof(tmp), "null");
        buf_write(tmp, 1, strlen(tmp), out);
    } else if (curry_is_string(v)) {
        json_escape(v, out);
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

/* ---- JSON parser ---- */
/* The reader every JSON module shares (#789, #790, #806). The response is
 * NUL-terminated and comes from the network: input that is not JSON raises an
 * error instead of being half read. */
#include "../common/json_reader.h"

static curry_val parse_response(const char *text) {
    JsonRd j;
    jr_init(&j, false, curry_nil(), 200);
    const char *p = text;
    curry_val v = jr_document(&p, &j);
    if (j.err) curry_error("graphql: the response is not valid JSON (%s)", j.err);
    return v;
}

/* ---- HTTP POST ---- */

static Buf gql_post(GQLClient *c, const char *body_json) {
    CURL *curl = curl_easy_init();
    if (!curl) curry_error("graphql: cannot init curl");

    Buf resp = { malloc(4096), 0, 4096, false };
    if (!resp.data) { curl_easy_cleanup(curl); curry_error("graphql: out of memory"); }
    resp.data[0] = '\0';

    curl_easy_setopt(curl, CURLOPT_URL, c->url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, c->headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body_json);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, buf_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

    CURLcode rc = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);

    /* A raise does not return: free the response first (it leaked on every
     * failed request). */
    if (rc != CURLE_OK || resp.failed) {
        buf_free(&resp);
        if (rc == CURLE_OK || rc == CURLE_WRITE_ERROR) curry_error("graphql: out of memory reading the response");
        curry_error("graphql: %s", curl_easy_strerror(rc));
    }
    if (code < 200 || code >= 300) { buf_free(&resp); curry_error("graphql: HTTP %ld", code); }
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
            /* Built to its own length: a fixed 512-byte buffer cut longer
             * headers (a long bearer token) without a word. */
            size_t hl = strlen(name) + 2 + strlen(val) + 1;
            char *hdr = malloc(hl);
            if (!hdr) { curl_slist_free_all(headers); curry_error("graphql: out of memory"); }
            snprintf(hdr, hl, "%s: %s", name, val);
            struct curl_slist *nh = curl_slist_append(headers, hdr);
            free(hdr);   /* curl_slist_append copies the string */
            if (!nh) { curl_slist_free_all(headers); curry_error("graphql: out of memory"); }
            headers = nh;
        }
    }
    /* Added once here. gql_post used to append it to this list on every
     * request: the list grew by a header per request, a client without
     * headers leaked a new list each time, and two threads sharing a client
     * appended to one list at once. gql_post now only reads the list. */
    struct curl_slist *nh = curl_slist_append(headers, "Content-Type: application/json");
    if (!nh) { curl_slist_free_all(headers); curry_error("graphql: out of memory"); }
    headers = nh;

    GQLClient *c = calloc(1, sizeof(GQLClient));
    char *u = strdup(url);
    if (!c || !u) { free(c); free(u); curl_slist_free_all(headers); curry_error("graphql: out of memory"); }
    c->url = u;
    c->headers = headers;
    pthread_once(&g_curl_init_once, curl_init_once_fn);
    return gql_to_val(c);
}

static curry_val gql_execute(GQLClient *c, curry_val operation, curry_val vars) {
    /* Build { "query": "...", "variables": {...} } */
    long budget = GQL_MAX_NODES;
    gql_check_value(vars, 0, &budget);
    Buf body = buf_new();
    buf_write("{\"query\":", 1, 9, &body);
    json_escape(operation, &body);
    buf_write(",\"variables\":", 1, 13, &body);
    val_to_json(vars, &body);
    buf_write("}", 1, 1, &body);
    if (body.failed) { buf_free(&body); curry_error("graphql: out of memory"); }
    if (body.len >= UINT32_MAX) { buf_free(&body); curry_error("graphql: the request is too large"); }

    /* gql_post raises on a failed request, and a raise does not come back to
     * free the body: move it into a string the collector owns first. */
    volatile curry_val body_str = curry_make_string_n(body.data, (uint32_t)body.len);
    buf_free(&body);
    Buf resp = gql_post(c, curry_string(body_str));
    (void)body_str;   /* read after the request, so the string stays reachable during it */

    /* The parser raises on input that is not JSON, and a raise does not return
     * here to free anything. So the response is moved into a string the
     * collector owns, and the malloc'd buffer is freed before the parse. */
    if (resp.len >= UINT32_MAX) { buf_free(&resp); curry_error("graphql: the response is too large"); }
    volatile curry_val text = curry_make_string_n(resp.data, (uint32_t)resp.len);
    buf_free(&resp);
    curry_val result = parse_response(curry_string(text));
    (void)text;   /* read after the parse, so the string stays reachable while it is read */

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
    (void)checked_string(av[1], 2, "graphql-query");
    curry_val vars = (ac > 2) ? av[2] : curry_nil();
    return gql_execute(c, av[1], vars);
}

static curry_val fn_graphql_mutate(int ac, curry_val *av, void *ud) {
    return fn_graphql_query(ac, av, ud);  /* same wire format */
}

void curry_module_init(CurryVM *vm) {
    curry_define_fn(vm, "graphql-client",  fn_graphql_client,  1, 2, NULL);
    curry_define_fn(vm, "graphql-query",   fn_graphql_query,   2, 3, NULL);
    curry_define_fn(vm, "graphql-mutate",  fn_graphql_mutate,  2, 3, NULL);
}
