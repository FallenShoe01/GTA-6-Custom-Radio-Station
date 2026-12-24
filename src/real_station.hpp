#pragma once

// Custom as a native station of the game, with its own track, song and decoder. See real_station.cpp.

#include "radio_engine.hpp"

namespace fm {

// Hooks the game for Custom's own station. False (and logs why) if the game is not the expected version.
bool real_station_install(LogFn log);
// True once the native station has given up for good (another game version, a hook refused): no use retrying.
bool real_station_gave_up();
// Once per game frame, from the plugin tick (game thread): keeps Custom's track table on its station.
void real_station_tick();
// Native station `station` plays music buffer `feed` (game_audio). The second station
// plays Custom's buffer until the plugin gives it its own music.
void real_station_set_feed(int station, int feed);
// Separate stations is on (many stations of yours on the wheel): the loop watch then counts
// only the station your car is tuned to (set_tuned: 0 = Custom, 1.. = yours, -1 = none) and needs 20 starts in 3 s.
void real_station_set_many(bool many);
void real_station_set_tuned(int station);
// The game's dancers get the beat of your music, and club lights and dancers its calm, normal and wild parts
// (club_lights=1). Off: as before, they get those of the song your station was copied from.
void real_station_set_beat(bool on);
// Ad and news breaks (#106), game thread: station i (0 = Custom, then your own stations) gets the game's adverts, news
// and DJ lines next to its own show (begin), then its own table back (end). One station at a time. False: no break
// now (the native station isn't ready).
bool real_station_break_begin(int i);
void real_station_break_end();

} // namespace fm
