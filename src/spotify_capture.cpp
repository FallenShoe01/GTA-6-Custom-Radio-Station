#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "spotify_capture.hpp"
#include "capture_rate.hpp"
#include "apple_music.hpp"
#include "spotify.hpp"

#include "game_audio.hpp"
#include "linux_bridge.hpp"

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <audioclientactivationparams.h>
#include <tlhelp32.h>
#include <wrl/implements.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#pragma comment(lib, "mmdevapi.lib")

namespace fm {
namespace {

using Microsoft::WRL::ComPtr;

LogFn g_log = nullptr;
constexpr double kTargetRms = 0.16;   // a normal music level (about -16 dB)
std::atomic<bool> g_run{false}, g_on{false};
std::atomic<int> g_target{1};
std::atomic<bool> g_ok[5]{{false}, {false}, {false}, {false}, {false}};
std::atomic<bool> g_failed[5]{{false}, {false}, {false}, {false}, {false}};
// Target 4 (any media app, #113): the program recorded, as the controller found it. Capture thread only.
std::wstring g_media_exe;
std::atomic<float> g_gain{1.0f};
std::atomic<std::uint64_t> g_signal_ms{0};
// Serializes route switches with the last push to the game. A late COM
// activation or a packet from the previous source must never restart a feed.
std::mutex g_route_mu;
std::uint64_t g_epoch = 0;
std::atomic<int> g_cap_feed{0};   // The station buffer the recording goes into
std::atomic<float> g_boost{1.0f};         // Spotify extra loudness on top of automatic level (1 = none)
std::atomic<float> g_apple_boost{1.0f};   // Apple Music extra loudness on top of automatic level (1 = none)
std::thread g_thread;

// 1 = Spotify, 2 = Apple Music, 3 = TIDAL, 4 = any media app (#113).
int clamp_target(int t) { return t >= 2 && t <= 4 ? t : 1; }
const char* target_tag(int t) { return t == 2 ? "apple" : t == 3 ? "tidal" : t == 4 ? "media" : "spotify"; }
const char* target_name(int t) { return t == 2 ? "Apple Music" : t == 3 ? "TIDAL" : t == 4 ? "the media app" : "Spotify"; }

bool is_target_exe(int target, const wchar_t* exe)
{
    if (!exe) return false;
    if (target == 2) return apple_is_capture_exe(exe);
    if (target == 4) return !g_media_exe.empty() && !_wcsicmp(exe, g_media_exe.c_str());
    // TIDAL.exe is the app; its sound plays in the child TIDALPlayer.exe (inside the same tree).
    if (target == 3) return !_wcsicmp(exe, L"TIDAL.exe") || !_wcsicmp(exe, L"TIDALPlayer.exe");
    return !_wcsicmp(exe, L"Spotify.exe") || !_wcsicmp(exe, L"spotifast.exe");   // Spotifast plays in itself (#65)
}

struct Activation
    : Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, Microsoft::WRL::FtmBase,
                                   IActivateAudioInterfaceCompletionHandler> {
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HRESULT hr = E_FAIL;
    ComPtr<IAudioClient> client;
    ~Activation() { CloseHandle(done); }
    STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation* op) override
    {
        ComPtr<IUnknown> unk;
        HRESULT ahr = E_FAIL;
        hr = op->GetActivateResult(&ahr, &unk);
        if (SUCCEEDED(hr)) hr = ahr;
        if (SUCCEEDED(hr)) hr = unk.As(&client);
        SetEvent(done);
        return S_OK;
    }
};

// Capture is read-only. The player controller is the single owner of mixer changes.
// Every device counts: Windows can send the app to a device of its own, not the default one.
// The target app's volume in the mixer (0 when muted, -1 = no sound session), plus the PID that
// owns the loudest active (or loudest) matching session. With several sessions (a stream opened
// later, another output device, or Store Apple Music playing through AMPLibraryAgent.exe instead of
// AppleMusic.exe), the loudest one that is playing counts; with none playing, the loudest one.
float media_mixer_volume(int target, DWORD* out_pid = nullptr)
{
    float best = -1.f, best_active = -1.f;
    DWORD best_pid = 0, best_active_pid = 0;
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return best;
    ComPtr<IMMDeviceCollection> devs;
    if (FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devs))) return best;
    UINT ndev = 0;
    devs->GetCount(&ndev);
    for (UINT d = 0; d < ndev; ++d) {
        ComPtr<IMMDevice> dev;
        if (FAILED(devs->Item(d, &dev))) continue;
        ComPtr<IAudioSessionManager2> mgr;
        if (FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &mgr))) continue;
        ComPtr<IAudioSessionEnumerator> list;
        if (FAILED(mgr->GetSessionEnumerator(&list))) continue;
        int n = 0;
        list->GetCount(&n);
        for (int i = 0; i < n; ++i) {
            ComPtr<IAudioSessionControl> c;
            ComPtr<IAudioSessionControl2> c2;
            if (FAILED(list->GetSession(i, &c)) || FAILED(c.As(&c2))) continue;
            DWORD pid = 0;
            c2->GetProcessId(&pid);
            wchar_t path[MAX_PATH] = {};
            if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
                DWORD len = MAX_PATH;
                QueryFullProcessImageNameW(h, 0, path, &len);
                CloseHandle(h);
            }
            const wchar_t* name = wcsrchr(path, L'\\');
            if (!name || !is_target_exe(target, name + 1)) continue;
            ComPtr<ISimpleAudioVolume> vol;
            if (FAILED(c.As(&vol))) continue;
            float v = 0.f;
            BOOL mute = FALSE;
            vol->GetMasterVolume(&v);
            vol->GetMute(&mute);
            const float eff = mute ? 0.f : v;
            if (eff >= best) { best = eff; best_pid = pid; }
            AudioSessionState state = AudioSessionStateInactive;
            if (SUCCEEDED(c->GetState(&state)) && state == AudioSessionStateActive && eff >= best_active) {
                best_active = eff;
                best_active_pid = pid;
            }
        }
    }
    if (out_pid) *out_pid = best_active >= 0.f ? best_active_pid : best_pid;
    return best_active >= 0.f ? best_active : best;
}

// The root process of the target desktop app (its child processes are captured with it).
// For Apple Music (Microsoft Store), audio is produced by AMPLibraryAgent.exe in a separate
// process tree from AppleMusic.exe, so prefer any process that actually owns an audio session,
// then AMPLibraryAgent.exe, then AppleMusic.exe / iTunes.exe.
DWORD media_root(int target)
{
    if (target == 2) {
        DWORD session_pid = 0;
        if (media_mixer_volume(target, &session_pid) >= 0.f && session_pid) return session_pid;
    }
    struct P { DWORD pid, parent; int rank; };
    std::vector<P> sp;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{sizeof pe};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (is_target_exe(target, pe.szExeFile)) {
            const int rank = target == 2 ? apple_capture_exe_rank(pe.szExeFile) : 0;
            sp.push_back({pe.th32ProcessID, pe.th32ParentProcessID, rank});
        }
    }
    CloseHandle(snap);
    DWORD best = 0;
    int best_rank = -1;
    for (const P& p : sp) {
        bool child = false;
        for (const P& q : sp) child |= q.pid == p.parent;
        if (!child && p.rank > best_rank) {
            best = p.pid;
            best_rank = p.rank;
        }
    }
    return best;
}

ComPtr<IAudioClient> open_capture(DWORD pid, HRESULT* why)
{
    AUDIOCLIENT_ACTIVATION_PARAMS ap{};
    ap.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    ap.ProcessLoopbackParams.TargetProcessId = pid;
    ap.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
    PROPVARIANT pv{};
    pv.vt = VT_BLOB;
    pv.blob.cbSize = sizeof ap;
    pv.blob.pBlobData = reinterpret_cast<BYTE*>(&ap);
    auto h = Microsoft::WRL::Make<Activation>();
    ComPtr<IActivateAudioInterfaceAsyncOperation> op;
    *why = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &pv, h.Get(), &op);
    if (FAILED(*why)) return nullptr;
    if (WaitForSingleObject(h->done, 5000) != WAIT_OBJECT_0) { *why = HRESULT_FROM_WIN32(WAIT_TIMEOUT); return nullptr; }
    if (FAILED(h->hr) || !h->client) { *why = h->hr; return nullptr; }
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    wf.nChannels = 2;
    wf.nSamplesPerSec = 48000;
    wf.wBitsPerSample = 32;
    wf.nBlockAlign = 8;
    wf.nAvgBytesPerSec = 48000 * 8;
    *why = h->client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
                                 2000000, 0, &wf, nullptr);
    if (FAILED(*why)) return nullptr;
    return h->client;
}

// The game's main window (visible, not one of the plugin's overlay windows).
BOOL CALLBACK find_window(HWND w, LPARAM out)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
    wchar_t cls[64] = {};
    GetClassNameW(w, cls, 64);
    if (!wcscmp(cls, L"GTA6CR_Overlay")) return TRUE;
    RECT r{};
    GetClientRect(w, &r);
    if (r.right - r.left < 320) return TRUE;
    *reinterpret_cast<HWND*>(out) = w;
    return FALSE;
}

// Spotify's sound, brought to a normal music level. Spotify's own volume slider and its loudness
// evening-out make it much quieter than music files: its level is measured over the last few seconds
// and corrected slowly (no pumping), between -6 and +24 dB.
struct AutoLevel {
    double lvl_ms = -1.0;   // recent loudness (mean square), -1 = not measured yet
    double agc = 4.0;       // gain towards a normal music level (starts at +12 dB)
    void apply(const float* f, size_t frames, int16_t* out)
    {
        const size_t n = frames * 2;
        double sum = 0;
        for (size_t i = 0; i < n; ++i) sum += (double)f[i] * f[i];
        const double ms = sum / (double)n;
        if (ms > 1e-6) {    // not a quiet gap
            const double a = std::min(1.0, frames / (48000.0 * 4.0));
            lvl_ms = lvl_ms < 0 ? ms : lvl_ms + (ms - lvl_ms) * a;
            const double want = std::clamp(kTargetRms / std::sqrt(lvl_ms), 0.5, 16.0);
            agc += (want - agc) * std::min(1.0, frames / (48000.0 * 1.5));
        }
        const float k = (float)agc * g_boost.load();
        for (size_t i = 0; i < n; ++i) {
            // Soft limiter: unchanged up to 0.8, then eased towards full scale (no harsh clipping).
            float x = std::isfinite(f[i]) ? f[i] * k : 0.f;
            const float a = std::fabs(x);
            if (a > 0.8f) x = std::copysign(0.8f + 0.2f * std::tanh((a - 0.8f) / 0.2f), x);
            out[i] = (int16_t)std::lround(x * 32767.f);
        }
    }
};

// Under Wine: the Linux bridge records Spotify from PipeWire into a shared ring; read it at its pace.
void run_linux_bridge()
{
    BridgeFile file;
    auto* s = static_cast<BridgeSound*>(file.open(L"sound.bin", sizeof(BridgeSound)));
    if (!s) {
        g_failed[1] = true;
        if (g_log) g_log("spotify: couldn't open the sound file shared with the Linux bridge (%lu)", GetLastError());
        return;
    }
    AutoLevel level;
    std::vector<float> in(4800 * 2);
    std::vector<int16_t> pcm(4800 * 2);
    uint64_t read = 0;
    uint32_t beat = s->beat;
    ULONGLONG beat_at = 0;
    std::uint64_t epoch = 0;
    bool on = false, told = false;
    while (g_run.load()) {
        Sleep(5);
        const ULONGLONG now = GetTickCount64();
        if (s->beat != beat) { beat = s->beat; beat_at = now; }
        const bool here = s->magic == kBridgeMagic && s->frames == kBridgeFrames && beat_at && now - beat_at < kBridgeStaleMs;
        g_ok[1] = here;
        if (!g_on.load() || !here) { on = false; continue; }
        {
            std::lock_guard<std::mutex> lock(g_route_mu);
            if (epoch != g_epoch) { epoch = g_epoch; on = false; }
        }
        const uint64_t end = s->written;
        MemoryBarrier();
        // Start with the newest sound; the same after falling too far behind to trust the ring.
        if (!on || end < read || end - read > kBridgeFrames / 2) { read = end; on = true; }
        if (!told && end != read && g_log) { told = true; g_log("spotify: Spotify's sound goes through the game (from the Linux bridge)"); }
        while (read < end) {
            const size_t at = (size_t)(read % kBridgeFrames);
            const size_t n = std::min({(size_t)(end - read), (size_t)kBridgeFrames - at, in.size() / 2});
            memcpy(in.data(), s->ring + at * 2, n * 2 * sizeof(float));
            level.apply(in.data(), n, pcm.data());
            {
                std::lock_guard<std::mutex> lock(g_route_mu);
                if (!g_on.load() || epoch != g_epoch) break;
                game_feed_push(pcm.data(), n, 48000, g_gain.load(), g_cap_feed.load());
                if (std::any_of(pcm.data(), pcm.data() + 2*n, [](int16_t v) { return v != 0; }))
                    g_signal_ms = now;
            }
            read += n;
        }
    }
}

void run()
{
    if (under_wine()) { run_linux_bridge(); return; }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> cap;
    DWORD pid = 0;
    int cur_target = 0;
    std::uint64_t epoch = 0;
    ULONGLONG next_signal_log = 0;
    SpotifyCaptureScale scale;
    SpotifyResumeLevel spotify_level;
    ULONGLONG retry_at = 0, vol_at = 0;
    float vol = -1.f;
    bool told_fail[5]{}, told_ok[5]{}, told_lost = false, told_loud = false;
    ULONGLONG lost_since = 0, loud_since = 0;
    std::vector<int16_t> pcm;
    double lvl_ms = -1.0;   // recent loudness (mean square), -1 = not measured yet
    double agc = 4.0;       // gain towards a normal music level (starts at +12 dB)
    CaptureRate cap_rate;   // the rate the recording really arrives at (#118)
    LARGE_INTEGER qpf{};
    QueryPerformanceFrequency(&qpf);
    auto close = [&] {
        cap_rate.gap();
        if (client) client->Stop();
        cap.Reset();
        client.Reset();
        pid = 0;
    };
    auto failed = [&] {
        std::lock_guard<std::mutex> lock(g_route_mu);
        if (epoch != g_epoch) return;
        g_ok[cur_target] = false;
        g_failed[cur_target] = true;
    };
    HWND game = nullptr;
    ULONGLONG window_at = 0;
    bool closing = false;
    while (g_run.load()) {
        // The game is closing (its window is gone): give the app its volume back now. The game doesn't
        // always run the plugin's shutdown on the way out.
        if (GetTickCount64() >= window_at) {
            window_at = GetTickCount64() + 250;
            if (!game) EnumWindows(find_window, reinterpret_cast<LPARAM>(&game));
            else if (!IsWindow(game) && !closing) {
                closing = true;
                g_on = false;
                spotify_window_closed();
            }
        }
        if (closing) { if (client) close(); Sleep(50); continue; }
        if (!g_on.load()) {
            if (client) close();
            Sleep(50);
            continue;
        }
        int target;
        std::uint64_t requested_epoch;
        {
            std::lock_guard<std::mutex> lock(g_route_mu);
            if (!g_on.load()) continue;
            requested_epoch = g_epoch;
            target = clamp_target(g_target.load());
        }
        // Any media app: another program can take over (a browser, then a music player): record that one.
        const std::wstring want_exe = target == 4 ? spotify_state().exe : std::wstring();
        if (target == 4 && want_exe != g_media_exe) {
            close();
            g_media_exe = want_exe;
            told_ok[4] = told_fail[4] = false;
            retry_at = 0;
        }
        if (target == 4 && g_media_exe.empty()) { Sleep(50); continue; }   // nothing to record (yet)
        if (target != cur_target || epoch != requested_epoch) {
            close();
            epoch = requested_epoch;
            if (target == 1) spotify_level.begin(cur_target == 1);
            cur_target = target;
            scale = {};
            retry_at = 0;
            vol_at = 0;
            vol = -1.f;
            lost_since = 0;
            loud_since = 0;
            told_lost = false;
            told_loud = false;
            lvl_ms = -1.0;
            agc = 4.0;
        }
        const ULONGLONG now = GetTickCount64();
        if (!client) {
            if (now < retry_at) { Sleep(50); continue; }
            retry_at = now + 2000;
            pid = media_root(target);
            if (!pid) { Sleep(50); continue; }
            HRESULT why = S_OK;
            client = open_capture(pid, &why);
            if (client && SUCCEEDED(why = client->GetService(IID_PPV_ARGS(&cap))) && SUCCEEDED(why = client->Start())) {
                {
                    std::lock_guard<std::mutex> lock(g_route_mu);
                    if (epoch != g_epoch) continue;
                    g_ok[target] = true;
                    g_failed[target] = false;
                }
                if (!told_ok[target] && g_log) {
                    g_log("%s: opened %s process loopback, waiting for audio", target_tag(target), target_name(target));
                    told_ok[target] = true;
                }
            } else {
                failed();
                if (!told_fail[target] && g_log) {
                    g_log("%s: can't record %s's sound (%08lx); it plays directly instead", target_tag(target), target_name(target), (unsigned long)why);
                    told_fail[target] = true;
                }
                close();
                continue;
            }
        }
        // The app's actual mixer volume: the recording is turned back up by it. Only while it really is
        // turned down (never a loud burst while the volume changes).
        if (now >= vol_at) {
            vol_at = now + 200;
            DWORD session_pid = 0;
            vol = media_mixer_volume(target, &session_pid);
            // For Apple Music, audio comes from a separate process (AMPLibraryAgent.exe). If we attached
            // to AppleMusic.exe before AMPLibraryAgent.exe opened a session, switch loopback to it now.
            if (target == 2 && session_pid && session_pid != pid) {
                close();
                retry_at = 0;
                continue;
            }
            // Recording, but no sound anywhere for a while: say so once (it plays nowhere the mod can see).
            if (vol >= 0.f) { lost_since = 0; told_lost = false; }
            else if (!lost_since) lost_since = now;
            else if (!told_lost && now - lost_since > 8000 && g_log) {
                g_log("%s: %s has no sound on any output device the mod can see (is it playing? a "
                      "device of its own in Windows' volume mixer?)", target_tag(target), target_name(target));
                told_lost = true;
            }
            // Playing, but not turned down: it's heard directly (and the game gets silence). The media
            // helper turns it down within a moment; say so if that doesn't happen.
            if (vol > 0.02f) {
                if (!loud_since) loud_since = now;
                else if (!told_loud && now - loud_since > 3000 && g_log) {
                    g_log("%s: %s plays at its own volume (%.0f%%), so it's heard directly; the mod "
                          "couldn't turn it down", target_tag(target), target_name(target), vol * 100.0f);
                    told_loud = true;
                }
            } else {
                loud_since = 0;
                if (told_loud && vol > 0.f && g_log) {
                    g_log("%s: %s is turned down again; its sound goes through the game", target_tag(target), target_name(target));
                    told_loud = false;
                }
            }
        }
        Sleep(10);
        UINT32 pkt = 0;
        while (g_run.load() && g_on.load()) {
            if (FAILED(cap->GetNextPacketSize(&pkt))) { failed(); close(); break; }
            if (!pkt) break;
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            HRESULT hr = cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
            if (FAILED(hr)) { failed(); close(); break; }
            bool signal = false;
            pcm.assign((size_t)frames * 2, 0);
            if (data && !(flags & AUDCLNT_BUFFERFLAGS_SILENT) && vol > 0.f && vol <= 0.02f && frames) {
                // Automatic level: Spotify's own volume slider and its loudness evening-out make it much
                // quieter than music files. Its level is measured over the last few seconds and brought
                // to a normal music level, slowly (no pumping), between -6 and +24 dB.
                const float* f = reinterpret_cast<const float*>(data);
                double sum = 0;
                float peak = 0.f;
                for (size_t i = 0; i < pcm.size(); ++i) {
                    if (!std::isfinite(f[i])) continue;
                    sum += (double)f[i] * f[i];
                    peak = (std::max)(peak, std::fabs(f[i]));
                }
                const float divisor = target == 1 ? scale.divisor(vol, peak, frames) : vol;
                const double ms = sum / (double)pcm.size() / ((double)divisor * divisor);
                signal = std::isfinite(ms) && ms > 1e-10;
                if (target == 1) {
                    spotify_level.observe(ms, frames, divisor != 1.f, kTargetRms);
                    agc = spotify_level.gain;
                } else if (signal && ms > 1e-6) {                                           // not a quiet gap
                    const double a = std::min(1.0, frames / (48000.0 * 4.0));
                    lvl_ms = lvl_ms < 0 ? ms : lvl_ms + (ms - lvl_ms) * a;
                    const double want = std::clamp(kTargetRms / std::sqrt(lvl_ms), 0.5, 16.0);
                    agc += (want - agc) * std::min(1.0, frames / (48000.0 * 1.5));
                }
                const float boost = target == 2 ? g_apple_boost.load() : g_boost.load();
                // During uncertain mixer transitions, never boost normal-level input.
                const float k = divisor == 1.f ? (std::min)(1.f, (float)agc * boost)
                                               : (float)agc * boost / divisor;
                float fade = 1.f;
                for (size_t i = 0; i < pcm.size(); ++i) {
                    if (target == 1 && (i & 1) == 0) fade = spotify_level.next(signal);
                    // Soft limiter: unchanged up to 0.8, then eased towards full scale (no harsh clipping).
                    float x = std::isfinite(f[i]) ? f[i] * k : 0.0f;
                    const float a = std::fabs(x);
                    if (a > 0.8f) x = std::copysign(0.8f + 0.2f * std::tanh((a - 0.8f) / 0.2f), x);
                    pcm[i] = (int16_t)std::lround(x * fade * 32767.f);
                }
            }
            if (FAILED(cap->ReleaseBuffer(frames))) { failed(); close(); break; }
            if (frames) {
                const auto stamp = GetTickCount64();
                LARGE_INTEGER qpc{};
                QueryPerformanceCounter(&qpc);
                if (cap_rate.add(frames, (double)qpc.QuadPart / (double)qpf.QuadPart) && g_log)
                    g_log("%s: %s's sound arrives at %u Hz, not the 48 kHz asked for; it's played at its own rate now "
                          "(it played too fast and cut out before)", target_tag(target), target_name(target), cap_rate.rate);
                {
                    std::lock_guard<std::mutex> lock(g_route_mu);
                    if (!g_on.load() || epoch != g_epoch) break;
                    game_feed_push(pcm.data(), frames, cap_rate.rate, g_gain.load(), g_cap_feed.load());
                    if (target == 1 && signal) g_signal_ms = stamp;
                }
                if (target == 1 && signal && stamp >= next_signal_log && g_log) {
                    g_log("spotify: native PCM signal -> game feed (%u Hz stereo)", cap_rate.rate);
                    next_signal_log = stamp + 30000;
                }
            }
        }
        if (client && pkt == 0) {
            // Spotify closed? Its process is gone: start over.
            DWORD code = 0;
            if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
                GetExitCodeProcess(h, &code);
                CloseHandle(h);
                if (code != STILL_ACTIVE) close();
            } else {
                close();
            }
        }
    }
    close();
    CoUninitialize();
}

} // namespace

void spotcap_start(LogFn log)
{
    if (g_run.exchange(true)) return;
    g_log = log;
    g_thread = std::thread(run);
}

void spotcap_stop()
{
    if (!g_run.exchange(false)) return;
    if (g_thread.joinable()) g_thread.join();
    spotcap_set(false, 0.f);
}

void spotcap_set_feed(int feed) { g_cap_feed = feed; }

void spotcap_set(bool on, float gain, int target)
{
    std::lock_guard<std::mutex> lock(g_route_mu);
    target = clamp_target(target);
    if (on != g_on.load() || (on && target != g_target.load())) {
        ++g_epoch;
        g_signal_ms = 0;
        if (on) {
            g_ok[target] = false;
            g_failed[target] = false;
        }
    }
    if (on) g_target = target;
    g_gain = gain;
    g_on = on;
}

std::uint64_t spotcap_signal_ms() { return g_signal_ms.load(); }
bool spotcap_ok(int target) { return g_ok[clamp_target(target)].load(); }
void spotcap_set_boost_db(float db) { g_boost = std::pow(10.0f, std::clamp(db, -12.0f, 18.0f) / 20.0f); }
void spotcap_set_apple_boost_db(float db) { g_apple_boost = std::pow(10.0f, std::clamp(db, -12.0f, 18.0f) / 20.0f); }
bool spotcap_failed(int target) { return g_failed[clamp_target(target)].load(); }

} // namespace fm
