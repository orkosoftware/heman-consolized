#pragma once
#include <string>
#include <vector>
#include <vector>
#include <atomic>
union SDL_Event;
namespace gamepad {
void init();
void on_sdl_event(const SDL_Event& ev);             // main thread
void note_device(const SDL_Event& ev);              // main thread, for every controller event: which controller is in use
void on_key(int scancode, bool down, bool repeat);  // main thread (keyboard acts as a controller too)
void poll_host();                                   // main thread, after event pumping
void on_frame();                                    // game thread, once per frame (before swap)
struct Tap { int frame; float x, y; };
extern std::vector<Tap> g_taps;
struct Touch { int frame, id, action; float x, y; };  // dev: one finger of several (action 0 down, 1 up, 2 move)
extern std::vector<Touch> g_touches;
// A finger on the touch screen, in render pixels. Every finger reaches the game: it needs two at once in places.
void on_finger(long long id, int action, float x, float y);
struct ScriptKey { int frame, scancode, hold; };
extern std::vector<ScriptKey> g_script_keys;
struct FakePad { int frame; std::string kind; };
extern std::vector<FakePad> g_fake_pads;  // dev
extern int g_autoplay_from;
extern int g_unlock_at;  // dev: frame at which GameDataManager::unlockAllLevels runs (test saves only)
extern int g_die_at;     // dev: frame at which He-Man drops to 1 HP
extern int g_win_at;     // dev: frame at which the current mission completes
struct DevCheat { int frame; std::string name; };
extern std::vector<DevCheat> g_cheats;  // dev: run the game's own Cheat<name>::run at a frame
// controller glyphs drawn on the in-game HUD buttons (UI units, oriented screen); glyph = glyphs::A.. index
struct HudGlyph { float x, y, size, alpha; int glyph; };
int hud_glyphs(HudGlyph* out, int max);  // render thread
}
// controller-driven menu navigation (menu.cpp)
namespace gamepad { void title_theme_tick(); }
namespace menu {
void init();
void on_button(int sdl_button, bool down);  // main thread
void on_frame();                            // game thread
void on_stick(float x, float y);            // main thread
extern std::atomic<bool> g_focus_visible;
extern std::atomic<bool> g_blocking_menu;
extern std::atomic<bool> g_orko_active;
bool tip_panel(float r[4]);  // game thread: where the Sorceress's in-level tip box is, if it is up
bool widget_live(u32 w);  // game thread: w is still a widget of a UI system on screen
float hud_alpha();  // game thread: fade of the in-level HUD art  // Orko's Game of Chance owns A
int glyphs(gamepad::HudGlyph* out, int max);  // render thread: menu-screen button glyphs
bool quit_button_hit(float ui_x, float ui_y);
bool cancel_dialog(bool down);  // main thread: a two-button dialog is up; B presses its cancel button  // main thread: the title screen's Quit button is under this point
constexpr int GLYPH_QUIT_BUTTON = 10;       // HudGlyph::glyph for the Quit button art (glyphs::COUNT)
extern float g_focus_rect[4];               // oriented-screen units
}
