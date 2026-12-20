#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace fm {
// Exact vehicle handle, including generation. Keep session data in memory only.
// Relative offsets follow a later change of the global level. Global mute wins.
struct CarLevels {
    struct Key {
        uint64_t lo = 0, hi = 0;
        bool valid() const { return lo || hi; }
        bool operator==(const Key&) const = default;
    };
    struct Entry { Key id{}; int offset = 0; };
    std::array<Entry,64> entries{};
    size_t next = 0;
    // A drive usually queries one vehicle on every tick. Cache misses as well
    // as hits, and invalidate on every edit (including ring replacement).
    Entry last{};
    int offset(Key k) {
        if (!k.valid()) return 0;
        if (last.id == k) return last.offset;
        last = {k, 0};
        for (const auto& e : entries) if (e.id == k) { last = e; break; }
        return last.offset;
    }
    static int effective(int volume, int delta) {
        return volume <= 0 ? 0 : std::clamp(volume + delta, 0, 100);
    }
    int adjust(Key k, int base, int delta) {
        if (!k.valid() || base <= 0) return base;
        Entry* e = nullptr;
        for (auto& row : entries) if (row.id == k) { e = &row; break; }
        if (!e) {
            e = &entries[next];
            next = (next+1) % entries.size();
            *e = {k, 0};
        }
        const int level = std::clamp(effective(base, e->offset) + delta, 0, 100);
        last = {};
        e->offset = level - base;
        return level;
    }
};

// Direct Spotify's volume mixer has no PCM filter. Use door angles to smooth
// the extra attenuation of a closed cabin. Never increase the original gain.
struct CabinDoors {
    uint64_t due = 0;
    CarLevels::Key parked{};
    float factor = 1.0f, desired = 1.0f;
    static float level(float widest, int strength) {
        if (!std::isfinite(widest) || widest < 0.0f) return 1.0f;
        return 1.0f - (1.0f - (std::min)(widest, 1.0f)) * std::clamp(strength, 0, 80) * 0.01f;
    }
    template<class ReadDoors>
    float tick(CarLevels::Key car, uint64_t now, double dt, int strength, ReadDoors read) {
        if (!car.valid() || strength <= 0) {
            *this = {};
            return 1.0f;
        }
        if (parked != car) { *this = {}; parked = car; }
        if (now >= due) {
            desired = level(read(), strength);
            due = now + 100;
        }
        const float step = std::isfinite(dt) ? static_cast<float>(std::clamp(dt * 7.0, 0.0, 1.0)) : 0.0f;
        factor += step * (desired - factor);
        return factor;
    }
};
} // namespace fm
