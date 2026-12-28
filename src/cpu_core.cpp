// Guest execution on Windows and iOS with our own processor (arm_core.h), in place of dynarmic (cpu.cpp).
#ifdef HEMAN_ARM_CORE
#include "arm_core.h"
#include <memory>
#include <unordered_map>

std::vector<HleReg>& hle_registry() { static std::vector<HleReg> r; return r; }
std::vector<DataReg>& data_registry() { static std::vector<DataReg> r; return r; }

namespace cpu {
constexpr u32 SVC_RET = 0xFFFFFF;
constexpr u32 MAX_THUNKS = mem::THUNK_SIZE / 8;
struct ThunkInfo { HleFn fn; std::string name; };
static HleFn g_fns[MAX_THUNKS];  // read without a lock; an entry is written before its address is handed out
static std::vector<ThunkInfo> g_thunks;
static std::mutex g_thunk_mtx;
static std::unordered_map<std::string, u32> g_thunk_by_name;
static u32 g_ret_thunk, g_kuser;
static std::atomic<u32> g_next_tid{1000};

struct GuestThread {
    std::string name;
    u32 tid, stack_base, stack_top, errno_addr;
    arm::Cpu* cpu = nullptr;  // the innermost guest call
};
static thread_local GuestThread* t_thread = nullptr;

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
    g_fns[idx] = fn;
    write_thunk(idx);
    return mem::THUNK_BASE + idx * 8;
}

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
    arm::g_table_base = mem::STATIC_BASE;
    arm::g_table_size = mem::ELF_BASE + 0x00800000 - mem::STATIC_BASE;  // the program's code ends well inside this
    arm::g_table = (arm::Op**)calloc(arm::g_table_size / 2, sizeof(arm::Op*));
    if (!arm::g_table) fatal("out of memory");
    g_ret_thunk = mem::static_alloc(8, 8);
    mem::w32(g_ret_thunk, 0xEF000000 | SVC_RET);
    mem::w32(g_ret_thunk + 4, 0xEAFFFFFE);

    // Linux ARM kernel user helpers used by OpenAL Soft's atomics; calls to 0xFFFF0Fxx are sent to this copy
    g_kuser = mem::static_alloc(0x1000, 16);
    const u32 barrier[] = {0xF57FF05B, 0xE12FFF1E};                       // dmb ish; bx lr
    const u32 cmpxchg[] = {0xE1923F9F, 0xE0533000, 0x01823F91, 0x03330001, // ldrex/subs/strexeq/teqeq
                           0x0AFFFFFA, 0xE2730000, 0xE12FFF1E};             // beq 1b; rsbs r0,r3,#0; bx lr
    for (int i = 0; i < 2; i++) mem::w32(g_kuser + 0xFA0 + i * 4, barrier[i]);
    for (int i = 0; i < 7; i++) mem::w32(g_kuser + 0xFC0 + i * 4, cmpxchg[i]);
    u32 tls = make_thunk([](Ctx& c) {
        static thread_local u32 area = 0;
        if (!area) area = mem::malloc(256);
        c.ret(area);
    }, "__kuser_get_tls");
    // get_tls: ldr pc, [pc, #-4]-style trampoline -> thunk
    mem::w32(g_kuser + 0xFE0, 0xE51FF004);  // ldr pc, [pc, #-4]
    mem::w32(g_kuser + 0xFE4, tls);
    mem::w32(g_kuser + 0xFFC, 3);           // __kuser_helper_version
}

static void set_up(GuestThread* t, const char* name, u32 stack_size) {
    t->name = name;
    t->tid = g_next_tid++;
    t->stack_base = mem::malloc(stack_size + 64);
    t->stack_top = (t->stack_base + stack_size) & ~15u;
    t->errno_addr = mem::calloc(1, 4);
}
void attach_thread(const char* name, u32 stack_size) {
    if (t_thread) return;
    auto* t = new GuestThread();
    set_up(t, name, stack_size);
    t_thread = t;
}
void detach_thread() {
    GuestThread* t = t_thread;
    if (!t) return;
    t_thread = nullptr;
    mem::free(t->stack_base);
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
    GuestThread* t = t_thread;
    arm::Cpu c{};
    c.z = 1;
    u32 sp = t->cpu ? t->cpu->r[13] - 256 : t->stack_top;
    size_t nstack = args.size() > 4 ? args.size() - 4 : 0;
    sp = (sp - (u32)(nstack * 4)) & ~7u;
    for (size_t i = 0; i < nstack; i++) mem::w32(sp + (u32)i * 4, args[4 + i]);
    for (size_t i = 0; i < args.size() && i < 4; i++) c.r[i] = args[i];
    c.r[13] = sp;
    c.r[14] = g_ret_thunk;
    arm::Cpu* outer = t->cpu;
    t->cpu = &c;
    arm::run(&c, fn);
    t->cpu = outer;
    if (r1) *r1 = c.r[1];
    return c.r[0];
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
    const char* n = elf::name_for(addr, &off);
    if (n) snprintf(buf, sizeof buf, "%08x <%s+0x%x>", addr, n, off);
    else snprintf(buf, sizeof buf, "%08x", addr);
    return buf;
}

void dump_current_guest() {
    GuestThread* t = t_thread;
    if (!t || !t->cpu) { log_info("  (not a guest thread)"); return; }
    log_info("  guest thread %s tid=%u", t->name.c_str(), t->tid);
    Ctx c{&t->cpu->r, &t->cpu->ext, nullptr};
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

namespace arm {
u32 kuser_page() { return cpu::g_kuser; }
void hle_call(Cpu* c, u32 idx) {
    Ctx x{&c->r, &c->ext, nullptr};
    cpu::g_fns[idx](x);
}
void undefined(Cpu* c, u32 pc, u32 insn, bool thumb) {
    log_info("unknown %s instruction %08x at %s", thumb ? "Thumb" : "ARM", insn, cpu::symbolize(pc).c_str());
    if (c) { c->r[15] = pc; Ctx x{&c->r, &c->ext, nullptr}; cpu::dump_backtrace(x); }
    fatal("unknown instruction %08x at %08x", insn, pc);
}
}  // namespace arm
#endif
