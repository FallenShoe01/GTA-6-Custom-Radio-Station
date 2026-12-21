#pragma once

#include "radio_engine.hpp"

namespace fm {

// Hooks the audio metadata lookup so the station hash of Custom resolves to its settings object.
bool meta_hook_install(LogFn log);
void meta_hook_set_custom_settings(void* settings);
// The same for a station of your own.
void meta_hook_set_station_settings(uint32_t hash, void* settings);
// One of the station lists this hook hands the game: the settings of the station it stands for (null: not one of ours).
void* meta_list_settings(uint64_t list);

} // namespace fm
