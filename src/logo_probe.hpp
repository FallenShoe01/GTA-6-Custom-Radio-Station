#pragma once
// TEMPORARY research build (branch logo-research): watches how the game loads its UI texture index, to find out
// whether new logo textures can be added. Logs only; changes nothing in the game.

#include "radio_engine.hpp"

#include <cstdint>

namespace fm {

// Hooks the texture index parser and the pack opener (pass-through) and watches the texture pools. Call early.
void logo_probe_start(LogFn log);
// From custom_logo.cpp's DirectStorage hooks.
void logo_probe_ds_open(const wchar_t* path, void* file);
void logo_probe_ds_read(const void* source, uint64_t offset, uint32_t source_size, uint32_t destination_size,
                        uint64_t options, bool ui_file, bool logo);

} // namespace fm
