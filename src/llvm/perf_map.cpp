/*
 * With CURRY_JIT_PERF_MAP=1, write /tmp/perf-<pid>.map: one line per compiled
 * function, "<start> <size> <name>" with hex numbers. Linux perf reads that
 * file to name samples that fall in code no object file on disk describes.
 *
 * The path is fixed by perf, in a directory anyone can write to, so the file
 * is only used if it is a regular file with one link that we own.
 */

#include "perf_map.h"

#include <llvm/Object/ObjectFile.h>
#include <llvm/Object/SymbolSize.h>

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

using namespace llvm;

namespace curry {

namespace {

/* Both are used only under the JIT lock. */
std::vector<std::pair<std::string, uint64_t>> pending;

FILE *map_file() {
    static FILE *f = nullptr;
    static pid_t owner = 0;
    /* A forked child must not write into its parent's map. */
    if (owner) return owner == getpid() ? f : nullptr;
    owner = getpid();

    char path[64];
    snprintf(path, sizeof path, "/tmp/perf-%ld.map", (long)getpid());
    int fd = open(path, O_WRONLY | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    struct stat st;
    if (fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
            st.st_uid == geteuid() && st.st_nlink == 1 && ftruncate(fd, 0) == 0)
        f = fdopen(fd, "w");
    if (!f) {
        if (fd >= 0) close(fd);
        fprintf(stderr, "[curry-llvm] cannot write %s; no perf map\n", path);
    }
    return f;
}

} /* namespace */

bool perf_map_enabled() {
    static const bool on = [] {
        const char *v = getenv("CURRY_JIT_PERF_MAP");
        return v && strcmp(v, "1") == 0;
    }();
    return on;
}

void perf_map_discard() {
    pending.clear();
}

void perf_map_note_object(MemoryBufferRef buf, char global_prefix) {
    auto obj = object::ObjectFile::createObjectFile(buf);
    if (!obj) { consumeError(obj.takeError()); return; }
    for (const auto &entry : object::computeSymbolSizes(**obj)) {
        const object::SymbolRef &sym = entry.first;
        auto type  = sym.getType();
        auto flags = sym.getFlags();
        auto name  = sym.getName();
        if (!type)  { consumeError(type.takeError());  continue; }
        if (!flags) { consumeError(flags.takeError()); continue; }
        if (!name)  { consumeError(name.takeError());  continue; }
        if (*type != object::SymbolRef::ST_Function ||
                !(*flags & object::SymbolRef::SF_Global) ||
                (*flags & object::SymbolRef::SF_Undefined))
            continue;
        StringRef n = *name;
        if (global_prefix && !n.empty() && n.front() == global_prefix)
            n = n.drop_front();
        pending.emplace_back(n.str(), entry.second);
    }
}

void perf_map_write(const std::string &label,
                    const std::function<uint64_t(const std::string &)> &address) {
    std::vector<std::pair<std::string, uint64_t>> found;
    found.swap(pending);
    FILE *f = map_file();
    if (!f) return;

    /* A Scheme name may hold any character; a newline would forge a line. */
    std::string clean = label;
    for (char &c : clean)
        if ((unsigned char)c < 0x20 || c == 0x7f) c = '?';

    for (const auto &fn : found) {
        /* The suffix tells apart procedures that share a name. */
        uint64_t start;
        /* Profiling must never make a compile fail. */
        try { start = address(fn.first); }
        catch (const std::exception &) { continue; }
        fprintf(f, "%" PRIx64 " %" PRIx64 " scheme:%s [%s]\n",
                start, fn.second, clean.c_str(), fn.first.c_str());
    }
    fflush(f);
}

} /* namespace curry */
