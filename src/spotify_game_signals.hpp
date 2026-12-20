#pragma once
#include "spotify_focus.hpp"
#include "spotify_car.hpp"
#include <vise_game.hpp>
#include <vise/game_ui.hpp>
#include <windows.h>
#include <cstddef>

namespace fm {
// The optional bridge reports the game's connected call screen. Reading it
// never changes the phone, the call, or the game's UI.
struct RadioCallReader {
    vise_gameui_api_v1 ui{};
    uint64_t retry = 0;
    bool connected(uint64_t now) {
        if (!ui.ctx) {
            if (now < retry) return false;
            retry = now + 5000;
            using GetUi = int (VISE_CALL*)(void*, uint32_t);
            const auto core = GetModuleHandleW(L"vise_core.dll");
            const auto get = core ? reinterpret_cast<GetUi>(GetProcAddress(core, "vise_core_get_gameui_api")) : nullptr;
            vise_gameui_api_v1 candidate{};
            if (!get || !get(&candidate, sizeof candidate) ||
                candidate.version != VISE_GAMEUI_API_VERSION ||
                candidate.size < offsetof(vise_gameui_api_v1, phone_call_state) + sizeof candidate.phone_call_state ||
                !candidate.ctx || !candidate.phone_call_state) return false;
            ui = candidate;
        }
        vise_gameui_phone_call_info_t info{};
        info.size = sizeof info;
        return ui.phone_call_state(ui.ctx, &info) == VISE_OK && info.screen_registered && info.is_on_call;
    }
};

inline StoryVoice read_story_voice(const vise::game::NativeInvoker& inv,
                                   vise::NativeHandle player, bool on_call) {
    namespace N = vise::natives;
    using Story = vise::game::Protagonist;
    const Story story(inv);
    const auto is_lead = [](uint32_t id) { return id == Story::kPersCharJason || id == Story::kPersCharLucia; };
    const auto exists = [&](vise::NativeHandle h) {
        return h.valid() && inv.call<bool>(N::ENTITY::DOES_ENTITY_EXIST, h);
    };
    StoryVoice v{};
    v.call = on_call;
    if (v.call || !exists(player)) return v;
    const int index = inv.call<int>(N::PLAYER::GET_PLAYER_INDEX);
    if (index < 0 || index > 255 || !is_lead(story.get_character_hash(static_cast<uint8_t>(index)))) return v;
    const auto speaking = [&](vise::NativeHandle h) {
        const auto context = inv.try_call<uint32_t>(N::AUDIO::_GET_PLAYING_SPEECH_CONTEXT, h);
        return context ? *context != 0 : inv.call<bool>(N::AUDIO::IS_ANY_SPEECH_PLAYING, h);
    };
    v.player = speaking(player);
    if (v.player) return v;
    vise::NativeHandle partner{};
    if (inv.call<bool>(N::PLAYER::_IS_SWITCH_PARTNER_ACTIVE) && is_lead(story.get_partner_character_hash()))
        partner = story.get_partner_ped();
    const bool has_partner = exists(partner);
    if (has_partner) v.partner = speaking(partner);
    if (v.partner) return v;

    // Looking at a pedestrian is insufficient. Require live speech AND a
    // response directed at one of the two protagonists.
    alignas(16) vise::NativeHandle npc{};
    if (inv.call<bool>(N::PLAYER::GET_PLAYER_INTERACTION_TARGET_ENTITY, index, &npc, false, false) &&
        exists(npc) && inv.call<bool>(N::ENTITY::IS_ENTITY_A_PED, npc) && speaking(npc)) {
        const auto replying_to = [&](vise::NativeHandle lead) {
            return inv.call<bool>(N::PED::_GET_IS_PED_SAYING_HELLO_TO_PED, npc, lead) ||
                   inv.call<bool>(N::PED::_GET_IS_PED_INSULTING_PED, npc, lead);
        };
        v.interaction = replying_to(player) || (has_partner && replying_to(partner));
        if (v.interaction) return v;
    }

    // Query membership on the two story actors only. No line is inferred from
    // the global signal alone. Missing native results fail open at normal gain.
    const auto member = [&](vise::NativeHandle h) {
        return inv.try_call<bool>(N::AUDIO::_IS_PED_IN_ANY_CONVERSATION, h, false).value_or(false);
    };
    v.participant = member(player) || (has_partner && member(partner));
    if (v.participant) v.script = vise::game::AudioScene(inv).is_any_scripted_conversation_playing(false);
    return v;
}

// Only called for the parked vehicle validated on this tick. Missing data or a
// vehicle with no passenger doors should leave its existing distance fade intact.
inline float widest_cabin_door(const vise::game::NativeInvoker& inv, vise::NativeHandle car) {
    namespace V = vise::natives::VEHICLE;
    float widest = -1.0f;
    if (!car.valid()) return widest;
    for (int i = 0; i < 4; ++i) {
        const auto has = inv.try_call<bool>(V::_DOES_VEHICLE_HAVE_DOOR, car, i);
        if (!has) return -1.0f;
        if (!*has) continue;
        const auto broken = inv.try_call<bool>(V::_IS_VEHICLE_DOOR_BROKEN, car, i);
        if (!broken) return -1.0f;
        if (*broken) return 1.0f;
        const auto angle = inv.try_call<float>(V::GET_VEHICLE_DOOR_ANGLE_RATIO, car, i);
        if (!angle || !std::isfinite(*angle) || *angle < 0.0f) return -1.0f;
        widest = (std::max)(widest, (std::min)(1.0f, *angle));
    }
    return widest;
}

} // namespace fm
