#include "gc.h"
#ifdef BUILD_LLVM
#  include "llvm/curry_llvm.h"
#endif
#include "symbol.h"
#include "numeric.h"
#include "port.h"
#include "env.h"
#include "eval.h"
#include "reader.h"
#include "builtins.h"
#include "actors.h"
#include "stm.h"
#include "channel.h"
#include "condition.h"
#ifdef BUILD_FFI
#  include "curry_ffi.h"
#endif
#include "sx_rules.h"
#include "sx_algebra.h"
#include "modules.h"
#include "object.h"
#include "profiling.h"
#include "sampler.h"
#include "vm.h"
#include "debug.h"
#include "compiler.h"
#include "scc.h"
#include "version.h"
#include "version_info.h"
#include "runtime_init.h"
#include "nesting_depth.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <getopt.h>
#include <sys/stat.h>

#ifdef HAVE_READLINE
#  include <readline/readline.h>
#  include <readline/history.h>
#endif

#ifdef BUILD_LLVM
#  define LLVM_TAG " (LLVM)"
#else
#  define LLVM_TAG ""
#endif

#ifdef BUILD_FFI
#  define FFI_TAG " (FFI)"
#else
#  define FFI_TAG ""
#endif

#define BANNER \
    "𒋗𒈬 𒌝 𒄿𒈾 𒋗  |  šulmu — šiprī ina qātīka\n" \
    "Greetings — my service is in your hands\n\n"\
    "Curry Scheme " CURRY_VERSION " (R7RS)" LLVM_TAG FFI_TAG "\n" \
    "Type ,quit to exit, ,help for help.\n\n"


/* ---- Error reporting ---- */

/* Print "Error: <message>" plus, when available, a backtrace of
   (name file line) frames captured at raise time. Shared by every
   top-level catch site (script, REPL, -e, -c, .scc loading). */
static void print_scheme_error(val_t exn) {
    fflush(stdout);   /* output written before the error comes first */
    if (vis_condition(exn)) {
        /* (curry conditions)'s CL-style condition, e.g. from condition-error
           (tts-error, srfi-215's log conditions, etc.) -- distinct from the
           R7RS ErrorObj case below (different struct, different fields).
           Without this case, an uncaught condition fell through to the
           generic scm_write_shared fallback, which has no print case for
           T_CONDITION either, and printed as a bare "#<object 46>" (46 =
           T_CONDITION's tag) with no indication of what actually failed. */
        Condition *c = as_condition(exn);
        if (vis_symbol(c->type_sym)) fprintf(stderr, "Error [%s]: ", sym_cstr(c->type_sym));
        else fprintf(stderr, "Error: ");
        if (vis_string(c->message)) scm_display_shared(c->message, PORT_STDERR);
        else scm_write_shared(exn, PORT_STDERR);
        fputs("\n", stderr);
        return;
    }
    val_t code = vis_error(exn) ? as_err(exn)->code : V_FALSE;
    if (vis_symbol(code)) fprintf(stderr, "Error [%s]: ", sym_cstr(code));
    else fprintf(stderr, "Error: ");
    if (vis_error(exn)) scm_display_shared(as_err(exn)->message, PORT_STDERR);
    else scm_write_shared(exn, PORT_STDERR);
    fputs("\n", stderr);

    val_t bt = vis_error(exn) ? as_err(exn)->backtrace : V_NIL;
    for (val_t f = bt; vis_pair(f); f = vcdr(f)) {
        val_t frame = vcar(f);
        val_t name  = vcar(frame);
        val_t file  = vcadr(frame);
        val_t line  = vcaddr(frame);
        fputs("  at ", stderr);
        if (vis_string(name)) scm_display(name, PORT_STDERR);
        else fputs("?", stderr);
        if (vis_string(file)) {
            fputs(" (", stderr);
            scm_display(file, PORT_STDERR);
            if (vis_fixnum(line)) fprintf(stderr, ":%ld", (long)vunfix(line));
            fputs(")", stderr);
        } else if (vis_fixnum(line)) {
            fprintf(stderr, " (line %ld)", (long)vunfix(line));
        }
        fputs("\n", stderr);
    }
}

/* ---- REPL ---- */

static void print_result(val_t v) {
    if (vis_void(v)) return;
    if (vis_values(v)) {
        Values *mv = as_vals(v);
        for (uint32_t i = 0; i < mv->count; i++) {
            scm_write_shared(mv->vals[i], PORT_STDOUT);
            if (i + 1 < mv->count) scm_newline(PORT_STDOUT);
        }
        scm_newline(PORT_STDOUT);
        return;
    }
    scm_write_shared(v, PORT_STDOUT);
    scm_newline(PORT_STDOUT);
}

#ifdef HAVE_READLINE

#define HISTORY_FILE "/.curry_history"
#define HISTORY_MAX  500

/* Set once the history file is read: saving without that would replace it
 * with nothing (a piped ,quit). */
static bool rl_history_loaded = false;

static void rl_load_history(void) {
    rl_history_loaded = true;
    const char *home = getenv("HOME");
    if (!home) return;
    char path[512];
    snprintf(path, sizeof(path), "%s" HISTORY_FILE, home);
    read_history(path);
}

static void rl_save_history(void) {
    if (!rl_history_loaded) return;
    const char *home = getenv("HOME");
    if (!home) return;
    char path[512];
    snprintf(path, sizeof(path), "%s" HISTORY_FILE, home);
    write_history(path);
    history_truncate_file(path, HISTORY_MAX);
}


/* Read a complete Scheme expression via readline, accumulating lines until
   parentheses balance.  Returns a malloc'd NUL-terminated string the caller
   must free, or NULL on EOF. */
static char *rl_read_expr(void) {
    char *line = readline("> ");
    if (!line) return NULL;

    CurryNest nest;
    curry_nest_init(&nest);
    curry_nest_feed_line(&nest, line);

    if (!curry_nest_incomplete(&nest)) {
        /* Single-line expression (atom, quoted form, or balanced parens) */
        if (*line) add_history(line);
        char *result = strdup(line);
        free(line);
        return result;
    }

    /* Multi-line: accumulate lines until depth reaches 0 */
    size_t used = strlen(line);
    size_t cap  = used + 256;
    char  *buf  = malloc(cap);
    memcpy(buf, line, used);
    buf[used++] = '\n';
    if (*line) add_history(line);
    free(line);

    while (curry_nest_incomplete(&nest)) {
        char *more = readline("... ");
        if (!more) break;               /* EOF mid-expression */
        if (*more) add_history(more);
        size_t mlen = strlen(more);
        if (used + mlen + 2 > cap) {
            cap = (used + mlen + 2) * 2;
            buf = realloc(buf, cap);
        }
        memcpy(buf + used, more, mlen);
        used += mlen;
        buf[used++] = '\n';
        curry_nest_feed_line(&nest, more);
        free(more);
    }
    buf[used] = '\0';
    return buf;
}

#endif /* HAVE_READLINE */

/* Read one form from port with the same exception-safety the main REPL
 * loop's own scm_read call has (see eval_port_exprs below): a malformed
 * s-expression (e.g. "(1 . . 2)") raises a read error, and without a
 * handler installed here that exception has nowhere to go and kills the
 * whole REPL process. Used by REPL commands that read a second form
 * (their argument) after already having read the ,command-name form
 * itself through the protected top-level read. Returns false (and prints
 * "Read error: ..." itself, matching the top-level read's own message)
 * on a raise; *out is only meaningful when this returns true. Found by
 * independent review: ,expand/,asm (and the pre-existing ,break/,unbreak/
 * ,debug, which have the same gap and are tracked separately) all read a
 * second form this way. */
static bool safe_read(val_t port, val_t *out) {
    ExnHandler h;
    h.handler_proc = V_FALSE; CTL_LINK_HANDLER(h);
    if (setjmp(h.jmp) == 0) {
        *out = scm_read_source(port);
        CTL_UNLINK_HANDLER(h);
        return true;
    }
    CTL_UNLINK_HANDLER(h);
    print_scheme_error(h.exn);   /* #540: the message, not #<error> */
    return false;
}

static void eval_port_exprs(val_t port, bool print) {
    compiler_set_source_name("<repl>");
    for (;;) {
        val_t expr;
        ExnHandler h;
        h.handler_proc = V_FALSE; CTL_LINK_HANDLER(h);
        uint64_t _read_t0 = curry_timings_enabled ? profiling_now_ns() : 0;
        if (setjmp(h.jmp) == 0) {
            expr = scm_read_source(port);
            CTL_UNLINK_HANDLER(h);
            if (curry_timings_enabled)
                curry_timing_read_ns += profiling_now_ns() - _read_t0;
        }
        else {
            CTL_UNLINK_HANDLER(h);
            /* #540: the message (it printed #<error>), and the rest of the
             * line is dropped: the reader stopped inside it, and reading on
             * from there reported a second error for what was left. */
            print_scheme_error(h.exn);
            for (int ch = port_read_char(port); ch != -1 && ch != '\n'; ch = port_read_char(port)) {}
            continue;
        }
        if (vis_eof(expr)) break;

        /* REPL commands: ,name is read as (unquote name) by the Scheme reader */
        {
            val_t cmd = V_FALSE;
            if (vis_pair(expr) &&
                as_pair(expr)->car == S_UNQUOTE &&
                vis_pair(as_pair(expr)->cdr) &&
                vis_symbol(as_pair(as_pair(expr)->cdr)->car))
                cmd = as_pair(as_pair(expr)->cdr)->car;

            if (vis_symbol(cmd)) {
                const char *name = sym_cstr(cmd);
                if (!strcmp(name, "quit") || !strcmp(name, "exit")) {
#ifdef HAVE_READLINE
                    rl_save_history();
#endif
                    curry_prepare_exit();   /* #547 */
                    exit(0);   /* runs the atexit(curry_timings_report) hook */
                }
                if (!strcmp(name, "help")) {
                    puts("Commands: ,quit  ,help  ,gc  ,env  ,profile  ,vm  ,asm <name>");
                    puts("          ,expand <expr>  ,actors");
                    puts("Debugger: ,break <fn|file:line>  ,unbreak <n>  ,breaks  ,debug <expr>");
                    continue;
                }
                if (!strcmp(name, "gc")) { gc_collect(); puts("GC complete."); continue; }
                if (!strcmp(name, "vm")) {
                    size_t heap  = gc_heap_size();
                    size_t free_ = gc_free_bytes();
                    size_t used  = heap > free_ ? heap - free_ : 0;
                    size_t life  = gc_total_bytes();
                    int    sp    = (int)(vm->sp - vm->stack);
                    printf("  heap:    %.1f MB used / %.1f MB total\n",
                           used / 1048576.0, heap / 1048576.0);
                    printf("  alloc:   %.1f MB lifetime\n", life / 1048576.0);
                    printf("  gc:      %lu collection%s\n",
                           (unsigned long)gc_collections(),
                           gc_collections() == 1 ? "" : "s");
                    printf("  stack:   %d / %d slots\n",  sp, vm->stack_max);
                    printf("  frames:  %d / %d\n", vm->frame_count, vm->frames_max);
                    continue;
                }
                if (!strcmp(name, "profile")) {
                    val_t report = profiling_report();
                    if (vis_nil(report)) {
                        puts("No profiling data. Set (set! **eval-profiler** 1) to enable.");
                    } else {
                        printf("%-40s %10s %12s\n", "function", "calls", "ns-total");
                        printf("%-40s %10s %12s\n", "--------", "-----", "--------");
                        for (val_t p = report; vis_pair(p); p = vcdr(p)) {
                            val_t entry = vcar(p);
                            const char *nm = sym_cstr(vcar(entry));
                            val_t inner = vcdr(entry);
                            long long calls = (long long)vunfix(vcar(inner));
                            long long ns    = (long long)vunfix(vcdr(inner));
                            printf("%-40s %10lld %12lld\n", nm, calls, ns);
                        }
                    }
                    continue;
                }
                if (!strcmp(name, "env")) {
                    /* Issue #152 (same pattern as #148's modules_import
                     * fix): GLOBAL_ENV is a root frame actors can mutate
                     * concurrently via ordinary top-level define while
                     * the REPL sits idle at its prompt -- reading
                     * f->size/f->syms directly here raced frame_define's
                     * unsynchronized frame_grow/frame_hash_rehash the
                     * same way modules_import's raw walk did. Uses
                     * frame_snapshot_bindings (env.c), the same
                     * seqlock-validated whole-frame copy #148 added;
                     * values aren't needed here, only names, so the
                     * paired vals array from the snapshot is unused. */
                    EnvFrame *f = as_env(GLOBAL_ENV);
                    val_t *syms, *vals;
                    uint32_t n = frame_snapshot_bindings(f, &syms, &vals);
                    (void)vals;
                    for (uint32_t i = 0; i < n; i++) {
                        scm_display(syms[i], PORT_STDOUT);
                        scm_newline(PORT_STDOUT);
                    }
                    continue;
                }
                if (!strcmp(name, "break")) {
                    val_t arg;
                    if (!safe_read(port, &arg)) continue;
                    if (vis_symbol(arg)) {
                        int idx = vm_debug_break_add(sym_cstr(arg));
                        if (idx >= 0) printf("Breakpoint #%d set.\n", idx);
                    } else if (vis_string(arg)) {
                        int idx = vm_debug_break_add(str_data(as_str(arg)));
                        if (idx >= 0) printf("Breakpoint #%d set.\n", idx);
                    } else {
                        fprintf(stderr, "usage: ,break <function|file:line>\n");
                    }
                    continue;
                }
                if (!strcmp(name, "unbreak")) {
                    val_t arg;
                    if (!safe_read(port, &arg)) continue;
                    if (!vis_fixnum(arg) || !vm_debug_break_remove((int)vunfix(arg)))
                        fprintf(stderr, "usage: ,unbreak <index>  (see ,breaks)\n");
                    continue;
                }
                if (!strcmp(name, "breaks")) { vm_debug_break_list(); continue; }
                if (!strcmp(name, "actors")) {
                    val_t actors = actors_list();
                    if (vis_nil(actors)) { puts("No live actors."); continue; }
                    printf("%-8s %-16s %-6s %-10s %-10s\n",
                           "id", "name", "alive", "mailbox", "msgs-rx");
                    for (val_t p = actors; vis_pair(p); p = vcdr(p)) {
                        val_t actor = vcar(p);
                        /* actor_stats returns a fixed-shape alist (see
                         * actors.c) -- walk it directly for the handful of
                         * fields this summary line needs. */
                        val_t alive_v = V_FALSE, depth_v = vfix(0), rx_v = vfix(0), nmv = V_FALSE;
                        for (val_t q = actor_stats(actor); vis_pair(q); q = vcdr(q)) {
                            val_t entry = vcar(q);
                            const char *k = sym_cstr(vcar(entry));
                            if (!strcmp(k, "alive")) alive_v = vcdr(entry);
                            else if (!strcmp(k, "mailbox-depth")) depth_v = vcdr(entry);
                            else if (!strcmp(k, "msgs-received")) rx_v = vcdr(entry);
                            else if (!strcmp(k, "name")) nmv = vcdr(entry);
                        }
                        printf("%-8lu %-16s %-6s %-10ld %-10ld\n",
                               (unsigned long)actor_id(actor),
                               vis_symbol(nmv) ? sym_cstr(nmv) : (vis_string(nmv) ? str_data(as_str(nmv)) : "-"),
                               alive_v == V_TRUE ? "yes" : "no",
                               (long)vunfix(depth_v), (long)vunfix(rx_v));
                    }
                    continue;
                }
                if (!strcmp(name, "expand")) {
                    /* macroexpand_1 can scm_raise -- an ordinary REPL typo
                     * (a macro use matching no syntax-rules clause) is
                     * enough to trigger it. Without a handler installed
                     * here, that exception has nowhere to go and takes
                     * down the whole REPL process (found by independent
                     * review). Every other command that can raise either
                     * reuses eval_expr's own handler (,debug) or installs
                     * one itself; this matches that pattern. */
                    val_t arg;
                    if (!safe_read(port, &arg)) continue;
                    if (vis_eof(arg)) break;
                    ExnHandler eh;
                    eh.handler_proc = V_FALSE; CTL_LINK_HANDLER(eh);
                    if (setjmp(eh.jmp) == 0) {
                        /* Unlink the handler AFTER the write, not
                         * before -- scm_write_shared can itself raise
                         * (found by independent review), and restoring
                         * first would leave that raise with nowhere to go
                         * since no outer handler wraps this block. */
                        val_t expanded = macroexpand_1(arg);
                        scm_write_shared(expanded, PORT_STDOUT);
                        fputc('\n', stdout);
                        CTL_UNLINK_HANDLER(eh);
                    } else {
                        CTL_UNLINK_HANDLER(eh);
                        fprintf(stderr, "Error: ");
                        scm_write_shared(eh.exn, PORT_STDERR);
                        fputc('\n', stderr);
                    }
                    continue;
                }
                if (!strcmp(name, "asm")) {
                    val_t arg;
                    if (!safe_read(port, &arg)) continue;
                    const char *fn_name = vis_symbol(arg) ? sym_cstr(arg)
                                        : vis_string(arg)  ? str_data(as_str(arg))
                                        : NULL;
                    if (!fn_name) {
                        fprintf(stderr, "usage: ,asm <name>\n");
                        continue;
                    }
                    val_t *slot = env_lookup_slot(GLOBAL_ENV, sym_intern_cstr(fn_name));
                    if (!slot) {
                        fprintf(stderr, "unbound variable: %s\n", fn_name);
                    } else {
                        /* issue #153: GLOBAL_ENV slot, concurrently writable */
                        val_t v = env_slot_load(slot);
                        if (!vis_bcclosure(v))
                            fprintf(stderr, "%s: not a compiled procedure (no bytecode)\n", fn_name);
                        else
                            chunk_disasm(as_bcclosure(v)->chunk, fn_name, stdout);
                    }
                    continue;
                }
                if (!strcmp(name, "debug")) {
                    if (!safe_read(port, &expr)) continue;
                    if (vis_eof(expr)) break;
                    vm_debug_request_step();
                    goto eval_expr;   /* run it under single-step */
                }
                fprintf(stderr, "Unknown REPL command: ,%s\n", name);
                continue;
            }
        }

    eval_expr:
        h.saved_jit_depth = jit_depth_save();
        h.handler_proc = V_FALSE; CTL_LINK_HANDLER(h);
        if (setjmp(h.jmp) == 0) {
            uint64_t _t0 = curry_timings_enabled ? profiling_now_ns() : 0;
            val_t cl     = compiler_compile(expr);
            if (curry_timings_enabled) {
                uint64_t _t1 = profiling_now_ns();
                curry_timing_compile_ns += _t1 - _t0;
                _t0 = _t1;
            }
            val_t result = vm_run(as_bcclosure(cl), 0);
            if (curry_timings_enabled)
                curry_timing_execute_ns += profiling_now_ns() - _t0;
            CTL_UNLINK_HANDLER(h);
            if (print) print_result(result);
        } else {
            CTL_UNLINK_HANDLER(h);
            jit_depth_restore(h.saved_jit_depth);
            vm_reset();
            print_scheme_error(h.exn);
        }
    }
}

static void repl(void) {
    fprintf(stdout, "%s", BANNER);
    fflush(stdout);

#ifdef HAVE_READLINE
    /* On a terminal only: GNU readline writes its prompt and echoes the input
     * to stdout even when stdin is a pipe (#653). */
    if (isatty(fileno(stdin))) {
        rl_load_history();
        while (1) {
            char *input = rl_read_expr();
            if (!input) { fprintf(stdout, "\n"); break; }  /* EOF */
            uint32_t len = (uint32_t)strlen(input);
            val_t port = port_open_input_string(input, len);
            free(input);
            eval_port_exprs(port, true);
        }
        rl_save_history();
        return;
    }
#endif
    if (isatty(fileno(stdin))) { fputs("> ", stdout); fflush(stdout); }
    eval_port_exprs(PORT_STDIN, true);
    if (isatty(fileno(stdin))) fprintf(stdout, "\n");
}

/* ---- Compile-time execution filter ---- */

/* Returns true for forms that must be RUN (not just compiled) during -c
   compilation because they affect the macro/import environment for
   subsequent forms in the same -c session — e.g. so a later top-level use
   of a macro defined earlier in the same file sees it.

   Note this is about running the compiled BYTECODE; it doesn't gate
   whether -c's "without executing" guarantee holds for macro-related
   forms in general. It never fully has: compiling ANY macro use site
   already evaluates that macro's transformer procedure (via apply()) at
   compile time, -c included — that's inherent to how syntax-rules/macro
   expansion works in any Scheme, not something -c can opt out of. compiler.c's
   compile_define_syntax/compile_let_syntax extend this the same way for
   macro DEFINITION (not just use): a define-syntax/let-syntax/letrec-syntax
   form's transformer-expr is evaluated during compilation regardless of -c,
   so a pathological transformer-expr with an observable side effect (I/O, a
   counter, etc.) runs once per compile even under -c. This is a pre-existing
   characteristic of compiling this language, not a gap this filter is meant
   to close — Curry source is fully trusted, comparable to any Scheme eval. */
static bool affects_compile_env(val_t form) {
    check_c_stack_depth("read");
    if (!vis_pair(form)) return false;
    val_t head = vcar(form);
    if (head == S_IMPORT || head == S_DEFINE_SYNTAX) return true;
    if (head == S_BEGIN) {
        val_t rest = vcdr(form);
        while (vis_pair(rest)) {
            if (affects_compile_env(vcar(rest))) return true;
            rest = vcdr(rest);
        }
    }
    return false;
}

/* ---- Usage ---- */

/* Timed scm_read wrapper — for call sites (like the cache-miss script-load
 * loop below) where the read happens inline in a while-condition and can't
 * be bracketed with explicit before/after timestamps without restructuring
 * the loop. A read that itself raises (longjmp) skips the accumulator add,
 * same as any other error path — harmless, just under-counts that one call. */
static val_t timed_scm_read(val_t port) {
    uint64_t t0 = curry_timings_enabled ? profiling_now_ns() : 0;
    val_t v = scm_read_source(port);
    if (curry_timings_enabled) curry_timing_read_ns += profiling_now_ns() - t0;
    return v;
}

/* Pending .scc write, flushed via atexit — see write_pending_scc_atexit.
 * g_pending_scc_armed (true) means "everything compiled into
 * g_pending_scc_chunks[0..g_pending_scc_n) so far is safe to cache". */
static SccKey       g_pending_scc_key    = { NULL, 0, false };  /* #589 */
static bool         g_pending_scc_armed  = false;
static Chunk      **g_pending_scc_chunks = NULL;
static int          g_pending_scc_n      = 0;

/* Same root cause as the --timings/atexit fix above, for the same class of
 * program: the positional-script-file cache-miss loop (below) only calls
 * scc_write() once, AFTER its while loop returns — but vm_run() on a form
 * that never returns to its caller (e.g. (curry qt6)'s run-event-loop,
 * which calls exit(3) itself once the Qt event loop returns, deep inside
 * vm_run()) means that line is never reached, so a GUI script's .scc cache
 * was never written on ANY run — always a full MISS, defeating the entire
 * point of the transparent cache for exactly the class of program (slow
 * GUI startup) that benefits from it most.
 *
 * Fixed the same way: register this via atexit() once, and have the loop
 * arm it incrementally as each chunk is appended (which happens BEFORE
 * that chunk's vm_run() — see the loop below — so by the time a
 * never-returning vm_run() runs, the chunks compiled so far, including the
 * current one, are already recorded here and safe to cache exactly as they
 * are). The loop clears g_pending_scc_armed after its own explicit
 * end-of-loop scc_write() to avoid writing the file twice on a normal
 * exit; the error handler for this whole block also clears it, so a
 * genuine compile/runtime error never leaves behind a partial cache that a
 * later unchanged-content run would wrongly treat as a complete, valid
 * HIT (silently truncating execution to whatever compiled before the
 * error). */
static void write_pending_scc_atexit(void) {
    if (g_pending_scc_armed)
        scc_write_key(&g_pending_scc_key, g_pending_scc_chunks, g_pending_scc_n);
}

/* --sample-profile / --sample-collapsed: sample from the moment the option is
 * seen (so a later -e or script is covered) and report when the process exits,
 * by any route, as --timings does. */
static const char *g_sample_collapsed_path;
static bool g_sample_cli;   /* started by an option, not by the program */
static pid_t g_sample_pid;  /* a forked child must not print the parent's report */

static void sample_profile_atexit(void) {
    if (!g_sample_cli || getpid() != g_sample_pid) return;
    sampler_stop();   /* a no-op if the program already stopped it */
    sampler_print_report(stderr, 25);
    if (g_sample_collapsed_path && !sampler_write_collapsed(g_sample_collapsed_path))
        fprintf(stderr, "curry: cannot write %s\n", g_sample_collapsed_path);
}

static void start_sample_profile(const char *collapsed_path) {
    if (collapsed_path) g_sample_collapsed_path = collapsed_path;
    if (g_sample_cli) return;
    if (!sampler_start(SAMPLER_DEFAULT_MS)) {
        fprintf(stderr, "curry: cannot start the sampling profiler\n");
        return;
    }
    g_sample_cli = true;
    g_sample_pid = getpid();
    atexit(sample_profile_atexit);
}

static void usage(const char *argv0) {
    fprintf(stderr,
        "Usage: %s [options] [script.scm] [args...]\n"
        "  -e EXPR           Evaluate expression\n"
        "  -l FILE           Load file\n"
        "  -c FILE           Compile FILE to .scc bytecode without executing\n"
        "  -o OUT            Output path for -c (default: FILE with .scc extension)\n"
        "  -x                Make -c output executable (shebang + chmod +x)\n"
        "  -i                Force interactive REPL after loading scripts\n"
        "  -b SPEC           Set a debugger breakpoint before running (function\n"
        "                    name or file:line; repeatable)\n"
        "  -v                Print version\n"
        "  -V                Print version info in SRFI-176 LOSE format\n"
        "  --gc own          Accepted for compatibility; own is the only collector\n"
        "  --gc-max-heap N   Limit GC heap (suffixes K/M/G, e.g. 256M; 0 = unlimited)\n"
        "  --timings         Print a read/expand/compile/execute pipeline timing\n"
        "                    report to stderr on exit\n"
        "  --sample-profile  Sample the Scheme call stacks while running and print\n"
        "                    the busiest procedures to stderr on exit\n"
        "  --sample-collapsed FILE\n"
        "                    Also write the sampled stacks to FILE for flamegraph.pl\n"
        "                    or speedscope (implies --sample-profile)\n"
        "  --clear-cache     Delete any existing .scc cache for the script being\n"
        "                    run (in ~/.cache/curry) before compiling,\n"
        "                    forcing a fresh compile instead of a stale cache hit;\n"
        "                    the libraries it imports are compiled again too\n"
        "  --list-globals    Print every name in the global environment at start-up,\n"
        "                    one \"name<TAB>kind\" line each (kind: procedure,\n"
        "                    syntax or value), and exit\n",
        argv0);
}

/* --list-globals: every binding of the global environment as the runtime has
 * it after start-up (builtins, core.scm, Akkadian aliases), one
 * "name<TAB>kind" line each, in the frame's order. tools/gen-editor-syntax.py
 * reads this instead of searching the C sources for registrations (#850). */
static void list_globals(FILE *out) {
    val_t *syms, *vals;
    uint32_t n = frame_snapshot_bindings(as_env(GLOBAL_ENV), &syms, &vals);
    for (uint32_t i = 0; i < n; i++) {
        val_t v = vals[i];
        const char *kind = vis_syntax(v) ? "syntax"
                         : (vis_proc(v) || vis_bcclosure(v) || vis_param(v)) ? "procedure"
                         : "value";
        fprintf(out, "%s\t%s\n", sym_cstr(syms[i]), kind);
    }
}

/* Parse a size string like "256M", "1G", "512K", or a plain integer (bytes). */
static val_t prim_command_line(int ac, val_t *av, void *ud) {
    (void)ac; (void)av;
    return (val_t)(uintptr_t)ud;
}

static size_t parse_size(const char *s) {
    char *end;
    unsigned long long v = strtoull(s, &end, 10);
    if      (*end == 'K' || *end == 'k') v *= 1024ULL;
    else if (*end == 'M' || *end == 'm') v *= 1024ULL * 1024;
    else if (*end == 'G' || *end == 'g') v *= 1024ULL * 1024 * 1024;
    return (size_t)v;
}

/* ---- Entry point ---- */

static int curry_main(int argc, char **argv) {
    /* Register once, unconditionally: curry_timings_report() itself checks
     * curry_timings_enabled at the time it actually runs, so it's harmless
     * to register before that flag is even parsed below. atexit — rather
     * than explicit calls at the end of main() and the REPL's ,quit — is
     * what makes this correct for paths that skip main()'s normal return
     * entirely: e.g. (curry qt6)'s run-event-loop calls C's exit(3) itself
     * once the Qt event loop returns (qt6.cpp), deep inside vm_run(), long
     * before control would ever get back to the end of main(). exit(3)
     * (unlike _exit(2)) always runs atexit handlers, so this is the one
     * place a hook can catch every exit path uniformly. */
    atexit(curry_timings_report);
    atexit(write_pending_scc_atexit);   /* see write_pending_scc_atexit above */

    curry_runtime_init();

    bool interactive = false;
    bool ran_something = false;
    const char *compile_file = NULL;
    const char *compile_out  = NULL;
    bool compile_executable  = false;
    bool clear_cache_flag    = false;

    static const struct option long_opts[] = {
        { "version",      no_argument,       NULL, 'v' },
        { "help",         no_argument,       NULL, 'h' },
        { "gc-max-heap",  required_argument, NULL, 'G' },
        { "gc",              required_argument, NULL, 0   },
        { "gc-nursery-size", required_argument, NULL, 0   },  /* removed; error */
        { "timings",         no_argument,       NULL, 0   },
        { "sample-profile",  no_argument,       NULL, 0   },
        { "sample-collapsed", required_argument, NULL, 0  },
        { "clear-cache",     no_argument,       NULL, 0   },
        { "list-globals",    no_argument,       NULL, 0   },
        { NULL, 0, NULL, 0 }
    };

    int opt;
    int long_idx;

    /* First pass: check --gc before any option runs (-e/-l run as soon as
     * the main pass reaches them). The generational backend was removed
     * (issues #226, #285, #286) and Boehm GC in 2.0; say so instead of
     * silently running with the own collector, so scripts that asked for
     * either notice. Same getopt_long call as
     * the main pass, so option clusters, abbreviations and "--" are parsed
     * identically; errors for other options are left to the main pass. */
    opterr = 0;
    while ((opt = getopt_long(argc, argv, "+e:l:c:o:b:ixvhVG:", long_opts, &long_idx)) != -1) {
        if (opt != 0) continue;
        const char *built_gc = "own";
        if (!strcmp(long_opts[long_idx].name, "gc") && strcmp(optarg, built_gc) != 0) {
            fprintf(stderr,
                "curry: GC backend '%s' is not available; curry has only "
                "its own collector ('%s') since 2.0\n",
                optarg, built_gc);
            return 1;
        }
        if (!strcmp(long_opts[long_idx].name, "gc-nursery-size")) {
            fprintf(stderr,
                "curry: --gc-nursery-size was removed together with the "
                "generational GC backend\n");
            return 1;
        }
    }
    opterr = 1;
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    optreset = 1;
    optind = 1;
#else
    optind = 0;   /* glibc: 0 forces a full reinitialisation */
#endif

    /* '+' prefix: stop at first non-option so script args aren't consumed */
    while ((opt = getopt_long(argc, argv, "+e:l:c:o:b:ixvhVG:", long_opts, &long_idx)) != -1) {
        switch (opt) {
        case 0:
            /* long option with no short form */
            if (!strcmp(long_opts[long_idx].name, "timings"))
                curry_timings_enabled = true;
            else if (!strcmp(long_opts[long_idx].name, "sample-profile"))
                start_sample_profile(NULL);
            else if (!strcmp(long_opts[long_idx].name, "sample-collapsed"))
                start_sample_profile(optarg);
            else if (!strcmp(long_opts[long_idx].name, "clear-cache")) {
                clear_cache_flag = true;
                scc_lib_skip_reads();   /* and the libraries it imports compile again */
            }
            else if (!strcmp(long_opts[long_idx].name, "list-globals")) {
                list_globals(stdout);
                return 0;
            }
            break;   /* --gc / --gc-nursery-size: checked in the first pass */
        case 'v':
            printf("Curry Scheme %s (R7RS)" LLVM_TAG FFI_TAG "\n", CURRY_VERSION);
            return 0;
        case 'V':
            /* SRFI-176: the same list (version-alist) returns, in LOSE
             * format. The runtime is already initialised above. */
            curry_version_print_lose(stdout);
            return 0;
        case 'h':
            usage(argv[0]); return 0;
        case 'G':
            gc_set_max_heap(parse_size(optarg)); break;
        case 'i':
            interactive = true; break;
        case 'b':
            if (vm_debug_break_add(optarg) < 0) {
                fprintf(stderr, "Error: bad breakpoint spec: %s\n", optarg);
                return 1;
            }
            break;
        case 'x':
            compile_executable = true; break;
        case 'o':
            compile_out = optarg; break;
        case 'c':
            compile_file = optarg; break;
        case 'e': {
            compiler_set_source_name("<expr>");
            val_t str_port = port_open_input_string(optarg, (uint32_t)strlen(optarg));
            val_t last = V_VOID;
            for (;;) {
                val_t expr;
                ExnHandler h;
                h.handler_proc = V_FALSE; CTL_LINK_HANDLER(h);
                uint64_t _read_t0 = curry_timings_enabled ? profiling_now_ns() : 0;
                if (setjmp(h.jmp) == 0) {
                    expr = scm_read_source(str_port);
                    CTL_UNLINK_HANDLER(h);
                    if (curry_timings_enabled)
                        curry_timing_read_ns += profiling_now_ns() - _read_t0;
                }
                else {
                    /* #535: a read error is reported and fails the run, like
                     * the same text in a script file (it used to end the loop
                     * silently and exit 0). */
                    CTL_UNLINK_HANDLER(h);
                    print_scheme_error(h.exn);
                    return 1;
                }
                if (vis_eof(expr)) { break; }
                h.saved_jit_depth = jit_depth_save();
                h.handler_proc = V_FALSE; CTL_LINK_HANDLER(h);
                if (setjmp(h.jmp) == 0) {
                    uint64_t _t0 = curry_timings_enabled ? profiling_now_ns() : 0;
                    val_t cl = compiler_compile(expr);
                    if (curry_timings_enabled) {
                        uint64_t _t1 = profiling_now_ns();
                        curry_timing_compile_ns += _t1 - _t0;
                        _t0 = _t1;
                    }
                    last = vm_run(as_bcclosure(cl), 0);
                    if (curry_timings_enabled)
                        curry_timing_execute_ns += profiling_now_ns() - _t0;
                    CTL_UNLINK_HANDLER(h);
                } else {
                    CTL_UNLINK_HANDLER(h);
                    jit_depth_restore(h.saved_jit_depth);
                    vm_reset();
                    print_scheme_error(h.exn);
                    return 1;
                }
            }
            print_result(last);
            ran_something = true;
            break;
        }
        case 'l': {
            ExnHandler h;
            h.saved_jit_depth = jit_depth_save();
            h.handler_proc = V_FALSE; CTL_LINK_HANDLER(h);
            if (setjmp(h.jmp) == 0) { scm_load(optarg, GLOBAL_ENV); CTL_UNLINK_HANDLER(h); }
            else {
                CTL_UNLINK_HANDLER(h);
                jit_depth_restore(h.saved_jit_depth);
                /* #540: the message, not #<error> */
                fflush(stdout);
                fprintf(stderr, "Error loading %s:\n", optarg);
                print_scheme_error(h.exn); return 1;
            }
            ran_something = true;
            break;
        }
        default:
            usage(argv[0]); return 1;
        }
    }

    /* Run pending compilation (-c, with optional -o and -x) */
    if (compile_file) {
        val_t port = port_open_file(compile_file, PORT_INPUT);
        if (vis_false(port)) {
            fprintf(stderr, "Error: cannot open file: %s\n", compile_file);
            return 1;
        }
        int cap = 64;
        Chunk **chunks = gc_alloc((size_t)cap * sizeof(Chunk *));
        int n_chunks = 0;
        compiler_set_source_name(compile_file);
        ExnHandler h;
        h.saved_jit_depth = jit_depth_save();
        h.handler_proc = V_FALSE; CTL_LINK_HANDLER(h);
        if (setjmp(h.jmp) == 0) {
            val_t v;
            while (!vis_eof((v = timed_scm_read(port)))) {
                uint64_t _t0 = curry_timings_enabled ? profiling_now_ns() : 0;
                val_t cl = compiler_compile(v);
                if (curry_timings_enabled) {
                    uint64_t _t1 = profiling_now_ns();
                    curry_timing_compile_ns += _t1 - _t0;
                    _t0 = _t1;
                }
                BcClosure *bc = as_bcclosure(cl);
                if (n_chunks == cap) {
                    cap *= 2;
                    chunks = gc_realloc(chunks, (size_t)cap * sizeof(Chunk *));
                }
                chunks[n_chunks++] = bc->chunk;
                if (affects_compile_env(v)) {
                    vm_run(bc, 0);
                    if (curry_timings_enabled)
                        curry_timing_execute_ns += profiling_now_ns() - _t0;
                }
            }
            CTL_UNLINK_HANDLER(h);
        } else {
            CTL_UNLINK_HANDLER(h);
            jit_depth_restore(h.saved_jit_depth);
            vm_reset();
            print_scheme_error(h.exn);
            return 1;
        }
        bool labelled = as_port(port)->flags & PORT_HAS_LABELS;
        port_close(port);
        if (labelled) {
            fprintf(stderr, "Error: cannot compile %s: it uses datum labels (#n=), "
                            "which a .scc file does not preserve\n", compile_file);
            return 1;
        }
        if (compile_out) {
            if (!scc_write_to(compile_out, compile_file, chunks, n_chunks, compile_executable)) {
                if (scc_refused_syntax()) {
                    fprintf(stderr, "Error: cannot compile %s: its code holds syntax a .scc file "
                                    "cannot keep (such as a scope of another library's environment, "
                                    "a local macro whose transformer is a procedure, or syntax past "
                                    "the cache's limits)\n", compile_file);
                    return 1;
                }
                if (scc_refused_gensym()) {
                    fprintf(stderr, "Error: cannot compile %s: its code holds a symbol made by "
                                    "gensym, which a .scc file cannot keep\n", compile_file);
                    return 1;
                }
                fprintf(stderr, "Error: cannot write %s\n", compile_out);
                return 1;
            }
            fprintf(stderr, "Compiled %s -> %s (%d chunk%s)\n",
                    compile_file, compile_out, n_chunks, n_chunks == 1 ? "" : "s");
        } else {
            if (!scc_write_beside(compile_file, chunks, n_chunks)) {
                if (scc_refused_syntax()) {
                    fprintf(stderr, "Error: cannot compile %s: its code holds syntax a .scc file "
                                    "cannot keep (such as a scope of another library's environment, "
                                    "a local macro whose transformer is a procedure, or syntax past "
                                    "the cache's limits)\n", compile_file);
                    return 1;
                }
                if (scc_refused_gensym()) {
                    fprintf(stderr, "Error: cannot compile %s: its code holds a symbol made by "
                                    "gensym, which a .scc file cannot keep\n", compile_file);
                    return 1;
                }
                fprintf(stderr, "Error: cannot write the bytecode file beside %s\n", compile_file);
                return 1;
            }
            fprintf(stderr, "Compiled %s (%d chunk%s)\n",
                    compile_file, n_chunks, n_chunks == 1 ? "" : "s");
        }
        ran_something = true;
    }

    /* Positional argument: script file (first non-option) */
    if (optind < argc) {
        int i = optind;
        val_t cmd_line = V_NIL;
        for (int j = argc-1; j >= i; j--)
            cmd_line = scm_cons(scm_symbol_to_string(sym_intern_cstr(argv[j])), cmd_line);
        modules_define_core(sym_intern_cstr("command-line-args"), cmd_line);
        Primitive *cmd_prim = CURRY_NEW(Primitive);
        cmd_prim->hdr.type = T_PRIMITIVE; cmd_prim->hdr.flags = 0;
        cmd_prim->name = "command-line"; cmd_prim->min_args = 0; cmd_prim->max_args = 0;
        cmd_prim->fn = prim_command_line; cmd_prim->ud = (void *)(uintptr_t)cmd_line;
        modules_define_core(sym_intern_cstr("command-line"), vptr(cmd_prim));

        ExnHandler h;
        h.saved_jit_depth = jit_depth_save();
        h.handler_proc = V_FALSE; CTL_LINK_HANDLER(h);
        if (setjmp(h.jmp) == 0) {
            /* So a top-level script's own (load "relative/path.scm")
             * resolves against the script's own directory, not the
             * process's cwd -- see scm_load's header comment in
             * runtime.c. A failure anywhere in this branch falls through
             * to the setjmp else-branch below, which prints the error
             * and exits the process (return 1) rather than continuing,
             * so this doesn't need SCM_PROTECT-style release-then-
             * reraise on the exceptional path the way scm_load/
             * load_scheme_module do -- there's no "later, unrelated
             * load" left in this process for a leaked mark to corrupt. */
            int load_dir_script_mark = load_dir_mark();
            load_push_dir(argv[i]);
            Chunk **chunks = NULL;
            int n_chunks = 0;
            size_t arglen = strlen(argv[i]);
            bool is_scc = arglen > 4 && strcmp(argv[i] + arglen - 4, ".scc") == 0;
            /* Also detect bytecode by magic bytes (supports -o with no .scc ext).
               Only probe regular files — pipes/FDs (e.g. process substitution)
               cannot be re-read after probing. */
            if (!is_scc) {
                struct stat _st;
                if (stat(argv[i], &_st) == 0 && S_ISREG(_st.st_mode)) {
                    FILE *probe = fopen(argv[i], "rb");
                    if (probe) {
                        char buf[24]; int c;
                        int n = 0;
                        int c1 = fgetc(probe), c2 = fgetc(probe);
                        if (c1 == '#' && c2 == '!')
                            while ((c = fgetc(probe)) != EOF && c != '\n') {}
                        else { buf[n++] = (char)c1; if (c2 != EOF) buf[n++] = (char)c2; }
                        n += (int)fread(buf + n, 1, (size_t)(7 - n), probe);
                        if (n >= 7 && memcmp(buf, "CURRYBC", 7) == 0) is_scc = true;
                        fclose(probe);
                    }
                }
            }
            /* --clear-cache: discard any existing cache for this script
             * before deciding HIT or MISS, so a stale .scc (e.g. left
             * behind by a curry build with a different bytecode format
             * mid-development -- see scc_clear's own comment) is never
             * consulted, and the run below always recompiles fresh and
             * rewrites it. No-op when the positional argument is itself a
             * .scc file (is_scc): there is no separate cache to clear in
             * that case, the file *is* the thing being run. */
            if (clear_cache_flag && !is_scc)
                scc_clear(argv[i]);
            if (is_scc) {
                /* Direct .scc run — no source file, skip mtime check.
                   .scc caching doesn't persist source_name (see scc.c), so
                   stamp it post-load for backtraces; argv[] outlives the run. */
                if (!scc_load_direct(argv[i], &chunks, &n_chunks)) {
                    fprintf(stderr, "Error: cannot load bytecode file: %s\n", argv[i]);
                    CTL_UNLINK_HANDLER(h);
                    return 1;
                }
                for (int k = 0; k < n_chunks; k++)
                    chunk_set_source_name_recursive(chunks[k], argv[i]);
                uint64_t _exec_t0 = curry_timings_enabled ? profiling_now_ns() : 0;
                for (int k = 0; k < n_chunks; k++)
                    vm_run(vm_make_closure(chunks[k], 0), 0);
                if (curry_timings_enabled)
                    curry_timing_execute_ns += profiling_now_ns() - _exec_t0;
            } else if (scc_load(argv[i], &chunks, &n_chunks)) {
                /* Cache hit: run each chunk in order */
                curry_timings_cache_checked = true;
                curry_timings_cache_hit     = true;
                for (int k = 0; k < n_chunks; k++)
                    chunk_set_source_name_recursive(chunks[k], argv[i]);
                uint64_t _exec_t0 = curry_timings_enabled ? profiling_now_ns() : 0;
                for (int k = 0; k < n_chunks; k++)
                    vm_run(vm_make_closure(chunks[k], 0), 0);
                if (curry_timings_enabled)
                    curry_timing_execute_ns += profiling_now_ns() - _exec_t0;
            } else {
                /* Cache miss: compile one form at a time (preserves macro semantics),
                   collect chunks, write cache; each form is run as compiled */
                curry_timings_cache_checked = true;
                curry_timings_cache_hit     = false;
                compiler_set_source_name(argv[i]);
                /* #589: the cache path and source hash are fixed now, before
                 * the script can change directory or edit itself. */
                g_pending_scc_key = scc_key(argv[i]);
                val_t port = port_open_file(argv[i], PORT_INPUT);
                if (vis_false(port)) {
                    fprintf(stderr, "Error: cannot open file: %s\n", argv[i]);
                    return 1;
                }
                int cap = 64;
                chunks = gc_alloc((size_t)cap * sizeof(Chunk *));
                val_t v;
                while (!vis_eof((v = timed_scm_read(port)))) {
                    uint64_t _t0 = curry_timings_enabled ? profiling_now_ns() : 0;
                    val_t cl = compiler_compile(v);
                    if (curry_timings_enabled) {
                        uint64_t _t1 = profiling_now_ns();
                        curry_timing_compile_ns += _t1 - _t0;
                        _t0 = _t1;
                    }
                    BcClosure *bc = as_bcclosure(cl);
                    if (n_chunks == cap) {
                        cap *= 2;
                        chunks = gc_realloc(chunks, (size_t)cap * sizeof(Chunk *));
                    }
                    chunks[n_chunks++] = bc->chunk;
                    /* Arm the atexit fallback with everything compiled so
                     * far, INCLUDING this chunk, before running it — see
                     * write_pending_scc_atexit: vm_run may never return. */
                    /* Not cached if it used datum labels: .scc does not keep
                     * shared structure, so eq? would differ from the cache. */
                    g_pending_scc_armed  = !(as_port(port)->flags & PORT_HAS_LABELS)
                                        && !compiler_included_file();   /* the included file may change */
                    g_pending_scc_chunks = chunks;
                    g_pending_scc_n      = n_chunks;
                    vm_run(bc, 0);
                    if (curry_timings_enabled)
                        curry_timing_execute_ns += profiling_now_ns() - _t0;
                }
                if (!(as_port(port)->flags & PORT_HAS_LABELS) && !compiler_included_file())
                    scc_write_key(&g_pending_scc_key, chunks, n_chunks);
                port_close(port);
                g_pending_scc_armed = false;   /* already written — don't also write at exit */
            }
            load_dir_release(load_dir_script_mark);
            CTL_UNLINK_HANDLER(h);
        } else {
            CTL_UNLINK_HANDLER(h);
            jit_depth_restore(h.saved_jit_depth);
            vm_reset();
            print_scheme_error(h.exn);
            /* A genuine compile/runtime error must not leave behind a
             * partial cache: a later unchanged-content run would treat it
             * as a complete, valid HIT and silently truncate execution to
             * whatever compiled before the error. */
            g_pending_scc_armed = false;
            return 1;
        }
        ran_something = true;
    }

    if (!ran_something || interactive) {
        repl();
    }
    return 0;   /* runs the atexit(curry_timings_report) hook */
}

int main(int argc, char **argv) {
    scc_init();   /* the cache's folder, from HOME as it is now */
    int rc = curry_main(argc, argv);
    curry_prepare_exit();   /* #547: before exit() destroys LLVM's globals */
    return rc;
}
