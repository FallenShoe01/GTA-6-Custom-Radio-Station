// game_audio.hpp  --  the music buffer Custom's native station plays from.
//
// Every source (your files, YouTube, Plex, Subsonic, Spotify recorded from the app) is resampled to the game's
// 48 kHz, boosted (music_boost, with a limiter) and written into one ring of about 8 s. Custom's voices in the
// game (real_station.cpp, the native radio) each read it from their own position, like listeners of a live
// station; the radio engine keeps it filled about 0.7 s ahead of the slowest of them.
#pragma once

#include "beat_track.hpp"
#include "song_part.hpp"
#include "radio_engine.hpp"

#include <cstddef>
#include <cstdint>

namespace fm {

// One buffer per native station (0 = Custom, 1.. = the stations of your own; 8 s, about 3 MB,
// made when first filled). Every call takes the buffer as its last argument; leaving it out means Custom's.
inline constexpr int kFeeds = 90;   // Custom + 89 stations of your own (a ring is made only when a station plays)

// Turns the buffer on (the native radio is in place). Always true.
bool game_audio_install(LogFn log);
void game_audio_uninstall();

// Your music, from the radio engine's worker: interleaved stereo at `rate`, already at its volume.
void game_feed_push(const int16_t* stereo, size_t frames, unsigned rate, float gain, int feed = 0);
// Extra loudness for everything fed to the game (dB), with a limiter so peaks don't clip.
void game_feed_set_boost_db(float db);
// Song change / skip: readers drop what they have not played yet and go straight to the new audio.
void game_feed_flush(int feed = 0);
// How much of your music (frames at 48 kHz) the slowest of Custom's voices has left to read; -1 when none
// reads right now (the engine then keeps time like a radio playing on).
long long game_feed_depth(int feed = 0);
// The native radio's readers: a start position (lead frames behind the newest), a copy from a position as
// 16-bit stereo (frames copied; the position may jump on a skip), the slowest reader for game_feed_depth,
// and how much a position has ready to play (from the newest song / skip on).
uint64_t game_feed_reader_start(unsigned lead_frames, int feed = 0);
size_t game_feed_peek(uint64_t* cursor, int16_t* out, size_t max_frames, int feed = 0);
void game_feed_set_reader(uint64_t cursor, bool on, int feed = 0);
long long game_feed_reader_ahead(uint64_t cursor, int feed = 0);
// A paused station (a phone call, your pause): its voices get no music at all. Without it, a voice the game started
// (or restarted) during a call played the last moment of music again, so it cut in and out through the call.
void game_feed_set_held(bool held, int feed = 0);
// Frames written into the buffer so far (for the log: how fast music comes in).
uint64_t game_feed_written(int feed = 0);

// The beat of a station's music at a position of its buffer (what a voice plays now), for the game's lights and dancers.
Beat game_feed_beat(double frame, int feed = 0);
int game_feed_part(int feed = 0);   // calm, normal or wild (song_part.hpp)
// Another song began without a skip (an app's own playlist): look for its beat afresh.
void game_feed_new_song(int feed = 0);

// ---- Spotify in cars (PR #124 by jon2281): the buffer the app's recording goes into (Custom's by default) ----
// That buffer is a live source (Spotify recorded as it plays).
void game_feed_set_live(bool on, int feed = 0);
// Spotify's live gain (dialogue, parked car), applied as Custom's voices read, so what is buffered follows at once.
void game_feed_set_spotify_gain(float gain);
// Parked car: when the car's radio powers down, the plugin's own output carries on from where Custom's voices
// last read (begin_parked, from a read under 1.5 s ago), or, at the first start only, from 360 ms of fresh music
// (start_cabin). Meanwhile Custom's voices get nothing. read_parked returns 48 kHz stereo with the base gain and
// boost applied, not the dialogue/parked gain; a short read is not padded. end_parked(true) lets Custom's voices
// go on from where the parked output got to; false drops what it didn't play.
bool game_feed_begin_parked(unsigned* depth_ms, unsigned* cursor_age_ms = nullptr);
bool game_feed_start_cabin(unsigned* depth_ms);
size_t game_feed_read_parked(int16_t* stereo, size_t frames);
void game_feed_end_parked(bool resume_native);

// Custom's voice is playing in the game right now (the native radio, every decoder tick).
void game_audio_note_heard(int feed = 0);
// True if one of Custom's voices played within the last `ms` milliseconds (a radio near you is on Custom).
bool game_audio_custom_heard(unsigned ms, int feed = 0);

} // namespace fm
