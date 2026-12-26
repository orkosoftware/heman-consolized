// The Controls screen's state and input. While it is open the game gets no controller or keyboard input.
#include "shared.h"
#include "controls.h"
#include "settings.h"
#include <SDL3/SDL.h>
#include <atomic>
#include <mutex>
#include <cmath>
#include <algorithm>

namespace controls {
namespace {
std::mutex g_mtx;
bool g_open = false, g_waiting = false;
int g_sel = 0;
int g_tab = 0;  // kept between visits
s64 g_wait_since = 0;
int g_flash = -1;
s64 g_flash_at = 0;
bool g_trig[2] = {false, false};  // LT, RT held (for press edges while waiting)
int g_stick_dir = 0;              // -1 up, 1 down, 0 centred
int g_swallow_button = -1, g_swallow_key = -1;  // the release of whatever closed the screen
std::vector<HitRect> g_hits;
std::atomic<int> g_gen{0};
std::atomic<int> g_detected{bindings::XBOX};
constexpr s64 WAIT_NS = 5'000'000'000;  // give up waiting for a button after 5 s

void close_locked() {
    g_open = false;
    g_waiting = false;
    platform::save_settings();
    log_info("[controls] closed; buttons: %s", bindings::signature().c_str());
}

// put `btn` on the highlighted action; the action that had it takes the highlighted action's old button
void assign_locked(int btn) {
    int* b = settings::get().bind;
    int old = b[g_sel];
    for (int a = 0; a < bindings::ACTION_COUNT; a++)
        if (a != g_sel && b[a] == btn) b[a] = old;
    b[g_sel] = btn;
    g_waiting = false;
    g_flash = g_sel;
    g_flash_at = platform::now_ns();
    g_gen++;
    log_info("[controls] %s -> %s", bindings::action_key(g_sel), bindings::button_name(btn));
}

void move_locked(int d) {
    if (g_waiting) return;
    g_sel = (g_sel + d + ROWS) % ROWS;
}

void type_locked(int d) {
    int& t = settings::get().controller_type;
    t = (t + d + 1 + bindings::STYLE_COUNT) % (1 + bindings::STYLE_COUNT);
    g_gen++;
    log_info("[controls] controller type %d, style %d", t, (int)bindings::style());
}

void accept_locked() {
    if (g_sel == TYPE_ROW) type_locked(1);
    else { g_waiting = true; g_wait_since = platform::now_ns(); }
}

void tab_locked(int d) {
    if (g_waiting) return;
    int t = std::clamp(g_tab + d, 0, 1);
    if (t != g_tab) { g_tab = t; log_info("[controls] tab %s", t ? "She-Ra" : "He-Man"); }
}

// left / right: the other tab, or on the last row the other controller type
void side_locked(int d) {
    if (g_sel == TYPE_ROW) type_locked(d);
    else tab_locked(d);
}

void defaults_locked() {
    static const int d[bindings::ACTION_COUNT] = {bindings::A, bindings::X, bindings::LT, bindings::B,
                                                  bindings::RT, bindings::LB, bindings::RB, bindings::START};
    for (int a = 0; a < bindings::ACTION_COUNT; a++) settings::get().bind[a] = d[a];
    g_waiting = false;
    g_flash = -2;  // every row
    g_flash_at = platform::now_ns();
    g_gen++;
    log_info("[controls] back to the default buttons");
}

int button_of(int sdl_button) {
    switch (sdl_button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return bindings::A;
    case SDL_GAMEPAD_BUTTON_EAST: return bindings::B;
    case SDL_GAMEPAD_BUTTON_WEST: return bindings::X;
    case SDL_GAMEPAD_BUTTON_NORTH: return bindings::Y;
    case SDL_GAMEPAD_BUTTON_START: return bindings::START;
    case SDL_GAMEPAD_BUTTON_BACK: return bindings::SELECT;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return bindings::LB;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return bindings::RB;
    default: return -1;
    }
}
}  // namespace

void open() {
    std::lock_guard<std::mutex> lk(g_mtx);
    if (g_open) return;
    g_open = true;
    g_waiting = false;
    g_sel = 0;
    g_flash = -1;
    g_trig[0] = g_trig[1] = false;
    g_stick_dir = 0;
    g_hits.clear();
    log_info("[controls] opened");
}

bool is_open() {
    std::lock_guard<std::mutex> lk(g_mtx);
    return g_open;
}

int generation() { return g_gen; }

void set_detected(bindings::Style s) {
    if (g_detected.exchange(s) == s) return;
    if (!settings::get().controller_type) g_gen++;
}

bool on_sdl_event(const SDL_Event& ev) {
    std::lock_guard<std::mutex> lk(g_mtx);
    if (!g_open) {
        if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_UP && ev.gbutton.button == g_swallow_button) { g_swallow_button = -1; return true; }
        return false;
    }
    if (ev.type != SDL_EVENT_GAMEPAD_BUTTON_DOWN && ev.type != SDL_EVENT_GAMEPAD_BUTTON_UP &&
        ev.type != SDL_EVENT_GAMEPAD_AXIS_MOTION)
        return false;
    if (g_waiting && platform::now_ns() - g_wait_since > WAIT_NS) g_waiting = false;
    switch (ev.type) {
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
        int sb = ev.gbutton.button;
        if (g_waiting) {
            int b = button_of(sb);
            if (b >= 0) assign_locked(b);
            break;
        }
        if (sb == SDL_GAMEPAD_BUTTON_DPAD_UP) move_locked(-1);
        else if (sb == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) tab_locked(-1);
        else if (sb == SDL_GAMEPAD_BUTTON_DPAD_LEFT) side_locked(-1);
        else if (sb == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) tab_locked(1);
        else if (sb == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) side_locked(1);
        else if (sb == SDL_GAMEPAD_BUTTON_DPAD_DOWN) move_locked(1);
        else if (button_of(sb) == bindings::accept_button()) accept_locked();
        else if (sb == SDL_GAMEPAD_BUTTON_WEST) defaults_locked();
        else if (button_of(sb) == bindings::back_button() || sb == SDL_GAMEPAD_BUTTON_START) { close_locked(); g_swallow_button = sb; }
        break;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        float v = ev.gaxis.value / 32767.0f;
        if (ev.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || ev.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) {
            int i = ev.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? 0 : 1;
            bool held = g_trig[i] ? v > 0.3f : v > 0.6f;
            if (held && !g_trig[i] && g_waiting) assign_locked(i == 0 ? bindings::LT : bindings::RT);
            g_trig[i] = held;
        } else if (ev.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) {
            static int sx = 0;
            int d = v < -0.6f ? -1 : v > 0.6f ? 1 : 0;
            if (d && d != sx) side_locked(d);
            if (std::fabs(v) < 0.3f || d) sx = d;
        } else if (ev.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
            int d = v < -0.6f ? -1 : v > 0.6f ? 1 : 0;
            if (d && d != g_stick_dir) move_locked(d);
            if (std::fabs(v) < 0.3f || d) g_stick_dir = d;
        }
        break;
    }
    default: break;
    }
    return true;
}

bool on_key(int sc, bool down, bool repeat) {
    std::lock_guard<std::mutex> lk(g_mtx);
    if (!g_open) {
        if (!down && sc == g_swallow_key) { g_swallow_key = -1; return true; }
        return false;
    }
    if (!down) return true;
    switch (sc) {
    case SDL_SCANCODE_UP: case SDL_SCANCODE_W: move_locked(-1); break;
    case SDL_SCANCODE_DOWN: case SDL_SCANCODE_S: move_locked(1); break;
    case SDL_SCANCODE_LEFT: case SDL_SCANCODE_A: side_locked(-1); break;
    case SDL_SCANCODE_I: tab_locked(-1); break;
    case SDL_SCANCODE_RIGHT: case SDL_SCANCODE_D: side_locked(1); break;
    case SDL_SCANCODE_L: tab_locked(1); break;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_SPACE:
        if (!repeat && !g_waiting) accept_locked();
        break;
    case SDL_SCANCODE_ESCAPE: case SDL_SCANCODE_BACKSPACE:
        if (repeat) break;
        if (g_waiting) g_waiting = false;
        else { close_locked(); g_swallow_key = sc; }
        break;
    case SDL_SCANCODE_DELETE: if (!repeat) defaults_locked(); break;
    default: break;
    }
    return true;
}

void set_hits(std::vector<HitRect>&& h) {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_hits = std::move(h);
}

bool on_tap(float x, float y) {
    std::lock_guard<std::mutex> lk(g_mtx);
    if (!g_open) return false;
    if (g_waiting) { g_waiting = false; return true; }  // no button after all
    if (g_hits.empty()) return true;                     // not drawn yet
    int what = -1;                                       // outside the window: close it
    for (auto& r : g_hits) if (x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1) { what = r.what; break; }
    switch (what) {
    case HIT_PANEL: break;
    case HIT_PREV: g_sel = TYPE_ROW; type_locked(-1); break;
    case HIT_NEXT: g_sel = TYPE_ROW; type_locked(1); break;
    case HIT_HE: tab_locked(-1); break;
    case HIT_SHE: tab_locked(1); break;
    case HIT_CHANGE: accept_locked(); break;
    case HIT_DEFAULTS: defaults_locked(); break;
    case HIT_DONE: case -1: close_locked(); break;
    default: g_sel = what - HIT_ROW; accept_locked(); break;
    }
    return true;
}

View view() {
    std::lock_guard<std::mutex> lk(g_mtx);
    View v;
    if (g_waiting && platform::now_ns() - g_wait_since > WAIT_NS) g_waiting = false;
    v.open = g_open;
    v.sel = g_sel;
    v.waiting = g_waiting;
    v.tab = g_tab;
    v.type = settings::get().controller_type;
    for (int a = 0; a < bindings::ACTION_COUNT; a++) v.bind[a] = settings::get().bind[a];
    float t = 1.0f - (platform::now_ns() - g_flash_at) / 600e6f;
    if (g_flash != -1 && t > 0) { v.flash = g_flash; v.flash_t = t; }
    return v;
}

}  // namespace controls

namespace bindings {
Style style() {
    int t = settings::get().controller_type;
    return t > 0 && t <= STYLE_COUNT ? (Style)(t - 1) : (Style)controls::g_detected.load();
}
}  // namespace bindings
