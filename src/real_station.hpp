#pragma once

// EXPERIMENTAL: Custom as a native station of the game, with its own track, song and decoder. See real_station.cpp.

#include "radio_engine.hpp"

namespace fm {

// Hooks the game for Custom's own station. False (and logs why) if the game is not the expected version.
bool real_station_install(LogFn log);
// True once the native station has given up for good (another game version, a hook refused): no use retrying.
bool real_station_gave_up();
// Once per game frame, from the plugin tick (game thread): keeps Custom's track table on its station.
void real_station_tick();

} // namespace fm
