#pragma once

#include "radio_engine.hpp"

namespace fm {

// Hooks the audio metadata lookup so the station hash of Custom resolves to its settings object.
bool meta_hook_install(LogFn log);
void meta_hook_set_custom_settings(void* settings);
// PROTOTYPE (multi-native): the same for a station of your own.
void meta_hook_set_station_settings(uint32_t hash, void* settings);

} // namespace fm
