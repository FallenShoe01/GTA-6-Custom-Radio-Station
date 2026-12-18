#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "game_capture.hpp"

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <wrl/implements.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <thread>

#pragma comment(lib, "mmdevapi.lib")

namespace fm {
namespace {

using Microsoft::WRL::ComPtr;

LogFn g_log = nullptr;
std::atomic<bool> g_ok{false};
std::atomic<bool> g_started{false};
std::mutex g_mx;
std::deque<EnergyBlock> g_blocks;   // under g_mx
constexpr size_t kKeep = 3000;      // 30 s of 10 ms blocks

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

double qpc_freq()
{
    static const double f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return double(q.QuadPart); }();
    return f;
}

void run()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT why = S_OK;
    ComPtr<IAudioClient> client;
    for (int attempt = 0; attempt < 30 && !client; ++attempt) {
        client = open_capture(GetCurrentProcessId(), &why);
        if (!client) Sleep(2000);
    }
    ComPtr<IAudioCaptureClient> cap;
    if (!client || FAILED(client->GetService(IID_PPV_ARGS(&cap))) || FAILED(client->Start())) {
        if (g_log) g_log("auto test: recording the game's sound failed (0x%08lX); the auto test cannot judge", (unsigned long)why);
        return;
    }
    g_ok = true;
    if (g_log) g_log("auto test: recording the game's own sound (to tell whether a test sound is heard)");
    double acc = 0;
    int acc_n = 0;
    double block_t = -1;
    for (;;) {
        Sleep(5);
        UINT32 pkt = 0;
        while (SUCCEEDED(cap->GetNextPacketSize(&pkt)) && pkt) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            UINT64 qpc100ns = 0;
            if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, &qpc100ns))) break;
            const float* f = reinterpret_cast<const float*>(data);
            const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
            const double t0 = qpc100ns ? qpc100ns / 10000.0 : gcap_now_ms();
            for (UINT32 i = 0; i < frames; ++i) {
                if (block_t < 0) block_t = t0 + i / 48.0;
                const double l = silent ? 0.0 : f[i * 2], r = silent ? 0.0 : f[i * 2 + 1];
                acc += l * l + r * r;
                if (++acc_n == 480) {
                    std::lock_guard<std::mutex> lk(g_mx);
                    g_blocks.push_back({block_t, float(acc / 960.0)});
                    if (g_blocks.size() > kKeep) g_blocks.pop_front();
                    acc = 0;
                    acc_n = 0;
                    block_t = -1;
                }
            }
            cap->ReleaseBuffer(frames);
        }
    }
}

} // namespace

double gcap_now_ms()
{
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    return double(q.QuadPart) * 1000.0 / qpc_freq();
}

void gcap_start(LogFn log)
{
    if (g_started.exchange(true)) return;
    g_log = log;
    std::thread(run).detach();
}

bool gcap_ok() { return g_ok.load(); }

void gcap_blocks(double from_ms, double to_ms, std::vector<EnergyBlock>& out)
{
    out.clear();
    std::lock_guard<std::mutex> lk(g_mx);
    for (const EnergyBlock& b : g_blocks)
        if (b.t_ms >= from_ms && b.t_ms < to_ms) out.push_back(b);
}

} // namespace fm
