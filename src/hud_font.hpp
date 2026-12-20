#pragma once
// The HUD's fonts and button pictures for VISE's overlay.
//
// VISE reads them only from its own scripts folder, by relative path; a path to the radio's folder or to
// C:\Windows\Fonts is refused. So they are copied to scripts\gta6-custom-radio-hud at the start.
//
// VISE sizes a font by its whole line (ascent + descent), Windows by its letters (the em square). The same number
// gives smaller text in VISE, so line_ratio() converts: the HUD then has one size with every VISE version.
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace fm::hud_font {
namespace fs = std::filesystem;
inline constexpr char kDir[] = "gta6-custom-radio-hud/";

// Line height / em size of a TrueType or OpenType font; 0 when it isn't one.
inline float line_ratio(const std::vector<unsigned char>& d)
{
    const auto u16 = [&](size_t at) -> unsigned { return at + 2 <= d.size() ? (d[at] << 8 | d[at + 1]) : 0u; };
    const auto u32 = [&](size_t at) -> size_t { return (size_t)u16(at) << 16 | u16(at + 2); };
    if (d.size() < 12) return 0.f;
    size_t head = 0, hhea = 0;
    for (unsigned i = 0, n = u16(4); i < n; ++i) {
        const size_t at = 12 + 16 * (size_t)i;
        if (at + 16 > d.size()) return 0.f;
        if (!memcmp(&d[at], "head", 4)) head = u32(at + 8);
        if (!memcmp(&d[at], "hhea", 4)) hhea = u32(at + 8);
    }
    if (!head || !hhea) return 0.f;
    const unsigned em = u16(head + 18);
    const int line = (int16_t)u16(hhea + 4) - (int16_t)u16(hhea + 6);
    const float k = em ? (float)line / (float)em : 0.f;
    return k >= 0.5f && k <= 3.f ? k : 0.f;
}

inline float file_ratio(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return 0.f;
    return line_ratio({std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()});
}

// Copies only what changed: a font the user replaced is picked up at the next start.
inline bool copy_changed(const fs::path& from, const fs::path& to)
{
    std::error_code a, b, c, d;
    if (fs::file_size(from, a) == fs::file_size(to, b) && !a && !b &&
        fs::last_write_time(from, c) == fs::last_write_time(to, d) && !c && !d)
        return true;
    std::error_code e;
    return fs::copy_file(from, to, fs::copy_options::overwrite_existing, e) && !e;
}

struct Ready {
    float body = 0.f, heading = 0.f;   // line ratio of each copied font; 0 = not there
    int pictures = 0;
};

// theme: the radio's radio-menu-theme folder; its sibling "fonts" has the spare for each font.
inline Ready prepare(const fs::path& theme, const fs::path& scripts)
{
    Ready r;
    if (theme.empty() || scripts.empty()) return r;
    const fs::path out = scripts / kDir;
    std::error_code e;
    fs::create_directories(out / "prompts", e);
    const auto font = [&](const char* name, const char* spare) {
        for (const fs::path& from : {theme / name, theme.parent_path() / "fonts" / spare})
            if (const float k = file_ratio(from); k > 0.f && copy_changed(from, out / name)) return k;
        return 0.f;
    };
    r.body = font("body.ttf", "Barlow-SemiBold.ttf");
    r.heading = font("heading.ttf", "BarlowCondensed-Bold.ttf");
    for (fs::directory_iterator it(theme / "prompts", e), end; !e && it != end; it.increment(e))
        if (it->path().extension() == ".png" && copy_changed(it->path(), out / "prompts" / it->path().filename())) ++r.pictures;
    return r;
}
} // namespace fm::hud_font
