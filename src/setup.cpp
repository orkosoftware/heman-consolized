// First start: copy the game's files out of the player's own Android copy (the APK and its OBB data file)
// into a "game" folder beside the program (the window is in setup_ui.cpp). The port ships none of the game's files.
#include "shared.h"
#include "setup.h"
#include <zlib.h>
#include <vector>
#include <cstring>
#include <algorithm>

namespace fs = std::filesystem;

namespace setup {
namespace {

// The game's program inside the APK, version 1.0.3 (the last release). SHA-1 of lib/armeabi-v7a/libnative-activity.so.
constexpr const char* LIB_ENTRY = "lib/armeabi-v7a/libnative-activity.so";
constexpr const char* LIB_SHA1 = "01e29b862df036a89fe306019c6261a3e333f9ca";
constexpr const char* OBB_NAME = "main.103.com.chillingo.heman.android.ajagplay.obb";

// ---------------------------------------------------------------- SHA-1
struct Sha1 {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    uint8_t buf[64];
    uint64_t len = 0;
    static uint32_t rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
    void block(const uint8_t* p) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++) w[i] = (p[i * 4] << 24) | (p[i * 4 + 1] << 16) | (p[i * 4 + 2] << 8) | p[i * 4 + 3];
        for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6; }
            uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    void add(const void* data, size_t n) {
        const uint8_t* p = (const uint8_t*)data;
        while (n) {
            size_t used = len % 64, take = std::min(n, 64 - used);
            memcpy(buf + used, p, take);
            len += take; p += take; n -= take;
            if (len % 64 == 0) block(buf);
        }
    }
    std::string hex() {
        uint64_t bits = len * 8;
        uint8_t pad = 0x80;
        add(&pad, 1);
        uint8_t z = 0;
        while (len % 64 != 56) add(&z, 1);
        for (int i = 7; i >= 0; i--) { uint8_t b = (uint8_t)(bits >> (i * 8)); add(&b, 1); }
        char out[41];
        for (int i = 0; i < 5; i++) snprintf(out + i * 8, 9, "%08x", h[i]);
        return out;
    }
};

// ---------------------------------------------------------------- zip reading
#ifdef _WIN32
FILE* open_read(const fs::path& p) { return _wfopen(p.c_str(), L"rb"); }
FILE* open_write(const fs::path& p) { return _wfopen(p.c_str(), L"wb"); }
#else
FILE* open_read(const fs::path& p) { return fopen(p.c_str(), "rb"); }
FILE* open_write(const fs::path& p) { return fopen(p.c_str(), "wb"); }
#define _fseeki64 fseeko
#define _ftelli64 ftello
#endif

struct Entry {
    std::string name;
    uint16_t method = 0;
    uint32_t crc = 0, csize = 0, usize = 0, local = 0;
};

uint16_t rd16(const uint8_t* p) { return p[0] | (p[1] << 8); }
uint32_t rd32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

struct Zip {
    FILE* f = nullptr;
    std::vector<Entry> entries;
    ~Zip() { if (f) fclose(f); }
    bool open(const fs::path& path) {
        f = open_read(path);
        if (!f) return false;
        _fseeki64(f, 0, SEEK_END);
        int64_t size = _ftelli64(f);
        if (size < 22) return false;
        int64_t tail = std::min<int64_t>(size, 65557);
        std::vector<uint8_t> t(tail);
        _fseeki64(f, size - tail, SEEK_SET);
        if (fread(t.data(), 1, tail, f) != (size_t)tail) return false;
        int64_t eocd = -1;
        for (int64_t i = tail - 22; i >= 0; i--)
            if (rd32(&t[i]) == 0x06054b50) { eocd = i; break; }
        if (eocd < 0) return false;
        uint32_t count = rd16(&t[eocd + 10]), cd_size = rd32(&t[eocd + 12]), cd_off = rd32(&t[eocd + 16]);
        std::vector<uint8_t> cd(cd_size);
        _fseeki64(f, cd_off, SEEK_SET);
        if (fread(cd.data(), 1, cd_size, f) != cd_size) return false;
        size_t p = 0;
        for (uint32_t i = 0; i < count; i++) {
            if (p + 46 > cd.size() || rd32(&cd[p]) != 0x02014b50) return false;
            Entry e;
            e.method = rd16(&cd[p + 10]);
            e.crc = rd32(&cd[p + 16]);
            e.csize = rd32(&cd[p + 20]);
            e.usize = rd32(&cd[p + 24]);
            uint16_t n = rd16(&cd[p + 28]), x = rd16(&cd[p + 30]), c = rd16(&cd[p + 32]);
            e.local = rd32(&cd[p + 42]);
            if (p + 46 + n > cd.size()) return false;
            e.name.assign((const char*)&cd[p + 46], n);
            entries.push_back(std::move(e));
            p += 46 + n + x + c;
        }
        return true;
    }
    const Entry* find(const char* name) const {
        for (auto& e : entries) if (e.name == name) return &e;
        return nullptr;
    }
    // Stream one entry's bytes to `sink`. Checks the CRC.
    template <class Sink>
    bool read(const Entry& e, Sink sink) {
        uint8_t lh[30];
        _fseeki64(f, e.local, SEEK_SET);
        if (fread(lh, 1, 30, f) != 30 || rd32(lh) != 0x04034b50) return false;
        _fseeki64(f, (int64_t)e.local + 30 + rd16(lh + 26) + rd16(lh + 28), SEEK_SET);
        std::vector<uint8_t> in(1 << 16), out(1 << 16);
        uint32_t left = e.csize, crc = crc32(0, nullptr, 0);
        if (e.method == 0) {
            while (left) {
                uint32_t n = std::min<uint32_t>(left, (uint32_t)in.size());
                if (fread(in.data(), 1, n, f) != n) return false;
                crc = crc32(crc, in.data(), n);
                if (!sink(in.data(), n)) return false;
                left -= n;
            }
        } else if (e.method == 8) {
            z_stream z{};
            if (inflateInit2(&z, -15) != Z_OK) return false;
            int r = Z_OK;
            while (r != Z_STREAM_END) {
                if (z.avail_in == 0) {
                    uint32_t n = std::min<uint32_t>(left, (uint32_t)in.size());
                    if (n == 0) break;
                    if (fread(in.data(), 1, n, f) != n) { inflateEnd(&z); return false; }
                    left -= n;
                    z.next_in = in.data();
                    z.avail_in = n;
                }
                z.next_out = out.data();
                z.avail_out = (uInt)out.size();
                r = inflate(&z, Z_NO_FLUSH);
                if (r != Z_OK && r != Z_STREAM_END) { inflateEnd(&z); return false; }
                size_t got = out.size() - z.avail_out;
                crc = crc32(crc, out.data(), (uInt)got);
                if (got && !sink(out.data(), got)) { inflateEnd(&z); return false; }
            }
            inflateEnd(&z);
            if (r != Z_STREAM_END) return false;
        } else {
            return false;
        }
        return crc == e.crc;
    }
};

bool lower_ends(const std::string& s, const char* suf) {
    size_t n = strlen(suf);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)s[s.size() - n + i]) != suf[i]) return false;
    return true;
}

// The app's package and version, from the APK's AndroidManifest.xml (Android's binary XML).
bool manifest_info(Zip& z, std::string& package, std::string& version) {
    const Entry* e = z.find("AndroidManifest.xml");
    std::vector<uint8_t> d;
    if (!e || e->usize > (4u << 20) || !z.read(*e, [&](const uint8_t* p, size_t n) { d.insert(d.end(), p, p + n); return true; })) return false;
    auto has = [&](size_t o, size_t n) { return o <= d.size() && n <= d.size() - o; };
    std::vector<std::string> str;
    size_t p = 8;
    while (has(p, 8)) {
        uint16_t type = rd16(&d[p]), head = rd16(&d[p + 2]);
        uint32_t size = rd32(&d[p + 4]);
        if (size < 8 || !has(p, size)) return false;
        if (type == 0x0001 && size >= 28) {  // the strings
            uint32_t count = rd32(&d[p + 8]), flags = rd32(&d[p + 16]), start = rd32(&d[p + 20]);
            for (uint32_t i = 0; i < count && has(p + head + i * 4ull, 4); i++) {
                size_t o = p + (size_t)start + rd32(&d[p + head + i * 4ull]);
                std::string t;
                if (flags & 0x100) {  // UTF-8: two short lengths, then the text
                    if (!has(o, 2)) return false;
                    o += (d[o] & 0x80) ? 2 : 1;
                    if (!has(o, 1)) return false;
                    o += (d[o] & 0x80) ? 2 : 1;
                    for (; has(o, 1) && d[o]; o++) t += (char)d[o];
                } else {
                    if (!has(o, 2)) return false;
                    for (o += 2; has(o, 2) && rd16(&d[o]); o += 2) t += rd16(&d[o]) < 128 ? (char)d[o] : '?';
                }
                str.push_back(t);
            }
        } else if (type == 0x0102 && size >= 36) {  // the first element is <manifest>
            uint16_t first = rd16(&d[p + 24]), step = rd16(&d[p + 26]), count = rd16(&d[p + 28]);
            for (uint32_t i = 0; i < count; i++) {
                size_t a = p + 16 + first + (size_t)i * step;
                if (!has(a, 20)) return false;
                uint32_t name = rd32(&d[a + 4]), value = rd32(&d[a + 16]);
                if (name >= str.size() || d[a + 15] != 3 || value >= str.size()) continue;
                if (str[name] == "package") package = str[value];
                if (str[name] == "versionName") version = str[value];
            }
            return !package.empty();
        }
        p += size;
    }
    return false;
}

}  // namespace

// The game was sold under more than one package name (com.chillingo.heman.android.ajagplay, ...rowgplay). The program
// is the same except for that name inside the names of the store items, so the name is evened out before comparing.
Check check_apk(const std::string& path) {
    Zip z;
    if (!z.open(fs::u8path(path))) return {false, "Not a working APK. The download may be incomplete."};
    std::string package, version;
    if (!manifest_info(z, package, version)) return {false, "Not a working APK. The download may be incomplete."};
    if (package.rfind("com.chillingo.heman", 0) != 0) return {false, "This is a different app, not He-Man."};
    if (version != "1.0.3") return {false, "This is He-Man " + version + ". Version 1.0.3 is needed."};
    const Entry* e = z.find(LIB_ENTRY);
    if (!e) return {false, "He-Man 1.0.3, but the game itself is missing."};
    std::string lib;
    if (e->usize > (64u << 20) || !z.read(*e, [&](const uint8_t* d, size_t n) { lib.append((const char*)d, n); return true; }))
        return {false, "This APK is damaged. Try downloading it again."};
    const std::string base = "com.chillingo.heman.android.", known = "ajagplay";
    for (size_t p = lib.find(base); p != std::string::npos; p = lib.find(base, p + 1))
        if (p + base.size() + known.size() < lib.size() && lib[p + base.size() + known.size()] == '.') lib.replace(p + base.size(), known.size(), known);
    Sha1 h;
    h.add(lib.data(), lib.size());
    if (h.hex() != LIB_SHA1) return {false, "He-Man 1.0.3, but this copy has been modified."};
    return {true, "He-Man 1.0.3"};
}

Check check_obb(const std::string& path) {
    Zip z;
    if (!z.open(fs::u8path(path))) return {false, "Not a working OBB. The download may be incomplete."};
    bool sounds = false, art = false;
    for (auto& e : z.entries) {
        if (e.name.rfind("sounds/", 0) == 0) sounds = true;
        if (e.name.rfind("screen-xlarge/", 0) == 0) art = true;
    }
    if (!sounds || !art) return {false, "This is a different game's data, not He-Man's."};
    return {true, "He-Man's game data"};
}

// The data file in the APK's own folder or a folder directly inside it.
std::string find_obb_beside(const std::string& apk) {
    std::error_code ec;
    auto opts = fs::directory_options::skip_permission_denied;
    for (fs::recursive_directory_iterator it(fs::u8path(apk).parent_path(), opts, ec), end; !ec && it != end; it.increment(ec)) {
        if (it.depth() >= 1) it.disable_recursion_pending();
        std::error_code e2;
        std::string p = it->path().u8string();
        if (lower_ends(p, ".obb") && it->is_regular_file(e2) && check_obb(p).ok) return p;
    }
    return "";
}

bool find_copy(const std::string& where, Found& out, std::string& why) {
    out = {};
    std::error_code ec;
    fs::path root = fs::u8path(where);
    std::vector<fs::path> files;
    if (fs::is_regular_file(root, ec)) {
        files.push_back(root);
        root = root.parent_path();
    }
    // the chosen folder and the folders inside it, two levels down
    auto opts = fs::directory_options::skip_permission_denied;
    for (fs::recursive_directory_iterator it(root, opts, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        if (it.depth() > 2) { it.disable_recursion_pending(); continue; }
        if (it->is_regular_file(ec)) files.push_back(it->path());
    }
    bool saw_apk = false, saw_obb = false;
    std::string apk_why;
    for (auto& f : files) {
        std::string n = f.filename().u8string();
        if (out.apk.empty() && lower_ends(n, ".apk")) {
            saw_apk = true;
            Check c = check_apk(f.u8string());
            if (c.ok) out.apk = f.u8string();
            else apk_why = n + ": " + c.message + "\n";
        }
        if (out.obb.empty() && lower_ends(n, ".obb")) {
            saw_obb = true;
            if (check_obb(f.u8string()).ok) out.obb = f.u8string();
        }
    }
    if (!out.apk.empty() && !out.obb.empty()) return true;
    why.clear();
    if (out.apk.empty())
        why += saw_apk ? apk_why : "No He-Man APK was found there.\n";
    if (out.obb.empty())
        why += saw_obb ? "The OBB file found there is not He-Man's game data.\n"
                       : std::string("No OBB data file was found there (") + OBB_NAME + ").\n";
    return false;
}

bool install(const Found& src, const std::string& game_dir, Progress progress, std::string& err) {
    fs::path dst = fs::u8path(game_dir);
    fs::path tmp = dst;
    tmp += ".partial";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    Zip apk, obb;
    if (!apk.open(fs::u8path(src.apk)) || !obb.open(fs::u8path(src.obb))) { err = "Could not read the APK or OBB."; return false; }

    struct Job { Zip* z; const Entry* e; fs::path to; };
    std::vector<Job> jobs;
    uint64_t total = 0;
    for (auto& e : apk.entries) {
        if (e.name == LIB_ENTRY) jobs.push_back({&apk, &e, tmp / "lib" / "libnative-activity.so"});
        else if (e.name.rfind("assets/", 0) == 0 && e.name.back() != '/')
            jobs.push_back({&apk, &e, tmp / "assets" / fs::u8path(e.name.substr(7))});
        else continue;
        total += e.usize;
    }
    for (auto& e : obb.entries) {
        if (e.name.empty() || e.name.back() == '/') continue;
        if (e.name.find("..") != std::string::npos || e.name[0] == '/') continue;
        jobs.push_back({&obb, &e, tmp / "data" / fs::u8path(e.name)});
        total += e.usize;
    }
    uint64_t done = 0;
    for (auto& j : jobs) {
        fs::create_directories(j.to.parent_path(), ec);
        FILE* out = open_write(j.to);
        if (!out) { err = "Could not write " + j.to.u8string(); fs::remove_all(tmp, ec); return false; }
        bool ok = j.z->read(*j.e, [&](const uint8_t* d, size_t n) {
            done += n;
            if (progress) progress(total ? (float)((double)done / total) : 1.f);
            return fwrite(d, 1, n, out) == n;
        });
        fclose(out);
        if (!ok) { err = std::string(j.z == &apk ? "The APK" : "The game data (.obb)") + " is damaged, or the disk is full."; log_info("setup: failed on %s", j.e->name.c_str()); fs::remove_all(tmp, ec); return false; }
    }
    fs::remove_all(dst, ec);
    fs::rename(tmp, dst, ec);
    if (ec) { err = "Could not finish the game folder: " + ec.message(); return false; }
    log_info("setup: installed the game files into %s (%zu files)", dst.u8string().c_str(), jobs.size());
    return true;
}

}  // namespace setup
