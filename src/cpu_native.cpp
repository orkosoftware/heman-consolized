// Direct execution on 32-bit ARM devices: the game's code runs on the real CPU, so no translator is needed.
// Guest addresses are plain pointers (mem::base is null) and each HLE thunk jumps to hle_entry, which saves
// the registers in the layout the handlers expect. The game uses the softfp calling rules, the same as we do.
#ifdef __arm__
#include "rt.h"
#include <mutex>
#include <atomic>
#include <unordered_map>
#include <cmath>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#include <ucontext.h>

std::vector<HleReg>& hle_registry() { static std::vector<HleReg> r; return r; }
std::vector<DataReg>& data_registry() { static std::vector<DataReg> r; return r; }

struct NativeFrame {
    std::array<u32, 16> regs;  // r0-r12, sp, lr, pc
    std::array<u32, 64> ext;   // s0-s63; only s16-s31 are filled in
};
static_assert(sizeof(NativeFrame) == 320);

extern "C" void hle_entry();
extern "C" __attribute__((visibility("hidden"), used)) void native_hle(NativeFrame* f, u32 idx);
// ip = thunk number. Everything is put back from the frame afterwards, so a handler can change any register (longjmp does).
// sp is raised last: until then the frame is still protected from signal handlers.
asm(R"(
    .syntax unified
    .text
    .arm
    .balign 4
    .hidden hle_entry
    .globl hle_entry
    .type hle_entry, %function
hle_entry:
    .fnstart
    .cantunwind
    sub   sp, sp, #320
    stmia sp, {r0-r12}
    add   r0, sp, #320
    str   r0, [sp, #52]
    str   lr, [sp, #56]
    add   r0, sp, #128
    vstmia r0, {d8-d15}
    mov   r4, sp
    bic   sp, sp, #7
    mov   r0, r4
    mov   r1, ip
    bl    native_hle
    mov   ip, r4
    add   r0, ip, #128
    vldmia r0, {d8-d15}
    ldmia ip, {r0-r11}
    ldr   lr, [ip, #56]
    ldr   sp, [ip, #52]
    bx    lr
    .fnend
    .size hle_entry, . - hle_entry
)");

namespace cpu {
struct ThunkInfo { HleFn fn; std::string name; };
constexpr u32 MAX_THUNKS = 0x10000;  // the number has to fit one movw
static HleFn g_fns[MAX_THUNKS];      // read without a lock; an entry is written before its address is handed out
static std::vector<ThunkInfo> g_thunks;
static std::mutex g_thunk_mtx;
static std::unordered_map<std::string, u32> g_thunk_by_name;
static std::atomic<u32> g_next_tid{1000};

struct GuestThread { std::string name; u32 tid; u32 errno_addr; };
static thread_local GuestThread* t_thread = nullptr;

static u32 entry_jump() { return mem::THUNK_BASE + mem::THUNK_SIZE - 8; }

u32 make_thunk(HleFn fn, const char* name) {
    std::lock_guard<std::mutex> lk(g_thunk_mtx);
    u32 idx = (u32)g_thunks.size();
    if (idx >= MAX_THUNKS || (idx + 2) * 8 > mem::THUNK_SIZE) fatal("thunk area full");
    g_thunks.push_back({fn, name});
    g_fns[idx] = fn;
    u32 a = mem::THUNK_BASE + idx * 8;
    mem::w32(a, 0xE300C000 | (idx >> 12) << 16 | (idx & 0xFFF));                    // movw ip, #idx
    mem::w32(a + 4, 0xEA000000 | (((entry_jump() - (a + 4 + 8)) >> 2) & 0xFFFFFF));  // b entry_jump
    mem::code_changed(a, 8);
    return a;
}

static void missing_stub(Ctx& c) {
    u32 idx = (c.r(15) - 4 - mem::THUNK_BASE) / 8;
    std::string n;
    {
        std::lock_guard<std::mutex> lk(g_thunk_mtx);
        if (idx < g_thunks.size()) n = g_thunks[idx].name;
    }
    log_info("[unimplemented] %s(%08x, %08x, %08x, %08x) from %s", n.c_str(), c.r(0), c.r(1), c.r(2), c.r(3), symbolize(c.r(14)).c_str());
    c.ret(0);
}

// Busy functions with the same meaning and calling rules on both sides: the game calls the system's own directly.
static u32 direct(const char* name) {
#define D(f) {#f, (u32)(uintptr_t)(void*)&f}
    static const std::unordered_map<std::string, u32> m = {
        D(memcpy), D(memmove), D(memset), D(memcmp), D(strlen), D(strcmp), D(strncmp), D(strcpy), D(strncpy), D(strcat)};
#undef D
    auto it = m.find(name);
    return it == m.end() ? 0 : it->second;
}

u32 thunk_for(const char* name) {
    {
        std::lock_guard<std::mutex> lk(g_thunk_mtx);
        auto it = g_thunk_by_name.find(name);
        if (it != g_thunk_by_name.end()) return it->second;
    }
    u32 a = direct(name);
    if (!a) {
        HleFn fn = nullptr;
        for (auto& r : hle_registry())
            if (strcmp(r.name, name) == 0) { fn = r.fn; break; }
        if (!fn) {
            if (g_verbose) log_info("no HLE for import %s", name);
            fn = missing_stub;
        }
        a = make_thunk(fn, name);
    }
    std::lock_guard<std::mutex> lk(g_thunk_mtx);
    g_thunk_by_name[name] = a;
    return a;
}

static struct sigaction g_old[32];
static void on_crash(int sig, siginfo_t* si, void* uc) {
    static std::atomic<bool> once{false};
    if (!once.exchange(true)) {
        alarm(4);  // if the report itself gets stuck, still end
        auto& m = ((ucontext_t*)uc)->uc_mcontext;
        std::array<u32, 16> r{(u32)m.arm_r0, (u32)m.arm_r1, (u32)m.arm_r2, (u32)m.arm_r3, (u32)m.arm_r4, (u32)m.arm_r5, (u32)m.arm_r6, (u32)m.arm_r7,
                              (u32)m.arm_r8, (u32)m.arm_r9, (u32)m.arm_r10, (u32)m.arm_fp, (u32)m.arm_ip, (u32)m.arm_sp, (u32)m.arm_lr, (u32)m.arm_pc};
        std::array<u32, 64> ext{};
        log_info("CRASH signal %d at address %p", sig, si->si_addr);
        Ctx c{&r, &ext, nullptr};
        dump_backtrace(c);
    }
    sigaction(sig, &g_old[sig], nullptr);  // happens again at the same place and goes to Android's own crash report
}

void init() {
    u32 a = entry_jump();
    mem::w32(a, 0xE51FF004);  // ldr pc, [pc, #-4]
    mem::w32(a + 4, (u32)(uintptr_t)&hle_entry);
    mem::code_changed(a, 8);
    struct sigaction sa {};
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    for (int s : {SIGSEGV, SIGBUS, SIGILL}) sigaction(s, &sa, &g_old[s]);
}

void attach_thread(const char* name, u32) {  // the game runs on the thread's own stack
    if (t_thread) return;
    t_thread = new GuestThread{name, g_next_tid++, mem::calloc(1, 4)};
}
void detach_thread() {
    GuestThread* t = t_thread;
    if (!t) return;
    t_thread = nullptr;
    mem::free(t->errno_addr);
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
    u32 a[12] = {};
    if (args.size() > 12) fatal("call with %zu arguments", args.size());
    for (size_t i = 0; i < args.size(); i++) a[i] = args[i];
    // unused arguments do no harm: the caller removes them from the stack
    using Fn = u64 (*)(u32, u32, u32, u32, u32, u32, u32, u32, u32, u32, u32, u32);
    u64 v = ((Fn)(uintptr_t)fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
    if (r1) *r1 = (u32)(v >> 32);
    return (u32)v;
}
u32 call(u32 fn, std::initializer_list<u32> args, u32* r1) { return call_v(fn, std::vector<u32>(args), r1); }

std::string symbolize(u32 addr) {
    char buf[256];
    u32 off = 0;
    if (addr >= mem::THUNK_BASE && addr < mem::THUNK_BASE + mem::THUNK_SIZE) {
        u32 idx = (addr - mem::THUNK_BASE) / 8;
        std::lock_guard<std::mutex> lk(g_thunk_mtx);
        snprintf(buf, sizeof buf, "%08x <hle:%s>", addr, idx < g_thunks.size() ? g_thunks[idx].name.c_str() : "?");
        return buf;
    }
    if (const char* n = elf::name_for(addr, &off)) snprintf(buf, sizeof buf, "%08x <%s+0x%x>", addr, n, off);
    else snprintf(buf, sizeof buf, "%08x", addr);
    return buf;
}

void dump_current_guest() {
    if (t_thread) log_info("  guest thread %s tid=%u", t_thread->name.c_str(), t_thread->tid);
}

void dump_backtrace(Ctx& c) {
    log_info("  r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x r5=%08x r6=%08x r7=%08x", c.r(0), c.r(1), c.r(2), c.r(3), c.r(4), c.r(5), c.r(6), c.r(7));
    log_info("  r8=%08x r9=%08x r10=%08x r11=%08x r12=%08x sp=%08x", c.r(8), c.r(9), c.r(10), c.r(11), c.r(12), c.r(13));
    log_info("  pc=%s", symbolize(c.r(15)).c_str());
    log_info("  lr=%s", symbolize(c.r(14)).c_str());
    // look through the stack for return addresses into the game's code
    pthread_attr_t at;
    void* lo = nullptr;
    size_t size = 0;
    if (pthread_getattr_np(pthread_self(), &at) != 0) return;
    pthread_attr_getstack(&at, &lo, &size);
    pthread_attr_destroy(&at);
    u32 sp = c.r(13) & ~3u, end = (u32)(uintptr_t)lo + (u32)size;
    if (sp < (u32)(uintptr_t)lo) return;
    int found = 0;
    for (u32 i = 0; i < 2048 && found < 20 && sp + i * 4 + 4 <= end; i++) {
        u32 v = mem::r32(sp + i * 4), off;
        if (v >= mem::ELF_BASE && v < mem::ELF_BASE + mem::ELF_SIZE && elf::name_for(v, &off)) {
            log_info("  stack[%u]: %s", i, symbolize(v).c_str());
            found++;
        }
    }
}
}  // namespace cpu

// pc reads as it does after the translator's svc: just past the thunk's first instruction
void native_hle(NativeFrame* f, u32 idx) {
    f->regs[15] = mem::THUNK_BASE + idx * 8 + 4;
    Ctx c{&f->regs, &f->ext, nullptr};
    cpu::g_fns[idx](c);
}
#endif
