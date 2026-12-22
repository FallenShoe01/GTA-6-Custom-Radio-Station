#pragma once

#include <utility>
#include <vector>

#include "radio_engine.hpp"

#include <cstdint>

namespace fm {

inline constexpr uint32_t kCustomHash = 0xF60CF1EAu;   // joaat("VIP_RADIO_CUSTOM"), same as PS5
// Stations of your own, one per folder in stations\, on the wheel right after Custom.
// Station i (1..n) has the hash joaat("VIP_RADIO_CUSTOM<id>") of its permanent id (station.ini).
// Room inside the plugin (logos, buffers, ids, text): as many as the wheel's raised window takes (112 entries, minus the
// game's 22 stations and Custom).
inline constexpr int kMaxExtraStations = 89;
// The game's radio wheel is a list view that shows a window of at most 30 entries (game+5BA9920: end = min(start +
// window, count)); past 30 the slices get mixed up. The plugin raises that window to kWheelWindow for the wheel
// (wheel_window_hook), so the wheel takes up to kWheelWindow entries. Without the hook (another game version): 30 entries,
// which with the game's 22 stations and Custom leaves 7 for stations of your own.
inline constexpr uint32_t kWheelWindow = 112;
inline constexpr uint32_t kWheelEntriesNoHook = 30;
inline constexpr int kWheelStationsNoHook = 7;
// Installs the window hook (once; true if it is in place). Call before deciding how many stations go on the wheel.
bool wheel_window_hook(LogFn log);
// The most wheel entries / stations of your own the wheel shows correctly, with or without the hook.
uint32_t wheel_max_entries();
int wheel_station_room();

// Adds the Custom station to the radio wheel (no-op if it is already there). Logs every step.
bool wheel_inject(LogFn log);
bool wheel_custom_on_wheel();
// Custom kept off the wheel (the plugin locks it; wheel_inject doesn't add it again), and whether it was ever built.
void wheel_set_custom_hidden(bool hidden);
bool wheel_custom_hidden();
bool wheel_custom_built();
// This station (Custom or one of yours, from wheel_native_station) is on the radio wheel now.
bool wheel_station_on_wheel(uintptr_t station);
uint32_t wheel_station_hash(uintptr_t station);   // a station's name hash; 0: none
// 0 = default donor logo, N = use the logo of wheel station N (1-based). Applies on next inject.
void wheel_set_icon_slot(int slot);
// Custom's wheel record uses this texture code (0 = as wheel_set_icon_slot says).
void wheel_set_custom_logo_code(uint64_t code);
// Custom's place on the wheel asks for this logo from now on (0: the logo of the station it was copied from, as
// before): set at once if Custom is on the wheel already.
void wheel_custom_logo_now(LogFn L, uint64_t code);
// Empty the clone's copied track lists so the game plays nothing on Custom (default on).
void wheel_set_silence(bool on);
// Long show: Custom takes this station's track list instead of the template's (0 = the template's).
void wheel_set_carrier(uint32_t station_hash);
// World mix: the game genre Custom carries ("hip_hop", "country", ...; "none" = no genre, so only the
// player ever tunes to it). Set before wheel_inject.
void wheel_set_world_genre(const char* name);
// Puts Custom's genre back if the game changed it (cheap; the plugin calls it every 2 seconds).
void wheel_keep_genre(LogFn log);
// Station i (1..) of yours carries this genre (its world_genre; "" = the general one).
void wheel_set_extra_genre(int i, const char* name);
// Text label for Custom's name on the wheel.
void wheel_set_label(uint32_t label);
bool wheel_custom_is_current();
uintptr_t wheel_clone();
// The native stations: 0 = Custom (wheel_clone), 1..n = the stations of your own; 0 if not built.
uintptr_t wheel_native_station(int i);
// The stations of your own (n of them, their hashes), added after Custom. Set before wheel_inject.
void wheel_set_extra_stations(int n, const uint32_t* hashes);
// Station i's logo (1..n; a texture code, 0 = Custom's logo). Set before it is added.
void wheel_set_extra_logo(int i, uint64_t code);
// The stations of your own use their own text labels (= their hashes; text_hook has their names).
void wheel_extra_own_labels(bool on);
// Station i's RadioStationSettings copy (1..n), or null.
void* wheel_extra_settings(int i);
// Custom's RadioStationSettings copy (what the game resolves the Custom hash to), or null.
void* wheel_custom_settings();
// The station (Custom or one of yours) whose settings these are (0: none of ours).
uintptr_t wheel_station_by_settings(void* settings);
// The game's own stations (not the mod's) in its station list: {station, name hash}.
std::vector<std::pair<uintptr_t, uint32_t>> wheel_game_stations();
// The game station the mod's stations were copied from (their shuffle bag is its).
uintptr_t wheel_template_station();

} // namespace fm
