// game_audio.cpp  --  see game_audio.hpp.
#include "game_audio.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <vector>

namespace fm {
namespace {

constexpr unsigned kRate = 48000;                  // the game's rate
constexpr size_t kRing = kRate * 8;                // 8 s of your music, stereo
constexpr uint64_t kLead = kRate * 35 / 100;       // a reader that fell far behind restarts this far behind the newest

LogFn g_log = nullptr;
std::atomic<bool> g_on{false};
std::atomic<float> g_feed_boost{1.0f};
// Limiter for music_boost: rides the volume instead of bending the wave. When a boosted peak would pass
// kCeiling the gain drops at once just enough, then comes back up over about a quarter second. Same gain on
// both channels, so the stereo picture stays put.
constexpr float kCeiling = 0.95f;
const float kLimRelease = 1.0f - std::exp(-1.0f / (0.25f * 48000.0f));

// One station's buffer.
struct Feed {
    std::mutex mu;
    std::vector<float> ring;         // kRing stereo frames, made at the first push
    uint64_t written = 0;            // frames written so far
    uint64_t flush_at = 0;           // frame where the newest song / skip starts
    unsigned in_rate = 0;
    double in_pos = 1.0;             // resampler read position in work
    std::vector<float> work = std::vector<float>(3 * 2, 0.0f);   // last 3 input frames, then the new ones (stereo)
    float lim_gain = 1.0f;           // under mu
    std::atomic<bool> reader_on{false};
    std::atomic<uint64_t> reader_cursor{0};
    std::atomic<unsigned long long> last_heard{0};
};
Feed g_feeds[kFeeds];
Feed& feed_of(int f) { return g_feeds[(f >= 0 && f < kFeeds) ? f : 0]; }

} // namespace

bool game_audio_install(LogFn log)
{
    g_log = log;
    g_on = true;
    return true;
}

void game_audio_uninstall() { g_on = false; }

void game_feed_set_boost_db(float db) { g_feed_boost = std::pow(10.0f, std::clamp(db, -12.0f, 18.0f) / 20.0f); }

void game_feed_push(const int16_t* in, size_t frames, unsigned rate, float gain, int feed)
{
    if (!g_on.load() || !rate || !frames) return;
    Feed& F = feed_of(feed);
    std::lock_guard<std::mutex> lk(F.mu);
    if (F.ring.empty()) F.ring.assign(kRing * 2, 0.0f);
    if (rate != F.in_rate) {
        F.in_rate = rate;
        F.in_pos = 1.0;
        F.work.assign(3 * 2, 0.0f);
    }
    const float k = gain / 32768.0f;
    const float boost = g_feed_boost.load();
    const size_t old = F.work.size() / 2;
    F.work.resize((old + frames) * 2);
    for (size_t i = 0; i < frames * 2; ++i) F.work[old * 2 + i] = in[i] * k;
    const size_t total = F.work.size() / 2;
    const double step = (double)rate / kRate;
    // Cubic (Catmull-Rom) resampling to 48 kHz.
    while (F.in_pos + 2.0 < (double)total) {
        const size_t i = (size_t)F.in_pos;
        const float t = (float)(F.in_pos - (double)i);
        const size_t w = (size_t)(F.written % kRing) * 2;
        float out[2];
        for (int c = 0; c < 2; ++c) {
            const float y0 = F.work[(i - 1) * 2 + c], y1 = F.work[i * 2 + c], y2 = F.work[(i + 1) * 2 + c],
                        y3 = F.work[(i + 2) * 2 + c];
            const float a = -0.5f * y0 + 1.5f * y1 - 1.5f * y2 + 0.5f * y3;
            const float b = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
            const float d = -0.5f * y0 + 0.5f * y2;
            out[c] = (((a * t + b) * t + d) * t + y1) * boost;
        }
        const float peak = (std::max)(std::fabs(out[0]), std::fabs(out[1]));
        const float want = peak > kCeiling ? kCeiling / peak : 1.0f;
        F.lim_gain = want < F.lim_gain ? want : F.lim_gain + (want - F.lim_gain) * kLimRelease;
        for (int c = 0; c < 2; ++c) F.ring[w + c] = std::clamp(out[c] * F.lim_gain, -1.0f, 1.0f);
        ++F.written;
        F.in_pos += step;
    }
    // Keep the last 3 input frames for the next call.
    const size_t keep_from = total - 3;
    F.work.erase(F.work.begin(), F.work.begin() + keep_from * 2);
    F.in_pos -= (double)keep_from;
}

void game_feed_flush(int feed)
{
    Feed& F = feed_of(feed);
    std::lock_guard<std::mutex> lk(F.mu);
    F.flush_at = F.written;
}

uint64_t game_feed_reader_start(unsigned lead_frames, int feed)
{
    Feed& F = feed_of(feed);
    std::lock_guard<std::mutex> rl(F.mu);
    const uint64_t back = F.written > lead_frames ? F.written - lead_frames : 0;
    return back < F.flush_at ? F.flush_at : back;
}

size_t game_feed_peek(uint64_t* cursor, int16_t* out, size_t max_frames, int feed)
{
    Feed& F = feed_of(feed);
    std::lock_guard<std::mutex> rl(F.mu);
    if (*cursor < F.flush_at) *cursor = F.flush_at;                          // a skip: straight to the new audio
    if (F.written > *cursor + kRing - kRate) *cursor = F.written - kLead;    // fell far behind: catch up
    if (*cursor > F.written) *cursor = F.written;
    size_t n = (size_t)(F.written - *cursor);
    if (n > max_frames) n = max_frames;
    for (size_t i = 0; i < n; ++i) {
        const size_t k = (size_t)((*cursor + i) % kRing) * 2;
        for (int c = 0; c < 2; ++c) out[i * 2 + c] = (int16_t)std::lround(std::clamp(F.ring[k + c], -1.0f, 1.0f) * 32767.0f);
    }
    return n;
}

void game_feed_set_reader(uint64_t cursor, bool on, int feed)
{
    Feed& F = feed_of(feed);
    F.reader_cursor = cursor;
    F.reader_on = on;
}

long long game_feed_reader_ahead(uint64_t cursor, int feed)
{
    Feed& F = feed_of(feed);
    std::lock_guard<std::mutex> rl(F.mu);
    if (cursor < F.flush_at) cursor = F.flush_at;   // a skip: only the new audio counts
    return F.written > cursor ? (long long)(F.written - cursor) : 0;
}

uint64_t game_feed_written(int feed)
{
    Feed& F = feed_of(feed);
    std::lock_guard<std::mutex> rl(F.mu);
    return F.written;
}

long long game_feed_depth(int feed)
{
    Feed& F = feed_of(feed);
    if (!F.reader_on.load()) return -1;
    std::lock_guard<std::mutex> rl(F.mu);
    uint64_t from = F.reader_cursor.load();
    if (from < F.flush_at) from = F.flush_at;
    return F.written > from ? (long long)(F.written - from) : 0;
}

void game_audio_note_heard(int feed) { feed_of(feed).last_heard = GetTickCount64(); }

bool game_audio_custom_heard(unsigned ms, int feed)
{
    const unsigned long long t = feed_of(feed).last_heard.load();
    return t && GetTickCount64() - t < ms;
}

} // namespace fm
