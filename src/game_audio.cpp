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

std::mutex g_ring_mu;
std::vector<float> g_ring(kRing * 2);
uint64_t g_written = 0;            // frames written so far
uint64_t g_flush_at = 0;           // frame where the newest song / skip starts
unsigned g_in_rate = 0;
double g_in_pos = 1.0;             // resampler read position in g_work
std::vector<float> g_work;         // last 3 input frames, then the new ones (stereo)

std::atomic<float> g_feed_boost{1.0f};
// Limiter for music_boost: rides the volume instead of bending the wave. When a boosted peak would pass
// kCeiling the gain drops at once just enough, then comes back up over about a quarter second. Same gain on
// both channels, so the stereo picture stays put.
constexpr float kCeiling = 0.95f;
float g_lim_gain = 1.0f;           // under g_ring_mu
const float kLimRelease = 1.0f - std::exp(-1.0f / (0.25f * 48000.0f));

std::atomic<bool> g_reader_on{false};
std::atomic<uint64_t> g_reader_cursor{0};
std::atomic<unsigned long long> g_last_heard{0};

} // namespace

bool game_audio_install(LogFn log)
{
    g_log = log;
    {
        std::lock_guard<std::mutex> lk(g_ring_mu);
        g_work.assign(3 * 2, 0.0f);
    }
    g_on = true;
    return true;
}

void game_audio_uninstall() { g_on = false; }

void game_feed_set_boost_db(float db) { g_feed_boost = std::pow(10.0f, std::clamp(db, -12.0f, 18.0f) / 20.0f); }

void game_feed_push(const int16_t* in, size_t frames, unsigned rate, float gain)
{
    if (!g_on.load() || !rate || !frames) return;
    std::lock_guard<std::mutex> lk(g_ring_mu);
    if (rate != g_in_rate) {
        g_in_rate = rate;
        g_in_pos = 1.0;
        g_work.assign(3 * 2, 0.0f);
    }
    const float k = gain / 32768.0f;
    const float boost = g_feed_boost.load();
    const size_t old = g_work.size() / 2;
    g_work.resize((old + frames) * 2);
    for (size_t i = 0; i < frames * 2; ++i) g_work[old * 2 + i] = in[i] * k;
    const size_t total = g_work.size() / 2;
    const double step = (double)rate / kRate;
    // Cubic (Catmull-Rom) resampling to 48 kHz.
    while (g_in_pos + 2.0 < (double)total) {
        const size_t i = (size_t)g_in_pos;
        const float t = (float)(g_in_pos - (double)i);
        const size_t w = (size_t)(g_written % kRing) * 2;
        float out[2];
        for (int c = 0; c < 2; ++c) {
            const float y0 = g_work[(i - 1) * 2 + c], y1 = g_work[i * 2 + c], y2 = g_work[(i + 1) * 2 + c],
                        y3 = g_work[(i + 2) * 2 + c];
            const float a = -0.5f * y0 + 1.5f * y1 - 1.5f * y2 + 0.5f * y3;
            const float b = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
            const float d = -0.5f * y0 + 0.5f * y2;
            out[c] = (((a * t + b) * t + d) * t + y1) * boost;
        }
        const float peak = (std::max)(std::fabs(out[0]), std::fabs(out[1]));
        const float want = peak > kCeiling ? kCeiling / peak : 1.0f;
        g_lim_gain = want < g_lim_gain ? want : g_lim_gain + (want - g_lim_gain) * kLimRelease;
        for (int c = 0; c < 2; ++c) g_ring[w + c] = std::clamp(out[c] * g_lim_gain, -1.0f, 1.0f);
        ++g_written;
        g_in_pos += step;
    }
    // Keep the last 3 input frames for the next call.
    const size_t keep_from = total - 3;
    g_work.erase(g_work.begin(), g_work.begin() + keep_from * 2);
    g_in_pos -= (double)keep_from;
}

void game_feed_flush()
{
    std::lock_guard<std::mutex> lk(g_ring_mu);
    g_flush_at = g_written;
}

uint64_t game_feed_reader_start(unsigned lead_frames)
{
    std::lock_guard<std::mutex> rl(g_ring_mu);
    const uint64_t back = g_written > lead_frames ? g_written - lead_frames : 0;
    return back < g_flush_at ? g_flush_at : back;
}

size_t game_feed_peek(uint64_t* cursor, int16_t* out, size_t max_frames)
{
    std::lock_guard<std::mutex> rl(g_ring_mu);
    if (*cursor < g_flush_at) *cursor = g_flush_at;                        // a skip: straight to the new audio
    if (g_written > *cursor + kRing - kRate) *cursor = g_written - kLead;  // fell far behind: catch up
    if (*cursor > g_written) *cursor = g_written;
    size_t n = (size_t)(g_written - *cursor);
    if (n > max_frames) n = max_frames;
    for (size_t i = 0; i < n; ++i) {
        const size_t k = (size_t)((*cursor + i) % kRing) * 2;
        for (int c = 0; c < 2; ++c) out[i * 2 + c] = (int16_t)std::lround(std::clamp(g_ring[k + c], -1.0f, 1.0f) * 32767.0f);
    }
    return n;
}

void game_feed_set_reader(uint64_t cursor, bool on)
{
    g_reader_cursor = cursor;
    g_reader_on = on;
}

long long game_feed_reader_ahead(uint64_t cursor)
{
    std::lock_guard<std::mutex> rl(g_ring_mu);
    if (cursor < g_flush_at) cursor = g_flush_at;   // a skip: only the new audio counts
    return g_written > cursor ? (long long)(g_written - cursor) : 0;
}

uint64_t game_feed_written()
{
    std::lock_guard<std::mutex> rl(g_ring_mu);
    return g_written;
}

long long game_feed_depth()
{
    if (!g_reader_on.load()) return -1;
    std::lock_guard<std::mutex> rl(g_ring_mu);
    uint64_t from = g_reader_cursor.load();
    if (from < g_flush_at) from = g_flush_at;
    return g_written > from ? (long long)(g_written - from) : 0;
}

void game_audio_note_heard() { g_last_heard = GetTickCount64(); }

bool game_audio_custom_heard(unsigned ms)
{
    const unsigned long long t = g_last_heard.load();
    return t && GetTickCount64() - t < ms;
}

} // namespace fm
