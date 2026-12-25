// stdio, file descriptors, pipes, path mapping, printf/scanf formatting.
#include "shared.h"
#include "title_music.h"
#include <unordered_map>
#include <deque>
#include <memory>
#include <cerrno>
#include <cstdarg>
#include <sys/stat.h>

using namespace mem;
namespace fs = std::filesystem;

std::string g_data_dir, g_save_dir, g_assets_dir;
static const char* PKG_FILES = "/data/data/com.chillingo.heman.android.ajagplay/files";
static const char* PKG_FILES2 = "/data/user/0/com.chillingo.heman.android.ajagplay/files";
static const char* EXT_FILES = "/sdcard/Android/data/com.chillingo.heman.android.ajagplay/files";

static int map_errno(int e) {
    switch (e) {
    case ENOENT: return 2; case EACCES: return 13; case EEXIST: return 17; case ENOTDIR: return 20;
    case EISDIR: return 21; case EINVAL: return 22; case ENOSPC: return 28; default: return 5;
    }
}

// Map a guest (Android) path to a host path. Reads fall back from the save dir to the read-only data dir.
std::string host_path(const char* gp, bool for_write) {
    if (!gp) return {};
    std::string s = gp;
    std::string rel;
    bool ext = false;
    auto starts = [&](const char* pre) {
        size_t n = strlen(pre);
        if (s.compare(0, n, pre) == 0 && (s.size() == n || s[n] == '/')) { rel = s.substr(n); return true; }
        return false;
    };
    if (starts(PKG_FILES) || starts(PKG_FILES2)) {}
    else if (starts(EXT_FILES)) ext = true;
    else if (!s.empty() && s[0] != '/') rel = "/" + s;  // relative path: treat as files-dir relative
    else return {};
    while (!rel.empty() && rel[0] == '/') rel.erase(0, 1);
    // "SaveData/../sounds/x.wav": Windows settles the ".." by itself, elsewhere the first folder would have to exist
    if (rel.find("..") != std::string::npos) rel = fs::u8path(rel).lexically_normal().generic_u8string();
    fs::path save = fs::u8path(g_save_dir) / (ext ? "external" : "files") / fs::u8path(rel);
    if (for_write || ext) return save.u8string();
    std::error_code ec;
    if (fs::exists(save, ec)) return save.u8string();
    return texpatch::redirect((fs::u8path(g_data_dir) / fs::u8path(rel)).u8string());
}

static FILE* host_fopen(const std::string& path, const char* mode) {
#ifdef _WIN32
    std::wstring wm(mode, mode + strlen(mode));
    return _wfopen(fs::u8path(path).c_str(), wm.c_str());
#else
    return fopen(path.c_str(), mode);
#endif
}

// ---------------------------------------------------------------- pipes
namespace looper {
std::mutex mtx;
std::condition_variable cv;
void wake() { std::lock_guard<std::mutex> lk(mtx); cv.notify_all(); }
}
namespace pipes {
struct Pipe { std::mutex m; std::condition_variable cv; std::deque<u8> data; bool closed = false; };
struct End { std::shared_ptr<Pipe> p; bool read_end; };
static std::mutex g_mtx;
static std::unordered_map<int, End> g_fds;
static int g_next_fd = 100;

int create(int fds[2]) {
    auto p = std::make_shared<Pipe>();
    std::lock_guard<std::mutex> lk(g_mtx);
    fds[0] = g_next_fd++;
    fds[1] = g_next_fd++;
    g_fds[fds[0]] = {p, true};
    g_fds[fds[1]] = {p, false};
    return 0;
}
static std::shared_ptr<Pipe> get(int fd) {
    std::lock_guard<std::mutex> lk(g_mtx);
    auto it = g_fds.find(fd);
    return it == g_fds.end() ? nullptr : it->second.p;
}
bool is_pipe(int fd) { return get(fd) != nullptr; }
bool readable(int fd) {
    auto p = get(fd);
    if (!p) return false;
    std::lock_guard<std::mutex> lk(p->m);
    return !p->data.empty();
}
int read(int fd, u8* buf, u32 n) {
    auto p = get(fd);
    if (!p) return -1;
    std::unique_lock<std::mutex> lk(p->m);
    p->cv.wait(lk, [&] { return !p->data.empty() || p->closed; });
    u32 i = 0;
    while (i < n && !p->data.empty()) { buf[i++] = p->data.front(); p->data.pop_front(); }
    return (int)i;
}
int write(int fd, const u8* buf, u32 n) {
    auto p = get(fd);
    if (!p) return -1;
    {
        std::lock_guard<std::mutex> lk(p->m);
        p->data.insert(p->data.end(), buf, buf + n);
    }
    p->cv.notify_all();
    looper::wake();
    return (int)n;
}
bool close(int fd) {
    std::lock_guard<std::mutex> lk(g_mtx);
    auto it = g_fds.find(fd);
    if (it == g_fds.end()) return false;
    { std::lock_guard<std::mutex> lk2(it->second.p->m); it->second.p->closed = true; }
    it->second.p->cv.notify_all();
    g_fds.erase(it);
    return true;
}
}  // namespace pipes

HLE(pipe) {
    int fds[2];
    pipes::create(fds);
    w32(c.arg(0), (u32)fds[0]);
    w32(c.arg(0) + 4, (u32)fds[1]);
    c.ret(0);
}
HLE(read) {
    int fd = (int)c.arg(0);
    if (pipes::is_pipe(fd)) { c.ret((u32)pipes::read(fd, p<u8>(c.arg(1)), c.arg(2))); return; }
    cpu::set_errno(9);
    c.ret((u32)-1);
}
HLE(write) {
    int fd = (int)c.arg(0);
    if (fd == 1 || fd == 2) {
        fwrite(ptr(c.arg(1)), 1, c.arg(2), stdout);
        c.ret(c.arg(2));
        return;
    }
    if (pipes::is_pipe(fd)) { c.ret((u32)pipes::write(fd, p<u8>(c.arg(1)), c.arg(2))); return; }
    cpu::set_errno(9);
    c.ret((u32)-1);
}
HLE(close) { c.ret(pipes::close((int)c.arg(0)) ? 0 : (u32)-1); }
HLE(lseek) { cpu::set_errno(29); c.ret((u32)-1); }
HLE(ioctl) { cpu::set_errno(25); c.ret((u32)-1); }

// ---------------------------------------------------------------- printf formatting
std::string format_guest(const char* fmt, ArgSource& a) {
    std::string out;
    char spec[64], tmp[512];
    for (const char* f = fmt; *f; f++) {
        if (*f != '%') { out += *f; continue; }
        const char* start = f++;
        if (*f == '%') { out += '%'; continue; }
        std::string flags;
        while (*f && strchr("-+ #0'", *f)) { if (*f != '\'') flags += *f; f++; }
        std::string width, prec;
        bool has_prec = false;
        if (*f == '*') { width = std::to_string((s32)a.u()); f++; }
        else while (isdigit((u8)*f)) width += *f++;
        if (*f == '.') {
            has_prec = true; f++;
            if (*f == '*') { prec = std::to_string((s32)a.u()); f++; }
            else while (isdigit((u8)*f)) prec += *f++;
        }
        int lng = 0;  // 0 int, 1 long(32), 2 long long, -1 short, -2 char, 3 long double
        for (;;) {
            if (*f == 'h') { lng = lng == -1 ? -2 : -1; f++; }
            else if (*f == 'l') { lng = lng == 1 ? 2 : 1; f++; }
            else if (*f == 'q' || *f == 'j') { lng = 2; f++; }
            else if (*f == 'L') { lng = 3; f++; }
            else if (*f == 'z' || *f == 't') { lng = 1; f++; }
            else break;
        }
        char conv = *f;
        if (!conv) break;
        std::string base = "%" + flags + width + (has_prec ? "." + prec : "");
        switch (conv) {
        case 'd': case 'i': {
            long long v = lng == 2 ? (long long)(s64)a.u64_() : (long long)(s32)a.u();
            if (lng == -1) v = (short)v; else if (lng == -2) v = (signed char)v;
            snprintf(spec, sizeof spec, "%slld", base.c_str());
            snprintf(tmp, sizeof tmp, spec, v);
            out += tmp; break;
        }
        case 'u': case 'x': case 'X': case 'o': {
            unsigned long long v = lng == 2 ? a.u64_() : (unsigned long long)a.u();
            if (lng == -1) v = (u16)v; else if (lng == -2) v = (u8)v;
            snprintf(spec, sizeof spec, "%sll%c", base.c_str(), conv);
            snprintf(tmp, sizeof tmp, spec, v);
            out += tmp; break;
        }
        case 'c': {
            snprintf(spec, sizeof spec, "%sc", base.c_str());
            snprintf(tmp, sizeof tmp, spec, (int)a.u());
            out += tmp; break;
        }
        case 'p': {
            snprintf(tmp, sizeof tmp, "0x%x", a.u());
            out += tmp; break;
        }
        case 's': case 'S': {
            u32 sp = a.u();
            std::string s;
            if (!sp) s = "(null)";
            else if (lng == 1 || conv == 'S') { for (u32 q = sp; r32(q); q += 4) s += (char)r32(q); }
            else s = str(sp);
            snprintf(spec, sizeof spec, "%ss", base.c_str());
            int need = snprintf(nullptr, 0, spec, s.c_str());
            std::string buf(need + 1, '\0');
            snprintf(buf.data(), buf.size(), spec, s.c_str());
            buf.resize(need);
            out += buf; break;
        }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
            double v = a.d();
            snprintf(spec, sizeof spec, "%s%c", base.c_str(), conv);
            snprintf(tmp, sizeof tmp, spec, v);
            out += tmp; break;
        }
        case 'n': { u32 pn = a.u(); if (pn) w32(pn, (u32)out.size()); break; }
        default:
            out.append(start, f + 1);
            break;
        }
    }
    return out;
}

static u32 write_out(u32 buf, u32 size, const std::string& s) {
    if (size) {
        u32 n = std::min<u32>((u32)s.size(), size - 1);
        memcpy(ptr(buf), s.data(), n);
        w8(buf + n, 0);
    }
    return (u32)s.size();
}
HLE(sprintf) { RegArgs a(c, 2); std::string s = format_guest(c.sarg(1), a); c.ret(write_out(c.arg(0), 0x7FFFFFFF, s)); }
HLE(snprintf) { RegArgs a(c, 3); std::string s = format_guest(c.sarg(2), a); c.ret(write_out(c.arg(0), c.arg(1), s)); }
HLE(vsprintf) { VaArgs a(c.arg(2)); std::string s = format_guest(c.sarg(1), a); c.ret(write_out(c.arg(0), 0x7FFFFFFF, s)); }
HLE(vsnprintf) { VaArgs a(c.arg(3)); std::string s = format_guest(c.sarg(2), a); c.ret(write_out(c.arg(0), c.arg(1), s)); }
HLE(printf) { RegArgs a(c, 1); std::string s = format_guest(c.sarg(0), a); fputs(s.c_str(), stdout); c.ret((u32)s.size()); }
HLE(puts) { puts(c.sarg(0)); c.ret(1); }

// ---------------------------------------------------------------- sscanf
HLE(sscanf) {
    RegArgs a(c, 2);
    const char* in = c.sarg(0);
    const char* f = c.sarg(1);
    const char* s = in;
    int assigned = 0;
    bool any_conv = false;
    while (*f) {
        if (isspace((u8)*f)) { while (isspace((u8)*s)) s++; f++; continue; }
        if (*f != '%') { if (*s != *f) break; s++; f++; continue; }
        f++;
        if (*f == '%') { if (*s != '%') break; s++; f++; continue; }
        bool suppress = false;
        if (*f == '*') { suppress = true; f++; }
        std::string width;
        while (isdigit((u8)*f)) width += *f++;
        int lng = 0;
        for (;;) {
            if (*f == 'h') { lng = lng == -1 ? -2 : -1; f++; }
            else if (*f == 'l') { lng = lng == 1 ? 2 : 1; f++; }
            else if (*f == 'L' || *f == 'q' || *f == 'j') { lng = 2; f++; }
            else if (*f == 'z' || *f == 't') { f++; }
            else break;
        }
        char conv = *f++;
        std::string set;
        if (conv == '[') {
            set = "[";
            if (*f == '^') set += *f++;
            if (*f == ']') set += *f++;
            while (*f && *f != ']') set += *f++;
            if (*f == ']') { set += ']'; f++; }
        }
        if (conv != 'c' && conv != '[' && conv != 'n') while (isspace((u8)*s)) s++;
        if (conv == 'n') { if (!suppress) w32(a.u(), (u32)(s - in)); continue; }
        if (!*s) { if (!any_conv) { c.ret((u32)-1); return; } break; }
        std::string spec = "%" + width;
        int consumed = 0, got = 0;
        switch (conv) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': {
            long long v = 0;
            std::string sp = spec + "ll" + (conv == 'X' ? 'x' : conv) + "%n";
            got = sscanf(s, sp.c_str(), &v, &consumed);
            if (got == 1 && !suppress) {
                u32 dst = a.u();
                if (lng == 2) w64(dst, (u64)v);
                else if (lng == -1) w16(dst, (u16)v);
                else if (lng == -2) w8(dst, (u8)v);
                else w32(dst, (u32)v);
            }
            break;
        }
        case 'f': case 'e': case 'g': case 'E': case 'G': case 'a': {
            double v = 0;
            std::string sp = spec + "lf%n";
            got = sscanf(s, sp.c_str(), &v, &consumed);
            if (got == 1 && !suppress) {
                u32 dst = a.u();
                if (lng >= 1) { u64 bits; memcpy(&bits, &v, 8); w64(dst, bits); }
                else wf(dst, (float)v);
            }
            break;
        }
        case 's': case 'c': case '[': {
            std::string sp = spec + (conv == '[' ? set : std::string(1, conv)) + "%n";
            std::string tmp(strlen(s) + 2, '\0');
            got = sscanf(s, sp.c_str(), tmp.data(), &consumed);
            if (got == 1 && !suppress) {
                u32 dst = a.u();
                if (conv == 'c') memcpy(ptr(dst), tmp.data(), width.empty() ? 1 : std::stoul(width));
                else strcpy((char*)ptr(dst), tmp.c_str());
            }
            break;
        }
        default: got = 0;
        }
        if (got != 1) break;
        any_conv = true;
        s += consumed;
        if (!suppress) assigned++;
    }
    c.ret((u32)assigned);
}

// ---------------------------------------------------------------- FILE
// Guest FILE objects are 84-byte blobs; we map their guest address to a host FILE*.
struct GFile { FILE* f; bool std; bool theme = false; };  // theme: the game's title music
static std::mutex g_files_mtx;
static std::unordered_map<u32, GFile> g_files;
static u32 g_sF = 0;
static DataAuto d_sF("__sF", [] {
    g_sF = static_alloc(84 * 3, 8);
    std::lock_guard<std::mutex> lk(g_files_mtx);
    g_files[g_sF] = {stdin, true};
    g_files[g_sF + 84] = {stdout, true};
    g_files[g_sF + 168] = {stderr, true};
    return g_sF;
});
static FILE* hf(u32 g) {
    std::lock_guard<std::mutex> lk(g_files_mtx);
    auto it = g_files.find(g);
    return it == g_files.end() ? nullptr : it->second.f;
}
static u32 wrap_file(FILE* f) {
    u32 g = mem::malloc(84);
    memset(ptr(g), 0, 84);
    std::lock_guard<std::mutex> lk(g_files_mtx);
    g_files[g] = {f, false};
    return g;
}
HLE(fopen) {
    const char* path = c.sarg(0);
    const char* mode = c.sarg(1);
    bool w = strpbrk(mode, "wa+") != nullptr;
    std::string hp = host_path(path, w);
    if (hp.empty()) {
        if (g_verbose) log_info("fopen(%s, %s) -> unmapped", path, mode);
        cpu::set_errno(2);
        c.ret(0);
        return;
    }
    if (w) { std::error_code ec; fs::create_directories(fs::u8path(hp).parent_path(), ec); }
    std::string m = mode;
    if (m.find('b') == std::string::npos) m += 'b';
    FILE* f = host_fopen(hp, m.c_str());
    if (g_verbose) log_info("fopen(%s, %s) -> %s %s", path, mode, hp.c_str(), f ? "ok" : "FAIL");
    if (!f) { cpu::set_errno(map_errno(errno)); c.ret(0); return; }
    u32 g = wrap_file(f);
    if (!w && title_music::is_game_theme(hp)) {
        std::lock_guard<std::mutex> lk(g_files_mtx);
        g_files[g].theme = true;
    }
    c.ret(g);
}
HLE(fdopen) { cpu::set_errno(22); c.ret(0); }
HLE(fclose) {
    u32 g = c.arg(0);
    std::lock_guard<std::mutex> lk(g_files_mtx);
    auto it = g_files.find(g);
    if (it == g_files.end()) { c.ret((u32)-1); return; }
    if (!it->second.std) { fclose(it->second.f); g_files.erase(it); mem::free(g); }
    c.ret(0);
}
#define FARG(i) FILE* f = hf(c.arg(i)); if (!f) { c.ret((u32)-1); return; }
HLE(fread) {
    FILE* f = hf(c.arg(3));
    if (!f) { c.ret(0); return; }
    { std::lock_guard<std::mutex> lk(g_files_mtx); if (g_files[c.arg(3)].theme) title_music::t_read_theme = true; }
    c.ret((u32)fread(ptr(c.arg(0)), c.arg(1), c.arg(2), f));
}
HLE(fwrite) { FILE* f = hf(c.arg(3)); if (!f) { c.ret(0); return; } c.ret((u32)fwrite(ptr(c.arg(0)), c.arg(1), c.arg(2), f)); }
HLE(fseek) { FARG(0); c.ret((u32)fseek(f, (long)(s32)c.arg(1), (int)c.arg(2))); }
HLE(ftell) { FARG(0); c.ret((u32)ftell(f)); }
HLE(rewind) { FILE* f = hf(c.arg(0)); if (f) rewind(f); }
HLE(fflush) { if (!c.arg(0)) { fflush(nullptr); c.ret(0); return; } FARG(0); c.ret((u32)fflush(f)); }
HLE(fgetc) { FARG(0); c.ret((u32)fgetc(f)); }
HLE(getc) { FARG(0); c.ret((u32)getc(f)); }
HLE(ungetc) { FARG(1); c.ret((u32)ungetc((int)c.arg(0), f)); }
HLE(fputc) { FARG(1); c.ret((u32)fputc((int)c.arg(0), f)); }
HLE(putc) { FARG(1); c.ret((u32)putc((int)c.arg(0), f)); }
HLE(fputs) { FARG(1); c.ret((u32)fputs(c.sarg(0), f)); }
HLE(fgets) {
    FILE* f = hf(c.arg(2));
    if (!f) { c.ret(0); return; }
    char* r = fgets((char*)ptr(c.arg(0)), (int)c.arg(1), f);
    c.ret(r ? c.arg(0) : 0);
}
HLE(fprintf) {
    FARG(0);
    RegArgs a(c, 2);
    std::string s = format_guest(c.sarg(1), a);
    fwrite(s.data(), 1, s.size(), f);
    c.ret((u32)s.size());
}
HLE(setvbuf) { c.ret(0); }
HLE(getwc) { FARG(0); c.ret((u32)fgetc(f)); }
HLE(putwc) { FARG(1); c.ret((u32)fputc((int)c.arg(0), f)); }
HLE(ungetwc) { FARG(1); c.ret((u32)ungetc((int)c.arg(0), f)); }

// ---------------------------------------------------------------- filesystem
HLE(mkdir) {
    std::string hp = host_path(c.sarg(0), true);
    if (hp.empty()) { cpu::set_errno(13); c.ret((u32)-1); return; }
    std::error_code ec;
    if (fs::exists(fs::u8path(hp), ec)) { cpu::set_errno(17); c.ret((u32)-1); return; }
    fs::create_directories(fs::u8path(hp), ec);
    c.ret(ec ? (u32)-1 : 0);
}
HLE(remove) {
    std::string hp = host_path(c.sarg(0), true);
    std::error_code ec;
    bool ok = !hp.empty() && fs::remove(fs::u8path(hp), ec);
    if (!ok) cpu::set_errno(2);
    c.ret(ok ? 0 : (u32)-1);
}
HLE(stat) {
    const char* gp = c.sarg(0);
    std::string hp = host_path(gp, false);
    u32 st = c.arg(1);
    std::error_code ec;
    fs::path p = fs::u8path(hp);
    if (hp.empty() || !fs::exists(p, ec)) {
        if (g_verbose) log_info("stat(%s) -> ENOENT", gp);
        cpu::set_errno(2);
        c.ret((u32)-1);
        return;
    }
    memset(ptr(st), 0, 104);
    bool dir = fs::is_directory(p, ec);
    u64 size = dir ? 4096 : fs::file_size(p, ec);
    w32(st + 16, dir ? 040755 : 0100644);  // st_mode
    w32(st + 20, 1);                        // st_nlink
    w64(st + 48, size);                     // st_size
    w32(st + 56, 4096);                     // st_blksize
    w64(st + 64, (size + 511) / 512);       // st_blocks
    c.ret(0);
}

// ---------------------------------------------------------------- liblog
HLE(__android_log_print) {
    RegArgs a(c, 3);
    std::string s = format_guest(c.sarg(2), a);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    static const char* lv = "??VDIWEF";
    u32 prio = c.arg(0);
    log_info("[%c/%s] %s", prio < 8 ? lv[prio] : '?', c.sarg(1) ? c.sarg(1) : "", s.c_str());
    c.ret(1);
}
