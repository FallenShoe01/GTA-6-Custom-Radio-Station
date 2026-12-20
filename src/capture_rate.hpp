// capture_rate.hpp  --  the rate a recording really arrives at (#118).
//
// The app recordings ask Windows for 48 kHz, but on some PCs the frames come at the app's own
// rate (Spotify and Apple Music play at 44.1 kHz). Taken as 48 kHz, that plays about 9% too fast
// and runs dry every few seconds. Frames are counted against the clock while they keep coming;
// a standard rate that two windows in a row agree on is used from then on.
#pragma once

#include <cmath>
#include <cstdint>

namespace fm {

struct CaptureRate {
    unsigned rate = 48000;     // the rate the frames are taken as
    unsigned measured = 0;     // last window's measurement, rounded
    double window = 4.0;       // seconds per measurement

    // A packet of n frames arrived at now (seconds). Returns true when rate changed.
    bool add(uint32_t n, double now)
    {
        // A gap (the app paused, or the recording restarted) starts a new window. Frames that
        // arrive with the window's first packet were recorded before it started: not counted.
        if (start_ < 0 || now - last_ > 0.25) { start_ = now; last_ = now; frames_ = 0; return false; }
        last_ = now;
        frames_ += n;
        if (now - start_ < window) return false;
        const double r = (double)frames_ / (now - start_);
        start_ = now;
        frames_ = 0;
        measured = (unsigned)std::lround(r);
        const unsigned snap = nearest(r);
        if (!snap) { agree_ = 0; return false; }
        if (snap == rate) { agree_ = 0; candidate_ = 0; return false; }
        if (snap != candidate_) { candidate_ = snap; agree_ = 1; return false; }
        if (++agree_ < 2) return false;
        rate = snap;
        agree_ = 0;
        candidate_ = 0;
        return true;
    }
    void gap() { start_ = -1; }

    // The standard rate within 2.5% of r, or 0.
    static unsigned nearest(double r)
    {
        static const unsigned k[] = {22050, 24000, 32000, 44100, 48000, 88200, 96000, 176400, 192000};
        for (unsigned s : k)
            if (std::fabs(r - s) <= s * 0.025) return s;
        return 0;
    }

private:
    double start_ = -1, last_ = 0;
    uint64_t frames_ = 0;
    unsigned candidate_ = 0;
    int agree_ = 0;
};

} // namespace fm
