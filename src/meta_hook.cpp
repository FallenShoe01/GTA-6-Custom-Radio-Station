// meta_hook.cpp  --  let the game find the Custom station by its name hash.
//
// AUDIO::_CHANGE_ENTITY_RADIO_STATION (impl 0x4C0E3F0) and, most likely, save-game restore resolve a
// station hash through the audio metadata store:
//     settings = 0x4E7E0F0(store, hash, 0x36 /* RadioStationSettings */)
// and then find the audRadioStation whose asset is that settings object. Custom's settings object
// is the plugin's own copy (not in the metadata files), so that lookup returned null and the game
// could never tune to Custom by name. This hooks 0x4E7E0F0 and answers ONLY for
// (kCustomHash, type 0x36); every other lookup goes to the game unchanged.
//
// What it answers (checked in game_scarlett_master.exe 1.0.2.1): a type 0x36 object is not a station's settings but
// a weighted list of stations. The tune native hands it to the game's list picker (game+7AF4E0), which reads it as
// +6 u16 count A, A 8-byte entries, then u16 count B and B entries {u32 station name, f32 weight} (game+7AFA80), and
// returns the station picked. Answering with the station's own settings (as this did until now) made the picker read
// the station's name hash as count B (0xF1EA for Custom) and walk 8 bytes at a time past the end of the mod's memory:
// the double-tap D-pad Right crash. Each of the mod's stations now gets a list of its own here, empty (so the game's
// picker returns no station and the tune just fails), and world_mix.cpp's hook on that picker answers such a list with
// the station itself (meta_list_settings), the same station the radio wheel tunes to.

#include "meta_hook.hpp"
#include "wheel_inject.hpp"
#include "wheel_probe.hpp"

#include <windows.h>

#include <atomic>
#include <cstring>

namespace fm {
namespace {

constexpr uintptr_t kMetaLookupRva = 0x4E7E0F0;
// push rsi; push rdi; push rbx; sub rsp,20h; xor r9d,r9d; mov edi,r8d; mov rbx,rcx  (16 bytes, no RIP-relative)
constexpr uint8_t kPrologue[16] = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x45,
                                   0x31, 0xC9, 0x44, 0x89, 0xC7, 0x48, 0x89, 0xCB};
constexpr uint32_t kTypeRadioStationSettings = 0x36;

using MetaLookupFn = void*(__fastcall*)(void* store, uint32_t hash, uint32_t type);
MetaLookupFn g_orig = nullptr;
std::atomic<void*> g_custom_settings{nullptr};
// The stations of your own: {hash, settings}.
constexpr int kOwn = 64;   // the stations on the wheel, and the ones a save may still name (hidden or removed)
std::atomic<uint32_t> g_own_hash[kOwn] = {};
std::atomic<void*> g_own_settings[kOwn] = {};
bool g_installed = false;
// One empty station list (see the top) per answer: slot 0 Custom, 1..kOwn the stations of your own; and the settings
// of the station each one stands for.
constexpr size_t kListBytes = 0x40;
uint8_t* g_lists = nullptr;
std::atomic<void*> g_list_settings[kOwn + 1] = {};
void* list_for(int slot, void* settings)
{
    if (!g_lists || slot < 0 || slot > kOwn || !settings) return nullptr;
    g_list_settings[slot] = settings;
    return g_lists + kListBytes * slot;
}

void* __fastcall detour(void* store, uint32_t hash, uint32_t type)
{
    if (hash == kCustomHash && type == kTypeRadioStationSettings) {
        if (void* s = g_custom_settings.load())
            if (void* l = list_for(0, s)) return l;
    }
    if (type == kTypeRadioStationSettings)
        for (int i = 0; i < kOwn; ++i)
            if (hash && g_own_hash[i].load() == hash)
                if (void* s = g_own_settings[i].load())
                    if (void* l = list_for(i + 1, s)) return l;
    return g_orig(store, hash, type);
}

bool rd(uintptr_t a, void* out, size_t n)
{
    __try { memcpy(out, reinterpret_cast<const void*>(a), n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

} // namespace

bool meta_hook_install(LogFn L)
{
    if (g_installed) return true;
    if (!g_lists) g_lists = static_cast<uint8_t*>(VirtualAlloc(nullptr, kListBytes * (kOwn + 1), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!g_lists) return false;   // (zeroed by Windows: every list empty)
    uint8_t* base = find_game_base();
    if (!base) return false;
    uint8_t* target = base + kMetaLookupRva;
    uint8_t cur[16] = {};
    if (!rd((uintptr_t)target, cur, 16) || memcmp(cur, kPrologue, 16) != 0) {
        L("meta: audio metadata lookup not where expected; Custom can't be restored by name");
        return false;
    }
    uint8_t* tramp = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!tramp) return false;
    const uint8_t jmp_abs[6] = {0xFF, 0x25, 0, 0, 0, 0};
    memcpy(tramp, kPrologue, 16);
    memcpy(tramp + 16, jmp_abs, 6);
    const uint64_t back = (uint64_t)(uintptr_t)(target + 16);
    memcpy(tramp + 22, &back, 8);
    g_orig = reinterpret_cast<MetaLookupFn>(tramp);

    uint8_t patch[16];
    memcpy(patch, jmp_abs, 6);
    const uint64_t to = (uint64_t)(uintptr_t)&detour;
    memcpy(patch + 6, &to, 8);
    patch[14] = 0x90;   // nop nop (keeps the 16-byte boundary clean)
    patch[15] = 0x90;
    DWORD old = 0;
    if (!VirtualProtect(target, 16, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(target, patch, 16);
    FlushInstructionCache(GetCurrentProcess(), target, 16);
    DWORD tmp;
    VirtualProtect(target, 16, old, &tmp);
    g_installed = true;
    L("meta: hooked audio metadata lookup at game+%X (answers only for Custom)", (unsigned)kMetaLookupRva);
    return true;
}

void meta_hook_set_custom_settings(void* settings) { g_custom_settings = settings; }
void* meta_list_settings(uint64_t list)
{
    const uint64_t at = (uint64_t)(uintptr_t)g_lists;
    if (!at || list < at || list >= at + kListBytes * (kOwn + 1) || (list - at) % kListBytes) return nullptr;
    return g_list_settings[(list - at) / kListBytes].load();
}
void meta_hook_set_station_settings(uint32_t hash, void* settings)
{
    for (int i = 0; i < kOwn; ++i)
        if (g_own_hash[i].load() == hash || !g_own_hash[i].load()) {
            g_own_settings[i] = settings;
            g_own_hash[i] = hash;
            return;
        }
    // (more than kOwn: the rest resolve as the game does without the mod)
}

} // namespace fm
