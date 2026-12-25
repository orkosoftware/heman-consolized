// OpenSL ES (engine, output mix, PCM buffer-queue audio player) on top of a host audio stream.
#include "shared.h"
#include "title_music.h"
#include <unordered_map>
#include <deque>
#include <thread>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <vector>
#include <algorithm>

using namespace mem;

namespace audiofx {
std::atomic<u32> listenerf_orig{0};
std::atomic<float> game_gain{1.0f};
std::atomic<bool> gain_dirty{true};
}

namespace platform {
bool audio_open(int rate, int channels, int bits);
int audio_queued_bytes();
void audio_put(const void* data, int len);
void audio_pause(bool paused);
}

namespace {
u32 iid_engine, iid_bq, iid_asbq, iid_play;  // guest addresses of the GUID blobs
u32 make_iid(u32 seed) {
    u32 g = static_alloc(16, 4);
    for (int i = 0; i < 4; i++) w32(g + i * 4, seed * 0x9E3779B1u + i);
    u32 var = static_alloc(4, 4);
    w32(var, g);
    return var;
}
DataAuto d1("SL_IID_ENGINE", [] { u32 v = make_iid(1); iid_engine = r32(v); return v; });
DataAuto d2("SL_IID_BUFFERQUEUE", [] { u32 v = make_iid(2); iid_bq = r32(v); return v; });
DataAuto d3("SL_IID_ANDROIDSIMPLEBUFFERQUEUE", [] { u32 v = make_iid(3); iid_asbq = r32(v); return v; });
DataAuto d4("SL_IID_PLAY", [] { u32 v = make_iid(4); iid_play = r32(v); return v; });

enum Kind { ENGINE, MIX, PLAYER };
struct Buf { u32 addr, size; };
struct SLObj {
    Kind kind;
    u32 obj_itf = 0, engine_itf = 0, play_itf = 0, bq_itf = 0;
    // player state
    int rate = 44100, channels = 2, bits = 16;
    u32 play_state = 1;
    u32 cb = 0, cb_ctx = 0;
    std::deque<Buf> queue;
};
std::mutex g_mtx;
std::unordered_map<u32, SLObj*> g_by_itf;
u32 vt_object, vt_engine, vt_play, vt_bq;
SLObj* g_player = nullptr;
std::atomic<bool> g_pump_running{false};
bool g_audio_debug = getenv("HEMAN_AUDIO_DEBUG") != nullptr;

SLObj* get(u32 itf) {
    std::lock_guard<std::mutex> lk(g_mtx);
    auto it = g_by_itf.find(itf);
    return it == g_by_itf.end() ? nullptr : it->second;
}
u32 new_itf(SLObj* o, u32 vtable) {
    u32 a = static_alloc(4, 4);
    w32(a, vtable);
    std::lock_guard<std::mutex> lk(g_mtx);
    g_by_itf[a] = o;
    return a;
}

void pump() {
    cpu::attach_thread("audio", 256 * 1024);
    while (g_pump_running) {
        SLObj* p = g_player;
        int bytes_per_ms = p->rate * p->channels * (p->bits / 8) / 1000;
        if (p->play_state != 3 || platform::audio_queued_bytes() > bytes_per_ms * 40) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        Buf b{0, 0};
        u32 cb, ctx;
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            if (p->queue.empty()) { cb = 0; }
            else { b = p->queue.front(); p->queue.pop_front(); }
            cb = p->cb; ctx = p->cb_ctx;
        }
        if (!b.addr) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); continue; }
        if (g_audio_debug) {
            // diagnostics: buffer starvation and clipped samples
            static s64 t_last = 0; static u64 n_bufs = 0, n_under = 0, n_clip = 0, n_samples = 0;
            int q = platform::audio_queued_bytes();
            if (q < bytes_per_ms * 5) n_under++;
            if (p->bits == 16) {
                const int16_t* sp = (const int16_t*)ptr(b.addr);
                for (u32 i = 0; i < b.size / 2; i++) { if (sp[i] >= 32700 || sp[i] <= -32700) n_clip++; }
                n_samples += b.size / 2;
            }
            n_bufs++;
            s64 now = platform::now_ns();
            if (now - t_last > 2000000000ll) {
                log_info("[audio] bufs %llu (size %u) starved %llu clipped %llu/%llu queued %d B",
                         (unsigned long long)n_bufs, b.size, (unsigned long long)n_under, (unsigned long long)n_clip,
                         (unsigned long long)n_samples, q);
                t_last = now; n_bufs = n_under = n_clip = n_samples = 0;
            }
        }
        if (audiofx::gain_dirty && audiofx::listenerf_orig) {
            // give the game's mixer its headroom (the context is current by the time buffers flow)
            audiofx::gain_dirty = false;
            float g = audiofx::game_gain * audiofx::HEADROOM;
            u32 bits; memcpy(&bits, &g, 4);
            cpu::call(audiofx::listenerf_orig, {0x100A /*AL_GAIN*/, bits});
            if (g_verbose) log_info("[audio] listener gain %.2f (game %.2f)", g, (float)audiofx::game_gain);
        }
        if (p->bits == 16 && audiofx::listenerf_orig) {
            // restore the loudness taken as headroom, through a peak limiter (instant attack, ~120 ms release)
            static std::vector<int16_t> out;
            static float env = 0;
            const float makeup = 1.0f / audiofx::HEADROOM, ceiling = 0.97f;
            const float rel = std::exp(-1.0f / (0.12f * (float)p->rate));
            const int16_t* in = (const int16_t*)ptr(b.addr);
            size_t n = b.size / 2, ch = (size_t)std::max(1, p->channels);
            out.resize(n);
            static std::vector<float> song;  // the player's own title song, if it is playing
            song.assign(n, 0.0f);
            title_music::mix(song.data(), n / ch, (int)ch, p->rate);
            for (size_t i = 0; i + ch <= n; i += ch) {
                float peak = 0;
                for (size_t k = 0; k < ch; k++) peak = std::max(peak, std::fabs(in[i + k] * makeup / 32768.0f + song[i + k] * audiofx::game_gain));
                env = peak > env ? peak : env * rel + peak * (1 - rel);
                float gain = env > ceiling ? ceiling / env : 1.0f;
                for (size_t k = 0; k < ch; k++) {
                    float v = (in[i + k] * makeup + song[i + k] * audiofx::game_gain * 32768.0f) * gain;
                    out[i + k] = (int16_t)std::lround(std::clamp(v, -32767.0f, 32767.0f));
                }
            }
            platform::audio_put(out.data(), (int)(n * 2));
        } else {
            platform::audio_put(ptr(b.addr), (int)b.size);
        }
        if (cb) cpu::call(cb, {p->bq_itf, ctx});
    }
    cpu::detach_thread();
}

// ---- SLObjectItf
void Obj_Realize(Ctx& c) { c.ret(0); }
void Obj_Resume(Ctx& c) { c.ret(0); }
void Obj_GetState(Ctx& c) { w32(c.arg(1), 2); c.ret(0); }  // REALIZED
void Obj_GetInterface(Ctx& c) {
    SLObj* o = get(c.arg(0));
    u32 iid = c.arg(1), out = c.arg(2);
    u32 itf = 0;
    if (o) {
        if (iid == iid_engine) itf = o->engine_itf;
        else if (iid == iid_play) itf = o->play_itf;
        else if (iid == iid_bq || iid == iid_asbq) itf = o->bq_itf;
    }
    w32(out, itf);
    c.ret(itf ? 0 : 12);
}
void Obj_Destroy(Ctx& c) {
    SLObj* o = get(c.arg(0));
    if (o && o == g_player) {
        g_pump_running = false;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        g_player = nullptr;
    }
}
void Obj_Unsupported(Ctx& c) { c.ret(12); }

// ---- SLEngineItf
SLObj* new_object(Kind k) {
    auto* o = new SLObj();
    o->kind = k;
    o->obj_itf = new_itf(o, vt_object);
    if (k == ENGINE) o->engine_itf = new_itf(o, vt_engine);
    if (k == PLAYER) { o->play_itf = new_itf(o, vt_play); o->bq_itf = new_itf(o, vt_bq); }
    return o;
}
void Eng_CreateOutputMix(Ctx& c) { w32(c.arg(1), new_object(MIX)->obj_itf); c.ret(0); }
void Eng_CreateAudioPlayer(Ctx& c) {
    // (self, pPlayer, pAudioSrc, pAudioSnk, numInterfaces, ids, required)
    SLObj* o = new_object(PLAYER);
    u32 src = c.arg(2);
    u32 fmt = r32(src + 4);
    if (fmt && r32(fmt) == 2) {  // SL_DATAFORMAT_PCM
        o->channels = (int)r32(fmt + 4);
        o->rate = (int)(r32(fmt + 8) / 1000);
        o->bits = (int)r32(fmt + 12);
    }
    log_info("OpenSL player: %d Hz, %d ch, %d bit", o->rate, o->channels, o->bits);
    platform::audio_open(o->rate, o->channels, o->bits);
    g_player = o;
    w32(c.arg(1), o->obj_itf);
    c.ret(0);
}

// ---- SLPlayItf
void Play_SetPlayState(Ctx& c) {
    SLObj* o = get(c.arg(0));
    if (!o) { c.ret(2); return; }
    o->play_state = c.arg(1);
    platform::audio_pause(o->play_state != 3);
    if (o->play_state == 3 && !g_pump_running) {
        g_pump_running = true;
        std::thread(pump).detach();
    }
    c.ret(0);
}
void Play_GetPlayState(Ctx& c) { SLObj* o = get(c.arg(0)); w32(c.arg(1), o ? o->play_state : 1); c.ret(0); }

// ---- buffer queue
void BQ_Enqueue(Ctx& c) {
    SLObj* o = get(c.arg(0));
    if (!o) { c.ret(2); return; }
    std::lock_guard<std::mutex> lk(g_mtx);
    o->queue.push_back({c.arg(1), c.arg(2)});
    c.ret(0);
}
void BQ_Clear(Ctx& c) {
    SLObj* o = get(c.arg(0));
    if (o) { std::lock_guard<std::mutex> lk(g_mtx); o->queue.clear(); }
    c.ret(0);
}
void BQ_GetState(Ctx& c) {
    SLObj* o = get(c.arg(0));
    std::lock_guard<std::mutex> lk(g_mtx);
    w32(c.arg(1), o ? (u32)o->queue.size() : 0);
    w32(c.arg(1) + 4, 0);
    c.ret(0);
}
void BQ_RegisterCallback(Ctx& c) {
    SLObj* o = get(c.arg(0));
    if (o) { std::lock_guard<std::mutex> lk(g_mtx); o->cb = c.arg(1); o->cb_ctx = c.arg(2); }
    c.ret(0);
}

u32 vtable(std::initializer_list<std::pair<HleFn, const char*>> fns, int total) {
    u32 t = static_alloc(total * 4, 4);
    int i = 0;
    for (auto& f : fns) w32(t + 4 * i++, cpu::make_thunk(f.first, f.second));
    u32 unsup = cpu::make_thunk(Obj_Unsupported, "SL.unsupported");
    for (; i < total; i++) w32(t + 4 * i, unsup);
    return t;
}
void init_vtables() {
    if (vt_object) return;
    vt_object = vtable({{Obj_Realize, "SLObject.Realize"}, {Obj_Resume, "SLObject.Resume"}, {Obj_GetState, "SLObject.GetState"},
                        {Obj_GetInterface, "SLObject.GetInterface"}, {Obj_Unsupported, "SLObject.RegisterCallback"},
                        {Obj_Unsupported, "SLObject.AbortAsync"}, {Obj_Destroy, "SLObject.Destroy"}}, 10);
    vt_engine = vtable({{Obj_Unsupported, "SLEngine.CreateLEDDevice"}, {Obj_Unsupported, "SLEngine.CreateVibraDevice"},
                        {Eng_CreateAudioPlayer, "SLEngine.CreateAudioPlayer"}, {Obj_Unsupported, "SLEngine.CreateAudioRecorder"},
                        {Obj_Unsupported, "SLEngine.CreateMidiPlayer"}, {Obj_Unsupported, "SLEngine.CreateListener"},
                        {Obj_Unsupported, "SLEngine.Create3DGroup"}, {Eng_CreateOutputMix, "SLEngine.CreateOutputMix"}}, 15);
    vt_play = vtable({{Play_SetPlayState, "SLPlay.SetPlayState"}, {Play_GetPlayState, "SLPlay.GetPlayState"}}, 12);
    vt_bq = vtable({{BQ_Enqueue, "SLBufferQueue.Enqueue"}, {BQ_Clear, "SLBufferQueue.Clear"}, {BQ_GetState, "SLBufferQueue.GetState"},
                    {BQ_RegisterCallback, "SLBufferQueue.RegisterCallback"}}, 4);
}
}  // namespace

HLE(slCreateEngine) {
    init_vtables();
    w32(c.arg(0), new_object(ENGINE)->obj_itf);
    c.ret(0);
}
