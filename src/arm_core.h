// A small ARMv7 (Thumb-2, ARM, VFPv3) processor in plain C++, used on Windows and iOS: it makes no code at run time.
// Each guest instruction is decoded once into one or more Ops. An Op's handler does its work and tail-calls the next
// one's, so there is no central loop. The game holds no NEON code; anything not known here stops with a message.
#pragma once
#include "rt.h"
#include <atomic>
#include <bit>
#include <cmath>
#include <limits>
#include <mutex>
#include <utility>

namespace arm {
using s8 = int8_t;
using s16 = int16_t;
#ifdef __i386__
#define ARM_CC __attribute__((fastcall))
inline u8* host(u32 a) { return (u8*)(uintptr_t)a; }  // guest addresses are plain pointers
#else
#define ARM_CC
inline u8* host(u32 a) { return mem::base + a; }
#endif
template <typename T> inline T ld(u32 a) { T v; memcpy(&v, host(a), sizeof v); return v; }
template <typename T> inline void st(u32 a, T v) { memcpy(host(a), &v, sizeof v); }

struct Cpu {
    std::array<u32, 16> r;    // r15 only holds a value where an Op needs one
    u32 tmp[4];               // registers 16-19: scratch for instructions made of several Ops
    std::array<u32, 64> ext;  // s0-s31 / d0-d31
    u32 n, z, c, v;           // N is bit 31 of n; Z is set when z == 0; c and v are 0 or 1
    u32 fpscr;
    u32 ex_addr; u64 ex_val; bool ex;
    u32 thunk;                // the last HLE thunk called (for messages)
};
struct Op;
using Fn = void(ARM_CC*)(Cpu*, Op*);
struct Op {
    Fn fn;
    u32 imm;
    union { Op* target; u32 imm2; };
    u8 d, n, m, s;
    u32 pc;
};

#define NEXT(o) do { Op* nx_ = (o); [[clang::musttail]] return nx_->fn(c, nx_); } while (0)
#define OPF(name) static void ARM_CC name([[maybe_unused]] Cpu* c, [[maybe_unused]] Op* o)
#define R(i) (((u32*)c)[i])

// ---- given by whoever uses the core
void hle_call(Cpu* c, u32 idx);
[[noreturn]] void undefined(Cpu* c, u32 pc, u32 insn, bool thumb);
u32 kuser_page();  // where the copy of the kernel's helper page is

Op* find_slow(u32 addr);
inline Op** g_table;
inline u32 g_table_base, g_table_size;  // in bytes of guest address space
inline Op* find(u32 addr) {
    u32 i = (addr & ~1u) - g_table_base;
    if (i < g_table_size) if (Op* o = __atomic_load_n(&g_table[i >> 1], __ATOMIC_ACQUIRE)) return o;
    return find_slow(addr);
}

// ---------------------------------------------------------------- conditions
template <int C> inline bool cond(const Cpu* c) {
    if constexpr (C == 0) return c->z == 0;
    if constexpr (C == 1) return c->z != 0;
    if constexpr (C == 2) return c->c;
    if constexpr (C == 3) return !c->c;
    if constexpr (C == 4) return (s32)c->n < 0;
    if constexpr (C == 5) return (s32)c->n >= 0;
    if constexpr (C == 6) return c->v;
    if constexpr (C == 7) return !c->v;
    if constexpr (C == 8) return c->c && c->z != 0;
    if constexpr (C == 9) return !c->c || c->z == 0;
    if constexpr (C == 10) return (c->n >> 31) == c->v;
    if constexpr (C == 11) return (c->n >> 31) != c->v;
    if constexpr (C == 12) return c->z != 0 && (c->n >> 31) == c->v;
    if constexpr (C == 13) return c->z == 0 || (c->n >> 31) != c->v;
    return true;
}
template <int C> OPF(op_skip) { NEXT(cond<C>(c) ? o + 1 : o + o->imm); }  // imm: Ops to go forward when the condition fails
// Where a patched jump goes. On ARM another processor core can see the new handler before the new target: look it up then.
inline Op* jump_to(Op* o) {
#if !defined(__i386__) && !defined(__x86_64__)
    Op* t = __atomic_load_n(&o->target, __ATOMIC_RELAXED);
    return __builtin_expect(t != nullptr, 1) ? t : find(o->imm);
#else
    return o->target;
#endif
}
template <int C> OPF(op_bcc) { NEXT(cond<C>(c) ? jump_to(o) : o + 1); }
template <int C> OPF(op_bcc_first) {
    if (!cond<C>(c)) NEXT(o + 1);
    Op* t = find(o->imm);
    o->target = t;
    __atomic_store_n(&o->fn, &op_bcc<C>, __ATOMIC_RELEASE);
    NEXT(t);
}
OPF(op_bl) { c->r[14] = o->pc; NEXT(jump_to(o)); }  // for calls pc holds the return address
OPF(op_bl_first) {
    Op* t = find(o->imm);
    o->target = t;
    __atomic_store_n(&o->fn, &op_bl, __ATOMIC_RELEASE);
    c->r[14] = o->pc;
    NEXT(t);
}
template <bool NZ> OPF(op_cbz) { NEXT((R(o->n) != 0) == NZ ? jump_to(o) : o + 1); }
template <bool NZ> OPF(op_cbz_first) {
    if ((R(o->n) != 0) != NZ) NEXT(o + 1);
    Op* t = find(o->imm);
    o->target = t;
    __atomic_store_n(&o->fn, &op_cbz<NZ>, __ATOMIC_RELEASE);
    NEXT(t);
}
OPF(op_bx) { NEXT(find(R(o->m))); }
OPF(op_blx) { u32 t = R(o->m); c->r[14] = o->pc; NEXT(find(t)); }
OPF(op_jump15_thumb) { NEXT(find(c->r[15] | 1)); }
OPF(op_setpc) { c->r[15] = o->imm; NEXT(o + 1); }
OPF(op_nop) { NEXT(o + 1); }
template <int SZ> OPF(op_tb) {  // tbb / tbh; imm is the pc value
    u32 base = o->n == 15 ? o->imm : R(o->n), i = R(o->m);
    u32 off = SZ == 1 ? ld<u8>(base + i) : ld<u16>(base + i * 2);
    NEXT(find((o->imm + off * 2) | 1));
}
OPF(op_hle) {
    c->r[15] = o->pc + 4;
    hle_call(c, o->imm);
    NEXT(o + 1);
}
OPF(op_return) {}  // leaves the chain: back in run()
OPF(op_undefined) { undefined(c, o->pc, o->imm, o->d); }

// ---------------------------------------------------------------- data processing
enum { AND, EOR, SUB, RSB, ADD, ADC, SBC, RSC, TST, TEQ, CMP, CMN, ORR, MOV, BIC, MVN, ORN, N_DP };
enum { IMM, IMMC, REG, LSL_, LSR_, ASR_, ROR_, RRX_, LSLR, LSRR, ASRR, RORR, N_SH };
template <int SH> inline u32 operand(Cpu* c, const Op* o, u32& carry) {
    if constexpr (SH == IMM) return o->imm;
    if constexpr (SH == IMMC) { carry = o->imm >> 31; return o->imm; }
    if constexpr (SH > IMMC) {
        u32 v = R(o->m), s = o->s;
        if constexpr (SH == REG) return v;
        if constexpr (SH == LSL_) { carry = (v >> (32 - s)) & 1; return v << s; }
        if constexpr (SH == LSR_) { carry = (v >> (s - 1)) & 1; return s == 32 ? 0 : v >> s; }
        if constexpr (SH == ASR_) { carry = (v >> (s - 1)) & 1; return (u32)((s32)v >> (s == 32 ? 31 : s)); }
        if constexpr (SH == ROR_) { carry = (v >> (s - 1)) & 1; return std::rotr(v, (int)s); }
        if constexpr (SH == RRX_) { u32 x = (v >> 1) | (c->c << 31); carry = v & 1; return x; }
        if constexpr (SH >= LSLR) {
            s = R(s) & 0xFF;
            if (!s) return v;
            if constexpr (SH == LSLR) { carry = s <= 32 ? (v >> (32 - s)) & 1 : 0; return s < 32 ? v << s : 0; }
            if constexpr (SH == LSRR) { carry = s <= 32 ? (v >> (s - 1)) & 1 : 0; return s < 32 ? v >> s : 0; }
            if constexpr (SH == ASRR) { if (s > 32) s = 32; carry = (v >> (s - 1)) & 1; return (u32)((s32)v >> (s == 32 ? 31 : s)); }
            if constexpr (SH == RORR) { u32 x = std::rotr(v, (int)(s & 31)); carry = x >> 31; return x; }
        }
    }
}
template <int OP, int SH, bool S> OPF(op_dp) {
    u32 carry = 0;
    constexpr bool logical = OP == AND || OP == EOR || OP == TST || OP == TEQ || OP >= ORR;
    if constexpr (S && logical) carry = c->c;
    u32 b = operand<SH>(c, o, carry), a = 0, x;
    if constexpr (OP != MOV && OP != MVN) a = R(o->n);
    if constexpr (logical) {
        if constexpr (OP == AND || OP == TST) x = a & b;
        if constexpr (OP == EOR || OP == TEQ) x = a ^ b;
        if constexpr (OP == ORR) x = a | b;
        if constexpr (OP == MOV) x = b;
        if constexpr (OP == BIC) x = a & ~b;
        if constexpr (OP == MVN) x = ~b;
        if constexpr (OP == ORN) x = a | ~b;
        if constexpr (S) { c->n = c->z = x; if constexpr (SH != IMM && SH != REG) c->c = carry; }
    } else {
        if constexpr (OP == RSB || OP == RSC) std::swap(a, b);
        if constexpr (OP == ADD || OP == CMN) {
            x = a + b;
            if constexpr (S) { c->n = c->z = x; c->c = x < a; c->v = ((a ^ x) & (b ^ x)) >> 31; }
        } else if constexpr (OP == SUB || OP == CMP || OP == RSB) {
            x = a - b;
            if constexpr (S) { c->n = c->z = x; c->c = a >= b; c->v = ((a ^ b) & (a ^ x)) >> 31; }
        } else {
            if constexpr (OP != ADC) b = ~b;
            u64 w = (u64)a + b + c->c;
            x = (u32)w;
            if constexpr (S) { c->n = c->z = x; c->c = (u32)(w >> 32); c->v = ((a ^ x) & (b ^ x)) >> 31; }
        }
    }
    if constexpr (OP != TST && OP != TEQ && OP != CMP && OP != CMN) R(o->d) = x;
    NEXT(o + 1);
}
template <size_t... I> constexpr std::array<Fn, sizeof...(I)> dp_table(std::index_sequence<I...>) {
    return {&op_dp<(int)(I / N_SH / 2), (int)(I / 2 % N_SH), (I & 1) != 0>...};
}
inline Fn dp_fn(int op, int sh, bool s) {
    static constexpr auto t = dp_table(std::make_index_sequence<(size_t)N_DP * (size_t)N_SH * 2>{});
    return t[(op * N_SH + sh) * 2 + (s ? 1 : 0)];
}
OPF(op_movt) { R(o->d) = (R(o->d) & 0xFFFF) | o->imm; NEXT(o + 1); }

// ---------------------------------------------------------------- multiply, bit fields, extend
OPF(op_mul) { R(o->d) = R(o->n) * R(o->m); NEXT(o + 1); }
OPF(op_muls) { c->n = c->z = R(o->d) = R(o->n) * R(o->m); NEXT(o + 1); }
OPF(op_mla) { R(o->d) = R(o->n) * R(o->m) + R(o->s); NEXT(o + 1); }
OPF(op_mlas) { c->n = c->z = R(o->d) = R(o->n) * R(o->m) + R(o->s); NEXT(o + 1); }
OPF(op_mls) { R(o->d) = R(o->s) - R(o->n) * R(o->m); NEXT(o + 1); }
template <bool SIGNED, bool ACC, bool S> OPF(op_mull) {  // d = low, s = high
    u64 x = SIGNED ? (u64)((s64)(s32)R(o->n) * (s32)R(o->m)) : (u64)R(o->n) * R(o->m);
    if constexpr (ACC) x += R(o->d) | (u64)R(o->s) << 32;
    R(o->d) = (u32)x;
    R(o->s) = (u32)(x >> 32);
    if constexpr (S) { c->n = (u32)(x >> 32); c->z = (u32)x | (u32)(x >> 32); }
    NEXT(o + 1);
}
OPF(op_umaal) {
    u64 x = (u64)R(o->n) * R(o->m) + R(o->d) + R(o->s);
    R(o->d) = (u32)x; R(o->s) = (u32)(x >> 32);
    NEXT(o + 1);
}
inline s32 half(u32 v, bool top) { return top ? (s32)v >> 16 : (s16)v; }
OPF(op_smlaxy) {  // imm: bit 0 = top of n, bit 1 = top of m, bit 2 = accumulate
    u32 x = (u32)(half(R(o->n), o->imm & 1) * half(R(o->m), o->imm & 2));
    R(o->d) = x + (o->imm & 4 ? R(o->s) : 0);
    NEXT(o + 1);
}
OPF(op_smlawy) {
    u32 x = (u32)(((s64)(s32)R(o->n) * half(R(o->m), o->imm & 2)) >> 16);
    R(o->d) = x + (o->imm & 4 ? R(o->s) : 0);
    NEXT(o + 1);
}
OPF(op_smlalxy) {
    s64 x = (s64)(R(o->d) | (u64)R(o->s) << 32) + half(R(o->n), o->imm & 1) * half(R(o->m), o->imm & 2);
    R(o->d) = (u32)x; R(o->s) = (u32)((u64)x >> 32);
    NEXT(o + 1);
}
OPF(op_smmul) {  // imm: bit 0 = round, bit 1 = accumulate, bit 2 = subtract
    s64 p = (s64)(s32)R(o->n) * (s32)R(o->m);
    s64 a = o->imm & 6 ? (s64)((u64)R(o->s) << 32) : 0;
    u64 x = o->imm & 4 ? (u64)a - (u64)p : (u64)a + (u64)p;
    if (o->imm & 1) x += 0x80000000u;
    R(o->d) = (u32)(x >> 32);
    NEXT(o + 1);
}
template <bool SIGNED> OPF(op_div) {
    u32 a = R(o->n), b = R(o->m);
    if (!b) R(o->d) = 0;
    else if (SIGNED) R(o->d) = a == 0x80000000u && b == 0xFFFFFFFFu ? a : (u32)((s32)a / (s32)b);
    else R(o->d) = a / b;
    NEXT(o + 1);
}
OPF(op_ubfx) { R(o->d) = (R(o->n) >> o->s) & o->imm; NEXT(o + 1); }  // imm: mask
OPF(op_sbfx) { R(o->d) = (u32)((s32)(R(o->n) << o->m) >> o->s); NEXT(o + 1); }
OPF(op_bfi) { u32 v = o->n == 15 ? 0 : R(o->n); R(o->d) = (R(o->d) & ~o->imm) | ((v << o->s) & o->imm); NEXT(o + 1); }
template <int K> OPF(op_ext) {  // 0 sxtb 1 sxth 2 uxtb 3 uxth, 4 uxtb16; n == 15: no addition
    u32 v = std::rotr(R(o->m), o->s);
    if constexpr (K == 0) v = (u32)(s32)(s8)v;
    if constexpr (K == 1) v = (u32)(s32)(s16)v;
    if constexpr (K == 2) v &= 0xFF;
    if constexpr (K == 3) v &= 0xFFFF;
    if constexpr (K == 4) v &= 0xFF00FF;
    R(o->d) = o->n == 15 ? v : v + R(o->n);
    NEXT(o + 1);
}
OPF(op_clz) { u32 v = R(o->m); R(o->d) = v ? (u32)__builtin_clz(v) : 32; NEXT(o + 1); }
OPF(op_rev) { R(o->d) = __builtin_bswap32(R(o->m)); NEXT(o + 1); }
OPF(op_rev16) { R(o->d) = std::rotr(__builtin_bswap32(R(o->m)), 16); NEXT(o + 1); }
OPF(op_revsh) { R(o->d) = (u32)(s32)(s16)__builtin_bswap16((u16)R(o->m)); NEXT(o + 1); }
OPF(op_rbit) { R(o->d) = __builtin_bitreverse32(R(o->m)); NEXT(o + 1); }
template <bool TB> OPF(op_pkh) {
    u32 a = R(o->n), b = R(o->m);
    if constexpr (TB) R(o->d) = (a & 0xFFFF0000u) | ((u32)((s32)b >> (o->s ? o->s : 31)) & 0xFFFF);
    else R(o->d) = (a & 0xFFFF) | ((b << o->s) & 0xFFFF0000u);
    NEXT(o + 1);
}
template <bool SIGNED> OPF(op_sat) {  // imm: bits; m: 1 = shift right (s, 0 = 32), else left
    s32 v = (s32)R(o->n);
    v = o->m ? v >> (o->s ? o->s : 31) : (s32)((u32)v << o->s);
    s64 hi = SIGNED ? ((s64)1 << (o->imm - 1)) - 1 : ((s64)1 << o->imm) - 1, lo = SIGNED ? -hi - 1 : 0;
    s64 x = v < lo ? lo : v > hi ? hi : v;
    if (x != v) c->fpscr |= 0;  // the Q flag isn't kept: nothing reads it
    R(o->d) = (u32)x;
    NEXT(o + 1);
}

// ---------------------------------------------------------------- memory
template <typename T> OPF(op_ld) { R(o->d) = (u32)(s32)ld<T>(R(o->n) + o->imm); NEXT(o + 1); }
template <typename T> OPF(op_ldx) { R(o->d) = (u32)(s32)ld<T>(R(o->n) + (R(o->m) << o->s)); NEXT(o + 1); }
template <typename T> OPF(op_ldabs) { R(o->d) = (u32)(s32)ld<T>(o->imm); NEXT(o + 1); }
template <typename T> OPF(op_st) { st<T>(R(o->n) + o->imm, (T)R(o->d)); NEXT(o + 1); }
template <typename T> OPF(op_stx) { st<T>(R(o->n) + (R(o->m) << o->s), (T)R(o->d)); NEXT(o + 1); }
OPF(op_ldd) { u32 a = R(o->n) + o->imm, x = ld<u32>(a), y = ld<u32>(a + 4); R(o->d) = x; R(o->s) = y; NEXT(o + 1); }
OPF(op_std) { u32 a = R(o->n) + o->imm; st<u32>(a, R(o->d)); st<u32>(a + 4, R(o->s)); NEXT(o + 1); }
// load / store multiple. imm: register list, d: count, s: 1 = write back; DB addresses are below the base
template <bool DB> OPF(op_ldm) {
    u32 b = R(o->n), size = o->d * 4u, a = DB ? b - size : b;
    if (o->s) R(o->n) = DB ? a : b + size;
    for (u32 l = o->imm; l; l &= l - 1, a += 4) R(__builtin_ctz(l)) = ld<u32>(a);
    NEXT(o + 1);
}
template <bool DB> OPF(op_stm) {
    u32 b = R(o->n), size = o->d * 4u, a = DB ? b - size : b;
    for (u32 l = o->imm; l; l &= l - 1, a += 4) st<u32>(a, R(__builtin_ctz(l)));
    if (o->s) R(o->n) = DB ? b - size : b + size;
    NEXT(o + 1);
}
template <typename T> OPF(op_ldrex) {
    u32 a = R(o->n) + o->imm;
    T v = __atomic_load_n((T*)host(a), __ATOMIC_SEQ_CST);
    c->ex = true; c->ex_addr = a; c->ex_val = v;
    R(o->d) = (u32)v;
    if constexpr (sizeof(T) == 8) R(o->s) = (u32)((u64)v >> 32);
    NEXT(o + 1);
}
template <typename T> OPF(op_strex) {  // d = status, m = value (and s)
    u32 a = R(o->n) + o->imm;
    bool ok = false;
    if (c->ex && c->ex_addr == a) {
        T want = (T)c->ex_val, v = (T)R(o->m);
        if constexpr (sizeof(T) == 8) v |= (u64)R(o->s) << 32;
        ok = __atomic_compare_exchange_n((T*)host(a), &want, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    c->ex = false;
    R(o->d) = ok ? 0 : 1;
    NEXT(o + 1);
}
OPF(op_clrex) { c->ex = false; NEXT(o + 1); }
OPF(op_barrier) { __atomic_thread_fence(__ATOMIC_SEQ_CST); NEXT(o + 1); }

// ---------------------------------------------------------------- floating point
// d, n, m: numbers of 32-bit halves in ext (a double's lower half)
template <typename F> inline F fget(const Cpu* c, int i) { F v; memcpy(&v, &c->ext[i], sizeof v); return v; }
template <typename F> inline void fput(Cpu* c, int i, F v) { memcpy(&c->ext[i], &v, sizeof v); }
enum { FMLA, FMLS, FNMLS, FNMLA, FMUL, FNMUL, FADD, FSUB, FDIV, FMOV, FABS_, FNEG, FSQRT, N_FP };
template <typename F, int OP> OPF(op_fp) {
    if constexpr (OP == FMOV || OP == FABS_ || OP == FNEG) {  // on the bits, so NaNs pass unchanged
        using I = std::conditional_t<sizeof(F) == 4, u32, u64>;
        constexpr I sign = (I)1 << (sizeof(F) * 8 - 1);
        I v = fget<I>(c, o->m);
        if constexpr (OP == FABS_) v &= ~sign;
        if constexpr (OP == FNEG) v ^= sign;
        fput<I>(c, o->d, v);
    } else if constexpr (OP == FSQRT) {
        F a = fget<F>(c, o->m), x = std::sqrt(a);
        if (x != x && a == a) x = std::numeric_limits<F>::quiet_NaN();  // ARM's is positive, x86's negative
        fput<F>(c, o->d, x);
    } else {
        F a = fget<F>(c, o->n), b = fget<F>(c, o->m), x;
        if constexpr (OP == FMUL) x = a * b;
        if constexpr (OP == FNMUL) x = -(a * b);
        if constexpr (OP == FADD) x = a + b;
        if constexpr (OP == FSUB) x = a - b;
        if constexpr (OP == FDIV) { x = a / b; if (x != x && a == a && b == b) x = std::numeric_limits<F>::quiet_NaN(); }
        if constexpr (OP <= FNMLA) {
            F p = a * b, d = fget<F>(c, o->d);
            if constexpr (OP == FMLA) x = d + p;
            if constexpr (OP == FMLS) x = d + -p;
            if constexpr (OP == FNMLS) x = -d + p;
            if constexpr (OP == FNMLA) x = -d + -p;
        }
        fput<F>(c, o->d, x);
    }
    NEXT(o + 1);
}
template <typename F, bool ZERO> OPF(op_fcmp) {
    F a = fget<F>(c, o->d), b = ZERO ? (F)0 : fget<F>(c, o->m);
    u32 f = a == b ? 6 : a < b ? 8 : a > b ? 2 : 3;
    c->fpscr = (c->fpscr & 0x0FFFFFFF) | f << 28;
    NEXT(o + 1);
}
OPF(op_vmrs_flags) {
    u32 f = c->fpscr;
    c->n = f & 0x80000000u; c->z = (f & 0x40000000u) ? 0 : 1; c->c = f >> 29 & 1; c->v = f >> 28 & 1;
    NEXT(o + 1);
}
OPF(op_vmrs) { R(o->d) = c->fpscr; NEXT(o + 1); }
OPF(op_vmsr) { c->fpscr = R(o->d); NEXT(o + 1); }
OPF(op_fimm32) { c->ext[o->d] = o->imm; NEXT(o + 1); }
OPF(op_fimm64) { c->ext[o->d] = 0; c->ext[o->d + 1] = o->imm; NEXT(o + 1); }
OPF(op_f32_f64) { fput<float>(c, o->d, (float)fget<double>(c, o->m)); NEXT(o + 1); }
OPF(op_f64_f32) { fput<double>(c, o->d, (double)fget<float>(c, o->m)); NEXT(o + 1); }
template <typename F, typename I> OPF(op_i2f) { fput<F>(c, o->d, (F)(I)c->ext[o->m]); NEXT(o + 1); }
template <typename I> inline u32 f2i(double v) {
    if (v != v) return 0;
    constexpr double lo = std::is_signed_v<I> ? -2147483648.0 : 0.0, hi = std::is_signed_v<I> ? 2147483647.0 : 4294967295.0;
    return v <= lo ? (u32)(I)lo : v >= hi ? (u32)(I)hi : (u32)(I)v;
}
template <typename F, typename I, bool ZERO> OPF(op_f2i) {
    double v = fget<F>(c, o->m);
    if constexpr (!ZERO) {
        double w = std::floor(v), f = v - w;
        switch (c->fpscr >> 22 & 3) {
        case 0: v = f > 0.5 || (f == 0.5 && std::fmod(w, 2.0) != 0) ? w + 1 : w; break;
        case 1: v = std::ceil(v); break;
        case 2: v = w; break;
        }
    }
    c->ext[o->d] = f2i<I>(v);
    NEXT(o + 1);
}
// fixed point: s = fraction bits, imm bit 0 = unsigned, bit 1 = 16-bit
template <typename F> OPF(op_fx2f) {
    u32 v = c->ext[o->d];
    double x = o->imm & 2 ? (o->imm & 1 ? (double)(u16)v : (double)(s16)v) : (o->imm & 1 ? (double)v : (double)(s32)v);
    fput<F>(c, o->d, (F)std::ldexp(x, -(int)o->s));
    NEXT(o + 1);
}
template <typename F> OPF(op_f2fx) {
    double x = std::ldexp((double)fget<F>(c, o->d), o->s);
    u32 v;
    if (o->imm & 2) {
        double lo = o->imm & 1 ? 0 : -32768, hi = o->imm & 1 ? 65535 : 32767;
        v = x != x ? 0 : (u32)(s32)(x < lo ? lo : x > hi ? hi : x);
    } else v = o->imm & 1 ? f2i<u32>(x) : f2i<s32>(x);
    c->ext[o->d] = v;
    if constexpr (sizeof(F) == 8) c->ext[o->d + 1] = !(o->imm & 1) && (s32)v < 0 ? 0xFFFFFFFFu : 0;
    NEXT(o + 1);
}
OPF(op_vmov_rs) { R(o->d) = c->ext[o->m]; NEXT(o + 1); }
OPF(op_vmov_sr) { c->ext[o->m] = R(o->d); NEXT(o + 1); }
OPF(op_vmov_rrs) { u32 x = c->ext[o->m], y = c->ext[o->m + 1]; R(o->d) = x; R(o->s) = y; NEXT(o + 1); }
OPF(op_vmov_srr) { c->ext[o->m] = R(o->d); c->ext[o->m + 1] = R(o->s); NEXT(o + 1); }
OPF(op_vldr32) { c->ext[o->d] = ld<u32>(R(o->n) + o->imm); NEXT(o + 1); }
OPF(op_vstr32) { st<u32>(R(o->n) + o->imm, c->ext[o->d]); NEXT(o + 1); }
OPF(op_vldr64) { fput<u64>(c, o->d, ld<u64>(R(o->n) + o->imm)); NEXT(o + 1); }
OPF(op_vstr64) { st<u64>(R(o->n) + o->imm, fget<u64>(c, o->d)); NEXT(o + 1); }
// d = first, m = words, imm = words the base moves by, s: 1 = write back
template <bool LOAD, bool DB> OPF(op_vmulti) {
    u32 b = R(o->n), a = DB ? b - o->imm * 4 : b;
    if (o->s) R(o->n) = DB ? a : b + o->imm * 4;
    if constexpr (LOAD) memcpy(&c->ext[o->d], host(a), o->m * 4u);
    else memcpy(host(a), &c->ext[o->d], o->m * 4u);
    NEXT(o + 1);
}

// ---------------------------------------------------------------- decoder
struct Decoder {
    std::vector<Op> ops;
    u32 pc = 0;          // the instruction being decoded
    bool thumb = true;
    bool ended = false;  // nothing runs on past the last Op

    Op& add(Fn fn, u32 d = 0, u32 n = 0, u32 m = 0, u32 s = 0, u32 imm = 0) {
        Op o{};
        o.fn = fn; o.d = (u8)d; o.n = (u8)n; o.m = (u8)m; o.s = (u8)s; o.imm = imm; o.pc = pc;
        ops.push_back(o);
        return ops.back();
    }
    u32 pcval() const { return pc + (thumb ? 4 : 8); }
    void uses(std::initializer_list<u32> regs) {  // pc read as an ordinary register
        for (u32 r : regs) if (r == 15) { add(op_setpc, 0, 0, 0, 0, pcval()); return; }
    }
    void undef(u32 insn) { add(op_undefined, thumb, 0, 0, 0, insn); ended = true; }
    template <int C = 14> void jump(u32 to) { add(op_bcc_first<14>, 0, 0, 0, 0, to); ended = true; }
    void wrote_pc(bool interwork) {
        if (interwork) add(op_bx, 0, 0, 15); else add(op_jump15_thumb);
        ended = true;
    }
    static Fn skip_fn(int cc) {
        static constexpr Fn t[] = {op_skip<0>, op_skip<1>, op_skip<2>, op_skip<3>, op_skip<4>, op_skip<5>, op_skip<6>, op_skip<7>,
                                   op_skip<8>, op_skip<9>, op_skip<10>, op_skip<11>, op_skip<12>, op_skip<13>};
        return t[cc];
    }
    static Fn bcc_fn(int cc) {
        static constexpr Fn t[] = {op_bcc_first<0>, op_bcc_first<1>, op_bcc_first<2>, op_bcc_first<3>, op_bcc_first<4>, op_bcc_first<5>,
                                   op_bcc_first<6>, op_bcc_first<7>, op_bcc_first<8>, op_bcc_first<9>, op_bcc_first<10>, op_bcc_first<11>,
                                   op_bcc_first<12>, op_bcc_first<13>};
        return t[cc];
    }
    void call(u32 to, u32 ret) { add(op_bl_first, 0, 0, 0, 0, to).pc = ret; }

    // op with a register shifted by a constant, as encoded: type 0-3, amount 0-31
    void dp_shift(int op, bool s, u32 d, u32 n, u32 m, u32 type, u32 amt) {
        int sh = LSL_ + (int)type;
        if (type == 0 && !amt) sh = REG;
        else if (type == 3 && !amt) sh = RRX_;
        else if (!amt) amt = 32;
        uses({n, m});
        add(dp_fn(op, sh, s), d, n, m, amt);
    }
    void dp_imm(int op, bool s, u32 d, u32 n, u32 imm, bool carry = false) {
        uses({n});
        add(dp_fn(op, carry ? IMMC : IMM, s), d, n, 0, 0, imm);
    }

    // one load or store; type: 0 u8, 1 u16, 2 u32, 3 s8, 4 s16
    static Fn mem_fn(bool load, int type, int kind) {  // kind 0: constant offset, 1: register, 2: fixed address
        static constexpr Fn l[3][5] = {{op_ld<u8>, op_ld<u16>, op_ld<u32>, op_ld<s8>, op_ld<s16>},
                                       {op_ldx<u8>, op_ldx<u16>, op_ldx<u32>, op_ldx<s8>, op_ldx<s16>},
                                       {op_ldabs<u8>, op_ldabs<u16>, op_ldabs<u32>, op_ldabs<s8>, op_ldabs<s16>}};
        static constexpr Fn s[2][3] = {{op_st<u8>, op_st<u16>, op_st<u32>}, {op_stx<u8>, op_stx<u16>, op_stx<u32>}};
        return load ? l[kind][type] : s[kind][type];
    }
    void mem_imm(bool load, int type, u32 t, u32 n, u32 off, bool pre, bool wb) {
        if (n == 15 && load && pre && !wb) add(mem_fn(true, type, 2), t, 0, 0, 0, (pcval() & ~3u) + off);
        else {
            if (n == 15 || (!load && t == 15)) uses({15});
            if (pre && wb) { add(dp_fn(ADD, IMM, false), n, n, 0, 0, off); off = 0; }
            add(mem_fn(load, type, 0), t, n, 0, 0, pre ? off : 0);
            if (!pre) add(dp_fn(ADD, IMM, false), n, n, 0, 0, off);
        }
        if (load && t == 15) wrote_pc(true);
    }
    void multi(bool load, bool db, bool wb, u32 n, u32 list) {
        int count = std::popcount(list);
        if (load && (list >> n & 1)) wb = false;
        if (!load && (list >> 15 & 1)) uses({15});
        add(load ? (db ? op_ldm<true> : op_ldm<false>) : (db ? op_stm<true> : op_stm<false>), (u32)count, n, 0, wb, list);
        if (load && (list >> 15 & 1)) wrote_pc(true);
    }

    static u32 vfp_imm32(u32 b) { return (b & 0x80) << 24 | (b & 0x40 ? 0x3E000000u : 0x40000000u) | (b & 0x3F) << 19; }
    static u32 vfp_imm64(u32 b) { return (b & 0x80) << 24 | (b & 0x40 ? 0x3FC00000u : 0x40000000u) | (b & 0x3F) << 16; }
    template <typename F> static Fn fp_fn(int op) {
        static constexpr Fn t[] = {op_fp<F, FMLA>, op_fp<F, FMLS>, op_fp<F, FNMLS>, op_fp<F, FNMLA>, op_fp<F, FMUL>, op_fp<F, FNMUL>, op_fp<F, FADD>,
                                   op_fp<F, FSUB>, op_fp<F, FDIV>, op_fp<F, FMOV>, op_fp<F, FABS_>, op_fp<F, FNEG>, op_fp<F, FSQRT>};
        return t[op];
    }
    template <typename F> bool vfp_data(u32 i, u32 d, u32 n, u32 m, u32 sm, u32 sd) {
        constexpr bool dbl = sizeof(F) == 8;
        u32 k = (i >> 21 & 4) | (i >> 20 & 3), b6 = i >> 6 & 1, b7 = i >> 7 & 1;
        static constexpr int two[5][2] = {{FMLA, FMLS}, {FNMLS, FNMLA}, {FMUL, FNMUL}, {FADD, FSUB}, {FDIV, -1}};
        if (k < 5) {
            if (two[k][b6] < 0) return false;
            add(fp_fn<F>(two[k][b6]), d, n, m);
            return true;
        }
        if (k != 7) return false;
        u32 op2 = i >> 16 & 15;
        if (!b6) {
            u32 b = op2 << 4 | (i & 15);
            if (dbl) add(op_fimm64, d, 0, 0, 0, vfp_imm64(b)); else add(op_fimm32, d, 0, 0, 0, vfp_imm32(b));
            return true;
        }
        switch (op2) {
        case 0: add(fp_fn<F>(b7 ? FABS_ : FMOV), d, 0, m); return true;
        case 1: add(fp_fn<F>(b7 ? FSQRT : FNEG), d, 0, m); return true;
        case 4: add(op_fcmp<F, false>, d, 0, m); return true;
        case 5: add(op_fcmp<F, true>, d); return true;
        case 7:
            if (!b7) return false;
            if (dbl) add(op_f32_f64, sd, 0, m); else add(op_f64_f32, ((i >> 12 & 15) | (i >> 18 & 16)) * 2, 0, m);
            return true;
        case 8: add(b7 ? op_i2f<F, s32> : op_i2f<F, u32>, d, 0, sm); return true;
        case 12: add(b7 ? op_f2i<F, u32, true> : op_f2i<F, u32, false>, sd, 0, m); return true;
        case 13: add(b7 ? op_f2i<F, s32, true> : op_f2i<F, s32, false>, sd, 0, m); return true;
        case 10: case 11: case 14: case 15: {
            u32 size = b7 ? 32 : 16, frac = size - ((i & 15) << 1 | (i >> 5 & 1));
            add(op2 & 4 ? op_f2fx<F> : op_fx2f<F>, d, 0, 0, frac, (op2 & 1) | (b7 ? 0 : 2));
            return true;
        }
        }
        return false;
    }
    bool vfp(u32 i) {  // the lower 28 bits are the same in both instruction sets
        if ((i & 0xE00) != 0xA00) return false;
        bool dbl = i >> 8 & 1;
        u32 vd = i >> 12 & 15, vn = i >> 16 & 15, vm = i & 15, D = i >> 22 & 1, N = i >> 7 & 1, M = i >> 5 & 1;
        u32 sd = vd << 1 | D, sm = vm << 1 | M, dd = (D << 4 | vd) * 2, dn = (N << 4 | vn) * 2, dm = (M << 4 | vm) * 2;
        if ((i >> 24 & 15) == 14) {
            if (!(i & 0x10)) return dbl ? vfp_data<double>(i, dd, dn, dm, sm, sd) : vfp_data<float>(i, sd, vn << 1 | N, sm, sm, sd);
            u32 k = i >> 21 & 7;
            bool load = i >> 20 & 1;
            if (dbl) {  // vmov.32 to or from one half of a double
                if (k > 1 || (i & 0x60)) return false;
                add(load ? op_vmov_rs : op_vmov_sr, vd, 0, dn + k);
                return true;
            }
            if (k == 0) { add(load ? op_vmov_rs : op_vmov_sr, vd, 0, vn << 1 | N); return true; }
            if (k == 7 && vn == 1) { add(load ? (vd == 15 ? op_vmrs_flags : op_vmrs) : op_vmsr, vd); return true; }
            return false;
        }
        if ((i >> 21 & 0x7F) == 0x62) {  // two core registers
            add(i >> 20 & 1 ? op_vmov_rrs : op_vmov_srr, vd, 0, dbl ? dm : sm, vn);
            return true;
        }
        bool P = i >> 24 & 1, U = i >> 23 & 1, W = i >> 21 & 1, load = i >> 20 & 1;
        u32 imm = (i & 0xFF) * 4, first = dbl ? dd : sd;
        if (P && !W) {
            u32 n = vn, off = U ? imm : 0u - imm;
            if (n == 15) { add(op_setpc, 0, 0, 0, 0, pcval() & ~3u); }
            add(dbl ? (load ? op_vldr64 : op_vstr64) : (load ? op_vldr32 : op_vstr32), first, n, 0, 0, off);
            return true;
        }
        if (P == U) return false;
        u32 words = i & 0xFF;
        add(load ? (P ? op_vmulti<true, true> : op_vmulti<true, false>) : (P ? op_vmulti<false, true> : op_vmulti<false, false>), first, vn,
            dbl ? words & ~1u : words, W, words);
        return true;
    }

    // ---- Thumb
    static u32 expand(u32 imm12, bool& carry) {
        carry = false;
        u32 b = imm12 & 0xFF;
        if (!(imm12 >> 10)) switch (imm12 >> 8 & 3) {
            case 0: return b;
            case 1: return b << 16 | b;
            case 2: return b << 24 | b << 8;
            default: return b * 0x01010101u;
        }
        carry = true;
        return std::rotr(0x80u | (b & 0x7F), (int)(imm12 >> 7));
    }
    void thumb16(u32 h, bool it) {
        u32 d = h & 7, n = h >> 3 & 7, m = h >> 6 & 7, d8 = h >> 8 & 7, i5 = h >> 6 & 31, i8 = h & 0xFF;
        bool s = !it;
        switch (h >> 11) {
        case 0: case 1: case 2: dp_shift(MOV, s, d, 0, n, h >> 11, i5); return;
        case 3: {
            int op = h >> 9 & 1 ? SUB : ADD;
            if (h >> 10 & 1) dp_imm(op, s, d, n, m); else dp_shift(op, s, d, n, m, 0, 0);
            return;
        }
        case 4: dp_imm(MOV, s, d8, 0, i8); return;
        case 5: dp_imm(CMP, true, 0, d8, i8); return;
        case 6: dp_imm(ADD, s, d8, d8, i8); return;
        case 7: dp_imm(SUB, s, d8, d8, i8); return;
        case 8: {
            if (h >> 10 & 1) {
                u32 hm = h >> 3 & 15, hd = (h >> 4 & 8) | d;
                switch (h >> 8 & 3) {
                case 0: dp_shift(ADD, false, hd, hd, hm, 0, 0); if (hd == 15) wrote_pc(false); return;
                case 1: dp_shift(CMP, true, 0, hd, hm, 0, 0); return;
                case 2: dp_shift(MOV, false, hd, 0, hm, 0, 0); if (hd == 15) wrote_pc(false); return;
                default:
                    uses({hm});
                    if (h & 0x80) add(op_blx, 0, 0, hm).pc = (pc + 2) | 1;
                    else { add(op_bx, 0, 0, hm); ended = true; }
                    return;
                }
            }
            static constexpr int map[16] = {AND, EOR, -1, -2, -3, ADC, SBC, -4, TST, RSB, CMP, CMN, ORR, -5, BIC, MVN};
            int op = map[h >> 6 & 15];
            if (op == -5) add(s ? op_muls : op_mul, d, n, d);
            else if (op < 0) add(dp_fn(MOV, LSLR - 1 - op, s), d, 0, d, n);
            else if (op == RSB) dp_imm(RSB, s, d, n, 0);
            else dp_shift(op, s || op == TST || op == CMP || op == CMN, d, d, n, 0, 0);
            return;
        }
        case 9: add(op_ldabs<u32>, d8, 0, 0, 0, (pcval() & ~3u) + i8 * 4); return;
        case 10: case 11: {
            static constexpr struct { bool l; int t; } k[8] = {{0, 2}, {0, 1}, {0, 0}, {1, 3}, {1, 2}, {1, 1}, {1, 0}, {1, 4}};
            auto& e = k[h >> 9 & 7];
            add(mem_fn(e.l, e.t, 1), d, n, m, 0);
            return;
        }
        case 12: case 13: add(mem_fn(h >> 11 & 1, 2, 0), d, n, 0, 0, i5 * 4); return;
        case 14: case 15: add(mem_fn(h >> 11 & 1, 0, 0), d, n, 0, 0, i5); return;
        case 16: case 17: add(mem_fn(h >> 11 & 1, 1, 0), d, n, 0, 0, i5 * 2); return;
        case 18: case 19: add(mem_fn(h >> 11 & 1, 2, 0), d8, 13, 0, 0, i8 * 4); return;
        case 20: dp_imm(MOV, false, d8, 0, (pcval() & ~3u) + i8 * 4); return;
        case 21: dp_imm(ADD, false, d8, 13, i8 * 4); return;
        case 22: case 23: break;
        case 24: multi(false, false, true, d8, i8); return;
        case 25: multi(true, false, true, d8, i8); return;
        case 26: case 27: {
            u32 cc = h >> 8 & 15;
            if (cc >= 14) { undef(h); return; }
            add(bcc_fn((int)cc), 0, 0, 0, 0, (pcval() + (u32)((s32)(s8)i8 * 2)) | 1);
            return;
        }
        case 28: jump((pcval() + (u32)((s32)(h << 21) >> 20)) | 1); return;
        }
        if ((h & 0xF500) == 0xB100) {  // cbz, cbnz
            u32 to = pcval() + ((h >> 3 & 31) << 1 | (h >> 9 & 1) << 6);
            add(h >> 11 & 1 ? op_cbz_first<true> : op_cbz_first<false>, 0, d, 0, 0, to | 1);
            return;
        }
        switch (h >> 8 & 15) {
        case 0: dp_imm(h & 0x80 ? SUB : ADD, false, 13, 13, (h & 0x7F) * 4); return;
        case 2: {
            static constexpr Fn k[] = {op_ext<1>, op_ext<0>, op_ext<3>, op_ext<2>};
            add(k[h >> 6 & 3], d, 15, n, 0);
            return;
        }
        case 4: case 5: multi(false, true, true, 13, i8 | (h & 0x100) << 6); return;
        case 6: add(op_nop); return;
        case 10:
            if ((h >> 6 & 3) == 2) { undef(h); return; }
            add((h >> 6 & 3) == 0 ? op_rev : (h >> 6 & 3) == 1 ? op_rev16 : op_revsh, d, 0, n);
            return;
        case 12: case 13: multi(true, false, true, 13, i8 | (h & 0x100) << 7); return;
        case 15: add(op_nop); return;  // hints; IT is handled by the caller
        }
        undef(h);
    }
    void thumb32(u32 h1, u32 h2) {
        const u32 i = h1 << 16 | h2;
        const u32 op1 = h1 >> 11 & 3, op2 = h1 >> 4 & 0x7F, n = h1 & 15, d = h2 >> 8 & 15, t = h2 >> 12, m = h2 & 15;
        const u32 imm12 = (h1 >> 10 & 1) << 11 | (h2 >> 12 & 7) << 8 | (h2 & 0xFF);
        if (op2 & 0x40 && op1 != 2) {  // coprocessor space
            if ((h1 & 0x1000) || !vfp(i & 0x0FFFFFFF)) undef(i);
            return;
        }
        auto dp = [&](u32 op, bool s, auto&& emit) {
            static constexpr int map[16] = {AND, BIC, ORR, ORN, EOR, -1, -1, -1, ADD, -1, ADC, SBC, -1, SUB, RSB, -1};
            int k = map[op];
            if (k < 0) { undef(i); return; }
            if (d == 15 && s) k = k == AND ? TST : k == EOR ? TEQ : k == ADD ? CMN : k == SUB ? CMP : k;
            if (n == 15) k = k == ORR ? MOV : k == ORN ? MVN : k;
            emit(k, s, k == MOV || k == MVN ? 0 : n);
        };
        if (op1 == 1) {
            if (op2 & 0x20) {
                bool s = h1 >> 4 & 1;
                u32 type = h2 >> 4 & 3, amt = (h2 >> 12 & 7) << 2 | (h2 >> 6 & 3);
                if ((h1 >> 5 & 15) == 6) { add(h2 & 0x20 ? op_pkh<true> : op_pkh<false>, d, n, m, amt); return; }
                dp(h1 >> 5 & 15, s, [&](int k, bool f, u32 rn) { dp_shift(k, f, d, rn, m, type, amt); });
                return;
            }
            bool load = h1 >> 4 & 1, W = h1 >> 5 & 1;
            if (!(op2 & 4)) {
                u32 k = h1 >> 7 & 3;
                if (k != 1 && k != 2) { undef(i); return; }
                multi(load, k == 2, W, n, h2);
                return;
            }
            bool P = h1 >> 8 & 1, U = h1 >> 7 & 1;
            u32 off = (h2 & 0xFF) * 4;
            if (P || W) {  // ldrd, strd
                if (!U) off = 0u - off;
                if (n == 15) add(op_setpc, 0, 0, 0, 0, pcval() & ~3u);
                if (P && W) { add(dp_fn(ADD, IMM, false), n, n, 0, 0, off); off = 0; }
                add(load ? op_ldd : op_std, t, n, 0, d, P ? off : 0);
                if (!P) add(dp_fn(ADD, IMM, false), n, n, 0, 0, off);
                return;
            }
            if (!U) { add(load ? op_ldrex<u32> : op_strex<u32>, load ? t : d, n, t, 0, off); return; }
            switch (h2 >> 4 & 15) {
            case 0: add(op_tb<1>, 0, n, m, 0, pcval()); ended = true; return;
            case 1: add(op_tb<2>, 0, n, m, 0, pcval()); ended = true; return;
            case 4: add(load ? op_ldrex<u8> : op_strex<u8>, load ? t : m, n, t); return;
            case 5: add(load ? op_ldrex<u16> : op_strex<u16>, load ? t : m, n, t); return;
            case 7: add(load ? op_ldrex<u64> : op_strex<u64>, load ? t : m, n, t, d); return;
            }
            undef(i);
            return;
        }
        if (op1 == 2) {
            if (h2 & 0x8000) {
                u32 S = h1 >> 10 & 1, J1 = h2 >> 13 & 1, J2 = h2 >> 11 & 1;
                if ((h2 & 0x5000) == 0) {
                    u32 cc = h1 >> 6 & 15;
                    if (cc >= 14) {  // system instructions
                        if ((h1 & 0xFFF0) == 0xF3B0) { add((h2 >> 4 & 15) == 2 ? op_clrex : op_barrier); return; }
                        if ((h1 & 0xFFF0) == 0xF3A0) { add(op_nop); return; }
                        undef(i);
                        return;
                    }
                    u32 off = (0u - S) << 20 | J2 << 19 | J1 << 18 | (h1 & 0x3F) << 12 | (h2 & 0x7FF) << 1;
                    add(bcc_fn((int)cc), 0, 0, 0, 0, (pcval() + off) | 1);
                    return;
                }
                u32 off = (0u - S) << 24 | (~(J1 ^ S) & 1) << 23 | (~(J2 ^ S) & 1) << 22 | (h1 & 0x3FF) << 12 | (h2 & 0x7FF) << 1;
                switch (h2 >> 12 & 5) {
                case 1: jump((pcval() + off) | 1); return;
                case 4: call(((pcval() & ~3u) + off) & ~3u, (pc + 4) | 1); return;
                case 5: call((pcval() + off) | 1, (pc + 4) | 1); return;
                }
                undef(i);
                return;
            }
            if (!(op2 & 0x20)) {
                bool cy;
                u32 v = expand(imm12, cy);
                dp(h1 >> 5 & 15, h1 >> 4 & 1, [&](int k, bool f, u32 rn) { dp_imm(k, f, d, rn, v, cy); });
                return;
            }
            u32 lsb = (h2 >> 12 & 7) << 2 | (h2 >> 6 & 3), w = h2 & 31;
            switch (op2 & 0x1F) {
            case 0: case 10: {
                bool sub = (op2 & 0x1F) == 10;
                if (n == 15) dp_imm(MOV, false, d, 0, (pcval() & ~3u) + (sub ? 0u - imm12 : imm12));
                else dp_imm(sub ? SUB : ADD, false, d, n, imm12);
                return;
            }
            case 4: dp_imm(MOV, false, d, 0, n << 12 | imm12); return;
            case 12: add(op_movt, d, 0, 0, 0, (n << 12 | imm12) << 16); return;
            case 16: case 18: add(op_sat<true>, d, n, h1 >> 5 & 1, lsb, w + 1); return;
            case 24: case 26: add(op_sat<false>, d, n, h1 >> 5 & 1, lsb, w); return;
            case 20: add(op_sbfx, d, n, 31 - lsb - w, 31 - w); return;
            case 28: add(op_ubfx, d, n, 0, lsb, w == 31 ? ~0u : (2u << w) - 1); return;
            case 22: add(op_bfi, d, n, 0, lsb, (w == 31 ? ~0u : (2u << w) - 1) & ~((1u << lsb) - 1)); return;
            }
            undef(i);
            return;
        }
        // op1 == 3
        if (!(op2 & 0x60) && ((op2 & 0x71) == 0 || (op2 & 1))) {
            bool load = h1 >> 4 & 1, sign = h1 >> 8 & 1;
            u32 size = h1 >> 5 & 3;
            if (size == 3 || (sign && size == 2)) { undef(i); return; }
            int type = sign ? 3 + (int)size : (int)size;
            if (load && t == 15 && size != 2) { add(op_nop); return; }  // preload hints
            if (n == 15) { mem_imm(load, type, t, 15, h1 & 0x80 ? h2 & 0xFFF : 0u - (h2 & 0xFFF), true, false); return; }
            if (h1 & 0x80) { mem_imm(load, type, t, n, h2 & 0xFFF, true, false); return; }
            if (h2 & 0x800) {
                u32 off = h2 & 0xFF;
                bool P = h2 >> 10 & 1, U = h2 >> 9 & 1, W = h2 >> 8 & 1;
                if (!U) off = 0u - off;
                if (!P && !W) { undef(i); return; }
                mem_imm(load, type, t, n, off, P, W);
                return;
            }
            if (h2 & 0x7C0) { undef(i); return; }
            add(mem_fn(load, type, 1), t, n, m, h2 >> 4 & 3);
            if (load && t == 15) wrote_pc(true);
            return;
        }
        if ((op2 & 0x70) == 0x20) {
            u32 k = h2 >> 4 & 15, o1 = h1 >> 4 & 15;
            if (k == 0) { add(dp_fn(MOV, LSLR + (int)(o1 >> 1 & 3), o1 & 1), d, 0, n, m); if (o1 >= 8) undef(i); return; }
            if (k >= 8 && o1 < 6) {
                static constexpr Fn f[6] = {op_ext<1>, op_ext<3>, nullptr, op_ext<4>, op_ext<0>, op_ext<2>};
                if (f[o1]) { add(f[o1], d, n, m, (k & 3) * 8); return; }
            }
            if ((k & 12) == 8) {
                if (o1 == 9) { static constexpr Fn f[4] = {op_rev, op_rev16, op_rbit, op_revsh}; add(f[k & 3], d, 0, m); return; }
                if (o1 == 11 && k == 8) { add(op_clz, d, 0, m); return; }
            }
            undef(i);
            return;
        }
        if ((op2 & 0x78) == 0x30) {
            u32 a = t, k = h2 >> 4 & 3;
            switch (h1 >> 4 & 7) {
            case 0:
                if (k == 0) { if (a == 15) add(op_mul, d, n, m); else add(op_mla, d, n, m, a); return; }
                if (k == 1) { add(op_mls, d, n, m, a); return; }
                break;
            case 1: add(op_smlaxy, d, n, m, a, (k >> 1) | (k & 1) << 1 | (a == 15 ? 0 : 4)); return;
            case 3: add(op_smlawy, d, n, m, a, (k & 1) << 1 | (a == 15 ? 0 : 4)); return;
            case 5: add(op_smmul, d, n, m, a, (k & 1) | (a == 15 ? 0 : 2)); return;
            case 6: add(op_smmul, d, n, m, a, (k & 1) | 4); return;
            }
            undef(i);
            return;
        }
        if ((op2 & 0x78) == 0x38) {
            u32 k = h2 >> 4 & 15;
            switch (h1 >> 4 & 7) {
            case 0: if (!k) { add(op_mull<true, false, false>, t, n, m, d); return; } break;
            case 1: if (k == 15) { add(op_div<true>, d, n, m); return; } break;
            case 2: if (!k) { add(op_mull<false, false, false>, t, n, m, d); return; } break;
            case 3: if (k == 15) { add(op_div<false>, d, n, m); return; } break;
            case 4:
                if (!k) { add(op_mull<true, true, false>, t, n, m, d); return; }
                if ((k & 12) == 8) { add(op_smlalxy, t, n, m, d, (k >> 1 & 1) | (k & 1) << 1); return; }
                break;
            case 6:
                if (!k) { add(op_mull<false, true, false>, t, n, m, d); return; }
                if (k == 6) { add(op_umaal, t, n, m, d); return; }
                break;
            }
        }
        undef(i);
    }

    // ---- ARM
    void arm_body(u32 i) {
        const u32 n = i >> 16 & 15, d = i >> 12 & 15, s = i >> 8 & 15, m = i & 15;
        const bool S = i >> 20 & 1, P = i >> 24 & 1, U = i >> 23 & 1, W = i >> 21 & 1;
        auto dp = [&](int kind, u32 imm, bool cy) {  // kind 0: constant, 1: register
            int op = (int)(i >> 21 & 15);
            u32 rn = op == MOV || op == MVN ? 0 : n;
            if (d == 15 && S && !(op >= TST && op <= CMN)) { undef(i); return; }
            if (!kind) dp_imm(op, S, d, rn, imm, cy);
            else if (i & 0x10) { uses({rn, m}); add(dp_fn(op, LSLR + (int)(i >> 5 & 3), S), d, rn, m, s); }
            else dp_shift(op, S, d, rn, m, i >> 5 & 3, i >> 7 & 31);
            if (d == 15 && !(op >= TST && op <= CMN)) wrote_pc(true);
        };
        // an access whose offset is already in scratch register 16
        auto by_reg = [&](bool load, int type) {
            uses({n});
            add(dp_fn(U ? ADD : SUB, REG, false), 17, n, 16);
            if (!P) add(dp_fn(MOV, REG, false), 18, 0, n);
            if (!P || W) add(dp_fn(MOV, REG, false), n, 0, 17);
            if (type == 5) add(load ? op_ldd : op_std, d, P ? 17 : 18, 0, d + 1);
            else add(mem_fn(load, type, 0), d, P ? 17 : 18);
            if (load && d == 15) wrote_pc(true);
        };
        switch (i >> 25 & 7) {
        case 0:
            if ((i & 0x90) == 0x90) {
                u32 k = i >> 5 & 3;
                if (k == 0) {
                    if (i >> 24 & 1) {  // exclusives (swp isn't used)
                        bool load = S;
                        switch (i >> 21 & 7) {
                        case 4: add(load ? op_ldrex<u32> : op_strex<u32>, d, n, m); return;
                        case 5: add(load ? op_ldrex<u64> : op_strex<u64>, d, n, m, load ? d + 1 : m + 1); return;
                        case 6: add(load ? op_ldrex<u8> : op_strex<u8>, d, n, m); return;
                        case 7: add(load ? op_ldrex<u16> : op_strex<u16>, d, n, m); return;
                        }
                        break;
                    }
                    switch (i >> 21 & 7) {  // here n is the destination, d the addend
                    case 0: add(S ? op_muls : op_mul, n, m, s); return;
                    case 1: add(S ? op_mlas : op_mla, n, m, s, d); return;
                    case 2: add(op_umaal, d, m, s, n); return;
                    case 3: add(op_mls, n, m, s, d); return;
                    case 4: add(S ? op_mull<false, false, true> : op_mull<false, false, false>, d, m, s, n); return;
                    case 5: add(S ? op_mull<false, true, true> : op_mull<false, true, false>, d, m, s, n); return;
                    case 6: add(S ? op_mull<true, false, true> : op_mull<true, false, false>, d, m, s, n); return;
                    case 7: add(S ? op_mull<true, true, true> : op_mull<true, true, false>, d, m, s, n); return;
                    }
                }
                bool load = S;
                int type = k == 1 ? 1 : k == 2 ? 3 : 4;
                if (!S && k >= 2) { load = k == 2; type = 5; }
                if (i >> 22 & 1) {
                    u32 off = (i >> 4 & 0xF0) | m;
                    if (!U) off = 0u - off;
                    if (type != 5) { mem_imm(load, type, d, n, off, P, W); return; }
                    add(dp_fn(MOV, IMM, false), 16, 0, 0, 0, (i >> 4 & 0xF0) | m);
                } else add(dp_fn(MOV, REG, false), 16, 0, m);
                by_reg(load, type);
                return;
            }
            if ((i >> 23 & 3) == 2 && !S) {  // miscellaneous
                u32 k = i >> 4 & 15, o = i >> 21 & 3;
                if (k == 1 && o == 1) { uses({m}); add(op_bx, 0, 0, m); ended = true; return; }
                if (k == 3 && o == 1) { add(op_blx, 0, 0, m).pc = pc + 4; return; }
                if (k == 1 && o == 3) { add(op_clz, d, 0, m); return; }
                if ((k & 9) == 8) {
                    u32 x = k >> 1 & 1, y = k >> 2 & 1;
                    if (o == 0) { add(op_smlaxy, n, m, s, d, x | y << 1 | 4); return; }
                    if (o == 1) { add(op_smlawy, n, m, s, d, y << 1 | (x ? 0 : 4)); return; }
                    if (o == 2) { add(op_smlalxy, d, m, s, n, x | y << 1); return; }
                    add(op_smlaxy, n, m, s, d, x | y << 1);
                    return;
                }
                break;
            }
            dp(1, 0, false);
            return;
        case 1: {
            u32 k = i >> 20 & 31;
            if (k == 16) { dp_imm(MOV, false, d, 0, n << 12 | (i & 0xFFF)); return; }
            if (k == 20) { add(op_movt, d, 0, 0, 0, (n << 12 | (i & 0xFFF)) << 16); return; }
            if (k == 18) { add(op_nop); return; }
            u32 rot = (i >> 8 & 15) * 2;
            dp(0, std::rotr(i & 0xFF, (int)rot), rot != 0);
            return;
        }
        case 2: mem_imm(S, i >> 22 & 1 ? 0 : 2, d, n, U ? i & 0xFFF : 0u - (i & 0xFFF), P, W); return;
        case 3:
            if (!(i & 0x10)) {
                dp_shift(MOV, false, 16, 0, m, i >> 5 & 3, i >> 7 & 31);
                by_reg(S, i >> 22 & 1 ? 0 : 2);
                return;
            }
            {
                u32 k = i >> 20 & 31, k2 = i >> 5 & 7, lsb = i >> 7 & 31, w = i >> 16 & 31;
                if (k == 8 && !(k2 & 1)) { u32 sh = i >> 7 & 31; add(i & 0x40 ? op_pkh<true> : op_pkh<false>, d, n, m, sh); return; }
                if (k2 == 3 && k >= 8 && k < 16) {
                    static constexpr Fn f[8] = {nullptr, nullptr, op_ext<0>, op_ext<1>, op_ext<4>, nullptr, op_ext<2>, op_ext<3>};
                    if (f[k - 8]) { add(f[k - 8], d, n, m, (i >> 10 & 3) * 8); return; }
                }
                if (k == 11 && k2 == 1) { add(op_rev, d, 0, m); return; }
                if (k == 11 && k2 == 5) { add(op_rev16, d, 0, m); return; }
                if (k == 15 && k2 == 1) { add(op_rbit, d, 0, m); return; }
                if (k == 15 && k2 == 5) { add(op_revsh, d, 0, m); return; }
                if ((k & 30) == 10 && !(k2 & 1)) { add(op_sat<true>, d, m, k2 >> 1 & 1, lsb, w + 1); return; }
                if ((k & 30) == 14 && !(k2 & 1)) { add(op_sat<false>, d, m, k2 >> 1 & 1, lsb, w); return; }
                if ((k & 30) == 26 && (k2 & 3) == 2) { add(op_sbfx, d, m, 31 - lsb - w, 31 - w); return; }
                if ((k & 30) == 30 && (k2 & 3) == 2) { add(op_ubfx, d, m, 0, lsb, w == 31 ? ~0u : (2u << w) - 1); return; }
                if ((k & 30) == 28 && (k2 & 3) == 0) { add(op_bfi, d, m, 0, lsb, (w == 31 ? ~0u : (2u << w) - 1) & ~((1u << lsb) - 1)); return; }
                if (k == 21 && (k2 & 6) == 0) { add(op_smmul, n, m, s, d, (k2 & 1) | (d == 15 ? 0 : 2)); return; }
                if (k == 21 && (k2 & 6) == 6) { add(op_smmul, n, m, s, d, (k2 & 1) | 4); return; }
            }
            break;
        case 4: {
            u32 list = i & 0xFFFF, bytes = (u32)std::popcount(list) * 4;
            if (i >> 22 & 1) break;
            if (P == U) {  // ib and da: move the base by one word around the common forms
                u32 adj = P ? 4u : 0u - 4u;
                add(dp_fn(ADD, IMM, false), 16, n, 0, 0, P ? 4 : 0u - bytes + 4);
                if (W && !(S && (list >> n & 1))) {
                    if (!S && (list >> n & 1)) break;
                    add(dp_fn(ADD, IMM, false), n, n, 0, 0, P ? bytes : 0u - bytes);
                }
                (void)adj;
                add(S ? op_ldm<false> : op_stm<false>, (u32)std::popcount(list), 16, 0, 0, list);
                if (S && (list >> 15 & 1)) wrote_pc(true);
                return;
            }
            multi(S, P, W, n, list);
            return;
        }
        case 5: {
            u32 to = pcval() + (u32)((s32)(i << 8) >> 6);
            if (P) call(to, pc + 4); else jump(to);
            return;
        }
        case 6:
            if (vfp(i & 0x0FFFFFFF)) return;
            break;
        case 7:
            if (!P) { if (vfp(i & 0x0FFFFFFF)) return; break; }
            if ((i & 0xFFFFFF) == 0xFFFFFF) { add(op_return); ended = true; }
            else add(op_hle, 0, 0, 0, 0, i & 0xFFFFFF);
            return;
        }
        undef(i);
    }
    void arm_insn(u32 i) {
        u32 cc = i >> 28;
        if (cc == 15) {
            if ((i >> 25 & 7) == 5) { call((pcval() + (u32)((s32)(i << 8) >> 6) + (i >> 23 & 2)) | 1, pc + 4); return; }
            if ((i & 0x0FF000F0) == 0x05700010) { add(op_clrex); return; }
            if ((i & 0x0FF00000) == 0x05700000) { add(op_barrier); return; }
            if ((i & 0x0D700000) == 0x05500000 || (i & 0x0D700000) == 0x05100000) { add(op_nop); return; }  // pld
            undef(i);
            return;
        }
        if (cc < 14) guarded((int)cc, [&] { arm_body(i); }); else arm_body(i);
    }
    // the Ops made by f only run when the condition holds
    template <typename Fun> void guarded(int cc, Fun&& f) {
        size_t at = ops.size();
        add(skip_fn(cc));
        f();
        ops[at].imm = (u32)(ops.size() - at);
        ended = false;
    }
};

inline std::mutex g_decode_mtx;
inline Op* g_arena;
inline size_t g_arena_left;
inline size_t g_ops_total;

inline Op* find_slow(u32 addr) {
    if (addr >= 0xFFFF0000u) addr = kuser_page() + (addr - 0xFFFF0000u);
    std::lock_guard<std::mutex> lk(g_decode_mtx);
    const bool thumb = addr & 1;
    u32 pc = addr & ~1u;
    if (pc - g_table_base >= g_table_size) undefined(nullptr, pc, 0, thumb);
    auto slot = [](u32 a) -> Op*& { return g_table[(a - g_table_base) >> 1]; };
    if (Op* o = slot(pc)) return o;
    Decoder dec;
    dec.thumb = thumb;
    std::vector<std::pair<u32, size_t>> starts;
    for (int count = 0; !dec.ended; count++) {
        dec.pc = pc;
        if (count && (count >= 400 || slot(pc))) { dec.jump(pc | (thumb ? 1 : 0)); break; }
        starts.push_back({pc, dec.ops.size()});
        if (!thumb) { dec.arm_insn(mem::r32(pc)); pc += 4; continue; }
        auto one = [&](bool it) {
            dec.pc = pc;
            u32 h = mem::r16(pc);
            if (h >= 0xE800) { dec.thumb32(h, mem::r16(pc + 2)); pc += 4; }
            else { dec.thumb16(h, it); pc += 2; }
        };
        u32 h = mem::r16(pc);
        if ((h & 0xFF00) == 0xBF00 && (h & 15)) {  // IT: up to four conditional instructions
            u32 cc = h >> 4 & 15, mask = h & 15;
            int len = 4 - __builtin_ctz(mask);
            pc += 2;
            for (int i = 0; i < len; i++) {
                int k = i == 0 ? (int)cc : (int)((cc & 14) | (mask >> (4 - i) & 1));
                if (k >= 14) one(true); else dec.guarded(k, [&] { one(true); });
            }
            continue;
        }
        one(false);
    }
    size_t n = dec.ops.size();
    if (g_arena_left < n) { g_arena_left = std::max<size_t>(n, 16384); g_arena = new Op[g_arena_left]; }
    Op* at = g_arena;
    g_arena += n; g_arena_left -= n; g_ops_total += n;
    memcpy(at, dec.ops.data(), n * sizeof(Op));
    for (auto& [a, i] : starts) if (!slot(a)) __atomic_store_n(&slot(a), at + i, __ATOMIC_RELEASE);
    return at;
}

inline void run(Cpu* c, u32 addr) {
    Op* o = find(addr);
    o->fn(c, o);
}
}  // namespace arm
