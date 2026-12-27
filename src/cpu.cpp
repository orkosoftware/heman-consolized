// ARM32 guest execution via dynarmic: per-thread JIT stacks, SVC-based HLE thunks.
#if !defined(__arm__) && !defined(HEMAN_ARM_CORE)  // 32-bit ARM devices run the game directly: cpu_native.cpp; 32-bit PCs: cpu_core.cpp
#include "rt.h"
#include <dynarmic/interface/A32/a32.h>
#include <dynarmic/interface/A32/config.h>
#include <dynarmic/interface/exclusive_monitor.h>
#include <mutex>
#include <memory>
#include <atomic>
#include <unordered_map>
#include <cstdarg>

using namespace Dynarmic;

std::vector<HleReg>& hle_registry() { static std::vector<HleReg> r; return r; }
std::vector<DataReg>& data_registry() { static std::vector<DataReg> r; return r; }

namespace cpu {
constexpr u32 SVC_RET = 0xFFFFFF;
constexpr int MAX_PROCESSORS = 256;

struct ThunkInfo { HleFn fn; std::string name; };
static std::vector<ThunkInfo> g_thunks;
static std::mutex g_thunk_mtx;
static std::unordered_map<std::string, u32> g_thunk_by_name;
static u32 g_ret_thunk;
static ExclusiveMonitor* g_monitor;
static std::atomic<int> g_next_proc{0};
static std::atomic<u32> g_next_tid{1000};

struct GuestThread;
struct JitSlot;

struct Callbacks final : A32::UserCallbacks {
    JitSlot* slot;
    explicit Callbacks(JitSlot* s) : slot(s) {}
    [[noreturn]] void bad(u32 a, const char* what);
    u8 MemoryRead8(u32 a) override { if (!mem::valid(a, 1)) bad(a, "read8"); return mem::r8(a); }
    u16 MemoryRead16(u32 a) override { if (!mem::valid(a, 2)) bad(a, "read16"); return mem::r16(a); }
    u32 MemoryRead32(u32 a) override { if (!mem::valid(a, 4)) bad(a, "read32"); return mem::r32(a); }
    u64 MemoryRead64(u32 a) override { if (!mem::valid(a, 8)) bad(a, "read64"); return mem::r64(a); }
    void MemoryWrite8(u32 a, u8 v) override { if (!mem::valid(a, 1)) bad(a, "write8"); mem::w8(a, v); }
    void MemoryWrite16(u32 a, u16 v) override { if (!mem::valid(a, 2)) bad(a, "write16"); mem::w16(a, v); }
    void MemoryWrite32(u32 a, u32 v) override { if (!mem::valid(a, 4)) bad(a, "write32"); mem::w32(a, v); }
    void MemoryWrite64(u32 a, u64 v) override { if (!mem::valid(a, 8)) bad(a, "write64"); mem::w64(a, v); }
    bool MemoryWriteExclusive8(u32 a, u8 v, u8 e) override { return __atomic_compare_exchange_n(mem::p<u8>(a), &e, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
    bool MemoryWriteExclusive16(u32 a, u16 v, u16 e) override { return __atomic_compare_exchange_n(mem::p<u16>(a), &e, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
    bool MemoryWriteExclusive32(u32 a, u32 v, u32 e) override { return __atomic_compare_exchange_n(mem::p<u32>(a), &e, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
    bool MemoryWriteExclusive64(u32 a, u64 v, u64 e) override { return __atomic_compare_exchange_n(mem::p<u64>(a), &e, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
    void InterpreterFallback(u32 pc, size_t n) override { fatal("InterpreterFallback at %s (%zu)", symbolize(pc).c_str(), n); }
    void CallSVC(u32 swi) override;
    void ExceptionRaised(u32 pc, A32::Exception e) override;
    void AddTicks(u64) override {}
    u64 GetTicksRemaining() override { return 0x7FFFFFFF; }
};

struct JitSlot {
    std::unique_ptr<Callbacks> cb;
    std::unique_ptr<A32::Jit> jit;
};

struct GuestThread {
    std::string name;
    u32 tid;
    u32 stack_base = 0, stack_top = 0;
    u32 errno_addr = 0;
    int depth = -1;
    std::vector<std::unique_ptr<JitSlot>> slots;
};
static thread_local GuestThread* t_thread = nullptr;

static std::unique_ptr<JitSlot> make_slot(size_t cache) {
    auto s = std::make_unique<JitSlot>();
    s->cb = std::make_unique<Callbacks>(s.get());
    A32::UserConfig cfg;
    cfg.callbacks = s->cb.get();
    int id = g_next_proc++;
    if (id >= MAX_PROCESSORS) fatal("too many JIT instances");
    cfg.processor_id = id;
    cfg.global_monitor = g_monitor;
    cfg.arch_version = A32::ArchVersion::v7;
    cfg.fastmem_pointer = (uintptr_t)mem::base;
    cfg.recompile_on_fastmem_failure = true;
    cfg.fastmem_exclusive_access = true;
    cfg.recompile_on_exclusive_fastmem_failure = true;
    cfg.enable_cycle_counting = false;
    cfg.define_unpredictable_behaviour = true;
    cfg.code_cache_size = cache;
    s->jit = std::make_unique<A32::Jit>(cfg);
    return s;
}

void Callbacks::bad(u32 a, const char* what) {
    auto& r = slot->jit->Regs();
    log_info("guest memory fault: %s at %08x, pc=%s lr=%s", what, a, symbolize(r[15]).c_str(), symbolize(r[14]).c_str());
    Ctx c{&r, &slot->jit->ExtRegs(), slot->jit.get()};
    dump_backtrace(c);
    fatal("guest memory fault %s %08x", what, a);
}

void Callbacks::ExceptionRaised(u32 pc, A32::Exception e) {
    switch (e) {
    case A32::Exception::Yield:
    case A32::Exception::WaitForEvent:
    case A32::Exception::WaitForInterrupt:
    case A32::Exception::SendEvent:
    case A32::Exception::SendEventLocal:
    case A32::Exception::PreloadData:
    case A32::Exception::PreloadDataWithIntentToWrite:
    case A32::Exception::PreloadInstruction:
        return;
    default: break;
    }
    auto& r = slot->jit->Regs();
    Ctx c{&r, &slot->jit->ExtRegs(), slot->jit.get()};
    log_info("guest exception %d at %s", (int)e, symbolize(pc).c_str());
    dump_backtrace(c);
    fatal("guest exception %d at %08x", (int)e, pc);
}

void Callbacks::CallSVC(u32 swi) {
    if (swi == SVC_RET) {
        slot->jit->HaltExecution(HaltReason::UserDefined1);
        return;
    }
    HleFn fn;
    {
        // the thunk table only grows; read without lock is fine after init, but be safe
        std::lock_guard<std::mutex> lk(g_thunk_mtx);
        if (swi >= g_thunks.size()) fatal("bad svc %x", swi);
        fn = g_thunks[swi].fn;
    }
    Ctx c{&slot->jit->Regs(), &slot->jit->ExtRegs(), slot->jit.get()};
    fn(c);
}

static void write_thunk(u32 idx) {
    u32 a = mem::THUNK_BASE + idx * 8;
    mem::w32(a, 0xEF000000 | idx);  // svc #idx
    mem::w32(a + 4, 0xE12FFF1E);    // bx lr
}

u32 make_thunk(HleFn fn, const char* name) {
    std::lock_guard<std::mutex> lk(g_thunk_mtx);
    u32 idx = (u32)g_thunks.size();
    if ((idx + 1) * 8 > mem::THUNK_SIZE) fatal("thunk area full");
    g_thunks.push_back({fn, name});
    write_thunk(idx);
    return mem::THUNK_BASE + idx * 8;
}

static thread_local std::string t_missing;
static void missing_stub(Ctx& c) {
    // find our own name by pc: lr points after the call; we look up the thunk via svc index in pc-8
    u32 pc = c.r(15);
    u32 idx = (pc - 4 - mem::THUNK_BASE) / 8;
    std::string n;
    {
        std::lock_guard<std::mutex> lk(g_thunk_mtx);
        if (idx < g_thunks.size()) n = g_thunks[idx].name;
    }
    log_info("[unimplemented] %s(%08x, %08x, %08x, %08x) from %s", n.c_str(), c.r(0), c.r(1), c.r(2), c.r(3),
             symbolize(c.r(14)).c_str());
    c.ret(0);
}

u32 thunk_for(const char* name) {
    {
        std::lock_guard<std::mutex> lk(g_thunk_mtx);
        auto it = g_thunk_by_name.find(name);
        if (it != g_thunk_by_name.end()) return it->second;
    }
    HleFn fn = nullptr;
    for (auto& r : hle_registry())
        if (strcmp(r.name, name) == 0) { fn = r.fn; break; }
    if (!fn) {
        if (g_verbose) log_info("no HLE for import %s", name);
        fn = missing_stub;
    }
    u32 a = make_thunk(fn, name);
    std::lock_guard<std::mutex> lk(g_thunk_mtx);
    g_thunk_by_name[name] = a;
    return a;
}

u32 ret_thunk() { return g_ret_thunk; }

void init() {
    g_monitor = new ExclusiveMonitor(MAX_PROCESSORS);
    g_ret_thunk = mem::static_alloc(8, 8);
    mem::w32(g_ret_thunk, 0xEF000000 | SVC_RET);
    mem::w32(g_ret_thunk + 4, 0xEAFFFFFE);  // b . (never reached)

    // Linux ARM kernel user helpers (vector page) used by OpenAL Soft's atomics.
    mem::commit(0xFFFF0000, 0x1000);
    const u32 barrier[] = {0xF57FF05B, 0xE12FFF1E};                       // dmb ish; bx lr
    const u32 cmpxchg[] = {0xE1923F9F, 0xE0533000, 0x01823F91, 0x03330001, // ldrex/subs/strexeq/teqeq
                           0x0AFFFFFA, 0xE2730000, 0xE12FFF1E};             // beq 1b; rsbs r0,r3,#0; bx lr
    for (int i = 0; i < 2; i++) mem::w32(0xFFFF0FA0 + i * 4, barrier[i]);
    for (int i = 0; i < 7; i++) mem::w32(0xFFFF0FC0 + i * 4, cmpxchg[i]);
    u32 tls = make_thunk([](Ctx& c) {
        static thread_local u32 area = 0;
        if (!area) area = mem::malloc(256);
        c.ret(area);
    }, "__kuser_get_tls");
    // get_tls: ldr pc, [pc, #-4]-style trampoline -> thunk
    mem::w32(0xFFFF0FE0, 0xE51FF004);  // ldr pc, [pc, #-4]
    mem::w32(0xFFFF0FE4, tls);
    mem::w32(0xFFFF0FFC, 3);           // __kuser_helper_version
}

void attach_thread(const char* name, u32 stack_size) {
    if (t_thread) return;
    auto* t = new GuestThread();
    t->name = name;
    t->tid = g_next_tid++;
    t->stack_base = mem::malloc(stack_size + 64);
    t->stack_top = (t->stack_base + stack_size) & ~15u;
    t->errno_addr = mem::malloc(4);
    mem::w32(t->errno_addr, 0);
    t_thread = t;
}

void detach_thread() {
    GuestThread* t = t_thread;
    if (!t) return;
    t_thread = nullptr;
    // JIT instances are intentionally leaked with the thread's processor id (ids are not reused).
    mem::free(t->stack_base);
    mem::free(t->errno_addr);
    for (auto& s : t->slots) s.release();
    delete t;
}

u32 current_tid() { return t_thread ? t_thread->tid : 0; }
u32 errno_addr() {
    if (!t_thread) attach_thread("host");
    return t_thread->errno_addr;
}
void set_errno(int e) { mem::w32(errno_addr(), (u32)e); }

u32 call_v(u32 fn, const std::vector<u32>& args, u32* r1) {
    if (!t_thread) attach_thread("host");
    GuestThread* t = t_thread;
    u32 sp;
    if (t->depth >= 0) sp = t->slots[t->depth]->jit->Regs()[13] - 256;
    else sp = t->stack_top;
    int depth = ++t->depth;
    if (depth >= (int)t->slots.size()) {
        size_t cache = depth == 0 ? 96u * 1024 * 1024 : 24u * 1024 * 1024;
        t->slots.push_back(make_slot(cache));
    }
    A32::Jit* j = t->slots[depth]->jit.get();
    auto& r = j->Regs();
    std::array<u32, 16> saved = r;  // if this slot was used before at this depth (it was not active)
    (void)saved;
    size_t nstack = args.size() > 4 ? args.size() - 4 : 0;
    sp -= (u32)(nstack * 4);
    sp &= ~7u;
    for (size_t i = 0; i < nstack; i++) mem::w32(sp + (u32)i * 4, args[4 + i]);
    for (int i = 0; i < 13; i++) r[i] = 0;
    for (size_t i = 0; i < args.size() && i < 4; i++) r[i] = args[i];
    r[13] = sp;
    r[14] = g_ret_thunk;
    r[15] = fn & ~1u;
    j->SetCpsr(0x10 | ((fn & 1) ? 0x20 : 0));
    j->SetFpscr(0);
    j->ClearExclusiveState();
    for (;;) {
        HaltReason hr = j->Run();
        j->ClearHalt(hr);
        if ((u32)(hr & HaltReason::UserDefined1)) break;
        // other halt reasons (cache invalidation) just resume
    }
    u32 res = r[0];
    if (r1) *r1 = r[1];
    t->depth--;
    return res;
}

u32 call(u32 fn, std::initializer_list<u32> args, u32* r1) {
    return call_v(fn, std::vector<u32>(args), r1);
}

std::string symbolize(u32 addr) {
    char buf[256];
    u32 off = 0;
    if (addr >= mem::THUNK_BASE && addr < mem::THUNK_BASE + mem::THUNK_SIZE) {
        u32 idx = (addr - mem::THUNK_BASE) / 8;
        std::lock_guard<std::mutex> lk(g_thunk_mtx);
        snprintf(buf, sizeof buf, "%08x <hle:%s>", addr, idx < g_thunks.size() ? g_thunks[idx].name.c_str() : "?");
        return buf;
    }
    const char* n = elf::name_for(addr, &off);
    if (n) snprintf(buf, sizeof buf, "%08x <%s+0x%x>", addr, n, off);
    else snprintf(buf, sizeof buf, "%08x", addr);
    return buf;
}

void dump_current_guest() {
    GuestThread* t = t_thread;
    if (!t || t->depth < 0) { log_info("  (not a guest thread)"); return; }
    log_info("  guest thread %s tid=%u depth=%d", t->name.c_str(), t->tid, t->depth);
    auto* s = t->slots[t->depth].get();
    Ctx c{&s->jit->Regs(), &s->jit->ExtRegs(), s->jit.get()};
    dump_backtrace(c);
}

void dump_backtrace(Ctx& c) {
    log_info("  r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x r5=%08x r6=%08x r7=%08x", c.r(0), c.r(1), c.r(2), c.r(3), c.r(4), c.r(5), c.r(6), c.r(7));
    log_info("  r8=%08x r9=%08x r10=%08x r11=%08x r12=%08x sp=%08x", c.r(8), c.r(9), c.r(10), c.r(11), c.r(12), c.r(13));
    log_info("  pc=%s", symbolize(c.r(15)).c_str());
    log_info("  lr=%s", symbolize(c.r(14)).c_str());
    // heuristic stack scan for return addresses into code
    u32 sp = c.r(13);
    int found = 0;
    for (u32 i = 0; i < 512 && found < 16; i++) {
        u32 a = sp + i * 4;
        if (!mem::valid(a, 4)) break;
        u32 v = mem::r32(a);
        u32 off;
        if (v >= mem::ELF_BASE && v < mem::ELF_BASE + 0x800000 && elf::name_for(v, &off)) {
            log_info("  stack[%u]: %s", i, symbolize(v).c_str());
            found++;
        }
    }
}
}  // namespace cpu
#endif
