#pragma once
#include "spotify_capture.hpp"
#include <bit>
#include <cstdint>
#include <string_view>

namespace fm {
// The transport and its mixer level must travel together, including through
// the out-of-process Windows helper. Both zero and 0.0005 are intentional.
struct SpotifyPlayback {
    std::uint32_t playing = 0;
    float volume = 0.f;
    std::int64_t packed() const { return std::bit_cast<std::int64_t>(*this); }
    static SpotifyPlayback unpack(std::int64_t bits) { return std::bit_cast<SpotifyPlayback>(bits); }
};

struct SpotifyMixerPause {
    bool managed = false;
    bool verified = false;

    // A menu pause keeps the existing quiet lease. Leaving Custom, even
    // while still paused, must release that lease exactly once.
    bool release(const SpotifyPlayback& request, bool desktop, bool user_pause) {
        if (request.playing) { managed = true; return false; }
        if (!managed || (verified && desktop && !user_pause && request.volume == kSpotifyQuietVolume))
            return false;
        managed = verified = false;
        return true;
    }
};

struct SpotifyMixerCheck {
    bool found = false;
    bool failed = false;
    void observe(bool quiet) {
        found = true;
        if (!quiet) failed = true;
    }
    bool verified() const { return found && !failed; }
    enum Result { ready, wait, stop };
    Result resume(std::wstring_view lower_aumid, bool first, std::uint64_t now,
                  std::uint64_t& deadline) const {
        // A newly opened app may not have created its first sound stream yet.
        // Spotifast can delegate audio to Soloist (#99). Its worker owns the
        // child session, so the parent can stay absent even on resume.
        const bool spotifast = lower_aumid.find(L"spotifast") != std::wstring_view::npos;
        if (verified() || ((first || spotifast) && !found && !failed)) {
            deadline = 0;
            return ready;
        }
        if (!deadline) deadline = now + 2000;
        // Paused for some minutes, Spotify closes its sound stream and only opens a new one when it plays:
        // waiting for it would never end. A stream that is there but can't be turned down still blocks.
        if (!found && !failed && now + 1500 >= deadline) {
            deadline = 0;
            return ready;
        }
        return now < deadline ? wait : stop;
    }
};
} // namespace fm
