// Exercise the actual live ring and decoder fill without touching game memory,
// opening an audio endpoint, or launching a media player.
#include "../src/game_audio.cpp"
#include <cassert>
#include <cstdio>

namespace fm {
uint8_t* find_game_base() { return nullptr; }
}

int main() {
    using namespace fm;
    unsigned depth = 777;
    int16_t pcm[16]{};
    float out[16]{};
    assert(!game_feed_begin_parked(&depth) && !depth);
    g_on = true;
    game_feed_set_live(true);
    assert(!game_feed_begin_parked(nullptr)); // no real reader yet
    auto& car = g_streams[9];
    auto& inactive = g_streams[10];
    inactive.cursor_set = true;
    inactive.cursor = 30;
    // The native cursor stops two frames before a ring wrap. Leave an
    // unusual 1.3 s of buffered music, more than the default live lead.
    const uint64_t first = kRing - 4;
    g_written = first + 2 + 62400;
    car.cursor = first;
    car.cursor_set = true;
    for (int i = 0; i < 32; ++i) {
        const size_t k = (first + i) % kRing * 2;
        g_ring[k] = float(i + 1) / 32768.f;
        g_ring[k + 1] = -g_ring[k];
    }
    fill(car, out, 2, 2);
    assert(out[0] * 32768.f == 1 && out[2] * 32768.f == 2);
    assert(game_feed_begin_parked(&depth) && depth == 1300);
    assert(!game_feed_begin_parked(nullptr));
    game_feed_set_spotify_gain(.25f);
    fill(car, out, 2, 2);
    assert(!out[0] && !out[1] && !out[2] && !out[3]); // no native duplicate
    assert(game_feed_read_parked(pcm, 5) == 5);
    for (int i = 0; i < 5; ++i)
        assert(pcm[2*i] == i+3 && pcm[2*i+1] == -(i+3)); // no second gain
    game_feed_end_parked(true);
    assert(!inactive.cursor_set && !game_feed_read_parked(pcm, 1));
    assert(game_feed_begin_parked(nullptr)); // quick re-exit before a packet
    assert(game_feed_read_parked(pcm, 1) == 1 && pcm[0] == 8);
    game_feed_end_parked(true);
    game_feed_end_parked(true);
    fill(car, out, 2, 2);
    assert(out[0] * 32768.f == 9.f * .25f && out[2] * 32768.f == 10.f * .25f);
    assert(game_feed_begin_parked(nullptr));
    assert(game_feed_read_parked(pcm, 1) == 1 && pcm[0] == 11);
    game_feed_flush();
    assert(!game_feed_read_parked(pcm, 1) && !game_feed_begin_parked(nullptr));
    game_feed_end_parked(true);
    assert(!g_parked.returning_ms);

    g_hand_cursor = g_written + 1;
    g_written += 3;
    g_hand_ms = GetTickCount64() - 1600;
    assert(!game_feed_begin_parked(nullptr));
    g_hand_ms = GetTickCount64();
    assert(game_feed_begin_parked(nullptr));
    assert(game_feed_read_parked(pcm, 4) == 2 && !game_feed_read_parked(pcm, 1));
    game_feed_end_parked(false);
    assert(!game_feed_begin_parked(nullptr));
    g_hand_cursor = g_written + 1;
    g_written = g_hand_cursor + kTooOld + 1;
    assert(!game_feed_begin_parked(nullptr));
    ++g_hand_cursor;
    assert(game_feed_begin_parked(&depth) && depth == 4000);
    game_feed_set_live(false);
    assert(!game_feed_read_parked(pcm, 1) && !game_feed_begin_parked(nullptr));
    std::puts("PASS continuous parked stereo across wrap, no duplicate, rapid re-entry, exact native handback, flush and stale rejection");

    // A cold start uses only PCM added after this flush, even if an unrelated
    // old handover timestamp and cursor still look recent.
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
    // A native packet waiting for its first refill has not actually consumed anything.
    fill(car, out, 2, 2);
    assert(out[0] == 0.f && out[2] == 0.f);
    game_feed_push(samples.data() + 2 * (lead - 1), 1, kRate, 1.f);
    assert(game_feed_start_cabin(&depth) && depth == 360);
    assert(!game_feed_start_cabin(nullptr) && !game_feed_begin_parked(nullptr));
    fill(car, out, 2, 2);
    assert(out[0] == 0.f && out[2] == 0.f);
    assert(game_feed_read_parked(pcm, 5) == 5);
    // The cubic resampler initializes its history with two silent frames.
    assert(pcm[0] == 0 && pcm[2] == 0 && pcm[4] == 1 && pcm[5] == -1 && pcm[8] == 3);
    game_feed_end_parked(true);
    assert(!game_feed_start_cabin(nullptr));
    fill(car, out, 2, 2);
    assert(out[0] * 32768.f == 4 && out[2] * 32768.f == 5);
    assert(!game_feed_start_cabin(nullptr));

    game_feed_flush();
    game_feed_push(samples.data(), lead + 7200, kRate, 1.f);
    assert(game_feed_start_cabin(&depth) && depth == 360);
    assert(game_feed_read_parked(pcm, 1) == 1 && pcm[0] == 7199 && pcm[1] == -7199);
    game_feed_end_parked(false);
    game_feed_push(samples.data(), lead, kRate, 1.f);
    assert(!game_feed_start_cabin(nullptr)); // closing a reader does not arm a new capture

    game_feed_flush();
    game_feed_push(samples.data(), lead + 7200, kRate, 1.f);
    fill(car, out, 4, 2);
    // A normal live decoder may choose its previous depth. Check the exact
    // ID at its chosen cursor, rather than assuming full pre-roll.
    assert(car.cursor >= g_flush_at + 4);
    const int first_id = int(car.cursor - g_flush_at - 4) + 1;
    assert(out[4] * 32768.f == first_id && out[6] * 32768.f == first_id + 1);
    const auto before = car.cursor;
    assert(!game_feed_start_cabin(&depth) && !depth && car.cursor == before);
    fill(car, out, 2, 2);
    assert(out[0] * 32768.f == first_id + 2 && out[2] * 32768.f == first_id + 3);
    assert(game_feed_begin_parked(&depth)); // native-to-parked remains available
    assert(game_feed_read_parked(pcm, 1) == 1 && pcm[0] == first_id + 4);
    game_feed_end_parked(true);
    assert(!game_feed_start_cabin(nullptr));
    std::puts("PASS 360 ms cabin startup, initial silence trim, native ownership, exact handback and one claim per flush");
}
