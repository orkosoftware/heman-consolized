// Native controller support.
//
// The game's player logic reads a GameInputData object (5 InputData gesture trackers, 0x48 bytes each)
// that is normally fed by on-screen touch widgets:
//   slot 0: movement D-pad   (+0x00 Point2 direction, +0x14 phase: 1 pressed, 3 held, 4 released)
//   slot 2: jump button      (phase)
//   slot 3: attack button    (phase; "Visible" control scheme)
//   slot 4: gesture pad      (relative finger position; tap = attack in "Default" scheme, swipes = specials)
// We hook GameInputData::tick, run the game's own per-slot tick, then drive these slots from the controller
// exactly the way the game's widgets do. Specials are produced by moving a virtual finger so the game's own
// swipe recogniser fires. Pause / Summon / I-Have-The-Power go through the game's button listener.
#ifdef __ANDROID__
#include <jni.h>
#include <SDL3/SDL_system.h>
#endif
#include <set>
#include <array>
#include "shared.h"
#include "bindings.h"
#include "controls.h"
#include "title_music.h"
namespace menu { u32 title_music_label(); }
#include <map>
#include <SDL3/SDL.h>
#include <atomic>
#include <cmath>
#include <deque>
#include <cstring>
#include <unordered_map>
#include <string>
#include <mutex>
#include <utility>

namespace gamepad {
enum { glyphs_A, glyphs_B, glyphs_X, glyphs_Y, glyphs_START, glyphs_LB, glyphs_RB, glyphs_LT, glyphs_RT, glyphs_SELECT };  // order of glyphs.h
std::vector<Tap> g_taps;
std::vector<Touch> g_touches;
static std::atomic<int> g_finger_downs{0};  // new touches so far (chain scene in 1-1)

// ------------------------------------------------------------- host-side input state (main thread)
struct Pad {
    float lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0;
    bool dl = false, dr = false, du = false, dd = false;
    bool jump = false, attack = false, special_fwd = false, special_back = false;
    bool summon = false, ihtp = false, pause = false, smash = false;
    bool menu_a = false;  // the menus' select button; Orko's Game of Chance uses it too
};
static std::mutex g_mtx;
static Pad g_pad_state, g_key_state;
static SDL_Gamepad* g_pad = nullptr;

// ------------------------------------------------------------- guest entry points
static u32 s_inputdata_tick, s_gameui_get, s_gameui_getpad, s_vt_visible, s_vt_default;
static u32 s_cached_get, s_get_player, s_extract_player, s_get_facing, s_sp_release;
static u32 s_listener_released_default, s_listener_released_visible, s_pad_input_enabled;
static u32 s_summon_name, s_ihtp_name;
static u32 s_scratch, s_fake_button, s_point, s_invalidate_swipes;

static u32 need(const char* n) {
    u32 a = elf::sym(n);
    if (!a) log_info("[gamepad] missing symbol %s", n);
    return a;
}

// Patch a Thumb function entry with `ldr.w pc, [pc, #imm]` -> ARM thunk.
static void hook_thumb(u32 fn, HleFn h, const char* name) {
    u32 a = fn & ~1u;
    u32 thunk = cpu::make_thunk(h, name);
    u32 lit = ((a + 4) & ~3u);
    if (lit < a + 4) lit += 4;
    u32 imm = lit - ((a + 4) & ~3u);
    mem::w16(a, 0xF8DF);
    mem::w16(a + 2, (u16)(0xF000 | imm));
    mem::w32(lit, thunk);
    mem::code_changed(a, 12);
}

// Like hook_thumb, but returns a callable copy of the original: the first 8 bytes (which must not be
// PC-relative) are relocated into a stub that jumps back to fn+8.
static u32 hook_thumb_keep(u32 fn, HleFn h, const char* name) {
    u32 a = fn & ~1u;
    u32 stub = (mem::static_alloc(24) + 3) & ~3u;
    for (int i = 0; i < 8; i += 2) mem::w16(stub + i, mem::r16(a + i));
    mem::w16(stub + 8, 0xF8DF);   // ldr.w pc, [pc, #0]  (pc = stub+12, aligned)
    mem::w16(stub + 10, 0xF000);
    mem::w32(stub + 12, (a + 8) | 1);
    mem::code_changed(stub, 16);
    hook_thumb(fn, h, name);
    return stub | 1;
}

// hook_thumb_keep for a function whose first 8 bytes are: a 32-bit instruction, a 16-bit `ldr Rt, [pc, #imm]`,
// then a 16-bit instruction (none other PC-relative). The literal load is replayed from a copy of its value.
static u32 hook_thumb_keep_lit(u32 fn, HleFn h, const char* name) {
    u32 a = fn & ~1u;
    u16 ld = mem::r16(a + 4);
    u32 rt = (ld >> 8) & 7, lit_addr = ((a + 4 + 4) & ~3u) + (ld & 0xFF) * 4;
    u32 stub = (mem::static_alloc(40) + 3) & ~3u;
    mem::w16(stub, mem::r16(a)); mem::w16(stub + 2, mem::r16(a + 2));   // the 32-bit instruction
    mem::w16(stub + 4, 0xF8DF); mem::w16(stub + 6, (u16)((rt << 12) | 12));  // ldr.w Rt, [pc, #12] -> stub+20
    mem::w16(stub + 8, mem::r16(a + 6));                                  // the 16-bit instruction
    mem::w16(stub + 10, 0xBF00);                                          // nop (align)
    mem::w16(stub + 12, 0xF8DF); mem::w16(stub + 14, 0xF004);             // ldr.w pc, [pc, #4] -> stub+20? see below
    // pc for the ldr at stub+4 is stub+8 (aligned): +12 = stub+20; for the ldr at stub+12 it is stub+16: +8 = stub+24
    mem::w16(stub + 14, 0xF008);
    mem::w32(stub + 20, mem::r32(lit_addr));
    mem::w32(stub + 24, (a + 8) | 1);
    mem::code_changed(stub, 28);
    hook_thumb(fn, h, name);
    return stub | 1;
}

// ------------------------------------------------------------- per-slot drivers (game thread)
constexpr u32 SLOT = 0x48;
static void set_phase(u32 slot, u32 ph) { mem::w32(slot + 0x14, ph); }
static u32 phase(u32 slot) { return mem::r32(slot + 0x14); }
static void set_pos(u32 slot, float x, float y) { mem::wf(slot, x); mem::wf(slot + 4, y); }
// raw touch point (+0x08) in UI space: where a thumb would be for this control on a 1136x639 screen
static void set_raw(u32 slot, float x, float y) { mem::wf(slot + 8, x); mem::wf(slot + 0xc, y); }

struct Button {
    bool prev = false;
    // returns true while we're driving the slot
    void drive(u32 slot, bool down) {
        if (down && !prev) set_phase(slot, 1);
        else if (down && prev) { if (phase(slot) == 0) set_phase(slot, 3); }
        else if (!down && prev) set_phase(slot, 4);
        prev = down;
    }
};
static Button b_move, b_jump, b_attack3, b_attack4;

// special-move actions waiting to be handed to the game (see apply)
static std::deque<int> g_actions;
static int g_cur_action = 0, g_action_ticks = 0;
constexpr int ACTION_TICKS = 15;  // the game keeps a recognised swipe for 0.25 s

static Pad g_prev;
static int g_dbg = 0;
// Latched controller actions, consumed by the hooked HemanGamePad accessors (the game runs its input
// tick twice per frame, so transient slot phases written by us can be cleared before the hero reads them).
static int g_frame = 0;
static std::atomic<int> g_attack_latch{0}, g_jump_latch{0};
// Jump buffering: a press is remembered for JUMP_BUFFER_NS and offered to the hero every time the game asks,
// until a state actually performs the jump (signalled by CPlayerCharacter::setJumpSwipeActive(1)).
static constexpr s64 JUMP_BUFFER_NS = 130'000'000;
static std::atomic<s64> g_jump_press_ns{0};
static std::atomic<int> g_jump_presses{0};
static void note_jump_press() {
    g_jump_press_ns = platform::now_ns();
    if (g_verbose) log_info("[jump] press #%d", ++g_jump_presses);
}
static bool jump_buffered() {
    s64 t = g_jump_press_ns;
    return t && platform::now_ns() - t < JUMP_BUFFER_NS;
}
static std::atomic<u32> g_jump_player{0};  // hero whose jump-swipe flag we may need to clear
static bool jump_by_finger();
static void hook_set_jump_swipe_active(Ctx& c) {
    mem::w8(c.r(0) + 0x84, (u8)c.r(1));
    if (c.r(1) & 0xFF) {
        // A swiped jump keeps the flag until the finger lifts (the game's own rule): it is what stops that lift from
        // counting as an air attack, so only a jump from a button or stick is released by us (see apply).
        g_jump_player = jump_by_finger() ? 0 : c.r(0);
        s64 t = g_jump_press_ns;
        if (g_verbose && t) log_info("[jump] performed %.1f ms after press", (platform::now_ns() - t) / 1e6);
        if (g_verbose && !t) log_info("[jump] f%u performed by a swipe", g_frame);
        g_jump_press_ns = 0;  // the game used the jump
    }
}
static std::atomic<bool> g_attack_held{false};
static u32 s_gs_get, s_gs_input, s_gim_data, s_gim_locked, s_gim_enabled;
static std::atomic<bool> g_input_blocked{false};
static u32 game_input_data() {
    u32 gs = cpu::call(s_gs_get, {});
    u32 im = gs ? cpu::call(s_gs_input, {gs}) : 0;
    return im ? cpu::call(s_gim_data, {im}) : 0;
}
static u32 slot_phase(u32 gid, int i) { return gid ? mem::r32(gid + i * 0x48 + 0x14) : 0; }
static bool jump_by_finger() {
    if (jump_buffered() || g_prev.jump || g_action_ticks > 0) return false;
    u32 gid = game_input_data();
    return gid && (slot_phase(gid, 4) != 0 || mem::r32(gid + 4 * 0x48 + 0x1c) == 3);
}
// Attack: fires on PRESS. The press is offered as "released" (4, what a touch tap produces) for up to
// ATTACK_BUFFER_NS, until a hero state that acts on attacks reads it (idle/walk/run/jump/combo...).
// Holding afterwards reports "pressed" once then "held" so the game's own charge logic runs; letting go after
// a charge-length hold reports one more release (g_attack_latch) to unleash the charged attack.
static constexpr s64 ATTACK_BUFFER_NS = 250'000'000;
static constexpr s64 CHARGE_RELEASE_NS = 450'000'000;
static std::atomic<s64> g_attack_press_ns{0};
static std::atomic<bool> g_attack_fresh{false};
static std::atomic<int> g_attack_presses{0};
static void note_attack_press() {
    g_attack_press_ns = platform::now_ns();
    g_attack_fresh = true;
    if (g_verbose) log_info("[attack] press #%d", ++g_attack_presses);
}
// callers that perform an attack when they see 4 (reads from tickCharging/tickState etc. don't consume it)
static bool attack_consumer(u32 lr) {
    static std::unordered_map<u32, bool> cache;
    auto it = cache.find(lr);
    if (it != cache.end()) return it->second;
    u32 off = 0;
    const char* n = elf::name_for(lr & ~1u, &off);
    bool yes = n && std::strstr(n, "CPlayerCharacterHeManState") && std::strstr(n, "customTick");
    cache[lr] = yes;
    return yes;
}
static void attack_state(Ctx& c, int slot) {
    if (!g_input_blocked) {
        s64 t = g_attack_press_ns;
        if (t && platform::now_ns() - t < ATTACK_BUFFER_NS) {
            if (attack_consumer(c.r(14))) {
                g_attack_press_ns = 0;
                if (g_verbose) {
                    u32 off = 0;
                    log_info("[attack] performed %.1f ms after press (%s)", (platform::now_ns() - t) / 1e6, elf::name_for(c.r(14) & ~1u, &off));
                }
            }
            c.ret(4);
            return;
        }
        if (g_attack_latch > 0) { c.ret(4); return; }
        if (g_attack_held) { c.ret(g_attack_fresh.exchange(false) ? 1 : 3); return; }
    }
    u32 ph = slot_phase(game_input_data(), slot);
    if (g_verbose && ph == 4 && attack_consumer(c.r(14))) {
        u32 off = 0;
        log_info("[attack] f%u by a finger lifting (%s)", g_frame, elf::name_for(c.r(14) & ~1u, &off));
    }
    c.ret(ph);
}
static void hook_default_attack(Ctx& c) { attack_state(c, 4); }
// Landing recovery ignores attacks in the original (only movement may cancel it). With a controller that makes
// an attack pressed at the end of a hop wait ~200 ms, so a buffered attack cancels the landing the same way
// the idle state starts one: setNextPlayerState(getStateStartingAttack(ground)).
static u32 s_land_orig, s_set_next_state;
static void hook_land_tick(Ctx& c) {
    u32 st = c.r(0);
    s64 t = g_attack_press_ns;
    if (!g_input_blocked && t && platform::now_ns() - t < ATTACK_BUFFER_NS && !mem::r8(st + 0x24)) {
        u32 pl = mem::r32(st + 0x18);
        if (pl && mem::r32(pl + 0x724) != 3) {
            u32 target = cpu::call(mem::r32(mem::r32(pl) + 0xd8), {pl, 0});
            if (cpu::call(s_set_next_state, {pl, target, 1}) & 0xFF) {
                g_attack_press_ns = 0;
                if (g_verbose) log_info("[attack] performed %.1f ms after press (landing cancel)", (platform::now_ns() - t) / 1e6);
                c.ret(0);
                return;
            }
        }
    }
    c.ret(cpu::call(s_land_orig, {c.r(0), c.r(1), c.r(2), c.r(3)}));
}
static void hook_visible_attack(Ctx& c) { attack_state(c, 3); }
static void hook_default_jump(Ctx& c) {
    u32 gid = game_input_data();
    bool j = (!g_input_blocked && jump_buffered()) || (gid && (mem::r32(gid + 4 * 0x48 + 0x1c) == 3 || slot_phase(gid, 2) == 1));
    c.ret(j ? 1 : 0);
}
static void hook_visible_jump(Ctx& c) {
    u32 gid = game_input_data();
    c.ret((!g_input_blocked && jump_buffered()) || slot_phase(gid, 2) == 1 ? 1 : 0);
}
// The chained-He-Man scene (1-1). The original wants both screen halves held at the same moment; the port counts
// presses instead (any action button or direction, or a tap): each is one pull, left and right in turn, and the fourth
// breaks the chains. A pull asks the scene for its own next state (CMultitouchHangTutorialState*), the same call it
// makes itself once it sees the thumbs, so it depends on no timing, frame rate or touch position.
constexpr int HANG_PULLS = 4;
constexpr s64 HANG_GAP_NS = 200'000'000;  // one pull is seen before the next starts; quicker presses wait their turn
static u32 s_hang_next, s_hang_inactive, s_hang_left, s_hang_right, s_hang_active;
static std::atomic<int> g_hang_presses{0};
static std::atomic<u32> g_hang_tick{0xFFFF0000u};  // (far in the past: no hang tutorial seen yet)
static std::atomic<u32> g_tick{0};
static std::atomic<u32> g_frames{0};
static std::atomic<u32> g_last_gameplay_frame{0};
u32 ticks_since_gameplay() { return g_frames - g_last_gameplay_frame; }
// The Sorceress's tips that come with a picture of thumbs on a phone (1-1: "move left", "jump") do not open at all.
// +0x19: the tip has that picture. The level's script only asks whether the box is up, so it carries on.
static u32 s_tip_show_orig, s_tip_close, s_tip_showing;
static void hook_tip_show(Ctx& c) {
    u32 dlg = c.r(0);
    if (!mem::r8(dlg + 0x19)) { c.ret(cpu::call(s_tip_show_orig, {dlg})); return; }
    if (cpu::call(s_tip_showing, {dlg})) cpu::call(s_tip_close, {dlg});
    if (g_verbose) log_info("[tip] phone picture tip skipped");
    c.ret(0);
}
static void hook_hang_get_input_enabled(Ctx& c) {  // asked by the scene's waiting, left and right states, every tick
    static int done = 0, taken = 0;
    static s64 seen_ns = 0, pull_ns = 0;
    u32 self = c.r(0);
    bool enabled = mem::r8(self + 0x4c);
    s64 now = platform::now_ns();
    if (now - seen_ns > 3'000'000'000ll) {  // the scene has just begun
        if (g_verbose) log_info("[hang] tutorial taking input (enabled %d)", enabled);
        done = 0; pull_ns = 0; taken = g_hang_presses;
    }
    seen_ns = now;
    g_hang_tick = g_tick.load();
    if (enabled && pull_ns > 0 && now - pull_ns >= HANG_GAP_NS / 2) {  // let go again
        cpu::call(s_hang_next, {self, mem::r32(s_hang_inactive)});
        pull_ns = -pull_ns;
    } else if (enabled && taken != g_hang_presses && now - std::abs(pull_ns) >= HANG_GAP_NS) {
        taken++;
        done++;
        pull_ns = now;
        bool free = done >= HANG_PULLS;
        if (g_verbose) log_info("[hang] f%u pull %d of %d", g_frames.load(), done, HANG_PULLS);
        cpu::call(s_hang_next, {self, mem::r32(free ? s_hang_active : done % 2 ? s_hang_left : s_hang_right)});
        if (free) { done = 0; pull_ns = 0; taken = g_hang_presses; }
    }
    c.ret(0);  // the scene's own two-thumb check has nothing left to do
}
static int g_last_dir = 1;  // fallback facing proxy

// current hero (CPlayerCharacter*), or 0
static u32 current_player() {
    u32 cached = cpu::call(s_cached_get, {});
    if (!cached) return 0;
    mem::w32(s_scratch, 0);
    mem::w32(s_scratch + 4, 0);
    cpu::call(s_get_player, {s_scratch, cached, 0});
    u32 go = mem::r32(s_scratch), cnt = mem::r32(s_scratch + 4);
    u32 player = go ? cpu::call(s_extract_player, {go}) : 0;
    if (cnt) cpu::call(s_sp_release, {cnt});
    return player;
}

static u32 player_facing() {
    // CachedGameObjects::get()->getPlayer(0) -> shared_ptr<GoGameObject>; extractPlayerComponent; getPlayerFacingDirection
    u32 cached = cpu::call(s_cached_get, {});
    if (!cached) return g_last_dir > 0 ? 0 : 1;
    mem::w32(s_scratch, 0);
    mem::w32(s_scratch + 4, 0);
    cpu::call(s_get_player, {s_scratch, cached, 0});
    u32 go = mem::r32(s_scratch), cnt = mem::r32(s_scratch + 4);
    u32 facing = g_last_dir > 0 ? 0 : 1;
    if (go) {
        u32 player = cpu::call(s_extract_player, {go});
        if (player) facing = cpu::call(s_get_facing, {player});
    }
    if (cnt) cpu::call(s_sp_release, {cnt});
    return facing;
}

static u32 s_gpc_get, s_gpc_gameui;
static u32 game_pad() {
    // GameUI::get() dereferences the gameplay context, which only exists inside a level
    u32 ctx = s_gpc_get ? cpu::call(s_gpc_get, {}) : 0;
    if (!ctx) return 0;
    u32 ui = cpu::call(s_gpc_gameui, {ctx});
    return ui ? cpu::call(s_gameui_getpad, {ui}) : 0;
}

static void press_listener_button(u32 pad, bool visible, u32 id_offset, u32 enabled_name) {
    u32 listener = mem::r32(pad + 0xc);
    if (!listener) return;
    if (enabled_name) {
        u32 name = mem::r32(enabled_name);
        if (name && !cpu::call(s_pad_input_enabled, {pad, name})) { log_info("[gamepad] button disabled"); return; }
    }
    mem::w32(s_fake_button + 0x58, mem::r32(listener + id_offset));
    if (g_verbose) log_info("[hud] press button id %u", mem::r32(listener + id_offset));
    cpu::call(visible ? s_listener_released_visible : s_listener_released_default, {listener, s_point, s_fake_button});
}

static Pad merged_pad() {
    std::lock_guard<std::mutex> lk(g_mtx);
    Pad p = g_pad_state;
    const Pad& k = g_key_state;
    p.lx = std::fabs(k.lx) > std::fabs(p.lx) ? k.lx : p.lx;
    p.ly = std::fabs(k.ly) > std::fabs(p.ly) ? k.ly : p.ly;
    p.dl |= k.dl; p.dr |= k.dr; p.du |= k.du; p.dd |= k.dd;
    p.jump |= k.jump; p.attack |= k.attack; p.special_fwd |= k.special_fwd; p.special_back |= k.special_back;
    p.summon |= k.summon; p.ihtp |= k.ihtp; p.pause |= k.pause; p.smash |= k.smash; p.menu_a |= k.menu_a;
    if (std::fabs(k.rx) > std::fabs(p.rx)) p.rx = k.rx;
    if (std::fabs(k.ry) > std::fabs(p.ry)) p.ry = k.ry;
    return p;
}
static std::atomic<bool> g_maa_active{false};  // Man-at-Arms / Swiftwind aiming pad is up

static void apply(u32 gid) {
    Pad p = merged_pad();
    u32 pad = game_pad();
    bool visible = pad && mem::r32(pad) == s_vt_visible;

    g_tick++;
    // movement
    float mx = p.lx;
    if (p.dl) mx = -1; else if (p.dr) mx = 1;
    bool moving = std::fabs(mx) > 0.35f;
    bool hang = g_tick - g_hang_tick < 12;
    // Respect the game's own input lock (cutscenes, scripted walks): its touch widgets do the same.
    {
        u32 gs = cpu::call(s_gs_get, {});
        u32 im = gs ? cpu::call(s_gs_input, {gs}) : 0;
        bool blocked = im && (cpu::call(s_gim_locked, {im}) & 0xFF || !(cpu::call(s_gim_enabled, {im}) & 0xFF));
        g_input_blocked = blocked;
        if (blocked && !hang) {
            // hand the slots back without touching them; forget held state so nothing is "released" later
            b_move.prev = b_jump.prev = b_attack3.prev = b_attack4.prev = false;
            g_actions.clear();
            g_action_ticks = 0;
            g_attack_latch = 0;
            g_attack_press_ns = 0;
            g_jump_latch = 0;
            g_jump_press_ns = 0;
            g_prev = p;
            return;
        }
    }
    if (hang) {
        // Chained up: every new press is a pull (see hook_hang_get_input_enabled). Each control counts by itself, so a
        // drifting stick or a held trigger cannot swallow the others.
        static u32 was = ~0u;
        static int downs = 0;
        static u32 seen = 0;
        u32 is = p.jump | p.attack << 1 | p.special_fwd << 2 | p.special_back << 3 | p.smash << 4 | p.dl << 5 | p.dr << 6 | p.du << 7 | p.dd << 8
               | (std::fabs(p.lx) > 0.6f) << 9;
        if (g_tick - seen > 60) { was = is; downs = g_finger_downs; }
        seen = g_tick;
        for (u32 n = is & ~was; n; n &= n - 1) g_hang_presses++;
        was = is;
        for (int d = g_finger_downs; downs < d; downs++) g_hang_presses++;
        b_move.prev = b_jump.prev = b_attack3.prev = b_attack4.prev = false;
        g_prev = p;
        return;
    }
    if (moving) { g_last_dir = mx > 0 ? 1 : -1; set_pos(gid, mx > 0 ? 1.f : -1.f, 0.f); set_raw(gid, 180, 520); }
    b_move.drive(gid, moving);

    // latches decay once per input tick
    if (g_attack_latch > 0) g_attack_latch--;
    if (g_jump_latch > 0) g_jump_latch--;
    static s64 attack_down_ns = 0;
    if (p.attack && !g_prev.attack) attack_down_ns = platform::now_ns();
    // a charge-length hold unleashes the charged attack on release; short taps already attacked on press
    if (!p.attack && g_prev.attack && platform::now_ns() - attack_down_ns >= CHARGE_RELEASE_NS) g_attack_latch = 2;
    g_attack_held = p.attack;

    // jump
    b_jump.drive(gid + 2 * SLOT, p.jump);
    // After a jump the game ignores further jump input until it sees the jump touch released (slot phase 4 ->
    // CPlayerCharacter::invalidateSwipes). A quick tap, or a press served late from the jump buffer, can finish
    // before that release is seen, which would leave the double jump locked for the whole jump. Once the button is
    // up and no press is pending, release the lock the same way the game does.
    if (u32 pl = g_jump_player.load()) {
        if (!p.jump && !jump_buffered() && mem::r8(pl + 0x84)) {
            if (pl == current_player()) cpu::call(s_invalidate_swipes, {pl});
            else g_jump_player = 0;
        }
    }

    // attack: delivered entirely through the hooked getAttackInputState accessors (no touch slot is driven, so
    // the gesture pad stays clear -- the jump state refuses air attacks while a gesture is pending)
    (void)visible;

    // Specials. On a touch screen the game's gesture recogniser (InputData::updateAction) turns a finger stroke
    // into one value, the swipe action on the gesture slot (+0x1c: 3 up, 4 down, 5 screen-left, 6 screen-right),
    // and every hero state reads that value to pick its move (Idle: down = Tornado, forward = Axe, back = Thunder
    // Punch; jump states and the sword combo have their own rules). A button sets that action directly: no touch
    // position, phase or stroke is faked, and the game's states still decide, check ownership and cooldowns.
    auto edge = [&](bool now, bool before) { return now && !before; };
    if (g_maa_active) { g_prev = p; return; }
    auto queue = [&](int act) { g_actions.push_back(act); };
    bool right = player_facing() == 0;
    if (edge(p.special_fwd, g_prev.special_fwd)) queue(right ? 6 : 5);
    if (edge(p.special_back, g_prev.special_back)) queue(right ? 5 : 6);
    if (edge(p.smash, g_prev.smash)) queue(4);
    float rmag = std::sqrt(p.rx * p.rx + p.ry * p.ry), pmag = std::sqrt(g_prev.rx * g_prev.rx + g_prev.ry * g_prev.ry);
    if (rmag > 0.6f && pmag <= 0.6f) {
        if (std::fabs(p.rx) > std::fabs(p.ry)) queue(p.rx > 0 ? 6 : 5);
        else queue(p.ry > 0 ? 4 : 3);
    }
    u32 s4 = gid + 4 * SLOT;
    if (g_action_ticks == 0 && !g_actions.empty()) {
        g_cur_action = g_actions.front();
        g_actions.pop_front();
        g_action_ticks = ACTION_TICKS;
        mem::w8(s4 + 0x25, 0);  // a new gesture: earlier swipes no longer count as consumed
        if (g_verbose) log_info("[special] action %d", g_cur_action);
    }
    if (g_action_ticks > 0) {
        u32 cur = mem::r32(s4 + 0x1c);
        if (g_action_ticks < ACTION_TICKS && cur != (u32)g_cur_action) {
            if (g_verbose) log_info("[special] slot now %u after %d ticks", cur, ACTION_TICKS - g_action_ticks);
            g_action_ticks = 0;  // a state consumed it (invalidateSwipes) or something else took the slot
        } else {
            mem::w32(s4 + 0x1c, (u32)g_cur_action);
            if (--g_action_ticks == 0) mem::w32(s4 + 0x1c, 0);  // unused: gone, like an expired swipe
        }
    }
    g_prev = p;
}

// ------------------------------------------------------------- HUD buttons, summon aiming, glyphs (game thread, every frame)
// Runs every frame rather than in the input tick, so the HUD buttons also work while a tutorial has frozen the action
// to ask for them (1-2 asks for the sword).
static u32 s_vt_maa, s_maa_pressed, s_maa_dragged, s_maa_released, s_w_abs_x, s_w_abs_y, s_pts;
static std::atomic<bool> g_in_level{false};
static std::mutex g_glyph_mtx;
static std::vector<HudGlyph> g_glyphs;
int hud_glyphs(HudGlyph* out, int max) {
    std::lock_guard<std::mutex> lk(g_glyph_mtx);
    int n = std::min(max, (int)g_glyphs.size());
    for (int i = 0; i < n; i++) out[i] = g_glyphs[i];
    return n + menu::glyphs(out + n, max - n);
}
static float wf_call(u32 fn, u32 w) { u32 v = cpu::call(fn, {w}); float f; memcpy(&f, &v, 4); return f; }

// ---- Orko's Game of Chance (game over): the original wants a swipe on the screen. Any swipe that finishes
// within 1.5 s starts the spin (speed and direction are ignored, the prize is random), so A drives the
// screen's own swipe handlers: press -> drag -> release.
static u32 s_orko_tick_orig, s_orko_pressed, s_orko_dragged, s_orko_released, s_rend_alpha;
static std::atomic<u32> g_orko{0};
static std::atomic<int> g_orko_frame{-100};
// The title theme's AL source is turned down while the player's own title song plays (title_music). The source is the
// one a thread queues audio on right after reading the theme file. Turning the source down takes effect at once;
// the game streams about 4 s ahead.
static u32 s_al_sourcef_orig, s_al_queue_orig;
static std::mutex g_theme_mtx;
static u32 g_theme_src = 0;
static float g_theme_level = 1;
static std::unordered_map<u32, float> g_src_gain;  // what the game asked for
static void source_gain(u32 src, float g) { u32 b; memcpy(&b, &g, 4); cpu::call(s_al_sourcef_orig, {src, 0x100A, b}); }
static void hook_al_sourcef(Ctx& c) {
    u32 src = c.r(0), param = c.r(1), bits = c.r(2);
    if (param == 0x100A) {
        float g; memcpy(&g, &bits, 4);
        std::lock_guard<std::mutex> lk(g_theme_mtx);
        g_src_gain[src] = g;
        if (src == g_theme_src) { g *= g_theme_level; memcpy(&bits, &g, 4); }
    }
    cpu::call(s_al_sourcef_orig, {src, param, bits});
    c.ret(0);
}
static void hook_al_queue(Ctx& c) {
    u32 src = c.r(0), n = c.r(1), bufs = c.r(2);
    if (n) {
        bool theme = std::exchange(title_music::t_read_theme, false);
        float restore = -1;
        {
            std::lock_guard<std::mutex> lk(g_theme_mtx);
            if (theme && g_theme_src != src) {
                g_theme_src = src;
                g_theme_level = title_music::replacing() ? 0.f : 1.f;
                restore = (g_src_gain.count(src) ? g_src_gain[src] : 1.f) * g_theme_level;
                if (g_verbose) log_info("[title] the game's theme is on source %u", src);
            } else if (!theme && g_theme_src == src) {  // the game reuses the source for other music
                g_theme_src = 0;
                restore = g_src_gain.count(src) ? g_src_gain[src] : 1.f;
            }
        }
        if (restore >= 0) source_gain(src, restore);
    }
    cpu::call(s_al_queue_orig, {src, n, bufs});
    c.ret(0);
}
// Leaving the title while the player's song is on: the game's theme has been running silently all along, so it is
// stopped (which rewinds it) and played from its beginning once the player's song has faded out.
static void theme_call(const char* fn) {
    static u32 key = 0;  // a guest std::string holding the theme's name: {length, capacity, references, text}
    if (!key) {
        const char* name = "Music.ThemeMain";
        u32 n = (u32)strlen(name), rep = mem::static_alloc(12 + n + 1 + 8);
        mem::w32(rep, n); mem::w32(rep + 4, n); mem::w32(rep + 8, 0);
        for (u32 i = 0; i <= n; i++) mem::w8(rep + 12 + i, (u8)name[i]);
        key = rep + 12 + n + 1;
        key = (key + 3) & ~3u;
        mem::w32(key, rep + 12);
    }
    static u32 get = need("_ZN11SoundSystem15getSoundManagerEv");
    u32 mgr = get ? cpu::call(get, {}) : 0, f = elf::sym(fn);
    if (mgr && f) cpu::call(f, {mgr, key});
}
static void theme_restart_tick(s64 now) {
    static bool was = false;
    static s64 play_at = 0;
    bool rep = title_music::replacing();
    if (was && !rep && title_music::enabled() && !play_at) {
        u32 src;
        float g = 1;
        {
            std::lock_guard<std::mutex> lk(g_theme_mtx);
            src = std::exchange(g_theme_src, 0);
            if (src && g_src_gain.count(src)) g = g_src_gain[src];
        }
        if (src) {
            theme_call("_ZN12SoundManager9stopSoundEPKSs");
            source_gain(src, g);  // the game may use this source for any sound now
            play_at = now + 500'000'000;
        }
    }
    was = rep;
    if (play_at && now >= play_at) {
        play_at = 0;
        theme_call("_ZN12SoundManager9playSoundEPKSs");
        if (g_verbose) log_info("[title] f%d the game's theme starts from the beginning", g_frame);
    }
}
void title_theme_tick() {
    if (!s_al_sourcef_orig || !s_al_queue_orig) return;
    static s64 last = 0;
    s64 now = platform::now_ns();
    float dt = std::min(0.1f, (float)(now - last) / 1e9f);
    last = now;
    theme_restart_tick(now);
    u32 src;
    float g = -1;
    {
        std::lock_guard<std::mutex> lk(g_theme_mtx);
        src = g_theme_src;
        if (!src) return;
        float want = title_music::replacing() ? 0.f : 1.f;
        if (want != g_theme_level) {
            g_theme_level = want < g_theme_level ? std::max(want, g_theme_level - dt / 0.2f) : std::min(want, g_theme_level + dt / 0.6f);
            g = (g_src_gain.count(src) ? g_src_gain[src] : 1.f) * g_theme_level;
        }
    }
    if (g >= 0) source_gain(src, g);
    title_music::game_theme_playing();
}

// alListenerf: the game's master volume (AL_GAIN) goes to the mixer with headroom (see audiofx)
static void hook_al_listenerf(Ctx& c) {
    u32 param = c.r(0), bits = c.r(1);
    if (param == 0x100A) {
        float g; memcpy(&g, &bits, 4);
        audiofx::game_gain = g;
        g *= audiofx::HEADROOM;
        memcpy(&bits, &g, 4);
    }
    cpu::call(audiofx::listenerf_orig, {param, bits});
    c.ret(0);
}
// The store's two money-only extras (Lore Finder, Gem Doubler) can't be bought here: they are unlocked by finishing
// the game. While one is selected and not owned, the price shows dashes and the buy button is hidden.
// StoreScreenContainer: price label +0x44, money price label +0x48, crystal icon +0x4c, buy button +0x40.
static u32 s_store_refresh_orig, s_w_set_visible, s_w_set_input, s_label_set_text_w, s_dashes, s_empty_w;
static void hook_store_refresh(Ctx& c) {
    u32 self = c.r(0), item = c.r(1);
    cpu::call(s_store_refresh_orig, {self, item, c.r(2)});
    u32 btn = mem::r32(self + 0x40), icon = mem::r32(self + 0x4c);
    bool paid = item && (int)mem::r32(item + 0x14) == -1 && icon && !mem::r8(icon + 0x2c);  // money price shown
    if (btn) {
        cpu::call(s_w_set_visible, {btn, paid ? 0u : 1u});
        if (paid) cpu::call(s_w_set_input, {btn, 0});
    }
    if (paid) {
        cpu::call(s_label_set_text_w, {mem::r32(self + 0x48), s_empty_w});
        cpu::call(s_label_set_text_w, {mem::r32(self + 0x44), s_dashes});
        cpu::call(s_w_set_visible, {icon, 1});
    }
    c.ret(0);
}
// The world map's one-time "HOLD DEVICE LIKE THIS" dialog (how to hold a phone) is never shown.
static void hook_wm_show_help(Ctx& c) { if (g_verbose) log_info("[help] map help dialog skipped"); c.ret(0); }
// The level-select tiles enlarge the font for their "1-1" labels and leave it like that. Wrapped text is then drawn with
// letters too big for its word positions, so the intro comic's words ran together ("SKELETORHAS"). Put the size back.
static u32 s_tile_text_orig, s_font_scale;
static void hook_tile_text(Ctx& c) {  // MSCGroupIconReelCellEntry::drawText(Font*, const wchar_t*, float, float, float)
    u32 font = c.r(1);
    cpu::call(s_tile_text_orig, {c.r(0), font, c.r(2), c.r(3), c.arg(4), c.arg(5)});
    cpu::call(s_font_scale, {font, 0x3F800000, 0x3F800000});
    c.ret(0);
}
// debugging (HEMAN_STATELOG): log every player state request and whether the game took it
static u32 s_set_next_orig;
static void hook_set_next(Ctx& c) {
    u32 self = c.r(0), st = c.r(1), flag = c.r(2);
    float before = mem::rf(self + 0xd4);
    u32 r = cpu::call(s_set_next_orig, {self, st, flag});
    static u32 s_handle_ctor = need("_ZN4helo6HandleC1Ei"), s_handle_str = need("_ZN4helo6Handle10getCStringEv"), s_h = mem::static_alloc(16);
    cpu::call(s_handle_ctor, {s_h, st});
    u32 cs = cpu::call(s_handle_str, {s_h});
    log_info("[statereq] f%u %s -> %u energy %.1f -> %.1f of %.1f", g_frame, cs ? mem::str(cs) : "?", r & 0xFF, before, mem::rf(self + 0xd4), mem::rf(self + 0xe0));
    c.ret(r);
}
// ---- controller vibration. The game never had any; these are its own events. The game thread asks for a buzz, the main
// thread (poll_host) starts it, and the strongest one asked for wins.
enum Buzz { BUZZ_NONE, BUZZ_LORE, BUZZ_HIT, BUZZ_DEATH };
static std::atomic<int> g_buzz{BUZZ_NONE};
static void buzz(Buzz b) {
    int cur = g_buzz.load();
    while (cur < b && !g_buzz.compare_exchange_weak(cur, b)) {}
    if (g_verbose) log_info("[buzz] f%d %s", (int)g_frame, b == BUZZ_LORE ? "lore" : b == BUZZ_HIT ? "hit" : "death");
}
#ifdef __ANDROID__
// Handhelds have their motor in the device, not in the built-in pad: buzz the device when the pad cannot.
static bool buzz_device(int b) {
    JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return false;
    jclass cls = env->GetObjectClass(act);
    jmethodID m = env->GetStaticMethodID(cls, "vibrate", "(II)Z");
    bool ok = false;
    if (m) ok = env->CallStaticBooleanMethod(cls, m, b == BUZZ_LORE ? 180 : b == BUZZ_HIT ? 220 : 700, b == BUZZ_LORE ? 100 : b == BUZZ_HIT ? 170 : 255);
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(act);
    return ok;
}
#endif
static void buzz_now(SDL_Gamepad* pad) {  // main thread
    int b = g_buzz.exchange(BUZZ_NONE);
    if (!b || !pad) return;
#ifdef __ANDROID__
    if (!SDL_GetBooleanProperty(SDL_GetGamepadProperties(pad), SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false)) {
        bool ok = buzz_device(b);
        if (g_verbose) log_info("[buzz] device motor: %s", ok ? "yes" : "no");
        return;
    }
#endif
    if (b == BUZZ_LORE) SDL_RumbleGamepad(pad, 0x5000, 0x7000, 180);  // low motor, high motor, ms
    else if (b == BUZZ_HIT) SDL_RumbleGamepad(pad, 0x9000, 0x7000, 220);
    else SDL_RumbleGamepad(pad, 0xFFFF, 0xD000, 700);
}
static u32 s_take_damage_orig, s_exit_running_orig;
static int s_death_frame = -100000;
static void hook_take_damage(Ctx& c) {  // CPlayerCharacter::onPlayerTakeDamage: health +0x660, its current HP +0x38
    u32 self = c.r(0), a = c.r(1), b = c.r(2);
    u32 hp = mem::r32(self + 0x660);
    int now = (int)g_frame;
    static int last = -100000;
    if (hp && mem::rf(hp + 0x38) <= 0.f) {
        if (now - s_death_frame > 60) buzz(BUZZ_DEATH);
        s_death_frame = now;
    } else if (now - last > 10) { buzz(BUZZ_HIT); last = now; }
    cpu::call(s_take_damage_orig, {self, a, b});
    c.ret(0);
}
static void hook_exit_running(Ctx& c) {  // GameplayContext::exitRunningState(8 = the hero died), whatever the cause
    u32 self = c.r(0), st = c.r(1);
    if (st == 8 && (int)g_frame - s_death_frame > 600) { buzz(BUZZ_DEATH); s_death_frame = (int)g_frame; }
    cpu::call(s_exit_running_orig, {self, st});
    c.ret(0);
}

// The Lore Finder's only sign is a small "!" over the hero's head, sized for a phone and faded to almost nothing at the
// edge of its range: draw it larger and keep it solid enough to notice. It still brightens and speeds up closer in.
// The controller also gives one short buzz when it pops up.
static u32 s_spr_scale, s_spr_color, s_spr_offset, s_spr_alpha, s_spr_paint, s_feature_on, s_lore_gdm;
static void hook_lore_paint(Ctx& c) {  // LoreFinder::paint: only draws its sprite (+0x50; offset +0x4d0/+0x4d4)
    u32 spr = mem::r32(c.r(0) + 0x50);
    if (spr) {
        auto bits = [](float f) { u32 u; std::memcpy(&u, &f, 4); return u; };
        const u32 one = bits(1.f), k = bits(2.f), x = mem::r32(spr + 0x4d0), y = mem::r32(spr + 0x4d4), a0 = cpu::call(s_spr_alpha, {spr});
        float a; std::memcpy(&a, &a0, 4);
        // The finder starts out flagged visible, at full alpha, before its first update (and for good if the player
        // doesn't own it): that is not a piece nearby. Gone for over a second counts as a new appearance, so walking
        // along the edge of the range doesn't keep buzzing.
        u32 gdm = s_lore_gdm && s_feature_on ? cpu::call(s_lore_gdm, {}) : 0;
        if (gdm && a < 0.9999f && cpu::call(s_feature_on, {gdm, 0x1d})) {
            static int last = -1000;
            int now = (int)g_frame;
            if (now - last > 60) buzz(BUZZ_LORE);
            last = now;
        }
        cpu::call(s_spr_scale, {spr, k, k});
        cpu::call(s_spr_color, {spr, bits(0.6f + 0.4f * a), one, one, one});  // alpha, r, g, b
        cpu::call(s_spr_offset, {spr, x, bits(mem::rf(spr + 0x4d4) - 18.f)});  // clear of the head
        cpu::call(s_spr_paint, {spr});
        cpu::call(s_spr_color, {spr, a0, one, one, one});
        mem::w32(spr + 0x4d4, y);
    }
    c.ret(0);
}
// debugging (HEMAN_LORELOG): what the Lore Finder sees, twice a second. Finder: radius squared +0x34, tracked pieces
// (a tree: header +0x3c, first +0x44, count +0x4c; node: key +0x10, object +0x14). Object: transform +8, position +0x30.
static u32 s_lore_tick_orig, s_gdm_get_lore, s_activation, s_lore_loaded_orig, s_sync_inv_orig;
static void hook_sync_inv(Ctx& c) {  // GameItemManager::synchWithInventory(shared_ptr<Inventory>*)
    u32 self = c.r(0), sp = c.r(1), lr = c.r(14);
    cpu::call(s_sync_inv_orig, {self, sp});
    static u32 amt = need("_ZN9Inventory15getAmountOfItemEii"), size = need("_ZN9Inventory4sizeEv");
    u32 inv = mem::r32(sp), gdm = cpu::call(s_gdm_get_lore, {});
    std::string own, on;
    for (u32 i = 0; i < 0x20; i++) if (int n = (int)cpu::call(amt, {inv, 0, i}); n > 0) own += std::to_string(i) + "x" + std::to_string(n) + " ";
    for (u32 p = mem::r32(self); p < mem::r32(self + 4); p += 4) on += std::to_string((int)mem::r32(p)) + " ";
    log_info("[lore] f%d sync from %08x hero %u size %u owns {%s} effects {%s}", g_frame, lr, mem::r32(gdm + 0xa4), cpu::call(size, {inv}), own.c_str(), on.c_str());
    c.ret(0);
}
static std::vector<std::array<float, 3>> s_lore_seen;  // x, y, already collected
static void hook_lore_piece(Ctx& c) {  // CLoreFragment::tick: object +0x14, story piece +0x48 (collected: +8)
    u32 self = c.r(0), dt = c.r(1);
    static std::set<u32> known;
    cpu::call(s_lore_loaded_orig, {self, dt});
    if (!known.insert(self).second) { c.ret(0); return; }
    u32 ob = mem::r32(self + 0x14), tr = ob ? mem::r32(ob + 8) : 0, fr = mem::r32(self + 0x48);
    if (tr) {
        s_lore_seen.push_back({mem::rf(tr + 0x30), mem::rf(tr + 0x34), fr ? (float)mem::r8(fr + 8) : -1.f});
        log_info("[lore] f%d piece %d loaded at %.0f,%.0f collected %.0f", g_frame, (int)s_lore_seen.size() - 1, s_lore_seen.back()[0], s_lore_seen.back()[1], s_lore_seen.back()[2]);
    }
    c.ret(0);
}
static void hook_lore_tick(Ctx& c) {
    u32 self = c.r(0), dt = c.r(1);
    cpu::call(s_lore_tick_orig, {self, dt});
    static int n = 0;
    if (n++ % 30 == 0) {
        u32 gdm = cpu::call(s_gdm_get_lore, {});
        u32 on = cpu::call(s_activation, {gdm, 0x1d}), dbl = cpu::call(s_activation, {gdm, 0x1e});
        std::string l;
        static u32 pl = mem::static_alloc(16), get = need("_ZN17CachedGameObjects3getEv"), player = need("_ZN17CachedGameObjects9getPlayerEi");
        cpu::call(player, {pl, cpu::call(get, {}), 0});  // (keeps a reference: debugging only)
        u32 o = mem::r32(pl), t = o ? mem::r32(o + 8) : 0;
        float px = t ? mem::rf(t + 0x30) : 0, py = t ? mem::rf(t + 0x34) : 0;
        std::vector<u32> todo{mem::r32(self + 0x40)};
        while (!todo.empty()) {
            u32 nd = todo.back(); todo.pop_back();
            if (!nd) continue;
            u32 ob = mem::r32(nd + 0x14), tr = ob ? mem::r32(ob + 8) : 0;
            if (tr) { float dx = mem::rf(tr + 0x30) - px, dy = mem::rf(tr + 0x34) - py; char b[80]; snprintf(b, sizeof b, " piece %+.0f,%+.0f", dx, dy); l += b; }
            todo.push_back(mem::r32(nd + 8)); todo.push_back(mem::r32(nd + 0xc));
        }
        log_info("[lore] f%d on %u (30: %u) player %.0f,%.0f tracked %u radius^2 %d visible %u%s", g_frame, on, dbl, px, py, mem::r32(self + 0x4c), (int)mem::r32(self + 0x34), mem::r8(self + 0x2c), l.c_str());
    }
    c.ret(0);
}
// debugging (HEMAN_SNDLOG): log every sound the game starts
static u32 s_defer_play_orig, s_defer_add_orig;
static void hook_defer_play(Ctx& c) {
    u32 sp = c.r(1), chars = sp ? mem::r32(sp) : 0;
    log_info("[snd] f%d %s", g_frame, chars ? mem::str(chars) : "?");
    c.ret(cpu::call(s_defer_play_orig, {c.r(0), c.r(1)}));
}
static void hook_defer_add(Ctx& c) {
    u32 sp = c.r(1), chars = sp ? mem::r32(sp) : 0;
    log_info("[snd] f%d deferred %s", g_frame, chars ? mem::str(chars) : "?");
    c.ret(cpu::call(s_defer_add_orig, {c.r(0), c.r(1)}));
}
static void hook_orko_tick(Ctx& c) {
    g_orko = c.r(0);
    g_orko_frame = g_frame;
    c.ret(cpu::call(s_orko_tick_orig, {c.r(0), c.r(1), c.r(2), c.r(3)}));
}
static u32 s_yesno_show_orig, s_yn_active, s_yn_result, s_app_notice, s_app_notice_showing, s_not_enough_text;
static bool s_notice_mine = false;  // the yes/no dialog currently "showing" is our notice
static int s_notice_frames = 0;
// ---- the game's instructions, reworded for a controller. Each helo::TextData holds one string (in the player's
// language) as a helo::wstring at +4. The five touch icons its fonts draw inline (TAP and the four swipe arrows)
// are repainted as the bound buttons by texpatch, so only the words around them change here.
static u32 s_textdata_load_orig, s_wstring_assign, s_text_buf, s_vt_textdata;
struct Reworded { std::u32string orig, written; };
static std::map<u32, Reworded> g_reworded;  // TextData -> its text as loaded and as we last set it
constexpr u32 TEXT_BUF_CHARS = 4096;
enum : char32_t { ICON_TAP = 0xA1, ICON_FWD = 0x2122, ICON_BACK = 0xA3, ICON_UP = 0xA2, ICON_DOWN = 0x221E };
static bool is_icon(char32_t c) { return c == ICON_TAP || c == ICON_FWD || c == ICON_BACK || c == ICON_UP || c == ICON_DOWN; }
static std::u32string w32s(const char* s) { std::u32string r; for (; *s; s++) r += (char32_t)(unsigned char)*s; return r; }
static bool replace_once(std::u32string& t, const char* from, const std::u32string& to) {
    std::u32string f = w32s(from);
    size_t i = t.find(f);
    if (i == std::u32string::npos) return false;
    t.replace(i, f.size(), to);
    return true;
}
std::u32string controller_wording(std::u32string t) {
    auto btn = [](bindings::Action a) { return w32s(bindings::button_label(bindings::button_for(a))); };
    // whole tutorial lines
    if (t == w32s("Touch/Drag to MOVE.")) return w32s("Use the stick to MOVE.");
    if (t == w32s("Tap to ATTACK!")) return w32s("Press ") + btn(bindings::ATTACK) + w32s(" to ATTACK!");
    if (t == w32s("Swipe up to JUMP.")) return w32s("Press ") + btn(bindings::JUMP) + w32s(" to JUMP.");
    if (t == w32s("Drag to move left.")) return w32s("Push left to move left.");
    if (t == w32s("Alternate control layout available from options menu"))
        return w32s("Set up the gamepad buttons your way in the options menu, under Controls.");
    if (t == w32s("Swipe at enemy fire to block or deflect it."))
        return w32s("Hold ") + std::u32string(1, ICON_TAP) + w32s(" to block or deflect enemy fire.");
    if (t == w32s("Swipe again")) return w32s("Jump again");
    // the store's owned-item button: items are unlocked with crystals (or, for the two extras, by finishing the game)
    if (t == w32s("PURCHASED")) return w32s("UNLOCKED");
    // the two money-only extras are unlocked by finishing the game in this port
    if (t == w32s("A glowing icon will indicate when He-Man is near a lore fragment.") ||
        t == w32s("Helps you locate hidden lore pieces scattered throughout Eternia."))
        return t + w32s("  Unlocked by finishing the game with He-Man.");
    if (t == w32s("Double the value of gems picked up by your hero.") || t == w32s("The gems the hero picks up are now worth twice as much!"))
        return t + w32s("  Unlocked by finishing the game with She-Ra.");
    if (t == w32s("Swipe Again")) return w32s("Jump Again");
    replace_once(t, "Swipe up again at the top of your jump!",
                 w32s("Press ") + btn(bindings::JUMP) + w32s(" again at the top of your jump!"));
    replace_once(t, "Now tap on the button in the lower-right corner", w32s("Now select the button in the lower-right corner"));
    // "<TAP> 3 times ..." / "<TAP> and hold to ..."
    if (!t.empty() && t[0] == ICON_TAP) {
        std::u32string times = w32s(" 3 times"), hold = w32s(" and hold to enter");
        if (t.compare(1, times.size(), times) == 0) t = w32s("Press ") + t;
        else if (t.compare(1, hold.size(), hold) == 0) t = w32s("Hold ") + t[0] + w32s(" to enter") + t.substr(1 + hold.size());
    }
    // Store descriptions of moves not yet bought say what the move does but not how to use it (that text only
    // shows once it is owned): add the button.
    {
        struct Add { const char* starts; std::u32string how; };
        const std::u32string tap(1, ICON_TAP), fwd(1, ICON_FWD), back(1, ICON_BACK), down(1, ICON_DOWN);
        const Add adds[] = {
            {"Bestow He-Man with the ability to spin", w32s("  Press ") + down + w32s(" while standing still.")},
            {"The upgraded Tornado Spin is more powerful", w32s("  Press ") + down + w32s(" while standing still.")},
            {"While airborne, He-Man will unleash a powerful downward smash", w32s("  Press ") + down + w32s(" in the air.")},
            {"Improve He-Man's Aerial Smash", w32s("  Press ") + down + w32s(" in the air.")},
            {"Flying minions beware!", w32s("  Press ") + back + w32s(" standing still.")},
            {"Upgrade the Thunder Punch to deal more damage.", w32s("  Press ") + back + w32s(", even in the air.")},
            {"Equip He-Man with his signature Battle Axe", w32s("  Press ") + fwd + w32s(" while standing still.")},
            {"Improve He-Man's Axe Throw ability", w32s("  Press ") + fwd + w32s(" while standing still.")},
            {"Charge and parry enemy projectiles while in the Power Stance.", w32s("  Hold ") + tap + w32s(".")},
            {"Upgrade for a more powerful version of the Power Slice.", w32s("  Hold ") + tap + w32s(".")},
            {"Improve He-Man's arsenal of sword attacks", w32s("  Press ") + tap + w32s(" 3 times.")},
            {"Acquire extra summon tokens", w32s("  Summon your ally with ") + btn(bindings::SUMMON) + w32s(".")},
            // She-Ra (her Glitter Wave, Honor Dodge, Air Dance, Power Thrust and Stiletto Stomp)
            {"Improve She-Ra's sword with a powerful blast of energy.", w32s("  Press ") + down + w32s(" while standing still.")},
            {"Avoid damage with a quick cartwheel away from enemies.", w32s("  Press ") + back + w32s(" on the ground.")},
            {"Improve jump accuracy and avoid in-air damage.", w32s("  Press ") + back + w32s(" in the air.")},
            {"Take out multiple enemies at once with her burst attack.", w32s("  Press ") + fwd + w32s(", even in the air.")},
            {"Improve She-Ra's arsenal and stomp enemies from above.", w32s("  Press ") + down + w32s(" in the air.")},
            // the Sorceress's tips
            {"Summon Man-At-Arms to defeat enemies at a distance.", w32s("  Press ") + btn(bindings::SUMMON) + w32s(".")},
            {"Summon Swift Wind to defeat enemies at a distance.", w32s("  Press ") + btn(bindings::SUMMON) + w32s(".")},
            {"You are in grave danger.  Call on the Honor of Grayskull.", w32s("  Press ") + btn(bindings::IHTP) + w32s(".")},
            {"You are in grave danger.  Call on the Power of Grayskull!", w32s("  Press ") + btn(bindings::IHTP) + w32s(".")},
            {"Summon the Power of Grayskull", w32s("  Press ") + btn(bindings::IHTP) + w32s(" in a level.")},
        };
        for (const Add& a : adds) {
            std::u32string st = w32s(a.starts);
            if (t.compare(0, st.size(), st) == 0 && t.find(a.how) == std::u32string::npos) {
                while (!t.empty() && t.back() == ' ') t.pop_back();
                t += a.how;
                break;
            }
        }
    }
    // "Swipe <icon>" -> "Press <icon>"
    for (size_t i = 0; (i = t.find(w32s("wipe "), i)) != std::u32string::npos; i += 5) {
        if (i == 0 || i + 5 >= t.size() || !is_icon(t[i + 5]) || (t[i - 1] != 'S' && t[i - 1] != 's')) continue;
        bool cap = t[i - 1] == 'S';
        t.replace(i - 1, 5, w32s(cap ? "Press" : "press"));
    }
    return t;
}
static std::u32string text_of(u32 td) {
    u32 p = mem::r32(td + 4);
    std::u32string t;
    for (u32 i = 0; p && i < TEXT_BUF_CHARS; i++) { u32 ch = mem::r32(p + i * 4); if (!ch) break; t += (char32_t)ch; }
    return t;
}
static void set_text(u32 td, const std::u32string& n) {
    if (!s_text_buf) s_text_buf = mem::static_alloc(TEXT_BUF_CHARS * 4);
    for (size_t i = 0; i <= n.size(); i++) mem::w32(s_text_buf + (u32)i * 4, i < n.size() ? (u32)n[i] : 0);
    cpu::call(s_wstring_assign, {td + 4, s_text_buf});  // copies
}
static void hook_textdata_load(Ctx& c) {
    u32 td = c.r(0);
    cpu::call(s_textdata_load_orig, {c.r(0), c.r(1)});
    std::u32string t = text_of(td);
    std::u32string n = controller_wording(t);
    if (n != t && n.size() < TEXT_BUF_CHARS) {
        set_text(td, n);
        g_reworded[td] = {t, n};
        if (g_verbose) {
            std::string a; for (char32_t ch : n) a += ch < 128 ? (char)ch : '#';
            log_info("[text] %s", a.c_str());
        }
    }
    c.ret(0);
}
// After the Controls screen changes a button, reword the texts that name buttons. A text is only touched if it
// is still a TextData holding exactly what we put there (texts can be unloaded and their memory reused).
static void refresh_wording() {
    int n = 0;
    for (auto it = g_reworded.begin(); it != g_reworded.end();) {
        u32 td = it->first;
        if (mem::r32(td) != s_vt_textdata || text_of(td) != it->second.written) { it = g_reworded.erase(it); continue; }
        std::u32string w = controller_wording(it->second.orig);
        if (w != it->second.written && w.size() < TEXT_BUF_CHARS) { set_text(td, w); it->second.written = w; n++; }
        ++it;
    }
    if (n) log_info("[controls] reworded %d texts", n);
}

// The Options screen's touch-layout button (GAMEPAD : DEFAULT / CLASSIC) opens the Controls screen instead.
static void hook_options_gamepad(Ctx& c) {
    controls::open();
    c.ret(0);
}

// The Options screen's old CONFIG button switches the title music: the game's own, or the player's alt_title_theme file.
static void hook_options_title_music(Ctx& c) {
    static u32 set_text = need("_ZN4helo6widget12WLabelButton7setTextERKNS_6StringE"), ctor = need("_ZN4helo6StringC1EPKw"),
               dtor = need("_ZN4helo6StringD1Ev"), get = need("_ZN13GSAppDelegate11getInstanceEv"),
               notice = need("_ZN13GSAppDelegate16showSystemDialogEPKwhhh"), str = mem::static_alloc(16);
    u32 btn = mem::r32(c.r(0) + 0x60);
    if (title_music::set_enabled(!title_music::enabled())) {
        u32 label = menu::title_music_label();
        if (btn && set_text && ctor && dtor) {
            cpu::call(ctor, {str, label});
            cpu::call(set_text, {btn, str});
            cpu::call(dtor, {str});
        }
        log_info("[title] title music: %s", title_music::enabled() ? "cartoon" : "original");
    } else {
        static u32 text = [] {
#ifdef HEMAN_IOS
            const char* m = "To use the cartoon theme, open the Files app, find the He-Man folder, put your own copy of the song there and name it alt_title_theme.mp3.";
#elif defined(__ANDROID__)
            const char* m = "To use the cartoon theme, hold the game's icon on the home screen, tap Game files and choose your own copy of the song.";
#else
            const char* m = "To use the cartoon theme, put your own copy of the song next to heman-consolized.exe and name it alt_title_theme.mp3.";
#endif
            u32 t = mem::static_alloc((u32)(strlen(m) + 1) * 4);
            for (u32 i = 0; i <= strlen(m); i++) mem::w32(t + i * 4, (u8)m[i]);
            return t;
        }();
        if (get && notice) cpu::call(notice, {cpu::call(get, {}), text, 1, 0, 0});
        log_info("[title] no alt_title_theme file yet");
    }
    c.ret(0);
}

// The game still carries its developer console, which is offered every key first. It counts as open after each start,
// so the first Back press only closed it. It never gets a key here.
static void hook_console_key(Ctx& c) { c.ret(0); }

static void hook_yesno_show(Ctx& c) {
    u32 app = c.r(0), text = c.r(1);
    std::string t;
    for (u32 i = 0; text && i < 24; i++) { u32 ch = mem::r32(text + i * 4); if (!ch) break; t += (char)std::tolower((int)(ch & 0x7f)); }
    if (t.rfind("not enough crystals", 0) == 0) {
        if (!s_not_enough_text) {
            const char* m = "Not enough crystals! Earn more by battling through Eternia.";
            size_t n = strlen(m);
            s_not_enough_text = mem::static_alloc((u32)(n + 1) * 4);
            for (size_t i = 0; i <= n; i++) mem::w32(s_not_enough_text + (u32)i * 4, (u32)(unsigned char)m[i]);
        }
        cpu::call(s_app_notice, {app, s_not_enough_text, 1, 0, 0});
        s_notice_mine = true;
        s_notice_frames = 0;
        log_info("[store] not enough crystals: notice instead of the gem-shop prompt");
        c.ret(0);
        return;
    }
    s_notice_mine = false;
    c.ret(cpu::call(s_yesno_show_orig, {c.r(0), c.r(1), c.r(2)}));
}
static void hook_yesno_showing(Ctx& c) {
    u32 app = c.r(0);
    if (s_notice_mine) {
        // give the notice a few frames to come up before trusting "not showing"
        bool up = (cpu::call(s_app_notice_showing, {app}) & 0xFF) != 0;
        if (up || ++s_notice_frames < 10) { c.ret(1); return; }
        c.ret(0);
        return;
    }
    u32 dlg = mem::r32(app + 0x30);
    c.ret(dlg ? (cpu::call(s_yn_active, {dlg}) & 0xFF) : 0);
}
static void hook_yesno_result(Ctx& c) {
    if (s_notice_mine) { s_notice_mine = false; c.ret(0); return; }  // "no": the manager finishes and hides
    c.ret(cpu::call(s_yn_result, {mem::r32(c.r(0) + 0x30)}));
}

// Store purchase confirmation: the BUY / UNLOCK button (StoreScreenContainer::OnBuyButtonRelease) first asks
// "Unlock X for N crystals?" with the game's own yes/no dialog; "yes" runs the original handler. Only for items
// bought with crystals that the player can afford (free items and the not-enough path are left as they are).
static u32 s_buy_orig, s_buy_self, s_buy_pending, s_buy_text, s_app_get, s_gdm_get2, s_gems_get, s_yn_showing_fn, s_yn_result_fn;
static int s_buy_wait;
static bool s_buy_confirmed;
static void hook_buy_release(Ctx& c) {
    u32 self = c.r(0);
    u32 screen = mem::r32(self + 8), info = mem::r32(self + 0x6c);
    if (!s_buy_confirmed && !s_buy_pending && screen && info && mem::r32(screen + 0x18) == 1 && s_app_get && s_gdm_get2 && s_gems_get) {
        int price = (int)mem::r32(info + 0x14);
        int gems = (int)cpu::call(s_gems_get, {cpu::call(s_gdm_get2, {})});
        u32 app = cpu::call(s_app_get, {});
        if (price > 0 && gems >= price && app) {
            std::u32string name;
            if (u32 np = mem::r32(info + 0x24))
                for (u32 i = 0; i < 64; i++) { u32 ch = mem::r32(np + i * 4); if (!ch) break; name += (char32_t)ch; }
            std::string num = std::to_string(price);
            for (int i = (int)num.size() - 3; i > 0; i -= 3) num.insert((size_t)i, ",");
            std::u32string t = U"Unlock " + name + U" for ";
            for (char ch : num) t += (char32_t)ch;
            t += U" crystals?";
            if (!s_buy_text) s_buy_text = mem::static_alloc(160 * 4);
            if (t.size() > 159) t.resize(159);
            for (size_t i = 0; i <= t.size(); i++) mem::w32(s_buy_text + (u32)i * 4, i < t.size() ? (u32)t[i] : 0);
            cpu::call(s_yesno_show_orig, {app, s_buy_text, 1});
            s_buy_pending = self;
            s_buy_wait = 0;
            log_info("[store] confirm purchase: price %d, crystals %d", price, gems);
            c.ret(0);
            return;
        }
    }
    s_buy_confirmed = false;
    cpu::call(s_buy_orig, {self});
    c.ret(0);
}
static void store_confirm_tick() {
    if (!s_buy_pending) return;
    u32 app = cpu::call(s_app_get, {});
    if (!app) { s_buy_pending = 0; return; }
    bool up = (cpu::call(s_yn_showing_fn, {app}) & 0xFF) != 0;
    if (up || ++s_buy_wait < 10) return;
    bool yes = (cpu::call(s_yn_result_fn, {app}) & 0xFF) != 0;
    u32 self = s_buy_pending;
    s_buy_pending = 0;
    log_info("[store] purchase %s", yes ? "confirmed" : "cancelled");
    if (yes) { s_buy_confirmed = true; cpu::call(s_buy_self, {self}); }
}

static float widget_alpha(u32 w) {
    u32 r = cpu::call(mem::r32(mem::r32(w) + 0xc), {w});
    if (!r || !s_rend_alpha) return 1.f;
    u32 v = cpu::call(s_rend_alpha, {r});
    float f; memcpy(&f, &v, 4);
    return std::clamp(f, 0.f, 1.f);
}

// Level 1-1's script turns jumping off in the intro and only back on at the jump tutorial, so A was dead while the
// player already had control. Keep it off for the intro itself, then turn it on as soon as the player can move.
// (These are the only two uses of the switch in the game's scripts.)
static std::atomic<bool> g_jump_unlock_pending{false};
static u32 s_set_input_enabled;
static void set_jumping_enabled(u32 pl, bool on) {
    static u32 name = [] { u32 a = mem::static_alloc(16); const char* n = "jumpButton"; for (u32 i = 0; i <= std::strlen(n); i++) mem::w8(a + i, (u8)n[i]); return a; }();
    mem::w8(pl + 0x83, on ? 1 : 0);
    if (u32 pad = game_pad()) cpu::call(s_set_input_enabled, {pad, name, on ? 1u : 0u});
}
static void hook_set_jumping_enabled(Ctx& c) {
    u32 pl = c.r(0);
    bool on = c.r(1) & 0xFF;
    if (g_verbose) log_info("[jump] f%u script turns jumping %s", g_frame, on ? "on" : "off");
    g_jump_unlock_pending = !on;
    set_jumping_enabled(pl, on);
    c.ret(0);
}

static void hud_frame() {
    Pad p = merged_pad();
    static Pad prev;
    auto edge = [&](bool now, bool before) { return now && !before; };
    u32 pad = game_pad();
    u32 listener = pad ? mem::r32(pad + 0xc) : 0;
    u32 pause_w = 0, summon_w = 0, ihtp_w = 0;
    if (listener) {
        u32 id_pause = mem::r32(listener + 0xc), id_summon = mem::r32(listener + 0x10), id_ihtp = mem::r32(listener + 0x1c);
        for (u32 off : {0x1cu, 0x28u, 0x2cu}) {  // HemanGamePad: pause, summon, IHTP buttons
            u32 w = mem::r32(pad + off);
            if (!w || !menu::widget_live(w)) continue;
            u32 id = mem::r32(w + 0x58);
            if (id == id_pause) pause_w = w; else if (id == id_summon) summon_w = w; else if (id == id_ihtp) ihtp_w = w;
        }
    }
    bool in_level = pause_w && mem::r8(pause_w + 0x2c);
    if (g_verbose) {
        static int last = -1;
        int now = (pause_w ? 1 : 0) | (summon_w ? 2 : 0) | (ihtp_w ? 4 : 0);
        if (pad && now != last) log_info("[hud] live buttons: pause=%d summon=%d ihtp=%d", now & 1, (now >> 1) & 1, (now >> 2) & 1);
        last = pad ? now : -1;
    }
    g_in_level = in_level;
    if (g_jump_unlock_pending && in_level && !g_input_blocked && g_tick - g_hang_tick >= 3)
        if (u32 pl = current_player()) {
            g_jump_unlock_pending = false;
            set_jumping_enabled(pl, true);
            if (g_verbose) log_info("[jump] f%u player has control: jumping on", g_frame);
        }
    bool menu_up = menu::g_blocking_menu;

    // Man-at-Arms (and Swiftwind) are aimed on a touch pad the game swaps in while the summon is active
    // (HemanGamePad +0x24, handler SummonPadManAtArms at +0x40). Drive that handler exactly like a finger:
    // press (starts the charge) -> drag in the aim direction -> release (shoots along end - start).
    u32 tp = pad ? mem::r32(pad + 0x24) : 0, h = pad ? mem::r32(pad + 0x40) : 0;
    bool maa = in_level && tp && h && mem::r32(h) == s_vt_maa && mem::r8(h + 0x2c) && mem::r32(tp + 0xd0) == h &&  // the pad currently routes to this handler
              
               mem::r8(tp + 0x2c) && mem::r8(tp + 0x68);
    static bool maa_down = false;
    static int flick_frames = 0;
    static float flick_dx = 0, flick_dy = 0;
    auto aim = [&](float* dx, float* dy) {
        float x = 0, y = 0;
        if (p.dl) x -= 1; if (p.dr) x += 1; if (p.du) y -= 1; if (p.dd) y += 1;
        if (x == 0 && y == 0 && std::sqrt(p.lx * p.lx + p.ly * p.ly) > 0.4f) { x = p.lx; y = p.ly; }
        if (x == 0 && y == 0) x = player_facing() == 0 ? 1.f : -1.f;  // straight ahead
        float m = std::sqrt(x * x + y * y);
        *dx = x / m; *dy = y / m;
    };
    auto pt = [&](int i, float x, float y) { mem::wf(s_pts + i * 8, x); mem::wf(s_pts + i * 8 + 4, y); return s_pts + i * 8; };
    auto shoot = [&](float dx, float dy) {
        u32 e = pt(1, 568 + dx * 160, 320 + dy * 160);
        cpu::call(s_maa_dragged, {h, tp, e});
        cpu::call(s_maa_released, {h, tp, e});
        if (g_verbose) log_info("[summon] shoot dir %.2f,%.2f -> state %u", dx, dy, mem::r32(h + 0x28));
    };
    if (maa && !menu_up) {
        bool fire = p.attack || p.summon;
        if (!maa_down && !flick_frames && (edge(p.attack, prev.attack) || edge(p.summon, prev.summon))) {
            cpu::call(s_maa_pressed, {h, tp, pt(0, 568, 320)});
            maa_down = true;
            g_attack_press_ns = 0;  // the press belongs to Man-at-Arms, not He-Man
            if (g_verbose) log_info("[summon] aim start -> state %u", mem::r32(h + 0x28));
        } else if (maa_down && !fire) {
            float dx, dy;
            aim(&dx, &dy);
            shoot(dx, dy);
            maa_down = false;
        }
        // right stick flick: an instant shot in the flicked direction
        float rmag = std::sqrt(p.rx * p.rx + p.ry * p.ry), pmag = std::sqrt(prev.rx * prev.rx + prev.ry * prev.ry);
        if (!maa_down && !flick_frames && rmag > 0.6f && pmag <= 0.6f) {
            flick_dx = p.rx / rmag; flick_dy = p.ry / rmag;
            cpu::call(s_maa_pressed, {h, tp, pt(0, 568, 320)});
            flick_frames = 1;
        } else if (flick_frames) {
            shoot(flick_dx, flick_dy);
            flick_frames = 0;
        }
    } else {
        maa_down = false;
        flick_frames = 0;
    }
    g_maa_active = maa;

    // HUD buttons through the game's own listener (respecting its enabled state)
    if (pad && in_level && !menu_up) {
        bool visible = mem::r32(pad) == s_vt_visible;
        if (edge(p.pause, prev.pause)) press_listener_button(pad, visible, 0xc, 0);
        if (!maa && edge(p.summon, prev.summon)) press_listener_button(pad, visible, 0x10, s_summon_name);
        if (!maa && edge(p.ihtp, prev.ihtp)) press_listener_button(pad, visible, 0x1c, s_ihtp_name);
    }
    // Orko's Game of Chance
    u32 orko = g_orko;
    bool orko_up = orko && g_frame - g_orko_frame <= 2;
    u32 orko_state = orko_up ? mem::r32(orko + 4) : 0;
    menu::g_orko_active = orko_up && (orko_state == 3 || orko_state == 5);
    if (orko_up && g_verbose) {
        static u32 last = 99;
        if (orko_state != last) log_info("[orko] state %u", orko_state);
        last = orko_state;
    }
    if (orko_up && edge(p.menu_a, prev.menu_a) && s_orko_pressed) {
        // the hint shows a right-to-left swipe across the crystal ball
        cpu::call(s_orko_pressed, {orko, pt(0, 700, 400)});
        cpu::call(s_orko_dragged, {orko, pt(1, 568, 400)});
        cpu::call(s_orko_dragged, {orko, pt(2, 436, 400)});
        cpu::call(s_orko_released, {orko, pt(2, 436, 400)});
        if (g_verbose) log_info("[orko] A in state %u -> state %u", orko_state, mem::r32(orko + 4));
    }
    prev = p;

    // glyphs in the bottom-right corner of each HUD button
    std::vector<HudGlyph> gl;
    if (in_level && !menu_up && s_w_abs_x) {
        float hud_a = menu::hud_alpha();  // the buttons' art lives in the HUD layer, which fades in at level start
        float tr[4];
        bool tip = menu::tip_panel(tr);
        auto add = [&](u32 w, int glyph, bool usable) {
            if (!w || !mem::r8(w + 0x2c)) return;
            float x = wf_call(s_w_abs_x, w), y = wf_call(s_w_abs_y, w), wd = mem::rf(w + 0x1c), ht = mem::rf(w + 0x20);
            float sz = 40;
            if (tip && x + wd > tr[0] && x < tr[0] + tr[2] && y + ht > tr[1] && y < tr[1] + tr[3]) return;  // under the Sorceress's tip
            float a = hud_a * widget_alpha(w) * (usable ? 1.f : 0.45f);  // fades in and out with its button
            if (a > 0.02f) gl.push_back({x + wd - sz + 2, y + ht - sz + 2, sz, a, glyph});
        };
        add(pause_w, bindings::button_for(bindings::PAUSE), mem::r8(pause_w + 0x68));
        if (!maa) {
            add(ihtp_w, bindings::button_for(bindings::IHTP), ihtp_w && mem::r8(ihtp_w + 0x68));
            add(summon_w, bindings::button_for(bindings::SUMMON), summon_w && mem::r8(summon_w + 0x68));
        } else {
            // Man-at-Arms is waiting for a shot: X (or B) fires, beside the game's swipe hint at the bottom centre
            gl.push_back({418, 562, 48, 1.f, bindings::button_for(bindings::ATTACK)});
        }
    }
    // the chained-He-Man tutorial (1-1): its thumb art is blanked (texpatch); the attack button frees him, so its
    // glyph pulses under him while the tutorial takes input (it pauses input briefly after each pull)
    if (u32 since = g_tick - g_hang_tick; since < 45 && !menu_up) {
        float t = (float)(platform::now_ns() % 1000000000LL) / 1e9f;
        float sz = 70 * (std::fmod(t * 3.f, 1.f) < 0.5f ? 1.f : 0.86f);
        float a = since < 30 ? 1.f : (45 - since) / 15.f;
        gl.push_back({568 - sz / 2, 330 - sz / 2, sz, a, bindings::button_for(bindings::ATTACK)});
    }
    std::lock_guard<std::mutex> lk(g_glyph_mtx);
    g_glyphs.swap(gl);
}

static void dbg_slot(const char* when, u32 gid) {
    u32 s4 = gid + 4 * SLOT, s3 = gid + 3 * SLOT;
    log_info("[pad] %s f=%u s4: ph=%u prev=%u gest=%u act=%u hold=%.2f pos=%.2f,%.2f | s3 ph=%u", when, g_frames.load(), mem::r32(s4 + 0x14),
             mem::r32(s4 + 0x10), mem::r32(s4 + 0x1c), mem::r32(s4 + 0x20), mem::rf(s4 + 0x28), mem::rf(s4), mem::rf(s4 + 4), mem::r32(s3 + 0x14));
}
static void hook_gameinputdata_tick(Ctx& c) {
    u32 gid = c.r(0), dt = c.r(1);
    g_last_gameplay_frame = g_frames.load();
    if (g_dbg > 0) dbg_slot("pre ", gid);
    for (u32 i = 0; i < 5; i++) cpu::call(s_inputdata_tick, {gid + i * SLOT, dt});
    if (g_dbg > 0) dbg_slot("tick", gid);
    apply(gid);
    if (g_dbg > 0) { dbg_slot("post", gid); g_dbg--; }
}

void init() {
    s_inputdata_tick = need("_ZN9InputData4tickEf");
    s_gameui_get = need("_ZN6GameUI3getEv");
    s_gameui_getpad = need("_ZN6GameUI10getGamePadEv");
    s_gpc_get = need("_ZN15GameplayContext3getEv");
    s_gpc_gameui = need("_ZN15GameplayContext9getGameUIEv");
    s_vt_visible = need("_ZTV14VisibleGamePad") + 8;
    s_vt_default = need("_ZTV14DefaultGamePad") + 8;
    s_cached_get = need("_ZN17CachedGameObjects3getEv");
    s_get_player = need("_ZN17CachedGameObjects9getPlayerEi");
    s_extract_player = need("_ZN16CPlayerCharacter22extractPlayerComponentEPN4helo12GoGameObjectE");
    s_get_facing = need("_ZN16CPlayerCharacter24getPlayerFacingDirectionEv");
    s_sp_release = need("_ZN5boost6detail15sp_counted_base7releaseEv");
    s_listener_released_default = need("_ZN28DefaultGamePadButtonListener10onReleasedEPN4helo6Point2EPNS0_6widget7WButtonE");
    s_listener_released_visible = need("_ZN28VisibleGamePadButtonListener10onReleasedEPN4helo6Point2EPNS0_6widget7WButtonE");
    s_pad_input_enabled = need("_ZN7GamePad15getInputEnabledEPKc");
    s_summon_name = need("_ZN26HemanGamePadButtonListener18SUMMON_BUTTON_NAMEE");
    s_ihtp_name = need("_ZN26HemanGamePadButtonListener16IHTP_BUTTON_NAMEE");
    s_vt_maa = need("_ZTV18SummonPadManAtArms") + 8;
    s_maa_pressed = need("_ZN18SummonPadManAtArms9onPressedEPN4helo6widget9WTouchPadEPKNS0_6Point2E");
    s_maa_dragged = need("_ZN18SummonPadManAtArms9onDraggedEPN4helo6widget9WTouchPadEPKNS0_6Point2E");
    s_maa_released = need("_ZN18SummonPadManAtArms10onReleasedEPN4helo6widget9WTouchPadEPKNS0_6Point2E");
    s_w_abs_x = need("_ZN4helo6widget6Widget20getAbsolutePositionXEv");
    s_w_abs_y = need("_ZN4helo6widget6Widget20getAbsolutePositionYEv");
    s_pts = mem::static_alloc(32);
    s_invalidate_swipes = need("_ZN16CPlayerCharacter16invalidateSwipesEv");
    s_scratch = mem::static_alloc(16);
    s_fake_button = mem::static_alloc(0x80);
    s_point = mem::static_alloc(8);
    u32 tick = need("_ZN13GameInputData4tickEf");
    if (tick && s_inputdata_tick) hook_thumb(tick, hook_gameinputdata_tick, "hook:GameInputData::tick");
    s_gs_get = need("_ZN11GameSystems3getEv");
    s_gs_input = need("_ZN11GameSystems15getInputManagerEv");
    s_gim_data = need("_ZN16GameInputManager16getGameInputDataEv");
    s_gim_locked = need("_ZN16GameInputManager13isInputLockedEv");
    s_gim_enabled = need("_ZN16GameInputManager15getEnabledInputEv");
    if (s_gs_get && s_gs_input && s_gim_data) {
        if (u32 f = need("_ZN14DefaultGamePad19getAttackInputStateEv")) hook_thumb(f, hook_default_attack, "hook:DefaultGamePad::getAttackInputState");
        if (u32 f = need("_ZN14VisibleGamePad19getAttackInputStateEv")) hook_thumb(f, hook_visible_attack, "hook:VisibleGamePad::getAttackInputState");
        if (u32 f = need("_ZN14DefaultGamePad12getJumpValueEv")) hook_thumb(f, hook_default_jump, "hook:DefaultGamePad::getJumpValue");
        if (u32 f = need("_ZN14VisibleGamePad12getJumpValueEv")) hook_thumb(f, hook_visible_jump, "hook:VisibleGamePad::getJumpValue");
        s_set_input_enabled = need("_ZN7GamePad15setInputEnabledEPKch");
        if (u32 f = need("_ZN16CPlayerCharacter17setJumpingEnabledEh")) hook_thumb(f, hook_set_jumping_enabled, "hook:CPlayerCharacter::setJumpingEnabled");
        s_tip_close = need("_ZN19CutsceneTutorialDlg5closeEv");
        s_tip_showing = need("_ZN19CutsceneTutorialDlg9isShowingEv");
        if (u32 f = need("_ZN19CutsceneTutorialDlg4showEv"); f && s_tip_close && s_tip_showing)
            s_tip_show_orig = hook_thumb_keep(f, hook_tip_show, "hook:CutsceneTutorialDlg::show");
        if (u32 f = need("_ZN16CPlayerCharacter18setJumpSwipeActiveEh")) hook_thumb(f, hook_set_jump_swipe_active, "hook:CPlayerCharacter::setJumpSwipeActive");
        s_set_next_state = need("_ZN16CPlayerCharacter18setNextPlayerStateEih");
        u32 land = need("_ZN30CPlayerCharacterHeManStateLand10customTickEfi");
        // relocation is only safe for the exact prologue we checked: push {r4-r6,lr}; ldrb.w r5,[r0,#0x24]; mov r4,r0
        if (land && s_set_next_state && mem::r16(land & ~1u) == 0xB570 && mem::r16((land & ~1u) + 2) == 0xF890 && mem::r16((land & ~1u) + 6) == 0x4604)
            s_land_orig = hook_thumb_keep(land, hook_land_tick, "hook:HeManStateLand::customTick");
    }
    // In-app-purchase upsells after finishing a level ("SPECIAL OFFER! Gem Doubler" / Colossal Pack): the store
    // doesn't exist in this port, so tell the game they have already been shown and it skips straight on.
    for (const char* n : {"_ZN13GSAppDelegate23hasShownGemDoublerPromoEv", "_ZN13GSAppDelegate25hasShownColossalPackPromoEv"})
        if (u32 f = need(n)) hook_thumb(f, [](Ctx& c) { c.ret(1); }, n);
    // "Not enough crystals ... or would you rather get some from the store now?" (store, in-level shop, lore):
    // the gem shop doesn't exist in this port, so the yes/no prompt becomes the game's one-button notice.
    // The purchase manager still runs its own flow: it waits for the notice to close, reads "no" and finishes,
    // and the screen that asked comes back as usual.
    if (u32 f = need("_ZN23DeveloperConsoleAndroid9onPressedEi")) hook_thumb(f, hook_console_key, "hook:DeveloperConsoleAndroid::onPressed");
    if (u32 f = need("_ZN13GSAppDelegate21showSystemYesNoDialogEPKwh")) {
        u32 a = f & ~1u;
        u32 f2 = need("_ZN13GSAppDelegate26isShowingSystemYesNoDialogEv"), f3 = need("_ZN13GSAppDelegate23getSystemDlgYesNoResultEv");
        s_yn_active = need("_ZN14SystemYesNoDlg8isActiveEv");
        s_yn_result = need("_ZN14SystemYesNoDlg9getResultEv");
        s_app_notice = need("_ZN13GSAppDelegate16showSystemDialogEPKwhhh");
        s_app_notice_showing = need("_ZN13GSAppDelegate21isShowingSystemDialogEv");
        if (f2 && f3 && s_yn_active && s_yn_result && s_app_notice && s_app_notice_showing &&
            mem::r16(a) == 0xE92D && mem::r16(a + 4) == 0x6843 && mem::r16(a + 6) == 0xB086) {
            s_yesno_show_orig = hook_thumb_keep(f, hook_yesno_show, "hook:GSAppDelegate::showSystemYesNoDialog");
            hook_thumb(f2, hook_yesno_showing, "hook:GSAppDelegate::isShowingSystemYesNoDialog");
            hook_thumb(f3, hook_yesno_result, "hook:GSAppDelegate::getSystemDlgYesNoResult");
            s_yn_showing_fn = f2;
            s_yn_result_fn = f3;
            s_app_get = need("_ZN13GSAppDelegate11getInstanceEv");
            s_gdm_get2 = need("_ZN9SingletonI15GameDataManagerE11getInstanceEv");
            s_gems_get = need("_ZN15GameDataManager35getCurrentAmountOfPointsFromProfileEv");
            u32 b = need("_ZN20StoreScreenContainer18OnBuyButtonReleaseEv");
            u32 ba = b & ~1u;
            // first 8 bytes: push {r4-r7,lr}; mov r4,r0; sub sp,#0x4c; ldr r0,[r0,#8] (nothing PC-relative)
            if (b && s_app_get && s_gdm_get2 && s_gems_get && mem::r16(ba) == 0xB5F0 && mem::r16(ba + 2) == 0x4604 && mem::r16(ba + 4) == 0xB093) {
                s_buy_self = b;
                s_buy_orig = hook_thumb_keep(b, hook_buy_release, "hook:StoreScreenContainer::OnBuyButtonRelease");
            } else log_info("[store] OnBuyButtonRelease not as expected; no purchase confirmation");
        }
    }
    if (u32 f = need("_ZN16StateOptionsMenu20requestConfigGamepadEv")) hook_thumb(f, hook_options_gamepad, "hook:StateOptionsMenu::requestConfigGamepad");
    if (u32 f = need("_ZN16StateOptionsMenu17requestConfigGameEv")) hook_thumb(f, hook_options_title_music, "hook:StateOptionsMenu::requestConfigGame");
    // HELP showed the touch-screen tutorial pages: it opens the Controls page too (both heroes' moves, by tab)
    if (u32 f = need("_ZN16StateOptionsMenu15requestGotoHelpEv")) hook_thumb(f, hook_options_gamepad, "hook:StateOptionsMenu::requestGotoHelp");
    if (u32 vt = need("_ZTVN4helo8TextDataE")) s_vt_textdata = vt + 8;
    {
        u32 f = need("_ZN4helo8TextData10customLoadEP12_helo_file_t");
        s_wstring_assign = need("_ZN4helo7wstring6assignEPKw");
        u32 a = f & ~1u;
        // the first 8 bytes are relocated: push.w {r4-r8,lr}; sub sp,#16; mov r8,r0 (nothing PC-relative)
        if (f && s_wstring_assign && mem::r16(a) == 0xE92D && mem::r16(a + 4) == 0xB084 && mem::r16(a + 6) == 0x4680)
            s_textdata_load_orig = hook_thumb_keep(f, hook_textdata_load, "hook:helo::TextData::customLoad");
        else log_info("[gamepad] TextData::customLoad not as expected; touch wording left as it is");
    }
    {
        s_w_set_visible = need("_ZN4helo6widget6Widget10setVisibleEh");
        s_w_set_input = need("_ZN4helo6widget6Widget15setInputEnabledEh");
        s_label_set_text_w = need("_ZN4helo6widget6WLabel7setTextEPKw");
        u32 f = need("_ZN20StoreScreenContainer15refreshWithItemEPN11StoreScreen13StoreItemInfoEh");
        u32 a = f & ~1u;
        // push.w {r4-r10,lr}; ldr r6,[pc,#..]; sub sp,#0x48
        if (f && s_w_set_visible && s_w_set_input && s_label_set_text_w && mem::r16(a) == 0xE92D &&
            (mem::r16(a + 4) & 0xF800) == 0x4800 && mem::r16(a + 6) == 0xB092) {
            auto wstr = [](const char* t) {
                size_t n = strlen(t);
                u32 p = mem::static_alloc((u32)(n + 1) * 4);
                for (size_t i = 0; i <= n; i++) mem::w32(p + (u32)i * 4, (u32)(unsigned char)t[i]);
                return p;
            };
            s_dashes = wstr("------");
            s_empty_w = wstr("");
            s_store_refresh_orig = hook_thumb_keep_lit(f, hook_store_refresh, "hook:StoreScreenContainer::refreshWithItem");
        } else log_info("[store] refreshWithItem not as expected; money items keep their button");
    }
    if (u32 f = need("_ZN17WorldSelectScreen14getShowHelpDlgEv")) hook_thumb(f, hook_wm_show_help, "hook:WorldSelectScreen::getShowHelpDlg");
    if (u32 f = need("alSourcef"), q = need("alSourceQueueBuffers"); f && q) {
        u32 a = f & ~1u, b = q & ~1u;
        // only for the exact code we checked (nothing PC-relative in the first, one literal load in the second)
        if (mem::r16(a) == 0xB570 && mem::r16(a + 2) == 0xB082 && mem::r16(b) == 0xE92D && (mem::r16(b + 4) & 0xF800) == 0x4800 && mem::r16(b + 6) == 0xB08B) {
            s_al_sourcef_orig = hook_thumb_keep(f, hook_al_sourcef, "hook:alSourcef");
            s_al_queue_orig = hook_thumb_keep_lit(q, hook_al_queue, "hook:alSourceQueueBuffers");
        } else log_info("[title] AL source functions not as expected; the title music option is off");
    }
    if (u32 f = need("alListenerf")) {
        u32 a = f & ~1u;
        // first 8 bytes: push {r4-r6,lr}; vpush {d8}; mov r5,r0 (nothing PC-relative)
        if (mem::r16(a) == 0xB570 && mem::r16(a + 2) == 0xED2D && mem::r16(a + 6) == 0x4605)
            audiofx::listenerf_orig = hook_thumb_keep(f, hook_al_listenerf, "hook:alListenerf");
        else log_info("[audio] alListenerf not as expected; no headroom");
    }
    {
        u32 f = need("_ZN25MSCGroupIconReelCellEntry8drawTextEPN4helo4FontEPKwfff"), fa = f & ~1u;
        s_font_scale = need("_ZN4helo4Font8setScaleEff");
        if (f && s_font_scale && mem::r16(fa) == 0xB5F0 && mem::r16(fa + 2) == 0xB083 && mem::r16(fa + 4) == 0x4607 && mem::r16(fa + 6) == 0x460C)
            s_tile_text_orig = hook_thumb_keep(f, hook_tile_text, "hook:MSCGroupIconReelCellEntry::drawText");
    }
    if (getenv("HEMAN_STATELOG")) {
        u32 f = need("_ZN16CPlayerCharacter18setNextPlayerStateEih"), fa = f & ~1u;
        if (f && mem::r16(fa) == 0xE92D && mem::r16(fa + 4) == 0x4604 && mem::r16(fa + 6) == 0xB086)
            s_set_next_orig = hook_thumb_keep(f, hook_set_next, "hook:CPlayerCharacter::setNextPlayerState");
    }
    {
        u32 f = need("_ZN10LoreFinder5paintEP11RenderLayerP10Renderer2D");
        s_spr_scale = need("_ZN4helo12SpritePlayer14setCustomScaleEff");
        s_spr_color = need("_ZN4helo12SpritePlayer12setUserColorEffff");
        s_spr_offset = need("_ZN4helo12SpritePlayer15setCustomOffsetEff");
        s_spr_alpha = need("_ZN4helo12SpritePlayer13getUserColorAEv");
        s_spr_paint = need("_ZN4helo12SpritePlayer5paintEv");
        s_feature_on = need("_ZN15GameDataManager18getActivationValueE11FeatureType");
        s_lore_gdm = need("_ZN9SingletonI15GameDataManagerE11getInstanceEv");
        u32 d = need("_ZN16CPlayerCharacter18onPlayerTakeDamageEff"), x = need("_ZN15GameplayContext16exitRunningStateENS_20GameplayContextStateE");
        // push.w {r4-r8,lr}; vpush {d8}  /  str r1,[r0,#40]; subs r1,#8; push {r4,lr}; cmp r1,#5
        if (d && mem::r16(d & ~1u) == 0xE92D && mem::r16((d & ~1u) + 4) == 0xED2D) s_take_damage_orig = hook_thumb_keep(d, hook_take_damage, "hook:CPlayerCharacter::onPlayerTakeDamage");
        if (x && mem::r16(x & ~1u) == 0x6281 && mem::r16((x & ~1u) + 6) == 0x2905) s_exit_running_orig = hook_thumb_keep(x, hook_exit_running, "hook:GameplayContext::exitRunningState");
        if (f && s_spr_scale && s_spr_color && s_spr_offset && s_spr_alpha && s_spr_paint) hook_thumb(f, hook_lore_paint, "hook:LoreFinder::paint");
    }
    if (getenv("HEMAN_LORELOG")) {
        s_gdm_get_lore = need("_ZN9SingletonI15GameDataManagerE11getInstanceEv");
        s_activation = need("_ZN15GameDataManager18getActivationValueE11FeatureType");
        s_sync_inv_orig = hook_thumb_keep(need("_ZN15GameItemManager18synchWithInventoryEN5boost10shared_ptrI9InventoryEE"), hook_sync_inv, "hook:synchWithInventory");
        s_lore_tick_orig = hook_thumb_keep(need("_ZN10LoreFinder4tickEf"), hook_lore_tick, "hook:LoreFinder::tick");
        s_lore_loaded_orig = hook_thumb_keep(need("_ZN13CLoreFragment4tickEf"), hook_lore_piece, "hook:CLoreFragment::tick");
    }
    if (getenv("HEMAN_SNDLOG")) {
        // OpenALSoundManager::customPlaySound, through its vtable slot (its prologue loads a PC-relative literal)
        u32 vt = need("_ZTV18OpenALSoundManager"), f = need("_ZN18OpenALSoundManager15customPlaySoundEPKSs");
        if (vt && f && (mem::r32(vt + 8 + 0x68) & ~1u) == (f & ~1u)) {
            s_defer_play_orig = mem::r32(vt + 8 + 0x68);
            mem::w32(vt + 8 + 0x68, cpu::make_thunk(hook_defer_play, "hook:customPlaySound"));
        }
        if (u32 g = need("_ZN12SoundManager15addDeferredPlayEPKSs")) s_defer_add_orig = hook_thumb_keep(g, hook_defer_add, "hook:addDeferredPlay");
    }
    if (u32 f = need("_ZN23GameOverTransition_Orko4tickEf")) s_orko_tick_orig = hook_thumb_keep(f, hook_orko_tick, "hook:GameOverTransition_Orko::tick");
    s_orko_pressed = need("_ZN23GameOverTransition_Orko22OnPressed_SwipeControlEPKN4helo6Point2E");
    s_orko_dragged = need("_ZN23GameOverTransition_Orko22OnDragged_SwipeControlEPKN4helo6Point2E");
    s_orko_released = need("_ZN23GameOverTransition_Orko23OnReleased_SwipeControlEPKN4helo6Point2E");
    s_rend_alpha = need("_ZN4helo6widget16WidgetRenderable8getAlphaEv");
    s_hang_next = need("_ZN4helo14StateComponent12setNextStateEi");
    s_hang_inactive = need("_ZN28MultitouchHangTutorialStates8INACTIVEE");
    s_hang_left = need("_ZN28MultitouchHangTutorialStates10LEFTACTIVEE");
    s_hang_right = need("_ZN28MultitouchHangTutorialStates11RIGHTACTIVEE");
    s_hang_active = need("_ZN28MultitouchHangTutorialStates6ACTIVEE");
    if (s_hang_next && s_hang_inactive && s_hang_left && s_hang_right && s_hang_active)
        if (u32 f = need("_ZN23CMultitouchHangTutorial15getInputEnabledEv")) hook_thumb(f, hook_hang_get_input_enabled, "hook:HangTutorial::getInputEnabled");
    menu::init();
}

// Back (B / Select / Esc / E): with a two-button dialog up it presses that dialog's cancel button, else it is
// Android's Back key.
static void push_back_key(bool down) {
    if (menu::cancel_dialog(down)) return;
    push_key(4, down);
}

// ------------------------------------------------------------- SDL side (main thread)
static void read_pad() {
    if (!g_pad) return;
    auto ax = [](Sint16 v) { return v / 32767.0f; };
    Pad p;
    p.lx = ax(SDL_GetGamepadAxis(g_pad, SDL_GAMEPAD_AXIS_LEFTX));
    p.ly = ax(SDL_GetGamepadAxis(g_pad, SDL_GAMEPAD_AXIS_LEFTY));
    p.rx = ax(SDL_GetGamepadAxis(g_pad, SDL_GAMEPAD_AXIS_RIGHTX));
    p.ry = ax(SDL_GetGamepadAxis(g_pad, SDL_GAMEPAD_AXIS_RIGHTY));
    p.lt = ax(SDL_GetGamepadAxis(g_pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
    p.rt = ax(SDL_GetGamepadAxis(g_pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
    auto b = [](SDL_GamepadButton btn) { return SDL_GetGamepadButton(g_pad, btn); };
    p.dl = b(SDL_GAMEPAD_BUTTON_DPAD_LEFT); p.dr = b(SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
    p.du = b(SDL_GAMEPAD_BUTTON_DPAD_UP); p.dd = b(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    // every button, in bindings::Button order, then each action reads the button it is bound to
    bool held[bindings::BUTTON_COUNT] = {
        b(SDL_GAMEPAD_BUTTON_SOUTH), b(SDL_GAMEPAD_BUTTON_EAST), b(SDL_GAMEPAD_BUTTON_WEST),
        b(SDL_GAMEPAD_BUTTON_NORTH), b(SDL_GAMEPAD_BUTTON_START), b(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER),
        b(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER), p.lt > 0.5f, p.rt > 0.5f, b(SDL_GAMEPAD_BUTTON_BACK)};
    auto act = [&](bindings::Action a) { return held[bindings::button_for(a)]; };
    p.menu_a = held[bindings::accept_button()];
    p.jump = act(bindings::JUMP);
    p.attack = act(bindings::ATTACK);
    // specials = the game's swipe directions (see apply): forward = Axe Throw, back = Thunder Punch,
    // down = Tornado Spin (ground) / Aerial Smash (falling)
    p.special_fwd = act(bindings::AXE_THROW);
    p.special_back = act(bindings::THUNDER_PUNCH);
    p.smash = act(bindings::TORNADO);
    p.summon = act(bindings::SUMMON);  // HUD portrait
    p.ihtp = act(bindings::IHTP);      // HUD sword
    p.pause = act(bindings::PAUSE);
    // presses are noted the moment they happen (read_pad runs on every controller event), so a quick tap
    // between two game ticks is never lost
    static bool was_jump = false, was_attack = false;
    if (p.jump && !was_jump) note_jump_press();
    if (p.attack && !was_attack) note_attack_press();
    was_jump = p.jump; was_attack = p.attack;
    menu::on_stick(p.lx, p.ly);
    std::lock_guard<std::mutex> lk(g_mtx);
    g_pad_state = p;
}

// Every connected controller is open; the one last used drives the game and decides the button pictures.
static std::vector<SDL_Gamepad*> g_pads;
static void use_pad(SDL_Gamepad* pad) {
    if (g_pad == pad) return;
    g_pad = pad;
    if (!pad) {  // keeps the last pictures
        std::lock_guard<std::mutex> lk(g_mtx);
        g_pad_state = Pad{};
        return;
    }
    // what is printed on the bottom button tells the families apart (SDL knows it for most controllers)
    SDL_GamepadButtonLabel l = SDL_GetGamepadButtonLabel(pad, SDL_GAMEPAD_BUTTON_SOUTH);
    bindings::Style s = l == SDL_GAMEPAD_BUTTON_LABEL_CROSS ? bindings::PLAYSTATION
                        : l == SDL_GAMEPAD_BUTTON_LABEL_B   ? bindings::SWITCH : bindings::XBOX;
    static const char* names[] = {"Xbox", "PlayStation", "Switch"};
    log_info("controller in use: %s (%s buttons)", SDL_GetGamepadName(pad), names[s]);
    controls::set_detected(s);
}
void note_device(const SDL_Event& ev) {
    auto find = [](SDL_JoystickID id) {
        for (SDL_Gamepad* p : g_pads) if (SDL_GetGamepadID(p) == id) return p;
        return (SDL_Gamepad*)nullptr;
    };
    switch (ev.type) {
    case SDL_EVENT_GAMEPAD_ADDED:
        if (!find(ev.gdevice.which)) {
            if (SDL_Gamepad* p = SDL_OpenGamepad(ev.gdevice.which)) {
                log_info("controller connected: %s", SDL_GetGamepadName(p));
                g_pads.push_back(p);
                if (!g_pad) use_pad(p);
            }
        }
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (SDL_Gamepad* p = find(ev.gdevice.which)) {
            log_info("controller disconnected: %s", SDL_GetGamepadName(p));
            g_pads.erase(std::find(g_pads.begin(), g_pads.end(), p));
            if (g_pad == p) use_pad(g_pads.empty() ? nullptr : g_pads.back());
            SDL_CloseGamepad(p);
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (SDL_Gamepad* p = find(ev.gbutton.which)) use_pad(p);
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:  // a real push, not a drifting stick
        if (ev.gaxis.value > 20000 || ev.gaxis.value < -20000)
            if (SDL_Gamepad* p = find(ev.gaxis.which)) use_pad(p);
        break;
    default: break;
    }
}

void on_sdl_event(const SDL_Event& ev) {
    switch (ev.type) {
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        bool down = ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        bool in_menu = menu::g_blocking_menu || !g_in_level;
        // menus: the select and back buttons sit the other way round on a Switch controller
        int btn = ev.gbutton.button;
        if (bindings::accept_button() == bindings::B)
            btn = btn == SDL_GAMEPAD_BUTTON_SOUTH ? SDL_GAMEPAD_BUTTON_EAST : btn == SDL_GAMEPAD_BUTTON_EAST ? SDL_GAMEPAD_BUTTON_SOUTH : btn;
        // B is "back" in menus; inside a level (HUD up, no menu) it does whatever it is bound to
        if (btn == SDL_GAMEPAD_BUTTON_EAST && in_menu) push_back_key(down);
        // Select is "back" too, unless an action is bound to it and a level is being played
        if (ev.gbutton.button == SDL_GAMEPAD_BUTTON_BACK) {
            bool bound = false;
            for (int a = 0; a < bindings::ACTION_COUNT; a++) bound |= bindings::button_for((bindings::Action)a) == bindings::SELECT;
            if (in_menu || !bound) push_back_key(down);
        }
        menu::on_button(btn, down);
        break;
    }
    }
    read_pad();
}

void on_key(int sc, bool down, bool repeat) {
    if (sc == SDL_SCANCODE_ESCAPE || sc == SDL_SCANCODE_BACKSPACE) { if (!repeat) push_back_key(down); return; }
    // keyboard acts as a second controller
    int btn = -1;
    switch (sc) {
    case SDL_SCANCODE_LEFT: case SDL_SCANCODE_A: btn = SDL_GAMEPAD_BUTTON_DPAD_LEFT; break;
    case SDL_SCANCODE_RIGHT: case SDL_SCANCODE_D: btn = SDL_GAMEPAD_BUTTON_DPAD_RIGHT; break;
    case SDL_SCANCODE_UP: case SDL_SCANCODE_W: btn = SDL_GAMEPAD_BUTTON_DPAD_UP; break;
    case SDL_SCANCODE_DOWN: case SDL_SCANCODE_S: btn = SDL_GAMEPAD_BUTTON_DPAD_DOWN; break;
    case SDL_SCANCODE_SPACE: case SDL_SCANCODE_K: case SDL_SCANCODE_RETURN: btn = SDL_GAMEPAD_BUTTON_SOUTH; break;
    case SDL_SCANCODE_J: btn = SDL_GAMEPAD_BUTTON_WEST; break;
    case SDL_SCANCODE_L: btn = SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER; break;
    case SDL_SCANCODE_I: btn = SDL_GAMEPAD_BUTTON_LEFT_SHOULDER; break;
    case SDL_SCANCODE_E: btn = SDL_GAMEPAD_BUTTON_EAST; break;
    case SDL_SCANCODE_Q: btn = SDL_GAMEPAD_BUTTON_NORTH; break;
    case SDL_SCANCODE_P: case SDL_SCANCODE_TAB: btn = SDL_GAMEPAD_BUTTON_START; break;
    }
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        Pad& k = g_key_state;
        switch (sc) {
        case SDL_SCANCODE_LEFT: case SDL_SCANCODE_A: k.dl = down; break;
        case SDL_SCANCODE_RIGHT: case SDL_SCANCODE_D: k.dr = down; break;
        case SDL_SCANCODE_UP: case SDL_SCANCODE_W: k.du = down; break;
        case SDL_SCANCODE_DOWN: case SDL_SCANCODE_S: k.dd = down; break;
        case SDL_SCANCODE_SPACE: case SDL_SCANCODE_K: case SDL_SCANCODE_RETURN:
            if (down && !repeat && !k.jump) note_jump_press();
            k.jump = down;
            k.menu_a = down;
            break;
        case SDL_SCANCODE_J:
            if (down && !repeat && !k.attack) note_attack_press();
            k.attack = down;
            break;
        case SDL_SCANCODE_L: k.special_fwd = down; break;
        case SDL_SCANCODE_I: k.special_back = down; break;
        case SDL_SCANCODE_U: k.smash = down; break;
        case SDL_SCANCODE_E: k.summon = down; break;
        case SDL_SCANCODE_Q: k.ihtp = down; break;
        case SDL_SCANCODE_P: case SDL_SCANCODE_TAB: k.pause = down; break;
        }
    }
    if (btn >= 0 && !repeat) menu::on_button(btn, down);
    if (sc == SDL_SCANCODE_E && !repeat && (menu::g_blocking_menu || !g_in_level)) push_back_key(down);
}

void poll_host() { read_pad(); buzz_now(g_pad); }

// ---- dev: scripted taps "--tap frame:x:y" (x,y normalised 0..1) and scripted buttons
static void touch(int action, float nx, float ny) {
    int w, h;
    platform::get_render_size(&w, &h);
    InputEvent e{};
    e.type = 2; e.action = action; e.pointer_count = 1;
    e.xs[0] = nx * w; e.ys[0] = ny * h;
    e.time_ns = platform::now_ns();
    input::push(e);
}
void on_finger(long long id, int action, float x, float y) {
    struct Finger { long long id; int slot; float x, y; };
    static std::vector<Finger> fingers;
    int i = 0, n = (int)fingers.size();
    while (i < n && fingers[i].id != id) i++;
    if (action == 0) {
        int w, h;
        platform::get_render_size(&w, &h);
        if (controls::on_tap(x / w, y / h)) return;
        if (i < n || n == 4) return;
        int slot = 0;
        while (std::any_of(fingers.begin(), fingers.end(), [&](const Finger& f) { return f.slot == slot; })) slot++;
        fingers.push_back({id, slot, x, y});
        g_finger_downs++;
    } else {
        if (i == n) return;
        fingers[i].x = x; fingers[i].y = y;
    }
    // Android's motion events: 0/1 first finger down / last finger up, 5/6 another one (its index in bits 8-15), 2 move
    InputEvent e{};
    e.type = 2;
    e.pointer_count = (int)fingers.size();
    e.action = action == 2 ? 2 : e.pointer_count == 1 ? action : (5 + action) | i << 8;
    for (int k = 0; k < e.pointer_count; k++) { e.ids[k] = fingers[k].slot; e.xs[k] = fingers[k].x; e.ys[k] = fingers[k].y; }
    e.time_ns = platform::now_ns();
    input::push(e);
    if (action == 1) fingers.erase(fingers.begin() + i);
}
std::vector<ScriptKey> g_script_keys;
std::vector<FakePad> g_fake_pads;
static SDL_Joystick* g_fake = nullptr;
static void plug_in_fake(const std::string& kind) {
    SDL_VirtualJoystickDesc d;
    SDL_INIT_INTERFACE(&d);
    d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    d.naxes = SDL_GAMEPAD_AXIS_COUNT;
    d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    d.name = kind.c_str();
    d.vendor_id = kind == "xbox" ? 0x045e : kind == "switch" ? 0x057e : 0x054c;
    d.product_id = kind == "xbox" ? 0x0b12 : kind == "switch" ? 0x2009 : kind == "ps4" ? 0x09cc : 0x0ce6;
    SDL_JoystickID id = SDL_AttachVirtualJoystick(&d);
    g_fake = id ? SDL_OpenJoystick(id) : nullptr;
    if (g_fake)  // triggers rest at the low end
        for (int a : {SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER}) SDL_SetJoystickVirtualAxis(g_fake, a, -32768);
    log_info("[dev] pretend %s controller: %s", kind.c_str(), g_fake ? "in" : SDL_GetError());
}
int g_autoplay_from = 0;  // dev: frame at which autoplay starts (0 = off)
int g_unlock_at = 0;
int g_die_at = 0;  // dev: drop He-Man to 1 HP at this frame (so the next hit reaches the game-over screens)
int g_win_at = 0;  // dev: complete the current mission at this frame (summary screen)
std::vector<DevCheat> g_cheats;
void on_frame() {
    {
        static int seen_gen = 0;
        int gen = controls::generation();
        if (gen != seen_gen && !controls::is_open()) { seen_gen = gen; refresh_wording(); }
    }
    if (g_win_at && g_frame == g_win_at) {
        u32 gpc = s_gpc_get ? cpu::call(s_gpc_get, {}) : 0, f = need("_ZN15GameplayContext10doWinCheatEv");
        if (gpc && f) { cpu::call(f, {gpc}); log_info("[dev] win cheat"); }
    }
    for (auto& ch : g_cheats)
        if (ch.frame == (int)g_frame) {
            if (ch.name == "FullMeter") {  // dev: fill the hero's unused special-move energy (every move costs 0)
                if (u32 pl = current_player()) { mem::w32(pl + 0xd4, mem::r32(pl + 0xe0)); log_info("[dev] meter %.1f", mem::rf(pl + 0xe0)); }
                continue;
            }
            if (ch.name == "GiveLoreFinder" || ch.name == "GiveGemDoubler") {  // dev: what finishing the game gives
                u32 gdm = s_gdm_get2 ? cpu::call(s_gdm_get2, {}) : 0, f = need("_ZN15GameDataManager41giveNonConsumableStoreItemToGlobalProfileEPKc");
                u32 pid = need(ch.name == "GiveLoreFinder" ? "_ZN4helo18ProductIdentifiers11LORE_FINDERE" : "_ZN4helo18ProductIdentifiers11GEM_DOUBLERE");
                if (gdm && f && pid) { cpu::call(f, {gdm, mem::r32(pid)}); log_info("[dev] %s", ch.name.c_str()); }
                continue;
            }
            if (ch.name.rfind("At=", 0) == 0) {  // dev: put the hero at x,y in the level
                float x = 0, y = 0; sscanf(ch.name.c_str() + 3, "%f,%f", &x, &y);
                u32 pl = current_player(), f = need("_ZN16CPlayerCharacter11setPositionEff"), bx, by;
                std::memcpy(&bx, &x, 4); std::memcpy(&by, &y, 4);
                if (pl && f) { cpu::call(f, {pl, bx, by}); log_info("[dev] hero to %.0f,%.0f", x, y); }
                continue;
            }
            if (ch.name == "Features") {  // dev: log the profile's feature (move ownership) values
                u32 gdm = s_gdm_get2 ? cpu::call(s_gdm_get2, {}) : 0, f = need("_ZN15GameDataManager18getActivationValueE11FeatureType");
                std::string o;
                for (u32 i = 0; gdm && f && i < 0x24; i++) o += std::to_string(i) + "=" + std::to_string((int)cpu::call(f, {gdm, i})) + " ";
                log_info("[dev] features: %s", o.c_str());
                continue;
            }
            if (ch.name[0] == '@') {  // --cheat FRAME:@Program launches a game script by name
                u32 inst = need("_ZN9SingletonIN4helo9scripting14ProgramManagerEE8instanceE"), f = need("_ZN4helo9scripting14ProgramManager13launchProgramEPKch");
                static u32 buf = mem::static_alloc(64);
                for (size_t i = 0; i < 63; i++) { mem::w8(buf + (u32)i, i < ch.name.size() - 1 ? (u8)ch.name[i + 1] : 0); }
                if (inst && mem::r32(inst) && f) { static u32 ret = mem::static_alloc(8); cpu::call(f, {ret, mem::r32(inst), buf, 1}); log_info("[dev] program %s", ch.name.c_str() + 1); }
                continue;
            }
            std::string cls = "Cheat" + ch.name;
            std::string sym = "_ZN" + std::to_string(cls.size()) + cls + "3runEPN4helo9scripting7ProgramE";
            if (u32 f = need(sym.c_str())) { cpu::call(f, {0, 0}); log_info("[dev] cheat %s", ch.name.c_str()); }
        }
    if (g_verbose) {  // log He-Man's state changes by name (move testing)
        static u32 s_get_state = need("_ZN4helo12GoGameObject8getStateEv"), s_handle_ctor = need("_ZN4helo6HandleC1Ei"),
                   s_handle_str = need("_ZN4helo6Handle10getCStringEv"), s_h = mem::static_alloc(16);
        static u32 last = 0;
        u32 pl = (s_gpc_get && cpu::call(s_gpc_get, {}) && g_in_level) ? current_player() : 0, go = pl ? mem::r32(pl + 0x14) : 0;
        u32 st = go ? cpu::call(s_get_state, {go}) : 0;
        u32 id = st ? mem::r32(st + 4) : 0;
        if (id && id != last) {
            cpu::call(s_handle_ctor, {s_h, id});
            u32 cs = cpu::call(s_handle_str, {s_h});
            std::string n;
            for (u32 i = 0; cs && i < 64; i++) { u8 ch = mem::r8(cs + i); if (!ch) break; n += (char)ch; }
            log_info("[state] f%u %s", g_frame, n.c_str());
        }
        last = id;
    }
    if (g_die_at && g_frame == g_die_at) {
        // one hit point left: the next hazard is fatal and the game runs its own death -> game over flow
        u32 pl = current_player(), ih = need("_ZN16CPlayerCharacter10initHealthEi");
        if (pl && ih) { cpu::call(ih, {pl, 1}); log_info("[dev] He-Man down to 1 HP"); }
        else log_info("[dev] not in a level");
    }
    if (g_unlock_at && g_frame == g_unlock_at) {
        u32 gi = need("_ZN9SingletonI15GameDataManagerE11getInstanceEv"), un = need("_ZN15GameDataManager15unlockAllLevelsEh");
        u32 inst = gi ? cpu::call(gi, {}) : 0;
        u32 nlv = need("_ZN15GameDataManager23getNumberOfLevelsOfTypeE9LevelType"), ul = need("_ZN20ProfileDataContainer11unlockLevelEih");
        if (inst && un && nlv && ul) {
            int n = (int)cpu::call(nlv, {inst, 0});
            u32 pdc = mem::r32(inst + 0x30);
            for (int i = 0; i < n; i++) cpu::call(ul, {pdc, (u32)i, 0});  // create the profile rows first
            cpu::call(un, {inst, 1});
            log_info("[dev] unlocked all %d levels", n);
        }
    }
    if (g_autoplay_from && (int)g_frame >= g_autoplay_from) {
        int f = g_frame - g_autoplay_from;
        std::lock_guard<std::mutex> lk(g_mtx);
        Pad& k = g_key_state;
        k.dr = true;
        bool a = (f % 24) < 4;
        if (a && !k.attack) note_attack_press();
        k.attack = a;
        bool j = (f % 100) < 6;
        if (j && !k.jump) note_jump_press();
        k.jump = j;
        if (f % 600 == 0) log_info("[autoplay] frame %d", g_frame);
    }
    g_frame++;
    g_frames++;
    for (auto& f : g_fake_pads) if (f.frame == g_frame) plug_in_fake(f.kind);
    for (auto& t : g_taps) {
        if (t.frame == g_frame) touch(0, t.x, t.y);
        if (t.frame + 4 == g_frame) touch(1, t.x, t.y);
    }
    for (auto& t : g_touches) if (t.frame == g_frame) {
        int w, h;
        platform::get_render_size(&w, &h);
        on_finger(t.id, t.action, t.x * w, t.y * h);
    }
    for (auto& k : g_script_keys) {
        if (k.scancode >= 1000) {
            // dev: a controller button (1000 + SDL button) or trigger (2000 = LT, 2001 = RT), sent as SDL events
            bool on = k.frame == g_frame, off = k.frame + k.hold == g_frame;
            if (!on && !off) continue;
            if (g_fake) {  // through the pretend controller, like a real press
                if (k.scancode >= 2000)
                    SDL_SetJoystickVirtualAxis(g_fake, k.scancode == 2000 ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, on ? 32767 : -32768);
                else SDL_SetJoystickVirtualButton(g_fake, k.scancode - 1000, on);
                continue;
            }
            SDL_Event ev{};
            if (k.scancode >= 2000) {
                ev.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
                ev.gaxis.axis = k.scancode == 2000 ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
                ev.gaxis.value = on ? 32767 : 0;
            } else {
                ev.type = on ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
                ev.gbutton.button = (Uint8)(k.scancode - 1000);
                ev.gbutton.down = on;
            }
            if (!controls::on_sdl_event(ev)) on_sdl_event(ev);
            continue;
        }
        if (k.frame == g_frame && !controls::on_key(k.scancode, true, false)) on_key(k.scancode, true, false);
        if (k.frame + k.hold == g_frame && !controls::on_key(k.scancode, false, false)) on_key(k.scancode, false, false);
    }
    store_confirm_tick();
    menu::on_frame();
    hud_frame();
}
}  // namespace gamepad
