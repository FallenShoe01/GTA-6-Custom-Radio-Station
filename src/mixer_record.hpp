// mixer_record.hpp  --  the volumes the mod turned down, kept on disk (#126).
//
// While an app plays through the game, the mod turns it down in the Windows volume mixer and turns it back up
// when the game closes. A runner that ends everything the game started can end that too early, and Windows then
// keeps the app turned down. So the volume it had is written here first; the next time the mod sees the app
// still that quiet, it puts that volume back, and takes it as the app's real level.
#pragma once

#include <cstdio>
#include <cwchar>
#include <map>
#include <string>

namespace fm {

struct MixerRecord {
    std::wstring file;                       // empty: nothing is kept
    std::map<std::wstring, float> volumes;   // exe name (lower case) -> its volume before the mod turned it down

    // Lower than any level a person would leave an app at: the mod's own quiet level.
    static bool turned_down(float v) { return v <= 0.01f; }

    void load()
    {
        volumes.clear();
        if (file.empty()) return;
        FILE* f = _wfopen(file.c_str(), L"r, ccs=UTF-8");
        if (!f) return;
        wchar_t line[512];
        while (fgetws(line, 512, f)) {
            wchar_t* tab = wcschr(line, L'\t');
            if (!tab) continue;
            *tab = 0;
            const float v = (float)wcstod(tab + 1, nullptr);
            if (line[0] && v > 0.01f && v <= 1.0f) volumes[line] = v;
        }
        fclose(f);
    }

    void save() const
    {
        if (file.empty()) return;
        if (volumes.empty()) { _wremove(file.c_str()); return; }
        FILE* f = _wfopen(file.c_str(), L"w, ccs=UTF-8");
        if (!f) return;
        for (const auto& [exe, v] : volumes) fwprintf(f, L"%ls\t%.4f\n", exe.c_str(), v);
        fclose(f);
    }

    // The level to take as the app's own: what was kept for it when it is found still turned down.
    float baseline(const std::wstring& exe, float current) const
    {
        const auto it = volumes.find(exe);
        return it != volumes.end() && turned_down(current) ? it->second : current;
    }

    // The mod turned it down from this level (the first one is kept: later ones may be the mod's own).
    void note(const std::wstring& exe, float original)
    {
        if (turned_down(original) || volumes.count(exe)) return;
        volumes[exe] = original;
        save();
    }

    void clear()
    {
        if (volumes.empty()) return;
        volumes.clear();
        save();
    }
};

} // namespace fm
