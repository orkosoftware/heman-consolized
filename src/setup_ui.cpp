// The first-start window: a box to choose the game's two files, the APK and its OBB (filled in by itself when it is
// beside the APK), and a box for an optional title song. Works with mouse, keyboard and controller.
#ifdef _WIN32
#include <algorithm>
#include <windows.h>
#include <objidl.h>
namespace Gdiplus { using std::min; using std::max; }
#include <gdiplus.h>
#endif
#include "shared.h"
#include "setup.h"
#include <SDL3/SDL.h>
#include <atomic>
#include <deque>
#include <sstream>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
extern bool g_headless;

namespace setup {
std::string g_script;
#ifdef _WIN32
namespace {
using namespace Gdiplus;

enum Item { APK, OBB, SONG, QUIT, GO, NONE };
enum Tone { HINT, GOOD, BAD };
struct Row { std::string path, note; Tone tone = HINT; };  // path: also shown when the file was refused

constexpr float W = 640, LINE_H = 72, FILES_H = 164, ROW_H = 84, ROW_GAP = 12, TOP = 104, PAD = 28;
constexpr int KEY_REPEAT_MS = 220;
const char* SONG_EXT[] = {"mp3", "m4a", "wav", "wma", "flac"};

std::atomic<int> g_pick_state{0};  // 0 no answer yet, 1 chosen, 2 cancelled
std::string g_pick;
void SDLCALL on_pick(void*, const char* const* list, int) {
    if (list && list[0]) { g_pick = list[0]; g_pick_state = 1; }
    else g_pick_state = 2;
}

std::wstring wide(const std::string& s) { return fs::u8path(s).wstring(); }
std::string file_name(const std::string& p) { return fs::u8path(p).filename().u8string(); }
std::string ext_of(const std::string& p) {
    std::string e = fs::u8path(p).extension().u8string();
    if (!e.empty()) e.erase(0, 1);
    for (char& c : e) c = (char)tolower((unsigned char)c);
    return e;
}

struct Window {
    std::string game_dir, exe_dir;
    SDL_Window* win = nullptr;
    SDL_Renderer* ren = nullptr;
    SDL_Texture* tex = nullptr;
    HDC dc = nullptr;
    HBITMAP dib = nullptr;
    void* bits = nullptr;
    int pw = 0, ph = 0;
    float scale = 1;
    Row apk, obb, song;
    int focus = APK, hover = NONE;
    int picking = NONE;
    std::string error;
    bool installing = false, quit = false;
    std::atomic<float> progress{0.f};
    std::atomic<bool> finished{false};
    bool ok = false;
    std::string install_error;
    std::thread worker;
    std::vector<SDL_Gamepad*> pads;
    std::deque<std::string> script, script_picks;

    bool ready() const { return apk.tone == GOOD && obb.tone == GOOD; }
    float height() const { return TOP + FILES_H + ROW_GAP + ROW_H + ROW_GAP + 76; }
    std::vector<int> items() const {
        std::vector<int> v{APK, OBB, SONG, QUIT};
        if (ready()) v.push_back(GO);
        return v;
    }
    RectF rect(int it) const {
        if (it == GO) return RectF(W - PAD - 170, height() - 60, 170, 38);
        if (it == QUIT) return RectF(PAD, height() - 60, 100, 38);
        if (it == SONG) return RectF(PAD, TOP + FILES_H + ROW_GAP, W - 2 * PAD, ROW_H);
        return RectF(PAD + 8, TOP + 8 + (it == OBB ? LINE_H + 4 : 0), W - 2 * PAD - 16, LINE_H);  // inside the files box
    }
    int hit(float x, float y) const {
        for (int it : items()) if (rect(it).Contains(x / scale, y / scale)) return it;
        return NONE;
    }

    // ---- choosing files
    void set_apk(const std::string& p) {
        apk.path = p;
        error.clear();
        Check c = check_apk(p);
        apk.note = c.message;
        apk.tone = c.ok ? GOOD : BAD;
        if (!c.ok) { focus = APK; return; }
        if (obb.tone != GOOD) {
            std::string found = find_obb_beside(p);
            if (!found.empty()) obb = {found, "He-Man's game data, found beside the APK", GOOD};
        }
        focus = ready() ? GO : OBB;
    }
    void set_obb(const std::string& p) {
        error.clear();
        Check c = check_obb(p);
        obb = {p, c.message, c.ok ? GOOD : BAD};
        if (!c.ok) { focus = OBB; return; }
        focus = ready() ? GO : APK;
    }
    void set_song(const std::string& p) {
        error.clear();
        std::error_code ec;
        bool known = false;
        for (const char* e : SONG_EXT) known |= ext_of(p) == e;
        if (!known || !fs::is_regular_file(fs::u8path(p), ec)) {
            song = {p, "Not a song file. Use .mp3, .m4a, .wav, .wma or .flac.", BAD};
            return;
        }
        song = {p, "Added. Switch it on in Options, Title Music.", GOOD};
        focus = ready() ? GO : apk.tone == GOOD ? OBB : APK;
    }
    void take(int it, const std::string& p) {
        if (it == APK) set_apk(p);
        else if (it == OBB) set_obb(p);
        else set_song(p);
        fit();
    }
    void drop(const std::string& p) {
        std::string e = ext_of(p);
        take(e == "apk" ? APK : e == "obb" ? OBB : SONG, p);
    }
    void pick(int it) {
        static const SDL_DialogFileFilter fa[] = {{"Android app (*.apk)", "apk"}}, fo[] = {{"Game data (*.obb)", "obb"}},
                                          fm[] = {{"Songs (*.mp3, *.m4a, *.wav, *.wma, *.flac)", "mp3;m4a;wav;wma;flac"}};
        picking = it;
        g_pick_state = 0;
        if (!g_script.empty()) {  // tests answer for the player
            if (script_picks.empty()) { g_pick_state = 2; return; }
            g_pick = script_picks.front();
            script_picks.pop_front();
            g_pick_state = 1;
            return;
        }
        SDL_ShowOpenFileDialog(on_pick, nullptr, win, it == APK ? fa : it == OBB ? fo : fm, 1, nullptr, false);
    }

    // ---- actions
    bool copy_song() {
        if (song.tone != GOOD) return true;
        std::error_code ec;
        fs::path from = fs::u8path(song.path), to = fs::u8path(exe_dir) / ("alt_title_theme." + ext_of(song.path));
        if (fs::equivalent(from, to, ec)) return true;
        ec.clear();
        fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
        return !ec;
    }
    void activate(int it) {
        if (it == QUIT) { quit = true; return; }
        if (it == APK || it == OBB || it == SONG) { pick(it); return; }
        if (it != GO || !ready()) return;
        error.clear();
        if (!copy_song()) { error = "The song could not be copied. Is this folder writable?"; return; }
        installing = true;
        finished = false;
        progress = 0;
        worker = std::thread([this] {
            Found f{apk.path, obb.path};
            ok = install(f, game_dir, [this](float p) { progress = p; }, install_error);
            finished = true;
        });
    }
    void move(int dx, int dy) {
        auto v = items();
        bool bottom = focus == QUIT || focus == GO;
        if (dx) {
            if (bottom && ready()) focus = dx > 0 ? GO : QUIT;
            return;
        }
        if (bottom) { if (dy < 0) focus = SONG; return; }
        int i = (int)(std::find(v.begin(), v.end(), focus) - v.begin());
        if (dy > 0) focus = focus == SONG ? (ready() ? GO : QUIT) : v[i + 1];
        else if (i > 0) focus = v[i - 1];
    }

    // ---- drawing (GDI+ into a bitmap that SDL shows)
    void fit() {
        int w = (int)(W * scale), h = (int)(height() * scale);
        if (w == pw && h == ph) return;
        pw = w;
        ph = h;
        SDL_SetWindowSize(win, w, h);
        if (dib) DeleteObject(dib);
        if (tex) SDL_DestroyTexture(tex);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        SelectObject(dc, dib);
        tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
    }
    static void round_path(GraphicsPath& p, RectF r, float d) {
        p.AddArc(r.X, r.Y, d, d, 180, 90);
        p.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90);
        p.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90);
        p.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90);
        p.CloseFigure();
    }
    static void box(Graphics& g, RectF r, Color fill, Color line, float width) {
        GraphicsPath p;
        round_path(p, r, 14);
        SolidBrush b(fill);
        Pen pen(line, width);
        g.FillPath(&b, &p);
        g.DrawPath(&pen, &p);
    }
    // Windows XP has neither this font nor any with the tick and cross
    static bool new_fonts() { static const bool y = !getenv("HEMAN_OLD_FONTS") && FontFamily(L"Segoe UI").IsAvailable(); return y; }
    static void text(Graphics& g, const std::string& s, RectF r, float size, bool bold, Color c, StringAlignment a = StringAlignmentNear, bool wrap = false) {
        Font f(new_fonts() ? L"Segoe UI" : L"Tahoma", size, bold ? FontStyleBold : FontStyleRegular, UnitPixel);
        StringFormat sf(wrap ? 0 : StringFormatFlagsNoWrap);
        sf.SetTrimming(StringTrimmingEllipsisCharacter);
        sf.SetAlignment(a);
        sf.SetLineAlignment(StringAlignmentCenter);
        SolidBrush b(c);
        g.DrawString(wide(s).c_str(), -1, &f, r, &sf, &b);
    }
    void button(Graphics& g, RectF r, const char* label, bool lit, bool strong, bool enabled = true) {
        Color fill = !enabled ? Color(255, 38, 48, 74) : strong ? Color(255, 34, 160, 150) : Color(255, 52, 72, 112);
        box(g, r, fill, lit ? Color(255, 150, 240, 255) : Color(0, 0, 0, 0), 2.5f);
        text(g, label, r, 15, true, enabled ? Color(255, 255, 255, 255) : Color(255, 110, 122, 150), StringAlignmentCenter);
    }
    // What was chosen: the verdict over the file name; before that, what to choose.
    static void status(Graphics& g, const char* hint, const Row& row, float x, float y, float w) {
        if (row.path.empty()) {
            text(g, hint, RectF(x, y, w, 22), 14, false, Color(255, 168, 182, 212));
            return;
        }
        bool good = row.tone == GOOD;
        text(g, (!new_fonts() ? "" : good ? "\xE2\x9C\x93  " : "\xE2\x9C\x97  ") + row.note, RectF(x, y, w, 22), 14, !good, good ? Color(255, 120, 230, 150) : Color(255, 255, 128, 118));
        text(g, file_name(row.path), RectF(x, y + 21, w, 20), 12, false, Color(255, 138, 152, 184));
    }
    // green while there is something to choose, grey once it is chosen
    void choose_button(Graphics& g, const Row& row, float y) {
        if (!installing) button(g, RectF(W - PAD - 116, y, 100, 36), row.tone == GOOD ? "Change..." : "Choose...", false, row.tone != GOOD);
    }
    // a title, its status and its button, centred in r
    void section(Graphics& g, const char* title, const char* hint, const Row& row, RectF r) {
        float y = r.Y + (r.Height - (row.path.empty() ? 50 : 68)) / 2;
        text(g, title, RectF(PAD + 18, y, 300, 26), 18, true, Color(255, 255, 255, 255));
        status(g, hint, row, PAD + 18, y + 26, W - 2 * PAD - 18 - 122);
        choose_button(g, row, r.Y + (r.Height - 36) / 2);
    }
    void draw_files(Graphics& g) {
        RectF b(PAD, TOP, W - 2 * PAD, FILES_H);
        box(g, b, Color(255, 34, 46, 78), Color(255, 56, 74, 114), 1);
        for (int it : {APK, OBB}) {
            const Row& row = it == APK ? apk : obb;
            RectF r = rect(it);
            if (!installing && focus == it) box(g, r, Color(255, 44, 62, 102), Color(255, 120, 225, 245), 2.5f);
            section(g, it == APK ? "Game APK" : "Game data", it == APK ? "Your Android copy of version 1.0.3 (.apk)" : "The main.103 file that goes with it (.obb)", row, r);
        }
    }
    void draw_song(Graphics& g) {
        RectF r = rect(SONG);
        bool lit = !installing && focus == SONG;
        box(g, r, lit ? Color(255, 44, 62, 102) : Color(255, 34, 46, 78), lit ? Color(255, 120, 225, 245) : Color(255, 56, 74, 114), lit ? 2.5f : 1);
        section(g, "Title music (optional)", "Your own song for the title screen (.mp3)", song, r);
    }
    void draw() {
        {
            Graphics g(dc);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
            g.ScaleTransform(scale, scale);
            float h = height();
            LinearGradientBrush bg(PointF(0, -1), PointF(0, h + 1), Color(255, 40, 32, 78), Color(255, 18, 26, 48));
            g.FillRectangle(&bg, -1.f, -1.f, W + 2, h + 2);
            HICON ico = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, (int)(64 * scale), (int)(64 * scale), 0);
            float x = PAD;
            if (ico) {
                int n = (int)(64 * scale);
                Bitmap pic(n, n, PixelFormat32bppRGB);
                {
                    Graphics pg(&pic);
                    HDC hdc = pg.GetHDC();
                    DrawIconEx(hdc, 0, 0, ico, n, n, 0, nullptr, DI_NORMAL);
                    pg.ReleaseHDC(hdc);
                }
                DestroyIcon(ico);
                TextureBrush tb(&pic);  // with our own rounded corners
                tb.TranslateTransform(PAD, 22);
                tb.ScaleTransform(64.f / n, 64.f / n);
                GraphicsPath rp;
                round_path(rp, RectF(PAD + 1.5f, 23.5f, 61, 61), 22);
                g.FillPath(&tb, &rp);
                x += 78;
            }
            text(g, "He-Man", RectF(x, 22, W - x - PAD, 36), 28, true, Color(255, 255, 214, 92));
            text(g, "The Most Powerful Game in the Universe - Consolized", RectF(x, 57, W - x - PAD, 24), 15, false, Color(255, 205, 214, 236));
            draw_files(g);
            draw_song(g);
            if (installing) {
                RectF bar(PAD, h - 50, W - 2 * PAD, 18);
                text(g, "Installing...", RectF(PAD, h - 76, W - 2 * PAD, 22), 14, false, Color(255, 205, 214, 236));
                box(g, bar, Color(255, 38, 48, 74), Color(0, 0, 0, 0), 1);
                float w = std::max(14.f, bar.Width * progress.load());
                box(g, RectF(bar.X, bar.Y, w, bar.Height), Color(255, 34, 180, 165), Color(0, 0, 0, 0), 1);
            } else {
                button(g, rect(QUIT), "Quit", focus == QUIT, false);
                button(g, rect(GO), "Install and play", focus == GO, true, ready());
                if (!error.empty()) text(g, error, RectF(PAD + 108, h - 60, W - 2 * PAD - 108 - 178, 38), 12, false, Color(255, 255, 128, 118), StringAlignmentCenter, true);
            }
            g.Flush(FlushIntentionSync);
        }
        GdiFlush();
        SDL_UpdateTexture(tex, nullptr, bits, pw * 4);
        SDL_RenderClear(ren);
        SDL_RenderTexture(ren, tex, nullptr, nullptr);
        SDL_RenderPresent(ren);
    }

    // ---- input
    void key(int dx, int dy, bool enter, bool back) {
        if (installing || picking != NONE) return;
        if (enter) activate(focus);
        else if (back) quit = true;
        else move(dx, dy);
    }
    void event(const SDL_Event& ev) {
        static Uint64 stick_at = 0;
        switch (ev.type) {
        case SDL_EVENT_QUIT: case SDL_EVENT_WINDOW_CLOSE_REQUESTED: if (!installing) quit = true; break;
        case SDL_EVENT_KEY_DOWN:
            switch (ev.key.key) {
            case SDLK_UP: key(0, -1, false, false); break;
            case SDLK_DOWN: key(0, 1, false, false); break;
            case SDLK_LEFT: key(-1, 0, false, false); break;
            case SDLK_RIGHT: key(1, 0, false, false); break;
            case SDLK_TAB:
                if (!installing && picking == NONE) {
                    auto v = items();
                    int n = (int)v.size(), i = (int)(std::find(v.begin(), v.end(), focus) - v.begin());
                    focus = v[(i + ((ev.key.mod & SDL_KMOD_SHIFT) ? n - 1 : 1)) % n];
                }
                break;
            case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: if (!ev.key.repeat) key(0, 0, true, false); break;
            case SDLK_ESCAPE: if (!ev.key.repeat) key(0, 0, false, true); break;
            default: break;
            }
            break;
        case SDL_EVENT_GAMEPAD_ADDED: if (SDL_Gamepad* p = SDL_OpenGamepad(ev.gdevice.which)) pads.push_back(p); break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            switch (ev.gbutton.button) {
            case SDL_GAMEPAD_BUTTON_DPAD_UP: key(0, -1, false, false); break;
            case SDL_GAMEPAD_BUTTON_DPAD_DOWN: key(0, 1, false, false); break;
            case SDL_GAMEPAD_BUTTON_DPAD_LEFT: key(-1, 0, false, false); break;
            case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: key(1, 0, false, false); break;
            case SDL_GAMEPAD_BUTTON_SOUTH: key(0, 0, true, false); break;
            case SDL_GAMEPAD_BUTTON_EAST: key(0, 0, false, true); break;
            default: break;
            }
            break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
            bool x = ev.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX, y = ev.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY;
            int v = ev.gaxis.value;
            if ((x || y) && std::abs(v) > 20000 && SDL_GetTicks() > stick_at) {
                stick_at = SDL_GetTicks() + KEY_REPEAT_MS;
                key(x ? (v > 0 ? 1 : -1) : 0, y ? (v > 0 ? 1 : -1) : 0, false, false);
            }
            break;
        }
        case SDL_EVENT_MOUSE_MOTION: {
            int it = hit(ev.motion.x, ev.motion.y);
            if (!installing && picking == NONE && it != NONE && it != hover) focus = it;
            hover = it;
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (ev.button.button == SDL_BUTTON_LEFT && !installing && picking == NONE) {
                int it = hit(ev.button.x, ev.button.y);
                if (it != NONE) { focus = it; activate(it); }
            }
            break;
        case SDL_EVENT_DROP_FILE: if (!installing && picking == NONE && ev.drop.data) drop(ev.drop.data); break;
        default: break;
        }
    }
    // tests (--setup-script "pick=FILE;enter;shot=FILE.bmp;down"): one step per frame, through the real events
    void script_step() {
        if (script.empty() || installing) {
            if (installing && !script.empty() && script.front().rfind("mid=", 0) == 0 && progress > 0.4f) {
                shot(script.front().substr(4));
                script.pop_front();
            }
            return;
        }
        std::string s = script.front();
        script.pop_front();
        auto press = [](SDL_Keycode k) { SDL_Event e{}; e.type = SDL_EVENT_KEY_DOWN; e.key.key = k; SDL_PushEvent(&e); };
        auto pad = [](int b) { SDL_Event e{}; e.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN; e.gbutton.button = (Uint8)b; SDL_PushEvent(&e); };
        if (s.rfind("pick=", 0) == 0) script_picks.push_back(s.substr(5));
        else if (s.rfind("shot=", 0) == 0) shot(s.substr(5));
        else if (s.rfind("scale=", 0) == 0) { scale = (float)atof(s.c_str() + 6); fit(); }
        else if (s == "enter") press(SDLK_RETURN);
        else if (s == "up") press(SDLK_UP);
        else if (s == "down") press(SDLK_DOWN);
        else if (s == "left") press(SDLK_LEFT);
        else if (s == "right") press(SDLK_RIGHT);
        else if (s == "a") pad(SDL_GAMEPAD_BUTTON_SOUTH);
        else if (s == "b") pad(SDL_GAMEPAD_BUTTON_EAST);
        else if (s == "pdown") pad(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
        else if (s == "pup") pad(SDL_GAMEPAD_BUTTON_DPAD_UP);
        log_info("setup script: %s (focus %d, ready %d)", s.c_str(), focus, ready());
    }
    void shot(const std::string& p) {
        SDL_Surface* s = SDL_CreateSurfaceFrom(pw, ph, SDL_PIXELFORMAT_XRGB8888, bits, pw * 4);
        if (s) { SDL_SaveBMP(s, p.c_str()); SDL_DestroySurface(s); }
    }

    bool run() {
        GdiplusStartupInput in;
        ULONG_PTR token = 0;
        if (GdiplusStartup(&token, &in, nullptr) != Ok) return false;
        scale = std::max(1.f, SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay()));
        dc = CreateCompatibleDC(nullptr);
        SDL_WindowFlags fl = SDL_WINDOW_HIGH_PIXEL_DENSITY | (g_headless ? SDL_WINDOW_HIDDEN : 0);
        if (SDL_CreateWindowAndRenderer("He-Man setup", (int)(W * scale), (int)(height() * scale), fl, &win, &ren)) {
            SDL_SetRenderVSync(ren, 1);
            fit();
            std::stringstream ss(g_script);
            for (std::string s; std::getline(ss, s, ';');) script.push_back(s);
            for (;;) {
                SDL_Event ev;
                while (SDL_PollEvent(&ev)) event(ev);
                if (picking != NONE && g_pick_state) {
                    int it = std::exchange(picking, (int)NONE);
                    if (g_pick_state == 1) take(it, g_pick);
                }
                if (installing && finished) {
                    worker.join();
                    installing = false;
                    if (ok) break;
                    log_info("setup: %s", install_error.c_str());
                    error = install_error;
                }
                if (quit) break;
                draw();
                if (!g_script.empty()) {
                    script_step();
                    if (script.empty() && !installing && !SDL_HasEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST)) break;
                }
                SDL_Delay(8);
            }
        }
        for (auto* p : pads) {  // the game opens the controller itself
            SDL_Event e{};
            e.type = SDL_EVENT_GAMEPAD_ADDED;
            e.gdevice.which = SDL_GetGamepadID(p);
            SDL_PushEvent(&e);
        }
        if (tex) SDL_DestroyTexture(tex);
        if (ren) SDL_DestroyRenderer(ren);
        if (win) SDL_DestroyWindow(win);
        SDL_FlushEvents(SDL_EVENT_WINDOW_FIRST, SDL_EVENT_WINDOW_LAST);
        SDL_FlushEvent(SDL_EVENT_QUIT);
        if (dc) DeleteDC(dc);
        if (dib) DeleteObject(dib);
        GdiplusShutdown(token);
        return ok;
    }
};
}  // namespace

bool first_start(const std::string& game_dir) {
    auto w = std::make_unique<Window>();
    w->game_dir = game_dir;
    const char* b = SDL_GetBasePath();
    w->exe_dir = b ? b : "./";
    return w->run();
}
#elif !defined(HEMAN_IOS)  // iOS: ios/setup_ios.mm
bool first_start(const std::string&) { return false; }
#endif
}  // namespace setup
