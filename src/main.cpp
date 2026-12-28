// Platform layer: SDL3 window/GL/audio/input, settings, logging, startup sequence.
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#ifdef __ANDROID__
#include <jni.h>
#endif
#include <condition_variable>
#include "shared.h"
#include "activity.h"
#include "settings.h"
#include "gamepad.h"
#include "controls.h"
#include "title_music.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include "setup.h"
#include "version.h"
#include <cstdarg>
#include <atomic>
#include <fstream>
#include <chrono>
#include <thread>
#ifdef __APPLE__
#include <csignal>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
bool g_verbose = false;
// --headless: hidden window, no audio device, no gamepad/keyboard, 60 fps cap (for automated tests)
bool g_headless = false;
#ifdef _WIN32
// Laptops with two graphics chips: ask the NVIDIA / AMD driver for the fast one
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif
// --promo: like --headless (muted, no controller, 60 fps cap) but a real window is shown off-screen, unfocused, and the
// user's mouse/keyboard are ignored; --shot frames then capture the real window including its title bar.
bool g_promo = false;
namespace jni { void init_all(); void set_density(float); }

static FILE* g_log = nullptr;
static std::mutex g_log_mtx;
void log_info(const char* fmt, ...) {
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> lk(g_log_mtx);
#ifdef HEMAN_MOBILE
    SDL_Log("%s", buf);
#else
    fprintf(stdout, "%s\n", buf);
    fflush(stdout);
#endif
    if (g_log) { fprintf(g_log, "%s\n", buf); fflush(g_log); }
}
void fatal(const char* fmt, ...) {
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    log_info("FATAL: %s", buf);
    if (!g_headless) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "He-Man", buf, nullptr);
    std::_Exit(1);
}

// ---------------------------------------------------------------- settings
namespace settings {
static Settings g_s;
Settings& get() { return g_s; }
void load(const std::string& path) {
    std::ifstream f(fs::u8path(path));
    std::string line;
    while (std::getline(f, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos || line[0] == '#') continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        auto b = [&] { return v == "1" || v == "true" || v == "yes"; };
        if (k == "fullscreen") g_s.fullscreen = b();
        else if (k == "window_width") g_s.window_w = std::stoi(v);
        else if (k == "window_height") g_s.window_h = std::stoi(v);
        else if (k == "render_scale") g_s.render_scale = std::stof(v);
        else if (k == "smooth_textures") g_s.smooth_textures = b();
        else if (k == "smooth_upscale") g_s.smooth_upscale = b();
        else if (k == "vsync") g_s.vsync = b();
        else if (k == "volume") g_s.volume = std::stof(v);
        else if (k == "title_music") g_s.title_music_custom = v == "cartoon";
        else if (k == "verbose") g_s.verbose = b();
        else if (k == "show_touch_controls") g_s.show_touch_controls = b();
        else if (k == "controller_type") {
            g_s.controller_type = v == "xbox" ? 1 : v == "playstation" ? 2 : v == "switch" ? 3 : 0;
        }
        else if (k.rfind("bind_", 0) == 0) {
            for (int a = 0; a < bindings::ACTION_COUNT; a++)
                if (k.substr(5) == bindings::action_key(a)) {
                    int btn = bindings::parse_button(v);
                    if (btn >= 0) g_s.bind[a] = btn;
                    else log_info("settings: unknown button \"%s\" for %s", v.c_str(), k.c_str());
                }
        }
    }
}
void save(const std::string& path) {
    std::ofstream f(fs::u8path(path));
    f << "# He-Man: The Most Powerful Game in the Universe - Consolized settings\n";
    f << "fullscreen=" << g_s.fullscreen << "\n";
    f << "window_width=" << g_s.window_w << "\nwindow_height=" << g_s.window_h << "\n";
    f << "render_scale=" << g_s.render_scale << "\n";
    f << "smooth_textures=" << g_s.smooth_textures << "\n";
    f << "smooth_upscale=" << g_s.smooth_upscale << "\n";
    f << "vsync=" << g_s.vsync << "\n";
    f << "volume=" << g_s.volume << "\n";
    f << "# title_music: original, or cartoon (your own alt_title_theme.mp3 next to heman-consolized.exe)\n";
    f << "title_music=" << (g_s.title_music_custom ? "cartoon" : "original") << "\n";
    f << "show_touch_controls=" << g_s.show_touch_controls << "\n";
    f << "verbose=" << g_s.verbose << "\n";
    static const char* types[] = {"auto", "xbox", "playstation", "switch"};
    f << "# button pictures: auto (follow the controller), xbox, playstation or switch\n";
    f << "controller_type=" << types[g_s.controller_type] << "\n";
    f << "# controller buttons for each action: A B X Y LB RB LT RT START SELECT, named by position\n"
         "# after an Xbox controller, whatever the controller (A = bottom, B = right, X = left, Y = top)\n";
    for (int a = 0; a < bindings::ACTION_COUNT; a++)
        f << "bind_" << bindings::action_key(a) << "=" << bindings::button_name(g_s.bind[a]) << "\n";
}
}  // namespace settings
namespace bindings {
int button_for(Action a) { return settings::get().bind[a]; }
}  // namespace bindings

// ---------------------------------------------------------------- platform services
static SDL_Window* g_window = nullptr;
static SDL_GLContext g_gl = nullptr;
static int g_render_w = 1280, g_render_h = 720;
static SDL_AudioStream* g_audio = nullptr;
static std::atomic<bool> g_quit{false};

namespace platform {
void* gl_proc(const char* name) { return (void*)SDL_GL_GetProcAddress(name); }
void get_render_size(int* w, int* h) { *w = g_render_w; *h = g_render_h; }
#ifdef HEMAN_MOBILE
// The system takes the screen away while the app is in the background. The game's drawing thread lets go of it at a
// safe point (after a frame, or while waiting for events) and waits there until the app is back.
static std::mutex g_hold_mtx;
static std::condition_variable g_hold_cv;
static bool g_hold = false, g_held = false, g_owned = false;
static thread_local bool t_gl_owner = false;
void gl_make_current(bool cur) {
    SDL_GL_MakeCurrent(g_window, cur ? g_gl : nullptr);
    std::lock_guard<std::mutex> lk(g_hold_mtx);
    g_owned = t_gl_owner = cur;
}
void gl_hold_point() {
    if (!t_gl_owner) return;
    std::unique_lock<std::mutex> lk(g_hold_mtx);
    if (!g_hold) return;
#ifdef HEMAN_IOS
    // iOS stops an app that still has drawing under way when it goes to the background
    if (auto finish = (void (*)())gl_proc("glFinish")) finish();
#endif
    SDL_GL_MakeCurrent(g_window, nullptr);
    g_held = true;
    g_hold_cv.notify_all();
    g_hold_cv.wait(lk, [] { return !g_hold; });
    g_held = false;
    if (!SDL_GL_MakeCurrent(g_window, g_gl)) log_info("screen not restored: %s", SDL_GetError());
}
static void gl_hold(bool on) {
    std::unique_lock<std::mutex> lk(g_hold_mtx);
    g_hold = on;
    g_hold_cv.notify_all();
    if (on && g_owned && !g_hold_cv.wait_for(lk, std::chrono::seconds(2), [] { return g_held; })) log_info("the drawing thread did not pause in time");
}
static std::atomic<u32> g_frames{0};
u32 frames_shown() { return g_frames; }
void gl_swap() { present::swap(); g_frames++; gl_hold_point(); }
#else
u32 frames_shown() { return 0; }
void gl_hold_point() {}
void gl_make_current(bool cur) { SDL_GL_MakeCurrent(g_window, cur ? g_gl : nullptr); }
void gl_swap() { present::swap(); }
#endif
s64 now_ns() { return (s64)SDL_GetTicksNS(); }
float master_volume() { return settings::get().volume; }
bool promo() { return g_promo; }
void save_settings() { settings::save((fs::u8path(g_save_dir) / "settings.ini").u8string()); }
void capture_window(const std::string& path) {
#ifdef _WIN32
    HWND hwnd = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(g_window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    if (!hwnd) return;
    RECT r{};
    using DwmGet = HRESULT(WINAPI*)(HWND, DWORD, PVOID, DWORD);
    static DwmGet dwm = (DwmGet)(void*)GetProcAddress(LoadLibraryA("dwmapi.dll"), "DwmGetWindowAttribute");
    if (!dwm || dwm(hwnd, 9 /*DWMWA_EXTENDED_FRAME_BOUNDS*/, &r, sizeof r) != S_OK) GetWindowRect(hwnd, &r);
    int w = r.right - r.left, h = r.bottom - r.top;
    HDC screen = GetDC(nullptr), mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = h;  // bottom-up, matches BMP file order
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 24; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, bmp);
    // PrintWindow renders the window itself (title bar included) even if it is partly off-screen or covered;
    // its origin is the window rect, so offset to the DWM frame bounds.
    RECT wr{};
    GetWindowRect(hwnd, &wr);
    bool ok = false;
    if (HDC tmp = CreateCompatibleDC(screen)) {
        HBITMAP full = CreateCompatibleBitmap(screen, wr.right - wr.left, wr.bottom - wr.top);
        HGDIOBJ o2 = SelectObject(tmp, full);
        ok = PrintWindow(hwnd, tmp, 2 /*PW_RENDERFULLCONTENT*/);
        if (ok) BitBlt(mem, 0, 0, w, h, tmp, r.left - wr.left, r.top - wr.top, SRCCOPY);
        SelectObject(tmp, o2); DeleteObject(full); DeleteDC(tmp);
    }
    if (!ok) BitBlt(mem, 0, 0, w, h, screen, r.left, r.top, SRCCOPY | CAPTUREBLT);
    GdiFlush();
    log_info("capture: frame bounds %ld,%ld-%ld,%ld window %ld,%ld-%ld,%ld printwindow=%d", r.left, r.top, r.right, r.bottom, wr.left, wr.top, wr.right, wr.bottom, ok);
    int stride = (w * 3 + 3) & ~3;
    BITMAPFILEHEADER fh{};
    fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof bi.bmiHeader; fh.bfSize = fh.bfOffBits + stride * h;
    if (FILE* f = fopen(path.c_str(), "wb")) {
        fwrite(&fh, sizeof fh, 1, f); fwrite(&bi.bmiHeader, sizeof bi.bmiHeader, 1, f); fwrite(bits, stride, h, f);
        fclose(f);
        log_info("window capture %s (%dx%d)", path.c_str(), w, h);
    }
    SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem); ReleaseDC(nullptr, screen);
#else
    (void)path;
#endif
}
void after_frame() {
    if (!g_headless) return;
    static s64 next = 0;
    s64 now = (s64)SDL_GetTicksNS();
    if (!next || now - next > 100000000) next = now;
    static const s64 step = 1000000000ll / std::max(1, getenv("HEMAN_TEST_FPS") ? atoi(getenv("HEMAN_TEST_FPS")) : 60);
    next += step;
    if (next > now) SDL_DelayNS((Uint64)(next - now));
}

static s64 g_null_bytes_per_sec = 0, g_null_queued = 0, g_null_t = 0;
static std::mutex g_null_mtx;
static void null_drain() {
    s64 now = (s64)SDL_GetTicksNS();
    if (g_null_t) g_null_queued = std::max<s64>(0, g_null_queued - (now - g_null_t) * g_null_bytes_per_sec / 1000000000);
    g_null_t = now;
}
static FILE* g_wav = nullptr;  // headless tests: HEMAN_WAV=<file> records the mixed output (raw PCM)
static std::mutex g_audio_mtx;
static SDL_AudioSpec g_audio_spec{};
static bool g_audio_paused = false;
static bool open_stream() {
    g_audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &g_audio_spec, nullptr, nullptr);
    if (!g_audio) { log_info("audio open failed: %s", SDL_GetError()); return false; }
    SDL_SetAudioStreamGain(g_audio, settings::get().volume);
    if (!g_audio_paused) SDL_ResumeAudioStreamDevice(g_audio);
    return true;
}
bool audio_open(int rate, int channels, int bits) {
    if (g_headless) {
        g_null_bytes_per_sec = (s64)rate * channels * (bits / 8);
        if (const char* w = getenv("HEMAN_WAV"); w && !g_wav) { g_wav = fopen(w, "wb"); log_info("audio dump: %d Hz, %d ch, %d bit", rate, channels, bits); }
        return true;
    }
    std::lock_guard<std::mutex> lk(g_audio_mtx);
    if (g_audio) return true;
    g_audio_spec = {bits == 8 ? SDL_AUDIO_U8 : SDL_AUDIO_S16LE, channels, rate};
    return open_stream();
}
int audio_queued_bytes() {
    if (g_headless) { std::lock_guard<std::mutex> lk(g_null_mtx); null_drain(); return (int)g_null_queued; }
    std::lock_guard<std::mutex> lk(g_audio_mtx);
    return g_audio ? SDL_GetAudioStreamQueued(g_audio) : 0;
}
void audio_put(const void* data, int len) {
    if (g_headless) { std::lock_guard<std::mutex> lk(g_null_mtx); null_drain(); g_null_queued += len; if (g_wav) fwrite(data, 1, len, g_wav); return; }
    std::lock_guard<std::mutex> lk(g_audio_mtx);
    if (g_audio) SDL_PutAudioStreamData(g_audio, data, len);
}
void audio_pause(bool p) {
    std::lock_guard<std::mutex> lk(g_audio_mtx);
    g_audio_paused = p;
    if (!g_audio) return;
    if (p) SDL_PauseAudioStreamDevice(g_audio); else SDL_ResumeAudioStreamDevice(g_audio);
}
// Android can drop a game's sound output while it is in the background, and then refuse to start it again without
// saying so: the game stays silent. A new output always works.
void audio_reopen(const char* why) {
    std::lock_guard<std::mutex> lk(g_audio_mtx);
    if (g_headless || !g_audio_spec.freq) return;
    if (g_audio) SDL_DestroyAudioStream(g_audio);  // closes its device too
    g_audio = nullptr;
    log_info("sound output reopened (%s): %s", why, open_stream() ? "ok" : "failed");
}
// Called all the time from the main loop: sound that waits for two seconds without being played means a dead output.
void audio_watch() {
    static s64 since = 0;
    static int last = -1;
    s64 now = now_ns();
    int q;
    {
        std::lock_guard<std::mutex> lk(g_audio_mtx);
        if (g_headless || !g_audio_spec.freq || g_audio_paused) { since = now; return; }
        q = g_audio ? SDL_GetAudioStreamQueued(g_audio) : -2;
    }
    if (!since || q == 0 || (q != last && q != -2)) { last = q; since = now; return; }
    if (now - since < 2000000000ll) return;
    since = now;
    audio_reopen("it had stopped");
}
}  // namespace platform

// ---------------------------------------------------------------- input -> android events
static int g_mouse_down = 0;
static void push_touch(int action, float wx, float wy) {
    float x, y;
    present::window_to_render(wx, wy, &x, &y);
    InputEvent e{};
    e.type = 2;
    e.action = action;
    e.pointer_count = 1;
    e.ids[0] = 0;
    e.xs[0] = x;
    e.ys[0] = y;
    e.time_ns = platform::now_ns();
    input::push(e);
}
void push_key(int keycode, bool down) {
    InputEvent e{};
    e.type = 1;
    e.action = down ? 0 : 1;
    e.keycode = keycode;
    e.time_ns = platform::now_ns();
    input::push(e);
}

static std::string exe_dir() {
#ifdef __ANDROID__
    return std::string(SDL_GetAndroidInternalStoragePath()) + "/";  // SetupActivity.java puts the files there
#elif defined(HEMAN_IOS)
    // the app itself is read-only: the game's files and the save go in its own storage
    static const std::string dir = [] { char* p = SDL_GetPrefPath("HeManPort", "HeMan"); std::string r = p ? p : "./"; SDL_free(p); return r; }();
    return dir;
#endif
    const char* b = SDL_GetBasePath();
    return b ? b : "./";
}

static std::string g_root_arg, g_import_arg;

static bool game_files_in(const fs::path& r) {
    std::error_code ec;
    return fs::exists(r / "lib" / "libnative-activity.so", ec) && fs::exists(r / "data" / "sounds", ec);
}

// Where the game's files are installed: --root, else the "game" folder beside the program.
static fs::path install_dir() {
    return g_root_arg.empty() ? fs::u8path(exe_dir()) / "game" : fs::u8path(g_root_arg);
}

static bool find_dirs(int argc, char** argv, std::string& lib) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc) g_root_arg = argv[++i];
        if (!strcmp(argv[i], "--import") && i + 1 < argc) g_import_arg = argv[++i];
        if (!strcmp(argv[i], "--setup-script") && i + 1 < argc) setup::g_script = argv[++i];
        if (!strcmp(argv[i], "--verbose")) g_verbose = true;
        if (!strcmp(argv[i], "--tap") && i + 1 < argc) {
            int f; float x, y;
            if (sscanf(argv[++i], "%d:%f:%f", &f, &x, &y) == 3) gamepad::g_taps.push_back({f, x, y});
        }
        if (!strcmp(argv[i], "--touch") && i + 1 < argc) {  // frame:finger:action:x:y
            gamepad::Touch t;
            if (sscanf(argv[++i], "%d:%d:%d:%f:%f", &t.frame, &t.id, &t.action, &t.x, &t.y) == 5) gamepad::g_touches.push_back(t);
        }
        if (!strcmp(argv[i], "--key") && i + 1 < argc) {
            int f, sc, h;
            if (sscanf(argv[++i], "%d:%d:%d", &f, &sc, &h) == 3) gamepad::g_script_keys.push_back({f, sc, h});
        }
        if (!strcmp(argv[i], "--autoplay") && i + 1 < argc) gamepad::g_autoplay_from = atoi(argv[++i]);
        if (!strcmp(argv[i], "--unlock-all") && i + 1 < argc) gamepad::g_unlock_at = atoi(argv[++i]);
        if (!strcmp(argv[i], "--pad") && i + 1 < argc) {  // dev: --pad FRAME:xbox|ps4|ps5|switch plugs in a pretend controller
            const char* a = argv[++i]; const char* c = strchr(a, ':');
            if (c) gamepad::g_fake_pads.push_back({atoi(a), c + 1});
        }
        if (!strcmp(argv[i], "--die") && i + 1 < argc) gamepad::g_die_at = atoi(argv[++i]);
        if (!strcmp(argv[i], "--win") && i + 1 < argc) gamepad::g_win_at = atoi(argv[++i]);
        if (!strcmp(argv[i], "--cheat") && i + 1 < argc) {  // --cheat FRAME:Name (UnlockAllItems, WinLevel, LastWaypoint, GodMode ...)
            const char* a = argv[++i];
            const char* c = strchr(a, ':');
            if (c) gamepad::g_cheats.push_back({atoi(a), c + 1});
        }
        if (!strcmp(argv[i], "--shotevery") && i + 1 < argc) { extern int g_shot_every; g_shot_every = atoi(argv[++i]); }
        if (!strcmp(argv[i], "--shot") && i + 1 < argc) { extern std::vector<int> g_shot_frames; g_shot_frames.push_back(atoi(argv[++i])); }
    }
    fs::path r = install_dir();
    if (g_root_arg.empty() && !game_files_in(r)) {
        fs::path here = fs::u8path(exe_dir());
        if (game_files_in(here)) r = here;  // files unpacked straight beside the program
#ifndef HEMAN_RELEASE
        // development: launched from the build folder, use the sibling game folder
        else if (game_files_in(here / ".." / "gameroot")) r = here / ".." / "gameroot";
#endif
    }
    g_data_dir = (r / "data").u8string();
    g_assets_dir = (r / "assets").u8string();
    lib = (r / "lib" / "libnative-activity.so").u8string();
    return game_files_in(r);
}

// No game files yet: --import <folder> copies them with no window; otherwise ask the player.
static bool first_start_setup() {
    std::string dir = install_dir().u8string();
    if (!g_import_arg.empty()) {
        setup::Found f;
        std::string why, err;
        if (!setup::find_copy(g_import_arg, f, why)) { log_info("import: %s", why.c_str()); return false; }
        if (!setup::install(f, dir, nullptr, err)) { log_info("import: %s", err.c_str()); return false; }
        return true;
    }
    if (g_headless && setup::g_script.empty()) return false;
    return setup::first_start(dir);
}

#ifdef _WIN32
static LONG WINAPI crash_filter(EXCEPTION_POINTERS* ep) {
    auto* er = ep->ExceptionRecord;
    HMODULE mod = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)er->ExceptionAddress, &mod);
    char name[MAX_PATH] = "?";
    if (mod) GetModuleFileNameA(mod, name, MAX_PATH);
    log_info("HOST CRASH code=%08lx at %p (%s+0x%llx) fault addr=%p", er->ExceptionCode, er->ExceptionAddress, name,
             (unsigned long long)((u8*)er->ExceptionAddress - (u8*)mod),
             er->NumberParameters > 1 ? (void*)er->ExceptionInformation[1] : nullptr);
    u8* fa = er->NumberParameters > 1 ? (u8*)er->ExceptionInformation[1] : nullptr;
    if ((u64)(fa - mem::base) < 0x100000000ull) log_info("  -> guest address %08x", (u32)(fa - mem::base));
    cpu::dump_current_guest();
    extern void gl_dump_trace();
    gl_dump_trace();
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

#ifdef HEMAN_MOBILE
static std::atomic<bool> g_in_background{false};
// Called while the system is still waiting for us, before the app goes to the background and after it is back.
static bool SDLCALL app_event(void*, SDL_Event* e) {
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND && !g_in_background.exchange(true)) {
        log_info("to the background");
        platform::audio_pause(true);
        activity::on_focus(false);
        activity::on_pause();  // the game saves
        platform::gl_hold(true);
    } else if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND && g_in_background.exchange(false)) {
        log_info("back from the background");
        platform::gl_hold(false);
        activity::on_resume();
        activity::on_focus(true);
        platform::audio_reopen("back from the background");
        platform::audio_pause(false);
    }
    return true;
}
#ifdef __ANDROID__
static void leave_app() {
    JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return;
    jclass cls = env->GetObjectClass(act);
    env->CallVoidMethod(act, env->GetMethodID(cls, "finishAndRemoveTask", "()V"));
    SDL_Delay(400);
}
#endif
#endif
#ifdef __APPLE__
// A crash leaves its place in heman.log, which the player can send from the Files app.
static void on_crash(int sig, siginfo_t* si, void*) {
    static std::atomic<bool> once{false};
    if (!once.exchange(true)) {
        u8* fa = (u8*)si->si_addr;
        log_info("CRASH signal %d, address %p", sig, (void*)fa);
        if ((u64)(fa - mem::base) < 0x100000000ull) log_info("  -> guest address %08x", (u32)(fa - mem::base));
        cpu::dump_current_guest();
    }
    signal(sig, SIG_DFL);
    raise(sig);
}
#endif

int main(int argc, char** argv) {
    // --texpatch-test <in.png> <out.png>: repaint one picture and exit (development check)
    for (int i = 1; i + 2 < argc; i++)
        if (!strcmp(argv[i], "--texpatch-test")) return texpatch::patch_file(argv[i + 1], argv[i + 2]) ? 0 : 1;
#ifdef _WIN32
    SetUnhandledExceptionFilter(crash_filter);
#endif
#ifdef __APPLE__
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGFPE}) {
        struct sigaction sa{};
        sa.sa_sigaction = on_crash;
        sa.sa_flags = SA_SIGINFO;
        sigaction(sig, &sa, nullptr);
    }
#endif
    std::string lib;
    std::string save_override;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--headless")) g_headless = true;
        if (!strcmp(argv[i], "--promo")) g_headless = g_promo = true;
        if (!strcmp(argv[i], "--save") && i + 1 < argc) save_override = argv[++i];
    }
    bool fake_pads = false;  // dev --pad: only pretend controllers, never the player's own
    for (int i = 1; i < argc; i++) fake_pads |= g_headless && !strcmp(argv[i], "--pad");
    if (fake_pads) {
        for (const char* h : {SDL_HINT_JOYSTICK_HIDAPI, SDL_HINT_JOYSTICK_RAWINPUT, SDL_HINT_XINPUT_ENABLED,
                              SDL_HINT_JOYSTICK_DIRECTINPUT, SDL_HINT_JOYSTICK_WGI, SDL_HINT_JOYSTICK_GAMEINPUT}) SDL_SetHint(h, "0");
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    }
    if (!SDL_Init(g_headless ? SDL_INIT_VIDEO | (fake_pads ? SDL_INIT_GAMEPAD : 0) : (SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD))) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
#ifdef HEMAN_MOBILE
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");  // swipes near the edge are moves: leaving takes two
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");  // fingers are handled as fingers, all of them
    char* pref = nullptr;
    g_save_dir = exe_dir() + "save/";
    { std::error_code ec; fs::create_directories(g_save_dir, ec); }
#else
    char* pref = SDL_GetPrefPath("HeManPort", "HeMan");
    g_save_dir = pref ? pref : "./save/";
#endif
    if (!save_override.empty()) {
        std::error_code ec;
        fs::create_directories(fs::u8path(save_override), ec);
        g_save_dir = (fs::u8path(save_override) / "").u8string();
    }
    SDL_free(pref);
#ifdef HEMAN_IOS
    {   // in the app's folder in the Files app; the log of the start before is kept, for when that one crashed
        std::error_code ec;
        fs::path log = fs::u8path(setup::documents_dir()) / "heman.log";
        fs::rename(log, fs::u8path(setup::documents_dir()) / "heman-previous.log", ec);
        g_log = fopen(log.string().c_str(), "w");
    }
#else
    g_log = fopen((fs::u8path(g_save_dir) / "heman.log").string().c_str(), "w");
#endif
    std::string settings_path = (fs::u8path(g_save_dir) / "settings.ini").u8string();
    settings::load(settings_path);
    settings::save(settings_path);  // write defaults / normalise
    if (settings::get().verbose) g_verbose = true;

    bool self_test = false;
#ifdef HEMAN_IOS
    for (int i = 1; i < argc; i++) self_test |= !strcmp(argv[i], "--self-test");  // checks an iPhone without the game's files
#endif
    if (!find_dirs(argc, argv, lib) && !self_test) {
        if (!first_start_setup()) { SDL_Quit(); return 0; }
        if (!find_dirs(argc, argv, lib))
            fatal("The game's files are missing from %s. Delete that folder and start again to set up.", install_dir().u8string().c_str());
    }
    log_info("He-Man: The Most Powerful Game in the Universe - Consolized %s\ndata: %s\nsave: %s", HEMAN_VERSION, g_data_dir.c_str(), g_save_dir.c_str());

#ifdef HEMAN_IOS
    title_music::init(setup::documents_dir(), g_save_dir);
#else
    title_music::init(exe_dir(), g_save_dir);
#endif

    auto& S = settings::get();
#ifdef HEMAN_MOBILE
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    S.fullscreen = true;
#else
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
#endif
#ifdef HEMAN_IOS  // the window only shows the finished picture
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8); SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8); SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
#else
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
#endif
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_WindowFlags flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (g_headless) { flags |= SDL_WINDOW_HIDDEN; S.fullscreen = false; S.vsync = false; S.window_w = 1280; S.window_h = 720; }
    if (S.fullscreen) flags |= SDL_WINDOW_FULLSCREEN;
    g_window = SDL_CreateWindow("He-Man: The Most Powerful Game in the Universe - Consolized", S.window_w, S.window_h, flags);
    if (!g_window) fatal("SDL_CreateWindow: %s", SDL_GetError());
#ifdef _WIN32
    if (g_promo) {
        HWND hwnd = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(g_window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
        // a real window, never focused: only its top strip is on the screen, under the taskbar (Windows stops drawing one that is fully outside)
        if (hwnd) SetWindowPos(hwnd, HWND_BOTTOM, 60, GetSystemMetrics(SM_CYSCREEN) - 24, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
        SDL_ShowWindow(g_window);
    }
#endif
    g_gl = SDL_GL_CreateContext(g_window);
    if (!g_gl) fatal("SDL_GL_CreateContext: %s", SDL_GetError());
    SDL_GL_SetSwapInterval(S.vsync ? 1 : 0);
#ifdef HEMAN_MOBILE
    // the window is a little smaller until Android has hidden its bars, and upright until iOS has turned it; the game keeps the size it starts with
    if (const SDL_DisplayMode* dm = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay())) {
        int full = std::max(dm->w, dm->h) * std::min(dm->w, dm->h), w = 0, h = 0;
#ifdef HEMAN_IOS
        full = 0;  // SDL gives the screen in points there: only wait for it to lie on its side
#endif
        for (int i = 0; i < 150; i++) {
            SDL_PumpEvents();
            SDL_GetWindowSizeInPixels(g_window, &w, &h);
            if (w > h && w * h >= full) break;
            SDL_Delay(10);
        }
        log_info("screen %dx%d, window %dx%d", dm->w, dm->h, w, h);
    }
#endif
    present::init(g_window, &g_render_w, &g_render_h);
    SDL_GL_MakeCurrent(g_window, nullptr);
    log_info("render size %dx%d", g_render_w, g_render_h);
    jni::set_density(g_render_h >= 1000 ? 2.0f : 1.5f);

    if (!mem::init()) fatal("could not reserve guest address space");
    cpu::init();
#ifdef HEMAN_IOS
    if (self_test) {
        SDL_GL_MakeCurrent(g_window, g_gl);
        cpu::attach_thread("test");
        // add r0, r0, r1; mul r0, r0, r1; bx lr
        u32 code = mem::static_alloc(12, 8);
        mem::w32(code, 0xE0800001); mem::w32(code + 4, 0xE0000190); mem::w32(code + 8, 0xE12FFF1E);
        u32 r = cpu::call(code, {4, 3});
        bool pic = present::self_test();
        log_info("self-test: translator %u, picture %s: %s", r, pic ? "ok" : "bad", r == 21 && pic ? "PASSED" : "FAILED");
        for (int i = 0; i < 400; i++) { SDL_PumpEvents(); SDL_Delay(20); }
        std::_Exit(r == 21 && pic ? 0 : 1);
    }
#endif
    jni::init_all();
    if (!elf::load(lib)) fatal("failed to load %s", lib.c_str());
    gamepad::init();
    cpu::attach_thread("main");
    elf::run_init_array();

    activity::create();
    activity::on_start();
    activity::on_resume();
    activity::on_input_queue_created();
    activity::on_window_created();
    activity::on_focus(true);
#ifdef HEMAN_MOBILE
    SDL_AddEventWatch(app_event, nullptr);
#endif

    while (!g_quit && !activity::finished()) {
        SDL_Event ev;
#ifdef HEMAN_MOBILE
        // SDL's own wait keeps a whole core busy here
        platform::audio_watch();
        if (!SDL_PollEvent(&ev)) { gamepad::poll_host(); SDL_Delay(3); continue; }
#else
        if (!SDL_WaitEventTimeout(&ev, 8)) { gamepad::poll_host(); continue; }
#endif
        do {
            switch (ev.type) {
            case SDL_EVENT_QUIT: g_quit = true; break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                if (g_promo) break;
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    // the port's Quit button on the title screen: the same Back as the B button (the game asks to exit)
                    float rx, ry;
                    present::window_to_render(ev.button.x, ev.button.y, &rx, &ry);
                    if (controls::on_tap(rx / g_render_w, ry / g_render_h)) break;
                    if (menu::quit_button_hit(rx / g_render_w * 1136.f, ry / g_render_h * 639.f)) { push_key(4, true); push_key(4, false); break; }
                    g_mouse_down = 1;
                    push_touch(0, ev.button.x, ev.button.y);
                }
                break;
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (g_promo) break;
                if (ev.button.button == SDL_BUTTON_LEFT && g_mouse_down) { g_mouse_down = 0; push_touch(1, ev.button.x, ev.button.y); }
                break;
            case SDL_EVENT_MOUSE_MOTION:
                if (g_mouse_down) push_touch(2, ev.motion.x, ev.motion.y);
                break;
#ifdef HEMAN_MOBILE
            case SDL_EVENT_FINGER_DOWN:
            case SDL_EVENT_FINGER_MOTION:
            case SDL_EVENT_FINGER_UP:
            case SDL_EVENT_FINGER_CANCELED: {
                int w, h;
                float rx, ry;
                SDL_GetWindowSize(g_window, &w, &h);
                present::window_to_render(ev.tfinger.x * w, ev.tfinger.y * h, &rx, &ry);
                bool down = ev.type == SDL_EVENT_FINGER_DOWN;
                if (down && !controls::is_open() && menu::quit_button_hit(rx / g_render_w * 1136.f, ry / g_render_h * 639.f)) { push_key(4, true); push_key(4, false); break; }
                gamepad::on_finger((long long)ev.tfinger.fingerID, down ? 0 : ev.type == SDL_EVENT_FINGER_MOTION ? 2 : 1, rx, ry);
                break;
            }
#endif
            case SDL_EVENT_KEY_DOWN:
                if (g_promo) break;
                if (ev.key.key == SDLK_F11 || (ev.key.key == SDLK_RETURN && (ev.key.mod & SDL_KMOD_ALT))) {
                    S.fullscreen = !S.fullscreen;
                    SDL_SetWindowFullscreen(g_window, S.fullscreen);
                    settings::save(settings_path);
                    break;
                }
#ifdef HEMAN_MOBILE
                if (ev.key.scancode == SDL_SCANCODE_AC_BACK) {
                    // on the Controls screen Back works like Esc; its release must not reach the game either
                    if (!controls::on_key(SDL_SCANCODE_ESCAPE, true, ev.key.repeat) && !ev.key.repeat) push_key(4, true);
                    break;
                }
#endif
                if (controls::on_key(ev.key.scancode, true, ev.key.repeat)) break;
                gamepad::on_key(ev.key.scancode, true, ev.key.repeat);
                break;
            case SDL_EVENT_KEY_UP:
                if (g_promo) break;
#ifdef HEMAN_MOBILE
                if (ev.key.scancode == SDL_SCANCODE_AC_BACK) { if (!controls::on_key(SDL_SCANCODE_ESCAPE, false, false)) push_key(4, false); break; }
#endif
                if (controls::on_key(ev.key.scancode, false, false)) break;
                gamepad::on_key(ev.key.scancode, false, false);
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
            case SDL_EVENT_GAMEPAD_REMOVED:
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            case SDL_EVENT_GAMEPAD_BUTTON_UP:
            case SDL_EVENT_GAMEPAD_AXIS_MOTION:
                gamepad::note_device(ev);
                if (controls::on_sdl_event(ev)) break;
                gamepad::on_sdl_event(ev);
                break;
#ifndef HEMAN_MOBILE
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                platform::audio_pause(true);
                break;
            case SDL_EVENT_WINDOW_FOCUS_GAINED:
                platform::audio_pause(false);
                break;
#endif
            }
        } while (SDL_PollEvent(&ev));
        gamepad::poll_host();
    }
    log_info("shutting down");
    {
        int w, h;
        SDL_GetWindowSize(g_window, &w, &h);
        if (!S.fullscreen) { S.window_w = w; S.window_h = h; }
        settings::save(settings_path);
    }
#ifdef HEMAN_MOBILE
    if (!g_in_background)
#endif
    activity::on_pause();  // lets the game save
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
#ifdef __ANDROID__
    leave_app();
#endif
    std::_Exit(0);
}
