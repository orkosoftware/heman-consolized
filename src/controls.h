// The port's Controls screen: choose which controller button does each in-level action. Opened from the
// game's Options screen (its old touch "GAMEPAD" button, and HELP). Drawn by present (hle_gl.cpp) over the game.
#pragma once
#include "bindings.h"

union SDL_Event;

namespace controls {
constexpr int TYPE_ROW = bindings::ACTION_COUNT, ROWS = TYPE_ROW + 1;  // the last row picks the controller type
struct View {
    bool open = false;
    int sel = 0;            // highlighted row (0..ACTION_COUNT-1, then TYPE_ROW)
    bool waiting = false;   // waiting for the new button for the highlighted row
    int bind[bindings::ACTION_COUNT];
    int flash = -1;         // row that just changed (briefly highlighted), or -1
    float flash_t = 0;      // 1 -> 0
    int type = 0;           // settings::controller_type
    int tab = 0;            // 0 He-Man, 1 She-Ra (LB / RB): whose moves the rows name
};
void open();                               // any thread
bool is_open();
bool on_sdl_event(const SDL_Event& ev);    // main thread; true when the screen used the event
bool on_key(int scancode, bool down, bool repeat);
View view();                               // render thread
int generation();                          // goes up each time the button table or the controller type changes
void set_detected(bindings::Style s);      // main thread: the controller now in use
}
