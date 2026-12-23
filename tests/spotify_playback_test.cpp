#include "../src/spotify_playback.hpp"
#include "../src/mixer_session.hpp"
#include <atomic>
#include <cassert>
#include <cstdio>
#include <thread>

namespace {
struct Mixer {
    float level = 1.f;
    BOOL muted = FALSE;
    HRESULT GetMasterVolume(float* out) { *out = level; return S_OK; }
    HRESULT GetMute(BOOL* out) { *out = muted; return S_OK; }
    HRESULT SetMasterVolume(float v, void*) { level = v; return S_OK; }
    HRESULT SetMute(BOOL v, void*) { muted = v; return S_OK; }
};
}

int main() {
    using namespace fm;
    constexpr SpotifyPlayback play{1, kSpotifyQuietVolume}, menu{0, kSpotifyQuietVolume};
    constexpr SpotifyPlayback idle{0, 0.f}, direct{1, .37f}, zero{1, 0.f};
    for (auto request : {play, menu, idle, direct, zero}) {
        const auto copy = SpotifyPlayback::unpack(request.packed());
        assert(copy.playing == request.playing && copy.volume == request.volume);
    }
    std::atomic<SpotifyPlayback> command{play};
    std::thread writer([&] {
        for (int i = 0; i < 50000; ++i) command.store(i % 2 ? play : idle);
    });
    for (int i = 0; i < 50000; ++i) {
        const auto value = command.load().packed();
        assert(value == play.packed() || value == idle.packed());
    }
    writer.join();

    Mixer app;
    MixerSession session;
    SpotifyMixerPause lease;
    assert(!lease.release(menu, true, false)); // Initially paused: no mixer writes.
    assert(!lease.release(play, true, false));
    assert(session.apply(&app, play.volume, true));
    lease.verified = true;
    for (int i = 0; i < 200; ++i) assert(!lease.release(menu, true, false));
    assert(app.level == kSpotifyQuietVolume);
    assert(!lease.release(play, true, false));
    assert(!session.apply(&app, play.volume, true)); // Already quiet on resume.
    assert(!lease.release(menu, true, false));
    assert(lease.release(idle, true, false));
    assert(!lease.release(idle, true, false));
    session.restore(&app);
    assert(app.level == 1.f);
    assert(!lease.release(play, true, false));
    assert(lease.release(menu, true, false)); // Never verified.
    assert(!lease.release(play, true, false));
    lease.verified = true;
    assert(lease.release(menu, true, true));  // Manual pause.
    assert(!lease.release(direct, true, false));
    assert(lease.release(idle, true, false)); // Zero volume is not native.
    assert(!lease.release(play, true, false));
    lease.verified = true;
    assert(lease.release(menu, false, false)); // Browser player.

    SpotifyMixerCheck check;
    std::uint64_t deadline = 0;
    constexpr auto spotify = L"spotifyab.spotifymusic!spotify";
    constexpr auto spotifast = L"com.squirrel.spotifast.spotifast";
    assert(check.resume(spotify, true, 1, deadline) == SpotifyMixerCheck::ready); // No app stream yet.
    assert(check.resume(spotify, false, 10, deadline) == SpotifyMixerCheck::wait);
    assert(check.resume(spotify, false, 509, deadline) == SpotifyMixerCheck::wait);
    // Its stream closed during a long pause and only comes back by playing.
    assert(check.resume(spotify, false, 510, deadline) == SpotifyMixerCheck::ready && !deadline);
    // Soloist can own the only sound stream. Never wait for a missing parent
    // session on resume. A failed enumeration or loud parent still blocks.
    assert(check.resume(spotifast, false, 2011, deadline) == SpotifyMixerCheck::ready && !deadline);
    check.failed = true;
    assert(check.resume(spotifast, false, 2012, deadline) == SpotifyMixerCheck::wait);
    check.failed = false;
    check.observe(true);
    assert(check.resume(spotify, false, 2013, deadline) == SpotifyMixerCheck::ready && !deadline);
    check.observe(false); // A second session was still loud.
    assert(check.resume(spotify, true, 2014, deadline) == SpotifyMixerCheck::wait);
    assert(check.resume(spotifast, false, 2015, deadline) == SpotifyMixerCheck::wait);
    assert(check.resume(spotify, false, 4013, deadline) == SpotifyMixerCheck::wait);
    assert(check.resume(spotify, false, 4014, deadline) == SpotifyMixerCheck::stop); // Still loud: never played.
    std::puts("PASS paired playback, quiet menu hold, direct handoff, unchanged restore and bounded resume");
}
