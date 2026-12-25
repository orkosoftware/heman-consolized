#pragma once
#include <string>
#include "bindings.h"

namespace settings {
struct Settings {
    bool fullscreen = false;
    int window_w = 1280, window_h = 720;
    float render_scale = 1.0f;     // game renders at window size * scale, then filtered to the window
    bool smooth_textures = true;   // force bilinear filtering on game textures
    bool smooth_upscale = true;    // bilinear (true) vs nearest (false) final scaling
    bool vsync = true;
    float volume = 1.0f;
    bool title_music_custom = false;   // title screen plays the player's own alt_title_theme file instead of the game's theme
    bool verbose = false;
    bool show_touch_controls = false;  // hide on-screen touch pad when a controller is used
    int controller_type = 0;           // button pictures: 0 = follow the controller, else 1 + bindings::Style
    int bind[bindings::ACTION_COUNT] = {bindings::A, bindings::X, bindings::LT, bindings::B,
                                        bindings::RT, bindings::LB, bindings::RB, bindings::START};
};
Settings& get();
void load(const std::string& path);
void save(const std::string& path);
}
