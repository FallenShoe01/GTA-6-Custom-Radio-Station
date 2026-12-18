#pragma once

#include "radio_engine.hpp"

#include <cstdint>

namespace fm {

inline constexpr uint32_t kCustomHash = 0xF60CF1EAu;   // joaat("VIP_RADIO_CUSTOM"), same as PS5
// PROTOTYPE (multi-native, step 1): a second native station, joaat("VIP_RADIO_CUSTOM2"). For now it plays the same music
// as Custom, so the rest of the plugin treats it as Custom (our_station_as_custom).
inline constexpr uint32_t kStation2Hash = 0x8422CC64u;
inline uint32_t our_station_as_custom(uint32_t h) { return h == kStation2Hash ? kCustomHash : h; }

// Adds the Custom station to the radio wheel (no-op if it is already there). Logs every step.
bool wheel_inject(LogFn log);
bool wheel_custom_on_wheel();
// 0 = default donor logo, N = use the logo of wheel station N (1-based). Applies on next inject.
void wheel_set_icon_slot(int slot);
// EXPERIMENT (logo-research): Custom's wheel record uses this texture code (0 = as wheel_set_icon_slot says).
void wheel_set_custom_logo_code(uint64_t code);
// Empty the clone's copied track lists so the game plays nothing on Custom (default on).
void wheel_set_silence(bool on);
// Long show: Custom takes this station's track list instead of the template's (0 = the template's).
void wheel_set_carrier(uint32_t station_hash);
// World mix: the game genre Custom carries ("hip_hop", "country", ...; "none" = no genre, so only the
// player ever tunes to it). Set before wheel_inject.
void wheel_set_world_genre(const char* name);
// Puts Custom's genre back if the game changed it (cheap; the plugin calls it every 2 seconds).
void wheel_keep_genre(LogFn log);
// Text label for Custom's name on the wheel.
void wheel_set_label(uint32_t label);
bool wheel_custom_is_current();
uintptr_t wheel_clone();
// PROTOTYPE: the native stations: 0 = Custom (wheel_clone), 1 = the second station; 0 if not built.
uintptr_t wheel_native_station(int i);
// PROTOTYPE: the second station's logo (a texture code, 0 = Custom's logo). Set before it is added.
void wheel_set_station2_logo(uint64_t code);
// PROTOTYPE: the second station's RadioStationSettings copy, or null.
void* wheel_station2_settings();
// Custom's RadioStationSettings copy (what the game resolves the Custom hash to), or null.
void* wheel_custom_settings();

} // namespace fm
