// The controller button badges: which picture belongs to which button on which kind of controller.
#pragma once
namespace glyphs {
constexpr int SIZE = 96;                 // round badges, SIZE x SIZE RGBA
constexpr int PILL_W = 84, PILL_H = 44;  // wide badges, RGBA
// by position, named after an Xbox controller (same order as bindings::Button)
enum { A, B, X, Y, START, LB, RB, LT, RT, SELECT, COUNT };
constexpr int STYLES = 3;                // bindings::Style
const unsigned char* round(int style, int button);
const unsigned char* pill(int style, int button);
}
