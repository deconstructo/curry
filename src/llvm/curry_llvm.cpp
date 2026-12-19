/*
 * curry_llvm.cpp — C-callable entry points for the LLVM backend.
 *
 * These functions implement the interface declared in curry_llvm.h and are
 * called from builtins.c / eval.c / vm.c (C code), so they have C linkage.
 */

#include "curry_llvm.h"
#include "jit.h"
#include "bcjit.h"

extern "C" {
#include "../value.h"
#include "../eval.h"
#include "../vm.h"
#include "../object.h"
#include "../gc.h"
#include "../bcjit_rt.h"
}

#include <llvm/IR/LLVMContext.h>
#include <llvm/Support/raw_ostream.h>

#include <stdexcept>
#include <atomic>
#include <mutex>
#include <chrono>
#include <thread>
#include <string>
#include <cstdio>
#include <cstring>
#include <cstdlib>

static std::atomic<bool> g_initialised{false};

/* Serializes add_module + lookup on the LLVM JIT session singleton.
 * The JIT session is not thread-safe for concurrent modifications; all
 * actor threads can race here when a hot closure hits the JIT threshold. */
/* Recursive: if LLVM reports a fatal error and calls exit() while this
 * thread holds the lock, curry_llvm_stop (through the atexit fallback) takes
 * it again instead of deadlocking (#547 review). */
static std::recursive_mutex g_jit_mutex;

/* Threads building IR, outside the lock (#547 review): curry_llvm_stop waits
 * for them, since that work also uses LLVM objects exit() destroys. */
static std::atomic<int> g_codegen{0};

/* IR of the last module compiled, for (curry-llvm-dump-last). Kept only when
 * CURRY_JIT_KEEP_IR is set: printing a module to a string on every compile,
 * under the JIT lock, is not free. */
static std::string g_last_ir;
static bool keep_ir() {
    static const bool keep = getenv("CURRY_JIT_KEEP_IR") != nullptr;
    return keep;
}

extern "C" {

/* #547: exit() runs the destructors of LLVM's own global objects (the pass
 * registry, command-line options) while a detached actor thread may still be
 * compiling with it: a crash (a pure virtual call or a null call in the pass
 * manager) in about half the runs of a short script that leaves an actor
 * compiling under CURRY_JIT=force. curry's own exit paths call
 * curry_llvm_stop (via curry_prepare_exit) before exit() starts: some of
 * LLVM's objects are made lazily during the first compiles, so their
 * destructors run before any atexit handler registered at init. The handler
 * below is only the fallback for an exit() curry does not make itself (Qt's
 * event loop). The JIT session itself is never destroyed (jit.cpp). */
static std::atomic<bool> g_jit_stopped{false};

void curry_llvm_stop(void) {
    if (g_jit_stopped.exchange(true)) return;
    g_jit_mutex.lock();   /* never released: the process is ending */
    /* A thread still building IR finishes that and then blocks on the lock.
     * Bounded, so a stuck thread cannot keep the process from exiting. */
    for (int i = 0; i < 2000 && g_codegen.load() > 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

static void jit_stop_at_exit(void) { curry_llvm_stop(); }

} /* extern "C" */

/* Counts a thread as building IR from construction until leave() (before it
 * takes the lock) or destruction; stopped() is checked after counting, so
 * curry_llvm_stop either sees the count or this thread sees the flag. */
struct CodegenPhase {
    bool in = true;
    CodegenPhase() { g_codegen.fetch_add(1); }
    bool stopped() const { return g_jit_stopped.load(); }
    void leave() { if (in) { g_codegen.fetch_sub(1); in = false; } }
    ~CodegenPhase() { leave(); }
};

extern "C" {

void curry_llvm_init(void) {
    if (g_initialised.exchange(true)) return;
    try {
        curry::JITSession::instance(); /* triggers init */
        atexit(jit_stop_at_exit);
    } catch (const std::exception &e) {
        fprintf(stderr, "[curry-llvm] init failed: %s\n", e.what());
        g_initialised.store(false);
    }
}

void curry_llvm_fini(void) {
    /* LLJIT is destroyed by the singleton dtor. */
}

bool curry_llvm_available(void) {
    return g_initialised.load();
}

void curry_llvm_dump_last(void) {
    std::lock_guard<std::recursive_mutex> lock(g_jit_mutex);
    if (!keep_ir()) { fprintf(stderr, "(the IR is not kept; set CURRY_JIT_KEEP_IR=1)\n"); return; }
    fprintf(stderr, "%s\n", g_last_ir.c_str());
}

static void jit_copy_error(char *errbuf, size_t errlen, const char *msg) {
    if (!errbuf || errlen == 0) return;
    snprintf(errbuf, errlen, "%s", msg);
    /* One line only: LLVM's verifier output has several. */
    if (char *nl = strchr(errbuf, '\n')) *nl = '\0';
    /* The message can hold a symbol name (any UTF-8, cuneiform included).
     * If snprintf cut it in the middle of a multi-byte character, drop the
     * incomplete character: the text becomes a Scheme string. */
    size_t n = strlen(errbuf);
    if (n + 1 == errlen && strlen(msg) > n) {
        size_t i = n;
        while (i > 0 && ((unsigned char)errbuf[i - 1] & 0xC0) == 0x80) --i;  /* continuation bytes */
        if (i > 0 && ((unsigned char)errbuf[i - 1] & 0x80)) {
            unsigned char lead = (unsigned char)errbuf[i - 1];
            size_t need = (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : 4;
            if (n - (i - 1) < need) errbuf[i - 1] = '\0';
        }
    }
}

/* "name (file:line)", for the perf map. */
static std::string chunk_label(const Chunk *c) {
    std::string s = c->name ? c->name : "lambda";
    if (c->source_name) {
        s += std::string(" (") + c->source_name;
        if (c->lines && c->code_len > 0) s += ":" + std::to_string(c->lines[0]);
        s += ")";
    }
    return s;
}

val_t curry_llvm_jit_compile_chunk(void *chunk, char *errbuf, size_t errlen) {
    if (errbuf && errlen) errbuf[0] = '\0';
    if (!g_initialised.load()) {
        jit_copy_error(errbuf, errlen, "LLVM backend not initialised");
        return V_VOID;
    }

    static std::atomic<uint64_t> seq{0};
    std::string fn_name = "curry_bc_" + std::to_string(seq.fetch_add(1));

    CodegenPhase phase;
    if (phase.stopped()) { jit_copy_error(errbuf, errlen, "the process is exiting"); return V_VOID; }
    try {
        auto ctx = curry::JITSession::make_context();
        auto M = curry::bcjit_translate(*ctx, static_cast<const Chunk *>(chunk), fn_name);

        uint64_t addr;
        phase.leave();
        {
            std::lock_guard<std::recursive_mutex> lock(g_jit_mutex);
            if (keep_ir()) {
                g_last_ir.clear();
                llvm::raw_string_ostream s(g_last_ir);
                M->print(s, nullptr);
                s.flush();
            }
            curry::JITSession::instance().add_module(std::move(M), std::move(ctx));
            addr = curry::JITSession::instance().lookup(fn_name);
            curry::JITSession::instance().name_for_profilers(chunk_label(static_cast<const Chunk *>(chunk)));
        }
        /* The function takes its closure as an argument, so one
         * T_JITCLOSURE without captures serves every closure of the chunk. */
        JitClosure *jc = (JitClosure *)gc_alloc_pinned(sizeof(JitClosure));
        jc->hdr.type  = T_JITCLOSURE;
        jc->hdr.flags = JITC_BYTECODE;
        jc->hdr.fwd   = 0;
        jc->fn        = (void *)GC_HIDE_POINTER((void *)(uintptr_t)addr);
        jc->n_caps    = 0;
        return vptr(jc);
    } catch (const std::exception &e) {
        jit_copy_error(errbuf, errlen, e.what());
        return V_VOID;
    } catch (...) {
        jit_copy_error(errbuf, errlen, "unknown error in the bytecode translator");
        return V_VOID;
    }
}

} /* extern "C" */
