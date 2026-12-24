# Windows-only checks for code that needs Windows (Media Foundation, Windows' own tags): built and run by CI.
cmake_minimum_required(VERSION 3.20)
project(gta6cr_tests CXX)
add_executable(gta6cr_tests mf_test.cpp ../src/mf_audio.cpp ../src/loudness.cpp ../src/tags.cpp ../src/shell_tags.cpp)
target_compile_features(gta6cr_tests PRIVATE cxx_std_20)
target_compile_definitions(gta6cr_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(gta6cr_tests PRIVATE mfplat mfreadwrite mfuuid ole32 propsys shell32)

add_executable(gta6cr_menu_tests menu_test.cpp ../src/menu_settings.cpp ../src/menu_ui.cpp)
target_compile_features(gta6cr_menu_tests PRIVATE cxx_std_20)
target_compile_options(gta6cr_menu_tests PRIVATE /utf-8)
target_compile_definitions(gta6cr_menu_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)

add_executable(gta6cr_switch_raster menu_switch_raster_test.cpp)
target_compile_features(gta6cr_switch_raster PRIVATE cxx_std_20)
target_compile_definitions(gta6cr_switch_raster PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)

add_executable(gta6cr_menu_persistence menu_persistence_test.cpp)
target_compile_features(gta6cr_menu_persistence PRIVATE cxx_std_20)
target_compile_options(gta6cr_menu_persistence PRIVATE /utf-8)
target_compile_definitions(gta6cr_menu_persistence PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_link_libraries(gta6cr_menu_persistence PRIVATE user32 gdi32 ole32 windowscodecs)

# The station decisions, played through thousands of made-up sessions.
add_executable(gta6cr_station_controls station_controls_test.cpp)
target_compile_features(gta6cr_station_controls PRIVATE cxx_std_20)
target_compile_options(gta6cr_station_controls PRIVATE /utf-8 /W4)

# The beat of your music (club lights), against made-up music whose beat is known.
add_executable(gta6cr_beat_track beat_track_test.cpp)
target_compile_features(gta6cr_beat_track PRIVATE cxx_std_20)
target_compile_options(gta6cr_beat_track PRIVATE /utf-8 /W4)
target_compile_definitions(gta6cr_beat_track PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)

# The Subsonic client and what it shares with Plex, against a server in the test itself (127.0.0.1 only).
add_executable(gta6cr_subsonic_tests subsonic_test.cpp ../src/subsonic.cpp ../src/plex.cpp ../src/server_music.cpp)
target_compile_features(gta6cr_subsonic_tests PRIVATE cxx_std_20)
target_compile_options(gta6cr_subsonic_tests PRIVATE /utf-8)
target_compile_definitions(gta6cr_subsonic_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(gta6cr_subsonic_tests PRIVATE winhttp bcrypt ws2_32)

# Optional offline host fixture. Ordinary decoder/menu builds need no VISE checkout.
set(GTA6CR_VISE_SOURCE "" CACHE PATH "VISE source checkout for the pause contract test")
if(GTA6CR_VISE_SOURCE)
    set(VISE_BUILD_CORE ON)
    set(VISE_ENABLE_IMGUI_OVERLAY OFF)
    set(BUILD_TESTING OFF)
    add_subdirectory("${GTA6CR_VISE_SOURCE}" vise EXCLUDE_FROM_ALL)
    # Built explicitly against 0.5.0+; the older host cannot compile this API.
    add_executable(gta6cr_vise_pause_api EXCLUDE_FROM_ALL vise_pause_api_test.cpp)
    target_compile_definitions(gta6cr_vise_pause_api PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(gta6cr_vise_pause_api PRIVATE vise::offline_core bcrypt user32)
    add_executable(gta6cr_vise_pause_contract vise_pause_contract_test.cpp)
    target_compile_definitions(gta6cr_vise_pause_contract PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(gta6cr_vise_pause_contract PRIVATE vise::offline_core bcrypt user32)
endif()

# Pure radio checks use assert(), including in Release. Two fixtures also
# exercise native wrappers and need the installed VISE SDK headers.
enable_testing()
set(GTA6CR_VISE_INCLUDE "" CACHE PATH "VISE SDK include folder for native Spotify tests")
set(radio_checks parked_volume vehicle_music spotify_capture_watch spotify_dialogue
    spotify_parked_feed spotify_parked_output spotify_parking_bounds spotify_playback spotify_route)
if(GTA6CR_VISE_INCLUDE)
    list(APPEND radio_checks spotify_focus spotify_preview)
endif()
foreach(check IN LISTS radio_checks)
    add_executable(gta6cr_${check} ${check}_test.cpp)
    target_compile_features(gta6cr_${check} PRIVATE cxx_std_20)
    target_compile_options(gta6cr_${check} PRIVATE /utf-8 /UNDEBUG)
    target_compile_definitions(gta6cr_${check} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
    if(GTA6CR_VISE_INCLUDE)
        target_include_directories(gta6cr_${check} PRIVATE "${GTA6CR_VISE_INCLUDE}")
    endif()
    add_test(NAME ${check} COMMAND gta6cr_${check})
endforeach()
