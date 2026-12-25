#include "title_music.h"
#include "shared.h"
#include "settings.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#endif
#ifdef __ANDROID__
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
namespace fs = std::filesystem;

namespace title_music {
namespace {
struct Song { int rate = 44100; std::vector<int16_t> s; float gain = 1; };  // interleaved stereo
std::mutex g_mtx;
std::shared_ptr<Song> g_song;
std::string g_dirs[2];
std::atomic<bool> g_ready{false}, g_loading{false}, g_on_title{true}, g_started{false};
constexpr float TARGET_RMS = 0.10f;     // about as loud as the game's own theme
constexpr float FADE_IN = 0.15f, FADE_OUT = 0.6f;

#ifdef _WIN32
// Decoded by Windows itself (Media Foundation), loaded on demand: Windows "N" editions may not have it.
std::shared_ptr<Song> decode(const std::string& path) {
    HMODULE plat = LoadLibraryW(L"mfplat.dll"), rw = LoadLibraryW(L"mfreadwrite.dll");
    if (!plat || !rw) { log_info("[title] this Windows has no Media Foundation"); return nullptr; }
    auto startup = (HRESULT(WINAPI*)(ULONG, DWORD))(void*)GetProcAddress(plat, "MFStartup");
    auto shutdown = (HRESULT(WINAPI*)())(void*)GetProcAddress(plat, "MFShutdown");
    auto new_type = (HRESULT(WINAPI*)(IMFMediaType**))(void*)GetProcAddress(plat, "MFCreateMediaType");
    auto new_reader = (HRESULT(WINAPI*)(LPCWSTR, IMFAttributes*, IMFSourceReader**))(void*)GetProcAddress(rw, "MFCreateSourceReaderFromURL");
    if (!startup || !shutdown || !new_type || !new_reader) return nullptr;
    HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::shared_ptr<Song> out;
    if (SUCCEEDED(startup(MF_VERSION, MFSTARTUP_LITE))) {
        IMFSourceReader* r = nullptr;
        IMFMediaType *want = nullptr, *got = nullptr;
        const DWORD A = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM;
        HRESULT hr = new_reader(fs::u8path(path).wstring().c_str(), nullptr, &r);
        if (SUCCEEDED(hr)) hr = new_type(&want);
        if (SUCCEEDED(hr)) {
            want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
            want->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            r->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
            r->SetStreamSelection(A, TRUE);
            hr = r->SetCurrentMediaType(A, nullptr, want);
        }
        if (SUCCEEDED(hr)) hr = r->GetCurrentMediaType(A, &got);
        UINT32 rate = 0, ch = 0;
        if (SUCCEEDED(hr)) { got->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate); got->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch); }
        if (SUCCEEDED(hr) && rate && ch) {
            auto song = std::make_shared<Song>();
            song->rate = (int)rate;
            const size_t limit = (size_t)rate * 2 * 60 * 15;  // 15 minutes is plenty for a title theme
            while (song->s.size() < limit) {
                DWORD flags = 0;
                IMFSample* smp = nullptr;
                hr = r->ReadSample(A, 0, nullptr, &flags, nullptr, &smp);
                if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) { if (smp) smp->Release(); break; }
                if (!smp) continue;
                IMFMediaBuffer* b = nullptr;
                BYTE* p = nullptr;
                DWORD len = 0;
                if (SUCCEEDED(smp->ConvertToContiguousBuffer(&b)) && SUCCEEDED(b->Lock(&p, nullptr, &len))) {
                    const int16_t* in = (const int16_t*)p;
                    for (size_t i = 0, n = len / 2 / ch; i < n; i++) {
                        song->s.push_back(in[i * ch]);
                        song->s.push_back(in[i * ch + (ch > 1 ? 1 : 0)]);
                    }
                    b->Unlock();
                }
                if (b) b->Release();
                smp->Release();
            }
            if (song->s.size() > (size_t)rate) out = song;
        }
        if (!out) log_info("[title] cannot read %s (error %08lx)", path.c_str(), (unsigned long)hr);
        if (got) got->Release();
        if (want) want->Release();
        if (r) r->Release();
        shutdown();
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return out;
}
#elif defined(__ANDROID__)
// Decoded by Android itself.
std::shared_ptr<Song> decode(const std::string& path) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return nullptr;
    struct stat st{};
    fstat(fd, &st);
    auto song = std::make_shared<Song>();
    AMediaExtractor* ex = AMediaExtractor_new();
    AMediaCodec* codec = nullptr;
    int rate = 0, ch = 0, enc = 2;  // 2: 16-bit samples, 4: float
    if (AMediaExtractor_setDataSourceFd(ex, fd, 0, st.st_size) == AMEDIA_OK) {
        for (size_t i = 0; i < AMediaExtractor_getTrackCount(ex) && !codec; i++) {
            AMediaFormat* f = AMediaExtractor_getTrackFormat(ex, i);
            const char* mime = nullptr;
            if (AMediaFormat_getString(f, AMEDIAFORMAT_KEY_MIME, &mime) && !strncmp(mime, "audio/", 6)) {
                AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_SAMPLE_RATE, &rate);
                AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &ch);
                AMediaExtractor_selectTrack(ex, i);
                codec = AMediaCodec_createDecoderByType(mime);
                if (codec && (AMediaCodec_configure(codec, f, nullptr, nullptr, 0) != AMEDIA_OK || AMediaCodec_start(codec) != AMEDIA_OK)) {
                    AMediaCodec_delete(codec);
                    codec = nullptr;
                }
            }
            AMediaFormat_delete(f);
        }
    }
    bool fed = false;
    int idle = 0;
    while (codec && rate && ch && idle < 500 && song->s.size() < (size_t)rate * 2 * 60 * 15) {
        if (!fed) {
            ssize_t i = AMediaCodec_dequeueInputBuffer(codec, 0);
            if (i >= 0) {
                size_t cap = 0;
                uint8_t* b = AMediaCodec_getInputBuffer(codec, i, &cap);
                ssize_t n = AMediaExtractor_readSampleData(ex, b, cap);
                fed = n < 0;
                AMediaCodec_queueInputBuffer(codec, i, 0, fed ? 0 : n, fed ? 0 : AMediaExtractor_getSampleTime(ex), fed ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0);
                AMediaExtractor_advance(ex);
            }
        }
        AMediaCodecBufferInfo info{};
        ssize_t o = AMediaCodec_dequeueOutputBuffer(codec, &info, 10000);
        if (o >= 0) {
            idle = 0;
            size_t cap = 0;
            const uint8_t* b = AMediaCodec_getOutputBuffer(codec, o, &cap) + info.offset;
            const size_t width = enc == 4 ? 4 : 2, n = info.size / width / ch;
            auto at = [&](size_t k) -> int16_t {
                if (enc != 4) return ((const int16_t*)b)[k];
                return (int16_t)(std::clamp(((const float*)b)[k], -1.0f, 1.0f) * 32767.0f);
            };
            for (size_t i = 0; i < n; i++) { song->s.push_back(at(i * ch)); song->s.push_back(at(i * ch + (ch > 1 ? 1 : 0))); }
            AMediaCodec_releaseOutputBuffer(codec, o, false);
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) break;
        } else if (o == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat* f = AMediaCodec_getOutputFormat(codec);
            AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_SAMPLE_RATE, &rate);
            AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &ch);
            if (!AMediaFormat_getInt32(f, "pcm-encoding", &enc)) enc = 2;
            AMediaFormat_delete(f);
        } else idle++;
    }
    if (codec) { AMediaCodec_stop(codec); AMediaCodec_delete(codec); }
    AMediaExtractor_delete(ex);
    close(fd);
    song->rate = rate;
    if (!rate || song->s.size() <= (size_t)rate) { log_info("[title] cannot read %s", path.c_str()); return nullptr; }
    return song;
}
#else
std::shared_ptr<Song> decode(const std::string&) { return nullptr; }
#endif

void load() {
    std::string f = find_file();
    std::shared_ptr<Song> s = f.empty() ? nullptr : decode(f);
    if (s) {
        double sum = 0;
        int peak = 1;
        for (int16_t v : s->s) { sum += (double)v * v; peak = std::max(peak, std::abs((int)v)); }
        float rms = (float)std::sqrt(sum / s->s.size()) / 32768.0f;
        s->gain = std::min(TARGET_RMS / std::max(rms, 0.001f), 0.95f * 32768.0f / peak);
        log_info("[title] song loaded: %.1f s, %d Hz, gain %.2f", s->s.size() / 2.0 / s->rate, s->rate, s->gain);
    }
    std::lock_guard<std::mutex> lk(g_mtx);
    g_song = s;
    g_ready = s != nullptr;
    g_loading = false;
}
}  // namespace

std::string find_file() {
    for (auto& d : g_dirs)
        for (const char* e : {"mp3", "m4a", "wav", "wma", "flac"}) {
            if (d.empty()) continue;
            std::error_code ec;
            fs::path p = fs::u8path(d) / (std::string("alt_title_theme.") + e);
            if (fs::is_regular_file(p, ec)) return p.u8string();
        }
    return "";
}
void init(const std::string& exe_dir, const std::string& save_dir) {
    g_dirs[0] = exe_dir;
    g_dirs[1] = save_dir;
    if (enabled()) {
        load();
        if (!g_ready) log_info("[title] no usable alt_title_theme file: the game's own music plays");
    }
}
bool enabled() { return settings::get().title_music_custom; }
bool set_enabled(bool on) {
    if (on && find_file().empty()) return false;
    settings::get().title_music_custom = on;
    platform::save_settings();
    if (on && !g_ready && !g_loading.exchange(true)) std::thread(load).detach();
    return true;
}
void set_on_title(bool on) { g_on_title = on; }
bool is_game_theme(const std::string& p) {
    static const std::string n = "HM_Theme_Version_2_Final.wav";
    return p.size() >= n.size() && p.compare(p.size() - n.size(), n.size(), n) == 0;
}
bool replacing() { return g_ready && enabled() && g_on_title; }
thread_local bool t_read_theme = false;
void game_theme_playing() {
    if (replacing() && !g_started.exchange(true)) log_info("[title] playing the player's own title song");
}
void mix(float* out, size_t n, int channels, int rate) {
    static double pos = 0;
    static float vol = 0;
    if (!g_started) return;
    std::shared_ptr<Song> s;
    { std::lock_guard<std::mutex> lk(g_mtx); s = g_song; }
    if (!s) { g_started = false; return; }
    const bool on = replacing();
    const float step = on ? 1.0f / (FADE_IN * rate) : -1.0f / (FADE_OUT * rate);
    const size_t len = s->s.size() / 2;
    for (size_t i = 0; i < n; i++) {
        vol = std::clamp(vol + step, 0.0f, 1.0f);
        size_t a = (size_t)pos, b = a + 1 < len ? a + 1 : 0;
        float f = (float)(pos - (double)a), v[2];
        for (int k = 0; k < 2; k++) v[k] = (s->s[a * 2 + k] * (1 - f) + s->s[b * 2 + k] * f) / 32768.0f * s->gain * vol;
        if (channels == 1) out[i] += (v[0] + v[1]) * 0.5f;
        else { out[i * channels] += v[0]; out[i * channels + 1] += v[1]; }
        pos += (double)s->rate / rate;
        if (pos >= (double)len) pos -= (double)len;
    }
    if (!on && vol <= 0) {
        pos = 0;  // next visit to the title starts the song from the beginning
        g_started = false;
        log_info("[title] song faded out");
    }
}
}  // namespace title_music
