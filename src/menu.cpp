// Controller navigation for the game's widget UI (helo::widget).
//
// UIMain keeps a stack of UISystem* (vector at +0x24); each UISystem keeps its widgets (vector at +0x34).
// We collect interactive widgets (visible, input-enabled, onPressed overridden) from the top of the stack
// down to the first modal system, move a focus cursor between them spatially, and activate the focused
// widget through UIMain::onPressed/onReleased aimed at it -- the same dispatch path the game uses, so
// button listeners, system handlers, sounds and press animations all run normally.
#include "shared.h"
#include "bindings.h"
#include "title_music.h"
#include <map>
#include <SDL3/SDL.h>
#include <deque>
#include <unordered_map>
#include <cmath>
#include <atomic>

namespace gamepad { u32 ticks_since_gameplay(); }

namespace menu {
enum Action { UP, DOWN, LEFT, RIGHT, ACCEPT, TAB_PREV, TAB_NEXT, OPTIONS, CANCEL, SKIP };
static std::atomic<bool> g_dialog_up{false};  // a two-button (X / check) dialog is on top
static std::mutex g_mtx;
static std::deque<Action> g_actions;

static u32 s_uimain_get, s_uimain_pressed, s_uimain_released, s_abs_x, s_abs_y, s_sys_name, s_handle_cstr;
static u32 s_in_transition, s_widget_onpressed_base, s_point, s_probe_point;
enum Kind { BUTTON, ICON_REEL, GROUP_REEL, GRID, LIST };
struct Cand { u32 w, sys; float x, y, wd, ht; Kind kind; u32 cls = 0; };
static int g_entry = 0;  // focused entry inside a group reel
static bool g_entry_paged = false;  // we moved the reel to another page ourselves
static u32 s_reel_select, s_reel_bounds, s_greel_select;
struct EntryRect { float x, y, w, h; };
static std::vector<EntryRect> g_entries;
static u32 g_entries_reel = 0, g_entries_group = 0xFFFFFFFF;
static int g_entries_age = 0;
static constexpr float TILE_FOCUS_SCALE = 1.12f;  // the focused level tile is drawn this much larger
static u32 s_sys_abs_x, s_sys_abs_y;
static u32 s_scroll_get, s_grid_set_scroll;
static u32 s_gdm_get, s_latest_world, s_rend_alpha;
// WListBox (Challenges, Lore categories, Summary tabs) and its Scroller
static u32 s_lb_row_h, s_lb_row_at, s_scroll_goto;
static int g_row = 0;          // focused row of a selectable list
static u32 g_list_widget = 0;
static std::atomic<float> g_stick_y{0};
static std::atomic<int> g_dpad_vert{0};       // d-pad held: -1 up, +1 down
static std::atomic<bool> g_scroll_list{false};  // focus is a read-only list: up/down scroll it
// unlocks for finishing the game (Lore Finder: He-Man, Gem Doubler: She-Ra)
static u32 s_cur_level_id, s_next_level_of_world, s_is_last_of_world, s_rank_for_level, s_give_item, s_pid_gem_doubler, s_pid_lore_finder;
// the title screen's Quit button (port art, mirrored from the Options button), read by the main thread
static std::atomic<bool> g_quit_shown{false};
static float g_quit_rect[4];
static std::vector<Cand> g_cands;
static u32 g_focus = 0;
static bool g_focus_auto = false;  // focus was picked by us, not moved by the player: keep re-picking as the screen fills in
static int g_release_in = 0;
static std::string g_last_stack;

// focus rectangle for the overlay (oriented-screen units), read by the renderer
std::atomic<bool> g_focus_visible{false};
std::atomic<bool> g_orko_active{false};
std::atomic<bool> g_blocking_menu{false};  // focus is on a real menu/dialog (not an in-level tip box)
float g_focus_rect[4];
static bool g_focus_rect_valid = false;  // g_focus_rect describes the current focus (even when no box is drawn)

// ---- controller wording for the touch prompts. UIStrings::* point at wchar_t (32-bit) text loaded from TextData.wad; point
// them at our own text before the screens that use them are built.
static u32 s_get_config = 0, s_set_config = 0;
static u32 s_str_tap_to_play, s_str_tap_to_continue, s_label_set_text, g_title_text, s_str_pad_default, s_str_pad_classic;
static std::string wstr_at(u32 p) {
    std::string r;
    for (int i = 0; p && i < 64; i++) { u32 ch = mem::r32(p + i * 4); if (!ch) break; r += ch < 128 ? (char)ch : '?'; }
    return r;
}
static u32 make_wstr(const char* t) {
    size_t n = strlen(t);
    u32 p = mem::static_alloc((u32)(n + 1) * 4);
    for (size_t i = 0; i <= n; i++) mem::w32(p + (u32)i * 4, (u32)(unsigned char)t[i]);
    return p;
}
// the title prompt leaves a gap where the A glyph is drawn
static const char* TITLE_PROMPT = "PRESS    TO START";
static float TITLE_GLYPH_DX = -29, TITLE_GLYPH_DY = -21;  // glyph centre relative to the label centre (UI units)
// "PRESS A TO CONTINUE", with the name of the controller's select button; rewritten in place when that changes
static u32 continue_prompt() {
    static u32 buf = mem::static_alloc(32 * 4);
    std::string t = std::string("PRESS ") + bindings::button_label(bindings::accept_button()) + " TO CONTINUE";
    for (u32 i = 0; i <= t.size(); i++) mem::w32(buf + i * 4, i < t.size() ? (u8)t[i] : 0);
    return buf;
}
static void patch_strings() {
    static int seen_style = -1;
    if (int st = bindings::style(); st != seen_style) { seen_style = st; continue_prompt(); }
    struct S { u32* var; const char* from; const char* to; u32 mine; };
    static S list[] = {{&s_str_tap_to_play, "TAP TO PLAY", TITLE_PROMPT, 0}, {&s_str_tap_to_continue, "TAP TO CONTINUE", nullptr, 0},
                     {&s_str_pad_default, nullptr, "CONTROLS", 0}, {&s_str_pad_classic, nullptr, "CONTROLS", 0}};
    for (auto& e : list) {
        if (!*e.var) continue;
        u32 cur = mem::r32(*e.var);
        if (!cur || cur == e.mine) continue;
        if (e.from && wstr_at(cur) != e.from) continue;
        if (!e.mine) e.mine = e.to ? make_wstr(e.to) : continue_prompt();
        if (e.var == &s_str_tap_to_play) g_title_text = e.mine;
        mem::w32(*e.var, e.mine);
        log_info("[menu] prompt \"%s\" -> \"%s\"", e.from ? e.from : wstr_at(cur).c_str(), wstr_at(e.mine).c_str());
    }
}
// The old CONFIG button's three texts all point at one buffer that says what the title music is.
static u32 s_str_config[3], g_music_label;
u32 title_music_label() {
    if (!g_music_label) g_music_label = mem::static_alloc(32 * 4);
    const char* t = title_music::enabled() ? "TITLE MUSIC: CARTOON" : "TITLE MUSIC: ORIGINAL";
    for (u32 i = 0; i <= strlen(t); i++) mem::w32(g_music_label + i * 4, (u8)t[i]);
    return g_music_label;
}
static void patch_music_strings() {
    for (u32 v : s_str_config)
        if (v && mem::r32(v) && mem::r32(v) != g_music_label) mem::w32(v, title_music_label());
}
static std::mutex g_glyph_mtx;
static std::vector<gamepad::HudGlyph> g_menu_glyphs;
int glyphs(gamepad::HudGlyph* out, int max) {
    std::lock_guard<std::mutex> lk(g_glyph_mtx);
    int n = std::min(max, (int)g_menu_glyphs.size());
    for (int i = 0; i < n; i++) out[i] = g_menu_glyphs[i];
    return n;
}
enum { GLYPH_X = 2, GLYPH_Y = 3, GLYPH_START = 4, GLYPH_LB = 5, GLYPH_RB = 6 };  // order of button_art.h
#define GLYPH_A bindings::accept_button()  // select
#define GLYPH_B bindings::back_button()    // back

static float fcall(u32 fn, u32 a) { u32 v = cpu::call(fn, {a}); float f; memcpy(&f, &v, 4); return f; }

void init() {
    auto need = [](const char* n) { u32 a = elf::sym(n); if (!a) log_info("[menu] missing %s", n); return a; };
    s_uimain_get = need("_ZN4helo6widget6UIMain3getEv");
    s_uimain_pressed = need("_ZN4helo6widget6UIMain9onPressedEP12InputManagerPNS_6Point2Eii");
    s_uimain_released = need("_ZN4helo6widget6UIMain10onReleasedEP12InputManagerPNS_6Point2Eii");
    s_abs_x = need("_ZN4helo6widget6Widget20getAbsolutePositionXEv");
    s_abs_y = need("_ZN4helo6widget6Widget20getAbsolutePositionYEv");
    s_sys_name = need("_ZN4helo6widget8UISystem7getNameEv");
    s_handle_cstr = need("_ZN4helo6Handle10getCStringEv");
    s_in_transition = need("_ZN4helo6widget8UISystem14isInTransitionEv");
    u32 vt = need("_ZTVN4helo6widget6WidgetE");
    s_widget_onpressed_base = vt ? mem::r32(vt + 8 + 0x1c) : 0;
    s_point = mem::static_alloc(8);
    s_probe_point = mem::static_alloc(8);  // hit tests must not clobber a pending press position
    s_reel_select = need("_ZN4helo6widget9WIconReel10selectCellEi");
    s_reel_bounds = need("_ZN4helo6widget9WIconReel20putIndexWithinBoundsEi");
    s_greel_select = need("_ZN4helo6widget14WGroupIconReel10selectCellEi");
    s_sys_abs_x = need("_ZN4helo6widget8UISystem20getAbsolutePositionXEv");
    s_sys_abs_y = need("_ZN4helo6widget8UISystem20getAbsolutePositionYEv");
    s_scroll_get = need("_ZNK8Scroller15getScrollOffsetEv");
    s_grid_set_scroll = need("_ZN4helo6widget20WTabbedGridPanelGrid13setScrollPosYEf");
    s_rend_alpha = need("_ZN4helo6widget16WidgetRenderable8getAlphaEv");
    s_gdm_get = need("_ZN9SingletonI15GameDataManagerE11getInstanceEv");
    s_latest_world = need("_ZN15GameDataManager22getLatestWorldAchievedEv");
    s_get_config = need("_ZN15GameDataManager20getCurrentGameConfigEv");
    s_set_config = need("_ZN15GameDataManager20setCurrentGameConfigEN10DeviceInfo11DEVICE_TYPEEh");
    s_label_set_text = need("_ZN4helo6widget6WLabel7setTextEPKw");
    s_str_tap_to_play = need("_ZN9UIStrings31MainMenu_main_menu_ui_TapToPlayE");
    s_str_tap_to_continue = need("_ZN9UIStrings44MUHelpScreen_MUHelpScreen_tapToContinueLabelE");
    // the Options screen's touch-layout button opens the port's Controls screen instead
    s_str_pad_default = need("_ZN9UIStrings29OptionsScreen_Gamepad_DefaultE");
    s_str_pad_classic = need("_ZN9UIStrings29OptionsScreen_Gamepad_ClassicE");
    s_str_config[0] = need("_ZN9UIStrings28OptionsScreen_GameConfig_LOWE");
    s_str_config[1] = need("_ZN9UIStrings31OptionsScreen_GameConfig_MEDIUME");
    s_str_config[2] = need("_ZN9UIStrings29OptionsScreen_GameConfig_HIGHE");
    s_lb_row_h = need("_ZN4helo6widget8WListBox12getRowHeightEv");
    s_lb_row_at = need("_ZN4helo6widget8WListBox13getRowAtPointEPNS_6Point2E");
    s_scroll_goto = need("_ZN8Scroller16goToScrollOffsetEff");
    s_cur_level_id = need("_ZN15GameDataManager17getCurrentLevelIdEv");
    s_next_level_of_world = need("_ZN15GameDataManager21getNextLevelIdOfWorldEii");
    s_is_last_of_world = need("_ZN15GameDataManager25levelIdIsLastLevelOfWorldEi");
    s_rank_for_level = need("_ZN15GameDataManager15getRankForLevelEi");
    s_give_item = need("_ZN15GameDataManager41giveNonConsumableStoreItemToGlobalProfileEPKc");
    s_pid_gem_doubler = need("_ZN4helo18ProductIdentifiers11GEM_DOUBLERE");
    s_pid_lore_finder = need("_ZN4helo18ProductIdentifiers11LORE_FINDERE");
}

void push(Action a) {
    std::lock_guard<std::mutex> lk(g_mtx);
    if (g_actions.size() < 8) g_actions.push_back(a);
}

void on_button(int b, bool down) {
    if (b == SDL_GAMEPAD_BUTTON_DPAD_UP) g_dpad_vert = down ? -1 : (g_dpad_vert == -1 ? 0 : (int)g_dpad_vert);
    if (b == SDL_GAMEPAD_BUTTON_DPAD_DOWN) g_dpad_vert = down ? 1 : (g_dpad_vert == 1 ? 0 : (int)g_dpad_vert);
    if (!down) return;
    switch (b) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: push(UP); break;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: push(DOWN); break;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: push(LEFT); break;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: push(RIGHT); break;
    case SDL_GAMEPAD_BUTTON_SOUTH: push(ACCEPT); break;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: push(TAB_PREV); break;   // Store: previous tab
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: push(TAB_NEXT); break;  // Store: next tab
    case SDL_GAMEPAD_BUTTON_START: push(SKIP); break;               // comic pages: skip the rest
    case SDL_GAMEPAD_BUTTON_WEST: push(OPTIONS); break;             // title screen: Options
    }
}

// analog stick -> discrete navigation with repeat (main thread)
void on_stick(float x, float y) {
    static int dir = -1;
    static u64 next = 0;
    int d = -1;
    g_stick_y = y;
    if (std::fabs(x) > 0.6f || std::fabs(y) > 0.6f) d = std::fabs(x) > std::fabs(y) ? (x < 0 ? LEFT : RIGHT) : (y < 0 ? UP : DOWN);
    if (g_scroll_list && (d == UP || d == DOWN)) d = -1;  // the stick scrolls the list smoothly instead
    u64 now = SDL_GetTicks();
    if (d < 0) { dir = -1; return; }
    if (d != dir) { dir = d; next = now + 400; push((Action)d); }
    else if (now >= next) { next = now + 140; push((Action)d); }
}

static std::string sys_name(u32 sys) {
    u32 h = cpu::call(s_sys_name, {sys});
    u32 s = h ? cpu::call(s_handle_cstr, {h}) : 0;
    std::string n = s ? mem::str(s) : "?";
    // She-Ra's screens are the same screens with ".Shera" added to the name (MUWorldSelectCenterButtons.Shera):
    // every check below treats them as one
    if (n.size() > 6 && n.compare(n.size() - 6, 6, ".Shera") == 0) n.resize(n.size() - 6);
    return n;
}

static int g_dump_in = 0;
static void dump_widgets() {
    u32 ui = cpu::call(s_uimain_get, {});
    if (!ui) return;
    u32 b = mem::r32(ui + 0x24), e = mem::r32(ui + 0x28);
    for (u32 p = e; p > b;) {
        p -= 4;
        u32 sys = mem::r32(p);
        if (!sys) continue;
        log_info("[menu]  system %s vis=%d modal=%d trans=%u", sys_name(sys).c_str(), mem::r8(sys + 0xad), mem::r8(sys + 0x7c),
                 cpu::call(s_in_transition, {sys}));
        u32 wb = mem::r32(sys + 0x34), we = mem::r32(sys + 0x38);
        for (u32 q = wb; q < we; q += 4) {
            u32 w = mem::r32(q);
            if (!w) continue;
            u32 vt = mem::r32(w);
            u32 off = 0;
            const char* vn = elf::object_for(vt, &off);
            log_info("[menu]    w=%08x lis=%08x scr=%08x %s cls=%d vis=%d in=%d pressOvr=%d pos=%.0f,%.0f size=%.0fx%.0f", w, mem::r32(w + 0xe8), mem::r32(w + 0xd0), vn ? vn : "?", mem::r32(w + 0x5c),
                     mem::r8(w + 0x2c), mem::r8(w + 0x68), vt && mem::r32(vt + 0x1c) != s_widget_onpressed_base,
                     fcall(s_abs_x, w), fcall(s_abs_y, w), mem::rf(w + 0x1c), mem::rf(w + 0x20));
        }
    }
}

static std::unordered_map<u32, std::string> g_sys_names;
static const std::string& cached_name(u32 sys) {
    auto it = g_sys_names.find(sys);
    if (it == g_sys_names.end()) it = g_sys_names.emplace(sys, sys_name(sys)).first;
    return it->second;
}
// In-level HUD layers (game_hud*, game_controller*, game_summon_*_hud): their buttons are mapped to Start/B/Y
// directly, so they are never menu targets.
static bool is_game_layer(u32 sys) { return cached_name(sys).rfind("game_", 0) == 0; }
static bool is_hud(u32 sys) {
    auto it = g_sys_names.find(sys);
    if (it == g_sys_names.end()) it = g_sys_names.emplace(sys, sys_name(sys)).first;
    const std::string& n = it->second;
    // the Sorceress tip box (tutorial_dlg) also stays up during play as a non-modal panel
    // (game_hud*, game_controller*, game_summon_*_hud: HUD layers that belong to the level)
    return n.rfind("game_", 0) == 0 || n == "tutorial_dlg";
}
static bool g_skip_hud = false;

// Options: the CONFIG button (quality preset for slow phones) is the TITLE MUSIC switch in this port, so the preset
// itself is kept on the top setting. Also tells title_music whether the title screen is up.
static void watch_title_and_options() {
    u32 ui = cpu::call(s_uimain_get, {});
    if (!ui) return;
    for (u32 p = mem::r32(ui + 0x24); p < mem::r32(ui + 0x28); p += 4) {
        u32 sys = mem::r32(p);
        if (!sys) continue;
        const std::string& nm = sys_name(sys);
        if (nm == "main_menu.ui" || nm == "options_menu") {
            // once a profile is loaded: put the quality preset on HIGH (19), as the button would
            static bool checked = false;
            if (!checked && s_gdm_get && s_get_config && s_set_config) {
                checked = true;
                u32 gdm = cpu::call(s_gdm_get, {});
                u32 cur = cpu::call(s_get_config, {gdm});
                if (cur == 17 || cur == 18) {
                    cpu::call(s_set_config, {gdm, 19, 1});
                    log_info("[menu] quality preset %u -> HIGH", cur);
                }
            }
        }
        // Options and Credits, opened from the title, keep whatever is playing
        if (nm == "main_menu.ui") title_music::set_on_title(true);
        else if (nm.rfind("MUCharacterSelect", 0) == 0 || nm.rfind("MUWorldSelect", 0) == 0 || nm.rfind("game_", 0) == 0) title_music::set_on_title(false);
    }
}

// The screen the topmost text button belongs to (g_cands runs from the top screen down)
static u32 g_cands_top_text() {
    for (auto& c : g_cands) if (c.cls == 2) return c.sys;
    return 0;
}

// The Store's top bar had a "buy more gems" button (real money) right of Back. It is hidden and takes no touches;
// texpatch closes the gap it leaves in the bar's artwork.
static void hide_gem_shop_button(u32 sys) {
    static u32 set_visible = elf::sym("_ZN4helo6widget6Widget10setVisibleEh"), set_input = elf::sym("_ZN4helo6widget6Widget15setInputEnabledEh");
    static u32 get_text = elf::sym("_ZN4helo6widget6WLabel7getTextEv"), set_text = elf::sym("_ZN4helo6widget6WLabel7setTextEPKw");
    if (!set_visible || !set_input) return;
    for (u32 q = mem::r32(sys + 0x34); q < mem::r32(sys + 0x38); q += 4) {
        u32 w = mem::r32(q);
        // the title is centred on the screen, which is right of the longer frame's middle: spaces after it shift the
        // lettering left (the bar itself is part of the same widget, so moving that would move the bar)
        if (w && mem::r32(w + 0x5c) == 7 && get_text && set_text) {
            u32 t = cpu::call(get_text, {w});
            std::string cur = t ? wstr_at(t) : "";
            if (!cur.empty() && cur.back() != ' ') {
                static std::map<std::string, u32> padded;
                u32& p = padded[cur];
                if (!p) p = make_wstr((cur + "   ").c_str());
                cpu::call(set_text, {w, p});
            }
        }
        // the only picture button there 100 wide (Back is 188, the crystal 36 and not a button)
        if (!w || mem::r32(w + 0x5c) != 1 || std::fabs(mem::rf(w + 0x1c) - 100) > 1 || std::fabs(mem::rf(w + 0x20) - 70) > 1) continue;
        if (mem::r8(w + 0x2c)) cpu::call(set_visible, {w, 0});
        if (mem::r8(w + 0x68)) cpu::call(set_input, {w, 0});
    }
}

static void collect() {
    g_cands.clear();
    g_sys_names.clear();  // UISystem objects are freed and their addresses reused: names are cached per frame only
    u32 ui = cpu::call(s_uimain_get, {});
    if (!ui) return;
    u32 b = mem::r32(ui + 0x24), e = mem::r32(ui + 0x28);
    std::string stack;
    for (u32 p = e; p > b;) {
        p -= 4;
        u32 sys = mem::r32(p);
        if (!sys) continue;
        bool visible = mem::r8(sys + 0xad), modal = mem::r8(sys + 0x7c);
        if (visible && sys_name(sys) == "MUStoreScreen.Top") hide_gem_shop_button(sys);
        if (g_verbose) stack += sys_name(sys) + (modal ? "[M]" : "") + (visible ? "" : "[h]") + " ";
        if (visible && !is_game_layer(sys) && !(g_skip_hud && is_hud(sys)) && !cpu::call(s_in_transition, {sys})) {
            u32 wb = mem::r32(sys + 0x34), we = mem::r32(sys + 0x38);
            // World map: the world icons are input-disabled widgets that the screen hit-tests itself;
            // the small star badges next to them are inert. Navigate the icons instead.
            bool world_map = sys_name(sys) == "MUWorldSelectCenterButtons";
            for (u32 q = wb; q < we; q += 4) {
                u32 w = mem::r32(q);
                if (!w || !mem::r8(w + 0x2c)) continue;
                if (world_map) {
                    if (mem::r32(w + 0x5c) != 1 || mem::rf(w + 0x20) < 40) continue;
                    // a blank 160x160 hit zone in the bottom-left corner (it just reopens a world): not a target
                    if (std::fabs(mem::rf(w + 0x1c) - 160) < 1 && std::fabs(mem::rf(w + 0x20) - 160) < 1) continue;
                } else if (!mem::r8(w + 0x68)) continue;
                u32 vt = mem::r32(w);
                if (!vt || mem::r32(vt + 0x1c) == s_widget_onpressed_base) continue;
                // comic pages: SKIP is Start's (build_glyphs), so the cursor stays on the page and A turns it
                if (mem::rf(w + 0x1c) < 600 && cached_name(sys) == "comic_touch_screen") continue;
                u32 cls = mem::r32(w + 0x5c);
                // pause screen: a button without any art in the corner of its top bar; RESUME does the same
                if (cls == 1 && cached_name(sys).rfind("pause_menu", 0) == 0) continue;
                Kind k;
                if (cls == 1 || cls == 2) k = BUTTON;          // WIconButton / WLabelButton (+ subclasses)
                else if (cls == 18) k = ICON_REEL;             // WIconReel carousel
                else if (cls == 30) k = GROUP_REEL;            // WGroupIconReel (level rows)
                else if (cls == 31) k = GRID;                  // WTabbedGridPanel (store items)
                else if (cls == 3) k = LIST;                   // WListBox (Challenges, Lore categories)
                else continue;                                 // labels, paint areas, ...
                // Summary screen: only MENU / REPLAY / NEXT (label buttons) and the side panel's tabs;
                // the star badges and the panel itself are not targets
                if (const std::string& sn = cached_name(sys); sn.find("missionComplete") != std::string::npos &&
                    sn.find("SidePanel") == std::string::npos && (cls != 2 || mem::rf(w + 0x20) > 150)) continue;
                Cand c{w, sys, fcall(s_abs_x, w), fcall(s_abs_y, w), mem::rf(w + 0x1c), mem::rf(w + 0x20), k, cls};
                if (c.wd <= 1 || c.ht <= 1) continue;
                // stacked duplicates with an identical rect: keep the topmost
                bool dup = false;
                for (auto& o : g_cands)
                    if (std::fabs(o.x - c.x) < 1 && std::fabs(o.y - c.y) < 1 && std::fabs(o.wd - c.wd) < 1 && std::fabs(o.ht - c.ht) < 1) dup = true;
                if (!dup) g_cands.push_back(c);
            }
        }
        if (modal) break;
    }
    {
        // Panel backgrounds: buttons that contain other targets. A full-screen one is a "tap anywhere"
        // catcher (title screen) and stays; smaller ones are dropped.
        auto contains = [](const Cand& o, const Cand& i) {
            return &o != &i && i.x >= o.x - 1 && i.y >= o.y - 1 && i.x + i.wd <= o.x + o.wd + 1 && i.y + i.ht <= o.y + o.ht + 1;
        };
        std::vector<u32> drop;
        for (auto& o : g_cands) {
            if (o.kind != BUTTON || o.wd * o.ht >= 0.9f * 1136 * 639) continue;
            for (auto& i : g_cands) if (contains(o, i)) { drop.push_back(o.w); break; }
        }
        // full-screen catchers below the topmost system are "tap outside to close" layers
        u32 top = g_cands.empty() ? 0 : g_cands.front().sys;
        for (auto& o : g_cands) if (o.kind == BUTTON && o.wd * o.ht >= 0.3f * 1136 * 639 && o.sys != top) drop.push_back(o.w);
        g_cands.erase(std::remove_if(g_cands.begin(), g_cands.end(), [&](const Cand& c) {
            return std::find(drop.begin(), drop.end(), c.w) != drop.end();
        }), g_cands.end());
    }
    // Decorative buttons (portraits, tutorial arrows, preview panes, background catchers) have no listener (+0xe8)
    // and no script (+0xd0); real buttons do. Screens driven by a screen-level handler have none at all, so only
    // filter where listeners are in use.
    {
        auto acts = [](const Cand& c) { return mem::r32(c.w + 0xe8) != 0 || mem::r32(c.w + 0xd0) != 0; };
        std::vector<u32> sys_with;
        bool any = false;
        for (auto& c : g_cands)
            if (c.kind == BUTTON && acts(c)) { any = true; sys_with.push_back(c.sys); }
        u32 top = g_cands.empty() ? 0 : g_cands.front().sys;
        g_cands.erase(std::remove_if(g_cands.begin(), g_cands.end(), [&](const Cand& c) {
            if (c.kind != BUTTON || acts(c)) return false;
            bool sys_has = std::find(sys_with.begin(), sys_with.end(), c.sys) != sys_with.end();
            return sys_has || (any && c.sys != top);
        }), g_cands.end());
    }
    // invisible buttons laid over a reel (row backgrounds) would steal focus from the reel's own entries
    {
        std::vector<Cand> reels;
        for (auto& c : g_cands) if (c.kind != BUTTON) reels.push_back(c);
        g_cands.erase(std::remove_if(g_cands.begin(), g_cands.end(), [&](const Cand& b) {
            if (b.kind != BUTTON) return false;
            for (auto& r : reels)
                if (r.sys == b.sys && b.x >= r.x - 1 && b.y >= r.y - 1 && b.x + b.wd <= r.x + r.wd + 1 && b.y + b.ht <= r.y + r.ht + 1) return true;
            return false;
        }), g_cands.end());
    }
    if (g_verbose && stack != g_last_stack) {
        g_last_stack = stack;
        log_info("[menu] UI stack: %s(%zu targets)", stack.c_str(), g_cands.size());
        g_dump_in = 60;
    }
    if (g_verbose && g_dump_in > 0 && --g_dump_in == 0) dump_widgets();
}

// The world map draws He-Man's current location as a small custom-paint widget.
static bool map_marker(float* x, float* y) {
    u32 ui = cpu::call(s_uimain_get, {});
    if (!ui) return false;
    for (u32 p = mem::r32(ui + 0x24); p < mem::r32(ui + 0x28); p += 4) {
        u32 sys = mem::r32(p);
        if (!sys || sys_name(sys).rfind("MUWorldSelect", 0) != 0) continue;
        for (u32 q = mem::r32(sys + 0x34); q < mem::r32(sys + 0x38); q += 4) {
            u32 w = mem::r32(q);
            if (!w || mem::r32(w + 0x5c) != 29 || !mem::r8(w + 0x2c)) continue;
            float wd = mem::rf(w + 0x1c), ht = mem::rf(w + 0x20);
            if (wd > 48 || ht > 48) continue;
            *x = fcall(s_abs_x, w) + wd / 2;
            *y = fcall(s_abs_y, w) + ht / 2;
            return true;
        }
    }
    return false;
}

static const Cand* find(u32 w) {
    for (auto& c : g_cands) if (c.w == w) return &c;
    return nullptr;
}

// Console-style spatial navigation: start from the highlighted rect (a cell or tile, not the whole widget),
// prefer targets lined up with it (overlapping on the perpendicular axis), then the smallest edge gap.
// The top-left Back button of a screen: it carries the B glyph, so the cursor never needs to go there.
static bool is_back_button(const Cand& c) { return c.kind == BUTTON && c.x <= 60 && c.y <= 40 && c.wd <= 300 && c.ht <= 110; }
static bool is_top_bar(u32 sys) {
    const std::string& n = cached_name(sys);
    return n == "MUWorldSelectTop" || n == "MUStoreScreen.Top" || n == "LoreScreenTop";
}
static void move(Action a) {
    const Cand* cur = find(g_focus);
    if (!cur) return;
    // Select Adventure: the cursor stays on the adventure cards (B is Back, X is Reset)
    if (cur->kind == ICON_REEL && cached_name(cur->sys) == "MUCharacterSelect.Center") return;
    float ox = cur->x, oy = cur->y, ow = cur->wd, oh = cur->ht;
    if (g_focus_rect_valid) { ox = g_focus_rect[0]; oy = g_focus_rect[1]; ow = g_focus_rect[2]; oh = g_focus_rect[3]; }
    float ocx = ox + ow / 2, ocy = oy + oh / 2;
    const Cand* best = nullptr;
    float best_score = 1e30f;
    for (auto& c : g_cands) {
        if (c.w == g_focus) continue;
        // the map and the Store: the cursor stays off the top bar (B is Back, X is Challenges)
        if (is_top_bar(c.sys) || is_back_button(c)) continue;
        float ccx = c.x + c.wd / 2, ccy = c.y + c.ht / 2;
        bool horiz = (a == LEFT || a == RIGHT);
        float gap, overlap, perp;
        switch (a) {
        case RIGHT: if (ccx <= ocx + 1) continue; gap = c.x - (ox + ow); break;
        case LEFT:  if (ccx >= ocx - 1) continue; gap = ox - (c.x + c.wd); break;
        case DOWN:  if (ccy <= ocy + 1) continue; gap = c.y - (oy + oh); break;
        default:    if (ccy >= ocy - 1) continue; gap = oy - (c.y + c.ht); break;
        }
        // must actually lie beyond the current rect (a little overlap allowed)
        float slack = 0.5f * std::min(horiz ? ow : oh, horiz ? c.wd : c.ht);
        if (gap < -slack) continue;
        if (horiz) { overlap = std::min(oy + oh, c.y + c.ht) - std::max(oy, c.y); perp = std::fabs(ccy - ocy); }
        else { overlap = std::min(ox + ow, c.x + c.wd) - std::max(ox, c.x); perp = std::fabs(ccx - ocx); }
        float misalign = overlap > 0 ? 0 : -overlap;
        // how well the target lines up with the current row/column (1 = fully)
        float span = horiz ? std::min(oh, c.ht) : std::min(ow, c.wd);
        float frac = span > 0 ? std::clamp(overlap / span, 0.f, 1.f) : 0.f;
        float score = std::max(0.f, gap) + 3.0f * misalign + 400.0f * (1.0f - frac) + 0.15f * perp;
        if (score < best_score) { best_score = score; best = &c; }
    }
    if (best) g_focus = best->w;
}

// The level tile to start on: the first unlocked level not yet completed, else the last unlocked one.
// Each tile (MSCGroupIconReelCellEntry) holds its level's rank at +0xb0 and its unlocked flag at +0xb4.
static u32 greel_cell(u32 reel);
static int next_playable_entry(u32 reel) {
    u32 cell = greel_cell(reel);
    if (!cell) return -1;
    int i = 0, last_open = -1;
    for (u32 e = mem::r32(cell + 8); e < mem::r32(cell + 0xc); e += 8, i++) {
        u32 ent = mem::r32(e);
        if (!ent) continue;
        bool open = mem::r8(ent + 0xb4) != 0;
        int rank = (int)mem::r32(ent + 0xb0);
        if (g_verbose) log_info("[menu] level tile %d: level %d unlocked %d rank %d", i, (int)mem::r32(ent + 0xac), open, rank);
        if (!open) continue;
        last_open = i;
        if (rank <= 0) return i;
    }
    return last_open;
}

// ---- WGroupIconReel: model at +0xdc (groups vector at +0xc), selected group at +0x128, entries vector at cell+8
static u32 greel_group(u32 reel) { return mem::r32(reel + 0x128); }
static u32 greel_ngroups(u32 reel) { u32 m = mem::r32(reel + 0xdc); return m ? (mem::r32(m + 0x10) - mem::r32(m + 0xc)) / 8 : 0; }
static u32 greel_cell(u32 reel) {
    u32 m = mem::r32(reel + 0xdc);
    u32 g = greel_group(reel);
    if (!m || g >= greel_ngroups(reel)) return 0;
    return mem::r32(mem::r32(m + 0xc) + g * 8);
}
// Find entry rects with the entries' own containsPoint (vtable +0x10), in UISystem-local coordinates.
static void probe_entries(const Cand& c, bool force = false) {
    if (!force && c.w == g_entries_reel && greel_group(c.w) == g_entries_group && g_entries_age < 30) return;
    g_entries.clear();
    g_entries_reel = c.w;
    g_entries_group = greel_group(c.w);
    g_entries_age = 0;
    u32 cell = greel_cell(c.w);
    if (g_verbose) log_info("[menu] probe reel %08x group=%u/%u cell=%08x sys=%08x", c.w, greel_group(c.w), greel_ngroups(c.w), cell, c.sys);
    if (!cell) return;
    // reel-local coordinates are relative to the owning UISystem's absolute position (as in onPressed)
    float ox = fcall(s_sys_abs_x, c.sys);
    float oy = fcall(s_sys_abs_y, c.sys);
    u32 eb = mem::r32(cell + 8), ee = mem::r32(cell + 0xc);
    for (u32 e = eb; e < ee; e += 8) {
        u32 ent = mem::r32(e);
        if (!ent) continue;
        u32 fn = mem::r32(mem::r32(ent) + 0x10);
        if (g_verbose) { u32 o = 0; const char* vn = elf::object_for(mem::r32(ent), &o); u32 lo = 0; const char* ln = elf::object_for(mem::r32(mem::r32(c.w + 0xe8)), &lo);
            log_info("[menu]   ent %08x %s+%x listener %s", ent, vn ? vn : "?", o, ln ? ln : "?"); }
        auto hit = [&](float ax, float ay) {
            mem::wf(s_probe_point, ax - ox);
            mem::wf(s_probe_point + 4, ay - oy);
            return (cpu::call(fn, {ent, s_probe_point}) & 0xFF) != 0;
        };
        bool found = false;
        float fx = 0, fy = 0;
        for (float yy = c.y + 4; yy < c.y + c.ht && !found; yy += 16)
            for (float xx = c.x + 4; xx < c.x + c.wd && !found; xx += 16)
                if (hit(xx, yy)) { found = true; fx = xx; fy = yy; }
        if (!found) { g_entries.push_back({-1, -1, 0, 0}); continue; }
        auto edge = [&](float in, float out, bool horiz) {
            for (int i = 0; i < 8; i++) {
                float mid = (in + out) / 2;
                if (horiz ? hit(mid, fy) : hit(fx, mid)) in = mid; else out = mid;
            }
            return in;
        };
        float l = edge(fx, c.x - 1, true), r = edge(fx, c.x + c.wd + 1, true);
        float t = edge(fy, c.y - 1, false), b = edge(fy, c.y + c.ht + 1, false);
        // a level tile's rect grows around its centre with its eased scale (+0xa0); store it at the focused
        // size so the cursor and A glyph stay put while the tile grows or shrinks
        static u32 tile_vt = elf::sym("_ZTV25MSCGroupIconReelCellEntry");
        float sc = tile_vt && mem::r32(ent) == tile_vt + 8 ? mem::rf(ent + 0xa0) : 1.f;
        if (sc > 0.5f && sc < 2.f && tile_vt && mem::r32(ent) == tile_vt + 8) {
            float k = TILE_FOCUS_SCALE / sc, cx = (l + r) / 2, cy = (t + b) / 2;
            l = cx - (cx - l) * k; r = cx + (r - cx) * k; t = cy - (cy - t) * k; b = cy + (b - cy) * k;
        }
        g_entries.push_back({l, t, r - l, b - t});
    }
    if (g_verbose) for (auto& e : g_entries) log_info("[menu]   entry %.0f,%.0f %.0fx%.0f", e.x, e.y, e.w, e.h);
}

// ---- WTabbedGridPanel (store): model at +0xd8; model: tab-bar height +0x10, active grid +0x14, grids vector +0x20.
// grid: cell size +0/+4 (defaults +8/+0xc), selected +0x10, columns +0x14, offset +0x1c/+0x20, custom offset
// +0x24/+0x28, scroller +0x34, cells vector +0x3c; cell offset +8/+0xc. Points are UISystem-relative.
static bool g_grid_tabs = false;  // focus is on the tab row
static int g_cell = 0, g_tab = 0;
static u32 g_grid_widget = 0;
static bool g_cell_moved = false;  // the cursor went to g_cell and the game has yet to select it; else a tap may select
struct GridInfo { u32 model = 0, grid = 0; int ngrids = 0, active = -1, ncells = 0, cols = 1; float sx = 0, sy = 0, tabh = 0; };
static bool grid_info(const Cand& c, GridInfo& g) {
    g.model = mem::r32(c.w + 0xd8);
    if (!g.model) return false;
    g.ngrids = (int)((mem::r32(g.model + 0x24) - mem::r32(g.model + 0x20)) / 8);
    g.active = (int)mem::r32(g.model + 0x14);
    g.tabh = mem::rf(g.model + 0x10);
    g.sx = fcall(s_sys_abs_x, c.sys);
    g.sy = fcall(s_sys_abs_y, c.sys);
    if (g.active >= 0 && g.active < g.ngrids) g.grid = mem::r32(mem::r32(g.model + 0x20) + g.active * 8);
    if (g.grid) {
        g.ncells = (int)((mem::r32(g.grid + 0x40) - mem::r32(g.grid + 0x3c)) / 8);
        g.cols = std::max(1, (int)mem::r32(g.grid + 0x14));
    }
    return true;
}
static float grid_scroll(const GridInfo& g) { u32 sc = mem::r32(g.grid + 0x34); return sc ? fcall(s_scroll_get, sc) : 0.f; }
static bool cell_rect(const GridInfo& g, int i, float r[4]) {
    if (!g.grid || i < 0 || i >= g.ncells) return false;
    u32 cell = mem::r32(mem::r32(g.grid + 0x3c) + i * 8);
    if (!cell) return false;
    float cw = mem::rf(g.grid), ch = mem::rf(g.grid + 4);
    if (cw <= 0) cw = mem::rf(g.grid + 8);
    if (ch <= 0) ch = mem::rf(g.grid + 0xc);
    r[0] = g.sx + mem::rf(g.grid + 0x1c) + mem::rf(g.grid + 0x24) + mem::rf(cell + 8);
    r[1] = g.sy + mem::rf(g.grid + 0x20) + mem::rf(g.grid + 0x28) + mem::rf(cell + 0xc) - grid_scroll(g);
    r[2] = cw;
    r[3] = ch;
    return cw > 0 && ch > 0;
}
static void tab_rect(const Cand& c, const GridInfo& g, int t, float r[4]) {
    float w = c.wd / std::max(1, g.ngrids);
    r[0] = c.x + t * w; r[1] = c.y; r[2] = w; r[3] = g.tabh > 0 ? g.tabh : 60;
}
// scroll the active grid (with the game's own scroller) so cell i is fully inside the panel
static void grid_reveal(const Cand& c, const GridInfo& g, int i) {
    float r[4];
    if (!cell_rect(g, i, r)) return;
    float top = c.y + g.tabh, bottom = c.y + c.ht;
    float s = grid_scroll(g), ns = s;
    if (r[1] < top) ns = s - (top - r[1]);
    else if (r[1] + r[3] > bottom) ns = s + (r[1] + r[3] - bottom);
    if (ns < 0) ns = 0;
    if (ns != s) { u32 b; memcpy(&b, &ns, 4); cpu::call(s_grid_set_scroll, {g.grid, b}); }
}
// returns true if the action was handled inside the grid
static bool grid_action(const Cand& c, Action a, float* press_x, float* press_y) {
    GridInfo g;
    if (!grid_info(c, g)) return false;
    if (a == ACCEPT) {
        float r[4];
        if (g_grid_tabs) tab_rect(c, g, g_tab, r);
        else if (!cell_rect(g, g_cell, r)) return false;
        *press_x = r[0] + r[2] / 2;
        *press_y = r[1] + r[3] / 2;
        return true;
    }
    if (g_grid_tabs) {
        if (a == LEFT && g_tab > 0) { g_tab--; return true; }
        if (a == RIGHT && g_tab < g.ngrids - 1) { g_tab++; return true; }
        if (a == DOWN && g.ncells > 0) { g_grid_tabs = false; g_cell = std::min(g_cell, g.ncells - 1); grid_reveal(c, g, g_cell); return true; }
        return false;  // up / past the ends: leave the widget
    }
    int col = g_cell % g.cols;
    int next = -1;
    if (a == LEFT && col > 0) next = g_cell - 1;
    if (a == RIGHT && col < g.cols - 1 && g_cell + 1 < g.ncells) next = g_cell + 1;
    if (a == DOWN && g_cell + g.cols < g.ncells) next = g_cell + g.cols;
    if (a == UP) {
        if (g_cell - g.cols >= 0) next = g_cell - g.cols;
        // (the tabs are switched with LB / RB, not by moving onto them)
    }
    if (next < 0) return false;
    g_cell = next;
    g_cell_moved = true;
    grid_reveal(c, g, g_cell);
    return true;
}

// ---- WListBox: model +0xd4 (rows vector at +0xc), scroll position +0xec, Scroller at +0x12c
// (Scroller: offset +0x20, min +4, max +8, momentum +0x24, target +0x2c, easing flag +0x33).
// Row r sits at (visible-region top) + r * rowHeight + scrollPos, as in WListBox::getRowAtPoint.
static bool list_scroll_only(const Cand& c) {
    const std::string& n = cached_name(c.sys);
    return n.find("Challenge") != std::string::npos || n.find("Summary") != std::string::npos;
}
static int list_rows(u32 w) { u32 m = mem::r32(w + 0xd4); return m ? (int)((mem::r32(m + 0x10) - mem::r32(m + 0xc)) / 8) : 0; }
struct ListGeo { float top = -1, bot = -1, rh = 0, pos = 0; };
static bool list_geo(const Cand& c, ListGeo& g) {
    if (!s_lb_row_h || !s_lb_row_at) return false;
    g.rh = fcall(s_lb_row_h, c.w);
    g.pos = mem::rf(c.w + 0xec);
    if (g.rh <= 1) return false;
    // the visible region (the list's own hit test answers -1 outside it); it does not move, so probe it once
    static u32 cached_w = 0;
    static float cached_top = -1, cached_bot = -1;
    if (cached_w != c.w) {
        cached_w = c.w;
        cached_top = cached_bot = -1;
        float cx = c.x + c.wd / 2;
        for (float y = c.y; y <= c.y + c.ht; y += 2) {
            mem::wf(s_probe_point, cx);
            mem::wf(s_probe_point + 4, y);
            if ((int)cpu::call(s_lb_row_at, {c.w, s_probe_point}) == -1) { if (cached_top >= 0) break; continue; }
            if (cached_top < 0) cached_top = y;
            cached_bot = y;
        }
        if (g_verbose) log_info("[menu] list %08x rows %d rowh %.1f visible %.0f..%.0f", c.w, list_rows(c.w), g.rh, cached_top, cached_bot);
    }
    g.top = cached_top;
    g.bot = cached_bot;
    return g.top >= 0;
}
// move the list (through its Scroller) by d UI units towards later rows; eased = let the scroller glide there
static void list_scroll(const Cand& c, float d, bool eased) {
    u32 sc = mem::r32(c.w + 0x12c);
    if (!sc || d == 0) return;
    float lo = std::min(mem::rf(sc + 4), mem::rf(sc + 8)), hi = std::max(mem::rf(sc + 4), mem::rf(sc + 8));
    if (eased) {
        float t = std::clamp(mem::rf(mem::r8(sc + 0x33) ? sc + 0x2c : sc + 0x20) + d, lo, hi);
        u32 b;
        memcpy(&b, &t, 4);
        cpu::call(s_scroll_goto, {sc, b, 0});
        return;
    }
    float t = std::clamp(mem::rf(sc + 0x20) + d, lo, hi);  // (a larger offset shows later rows)
    mem::wf(sc + 0x20, t);
    mem::wf(sc + 0x2c, t);
    mem::wf(sc + 0x24, 0);
    mem::w8(sc + 0x33, 0);
}
// scroll so row r is fully inside the visible region
static void list_reveal(const Cand& c, const ListGeo& g, int r) {
    float vis = g.bot - g.top;
    float top = g.top + r * g.rh + g.pos;
    if (top < g.top) list_scroll(c, top - g.top, true);
    else if (top + g.rh > g.top + vis) list_scroll(c, top + g.rh - (g.top + vis), true);
}

// ---- finishing the game unlocks the store's two money-only extras: the Lore Finder (with He-Man) and the
// Gem Doubler (with She-Ra), given the way a purchase gives them (GameDataManager::giveNonConsumable...).
// The last world (Grayskull Interior) is levels 24-26; 26 is flagged last-of-world and leads on to 31, a level in
// no world: clearing either counts as finishing the game.
static int g_after_final = -1;
static int final_level_id(u32 gdm) {
    static int cached = -2;
    if (cached != -2) return cached;
    cached = -1;
    for (int w = 0; w < 24; w++) {
        int first = (int)cpu::call(s_next_level_of_world, {gdm, (u32)w, 0xFFFFFFFFu});
        if (first < 0) continue;
        int id = first;
        for (int guard = 0; guard < 64 && !(cpu::call(s_is_last_of_world, {gdm, (u32)id}) & 0xFF); guard++) {
            int n = (int)cpu::call(s_next_level_of_world, {gdm, (u32)w, (u32)id});
            if (n < 0 || n == id) break;
            id = n;
        }
        if (g_verbose) log_info("[unlock] world %d: levels %d..%d (last rank %d)", w, first, id, (int)cpu::call(s_rank_for_level, {gdm, (u32)id}));
        cached = id;
        int after = (int)cpu::call(s_next_level_of_world, {gdm, (u32)w, (u32)id});
        g_after_final = after >= 0 ? after : -1;
    }
    return cached;
}
static void check_completion_unlock() {
    static int tick = 0;
    static bool seen = false;
    if (++tick % 20) return;
    if (!s_gdm_get || !s_cur_level_id || !s_next_level_of_world || !s_is_last_of_world || !s_give_item) return;
    u32 ui = cpu::call(s_uimain_get, {});
    if (!ui) return;
    bool summary = false, map = false;
    for (u32 p = mem::r32(ui + 0x24); p < mem::r32(ui + 0x28); p += 4) {
        u32 sys = mem::r32(p);
        if (!sys || !mem::r8(sys + 0xad)) continue;
        const std::string& n = cached_name(sys);
        if (n == "missionCompleteScreenCenter") summary = true;
        if (n == "MUWorldSelectCenterButtons") map = true;
    }
    u32 gdm = cpu::call(s_gdm_get, {});
    if (!gdm) return;
    if (map && g_verbose) final_level_id(gdm);  // (logs the level layout once)
    if (!summary) { seen = false; return; }
    if (seen) return;
    seen = true;
    int lvl = (int)cpu::call(s_cur_level_id, {gdm}), fin = final_level_id(gdm);
    u32 hero = mem::r32(gdm + 0xa4);  // GameDataManager::CharacterType: 1 He-Man, 2 She-Ra
    log_info("[unlock] level %d complete (final level %d / %d, hero %u)", lvl, fin, g_after_final, hero);
    if (lvl < 0 || (lvl != fin && lvl != g_after_final)) return;
    u32 pid = hero == 1 ? s_pid_lore_finder : hero == 2 ? s_pid_gem_doubler : 0;
    u32 id = pid ? mem::r32(pid) : 0;
    if (!id) return;
    cpu::call(s_give_item, {gdm, id});
    // That only fills the list both heroes share, and leaves the game running on that list alone (no extra, no bought
    // moves) until Select Adventure copies it over. Put the item in this hero's own inventory now, and sync that last.
    static u32 get = elf::sym("_ZN15GameDataManager18getPlayerInventoryEv"), add = elf::sym("_ZN9Inventory8forceAddEiiih"),
               has = elf::sym("_ZN9Inventory15getAmountOfItemEii"), sync = elf::sym("_ZN15GameDataManager33synchProfileInventoryWithSaveFileEh"),
               drop = elf::sym("_ZN5boost6detail12shared_countD1Ev"), sp = mem::static_alloc(8);
    if (get && add && has && sync && drop) {
        u32 item = hero == 1 ? 27 : 28;  // ITEMS.datatable: ITEM_LORE_FINDER, ITEM_GEM_DOUBLER
        cpu::call(get, {sp, gdm});
        if (u32 inv = mem::r32(sp); inv && (int)cpu::call(has, {inv, 0, item}) <= 0) cpu::call(add, {inv, 0, item, 1, 0});
        cpu::call(drop, {sp + 4});
        cpu::call(sync, {gdm, 1});
    }
    log_info("[unlock] finished the game: %s unlocked", hero == 1 ? "Lore Finder" : "Gem Doubler");
}

// Opacity of the in-level HUD art (game_hud_normal_top): its widgets fade in together when a level starts
// (Widget +0x6c fade state 1 = out / 2 = in, +0x70 progress, alpha = sin(progress * pi/2)).
// The game's pad object keeps raw pointers to its HUD buttons after the HUD layer is torn down (level end,
// summary): only touch a widget that is still listed in a live UI system.
bool tip_panel(float r[4]) {
    u32 ui = cpu::call(s_uimain_get, {});
    if (!ui) return false;
    for (u32 p = mem::r32(ui + 0x24); p < mem::r32(ui + 0x28); p += 4) {
        u32 sys = mem::r32(p);
        if (!sys || !mem::r8(sys + 0xad) || sys_name(sys) != "tutorial_dlg") continue;
        float best = 0;  // its background is its largest part
        for (u32 q = mem::r32(sys + 0x34); q < mem::r32(sys + 0x38); q += 4) {
            u32 w = mem::r32(q);
            if (!w || !mem::r8(w + 0x2c)) continue;
            float wd = mem::rf(w + 0x1c), ht = mem::rf(w + 0x20);
            if (wd * ht <= best) continue;
            best = wd * ht;
            r[0] = fcall(s_abs_x, w); r[1] = fcall(s_abs_y, w); r[2] = wd; r[3] = ht;
        }
        return best > 0;
    }
    return false;
}
bool widget_live(u32 w) {
    if (!w) return false;
    u32 ui = s_uimain_get ? cpu::call(s_uimain_get, {}) : 0;
    if (!ui) return false;
    for (u32 p = mem::r32(ui + 0x24); p < mem::r32(ui + 0x28); p += 4) {
        u32 sys = mem::r32(p);
        if (!sys) continue;
        for (u32 q = mem::r32(sys + 0x34); q < mem::r32(sys + 0x38); q += 4)
            if (mem::r32(q) == w) return true;
    }
    return false;
}

float hud_alpha() {
    u32 ui = s_uimain_get ? cpu::call(s_uimain_get, {}) : 0;
    if (!ui) return 1.f;
    for (u32 p = mem::r32(ui + 0x24); p < mem::r32(ui + 0x28); p += 4) {
        u32 sys = mem::r32(p);
        if (!sys || sys_name(sys) != "game_hud_normal_top") continue;
        if (!mem::r8(sys + 0xad)) return 0.f;
        float a = 1.f;
        for (u32 q = mem::r32(sys + 0x34); q < mem::r32(sys + 0x38); q += 4) {
            u32 w = mem::r32(q);
            if (!w || !mem::r8(w + 0x2c)) continue;
            u32 st = mem::r32(w + 0x6c);
            float pr = std::clamp(mem::rf(w + 0x70), 0.f, 1.f);
            if (st == 2) a = std::min(a, std::sin(pr * 1.5707963f));
            else if (st == 1) a = std::min(a, std::cos(pr * 1.5707963f));
        }
        return a;
    }
    return 0.f;  // the HUD layer isn't up yet
}
static void build_glyphs();
static bool title_options_button(float r[4], float* alpha = nullptr);
// Select Adventure's RESET button: the text button in its top bar
static const Cand* reset_button() {
    for (auto& c : g_cands)
        if (c.kind == BUTTON && c.cls == 2 && cached_name(c.sys) == "MUCharacterSelect.Top") return &c;
    return nullptr;
}
// The map's CHALLENGES (trophy) button: the right-hand button in its top bar
static const Cand* challenges_button() {
    for (auto& c : g_cands)
        if (c.kind == BUTTON && c.x > 568 && cached_name(c.sys) == "MUWorldSelectTop") return &c;
    return nullptr;
}
// The topmost system is a modal dialog with exactly two buttons side by side: X (cancel, left) and check (right).
static void two_button_dialog(const Cand** cancel, const Cand** ok) {
    *cancel = *ok = nullptr;
    if (g_cands.empty() || !mem::r8(g_cands.front().sys + 0x7c)) return;
    std::vector<const Cand*> bs;
    for (auto& c : g_cands) if (c.sys == g_cands.front().sys && c.kind == BUTTON) bs.push_back(&c);
    if (bs.size() != 2 || std::fabs((bs[0]->y + bs[0]->ht / 2) - (bs[1]->y + bs[1]->ht / 2)) >= 24) return;
    bool left0 = bs[0]->x < bs[1]->x;
    *cancel = left0 ? bs[0] : bs[1];
    *ok = left0 ? bs[1] : bs[0];
}
bool cancel_dialog(bool down) {
    if (!g_dialog_up) return false;
    if (down) push(CANCEL);
    return true;
}

static bool comic_skip_button(float r[4], float* alpha);

void on_frame() {
    if (!s_uimain_get) return;
    patch_strings();
    patch_music_strings();
    g_entries_age++;
    if (g_release_in > 0 && --g_release_in == 0) {
        u32 ui = cpu::call(s_uimain_get, {});
        if (ui) cpu::call(s_uimain_released, {ui, 0, s_point, 0, 0});
    }
    // During live gameplay the in-game HUD / touch pad layers belong to the hero, not to menu navigation;
    // any other UI on screen (pause, summary, dialogs) is navigable.
    g_skip_hud = gamepad::ticks_since_gameplay() < 3;
    watch_title_and_options();
    gamepad::title_theme_tick();
    collect();
    check_completion_unlock();
    bool nav = !g_cands.empty();
    // A two-button dialog on top (exit question, purchase, revive): no cursor; A presses its check button and
    // B its X button, as the glyphs on them say
    const Cand *dlg_cancel = nullptr, *dlg_ok = nullptr;
    two_button_dialog(&dlg_cancel, &dlg_ok);
    g_dialog_up = dlg_ok != nullptr;
    if (dlg_ok) { g_focus = dlg_ok->w; g_focus_auto = false; }
    std::deque<Action> acts;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        acts.swap(g_actions);
    }
    auto press_at = [](float px, float py) {
        mem::wf(s_point, px);
        mem::wf(s_point + 4, py);
        u32 ui = cpu::call(s_uimain_get, {});
        if (ui) {
            cpu::call(s_uimain_pressed, {ui, 0, s_point, 0, 0});
            g_release_in = 3;
        }
    };
    // X on the title screen presses its Options (gear) button (the title has no other navigable targets)
    for (auto it = acts.begin(); it != acts.end();) {
        if (*it != OPTIONS) { ++it; continue; }
        it = acts.erase(it);
        float r[4];
        if (g_release_in == 0 && title_options_button(r)) {
            if (g_verbose) log_info("[menu] X: options");
            press_at(r[0] + r[2] / 2, r[1] + r[3] / 2);
        } else if (const Cand* rc = reset_button(); rc && g_release_in == 0 && !dlg_ok) {
            // Select Adventure: X presses RESET (the game asks before wiping the adventure)
            if (g_verbose) log_info("[menu] X: reset");
            press_at(rc->x + rc->wd / 2, rc->y + rc->ht / 2);
        } else if (const Cand* cc = challenges_button(); cc && g_release_in == 0 && !dlg_ok) {
            if (g_verbose) log_info("[menu] X: challenges");
            press_at(cc->x + cc->wd / 2, cc->y + cc->ht / 2);
        }
    }
    // Start on a comic page: the game's own skip, as its SKIP button does it (MUCutsceneManager::triggerInput(1))
    for (auto it = acts.begin(); it != acts.end();) {
        if (*it != SKIP) { ++it; continue; }
        it = acts.erase(it);
        if (float r[4]; !comic_skip_button(r, nullptr)) {
            // pause screen: Start again resumes (its first text button)
            const Cand* res = nullptr;
            if (nav)
                for (auto& c : g_cands)
                    if (c.cls == 2 && cached_name(c.sys) == "pause_menu_center_buttons" && (!res || c.y < res->y)) res = &c;
            if (res && res->sys == g_cands_top_text() && g_release_in == 0) {
                if (g_verbose) log_info("[menu] Start: resume");
                press_at(res->x + res->wd / 2, res->y + res->ht / 2);
            }
            continue;
        }
        static u32 ctx_get = elf::sym("_ZN15GameplayContext3getEv"), mgr_get = elf::sym("_ZN15GameplayContext18getCutsceneManagerEv"),
                   trigger = elf::sym("_ZN17MUCutsceneManager12triggerInputEh");
        u32 ctx = ctx_get ? cpu::call(ctx_get, {}) : 0, mgr = ctx && mgr_get ? cpu::call(mgr_get, {ctx}) : 0;
        if (mgr && trigger) {
            cpu::call(trigger, {mgr, 1});
            if (g_verbose) log_info("[menu] Start: comic skipped");
        }
    }
    if (!nav) {
        g_focus_visible = false;
        g_focus_rect_valid = false;
        g_blocking_menu = false;
        g_scroll_list = false;
        build_glyphs();
        return;
    }
    if (!find(g_focus) || g_focus_auto) {
        g_focus_auto = true;
        // default focus: a full-screen "tap anywhere" button if present, else the widget nearest the centre
        u32 top = g_cands.front().sys;
        float best = 1e30f;
        for (auto& c : g_cands)
            if (c.sys == top && c.kind == BUTTON && c.wd * c.ht >= 0.9f * 1136 * 639) { g_focus = c.w; best = -1; break; }
        // a screen's main content (adventure carousel, level rows, store grid) beats text buttons in a top bar
        // (RESET on Select Adventure); a modal dialog's buttons still win
        {
            const Cand* content = nullptr;
            bool modal_text = false;
            for (auto& c : g_cands) {
                if (c.kind != BUTTON && !content) content = &c;
                if (c.cls == 2 && mem::r8(c.sys + 0x7c)) modal_text = true;
            }
            if (content && !modal_text) { g_focus = content->w; best = -1; }
        }
        // dialog actions (OK / Next / Continue) are text buttons: prefer those, in the top system if it has any,
        // else anywhere on the screen (the pause menu keeps its buttons below a top bar with only an icon)
        bool has_text = false;
        for (auto& c : g_cands) if (c.sys == top && c.cls == 2) has_text = true;
        if (!has_text)
            for (auto& c : g_cands)
                if (c.cls == 2) { has_text = true; top = c.sys; break; }
        // a vertical list of text buttons (RESUME / CHALLENGES / MENU): start on the first one
        if (best >= 0 && has_text) {
            const Cand* first = nullptr;
            bool column = true;
            int n = 0;
            for (auto& c : g_cands) {
                if (c.sys != top || c.cls != 2) continue;
                n++;
                if (first && std::fabs((c.x + c.wd / 2) - (first->x + first->wd / 2)) > 8) column = false;
                if (!first || c.y < first->y) first = &c;
            }
            if (column && n >= 2 && first) { g_focus = first->w; best = -1; }
        }
        // level complete: start on NEXT (the rightmost of MENU / REPLAY / NEXT)
        if (best >= 0) {
            const Cand* next = nullptr;
            for (auto& c : g_cands)
                if (c.cls == 2 && cached_name(c.sys).find("missionCompleteScreenCenter") != std::string::npos && (!next || c.x > next->x)) next = &c;
            if (next) { g_focus = next->w; best = -1; }
        }
        // no dialog action on top: a screen's main content (carousel, level rows, store grid) beats the
        // top bar's Back button, even when the content lives in a lower UI system
        if (best >= 0 && !has_text)
            for (auto& c : g_cands)
                if (c.kind != BUTTON) { g_focus = c.w; best = -1; break; }
        // world map: start on the world where He-Man's location marker sits, not the (locked) one in the middle
        float fx = 568, fy = 320;
        map_marker(&fx, &fy);
        // world map: start on the world holding the next level to play (the game's "latest world achieved")
        if (cached_name(top) == "MUWorldSelectCenterButtons" && s_gdm_get && s_latest_world) {
            // world icon centres on the map, in the game's world order (Dungeons .. Grayskull Interior)
            static const float WORLD_POS[7][2] = {{188, 349}, {300, 230}, {429, 359}, {726, 189}, {698, 343}, {878, 285}, {919, 468}};
            u32 gdm = cpu::call(s_gdm_get, {});
            int lw = gdm ? (int)cpu::call(s_latest_world, {gdm}) : -1;
            if (lw >= 0 && lw < 7) { fx = WORLD_POS[lw][0]; fy = WORLD_POS[lw][1]; }
        }
        for (auto& c : g_cands) {
            if (best < 0) break;
            if (c.sys != top) continue;
            if (has_text && c.cls != 2) continue;
            float dx = c.x + c.wd / 2 - fx, dy = c.y + c.ht / 2 - fy;
            float d = dx * dx + dy * dy;
            if (d < best) { best = d; g_focus = c.w; }
        }
    }
    for (Action a : acts) {
        if (a == TAB_PREV || a == TAB_NEXT) {
            // LB / RB step through the Store's tabs, pressing the tab like a tap would
            for (auto& c : g_cands) {
                GridInfo g;
                if (c.kind != GRID || !grid_info(c, g) || g.ngrids < 2 || g_release_in != 0) continue;
                int t = (std::max(0, g.active) + (a == TAB_NEXT ? 1 : -1) + g.ngrids) % g.ngrids;  // wraps
                float r[4];
                tab_rect(c, g, t, r);
                press_at(r[0] + r[2] / 2, r[1] + r[3] / 2);
                g_focus = c.w;
                g_focus_auto = false;
                g_grid_tabs = false;
                g_tab = t;
                g_cell = 0;
                g_cell_moved = true;
                g_grid_widget = c.w;
                break;
            }
            continue;
        }
        if (a == CANCEL) {
            if (dlg_cancel && g_release_in == 0) {
                if (g_verbose) log_info("[menu] B: dialog cancel");
                press_at(dlg_cancel->x + dlg_cancel->wd / 2, dlg_cancel->y + dlg_cancel->ht / 2);
            }
            continue;
        }
        if (dlg_ok && a != ACCEPT) continue;  // nothing to move between
        if (a == ACCEPT && g_orko_active) continue;  // A casts Orko's spell (gamepad.cpp)
        if (a == ACCEPT) {
            const Cand* c = find(g_focus);
            if (c && is_top_bar(c->sys)) continue;  // the screen is still sliding in
            if (c && g_release_in == 0) {
                float px = c->x + c->wd / 2, py = c->y + c->ht / 2;
                GridInfo gi;
                bool grid_sel = c->kind == GRID && grid_info(*c, gi) && gi.grid && (int)mem::r32(gi.grid + 0x10) == g_cell;
                if (c->kind == GRID && !g_grid_tabs && grid_sel) {
                    // the item is already selected by moving onto it: A goes on to the BUY / UNLOCK button
                    const Cand* buy = nullptr;
                    for (auto& o : g_cands)
                        if (o.kind == BUTTON && o.x > c->x + c->wd && (!buy || o.y > buy->y)) buy = &o;
                    if (buy) { g_focus = buy->w; g_focus_auto = false; continue; }
                }
                if (c->kind == GRID) grid_action(*c, ACCEPT, &px, &py);
                if (c->kind == LIST) {
                    ListGeo g;
                    if (list_scroll_only(*c) || !list_geo(*c, g)) continue;  // read-only lists have nothing to press
                    py = g.top + g_row * g.rh + g.pos + g.rh / 2;
                }
                if (c->kind == GROUP_REEL) {
                    probe_entries(*c);
                    if (g_entry < (int)g_entries.size() && g_entries[g_entry].w > 0) {
                        auto& e = g_entries[g_entry];
                        px = e.x + e.w / 2;
                        py = e.y + e.h / 2;
                    }
                }
                if (g_verbose) log_info("[menu] accept w=%08x cls=%d at %.0f,%.0f (%zu targets)", c->w, c->cls, px, py, g_cands.size());
                mem::wf(s_point, px);
                mem::wf(s_point + 4, py);
                u32 ui = cpu::call(s_uimain_get, {});
                if (ui) {
                    cpu::call(s_uimain_pressed, {ui, 0, s_point, 0, 0});
                    g_release_in = 3;
                }
            }
        } else {
            g_focus_auto = false;
            const Cand* c = find(g_focus);
            bool consumed = false;
            if (c && c->kind == GRID) {
                float dx, dy;
                consumed = grid_action(*c, a, &dx, &dy);
            } else if (c && c->kind == ICON_REEL && (a == LEFT || a == RIGHT)) {
                int idx = (int)mem::r32(c->w + 0x10c) + (a == RIGHT ? 1 : -1);
                idx = (int)cpu::call(s_reel_bounds, {c->w, (u32)idx});
                cpu::call(s_reel_select, {c->w, (u32)idx});
                consumed = true;
            } else if (c && c->kind == LIST && (a == UP || a == DOWN)) {
                if (list_scroll_only(*c)) consumed = true;  // the d-pad / stick scroll it smoothly (below)
                else {
                    int n = list_rows(c->w), nr = g_row + (a == DOWN ? 1 : -1);
                    if (nr >= 0 && nr < n) { g_row = nr; consumed = true; }
                }
            } else if (c && c->kind == GROUP_REEL && (a == LEFT || a == RIGHT)) {
                probe_entries(*c);
                int n = (int)g_entries.size();
                int step = a == RIGHT ? 1 : -1;
                int ne = g_entry + step;
                while (ne >= 0 && ne < n && g_entries[ne].w <= 0) ne += step;
                if (ne >= 0 && ne < n) { g_entry = ne; consumed = true; }
                else {
                    int g = (int)greel_group(c->w) + step;
                    if (g >= 0 && g < (int)greel_ngroups(c->w)) {
                        cpu::call(s_greel_select, {c->w, (u32)g});
                        g_entry = a == RIGHT ? 0 : 99;
                        g_entry_paged = true;
                        g_entries_age = 1000;  // re-probe once the page has moved
                        consumed = true;
                    }
                }
            }
            if (!consumed) { u32 before = g_focus; move(a); if (g_focus != before) g_entry = 0; }
        }
    }
    bool hide_box = false;
    if (const Cand* c = find(g_focus)) {
        g_focus_rect[0] = c->x; g_focus_rect[1] = c->y; g_focus_rect[2] = c->wd; g_focus_rect[3] = c->ht;
        if (c->kind == GRID) {
            GridInfo g;
            if (c->w != g_grid_widget) {
                // entering the grid: start on the game's selected item, else the first one
                g_grid_widget = c->w;
                g_grid_tabs = false;
                g_cell = 0;
                if (grid_info(*c, g) && g.grid) { int sel = (int)mem::r32(g.grid + 0x10); if (sel >= 0) g_cell = sel; }
            }
            if (grid_info(*c, g)) {
                float r[4];
                // an item or tab tapped on the screen: the cursor goes there instead of pulling the selection back
                if (int sel = g.grid ? (int)mem::r32(g.grid + 0x10) : -1; sel >= 0) {
                    if (sel == g_cell) { if (g_release_in == 0) g_cell_moved = false; }
                    else if (!g_cell_moved) g_cell = sel;
                }
                if (g.ncells > 0 && g_cell >= g.ncells) g_cell = g.ncells - 1;
                if (g_grid_tabs) { tab_rect(*c, g, g_tab, r); memcpy(g_focus_rect, r, sizeof r); }
                else if (cell_rect(g, g_cell, r)) {
                    memcpy(g_focus_rect, r, sizeof r);
                    // select the item under the cursor the way a tap does, so the game's own green
                    // highlight and description follow the stick; no extra focus box is drawn there
                    // (until an item is selected at all: then ours is the only cursor)
                    hide_box = g.grid && (int)mem::r32(g.grid + 0x10) >= 0;
                    // (not while nothing is selected: the store tutorial clears the selection and waits for the
                    // player to pick the item, so there A picks it)
                    int sel = g.grid ? (int)mem::r32(g.grid + 0x10) : -1;
                    if (sel >= 0 && sel != g_cell && g_release_in == 0 && !cpu::call(s_in_transition, {c->sys})) {
                        mem::wf(s_point, r[0] + r[2] / 2);
                        mem::wf(s_point + 4, r[1] + r[3] / 2);
                        if (u32 ui = cpu::call(s_uimain_get, {})) {
                            cpu::call(s_uimain_pressed, {ui, 0, s_point, 0, 0});
                            g_release_in = 3;
                        }
                    }
                }
            }
        } else {
            g_grid_widget = 0;
        }
        bool scroll_list = false;
        if (c->kind == LIST) {
            if (c->w != g_list_widget) {
                g_list_widget = c->w;
                int sel = (int)mem::r32(c->w + 0x110);
                g_row = sel >= 0 && sel < list_rows(c->w) ? sel : 0;
            }
            if (list_scroll_only(*c)) {
                // read-only list (Challenges, Summary tabs): scroll it; analog stick speed follows the tilt
                scroll_list = true;
                hide_box = true;
                float sy = g_stick_y, v = 0;
                if (std::fabs(sy) > 0.2f) v = (sy < 0 ? -1.f : 1.f) * std::pow((std::fabs(sy) - 0.2f) / 0.8f, 1.5f) * 1500.f;
                if (g_dpad_vert) v = g_dpad_vert * 650.f;
                if (v != 0) list_scroll(*c, v / 60.f, false);
            } else if (ListGeo g; list_geo(*c, g)) {
                int n = list_rows(c->w);
                if (g_row >= n) g_row = std::max(0, n - 1);
                list_reveal(*c, g, g_row);
                g_focus_rect[1] = g.top + g_row * g.rh + g.pos;
                g_focus_rect[3] = g.rh;
            }
        } else {
            g_list_widget = 0;
        }
        g_scroll_list = scroll_list;
        if (c->kind == ICON_REEL) {
            float cw = mem::rf(c->w + 0xf4);  // cell width; the selected cell sits in the centre
            if (cw > 0 && cw < c->wd) { g_focus_rect[0] = c->x + (c->wd - cw) / 2; g_focus_rect[2] = cw; }
        } else if (c->kind == GROUP_REEL) {
            probe_entries(*c);
            // a world's level row just came up (not paged to by us): start on its next level to play
            u32 key_w = c->w, key_g = greel_group(c->w);
            static u32 last_w = 0, last_g = ~0u;
            if (key_w != last_w || key_g != last_g) {
                last_w = key_w; last_g = key_g;
                if (g_entry_paged) g_entry_paged = false;
                else if (int e = next_playable_entry(key_w); e >= 0) g_entry = e;
            }
            if (!g_entries.empty()) {
                if (g_entry >= (int)g_entries.size()) g_entry = (int)g_entries.size() - 1;
                while (g_entry > 0 && g_entries[g_entry].w <= 0) g_entry--;
                auto& e = g_entries[g_entry];
                if (e.w > 0) { g_focus_rect[0] = e.x; g_focus_rect[1] = e.y; g_focus_rect[2] = e.w; g_focus_rect[3] = e.h; }
            }
            // no box over the level tiles (boss heads stick out of them): the game draws the focused tile larger,
            // through the tile's own scale (+0xa4 target, eased by its tick)
            static u32 tile_vt = elf::sym("_ZTV25MSCGroupIconReelCellEntry");
            if (u32 cell = greel_cell(c->w); cell && tile_vt && g_release_in == 0) {
                int i = 0;
                for (u32 e = mem::r32(cell + 8); e < mem::r32(cell + 0xc); e += 8, i++) {
                    u32 ent = mem::r32(e);
                    if (!ent || mem::r32(ent) != tile_vt + 8) continue;
                    float cur = mem::rf(ent + 0xa4);
                    if (i == g_entry) mem::wf(ent + 0xa4, TILE_FOCUS_SCALE);
                    else if (std::fabs(cur - TILE_FOCUS_SCALE) < 1e-4f) mem::wf(ent + 0xa4, 1.0f);
                }
                hide_box = true;
            }
        }
        // no box on: a dialog's buttons (glyphs say what to press), a full-screen "tap anywhere" layer (game over),
        // a carousel (the game centres and lights up the selected card itself)
        if (dlg_ok || c->kind == ICON_REEL || (c->kind == BUTTON && c->wd * c->ht >= 0.5f * 1136 * 639)) hide_box = true;
        g_focus_visible = !g_orko_active && !hide_box;
        g_focus_rect_valid = true;
        g_blocking_menu = !is_hud(c->sys);
    } else {
        g_focus_visible = false;
        g_focus_rect_valid = false;
        g_blocking_menu = false;
    }
    build_glyphs();
}

// The title screen's Options (gear) button: the small visible button in its bottom-right corner.
static bool title_options_button(float r[4], float* alpha) {
    u32 ui = cpu::call(s_uimain_get, {});
    if (!ui) return false;
    for (u32 p = mem::r32(ui + 0x24); p < mem::r32(ui + 0x28); p += 4) {
        u32 sys = mem::r32(p);
        if (!sys || !mem::r8(sys + 0xad) || cached_name(sys) != "main_menu.ui" || cpu::call(s_in_transition, {sys})) continue;
        // not while a dialog (exit question, profile chooser) sits above the title
        for (u32 p2 = p + 4; p2 < mem::r32(ui + 0x28); p2 += 4)
            if (u32 o = mem::r32(p2); o && mem::r8(o + 0xad)) return false;
        for (u32 q = mem::r32(sys + 0x34); q < mem::r32(sys + 0x38); q += 4) {
            u32 w = mem::r32(q);
            if (!w || !mem::r8(w + 0x2c)) continue;
            u32 cls = mem::r32(w + 0x5c);
            if (cls != 1 && cls != 2) continue;
            float x = fcall(s_abs_x, w), y = fcall(s_abs_y, w), wd = mem::rf(w + 0x1c), ht = mem::rf(w + 0x20);
            if (wd <= 1 || ht <= 1 || wd * ht > 0.05f * 1136 * 639) continue;
            if (x + wd / 2 < 1136 * 0.75f || y + ht / 2 < 639 * 0.65f) continue;
            r[0] = x; r[1] = y; r[2] = wd; r[3] = ht;
            if (alpha) {
                // the button's own fade (its renderable's alpha), so our art fades in with it
                *alpha = 1.f;
                u32 rend = cpu::call(mem::r32(mem::r32(w) + 0xc), {w});
                if (rend && s_rend_alpha) *alpha = std::clamp(fcall(s_rend_alpha, rend), 0.f, 1.f);
            }
            return true;
        }
    }
    return false;
}

// A comic page's SKIP button: the small button on the comic screen (the page itself is one full-screen button).
static bool comic_skip_button(float r[4], float* alpha) {
    u32 ui = cpu::call(s_uimain_get, {});
    if (!ui) return false;
    for (u32 p = mem::r32(ui + 0x24); p < mem::r32(ui + 0x28); p += 4) {
        u32 sys = mem::r32(p);
        if (!sys || !mem::r8(sys + 0xad) || cached_name(sys) != "comic_touch_screen") continue;
        for (u32 q = mem::r32(sys + 0x34); q < mem::r32(sys + 0x38); q += 4) {
            u32 w = mem::r32(q);
            if (!w || !mem::r8(w + 0x2c)) continue;
            u32 cls = mem::r32(w + 0x5c);
            if (cls != 1 && cls != 2) continue;
            float x = fcall(s_abs_x, w), y = fcall(s_abs_y, w), wd = mem::rf(w + 0x1c), ht = mem::rf(w + 0x20);
            if (wd <= 1 || ht <= 1 || wd > 600) continue;
            r[0] = x; r[1] = y; r[2] = wd; r[3] = ht;
            if (alpha) {
                *alpha = 1.f;
                u32 rend = cpu::call(mem::r32(mem::r32(w) + 0xc), {w});
                if (rend && s_rend_alpha) *alpha = std::clamp(fcall(s_rend_alpha, rend), 0.f, 1.f);
            }
            return true;
        }
    }
    return false;
}

// Button glyphs on menu screens: A inside the title prompt, A on the focused world / level tile.
static void build_glyphs() {
    std::vector<gamepad::HudGlyph> gl;
    u32 ui = cpu::call(s_uimain_get, {});
    if (ui) {
        for (u32 p = mem::r32(ui + 0x24); p < mem::r32(ui + 0x28); p += 4) {
            u32 sys = mem::r32(p);
            if (!sys || !mem::r8(sys + 0xad) || cached_name(sys) != "main_menu.ui") continue;
            // the blinking "PRESS _ TO START" label (WLabel, bottom centre)
            for (u32 q = mem::r32(sys + 0x34); q < mem::r32(sys + 0x38); q += 4) {
                u32 w = mem::r32(q);
                if (!w || mem::r32(w + 0x5c) != 7 || mem::rf(w + 0x1c) < 600) continue;
                if (!g_title_text) continue;
                // the title screen is built before our text is in place: give its label the new text once
                static u32 relabelled = 0;
                if (w != relabelled && s_label_set_text) { cpu::call(s_label_set_text, {w, g_title_text}); relabelled = w; }
                if (!mem::r8(w + 0x2c)) continue;  // blinking: hidden half the time
                float x = fcall(s_abs_x, w), y = fcall(s_abs_y, w), wd = mem::rf(w + 0x1c), ht = mem::rf(w + 0x20);
                float sz = 46;
                gl.push_back({x + wd / 2 + TITLE_GLYPH_DX - sz / 2, y + ht / 2 - sz / 2 + TITLE_GLYPH_DY, sz, 1.f, GLYPH_A});
            }
        }
    }
    if (float r[4], fade = 1.f; comic_skip_button(r, &fade)) {
        float sz = 40;  // Start, just left of SKIP (the label is at the top of a much taller touch area)
        if (static bool once = false; g_verbose && !once) { once = true; log_info("[menu] comic SKIP at %.0f,%.0f %.0fx%.0f", r[0], r[1], r[2], r[3]); }
        gl.push_back({r[0] - sz - 4, r[1] + 2, sz, fade, GLYPH_START});
    }
    bool quit = false;
    if (float r[4], fade = 1.f; title_options_button(r, &fade)) {
        float sz = 42;  // X in the gear button's top-left corner
        gl.push_back({r[0] - sz * 0.35f, r[1] - sz * 0.35f, sz, fade, GLYPH_X});
        // the port's Quit button, mirrored on the left, with B in its top-right corner (B asks to exit)
        float qx = 1136 - r[0] - r[2], qs = std::max(r[2], r[3]);
        gl.push_back({qx + r[2] / 2 - qs / 2, r[1] + r[3] / 2 - qs / 2, qs, fade, GLYPH_QUIT_BUTTON});
        gl.push_back({qx + r[2] - sz * 0.65f, r[1] - sz * 0.35f, sz, fade, GLYPH_B});
        g_quit_rect[0] = qx; g_quit_rect[1] = r[1]; g_quit_rect[2] = r[2]; g_quit_rect[3] = r[3];
        quit = true;
    }
    g_quit_shown = quit;
    // Store: LB / RB either side of the tab row
    for (auto& c : g_cands) {
        GridInfo g;
        if (c.kind != GRID || !grid_info(c, g) || g.ngrids < 2) continue;
        float a[4], b[4];
        tab_rect(c, g, 0, a);
        tab_rect(c, g, g.ngrids - 1, b);
        float sz = std::min(34.f, a[3] * 0.6f);
        float cy = a[1] + a[3] * 0.36f - sz / 2;
        gl.push_back({a[0] - sz - 2, cy, sz, 1.f, GLYPH_LB});
        gl.push_back({b[0] + b[2] - 6, cy, sz, 1.f, GLYPH_RB});
        break;
    }
    // a two-button dialog on top (purchase / exit question): B on its cancel button (the left one)
    const Cand *cancel = nullptr, *ok = nullptr;
    two_button_dialog(&cancel, &ok);
    float gs = 40;
    if (cancel) {
        gl.push_back({cancel->x - gs * 0.3f, cancel->y + cancel->ht - gs * 0.7f, gs, 1.f, GLYPH_B});
    } else {
        // B on the top-left Back / Play button of a screen (B does what it does)
        for (auto& c : g_cands) {
            if (!is_back_button(c)) continue;
            gl.push_back({c.x + c.wd - gs - 6, c.y + c.ht - gs * 0.6f, gs, 1.f, GLYPH_B});
            break;
        }
    }
    // Select Adventure: X on RESET (bottom-left corner: the button sits against the right edge)
    if (const Cand* rc = reset_button(); rc && !cancel)
        gl.push_back({rc->x - gs * 0.3f, rc->y + rc->ht - gs * 0.6f, gs, 1.f, GLYPH_X});
    if (const Cand* cc = challenges_button(); cc && !cancel)  // the map: X on the trophy button, mirroring B on Back
        gl.push_back({cc->x + 6, cc->y + cc->ht - gs * 0.6f, gs, 1.f, GLYPH_X});
    // A on what A presses: the focused world / level tile, a Lore row or price, a dialog button
    if (g_focus_rect_valid && !g_orko_active) {
        if (const Cand* c = find(g_focus)) {
            const std::string& n = cached_name(c->sys);
            bool tile = n == "MUWorldSelectCenterButtons" || c->kind == GROUP_REEL;
            bool lore = n.find("Lore") != std::string::npos && (c->kind == BUTTON || (c->kind == LIST && !list_scroll_only(*c)));
            bool dialog = cancel && c->sys == cancel->sys;
            // a Lore entry that can still be bought: A on its gem price (the entry draws the price itself).
            // WIconReel: model +0xd4 (cells at +0xc, 8 apart), selected +0x10c; LoreScreenReelCell: fragment +0x6c
            // (bought +8, price +4)
            // (the only reel on LoreScreenInfoCenter is the entries reel, so its cells are LoreScreenReelCells)
            if (c->kind == ICON_REEL && n == "LoreScreenInfoCenter") {
                lore = false;
                u32 m = mem::r32(c->w + 0xd4), sel = mem::r32(c->w + 0x10c);
                u32 nc = m ? (mem::r32(m + 0x10) - mem::r32(m + 0xc)) / 8 : 0;
                u32 cell = sel < nc ? mem::r32(mem::r32(m + 0xc) + sel * 8) : 0;
                u32 frag = cell ? mem::r32(cell + 0x6c) : 0;
                if (frag && !mem::r8(frag + 8) && (int)mem::r32(frag + 4) > 0)
                    gl.push_back({c->x + c->wd / 2 + 119 - gs * 0.55f, c->y + c->ht - 73 - gs * 0.55f, gs, 1.f, GLYPH_A});
            }
            if (c->kind == ICON_REEL && n == "MUCharacterSelect.Center")  // the selected adventure card
                gl.push_back({g_focus_rect[0] + g_focus_rect[2] - gs * 0.75f, g_focus_rect[1] + g_focus_rect[3] - gs * 0.75f, gs, 1.f, GLYPH_A});
            if (tile || lore || dialog) {
                float dx = tile ? 6 : 10, dy = tile ? 6 : 10;
                if (c->kind == LIST) dx = 14 + 60, dy = -(g_focus_rect[3] - gs) / 2;  // inside the row, left of its arrow
                gl.push_back({g_focus_rect[0] + g_focus_rect[2] - gs + dx - (c->kind == LIST ? 2 * dx : 0), g_focus_rect[1] + g_focus_rect[3] - gs + dy, gs, 1.f, GLYPH_A});
            }
        }
    }
    std::lock_guard<std::mutex> lk(g_glyph_mtx);
    g_menu_glyphs.swap(gl);
}
bool quit_button_hit(float x, float y) {
    if (!g_quit_shown) return false;
    return x >= g_quit_rect[0] && x <= g_quit_rect[0] + g_quit_rect[2] && y >= g_quit_rect[1] && y <= g_quit_rect[1] + g_quit_rect[3];
}
}  // namespace menu
