/*
 * curry_sqlite — SQLite3 module for Curry Scheme.
 *
 * Scheme API:
 *   (sqlite-open path)               -> db
 *   (sqlite-open-memory)             -> db
 *   (sqlite-close db)                -> void
 *   (sqlite-exec db sql)             -> list of row alists
 *   (sqlite-prepare db sql)          -> stmt
 *   (sqlite-bind stmt index val)     -> void
 *   (sqlite-step stmt)               -> row alist or #f (done)
 *   (sqlite-finalize stmt)           -> void
 *   (sqlite-last-insert-rowid db)    -> integer
 *   (sqlite-changes db)              -> integer
 */

#include <curry.h>
#include <curry_checked_args.h>
#include <sqlite3.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ---- DB wrapper ---- */
typedef struct { sqlite3 *db; } ScmDB;
typedef struct { sqlite3_stmt *stmt; } ScmStmt;

/* The core makes and checks the handle (curry_handle_*): the pointer is accepted only
 * if sqlite-open/prepare made it under this tag and sqlite-close/finalize has not
 * released it (#165, #828). */
static curry_val make_opaque(void *ptr, const char *tag) { return curry_handle_make(tag, ptr); }
static void *get_opaque(curry_val v, const char *tag, const char *ctx) { return curry_handle_get(v, tag, ctx); }

static curry_val row_to_alist(sqlite3_stmt *stmt) {
    int n = sqlite3_column_count(stmt);
    curry_val alist = curry_nil();
    for (int i = n-1; i >= 0; i--) {
        const char *col = sqlite3_column_name(stmt, i);
        curry_val key = curry_make_symbol(col);
        curry_val val;
        switch (sqlite3_column_type(stmt, i)) {
        case SQLITE_INTEGER: val = curry_make_int64(sqlite3_column_int64(stmt, i)); break;
        case SQLITE_FLOAT:   val = curry_make_float(sqlite3_column_double(stmt, i)); break;
        case SQLITE_TEXT: {
            /* curry_make_string_n + sqlite3_column_bytes, not curry_make_string
             * (strlen-based): a TEXT column can itself contain embedded NUL
             * bytes, which strlen would silently truncate at. */
            const char *txt = (const char *)sqlite3_column_text(stmt, i);
            int tsz = sqlite3_column_bytes(stmt, i);
            val = curry_make_string_n(txt, (uint32_t)tsz);
            break;
        }
        case SQLITE_BLOB: {
            int sz = sqlite3_column_bytes(stmt, i);
            val = curry_make_bytevector((uint32_t)sz, 0);
            const uint8_t *blob = (const uint8_t *)sqlite3_column_blob(stmt, i);
            for (int j = 0; j < sz; j++) curry_bytevector_set(val, (uint32_t)j, blob[j]);
            break;
        }
        default: val = curry_make_bool(false); break;
        }
        alist = curry_make_pair(curry_make_pair(key, val), alist);
    }
    return alist;
}

/* ---- Primitives ---- */

static curry_val fn_open(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    sqlite3 *db = NULL;
    int rc = sqlite3_open(checked_string(av[0], 1, "sqlite-open"), &db);
    if (rc != SQLITE_OK) {
        /* sqlite3_open() always returns a valid handle to sqlite3_close(),
         * even on failure — per its own documented contract. curry_error()
         * is a longjmp, so it must run AFTER the close, not instead of it,
         * or the handle leaks. */
        const char *msg = sqlite3_errmsg(db);
        char buf[256];
        snprintf(buf, sizeof(buf), "%s", msg ? msg : "unknown error");
        sqlite3_close(db);
        curry_error("sqlite-open: %s", buf);
    }
    ScmDB *w = malloc(sizeof(ScmDB)); w->db = db;
    return make_opaque(w, "sqlite-db");
}

static curry_val fn_open_memory(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac; (void)av;
    sqlite3 *db = NULL;
    sqlite3_open(":memory:", &db);
    ScmDB *w = malloc(sizeof(ScmDB)); w->db = db;
    return make_opaque(w, "sqlite-db");
}

static curry_val fn_close(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    ScmDB *w = (ScmDB *)curry_handle_release(av[0], "sqlite-db", "sqlite-close");
    /* _v2, not sqlite3_close: that one refuses (SQLITE_BUSY) while a statement made from the
     * connection is unfinalized, and leaves it open for good once the wrapper is freed (#834).
     * This one marks the connection closed and frees it when the last statement is finalized;
     * those statements keep working until then. */
    sqlite3_close_v2(w->db); free(w);
    return curry_void();
}

static curry_val fn_exec(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    ScmDB *db = (ScmDB *)get_opaque(av[0], "sqlite-db", "sqlite-exec");
    const char *sql = checked_string(av[1], 2, "sqlite-exec");

    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(db->db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) curry_error("sqlite-exec: %s", sqlite3_errmsg(db->db));

    curry_val rows = curry_nil();
    int step_rc;
    while ((step_rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        rows = curry_make_pair(row_to_alist(stmt), rows);
    }
    /* The loop above only distinguished SQLITE_ROW from "anything else" --
     * silently treating a genuine step-time error (SQLITE_ERROR,
     * SQLITE_MISUSE, ...) the exact same way as a normal SQLITE_DONE end
     * of results, i.e. returning whatever rows were collected so far with
     * no indication anything went wrong. This is the same distinction
     * fn_step (below) already makes correctly; fn_exec needs it too --
     * a caller running "ROLLBACK" with no active transaction, or any
     * other statement that fails mid-execution rather than at prepare
     * time, must raise, not silently succeed with an empty (or partial)
     * row list. Captured before sqlite3_finalize, since finalize's own
     * return code could otherwise be mistaken for -- or overwrite the
     * state behind -- the error this step actually hit. */
    if (step_rc != SQLITE_DONE) {
        char errbuf[256];
        snprintf(errbuf, sizeof(errbuf), "%s", sqlite3_errmsg(db->db));
        sqlite3_finalize(stmt);
        curry_error("sqlite-exec: %s", errbuf);
    }
    sqlite3_finalize(stmt);

    /* Reverse rows */
    curry_val r = curry_nil();
    while (curry_is_pair(rows)) { r = curry_make_pair(curry_car(rows), r); rows = curry_cdr(rows); }
    return r;
}

static curry_val fn_prepare(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    ScmDB *db = (ScmDB *)get_opaque(av[0], "sqlite-db", "sqlite-prepare");
    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(db->db, checked_string(av[1], 2, "sqlite-prepare"), -1, &stmt, NULL);
    if (rc != SQLITE_OK) curry_error("sqlite-prepare: %s", sqlite3_errmsg(db->db));
    ScmStmt *w = malloc(sizeof(ScmStmt)); w->stmt = stmt;
    return make_opaque(w, "sqlite-stmt");
}

static curry_val fn_bind(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    ScmStmt *w = (ScmStmt *)get_opaque(av[0], "sqlite-stmt", "sqlite-bind");
    int64_t idx64 = checked_fixnum(av[1], 2, "sqlite-bind");
    /* not truncated to int: 2^32 + 1 would have bound parameter 1 */
    if (idx64 < 1 || idx64 > INT_MAX)
        curry_error("sqlite-bind: parameter index %lld is out of range", (long long)idx64);
    int idx = (int)idx64;
    curry_val val = av[2];
    int64_t n64;
    int rc;
    if (curry_is_bool(val) && !curry_bool(val)) rc = sqlite3_bind_null(w->stmt, idx);
    else if (curry_get_int64(val, &n64)) rc = sqlite3_bind_int64(w->stmt, idx, n64);
    else if (curry_is_float(val))  rc = sqlite3_bind_double(w->stmt, idx, curry_float(val));
    else if (curry_is_string(val)) {
        /* Explicit length, not -1 (strlen): a bound string can itself
         * contain embedded NUL bytes, which -1 would silently truncate at. */
        uint32_t n;
        const char *s = curry_string_view(val, &n);
        rc = sqlite3_bind_text64(w->stmt, idx, s, n, SQLITE_TRANSIENT, SQLITE_UTF8);
    }
    /* No catch-all case existed here before: #t, a symbol, a pair, a
     * vector, a bytevector -- anything not matched by one of the
     * branches above -- fell through with no binding made at all,
     * silently leaving that parameter position NULL rather than
     * raising. A caller's mistake (passing a symbol where a string was
     * meant, say) would then silently corrupt the bound row instead of
     * failing loudly. */
    else curry_error("sqlite-bind: unsupported value type (expected #f, an exact 64-bit integer, a flonum, or a string)");
    /* #893: a failed bind (SQLITE_TOOBIG for a string over SQLITE_MAX_LENGTH,
     * SQLITE_RANGE for an index the statement does not have, ...) left the
     * parameter NULL and the statement ran without a word. */
    if (rc != SQLITE_OK) curry_error("sqlite-bind: %s", sqlite3_errstr(rc));
    return curry_void();
}

static curry_val fn_step(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    ScmStmt *w = (ScmStmt *)get_opaque(av[0], "sqlite-stmt", "sqlite-step");
    int rc = sqlite3_step(w->stmt);
    if (rc == SQLITE_ROW) return row_to_alist(w->stmt);
    if (rc == SQLITE_DONE) return curry_make_bool(false);
    curry_error("sqlite-step: error %d", rc);
}

static curry_val fn_finalize(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    ScmStmt *w = (ScmStmt *)curry_handle_release(av[0], "sqlite-stmt", "sqlite-finalize");
    sqlite3_finalize(w->stmt); free(w);
    return curry_void();
}

static curry_val fn_last_rowid(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    ScmDB *db = (ScmDB *)get_opaque(av[0], "sqlite-db", "sqlite-last-insert-rowid");
    return curry_make_int64(sqlite3_last_insert_rowid(db->db));
}

static curry_val fn_changes(int ac, curry_val *av, void *ud) {
    (void)ud; (void)ac;
    ScmDB *db = (ScmDB *)get_opaque(av[0], "sqlite-db", "sqlite-changes");
    return curry_make_fixnum(sqlite3_changes(db->db));
}

void curry_module_init(CurryVM *vm) {
    curry_define_fn(vm, "sqlite-open",              fn_open,        1, 1, NULL);
    curry_define_fn(vm, "sqlite-open-memory",       fn_open_memory, 0, 0, NULL);
    curry_define_fn(vm, "sqlite-close",             fn_close,       1, 1, NULL);
    curry_define_fn(vm, "sqlite-exec",              fn_exec,        2, 2, NULL);
    curry_define_fn(vm, "sqlite-prepare",           fn_prepare,     2, 2, NULL);
    curry_define_fn(vm, "sqlite-bind",              fn_bind,        3, 3, NULL);
    curry_define_fn(vm, "sqlite-step",              fn_step,        1, 1, NULL);
    curry_define_fn(vm, "sqlite-finalize",          fn_finalize,    1, 1, NULL);
    curry_define_fn(vm, "sqlite-last-insert-rowid", fn_last_rowid,  1, 1, NULL);
    curry_define_fn(vm, "sqlite-changes",           fn_changes,     1, 1, NULL);
}
