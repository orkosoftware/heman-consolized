// Guest address space (4 GiB reserved host region) and guest heap allocator.
#include "rt.h"
#include <mutex>
#include <map>
#include <cstdarg>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace mem {
u8* base = nullptr;

#ifdef HEMAN_HOST32
u32 STATIC_BASE, THUNK_BASE, ELF_BASE, HEAP_BASE, HEAP_END;
#endif

static std::mutex g_commit_mtx;
static std::vector<std::pair<u32, u64>> g_committed;  // [start, end)

#ifdef HEMAN_HOST32
static u32 g_static_top, g_brk, g_committed_top;
bool init() {
    // one block for our small data, the thunks and the game's program (it holds code, and hooks are written into it)
    const u32 n = STATIC_SIZE + THUNK_SIZE + ELF_SIZE;
#ifdef _WIN32
    void* p = VirtualAlloc(nullptr, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p) return false;
#else
    void* p = mmap(nullptr, n, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return false;
#endif
    STATIC_BASE = (u32)(uintptr_t)p;
    THUNK_BASE = STATIC_BASE + STATIC_SIZE;
    ELF_BASE = THUNK_BASE + THUNK_SIZE;
    g_static_top = STATIC_BASE;
    // the game's heap: address space only; memory is taken 16 MB at a time as needed
    for (u32 mb : {768, 640, 512, 384, 256, 192}) {
#ifdef _WIN32
        p = VirtualAlloc(nullptr, (size_t)mb << 20, MEM_RESERVE, PAGE_NOACCESS);
        if (!p) continue;
#else
        // a little extra, to start on a 64 KB step: commit() rounds down to 16 KB, and must not reach below our block
        p = mmap(nullptr, ((size_t)mb << 20) + 0x10000, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) continue;
#endif
        g_brk = g_committed_top = HEAP_BASE = ((u32)(uintptr_t)p + 0xFFFF) & ~0xFFFFu;
        HEAP_END = HEAP_BASE + (mb << 20);
        log_info("32-bit system: program at %08x, heap %u MB at %08x", ELF_BASE, mb, HEAP_BASE);
        return true;
    }
    return false;
}
#else
static u64 g_reserved = 0x100000000ull;
bool init() {
#ifdef _WIN32
    base = (u8*)VirtualAlloc(nullptr, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS);
#else
    // Address space only. iOS may not give an app all of it; the game itself needs far less.
    for (u64 size : {0x100000000ull, 0x80000000ull, 0x50000000ull}) {
        void* p = mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) continue;
        base = (u8*)p;
        if (size != 0x100000000ull) log_info("address space: %u MB", (u32)(size >> 20));
        g_reserved = size;
        break;
    }
#endif
    if (!base) return false;
    commit(STATIC_BASE, STATIC_SIZE);
    commit(THUNK_BASE, THUNK_SIZE);
    return true;
}
#endif

void commit(u32 addr, u32 size) {
#ifdef HEMAN_MOBILE
    constexpr u32 PAGE = 0x4000;  // newer phones have 16 KB pages
#else
    constexpr u32 PAGE = 0x1000;
#endif
    u32 start = addr & ~(PAGE - 1);
    u64 end = ((u64)addr + size + PAGE - 1) & ~(u64)(PAGE - 1);
#ifdef _WIN32
    if (!VirtualAlloc(base + start, (size_t)(end - start), MEM_COMMIT, PAGE_READWRITE))
        fatal("commit failed %08x+%x", addr, size);
#else
#ifdef HEMAN_HOST32
    if (addr >= STATIC_BASE && addr < ELF_BASE + ELF_SIZE) {  // usable from the start
        if (addr + size > ELF_BASE + ELF_SIZE) fatal("the game's program is too big: %x", size);
        return;
    }
#endif
    if (mprotect(base + start, (size_t)(end - start), PROT_READ | PROT_WRITE) != 0)
        fatal("commit failed %08x+%x", addr, size);
#endif
    std::lock_guard<std::mutex> lk(g_commit_mtx);
    g_committed.push_back({start, end});
}

bool valid(u32 addr, u32 size) {
    std::lock_guard<std::mutex> lk(g_commit_mtx);
    for (auto& r : g_committed)
        if (addr >= r.first && (u64)addr + size <= r.second) return true;
    return false;
}

// ---------------------------------------------------------------- static area
static std::mutex g_static_mtx;
#ifndef HEMAN_HOST32
static u32 g_static_top = STATIC_BASE;
#endif

u32 static_alloc(u32 size, u32 align) {
    std::lock_guard<std::mutex> lk(g_static_mtx);
    g_static_top = (g_static_top + align - 1) & ~(align - 1);
    u32 a = g_static_top;
    g_static_top += size;
    if (g_static_top > STATIC_BASE + STATIC_SIZE) fatal("static area exhausted");
    memset(base + a, 0, size);
    return a;
}
u32 static_str(const char* s) {
    u32 n = (u32)strlen(s) + 1;
    u32 a = static_alloc(n, 1);
    memcpy(base + a, s, n);
    return a;
}

// ---------------------------------------------------------------- heap
// Block layout: [u32 capacity][u32 magic] payload...  (payload 8-byte aligned)
// Small blocks (<= 2048) live in segregated free lists (16-byte classes).
// Larger blocks use best-fit over a coalescing free map.
static std::mutex g_heap_mtx;
#ifndef HEMAN_HOST32
static u32 g_brk = HEAP_BASE;
static u32 g_committed_top = HEAP_BASE;
#endif
constexpr u32 MAGIC_USED = 0xA110CA7E;
constexpr u32 MAGIC_FREE = 0xF7EEF7EE;
constexpr u32 SMALL_MAX = 2048;
static std::vector<u32> g_small[SMALL_MAX / 16 + 1];
static std::map<u32, u32> g_free_by_addr;           // block addr -> total size
static std::multimap<u32, u32> g_free_by_size;      // total size -> block addr

static u32 bump(u32 total) {
    u32 a = g_brk;
#ifndef HEMAN_HOST32
    if ((u64)a + total + 16 * 1024 * 1024 > g_reserved) fatal("guest heap exhausted");
#endif
    if ((u64)a + total > HEAP_END) fatal("guest heap exhausted");
    g_brk += total;
    while (g_brk > g_committed_top) {
        if (g_verbose) log_info("[heap] %u MB", (g_committed_top - HEAP_BASE) / 1048576 + 16);
        commit(g_committed_top, 16 * 1024 * 1024);
        g_committed_top += 16 * 1024 * 1024;
    }
    return a;
}

static void large_remove(u32 a, u32 sz) {
    g_free_by_addr.erase(a);
    auto range = g_free_by_size.equal_range(sz);
    for (auto it = range.first; it != range.second; ++it)
        if (it->second == a) { g_free_by_size.erase(it); break; }
}
static void large_insert(u32 a, u32 sz) {
    // coalesce with neighbours
    auto next = g_free_by_addr.find(a + sz);
    if (next != g_free_by_addr.end()) { u32 nsz = next->second; large_remove(a + sz, nsz); sz += nsz; }
    auto it = g_free_by_addr.lower_bound(a);
    if (it != g_free_by_addr.begin()) {
        --it;
        if (it->first + it->second == a) { u32 pa = it->first, psz = it->second; large_remove(pa, psz); a = pa; sz += psz; }
    }
    g_free_by_addr[a] = sz;
    g_free_by_size.insert({sz, a});
}

u32 malloc(u32 size) {
    if (size == 0) size = 1;
    std::lock_guard<std::mutex> lk(g_heap_mtx);
    u32 blk;
    u32 cap;
    if (size <= SMALL_MAX) {
        cap = (size + 15) & ~15u;
        auto& fl = g_small[cap / 16];
        if (!fl.empty()) { blk = fl.back(); fl.pop_back(); }
        else blk = bump(cap + 8);
    } else {
        cap = (size + 63) & ~63u;
        u32 total = cap + 8;
        auto it = g_free_by_size.lower_bound(total);
        if (it != g_free_by_size.end()) {
            u32 a = it->second, sz = it->first;
            large_remove(a, sz);
            if (sz - total >= 4096) large_insert(a + total, sz - total);
            else cap = sz - 8;
            blk = a;
        } else {
            blk = bump(total);
        }
    }
    w32(blk, cap);
    w32(blk + 4, MAGIC_USED);
    return blk + 8;
}

void free(u32 a) {
    if (!a) return;
    std::lock_guard<std::mutex> lk(g_heap_mtx);
    u32 blk = a - 8;
    if (a < HEAP_BASE || a >= g_brk || r32(blk + 4) != MAGIC_USED) {
        log_info("[heap] invalid free %08x", a);
        return;
    }
    u32 cap = r32(blk);
    w32(blk + 4, MAGIC_FREE);
    if (cap <= SMALL_MAX) g_small[cap / 16].push_back(blk);
    else large_insert(blk, cap + 8);
}

u32 usable_size(u32 a) { return a ? r32(a - 8) : 0; }

u32 calloc(u32 n, u32 size) {
    u64 t = (u64)n * size;
    if (t > 0xFFFFFFFFull) return 0;
    u32 a = malloc((u32)t);
    memset(base + a, 0, (size_t)t);
    return a;
}

u32 realloc(u32 a, u32 size) {
    if (!a) return malloc(size);
    if (size == 0) { free(a); return 0; }
    u32 cap = usable_size(a);
    if (size <= cap) return a;
    u32 n = malloc(size);
    memcpy(base + n, base + a, cap);
    free(a);
    return n;
}

u32 strdup(const char* s) {
    u32 n = (u32)strlen(s) + 1;
    u32 a = malloc(n);
    memcpy(base + a, s, n);
    return a;
}
}  // namespace mem
