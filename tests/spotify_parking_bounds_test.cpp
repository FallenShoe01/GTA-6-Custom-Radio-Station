// Regression checks for parked playback.
// Uses simulated times and distances. No game process or Spotify account is needed.
#include "../src/spotify_route.hpp"
#include "../src/parked_volume.hpp"
#include <cstdio>
#include <cstdlib>

static void check(bool ok, const char* what, int setting) {
    if (!ok) {
        std::fprintf(stderr, "FAIL %s (setting %d)\n", what, setting);
        std::exit(1);
    }
}

int main() {
    for (int seconds = 1; seconds <= 3600; ++seconds) {
        fm::SpotifyParkingTimer timer;
        const unsigned start = 300000, end = start + seconds * 1000u;
        auto tick = [&](unsigned clock, bool parked = true, bool running = true) {
            return timer.update(clock, parked, running, seconds);
        };
        check(tick(start) == 1, "start", seconds);
        check(tick(end - 500) == 1, "before fade", seconds);
        check(tick(end - 250) == .5f, "mid-fade", seconds);
        check(tick(end - 250, true, false) == .5f, "pause", seconds);
        check(tick(end + 4750, true, false) == .5f, "hold while paused", seconds);
        check(tick(end + 4750) == .5f, "resume", seconds);
        check(tick(end + 4999) > 0, "last millisecond", seconds);
        check(tick(end + 5000) == 0, "expiry", seconds);
        check(tick(end + 10000) == 0, "expired timer stays silent", seconds);
        tick(end + 11000, false);
        check(!timer.armed && tick(end + 12000) == 1, "new exit", seconds);
        tick(end + 12500);
        tick(end + 12501, false);
        check(!timer.armed && timer.elapsed == 0, "re-entry cancels countdown", seconds);
    }
    fm::SpotifyParkingTimer disabled;
    check(disabled.update(500, true, true, 0) == 1 &&
          disabled.update(3600500, true, true, 0) == 1 && !disabled.armed, "disabled", 0);
    std::puts("PASS timer off and 1-3600 seconds, fade, pause, expiry and re-entry");

    for (int range = 5; range <= 100; ++range) {
        for (int native = 0; native < 2; ++native) {
            float previous = .7f;
            for (int cm = 0; cm <= range * 100 + 100; ++cm) {
                const float gain = fm::parked_spotify_gain(cm / 100.f, float(range), .7f, native != 0);
                check(gain >= 0 && gain <= previous, "non-increasing gain", range);
                if (cm <= 150) check(gain == .7f, "near level", range);
                check((gain == 0) == (cm >= range * 100), "distance cutoff", range);
                previous = gain;
            }
        }
    }
    std::puts("PASS all whole-meter ranges 5-100 m, native and Direct gain at 1 cm steps");
}
