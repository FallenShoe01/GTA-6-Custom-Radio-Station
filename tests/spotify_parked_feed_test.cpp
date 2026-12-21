// Spotify in cars (PR #124) on the native radio's buffer (PR #128): the parked car's output and Custom's voices take
// turns reading the live buffer, without touching game memory, opening an audio endpoint or launching a media player.
#include "../src/game_audio.cpp"
#include <cassert>
#include <cstdio>

int main() {
    using namespace fm;
    unsigned depth = 777;
    int16_t pcm[16]{};
    int16_t out[16]{};
    Feed& F = g_feeds[0];
    // A voice of Custom's reading (as the native radio's decoder pump does).
    uint64_t car = 0;
    const auto voice = [&](size_t frames) {   // the pump moves its own position on by what it took
        const size_t n = game_feed_peek(&car, out, frames);
        car += n;
        return n;
    };
    assert(!game_feed_begin_parked(&depth) && !depth);
    g_on = true;
    game_feed_set_live(true);
    assert(!game_feed_begin_parked(nullptr)); // no real reader yet
    // The voice stops two frames before a ring wrap. Leave an unusual 1.3 s of buffered music.
    F.ring.assign(kRing * 2, 0.0f);
    const uint64_t first = kRing - 4;
    F.written = first + 2 + 62400;
    car = first;
    for (int i = 0; i < 32; ++i) {
        const size_t k = (first + i) % kRing * 2;
        F.ring[k] = float(i + 1) / 32767.f;
        F.ring[k + 1] = -F.ring[k];
    }
    assert(voice(2) == 2 && out[0] == 1 && out[1] == -1 && out[2] == 2);
    assert(game_feed_begin_parked(&depth) && depth == 1300);
    assert(!game_feed_begin_parked(nullptr));
    game_feed_set_spotify_gain(.25f);
    assert(voice(2) == 0); // no native duplicate while parked
    assert(game_feed_read_parked(pcm, 5) == 5);
    for (int i = 0; i < 5; ++i)
        assert(pcm[2*i] == i+3 && pcm[2*i+1] == -(i+3)); // no second gain
    game_feed_end_parked(true);
    assert(!game_feed_read_parked(pcm, 1));
    assert(game_feed_begin_parked(nullptr)); // quick re-exit before the voice reads again
    assert(game_feed_read_parked(pcm, 1) == 1 && pcm[0] == 8);
    game_feed_end_parked(true);
    game_feed_end_parked(true);
    // The voice goes on exactly where the parked output stopped, at the live gain.
    assert(voice(2) == 2 && car == first + 10);
    assert(std::abs(out[0] - 9 * .25f) <= 1 && std::abs(out[2] - 10 * .25f) <= 1);
    assert(game_feed_begin_parked(nullptr));
    assert(game_feed_read_parked(pcm, 1) == 1 && pcm[0] == 11);
    game_feed_flush();
    assert(!game_feed_read_parked(pcm, 1) && !game_feed_begin_parked(nullptr));
    game_feed_end_parked(true);
    assert(!g_parked.returning_ms);

    g_hand_cursor = F.written + 1;
    F.written += 3;
    g_hand_ms = GetTickCount64() - 1600;
    assert(!game_feed_begin_parked(nullptr));
    g_hand_ms = GetTickCount64();
    assert(game_feed_begin_parked(nullptr));
    assert(game_feed_read_parked(pcm, 4) == 2 && !game_feed_read_parked(pcm, 1));
    game_feed_end_parked(false);
    assert(!game_feed_begin_parked(nullptr));
    g_hand_cursor = F.written + 1;
    F.written = g_hand_cursor + kTooOld + 1;
    assert(!game_feed_begin_parked(nullptr));
    ++g_hand_cursor;
    assert(game_feed_begin_parked(&depth) && depth == 4000);
    game_feed_set_live(false);
    assert(!game_feed_read_parked(pcm, 1) && !game_feed_begin_parked(nullptr));
    std::puts("PASS continuous parked stereo across wrap, no duplicate, rapid re-entry, exact native handback, flush and stale rejection");

    // A cold start uses only music added after this flush.
    constexpr size_t lead = 17280;
    std::vector<int16_t> samples((lead + 7200) * 2);
    for (size_t i = 0; i < samples.size()/2; ++i) {
        samples[2*i] = int16_t(i + 1);
        samples[2*i+1] = -samples[2*i];
    }
    game_feed_set_spotify_gain(1.f);
    game_feed_flush();
    assert(!game_feed_start_cabin(&depth) && !depth);
    game_feed_set_live(true);
    game_feed_push(samples.data(), lead - 1, kRate, 1.f);
    assert(!game_feed_start_cabin(&depth) && !depth);
    game_feed_push(samples.data() + 2 * (lead - 1), 1, kRate, 1.f);
    assert(game_feed_start_cabin(&depth) && depth == 360);
    assert(!game_feed_start_cabin(nullptr) && !game_feed_begin_parked(nullptr));
    car = F.flush_at;
    assert(voice(2) == 0); // the parked output has it
    assert(game_feed_read_parked(pcm, 5) == 5);
    // The cubic resampler starts each song with two silent frames.
    const int base = pcm[4];
    assert(pcm[5] == -base && pcm[6] == base + 1 && pcm[8] == base + 2);
    game_feed_end_parked(true);
    assert(!game_feed_start_cabin(nullptr));
    assert(voice(2) == 2 && out[0] == base + 3 && out[2] == base + 4);
    assert(!game_feed_start_cabin(nullptr));

    game_feed_flush();
    game_feed_push(samples.data(), lead + 7200, kRate, 1.f);
    assert(game_feed_start_cabin(&depth) && depth == 360);
    assert(game_feed_read_parked(pcm, 1) == 1 && pcm[1] == -pcm[0] && pcm[0] > 7000);
    game_feed_end_parked(false);
    game_feed_push(samples.data(), lead, kRate, 1.f);
    assert(!game_feed_start_cabin(nullptr)); // closing a reader does not arm a new start

    game_feed_flush();
    game_feed_push(samples.data(), lead + 7200, kRate, 1.f);
    car = game_feed_reader_start(lead);
    assert(voice(4) == 4);
    const int id = out[6];
    assert(!game_feed_start_cabin(&depth) && !depth); // a voice read first: the cabin start is gone
    assert(game_feed_begin_parked(&depth)); // native-to-parked stays available
    assert(game_feed_read_parked(pcm, 1) == 1 && pcm[0] == id + 1);
    game_feed_end_parked(true);
    assert(voice(1) == 1 && out[0] == id + 2);
    std::puts("PASS 360 ms cabin startup, native ownership, exact handback and one claim per flush");
}
