// Compares arm_core.h with dynarmic: every distinct instruction of the game's program (branches aside) is run on both from
// the same made-up state, and the registers, flags and memory must come out the same.
// Usage: core_test <libnative-activity.so> <rounds>
#include "../../src/arm_core.h"
#include <dynarmic/interface/A32/a32.h>
#include <dynarmic/interface/A32/config.h>
#include <dynarmic/interface/exclusive_monitor.h>
#include <cstdarg>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <unordered_set>
using namespace Dynarmic;

bool g_verbose = false;
void log_info(const char* f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); puts(""); }
void fatal(const char* f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); puts(""); fflush(stdout); exit(2); }
namespace mem { u8* base; }

constexpr u32 SIZE = 0x40000, CODE = 0x1000, DATA = 0x10000, DATA_END = 0x30000;
static std::vector<u8> g_mem(SIZE + 64);
static bool g_undef;
namespace arm {
void hle_call(Cpu*, u32) {}
u32 kuser_page() { return 0; }
[[noreturn]] void undefined(Cpu*, u32, u32, bool) { throw 1; }
}

struct Cb final : A32::UserCallbacks {
    A32::Jit* jit = nullptr;
    bool bad = false, exc = false;
    bool ok(u32 a, u32 n) { if (a >= DATA && (u64)a + n <= DATA_END) return true; bad = true; return false; }
    bool rok(u32 a, u32 n) { return (a >= CODE && (u64)a + n <= DATA_END) || ok(a, n); }
    std::optional<u32> MemoryReadCode(u32 a) override { return a + 4 <= SIZE ? std::optional<u32>(mem::r32(a)) : std::nullopt; }
    u8 MemoryRead8(u32 a) override { return rok(a, 1) ? mem::r8(a) : 0; }
    u16 MemoryRead16(u32 a) override { return rok(a, 2) ? mem::r16(a) : 0; }
    u32 MemoryRead32(u32 a) override { return rok(a, 4) ? mem::r32(a) : 0; }
    u64 MemoryRead64(u32 a) override { return rok(a, 8) ? mem::r64(a) : 0; }
    void MemoryWrite8(u32 a, u8 v) override { if (ok(a, 1)) mem::w8(a, v); }
    void MemoryWrite16(u32 a, u16 v) override { if (ok(a, 2)) mem::w16(a, v); }
    void MemoryWrite32(u32 a, u32 v) override { if (ok(a, 4)) mem::w32(a, v); }
    void MemoryWrite64(u32 a, u64 v) override { if (ok(a, 8)) mem::w64(a, v); }
    bool MemoryWriteExclusive8(u32 a, u8 v, u8) override { MemoryWrite8(a, v); return true; }
    bool MemoryWriteExclusive16(u32 a, u16 v, u16) override { MemoryWrite16(a, v); return true; }
    bool MemoryWriteExclusive32(u32 a, u32 v, u32) override { MemoryWrite32(a, v); return true; }
    bool MemoryWriteExclusive64(u32 a, u64 v, u64) override { MemoryWrite64(a, v); return true; }
    void InterpreterFallback(u32, size_t) override { exc = true; jit->HaltExecution(); }
    void CallSVC(u32) override { jit->HaltExecution(); }
    void ExceptionRaised(u32, A32::Exception e) override {
        if (e != A32::Exception::PreloadData && e != A32::Exception::PreloadInstruction && e != A32::Exception::PreloadDataWithIntentToWrite &&
            e != A32::Exception::Yield && e != A32::Exception::SendEvent && e != A32::Exception::WaitForEvent && e != A32::Exception::SendEventLocal) exc = true;
        jit->HaltExecution();
    }
    void AddTicks(u64) override {}
    u64 GetTicksRemaining() override { return 1000; }
};

static u32 rd32(const std::vector<u8>& f, u32 o) { u32 v; memcpy(&v, &f[o], 4); return v; }
static u16 rd16(const std::vector<u8>& f, u32 o) { u16 v; memcpy(&v, &f[o], 2); return v; }

static bool branch(u32 h1, u32 h2, bool wide) {
    if (wide) {
        if ((h1 & 0xF800) == 0xF000 && (h2 & 0x8000)) return true;
        if ((h1 & 0xFFF0) == 0xE8D0 && (h2 & 0xFFE0) == 0xF000) return true;  // tbb
        if ((h1 & 0xFE50) == 0xE810 && (h2 & 0x8000)) return true;             // ldm with pc
        if ((h1 & 0xFE50) == 0xF850 && (h2 >> 12) == 15) return true;          // ldr pc
        return false;
    }
    u32 t = h1 >> 11;
    if (t == 28 || (t & 30) == 26) return true;
    if ((h1 & 0xFF00) == 0x4700 || (h1 & 0xFF87) == 0x4687 || (h1 & 0xFF87) == 0x4487) return true;
    if ((h1 & 0xF500) == 0xB100 || (h1 & 0xFF00) == 0xBD00 || (h1 & 0xFF00) == 0xBE00 || (h1 & 0xFF00) == 0xBF00) return true;
    return false;
}

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::ifstream in(argv[1], std::ios::binary);
    std::vector<u8> f((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    mem::base = g_mem.data();
    // the function symbols give the code; addresses equal file offsets in this program's code segment
    u32 shoff = rd32(f, 32), shnum = rd16(f, 48);
    std::set<std::pair<u32, u32>> fns;
    for (u32 i = 0; i < shnum; i++) {
        u32 s = shoff + i * 40;
        if (rd32(f, s + 4) != 11) continue;
        for (u32 o = rd32(f, s + 16), e = o + rd32(f, s + 20); o < e; o += 16)
            if ((f[o + 12] & 15) == 2 && rd16(f, o + 14) && (rd32(f, o + 4) & 1)) fns.insert({rd32(f, o + 4) & ~1u, rd32(f, o + 8)});
    }
    std::unordered_set<u64> seen;
    std::vector<std::pair<u32, bool>> insns;
    std::map<u32, u32> where;
    u32 total = 0;
    for (auto [a, n] : fns) {
        u32 lit = a + n;  // stop at the function's constants
        for (u32 p = a; p + 2 <= a + n && p < lit;) {
            u32 h1 = rd16(f, p), h2 = rd16(f, p + 2);
            bool wide = h1 >= 0xE800;
            if ((h1 & 0xF800) == 0x4800) lit = std::min(lit, ((p + 4) & ~3u) + (h1 & 0xFF) * 4);
            if ((h1 & 0xFFFF) == 0xF8DF) lit = std::min(lit, ((p + 4) & ~3u) + (h2 & 0xFFF));
            if ((h1 & 0xFF3F) == 0xED1F && (h1 & 0x80)) lit = std::min(lit, ((p + 4) & ~3u) + (h2 & 0xFF) * 4);
            bool table = wide && (h1 & 0xFFF0) == 0xE8D0 && (h2 & 0xFFE0) == 0xF000;
            total++;
            if (!branch(h1, h2, wide) && seen.insert(wide ? (u64)h1 << 16 | h2 : h1).second) {
                insns.push_back({wide ? h1 << 16 | h2 : h1, wide});
                where[wide ? h1 << 16 | h2 : h1] = p;
            }
            p += wide ? 4 : 2;
            if (table) break;  // data follows
        }
    }
    printf("%zu functions, %u instructions, %zu different ones to compare\n", fns.size(), total, insns.size());

    Cb cb;
    ExclusiveMonitor mon(1);
    A32::UserConfig cfg;
    cfg.callbacks = &cb;
    cfg.global_monitor = &mon;
    cfg.arch_version = A32::ArchVersion::v7;
    cfg.define_unpredictable_behaviour = true;
    cfg.code_cache_size = 64 << 20;
    A32::Jit jit(cfg);
    cb.jit = &jit;
    arm::g_table_base = 0;
    arm::g_table_size = SIZE;
    arm::g_table = (arm::Op**)calloc(SIZE / 2, sizeof(void*));

    std::mt19937 rng(7);
    auto rnd = [&] { return (u32)rng(); };
    std::vector<u8> before(SIZE), after(SIZE);
    std::map<std::string, int> fails;
    u32 ran = 0, skipped = 0, refused = 0, bothundef = 0, failed = 0;
    int rounds = atoi(argv[2]);
    u32 at = CODE;
    for (auto [i, wide] : insns) {
        if (at > CODE + 0x1F00) {
            at = CODE;
            jit.ClearCache();
            memset(arm::g_table, 0, SIZE / 2 * sizeof(void*));
        }
        const u32 pc = at;
        at += 16;
        if (wide) { mem::w16(pc, (u16)(i >> 16)); mem::w16(pc + 2, (u16)i); } else { mem::w16(pc, (u16)i); mem::w16(pc + 2, 0xBF00); }
        mem::w16(pc + 4, 0x4778);      // bx pc: into ARM, to the ending both sides know
        mem::w16(pc + 6, 0xBF00);
        mem::w32(pc + 8, 0xEFFFFFFF);  // svc: stop
        mem::w32(pc + 12, 0xEFFFFFFF);
        bool good = false;
        for (int k = 0; k < rounds * 6 && !(good && k >= rounds); k++) {
            arm::Cpu c{};
            for (int r = 0; r < 15; r++) {
                u32 kind = rnd() % 6;
                bool small = k % 3 == 1 ? kind < 3 : k % 3 == 2 ? false : kind < 1;
                c.r[r] = small ? rnd() % 300 : k % 3 == 2 && kind < 4 ? rnd() : DATA + 0x8000 + (rnd() & 0xFFC);
                if (k % 3 == 2 && kind == 4) c.r[r] = (u32)(s32)(arm::s8)rnd();
            }
            for (int r = 0; r < 64; r++) {
                u32 q = rnd() % 8;
                float x = (float)((s32)rnd() % 100000) / (q == 0 ? 1.f : 256.f);
                double y = x;
                if (k & 1) memcpy(&c.ext[r], &x, 4);
                else if (!(r & 1)) { memcpy(&c.ext[r], &y, 8); if (q == 1) { c.ext[r] = 0; c.ext[r + 1] = 0; } r++; }
            }
            u32 flags = rnd() & 15;
            c.n = flags & 8 ? 0x80000000u : 0; c.z = flags & 4 ? 0 : 1; c.c = flags >> 1 & 1; c.v = flags & 1;
            c.fpscr = (rnd() & 15) << 28;
            for (u32 a = DATA; a < DATA_END; a += 4) mem::w32(a, a * 2654435761u + (u32)k);
            memcpy(before.data(), g_mem.data(), SIZE);

            jit.Regs() = c.r;
            jit.Regs()[15] = pc;
            jit.ExtRegs() = c.ext;
            jit.SetCpsr(0x30 | flags << 28);
            jit.SetFpscr(c.fpscr);
            cb.bad = cb.exc = false;
            if (getenv("TRACE")) printf("jit %08x sp %08x\n", i, c.r[13]);
            jit.Run();
            if (getenv("TRACE")) puts("jit done");
            jit.ClearHalt();
            memcpy(after.data(), g_mem.data(), SIZE);
            memcpy(g_mem.data(), before.data(), SIZE);
            if (cb.exc) { bothundef++; printf("refused by dynarmic: %08x at %x\n", i, where[i]); break; }
            if (cb.bad) { skipped++; continue; }
            if (getenv("TRACE")) printf("%08x at %x\n", i, where[i]);
            try { arm::run(&c, pc | 1); } catch (int) { refused++; fails[wide ? "refused" : "refused16"]++; if (refused <= 25) printf("not known here: %08x at %x\n", i, where[i]); good = true; break; }
            ran++;
            good = true;
            u32 cp = (c.n >> 31) << 3 | (c.z == 0) << 2 | c.c << 1 | c.v;
            std::string why;
            for (int r = 0; r < 15; r++) if (c.r[r] != jit.Regs()[r]) { char b[80]; snprintf(b, 80, " r%d %08x want %08x", r, c.r[r], jit.Regs()[r]); why += b; }
            for (int r = 0; r < 64; r++) if (c.ext[r] != jit.ExtRegs()[r]) { char b[80]; snprintf(b, 80, " s%d %08x want %08x", r, c.ext[r], jit.ExtRegs()[r]); why += b; }
            if (cp != jit.Cpsr() >> 28) { char b[80]; snprintf(b, 80, " flags %x want %x", cp, jit.Cpsr() >> 28); why += b; }
            if (c.fpscr >> 28 != jit.Fpscr() >> 28) why += " fpscr";
            if (memcmp(after.data() + DATA, g_mem.data() + DATA, DATA_END - DATA)) why += " memory";
            if (!why.empty()) {
                if (++failed <= 40) printf("DIFFERENT %08x at %x:%s\n", i, where[i], why.substr(0, 200).c_str());
                break;
            }
        }
        if (!good) { fails["never ran cleanly"]++; printf("no clean run: %08x at %x\n", i, where[i]); }
    }
    printf("compared %u runs; %u different, %u not known here, %u refused by both or by dynarmic, %u skipped for stray addresses\n", ran, failed, refused, bothundef, skipped);
    for (auto& [k, v] : fails) printf("  %s: %d\n", k.c_str(), v);
    return failed || refused;
}
