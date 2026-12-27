// Cross-module interfaces between HLE subsystems and the platform layer.
#pragma once
#include "rt.h"
#include <mutex>
#include <condition_variable>

// ---- pipes (used by native_app_glue) and the global looper wakeup
namespace pipes {
int create(int fds[2]);
bool readable(int fd);
int read(int fd, u8* buf, u32 n);
int write(int fd, const u8* buf, u32 n);
bool close(int fd);
bool is_pipe(int fd);
}
namespace looper {
extern std::mutex mtx;
extern std::condition_variable cv;
void wake();
}

// ---- input events queued to the game (touch emulation for mouse, keys)
struct InputEvent {
    int type;  // 1 key, 2 motion
    int action;
    int keycode;
    int pointer_count;
    int ids[4];
    float xs[4], ys[4];
    s64 time_ns;
};
namespace input {
void push(const InputEvent& e);
bool pending();
}

// ---- platform services implemented in main.cpp
// The game's OpenAL mixer hard-clips when many sounds overlap (crackle on hits and explosions). It is run
// with headroom (listener gain x HEADROOM) and the loudness is restored on our side through a soft limiter.
namespace audiofx {
constexpr float HEADROOM = 0.5f;
extern std::atomic<u32> listenerf_orig;   // the game's alListenerf (original code)
extern std::atomic<float> game_gain;      // listener gain the game asked for
extern std::atomic<bool> gain_dirty;      // re-apply game_gain * HEADROOM on the audio thread
}

namespace platform {
void get_render_size(int* w, int* h);
void gl_make_current(bool current);
void gl_swap();
u32 frames_shown();
void gl_hold_point();  // Android: hands the screen back while the app is in the background
void* gl_proc(const char* name);
s64 now_ns();
float master_volume();
void after_frame();   // called after each game frame (eglSwapBuffers)
bool promo();         // --promo: visible window, muted, no user input; shots capture the whole window (title bar)
void capture_window(const std::string& path);
void save_settings();  // write settings.ini now
}

// ---- JNI string/object helpers
namespace jni {
u32 env();       // guest JNIEnv*
u32 vm();        // guest JavaVM*
u32 activity_object();
}

// ---- final presentation (offscreen game framebuffer -> window), in hle_gl.cpp
struct SDL_Window;
namespace present {
void init(SDL_Window* w, int* render_w, int* render_h);  // main thread, GL context current
void swap();                                              // game thread
void window_to_render(float wx, float wy, float* rx, float* ry);
#ifdef HEMAN_IOS
bool self_test();  // draws one picture without the game (ios/README.md)
#endif
}
void push_key(int keycode, bool down);
#include "gamepad.h"
