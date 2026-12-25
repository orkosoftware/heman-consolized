// Bionic libc / libm / libdl / libz replacements.
#include "shared.h"
#include <cmath>
#include <ctime>
#include <cwctype>
#include <cerrno>
#include <thread>
#include <chrono>
#include <random>
#include <unordered_map>
#include <zlib.h>

using namespace mem;

// ---------------------------------------------------------------- memory
HLE(malloc) { c.ret(mem::malloc(c.arg(0))); }
HLE(calloc) { c.ret(mem::calloc(c.arg(0), c.arg(1))); }
HLE(realloc) { c.ret(mem::realloc(c.arg(0), c.arg(1))); }
HLE(free) { mem::free(c.arg(0)); }
HLE(memcpy) { if (c.arg(2)) memcpy(ptr(c.arg(0)), ptr(c.arg(1)), c.arg(2)); }
HLE(memmove) { if (c.arg(2)) memmove(ptr(c.arg(0)), ptr(c.arg(1)), c.arg(2)); }
HLE(memset) { if (c.arg(2)) memset(ptr(c.arg(0)), (int)c.arg(1), c.arg(2)); }
HLE(memcmp) { c.ret((u32)memcmp(ptr(c.arg(0)), ptr(c.arg(1)), c.arg(2))); }
HLE(memchr) {
    void* r = c.arg(2) ? memchr(ptr(c.arg(0)), (int)c.arg(1), c.arg(2)) : nullptr;
    c.ret(r ? addr(r) : 0);
}

// ---------------------------------------------------------------- strings
static u32 gp(const void* p) { return p ? addr(p) : 0; }
HLE(strlen) { c.ret((u32)strlen(c.sarg(0))); }
HLE(strcmp) { c.ret((u32)strcmp(c.sarg(0), c.sarg(1))); }
HLE(strncmp) { c.ret((u32)strncmp(c.sarg(0), c.sarg(1), c.arg(2))); }
HLE(strcasecmp) { c.ret((u32)_stricmp(c.sarg(0), c.sarg(1))); }
HLE(strncasecmp) { c.ret((u32)_strnicmp(c.sarg(0), c.sarg(1), c.arg(2))); }
HLE(strcoll) { c.ret((u32)strcmp(c.sarg(0), c.sarg(1))); }
HLE(strcpy) { strcpy((char*)ptr(c.arg(0)), c.sarg(1)); }
HLE(strncpy) { strncpy((char*)ptr(c.arg(0)), c.sarg(1), c.arg(2)); }
HLE(strcat) { strcat((char*)ptr(c.arg(0)), c.sarg(1)); }
HLE(strchr) { c.ret(gp(strchr(c.sarg(0), (int)c.arg(1)))); }
HLE(strrchr) { c.ret(gp(strrchr(c.sarg(0), (int)c.arg(1)))); }
HLE(strpbrk) { c.ret(gp(strpbrk(c.sarg(0), c.sarg(1)))); }
HLE(strcspn) { c.ret((u32)strcspn(c.sarg(0), c.sarg(1))); }
HLE(strdup) { c.ret(mem::strdup(c.sarg(0))); }
HLE(strxfrm) {
    u32 n = (u32)strlen(c.sarg(1));
    if (c.arg(2) > n) strcpy((char*)ptr(c.arg(0)), c.sarg(1));
    c.ret(n);
}
HLE(strerror) {
    static u32 buf = static_alloc(64);
    snprintf(p<char>(buf), 64, "error %d", (int)c.arg(0));
    c.ret(buf);
}
static thread_local u32 t_strtok_save = 0;
HLE(strtok) {
    u32 s = c.arg(0) ? c.arg(0) : t_strtok_save;
    const char* delim = c.sarg(1);
    if (!s) { c.ret(0); return; }
    char* sp = p<char>(s);
    sp += strspn(sp, delim);
    if (!*sp) { t_strtok_save = 0; c.ret(0); return; }
    char* e = sp + strcspn(sp, delim);
    if (*e) { *e = 0; t_strtok_save = addr(e + 1); }
    else t_strtok_save = 0;
    c.ret(addr(sp));
}
HLE(strtol) {
    char* end;
    long v = strtol(c.sarg(0), &end, (int)c.arg(2));
    if (c.arg(1)) w32(c.arg(1), addr(end));
    if (v > INT32_MAX) v = INT32_MAX;
    if (v < INT32_MIN) v = INT32_MIN;
    c.ret((u32)v);
}
HLE(strtoul) {
    char* end;
    unsigned long long v = strtoull(c.sarg(0), &end, (int)c.arg(2));
    if (c.arg(1)) w32(c.arg(1), addr(end));
    c.ret((u32)std::min<unsigned long long>(v, 0xFFFFFFFFull));
}
HLE(strtod) {
    char* end;
    double v = strtod(c.sarg(0), &end);
    if (c.arg(1)) w32(c.arg(1), addr(end));
    c.retd(v);
}
HLE(atoi) { c.ret((u32)atoi(c.sarg(0))); }

// ---------------------------------------------------------------- math (softfp)
#define MATH_D_D(fn) HLE(fn) { RegArgs a(c); c.retd(std::fn(a.d())); }
#define MATH_D_DD(fn) HLE(fn) { RegArgs a(c); double x = a.d(); double y = a.d(); c.retd(std::fn(x, y)); }
MATH_D_D(acos) MATH_D_D(asin) MATH_D_D(atan) MATH_D_D(ceil) MATH_D_D(cos) MATH_D_D(cosh) MATH_D_D(exp)
MATH_D_D(floor) MATH_D_D(log) MATH_D_D(log10) MATH_D_D(sin) MATH_D_D(sinh) MATH_D_D(sqrt) MATH_D_D(tan) MATH_D_D(tanh)
MATH_D_DD(atan2) MATH_D_DD(fmod) MATH_D_DD(pow)
HLE(ldexp) { RegArgs a(c); double x = a.d(); int e = (int)a.u(); c.retd(std::ldexp(x, e)); }
HLE(frexp) { RegArgs a(c); double x = a.d(); u32 pe = a.u(); int e; double r = std::frexp(x, &e); w32(pe, (u32)e); c.retd(r); }
HLE(modf) { RegArgs a(c); double x = a.d(); u32 pi = a.u(); double ip; double r = std::modf(x, &ip); w64(pi, *(u64*)&ip); c.retd(r); }
HLE(lrintf) { c.ret((u32)(s32)std::lrintf(c.farg(0))); }
HLE(__isfinitef) { c.ret(std::isfinite(c.farg(0)) ? 1 : 0); }

// ---------------------------------------------------------------- ctype / data
static DataAuto d_ctype("_ctype_", [] {
    u32 tbl = static_alloc(257 + 3, 4);
    for (int ch = 0; ch < 256; ch++) {
        u8 f = 0;
        if (ch < 128) {
            if (isupper(ch)) f |= 0x01;
            if (islower(ch)) f |= 0x02;
            if (isdigit(ch)) f |= 0x04;
            if (isspace(ch)) f |= 0x08;
            if (ispunct(ch)) f |= 0x10;
            if (iscntrl(ch)) f |= 0x20;
            if (isxdigit(ch) && !isdigit(ch)) f |= 0x40;
            if (ch == ' ') f |= 0x80;
        }
        w8(tbl + 1 + ch, f);
    }
    u32 var = static_alloc(4, 4);
    w32(var, tbl);
    return var;
});
static DataAuto d_guard("__stack_chk_guard", [] { u32 a = static_alloc(4, 4); w32(a, 0x5A3C9E17); return a; });
HLE(__stack_chk_fail) {
    log_info("stack smashing detected");
    cpu::dump_backtrace(c);
    fatal("__stack_chk_fail");
}

// ---------------------------------------------------------------- wide chars (wchar_t is 32-bit)
HLE(wcslen) { u32 s = c.arg(0), n = 0; while (r32(s + n * 4)) n++; c.ret(n); }
HLE(wmemcpy) { memcpy(ptr(c.arg(0)), ptr(c.arg(1)), (size_t)c.arg(2) * 4); }
HLE(wmemmove) { memmove(ptr(c.arg(0)), ptr(c.arg(1)), (size_t)c.arg(2) * 4); }
HLE(wmemset) { for (u32 i = 0; i < c.arg(2); i++) w32(c.arg(0) + i * 4, c.arg(1)); }
HLE(wmemcmp) {
    for (u32 i = 0; i < c.arg(2); i++) {
        s32 a = (s32)r32(c.arg(0) + i * 4), b = (s32)r32(c.arg(1) + i * 4);
        if (a != b) { c.ret(a < b ? (u32)-1 : 1); return; }
    }
    c.ret(0);
}
HLE(wmemchr) {
    for (u32 i = 0; i < c.arg(2); i++)
        if (r32(c.arg(0) + i * 4) == c.arg(1)) { c.ret(c.arg(0) + i * 4); return; }
    c.ret(0);
}
HLE(wcscoll) {
    u32 a = c.arg(0), b = c.arg(1);
    for (;; a += 4, b += 4) {
        s32 x = (s32)r32(a), y = (s32)r32(b);
        if (x != y || !x) { c.ret(x < y ? (u32)-1 : x > y ? 1 : 0); return; }
    }
}
HLE(wcsxfrm) {
    u32 n = 0; while (r32(c.arg(1) + n * 4)) n++;
    if (c.arg(2) > n) memcpy(ptr(c.arg(0)), ptr(c.arg(1)), (n + 1) * 4);
    c.ret(n);
}
HLE(wcsftime) { if (c.arg(1)) w32(c.arg(0), 0); c.ret(0); }
HLE(btowc) { s32 ch = (s32)c.arg(0); c.ret(ch >= 0 && ch < 128 ? (u32)ch : 0xFFFFFFFF); }
HLE(wctob) { u32 w = c.arg(0); c.ret(w < 128 ? w : 0xFFFFFFFF); }
HLE(mbrtowc) {
    // C locale: single byte
    u32 pwc = c.arg(0), s = c.arg(1), n = c.arg(2);
    if (!s) { c.ret(0); return; }
    if (n == 0) { c.ret((u32)-2); return; }
    u8 ch = r8(s);
    if (pwc) w32(pwc, ch);
    c.ret(ch ? 1 : 0);
}
HLE(wcrtomb) {
    u32 s = c.arg(0), wc = c.arg(1);
    if (!s) { c.ret(1); return; }
    w8(s, (u8)(wc < 256 ? wc : '?'));
    c.ret(1);
}
static const char* g_wctype_names[] = {"", "alnum", "alpha", "blank", "cntrl", "digit", "graph", "lower", "print", "punct", "space", "upper", "xdigit"};
HLE(wctype) {
    for (u32 i = 1; i < 13; i++) if (strcmp(c.sarg(0), g_wctype_names[i]) == 0) { c.ret(i); return; }
    c.ret(0);
}
HLE(iswctype) {
    wint_t w = (wint_t)c.arg(0);
    int r = 0;
    switch (c.arg(1)) {
    case 1: r = iswalnum(w); break; case 2: r = iswalpha(w); break; case 3: r = (w == ' ' || w == '\t'); break;
    case 4: r = iswcntrl(w); break; case 5: r = iswdigit(w); break; case 6: r = iswgraph(w); break;
    case 7: r = iswlower(w); break; case 8: r = iswprint(w); break; case 9: r = iswpunct(w); break;
    case 10: r = iswspace(w); break; case 11: r = iswupper(w); break; case 12: r = iswxdigit(w); break;
    }
    c.ret(r ? 1 : 0);
}
HLE(towlower) { c.ret((u32)towlower((wint_t)c.arg(0))); }
HLE(towupper) { c.ret((u32)towupper((wint_t)c.arg(0))); }
HLE(setlocale) { static u32 cstr = static_str("C"); c.ret(cstr); }

// ---------------------------------------------------------------- time
HLE(time) { u32 t = (u32)::time(nullptr); if (c.arg(0)) w32(c.arg(0), t); c.ret(t); }
HLE(clock_gettime) {
    s64 ns;
    if (c.arg(0) == 0) ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    else ns = platform::now_ns();
    w32(c.arg(1), (u32)(ns / 1000000000));
    w32(c.arg(1) + 4, (u32)(ns % 1000000000));
    c.ret(0);
}
HLE(gettimeofday) {
    s64 us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    if (c.arg(0)) { w32(c.arg(0), (u32)(us / 1000000)); w32(c.arg(0) + 4, (u32)(us % 1000000)); }
    if (c.arg(1)) { w32(c.arg(1), 0); w32(c.arg(1) + 4, 0); }
    c.ret(0);
}
static void tm_to_guest(const struct tm* t, u32 g) {
    s32 v[9] = {t->tm_sec, t->tm_min, t->tm_hour, t->tm_mday, t->tm_mon, t->tm_year, t->tm_wday, t->tm_yday, t->tm_isdst};
    memcpy(ptr(g), v, 36);
    w32(g + 36, 0);
    static u32 utc = static_str("UTC");
    w32(g + 40, utc);
}
static void tm_from_guest(u32 g, struct tm* t) {
    s32 v[9];
    memcpy(v, ptr(g), 36);
    memset(t, 0, sizeof *t);
    t->tm_sec = v[0]; t->tm_min = v[1]; t->tm_hour = v[2]; t->tm_mday = v[3]; t->tm_mon = v[4];
    t->tm_year = v[5]; t->tm_wday = v[6]; t->tm_yday = v[7]; t->tm_isdst = v[8];
}
HLE(localtime) {
    static u32 buf = static_alloc(44);
    time_t tt = (time_t)(s32)r32(c.arg(0));
    struct tm t; localtime_s(&t, &tt);
    tm_to_guest(&t, buf);
    c.ret(buf);
}
HLE(gmtime) {
    static u32 buf = static_alloc(44);
    time_t tt = (time_t)(s32)r32(c.arg(0));
    struct tm t; gmtime_s(&t, &tt);
    tm_to_guest(&t, buf);
    c.ret(buf);
}
HLE(strftime) {
    struct tm t; tm_from_guest(c.arg(3), &t);
    c.ret((u32)strftime((char*)ptr(c.arg(0)), c.arg(1), c.sarg(2), &t));
}
HLE(nanosleep) {
    s64 ns = (s64)(s32)r32(c.arg(0)) * 1000000000 + (s32)r32(c.arg(0) + 4);
    std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
    c.ret(0);
}
HLE(sleep) {
    // The music thread asks for a fraction of a second, which the game rounds down to 0: it would spin flat out.
    if (c.arg(0) == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    else std::this_thread::sleep_for(std::chrono::seconds(c.arg(0)));
    c.ret(0);
}
HLE(sched_yield) { std::this_thread::yield(); c.ret(0); }

// ---------------------------------------------------------------- process / misc
HLE(abort) { log_info("guest abort()"); cpu::dump_backtrace(c); fatal("abort"); }
HLE(exit) { log_info("guest exit(%d)", (int)c.arg(0)); std::exit((int)c.arg(0)); }
HLE(raise) { log_info("guest raise(%d)", (int)c.arg(0)); cpu::dump_backtrace(c); c.ret(0); }
HLE(arc4random) { static std::mt19937 rng{std::random_device{}()}; c.ret(rng()); }
HLE(lrand48) { static std::mt19937 rng{12345}; c.ret(rng() & 0x7FFFFFFF); }
HLE(getenv) { c.ret(0); }
HLE(__errno) { c.ret(cpu::errno_addr()); }
HLE(__cxa_atexit) { c.ret(0); }
HLE(__cxa_finalize) {}
HLE(__gnu_Unwind_Find_exidx) {
    if (c.arg(1)) w32(c.arg(1), elf::exidx_count());
    c.ret(elf::exidx_start());
}
HLE(dlopen) { c.ret(1); }
HLE(dlclose) { c.ret(0); }
HLE(dlerror) { c.ret(0); }
HLE(dlsym) {
    const char* n = c.sarg(1);
    u32 a = elf::sym(n);
    if (!a) {
        for (auto& r : hle_registry())
            if (strcmp(r.name, n) == 0) { a = cpu::thunk_for(n); break; }
    }
    if (g_verbose) log_info("dlsym(%s) -> %08x", n, a);
    c.ret(a);
}

// setjmp/longjmp: we have direct access to the guest register file.
// layout: [0]=magic, [1..8]=r4-r11, [9]=sp, [10]=lr, [11..26]=s16-s31
HLE(setjmp) {
    u32 b = c.arg(0);
    w32(b, 0x5E7A11);
    for (int i = 0; i < 8; i++) w32(b + 4 + i * 4, c.r(4 + i));
    w32(b + 36, c.r(13));
    w32(b + 40, c.r(14));
    for (int i = 0; i < 16; i++) w32(b + 44 + i * 4, (*c.ext)[16 + i]);
    c.ret(0);
}
HLE(longjmp) {
    u32 b = c.arg(0);
    u32 val = c.arg(1);
    if (r32(b) != 0x5E7A11) fatal("longjmp with bad jmp_buf");
    for (int i = 0; i < 8; i++) c.r(4 + i) = r32(b + 4 + i * 4);
    c.r(13) = r32(b + 36);
    c.r(14) = r32(b + 40);
    for (int i = 0; i < 16; i++) (*c.ext)[16 + i] = r32(b + 44 + i * 4);
    c.ret(val ? val : 1);
}

// ---------------------------------------------------------------- zlib bridge
// guest z_stream (32-bit): next_in 0, avail_in 4, total_in 8, next_out 12, avail_out 16, total_out 20,
// msg 24, state 28, zalloc 32, zfree 36, opaque 40, data_type 44, adler 48, reserved 52
static std::mutex g_z_mtx;
static std::unordered_map<u32, z_stream*> g_z;
static z_stream* zget(u32 g, bool create) {
    std::lock_guard<std::mutex> lk(g_z_mtx);
    auto it = g_z.find(g);
    if (it != g_z.end()) return it->second;
    if (!create) return nullptr;
    auto* z = new z_stream();
    g_z[g] = z;
    return z;
}
static void zin(u32 g, z_stream* z) {
    z->next_in = r32(g) ? (Bytef*)ptr(r32(g)) : nullptr;
    z->avail_in = r32(g + 4);
    z->total_in = r32(g + 8);
    z->next_out = r32(g + 12) ? (Bytef*)ptr(r32(g + 12)) : nullptr;
    z->avail_out = r32(g + 16);
    z->total_out = r32(g + 20);
}
static void zout(u32 g, z_stream* z) {
    w32(g, z->next_in ? addr(z->next_in) : 0);
    w32(g + 4, z->avail_in);
    w32(g + 8, (u32)z->total_in);
    w32(g + 12, z->next_out ? addr(z->next_out) : 0);
    w32(g + 16, z->avail_out);
    w32(g + 20, (u32)z->total_out);
    static u32 msgbuf = static_alloc(128);
    if (z->msg) { snprintf(p<char>(msgbuf), 128, "%s", z->msg); w32(g + 24, msgbuf); }
    else w32(g + 24, 0);
    w32(g + 28, 1);  // non-null state
    w32(g + 44, (u32)z->data_type);
    w32(g + 48, (u32)z->adler);
}
static void zfree_g(u32 g) {
    std::lock_guard<std::mutex> lk(g_z_mtx);
    auto it = g_z.find(g);
    if (it != g_z.end()) { delete it->second; g_z.erase(it); }
}
HLE(inflateInit_) {
    u32 g = c.arg(0);
    zfree_g(g);
    z_stream* z = zget(g, true);
    zin(g, z);
    int r = inflateInit(z);
    zout(g, z);
    c.ret((u32)r);
}
HLE(inflate) {
    u32 g = c.arg(0);
    z_stream* z = zget(g, false);
    if (!z) { c.ret((u32)Z_STREAM_ERROR); return; }
    zin(g, z);
    int r = inflate(z, (int)c.arg(1));
    zout(g, z);
    c.ret((u32)r);
}
HLE(inflateReset) {
    u32 g = c.arg(0);
    z_stream* z = zget(g, false);
    if (!z) { c.ret((u32)Z_STREAM_ERROR); return; }
    int r = inflateReset(z);
    zout(g, z);
    c.ret((u32)r);
}
HLE(inflateEnd) {
    u32 g = c.arg(0);
    z_stream* z = zget(g, false);
    int r = z ? inflateEnd(z) : Z_STREAM_ERROR;
    zfree_g(g);
    w32(g + 28, 0);
    c.ret((u32)r);
}
HLE(deflateInit2_) {
    u32 g = c.arg(0);
    zfree_g(g);
    z_stream* z = zget(g, true);
    zin(g, z);
    int r = deflateInit2(z, (int)c.arg(1), (int)c.arg(2), (int)c.arg(3), (int)c.arg(4), (int)c.arg(5));
    zout(g, z);
    c.ret((u32)r);
}
HLE(deflate) {
    u32 g = c.arg(0);
    z_stream* z = zget(g, false);
    if (!z) { c.ret((u32)Z_STREAM_ERROR); return; }
    zin(g, z);
    int r = deflate(z, (int)c.arg(1));
    zout(g, z);
    c.ret((u32)r);
}
HLE(deflateReset) {
    u32 g = c.arg(0);
    z_stream* z = zget(g, false);
    if (!z) { c.ret((u32)Z_STREAM_ERROR); return; }
    int r = deflateReset(z);
    zout(g, z);
    c.ret((u32)r);
}
HLE(deflateEnd) {
    u32 g = c.arg(0);
    z_stream* z = zget(g, false);
    int r = z ? deflateEnd(z) : Z_STREAM_ERROR;
    zfree_g(g);
    c.ret((u32)r);
}
HLE(crc32) { c.ret((u32)::crc32(c.arg(0), c.arg(1) ? (const Bytef*)ptr(c.arg(1)) : nullptr, c.arg(2))); }
