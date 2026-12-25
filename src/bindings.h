// Which controller button does which in-level action. One table, read by the controller code, the HUD badges
// and the button icons painted into the game's fonts, so they always agree. Saved in settings.ini as
// bind_<action>=<button>. Menus always use the controller's own select and back buttons (see accept_button).
#pragma once
#include <string>

namespace bindings {

enum Action { JUMP, ATTACK, AXE_THROW, THUNDER_PUNCH, TORNADO, SUMMON, IHTP, PAUSE, ACTION_COUNT };
// Buttons by position, named after an Xbox controller (A = the bottom one, whatever is printed on it); same order
// as the badges in button_art.h
enum Button { A, B, X, Y, START, LB, RB, LT, RT, SELECT, BUTTON_COUNT };

inline const char* action_key(int a) {
    static const char* k[ACTION_COUNT] = {"jump", "attack", "axe_throw", "thunder_punch",
                                          "tornado_smash", "man_at_arms", "i_have_the_power", "pause"};
    return a >= 0 && a < ACTION_COUNT ? k[a] : "";
}
inline const char* button_name(int b) {
    static const char* n[BUTTON_COUNT] = {"A", "B", "X", "Y", "START", "LB", "RB", "LT", "RT", "SELECT"};
    return b >= 0 && b < BUTTON_COUNT ? n[b] : "";
}

// ---- what kind of controller the player holds: decides the button pictures and names, and which button selects
enum Style { XBOX, PLAYSTATION, SWITCH, STYLE_COUNT };
Style style();  // the Controls screen's choice, or on Auto the controller last used
// what is printed on the button
inline const char* button_label(int b) {
    static const char* n[STYLE_COUNT][BUTTON_COUNT] = {
        {"A", "B", "X", "Y", "START", "LB", "RB", "LT", "RT", "SELECT"},
        {"CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "OPTIONS", "L1", "R1", "L2", "R2", "SHARE"},
        {"B", "A", "Y", "X", "+", "L", "R", "ZL", "ZR", "-"}};
    return b >= 0 && b < BUTTON_COUNT ? n[style()][b] : "";
}
// menus: select / back. Xbox A / B, PlayStation Cross / Circle, Switch A (right) / B (bottom), as on each console
inline int accept_button() { return style() == SWITCH ? B : A; }
inline int back_button() { return style() == SWITCH ? A : B; }
inline const char* style_tag() { static const char* t[STYLE_COUNT] = {"", "ps_", "sw_"}; return t[style()]; }  // names cached artwork
inline bool same_word(const char* a, const char* b) {
    for (; *a && *b; a++, b++)
        if ((*a | 0x20) != (*b | 0x20)) return false;
    return !*a && !*b;
}
inline int parse_button(const std::string& s) {
    for (int b = 0; b < BUTTON_COUNT; b++)
        if (same_word(s.c_str(), button_name(b))) return b;
    if (same_word(s.c_str(), "BACK") || same_word(s.c_str(), "VIEW")) return SELECT;
    if (same_word(s.c_str(), "MENU")) return START;
    return -1;
}

// the current table (lives in settings::Settings::bind)
int button_for(Action a);
// short text that changes whenever the table does (names cached artwork)
inline std::string signature() {
    std::string s;
    for (int a = 0; a < ACTION_COUNT; a++) s += button_name(button_for((Action)a)), s += a + 1 < ACTION_COUNT ? "-" : "";
    return s;
}

}  // namespace bindings
