// Offline. All waveOut functions, timing and feed reads are replaced below.
// Compile without winmm.lib. No game, media player or audio device is used.
#include "../src/game_audio.hpp"
#include <windows.h>
#include <mmsystem.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (false)
namespace mock {
struct Device {
    bool opened = false, fail_open = false, bad_count = false;
    int fail_prepare = 0, fail_write = 0, reset_failures = 0, close_failures = 0;
    int prepares = 0, unprepares = 0, writes = 0, resets = 0, closes = 0, reads = 0;
    size_t available = 480 * 100;
    ULONGLONG now = 0, finish_at = 0;
    std::vector<WAVEHDR*> queue;
    std::vector<int16_t> audio;
} d;

void complete(size_t count) {
    CHECK(count <= d.queue.size());
    while (count--) {
        auto& flags = d.queue.front()->dwFlags;
        flags = (flags & ~WHDR_INQUEUE) | WHDR_DONE;
        d.queue.erase(d.queue.begin());
    }
}
ULONGLONG tick() { return d.now; }
void sleep_ms(DWORD ms) {
    d.now += ms;
    if (d.finish_at && d.now >= d.finish_at) complete(d.queue.size());
    CHECK(d.now < 2000);
}
MMRESULT open_dev(HWAVEOUT* out, UINT mapper, const WAVEFORMATEX* f, DWORD_PTR cb, DWORD_PTR user, DWORD flags) {
    CHECK(!d.opened && mapper == WAVE_MAPPER && !cb && !user && flags == CALLBACK_NULL);
    CHECK(f->nChannels == 2 && f->wBitsPerSample == 16 && f->nSamplesPerSec == 48000);
    CHECK(f->nBlockAlign == 4 && f->nAvgBytesPerSec == 192000 && f->wFormatTag == WAVE_FORMAT_PCM && !f->cbSize);
    if (d.fail_open) return MMSYSERR_NODRIVER;
    d.opened = true;
    *out = reinterpret_cast<HWAVEOUT>(&d);
    return MMSYSERR_NOERROR;
}
MMRESULT prepare(HWAVEOUT, WAVEHDR* h, UINT n) {
    CHECK(d.opened && h->lpData && n == sizeof(*h) && !h->dwFlags && h->dwBufferLength == 1920);
    if (++d.prepares == d.fail_prepare) return MMSYSERR_ERROR;
    h->dwFlags = WHDR_PREPARED;
    return MMSYSERR_NOERROR;
}
MMRESULT write(HWAVEOUT, WAVEHDR* h, UINT n) {
    CHECK(d.opened && h->dwFlags == WHDR_PREPARED && n == sizeof(*h));
    CHECK(h->dwBufferLength && h->dwBufferLength <= 1920 && !(h->dwBufferLength % 4));
    CHECK(d.queue.size() < 4 && std::find(d.queue.begin(), d.queue.end(), h) == d.queue.end());
    if (++d.writes == d.fail_write) return MMSYSERR_ERROR;
    const auto* p = reinterpret_cast<const int16_t*>(h->lpData);
    d.audio.insert(d.audio.end(), p, p + h->dwBufferLength/2);
    h->dwFlags |= WHDR_INQUEUE;
    d.queue.push_back(h);
    return MMSYSERR_NOERROR;
}
MMRESULT reset(HWAVEOUT) {
    ++d.resets;
    if (d.reset_failures > 0) { --d.reset_failures; return MMSYSERR_ERROR; }
    complete(d.queue.size());
    return MMSYSERR_NOERROR;
}
MMRESULT unprepare(HWAVEOUT, WAVEHDR* h, UINT n) {
    CHECK(d.opened && n == sizeof(*h) && (h->dwFlags & WHDR_PREPARED));
    if (h->dwFlags & WHDR_INQUEUE) return WAVERR_STILLPLAYING;
    h->dwFlags &= ~WHDR_PREPARED;
    ++d.unprepares;
    return MMSYSERR_NOERROR;
}
MMRESULT close_dev(HWAVEOUT) {
    CHECK(d.opened && d.queue.empty());
    ++d.closes;
    if (d.close_failures > 0) { --d.close_failures; return MMSYSERR_ERROR; }
    d.opened = false;
    return MMSYSERR_NOERROR;
}
} // namespace mock

namespace fm {
size_t game_feed_read_parked(int16_t* p, size_t n) {
    auto& d = mock::d;
    ++d.reads;
    CHECK(n == 480);
    if (d.bad_count) return n+1;
    n = (std::min)(n, d.available);
    d.available -= n;
    for (size_t i = 0; i < n; ++i) {
        p[2*i] = 24000;
        p[2*i+1] = -24000;
    }
    return n;
}
}

#define waveOutOpen mock::open_dev
#define waveOutPrepareHeader mock::prepare
#define waveOutWrite mock::write
#define waveOutReset mock::reset
#define waveOutUnprepareHeader mock::unprepare
#define waveOutClose mock::close_dev
#define GetTickCount64 mock::tick
#define Sleep mock::sleep_ms
#include "../src/spotify_parked_output.hpp"
#undef waveOutOpen
#undef waveOutPrepareHeader
#undef waveOutWrite
#undef waveOutReset
#undef waveOutUnprepareHeader
#undef waveOutClose
#undef GetTickCount64
#undef Sleep

int main() {
    using namespace mock;
    fm::SpotifyParkedOutput out;
    CHECK(!out.prepared() && !out.active() && !out.pump(.5f));
    CHECK(out.prepare() && out.prepared() && !out.active() && d.prepares==4);
    d.now = 600000;
    CHECK(out.prepare() && !out.pump(1.f) && d.opened && d.prepares==4 && !d.reads && !d.writes);
    d.available = 0;
    CHECK(out.open() && out.active() && out.prepared() && d.prepares==4 && !d.reads && !d.writes);
    d.now += 499;
    CHECK(out.pump(.5f) && out.prepare() && out.active() && out.open() && !d.writes);
    ++d.now;
    CHECK(!out.pump(.5f) && !out.active() && !out.prepared() && !d.opened && d.unprepares==4);
    d = {};
    CHECK(out.prepare());
    out.close(true);
    CHECK(!d.opened && !d.reads && !d.writes && !d.resets && d.unprepares==4 && !d.now);
    d = {};
    {
        fm::SpotifyParkedOutput standby;
        CHECK(standby.prepare() && !standby.active());
    }
    CHECK(!d.opened && d.unprepares==4 && !d.writes && !d.reads && !d.resets);
    std::puts("PASS 10 minute standby, no reads or writes, activation-only watchdog, close and destructor");

    // A warm takeover should reach the quiet door target in four blocks.
    // Do not allow this path on cold starts or ignition, even after standby.
    using Start = fm::SpotifyParkedOutput::Start;
    d = {};
    CHECK(out.open(Start::from_car) && out.fade_ms() == 160);
    CHECK(!out.submitted() && !out.queue_drains());
    out.close();
    d = {};
    CHECK(out.prepare() && out.open(Start::from_car) && out.fade_ms() == 40);
    CHECK(out.open() && out.fade_ms() == 40 && !out.submitted());
    CHECK(out.pump(.455f) && out.submitted() && d.audio.size()==3840);
    CHECK(d.audio.front()==0 && d.audio.back()==-10920);
    for(size_t i=0; i<1920; ++i) {
        const float x=float(i)/1919.f;
        const auto v=d.audio[i*2];
        CHECK(v >= 0 && v <= 10920 && v == -d.audio[i*2+1]);
        CHECK(!i || v >= d.audio[i*2-2]);
        CHECK(std::abs(v - 10920.f*x*x*(3.f-2.f*x)) < 1.f);
    }
    CHECK(!out.queue_drains());
    complete(1);
    CHECK(out.pump(.455f) && d.audio.back()==-10920 && !out.queue_drains());
    complete(4);
    d.available=0;
    CHECK(out.pump(.455f) && out.pump(.455f) && out.queue_drains()==1);
    d.available=1920;
    CHECK(out.pump(.455f) && out.queue_drains()==1 && d.audio.back()==-10920);
    out.close();
    CHECK(out.prepare() && out.open() && out.fade_ms()==160 && !out.queue_drains());
    out.close();
    std::puts("PASS 40 ms warm exit at .455, no overshoot, queue diagnostics, 160 ms fresh/ignition");

    d = {};
    CHECK(out.prepare());
    CHECK(out.open() && out.active() && out.open() && d.prepares == 4);
    CHECK(out.pump(.75f) && d.queue.size() == 4 && d.reads == 4);
    CHECK(out.pump(.1f) && d.reads == 4); // do not advance the cursor while full
    for(int i=5;i<=16;++i) {
        complete(1);
        CHECK(out.pump(.75f) && d.writes == i);
    }
    CHECK(d.audio.size() == 15360 && !d.audio.front() && d.audio.back() == -18000);
    for (size_t i = 0; i < 7680; ++i) {
        const float x = float(i)/7679.f;
        const auto v = d.audio[2*i];
        CHECK(std::abs(v - 18000.f*x*x*(3.f - 2.f*x)) < 1.f);
        CHECK(v == -d.audio[2*i+1] && (!i || v >= d.audio[2*i-2]));
    }
    for (float target : {.25f, .15f, .20f, 2.f, -1.f, 1.f, std::numeric_limits<float>::quiet_NaN()}) {
        const int initial = -d.audio.back();
        const auto offset = d.audio.size();
        complete(1);
        CHECK(out.pump(target));
        const int goal = std::isfinite(target) ? int(std::lround(std::clamp(target,0.f,1.f)*24000)) : 0;
        CHECK(d.audio.back() == -goal && d.audio[offset] == initial);
        for (size_t i = offset+2; i < d.audio.size(); i += 2) {
            CHECK(d.audio[i] == -d.audio[i+1]);
            CHECK(initial <= goal ? d.audio[i] >= d.audio[i-2] : d.audio[i] <= d.audio[i-2]);
        }
    }
    d.finish_at = 33;
    out.close(true);
    CHECK(d.now == 33 && !d.resets && !d.opened && d.unprepares == 4 && !out.active());
    out.close();
    CHECK(d.closes == 1);
    std::puts("PASS 48 kHz stereo, 4 x 10 ms queue, no read ahead, 160 ms attack, bounded per-block envelope, drain");

    d = {};
    d.available = 17;
    CHECK(out.open() && out.pump(1.f) && d.audio.size() == 34 && d.queue.front()->dwBufferLength == 68);
    CHECK(d.audio.front() == 0 && d.audio.back() > -10); // attack restarted
    complete(1);
    d.now = 490;
    CHECK(out.pump(1.f) && d.writes == 1);
    d.available = 480;
    CHECK(out.pump(1.f) && d.audio.size() == (17 + 480)*2);
    const float partial = 496.f / 7679.f;
    CHECK(std::abs(d.audio.back() + 24000.f*partial*partial*(3.f-2.f*partial)) < 1.f);
    complete(1);
    d.now += 499;
    CHECK(out.pump(.5f));
    ++d.now;
    CHECK(!out.pump(.5f) && !out.active() && !d.opened && d.unprepares == 4);
    d = {};
    CHECK(out.open() && out.pump(1.f));
    d.now = 500; // driver never returns the queued headers
    CHECK(!out.pump(1.f) && !d.opened && d.resets == 1 && d.reads == 4);
    d = {};
    CHECK(out.open() && out.pump(1.f));
    out.close(true);
    CHECK(d.now == 80 && d.resets == 1 && !d.opened);
    std::puts("PASS short reads, starvation/recovery, stalled device and bounded drain");

    d = {};
    d.fail_open = true;
    CHECK(!out.prepare() && !out.prepared() && !out.active() && !d.opened && !d.closes);
    d = {};
    d.fail_prepare = 3;
    CHECK(!out.prepare() && !out.prepared() && !out.active() && !d.opened && d.unprepares == 2);
    CHECK(out.open() && out.active() && d.opened && d.prepares==7);
    out.close();
    CHECK(!out.prepared() && !d.opened && d.unprepares==6);
    d = {};
    d.fail_write = 3;
    CHECK(out.open() && !out.pump(.2f) && !out.prepared() && !d.opened && d.resets == 1 && d.unprepares == 4);
    d = {};
    d.bad_count = true;
    CHECK(out.open() && !out.pump(.2f) && !d.opened && !d.writes);
    d = {};
    d.reset_failures = 1;
    CHECK(out.open() && out.pump(.3f));
    out.close();
    CHECK(!d.opened && d.resets == 2 && d.unprepares == 4 && !d.now);
    d = {};
    d.close_failures = 1;
    {
        fm::SpotifyParkedOutput scoped;
        CHECK(scoped.open() && scoped.pump(.75f));
    }
    CHECK(!d.opened && d.resets == 1 && d.closes == 2 && d.unprepares == 4 && !d.now);
    std::puts("PASS open/prepare/write failures, reset and close retries, immediate RAII cleanup. No audio calls.");
}
