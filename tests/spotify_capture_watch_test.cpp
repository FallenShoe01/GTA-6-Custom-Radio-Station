// Offline. No audio sessions, player, game or Windows objects are touched.
#include "../src/spotify_capture.hpp"
#include <cassert>
#include <cstdio>

int main()
{
    fm::SpotifyCaptureScale scale;
    constexpr float q = fm::kSpotifyQuietVolume;
    assert(scale.divisor(q, 0.8f*q, 480) == q);
    assert(scale.divisor(q, 1.5f*q, 480) == q);
    assert(scale.divisor(q, 0.8f, 480) == 1.f);
    for (int n=0; n<24; ++n) assert(scale.divisor(q, 0.5f*q, 480) == 1.f);
    assert(scale.divisor(q, 0.5f*q, 480) == q);
    for (int n=0; n<100; ++n) assert(scale.divisor(q, 0.3f, 480) == 1.f);
    assert(scale.divisor(0.f, 0.f, 480) == 1.f);
    puts("PASS capture mixer transitions, normal recovery, full-level packets and invalid divisor");

    assert(!fm::retain_native_volume(false, false, false, true));  // no new lease while paused
    assert(fm::retain_native_volume(false, true, true, true));    // active native player
    assert(fm::retain_native_volume(true, false, false, true));  // automatic pause
    assert(!fm::retain_native_volume(true, false, false, false)); // left Custom
    assert(!fm::retain_native_volume(true, true, false, true));  // switched to Direct

    fm::SpotifyResumeLevel level;
    for (double rms : {0.02, 0.05, 0.16, 0.32, 0.8}) {
        level.begin(false);
        assert(level.position == 0 && level.gain == 1.0);
        for (int n = 0; n < 2200; ++n) {
            level.observe(rms * rms, 480, true, 0.16);
            if (n < 21) for (int j = 0; j < 480; ++j) level.next(true);
        }
        const auto learned = level.gain;
        assert(std::abs(learned - std::clamp(0.16/rms, 0.5, 16.0)) < 0.0001);
        for (int rep = 0; rep < 10; ++rep) {
            level.begin(true);
            assert(level.gain == learned);
            const auto before = level.mean_square;
            level.observe(9.0, 480, false, 0.16);
            level.observe(NAN, 480, true, 0.16);
            assert(level.mean_square == before && level.gain == learned);
            for (int j = 0; j < 10000; ++j) assert(level.next(false) == 0.f);
            float last = 0.f;
            for (unsigned f = 0; f < level.ramp_frames; ++f) {
                if (f % 480 == 0) level.observe(rms * rms, 480, true, 0.16);
                const float amp = level.next(true);
                if (!f) assert(amp == 0.f);
                assert(amp >= last && amp <= 1.f && level.gain * amp <= learned);
                if (f == level.ramp_frames / 2) assert(amp == 0.5f);
                last = amp;
            }
            assert(level.next(true) == 1.f);
        }
    }
    puts("PASS native lease, 50 pause returns, silence, 200 ms ramp, retained loudness and player change");

    using Watch = fm::SpotifyCaptureWatch;
    using Reason = Watch::Failure;
    Watch w;
    for (unsigned ms = 10; ms <= 24000; ms += 10)
        w.update(ms, true, true, false, ms, true);
    assert(!w.failed());
    w.update(29999, true, true, false, 24000, true);
    assert(!w.failed());
    w.update(30000, true, true, false, 24000, true);
    assert(w.reason == Reason::silent);
    w.update(30100, true, true, false, 30100, true);
    assert(w.reason == Reason::silent); // no rapid flipping after a late callback
    w = {};
    w.update(31000, true, true, false, 31000, false);
    w.update(36999, true, true, false, 36999, false);
    assert(!w.failed());
    w.update(37000, true, true, false, 37000, false);
    assert(w.reason == Reason::no_reader);
    w = {};
    w.update(38000, true, true, false, 38000, true);
    w.update(39000, true, false, false, 38000, false);
    w.update(99000, true, false, false, 38000, false);
    w.update(100000, true, true, false, 38000, false);
    w.update(105999, true, true, false, 105990, true);
    assert(!w.failed()); // resume after a long pause has its own startup grace
    w.update(106000, true, true, true, 105990, true);
    assert(w.reason == Reason::device);
    w = {};
    w.update(107000, false, true, false, 0, false);
    assert(w.reason == Reason::browser);
    puts("PASS native PCM, missing Custom reader, stall grace, latched fallback, manual pause, device and web fallback");
}
