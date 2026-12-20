#pragma once
#include <cstdint>

namespace fm {
enum class Voice { none, player, partner, call, interaction, participant };
struct StoryVoice {
    bool player = false;
    bool partner = false;
    bool call = false;
    bool interaction = false;
    bool participant = false;
    bool script = false;
};

// A conversation elsewhere, an idle phone and a preloaded line never qualify.
// A participant is evidence of a possible reply, not the addressee of each line.
// Bound that weaker signal if the game never clears its participant flag.
struct DialogueFilter {
    static constexpr uint64_t reply_limit_ms = 12000;
    uint64_t listener_start = 0;
    uint64_t last_listener = 0;
    bool tracking = false;
    Voice reason = Voice::none;
    Voice update(uint64_t now, StoryVoice v) {
        if (v.call || v.player || v.partner || v.interaction) {
            tracking = false;
            return reason = v.call ? Voice::call : v.player ? Voice::player :
                            v.partner ? Voice::partner : Voice::interaction;
        }
        if (v.participant && v.script) {
            if (!tracking || now < last_listener || now - last_listener > 750) {
                listener_start = now;
                tracking = true;
            }
            last_listener = now;
            if (now - listener_start < reply_limit_ms) return reason = Voice::participant;
        }
        return reason = Voice::none;
    }
    static const char* label(Voice v) {
        switch (v) {
            case Voice::player: return "player speech";
            case Voice::partner: return "partner speech";
            case Voice::call: return "connected call";
            case Voice::interaction: return "direct reply";
            case Voice::participant: return "story conversation";
            default: return "idle";
        }
    }
};

// Keep the user's saved station volume separate from a temporary playback mute.
struct RadioPriority {
    static bool block_stock(bool enabled, bool seated, bool selected, bool spotify,
                            uint32_t station, uint32_t custom) {
        return enabled && seated && selected && spotify && station != custom;
    }
    static int level(bool block, int requested) {
        return block ? 0 : requested;
    }
    static bool allow_speakers(bool game_sound, bool world_enabled, bool seated, bool custom_live) {
        return game_sound || (world_enabled && !seated && !custom_live);
    }
    static bool refresh_mute(bool seated, uint32_t before, uint32_t after, bool was_off, bool on) {
        return seated && (before != after || (was_off && on));
    }
};
} // namespace fm
