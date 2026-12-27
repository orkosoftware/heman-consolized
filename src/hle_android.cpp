// Android NDK: ALooper, AInputQueue/AInputEvent, AAssetManager, AConfiguration, ANativeActivity.
#include "shared.h"
#include "activity.h"
#include <unordered_map>
#include <deque>
#include <fstream>
#include <atomic>
#include <chrono>
#include <thread>

using namespace mem;
namespace fs = std::filesystem;

// ---------------------------------------------------------------- looper
struct FdReg { int fd; int ident; u32 data; };
static std::vector<FdReg> g_fd_regs;
static int g_input_ident = -1;
static u32 g_input_data = 0;
static const u32 LOOPER_HANDLE = 0x7E000001;
static const u32 INPUT_QUEUE_HANDLE = 0x7E000002;

HLE(ALooper_prepare) { c.ret(LOOPER_HANDLE); }
HLE(ALooper_addFd) {
    // (looper, fd, ident, events, callback, data)
    std::lock_guard<std::mutex> lk(looper::mtx);
    g_fd_regs.push_back({(int)c.arg(1), (int)c.arg(2), c.arg(5)});
    c.ret(1);
}

static std::deque<InputEvent> g_events;      // waiting to be fetched
static std::unordered_map<u32, InputEvent> g_inflight;
static u32 g_next_event = 0x7F000000;

void input::push(const InputEvent& e) {
    {
        std::lock_guard<std::mutex> lk(looper::mtx);
        g_events.push_back(e);
    }
    looper::cv.notify_all();
}
bool input::pending() {
    std::lock_guard<std::mutex> lk(looper::mtx);
    return !g_events.empty();
}

HLE(ALooper_pollAll) {
    s32 timeout = (s32)c.arg(0);
    u32 outFd = c.arg(1), outEvents = c.arg(2), outData = c.arg(3);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout < 0 ? 0 : timeout);
    platform::gl_hold_point();
    std::unique_lock<std::mutex> lk(looper::mtx);
    for (;;) {
#ifdef HEMAN_MOBILE
        lk.unlock();
        platform::gl_hold_point();
        lk.lock();
#endif
        for (auto& r : g_fd_regs) {
            if (pipes::readable(r.fd)) {
                if (outFd) w32(outFd, (u32)r.fd);
                if (outEvents) w32(outEvents, 1);
                if (outData) w32(outData, r.data);
                c.ret((u32)r.ident);
                return;
            }
        }
        if (g_input_ident >= 0 && !g_events.empty()) {
            if (outFd) w32(outFd, 0);
            if (outEvents) w32(outEvents, 1);
            if (outData) w32(outData, g_input_data);
            c.ret((u32)g_input_ident);
            return;
        }
#ifdef HEMAN_MOBILE
        // The game's main loop asks again and again until 17 ms have passed since its last frame. Rest a moment
        // between the questions (not on the first one after a frame) to save the battery.
        if (timeout == 0) {
            static thread_local u32 last_frame = 0, asked = 0;
            u32 f = platform::frames_shown();
            if (f != last_frame) { last_frame = f; asked = 0; }
            if (++asked > 1) { lk.unlock(); std::this_thread::sleep_for(std::chrono::microseconds(400)); }
        }
#endif
        if (timeout == 0) { c.ret((u32)-3); return; }
        if (timeout < 0) looper::cv.wait_for(lk, std::chrono::milliseconds(50));
        else if (looper::cv.wait_until(lk, deadline) == std::cv_status::timeout) { c.ret((u32)-3); return; }
    }
}

HLE(AInputQueue_attachLooper) {
    std::lock_guard<std::mutex> lk(looper::mtx);
    g_input_ident = (int)c.arg(2);
    g_input_data = c.arg(4);
    c.ret(0);
}
HLE(AInputQueue_detachLooper) {
    std::lock_guard<std::mutex> lk(looper::mtx);
    g_input_ident = -1;
    c.ret(0);
}
HLE(AInputQueue_getEvent) {
    std::lock_guard<std::mutex> lk(looper::mtx);
    if (g_events.empty()) { c.ret((u32)-1); return; }
    u32 h = g_next_event++;
    if (g_next_event > 0x7FFF0000) g_next_event = 0x7F000000;
    g_inflight[h] = g_events.front();
    g_events.pop_front();
    w32(c.arg(1), h);
    c.ret(0);
}
HLE(AInputQueue_preDispatchEvent) { c.ret(0); }
HLE(AInputQueue_finishEvent) {
    std::lock_guard<std::mutex> lk(looper::mtx);
    g_inflight.erase(c.arg(1));
}
static InputEvent* ev(u32 h) {
    std::lock_guard<std::mutex> lk(looper::mtx);
    auto it = g_inflight.find(h);
    return it == g_inflight.end() ? nullptr : &it->second;
}
HLE(AInputEvent_getType) { auto* e = ev(c.arg(0)); c.ret(e ? (u32)e->type : 0); }
HLE(AKeyEvent_getAction) { auto* e = ev(c.arg(0)); c.ret(e ? (u32)e->action : 0); }
HLE(AKeyEvent_getKeyCode) { auto* e = ev(c.arg(0)); c.ret(e ? (u32)e->keycode : 0); }
HLE(AKeyEvent_getRepeatCount) { c.ret(0); }
HLE(AKeyEvent_getEventTime) { auto* e = ev(c.arg(0)); c.ret64(e ? (u64)e->time_ns : 0); }
HLE(AMotionEvent_getAction) { auto* e = ev(c.arg(0)); c.ret(e ? (u32)e->action : 0); }
HLE(AMotionEvent_getPointerCount) { auto* e = ev(c.arg(0)); c.ret(e ? (u32)e->pointer_count : 0); }
HLE(AMotionEvent_getPointerId) { auto* e = ev(c.arg(0)); u32 i = c.arg(1); c.ret(e && i < 4 ? (u32)e->ids[i] : 0); }
HLE(AMotionEvent_getX) { auto* e = ev(c.arg(0)); u32 i = c.arg(1); c.retf(e && i < 4 ? e->xs[i] : 0.f); }
HLE(AMotionEvent_getY) { auto* e = ev(c.arg(0)); u32 i = c.arg(1); c.retf(e && i < 4 ? e->ys[i] : 0.f); }
HLE(AMotionEvent_getRawX) { auto* e = ev(c.arg(0)); u32 i = c.arg(1); c.retf(e && i < 4 ? e->xs[i] : 0.f); }
HLE(AMotionEvent_getRawY) { auto* e = ev(c.arg(0)); u32 i = c.arg(1); c.retf(e && i < 4 ? e->ys[i] : 0.f); }

HLE(ASensorEventQueue_enableSensor) { c.ret(0); }
HLE(ASensorEventQueue_disableSensor) { c.ret(0); }
HLE(ASensorEventQueue_setEventRate) { c.ret(0); }

// ---------------------------------------------------------------- assets (APK assets/ folder)
struct Asset { std::vector<u8> data; size_t pos = 0; };
struct AssetDir { std::vector<std::string> names; size_t pos = 0; u32 name_buf = 0; };
static std::mutex g_asset_mtx;
static std::unordered_map<u32, Asset> g_assets;
static std::unordered_map<u32, AssetDir> g_asset_dirs;
static u32 g_next_asset = 0x7D000000;

HLE(AAssetManager_open) {
    const char* name = c.sarg(1);
    fs::path p = fs::u8path(g_assets_dir) / fs::u8path(name);
    std::ifstream f(p, std::ios::binary);
    if (!f) {
        if (g_verbose) log_info("AAssetManager_open(%s) -> not found", name);
        c.ret(0);
        return;
    }
    Asset a;
    a.data.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    std::lock_guard<std::mutex> lk(g_asset_mtx);
    u32 h = g_next_asset++;
    g_assets[h] = std::move(a);
    c.ret(h);
}
HLE(AAsset_read) {
    std::lock_guard<std::mutex> lk(g_asset_mtx);
    auto it = g_assets.find(c.arg(0));
    if (it == g_assets.end()) { c.ret((u32)-1); return; }
    Asset& a = it->second;
    size_t n = std::min<size_t>(c.arg(2), a.data.size() - a.pos);
    memcpy(ptr(c.arg(1)), a.data.data() + a.pos, n);
    a.pos += n;
    c.ret((u32)n);
}
HLE(AAsset_getRemainingLength) {
    std::lock_guard<std::mutex> lk(g_asset_mtx);
    auto it = g_assets.find(c.arg(0));
    c.ret(it == g_assets.end() ? 0 : (u32)(it->second.data.size() - it->second.pos));
}
HLE(AAsset_close) { std::lock_guard<std::mutex> lk(g_asset_mtx); g_assets.erase(c.arg(0)); }
HLE(AAssetManager_openDir) {
    AssetDir d;
    std::error_code ec;
    fs::path p = fs::u8path(g_assets_dir) / fs::u8path(c.sarg(1));
    for (auto& e : fs::directory_iterator(p, ec))
        if (e.is_regular_file()) d.names.push_back(e.path().filename().u8string());
    d.name_buf = mem::malloc(256);
    std::lock_guard<std::mutex> lk(g_asset_mtx);
    u32 h = g_next_asset++;
    g_asset_dirs[h] = std::move(d);
    c.ret(h);
}
HLE(AAssetDir_getNextFileName) {
    std::lock_guard<std::mutex> lk(g_asset_mtx);
    auto it = g_asset_dirs.find(c.arg(0));
    if (it == g_asset_dirs.end() || it->second.pos >= it->second.names.size()) { c.ret(0); return; }
    auto& d = it->second;
    snprintf(p<char>(d.name_buf), 256, "%s", d.names[d.pos++].c_str());
    c.ret(d.name_buf);
}
HLE(AAssetDir_close) {
    std::lock_guard<std::mutex> lk(g_asset_mtx);
    auto it = g_asset_dirs.find(c.arg(0));
    if (it != g_asset_dirs.end()) { mem::free(it->second.name_buf); g_asset_dirs.erase(it); }
}

// ---------------------------------------------------------------- configuration
HLE(AConfiguration_new) { c.ret(mem::malloc(16)); }
HLE(AConfiguration_delete) { mem::free(c.arg(0)); }
HLE(AConfiguration_fromAssetManager) {}
HLE(AConfiguration_getLanguage) { w8(c.arg(1), 'e'); w8(c.arg(1) + 1, 'n'); }
HLE(AConfiguration_getCountry) { w8(c.arg(1), 'U'); w8(c.arg(1) + 1, 'S'); }

// ---------------------------------------------------------------- activity
static std::atomic<bool> g_finish{false};
HLE(ANativeActivity_finish) { log_info("ANativeActivity_finish"); g_finish = true; }

namespace activity {
static u32 g_activity = 0, g_callbacks = 0;
static const u32 WINDOW_HANDLE = 0x7E000010;

bool finished() { return g_finish; }

static void cb(int index, std::initializer_list<u32> extra) {
    u32 fn = r32(g_callbacks + index * 4);
    if (!fn) return;
    std::vector<u32> args{g_activity};
    args.insert(args.end(), extra.begin(), extra.end());
    cpu::call_v(fn, args);
}

void create() {
    g_callbacks = static_alloc(16 * 4, 4);
    g_activity = static_alloc(40, 4);
    u32 internal = static_str("/data/data/com.chillingo.heman.android.ajagplay/files");
    u32 external = static_str("/sdcard/Android/data/com.chillingo.heman.android.ajagplay/files");
    u32 obb = static_str("/sdcard/Android/obb/com.chillingo.heman.android.ajagplay");
    w32(g_activity + 0, g_callbacks);
    w32(g_activity + 4, jni::vm());
    w32(g_activity + 8, jni::env());
    w32(g_activity + 12, jni::activity_object());
    w32(g_activity + 16, internal);
    w32(g_activity + 20, external);
    w32(g_activity + 24, 17);           // sdkVersion
    w32(g_activity + 28, 0);            // instance
    w32(g_activity + 32, 0x7E000020);   // assetManager
    w32(g_activity + 36, obb);
    u32 entry = elf::sym("ANativeActivity_onCreate");
    if (!entry) fatal("ANativeActivity_onCreate not found");
    log_info("calling ANativeActivity_onCreate");
    cpu::call(entry, {g_activity, 0, 0});
}
// callback indices in ANativeActivityCallbacks
void on_start() { cb(0, {}); }
void on_resume() { cb(1, {}); }
void on_pause() { cb(3, {}); }
void on_stop() { cb(4, {}); }
void on_destroy() { cb(5, {}); }
void on_focus(bool f) { cb(6, {f ? 1u : 0u}); }
void on_window_created() { cb(7, {WINDOW_HANDLE}); }
void on_window_destroyed() { cb(10, {WINDOW_HANDLE}); }
void on_input_queue_created() { cb(11, {INPUT_QUEUE_HANDLE}); }
}  // namespace activity
