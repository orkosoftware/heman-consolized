// Core runtime declarations: guest memory, CPU/threads, HLE registry.
#pragma once
#include <array>
#include <algorithm>
#include <memory>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>
#include <vector>
#include <functional>
#include <filesystem>
#ifdef __APPLE__
#include <TargetConditionals.h>
#if TARGET_OS_IPHONE
#define HEMAN_IOS
#endif
#endif
#if defined(__ANDROID__) || defined(HEMAN_IOS)
#define HEMAN_MOBILE  // touch screen, OpenGL ES 1.1, and a system that takes the screen away in the background
#endif
#ifndef _WIN32
// opening a file by std::filesystem path, as on Windows (used with plain ASCII modes only)
inline FILE* _wfopen(const char* path, const wchar_t* mode) {
    char m[8] = {};
    for (int i = 0; i < 7 && mode[i]; i++) m[i] = (char)mode[i];
    return fopen(path, m);
}
#include <strings.h>
#include <ctime>
inline int _stricmp(const char* a, const char* b) { return strcasecmp(a, b); }
inline int _strnicmp(const char* a, const char* b, size_t n) { return strncasecmp(a, b, n); }
inline void localtime_s(struct tm* out, const time_t* t) { localtime_r(t, out); }
inline void gmtime_s(struct tm* out, const time_t* t) { gmtime_r(t, out); }
#endif

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s32 = int32_t;
using s64 = int64_t;

void log_info(const char* fmt, ...);
[[noreturn]] void fatal(const char* fmt, ...);
extern bool g_verbose;

// ---------------------------------------------------------------- memory
namespace mem {
extern u8* base;

#if defined(__arm__) || defined(__i386__)
#define HEMAN_HOST32
// a 32-bit system has no room for a guest address space of its own: the game's addresses are ordinary ones, chosen in init()
extern u32 STATIC_BASE, THUNK_BASE, ELF_BASE, HEAP_BASE, HEAP_END;
constexpr u32 STATIC_SIZE = 0x00400000;
constexpr u32 THUNK_SIZE  = 0x00100000;
constexpr u32 ELF_SIZE    = 0x02000000;
#else
constexpr u32 STATIC_BASE = 0x0E000000;  // runtime static data (thunks, tables)
constexpr u32 STATIC_SIZE = 0x01000000;
constexpr u32 THUNK_BASE  = 0x0F000000;  // svc thunks
constexpr u32 THUNK_SIZE  = 0x00100000;
constexpr u32 ELF_BASE    = 0x10000000;
constexpr u32 HEAP_BASE   = 0x20000000;
constexpr u32 HEAP_END    = 0xF0000000;
#endif

bool init();
void commit(u32 addr, u32 size);
bool valid(u32 addr, u32 size);
// call after writing instructions: a real CPU may still hold the old ones (the translator reads them only when first run)
inline void code_changed([[maybe_unused]] u32 a, [[maybe_unused]] u32 size) {
#ifdef __arm__
    __builtin___clear_cache((char*)(uintptr_t)a, (char*)(uintptr_t)(a + size));
#endif
}

inline void* ptr(u32 a) { return base + a; }
template <typename T> inline T* p(u32 a) { return reinterpret_cast<T*>(base + a); }
inline u32 addr(const void* hp) { return (u32)((const u8*)hp - base); }
inline const char* str(u32 a) { return a ? (const char*)(base + a) : nullptr; }

inline u32 r32(u32 a) { u32 v; memcpy(&v, base + a, 4); return v; }
inline u16 r16(u32 a) { u16 v; memcpy(&v, base + a, 2); return v; }
inline u8 r8(u32 a) { return base[a]; }
inline u64 r64(u32 a) { u64 v; memcpy(&v, base + a, 8); return v; }
inline void w32(u32 a, u32 v) { memcpy(base + a, &v, 4); }
inline void w16(u32 a, u16 v) { memcpy(base + a, &v, 2); }
inline void w8(u32 a, u8 v) { base[a] = v; }
inline void w64(u32 a, u64 v) { memcpy(base + a, &v, 8); }
inline float rf(u32 a) { float v; memcpy(&v, base + a, 4); return v; }
inline void wf(u32 a, float v) { memcpy(base + a, &v, 4); }

// guest heap
u32 malloc(u32 size);
u32 calloc(u32 n, u32 size);
u32 realloc(u32 a, u32 size);
void free(u32 a);
u32 usable_size(u32 a);
// permanent static allocations
u32 static_alloc(u32 size, u32 align = 8);
u32 static_str(const char* s);
u32 strdup(const char* s);
}  // namespace mem

// ---------------------------------------------------------------- cpu
struct Ctx {
    std::array<u32, 16>* regs;
    std::array<u32, 64>* ext;
    void* jit;
    u32& r(int i) { return (*regs)[i]; }
    u32 arg(int i) { return i < 4 ? (*regs)[i] : mem::r32((*regs)[13] + 4 * (i - 4)); }
    const char* sarg(int i) { return mem::str(arg(i)); }
    float farg(int i) { u32 v = arg(i); float f; memcpy(&f, &v, 4); return f; }
    void ret(u32 v) { (*regs)[0] = v; }
    void ret64(u64 v) { (*regs)[0] = (u32)v; (*regs)[1] = (u32)(v >> 32); }
    void retf(float f) { u32 v; memcpy(&v, &f, 4); (*regs)[0] = v; }
    void retd(double d) { u64 v; memcpy(&v, &d, 8); ret64(v); }
};

// sequential AAPCS argument reader (works for normal and variadic functions)
struct ArgSource {
    virtual ~ArgSource() = default;
    virtual u32 u() = 0;
    virtual u64 u64_() = 0;
    double d() { u64 v = u64_(); double x; memcpy(&x, &v, 8); return x; }
    float f() { u32 v = u(); float x; memcpy(&x, &v, 4); return x; }
};
struct RegArgs : ArgSource {
    Ctx& c; int ncrn; u32 nsaa;
    RegArgs(Ctx& ctx, int first = 0) : c(ctx), ncrn(first), nsaa(ctx.r(13)) {}
    u32 u() override {
        if (ncrn < 4) return c.r(ncrn++);
        u32 v = mem::r32(nsaa); nsaa += 4; return v;
    }
    u64 u64_() override {
        if (ncrn & 1) ncrn++;
        if (ncrn <= 2) { u64 v = c.r(ncrn) | ((u64)c.r(ncrn + 1) << 32); ncrn += 2; return v; }
        ncrn = 4; nsaa = (nsaa + 7) & ~7u; u64 v = mem::r64(nsaa); nsaa += 8; return v;
    }
};
struct VaArgs : ArgSource {
    u32 p;
    explicit VaArgs(u32 ap) : p(ap) {}
    u32 u() override { u32 v = mem::r32(p); p += 4; return v; }
    u64 u64_() override { p = (p + 7) & ~7u; u64 v = mem::r64(p); p += 8; return v; }
};

using HleFn = void (*)(Ctx&);
struct HleReg { const char* name; HleFn fn; };
std::vector<HleReg>& hle_registry();
struct HleAuto { HleAuto(const char* n, HleFn f) { hle_registry().push_back({n, f}); } };
#define HLE(fname) static void hle_##fname(Ctx& c); static HleAuto hle_auto_##fname(#fname, hle_##fname); static void hle_##fname([[maybe_unused]] Ctx& c)
#define HLE_NAMED(id, sname) static void hle_##id(Ctx& c); static HleAuto hle_auto_##id(sname, hle_##id); static void hle_##id([[maybe_unused]] Ctx& c)

// data symbols exported to the game (name -> guest address)
struct DataReg { const char* name; std::function<u32()> make; };
std::vector<DataReg>& data_registry();
struct DataAuto { DataAuto(const char* n, std::function<u32()> f) { data_registry().push_back({n, std::move(f)}); } };

namespace cpu {
void init();
u32 thunk_for(const char* name);           // returns guest address of HLE thunk (creates stub if unknown)
u32 make_thunk(HleFn fn, const char* name); // dynamic thunk (for vtables)
u32 ret_thunk();
// call a guest function on the current host thread
u32 call(u32 fn, std::initializer_list<u32> args, u32* r1 = nullptr);
u32 call_v(u32 fn, const std::vector<u32>& args, u32* r1 = nullptr);
// register the current host thread as a guest thread (allocates guest stack)
void attach_thread(const char* name, u32 stack_size = 1024 * 1024);
void detach_thread();
u32 current_tid();
u32 errno_addr();
void set_errno(int e);
std::string symbolize(u32 addr);
void dump_backtrace(Ctx& c);
void dump_current_guest();
}  // namespace cpu

// ---------------------------------------------------------------- elf
namespace elf {
bool load(const std::string& path);
u32 sym(const char* name);
u32 exidx_start();
u32 exidx_count();
void run_init_array();
const char* name_for(u32 addr, u32* off);
const char* object_for(u32 addr, u32* off);
}

// ---------------------------------------------------------------- misc shared
std::string host_path(const char* guest_path, bool for_write);
extern std::string g_data_dir;   // game data (screen-*, sounds)
extern std::string g_save_dir;   // writable
extern std::string g_assets_dir; // APK assets
namespace texpatch {
std::string redirect(const std::string& host_path);           // repainted copy of a touch-only picture, if any
bool patch_file(const std::string& src, const std::string& dst);
// fonts whose touch icons show the bound buttons: the original files loaded so far, and their current picture
std::vector<std::string> font_files();
bool image_size(const std::string& host, int& w, int& h);
bool font_image(const std::string& host_png, std::vector<unsigned char>& rgba, int& w, int& h);
}
std::string format_guest(const char* fmt, ArgSource& a);
