// Touch-screen wording baked into the game's own artwork, repainted for a controller.
// The game's file is read from the player's copy, changed in memory and cached in the save folder;
// nothing of the original art ships with the port.
#include "shared.h"
#include "button_art.h"
#include "text_art.h"
#include "bindings.h"
#include <map>
#include <mutex>
#include <cmath>
#include <vector>
#include <array>
#include <algorithm>
#include <cstring>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO_WARNINGS
#include "stb_image.h"
#include "stb_image_write.h"

namespace fs = std::filesystem;

namespace texpatch {
namespace {

constexpr int VERSION = 3;  // raise when the drawing changes, so old caches are remade

struct Img {
    int w = 0, h = 0;
    std::vector<unsigned char> px;  // RGBA
    unsigned char* at(int x, int y) { return &px[(size_t(y) * w + x) * 4]; }
};

// Draw an 8-bit coverage mask (scaled bilinearly to dw x dh) in a solid colour.
template <class Sample>
void blend_mask(Img& im, int x0, int y0, int dw, int dh, int sw, int sh, Sample sample,
                const unsigned char rgb[3], float opacity) {
    for (int y = 0; y < dh; y++) {
        for (int x = 0; x < dw; x++) {
            int px = x0 + x, py = y0 + y;
            if (px < 0 || py < 0 || px >= im.w || py >= im.h) continue;
            float fx = (x + 0.5f) * sw / dw - 0.5f, fy = (y + 0.5f) * sh / dh - 0.5f;
            // area-average when shrinking a lot, else bilinear
            float a = 0;
            int nx = std::max(1, sw / dw), ny = std::max(1, sh / dh);
            for (int j = 0; j < ny; j++)
                for (int i = 0; i < nx; i++) {
                    float sx = fx + (i - (nx - 1) * 0.5f), sy = fy + (j - (ny - 1) * 0.5f);
                    int ix = (int)std::floor(sx), iy = (int)std::floor(sy);
                    float tx = sx - ix, ty = sy - iy;
                    auto s = [&](int u, int v) {
                        u = std::clamp(u, 0, sw - 1); v = std::clamp(v, 0, sh - 1);
                        return sample(u, v);
                    };
                    a += (s(ix, iy) * (1 - tx) + s(ix + 1, iy) * tx) * (1 - ty) +
                         (s(ix, iy + 1) * (1 - tx) + s(ix + 1, iy + 1) * tx) * ty;
                }
            a = a / (nx * ny) * opacity;
            if (a <= 0) continue;
            unsigned char* d = im.at(px, py);
            for (int k = 0; k < 3; k++) d[k] = (unsigned char)std::lround(d[k] * (1 - a) + rgb[k] * a);
        }
    }
}

void draw_word(Img& im, const text_art::Mask& m, float cx, float top, float cap_h, const unsigned char rgb[3]) {
    int dh = (int)std::lround(cap_h);
    int dw = (int)std::lround(cap_h * m.w / m.h * 0.86f);  // a little narrower, like the sign's own lettering
    blend_mask(im, (int)std::lround(cx - dw / 2.0f), (int)std::lround(top), dw, dh, m.w, m.h,
               [&](int u, int v) { return m.a[size_t(v) * m.w + u] / 255.0f; }, rgb, 1.0f);
}

void draw_glyph(Img& im, int which, float cx, float cy, float size) {
    int d = (int)std::lround(size);
    int x0 = (int)std::lround(cx - size / 2), y0 = (int)std::lround(cy - size / 2);
    const unsigned char* g = glyphs::round(bindings::style(), which);
    constexpr int S = glyphs::SIZE;
    for (int y = 0; y < d; y++)
        for (int x = 0; x < d; x++) {
            int px = x0 + x, py = y0 + y;
            if (px < 0 || py < 0 || px >= im.w || py >= im.h) continue;
            // bilinear sample of premultiplied colour
            float sx = (x + 0.5f) * S / d - 0.5f, sy = (y + 0.5f) * S / d - 0.5f;
            int ix = (int)std::floor(sx), iy = (int)std::floor(sy);
            float tx = sx - ix, ty = sy - iy;
            float acc[4] = {0, 0, 0, 0};
            for (int j = 0; j < 2; j++)
                for (int i = 0; i < 2; i++) {
                    int u = std::clamp(ix + i, 0, S - 1), v = std::clamp(iy + j, 0, S - 1);
                    float wgt = (i ? tx : 1 - tx) * (j ? ty : 1 - ty);
                    const unsigned char* s = &g[(size_t(v) * S + u) * 4];
                    float al = s[3] / 255.0f;
                    for (int k = 0; k < 3; k++) acc[k] += s[k] * al * wgt;
                    acc[3] += al * wgt;
                }
            if (acc[3] <= 0) continue;
            unsigned char* dst = im.at(px, py);
            for (int k = 0; k < 3; k++) dst[k] = (unsigned char)std::lround(acc[k] + dst[k] * (1 - acc[3]));
        }
}

// Fill the pixels marked in `mask` from their unmarked surroundings, ring by ring.
void inpaint(Img& im, std::vector<unsigned char>& mask, int x0, int y0, int x1, int y1) {
    for (int pass = 0; pass < 200; pass++) {
        std::vector<std::pair<int, int>> ring;
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) {
                if (!mask[size_t(y) * im.w + x]) continue;
                int n = 0;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        int u = x + dx, v = y + dy;
                        if ((dx || dy) && u >= 0 && v >= 0 && u < im.w && v < im.h && !mask[size_t(v) * im.w + u]) n++;
                    }
                if (n) ring.push_back({x, y});
            }
        if (ring.empty()) break;
        std::vector<std::array<unsigned char, 3>> col(ring.size());
        for (size_t i = 0; i < ring.size(); i++) {
            auto [x, y] = ring[i];
            float acc[3] = {0, 0, 0}, wsum = 0;
            for (int dy = -2; dy <= 2; dy++)
                for (int dx = -2; dx <= 2; dx++) {
                    int u = x + dx, v = y + dy;
                    if (u < 0 || v < 0 || u >= im.w || v >= im.h || mask[size_t(v) * im.w + u]) continue;
                    float wgt = 1.0f / (dx * dx + dy * dy);
                    unsigned char* s = im.at(u, v);
                    for (int k = 0; k < 3; k++) acc[k] += s[k] * wgt;
                    wsum += wgt;
                }
            for (int k = 0; k < 3; k++) col[i][k] = (unsigned char)std::lround(acc[k] / wsum);
        }
        for (size_t i = 0; i < ring.size(); i++) {
            auto [x, y] = ring[i];
            unsigned char* d = im.at(x, y);
            for (int k = 0; k < 3; k++) d[k] = col[i][k];
            mask[size_t(y) * im.w + x] = 0;
        }
    }
}

// Orko's sign: "SWIPE SCREEN TO CAST" -> "PRESS (A) TO CAST". Coordinates are for the 512-wide
// (screen-xlarge) art and scale with the file.
bool paint_orko_sign(Img& im) {
    if (im.w < 200) return false;
    const float s = im.w / 512.0f;
    // The words sit on plain parchment between the two pins and above the red arrow.
    int x0 = (int)(58 * s), x1 = (int)(216 * s), y0 = (int)(78 * s), y1 = (int)(200 * s);
    x1 = std::min(x1, im.w); y1 = std::min(y1, im.h);
    std::vector<unsigned char> mask(size_t(im.w) * im.h, 0);
    int found = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            unsigned char* p = im.at(x, y);
            float luma = 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
            bool reddish = p[0] > 120 && p[1] < 90;  // the arrow, if it reaches in
            if (luma < 140 && !reddish) { mask[size_t(y) * im.w + x] = 1; found++; }
        }
    if (found < 200 * s * s) return false;  // not the picture we expect
    // grow the marks so anti-aliased edges go too
    int grow = std::max(1, (int)std::lround(2 * s));
    std::vector<unsigned char> m2 = mask;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            if (!mask[size_t(y) * im.w + x]) continue;
            for (int dy = -grow; dy <= grow; dy++)
                for (int dx = -grow; dx <= grow; dx++) {
                    int u = x + dx, v = y + dy;
                    if (u >= x0 && v >= y0 && u < x1 && v < y1) m2[size_t(v) * im.w + u] = 1;
                }
        }
    mask.swap(m2);
    inpaint(im, mask, x0, y0, x1, y1);

    const unsigned char ink[3] = {42, 34, 18};
    const float cx = 138 * s;
    draw_word(im, text_art::press, cx, 84 * s, 34 * s, ink);
    draw_glyph(im, bindings::accept_button(), cx, 144 * s, 44 * s);
    draw_word(im, text_art::tocast, cx, 168 * s, 30 * s, ink);
    return true;
}

// Put an RGBA picture (sw x sh) into a dw x dh box, replacing what was there (alpha included).
void put_rgba(Img& im, const unsigned char* src, int sw, int sh, int x0, int y0, int dw, int dh) {
    for (int y = 0; y < dh; y++)
        for (int x = 0; x < dw; x++) {
            int px = x0 + x, py = y0 + y;
            if (px < 0 || py < 0 || px >= im.w || py >= im.h) continue;
            // area-average when shrinking, premultiplied so the transparent edge doesn't darken
            float fx0 = float(x) * sw / dw, fx1 = float(x + 1) * sw / dw, fy0 = float(y) * sh / dh, fy1 = float(y + 1) * sh / dh;
            float acc[4] = {0, 0, 0, 0}, wsum = 0;
            for (int v = (int)fy0; v < (int)std::ceil(fy1) && v < sh; v++)
                for (int u = (int)fx0; u < (int)std::ceil(fx1) && u < sw; u++) {
                    float wx = std::min(fx1, u + 1.0f) - std::max(fx0, (float)u), wy = std::min(fy1, v + 1.0f) - std::max(fy0, (float)v);
                    float wgt = wx * wy;
                    if (wgt <= 0) continue;
                    const unsigned char* s = &src[(size_t(v) * sw + u) * 4];
                    float al = s[3] / 255.0f;
                    for (int k = 0; k < 3; k++) acc[k] += s[k] * al * wgt;
                    acc[3] += al * wgt;
                    wsum += wgt;
                }
            unsigned char* d = im.at(px, py);
            float a = wsum > 0 ? acc[3] / wsum : 0;
            for (int k = 0; k < 3; k++) d[k] = acc[3] > 0 ? (unsigned char)std::lround(std::clamp(acc[k] / acc[3], 0.f, 255.f)) : 0;
            d[3] = (unsigned char)std::lround(a * 255);
        }
}

// The game's fonts draw five touch icons inline in its instructions: TAP and the swipe arrows (forward, back,
// up, down). Each becomes the badge of the button bound to that move; the font file says where each icon sits.
std::string g_host;  // file being patched
bool paint_font_icons(Img& im) {
    static const struct { const char* png; const char* hfnt; } FONTS[] = {
        {"Bubbly_Font_small.png", "MUBubblySmallFont.hfnt"}, {"Font_Body_White.png", "MUWhiteBodyFont.hfnt"}};
    fs::path host = fs::u8path(g_host);
    std::string hfnt;
    for (auto& f : FONTS)
        if (host.filename().u8string() == f.png) hfnt = f.hfnt;
    if (hfnt.empty()) return false;
    std::vector<unsigned char> d;
    {
        FILE* f = _wfopen((host.parent_path().parent_path().parent_path() / "font" / hfnt).c_str(), L"rb");
        if (!f) return false;
        unsigned char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) d.insert(d.end(), buf, buf + n);
        fclose(f);
    }
    // u16 name length, UTF-16 name, f32 line height, f32 base, u32 count, then per glyph:
    // u16 code point, f32 x, y, w, h (pixels), u16
    auto u16 = [&](size_t o) { return o + 2 <= d.size() ? unsigned(d[o] | d[o + 1] << 8) : 0u; };
    auto f32 = [&](size_t o) { float v = 0; if (o + 4 <= d.size()) memcpy(&v, &d[o], 4); return v; };
    size_t o = 2 + 2 * size_t(u16(0)) + 8;
    if (o + 4 > d.size()) return false;
    unsigned count = u16(o) | u16(o + 2) << 16;
    o += 4;
    struct { unsigned cp; bindings::Action act; } ICONS[] = {
        {0xA1, bindings::ATTACK}, {0x2122, bindings::AXE_THROW}, {0xA3, bindings::THUNDER_PUNCH},
        {0xA2, bindings::JUMP}, {0x221E, bindings::TORNADO}};
    int done = 0;
    for (unsigned i = 0; i < count && o + 20 <= d.size(); i++, o += 20) {
        unsigned cp = u16(o);
        for (auto& ic : ICONS) {
            if (cp != ic.cp) continue;
            int x = (int)std::lround(f32(o + 2)), y = (int)std::lround(f32(o + 6));
            int w = (int)std::lround(f32(o + 10)), h = (int)std::lround(f32(o + 14));
            if (w <= 0 || h <= 0 || x < 0 || y < 0 || x + w > im.w || y + h > im.h) continue;
            int b = bindings::button_for(ic.act);
            put_rgba(im, glyphs::pill(bindings::style(), b), glyphs::PILL_W, glyphs::PILL_H, x, y, w, h);
            done++;
        }
    }
    return done > 0;
}

// Touch-only tutorial art (thumbs, "LEFT THUMB: SLIDE TO MOVE", "PRESS HERE" labels, the screen divider):
// made fully transparent. The tutorial text boxes and HUD glyphs say which buttons to use.
static bool paint_clear(Img& im) {
    for (size_t i = 3; i < im.px.size(); i += 4) im.px[i] = 0;
    return true;
}

// The Store's top bar: its left end has a slot for the removed "buy gems" button between Back and the title frame.
// The frame's end is moved left to sit next to Back, as on the game's other screens, and the frame is made longer.
// The picture holds three pieces, one above the other: left end, stretched middle, right end.
static bool paint_store_bar(Img& im) {
    if (im.w * 216 != im.h * 360) return false;  // not the picture this was made for
    float s = im.w / 360.f;
    int from = (int)std::lround(288 * s), to = (int)std::lround(194 * s), rows = im.h / 3, n = im.w - from;
    for (int y = 0; y < rows; y++) {
        for (int x = 0; x < n; x++) memcpy(im.at(to + x, y), im.at(from + x, y), 4);  // moves left: never reads a written pixel
        for (int x = to + n; x < im.w - 1; x++) memcpy(im.at(x, y), im.at(im.w - 1, y), 4);  // plain frame up to the join
    }
    return true;
}

struct Rule {
    const char* suffix;
    bool (*paint)(Img&);
    enum { FIXED, PER_STYLE, PER_BINDING } depends;  // on nothing, the controller type, or that and the button table
};
const Rule RULES[] = {
    {"textures/mu_orkominigame/orko_bg_left.png", paint_orko_sign, Rule::PER_STYLE},
    {"textures/mu_font/Bubbly_Font_small.png", paint_font_icons, Rule::PER_BINDING},
    {"textures/mu_font/Font_Body_White.png", paint_font_icons, Rule::PER_BINDING},
    {"textures/mu_tutorial/blue_thumb.png", paint_clear, Rule::FIXED},
    {"textures/mu_tutorial/thumb_circle.png", paint_clear, Rule::FIXED},
    {"textures/mu_tutorial/tutorial_thumbs.png", paint_clear, Rule::FIXED},
    {"textures/mu_tutorial/tutorial_thumbs_glow.png", paint_clear, Rule::FIXED},
    {"textures/mu_tutorial/left_thumb_press.png", paint_clear, Rule::FIXED},
    {"textures/mu_tutorial/right_thumb_press.png", paint_clear, Rule::FIXED},
    {"textures/mu_tutorial/text_drag_to_move.png", paint_clear, Rule::FIXED},
    {"textures/mu_tutorial/text_tap_to_attack.png", paint_clear, Rule::FIXED},
    {"textures/mu_tutorial/tutorial_divider.png", paint_clear, Rule::FIXED},
    {"textures/mu_tutorial/tutorial_divider_arrow.png", paint_clear, Rule::FIXED},
    {"textures/mu_tutorial/help_hand.png", paint_clear, Rule::FIXED},
    {"textures/mu_tutorial/MAA_hand.png", paint_clear, Rule::FIXED},
    {"textures/mu_store_menu/store_top_bar.png", paint_store_bar, Rule::FIXED},
};

std::mutex g_mtx;
std::vector<std::string> g_font_files;

bool ends_with(const std::string& s, const char* suf) {
    size_t n = strlen(suf);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; i++) {
        char a = s[s.size() - n + i], b = suf[i];
        if (a == '\\') a = '/';
        if (a != b) return false;
    }
    return true;
}

}  // namespace

bool patch_file(const std::string& src, const std::string& dst) {
    for (const Rule& r : RULES) {
        if (!ends_with(src, r.suffix)) continue;
        std::vector<unsigned char> bytes;
        {
            FILE* f = _wfopen(fs::u8path(src).c_str(), L"rb");
            if (!f) return false;
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            bytes.resize(n > 0 ? n : 0);
            if (n > 0 && fread(bytes.data(), 1, n, f) != (size_t)n) bytes.clear();
            fclose(f);
        }
        Img im;
        int comp = 0;
        unsigned char* data = stbi_load_from_memory(bytes.data(), (int)bytes.size(), &im.w, &im.h, &comp, 4);
        if (!data) return false;
        im.px.assign(data, data + size_t(im.w) * im.h * 4);
        stbi_image_free(data);
        g_host = src;
        if (!r.paint(im)) return false;
        std::error_code ec;
        fs::create_directories(fs::u8path(dst).parent_path(), ec);
        std::string tmp = dst + ".tmp";
        FILE* out = _wfopen(fs::u8path(tmp).c_str(), L"wb");
        if (!out) return false;
        int ok = stbi_write_png_to_func([](void* ctx, void* d, int n) { fwrite(d, 1, n, (FILE*)ctx); },
                                        out, im.w, im.h, 4, im.px.data(), im.w * 4);
        fclose(out);
        if (!ok) return false;
        fs::rename(fs::u8path(tmp), fs::u8path(dst), ec);
        return !ec;
    }
    return false;
}

// Size of a picture in g_font_files without painting it.
bool image_size(const std::string& host, int& w, int& h) {
    std::lock_guard<std::mutex> lk(g_mtx);
    static std::map<std::string, std::pair<int, int>> known;
    auto it = known.find(host);
    if (it == known.end()) {
        unsigned char b[24] = {};
        if (FILE* f = _wfopen(fs::u8path(host).c_str(), L"rb")) { if (fread(b, 1, 24, f) != 24) memset(b, 0, 24); fclose(f); }
        it = known.emplace(host, std::make_pair(int(b[18] << 8 | b[19]), int(b[22] << 8 | b[23]))).first;  // PNG header
    }
    w = it->second.first; h = it->second.second;
    return w > 0 && h > 0;
}

std::vector<std::string> font_files() {
    std::lock_guard<std::mutex> lk(g_mtx);
    return g_font_files;
}

bool font_image(const std::string& host, std::vector<unsigned char>& rgba, int& w, int& h) {
    std::lock_guard<std::mutex> lk(g_mtx);
    std::vector<unsigned char> bytes;
    FILE* f = _wfopen(fs::u8path(host).c_str(), L"rb");
    if (!f) return false;
    unsigned char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) bytes.insert(bytes.end(), buf, buf + n);
    fclose(f);
    Img im;
    int comp = 0;
    unsigned char* data = stbi_load_from_memory(bytes.data(), (int)bytes.size(), &im.w, &im.h, &comp, 4);
    if (!data) return false;
    im.px.assign(data, data + size_t(im.w) * im.h * 4);
    stbi_image_free(data);
    g_host = host;
    bool painted = false;
    for (const Rule& r : RULES)
        if (ends_with(host, r.suffix)) painted = r.paint(im);
    if (!painted) return false;
    rgba.swap(im.px);
    w = im.w; h = im.h;
    return true;
}

std::string redirect(const std::string& host) {
    bool hit = false;
    int depends = Rule::FIXED;
    for (const Rule& r : RULES)
        if (ends_with(host, r.suffix)) hit = true, depends = r.depends;
    if (!hit || g_save_dir.empty()) return host;
    {
        std::error_code ec;
        if (!fs::is_regular_file(fs::u8path(host), ec)) return host;  // the game also looks in folders it doesn't have
    }
    // one cached copy per density folder (screen-med/large/xlarge)
    std::string tag;
    for (const char* d : {"screen-xlarge", "screen-large", "screen-med", "screen-small"})
        if (host.find(d) != std::string::npos) { tag = d; break; }
    std::string name = fs::u8path(host).filename().u8string();
    std::string dst = (fs::u8path(g_save_dir) / "cache" /
                       ("v" + std::to_string(VERSION) + "_" + tag + "_" +
                        (depends == Rule::FIXED ? "" : bindings::style_tag()) + (depends == Rule::PER_BINDING ? bindings::signature() + "_" : std::string()) + name)).u8string();
    std::lock_guard<std::mutex> lk(g_mtx);
    if (depends != Rule::FIXED && std::find(g_font_files.begin(), g_font_files.end(), host) == g_font_files.end())
        g_font_files.push_back(host);
    std::error_code ec;
    if (fs::exists(fs::u8path(dst), ec)) return dst;
    if (patch_file(host, dst)) {
        log_info("texpatch: repainted %s", name.c_str());
        return dst;
    }
    log_info("texpatch: left %s as it is", host.c_str());
    return host;
}

}  // namespace texpatch
