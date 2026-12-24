// world_mix.cpp  --  see world_mix.hpp.
//
// Found in game_scarlett_master.exe (1.0.2.1):
//   +0x195F6C0 station* pick_for_genre(radio* obj, genre* wanted)          a driver's taste
//   +0x7AF4E0  station* pick_from_list(radio* obj, list* weighted, bool)   a place's genre list
//   +0x9C9040  station* station_by_hash(radio* obj, uint32 hash)          hash 0xEBE23568 = any station
//   A driver with no taste ("unspecified") and the 0xEBE23568 hash both draw a random wheel station,
//   whatever its genre: that is how Custom got picked "by chance" before it had a genre.
// All three start with whole instructions in their first 5 bytes and no rip-relative code (pushes; the
// third push rsi / sub rsp,20h), so those bytes move to a trampoline unchanged; the jump to the detour
// goes through a stub near the game image. The 5-byte jump is written in one 8-byte store (the
// functions are 16-byte aligned), so a game thread running the function meanwhile never sees half of it.
// One place asks every frame (game+0x7ABC36, the sound emitter setup); see roll().
//   +0x2432680 station* tune(emitter*, station*, list*, genre*)           every car's pick goes through here
//   It is hooked the same way, only to know whose radio the pickers above are asked for (WorldPick).
//   +0x7ABB80  out* place_setup(out*, settings*)                          a place's radio from the game's data
//   settings +0x26 = one fixed station, else +0x2E = a station list, else +0x2A = a genre (ids; the last two go through
//   the pickers above). The station it settles on is out[0]. Hooked for place_music.
//   +0x892B10  station* speaker_pick(speaker*, id)                        a fixed speaker in the world (a club, a shop)
//   +0x896770  station* room_pick(place*, id)                             one station for all speakers of an interior
//   id = a station, a list, or a rule (it looks at the time of day and the like) that gives one of those. A rule mostly
//   names one station, so N1NEN1NE's DJ never asked the pickers above. Hooked for place_music too.

#include "world_mix.hpp"
#include "meta_hook.hpp"
#include "station_controls.hpp"
#include "wheel_inject.hpp"
#include "wheel_probe.hpp"

#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

namespace fm {
namespace {

constexpr uintptr_t kPickGenreRva = 0x195F6C0;
constexpr uint8_t kPickGenreBytes[8] = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53};   // push r15/r14/rsi/rdi/rbp/rbx
constexpr uintptr_t kPickListRva = 0x7AF4E0;
constexpr uint8_t kPickListBytes[8] = {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41};   // push rbp/r15/r14/r13/r12
constexpr uintptr_t kByHashRva = 0x9C9040;
constexpr uint8_t kByHashBytes[9] = {0x56, 0x48, 0x83, 0xEC, 0x20, 0x81, 0xFA, 0x68, 0x35};   // push rsi; sub rsp,20h; cmp edx,..
constexpr uintptr_t kTuneRva = 0x2432680;
constexpr uint8_t kTuneBytes[9] = {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x28};   // push r14/rsi/rdi/rbx; sub rsp,28h
constexpr uintptr_t kRadioRva = 0xAB5CDF8;               // -> the game's radio object
constexpr uintptr_t kRadioYourCar = 0xF90;               // in it: the vehicle you are in, driving or not
constexpr uintptr_t kEmitterOwner = 0x3E8;               // in a radio's emitter: the car or object it belongs to
constexpr uintptr_t kEntityType = 0x30, kEntityFlags = 0xE8;
constexpr uint8_t kTypeVehicle = 2;
constexpr uint32_t kOwnedMask = 0x380000, kOwnedMission = 0x180000;   // as IS_ENTITY_A_MISSION_ENTITY reads them
constexpr uintptr_t kMissionRunningRva = 0x9E40E38;      // 1 while a mission runs (MISC::SET_MISSION_FLAG)
// Where a pick returns to when a script asked for it: the car command, and the same for an object and for a place.
constexpr uintptr_t kScriptCar = 0x4C0E4E6, kScriptObject = 0x4C0E493, kScriptPlace = 0x4C0E59F;
constexpr uintptr_t kYourCarHidden = 0x1905E26;          // your car was on a hidden station: another one for it
constexpr uintptr_t kPlaceRva = 0x7ABB80;
constexpr uint8_t kPlaceBytes[9] = {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x48};   // push r14/rsi/rdi/rbx; sub rsp,48h
constexpr uintptr_t kSpeakerRva = 0x892B10, kRoomRva = 0x896770;
constexpr uint8_t kSpeakerBytes[15] = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0xC8, 0x02, 0x00, 0x00};
constexpr uint8_t kRoomBytes[14] = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0xC0, 0x02, 0x00, 0x00};
constexpr uintptr_t kPlaceFixed = 0x26, kPlaceGenre = 0x2A, kPlaceList = 0x2E;               // in a place's settings (ids)
// Where "station by hash" returns to when a script gives a radio another station for a while (that code serves places
// and other things; kOverridePlace is the place command, one call further up).
constexpr uintptr_t kOverrideStation = 0x1976FA6, kOverridePlace = 0x4C0597A;
constexpr uint32_t kAnyStationHash = 0xEBE23568u;
constexpr uint32_t kMudClubHash = 0xFD094486u;   // radio_mudclub, Thrillbilly Mud Club Radio
constexpr int kStolen = 5;

bool rd(const void* a, void* out, size_t n)
{
    if ((uintptr_t)a < 0x10000) return false;
    __try { memcpy(out, a, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

using PickGenreFn = uint64_t (*)(uint64_t obj, uint64_t genre);
using PickListFn = uint64_t (*)(uint64_t obj, uint64_t list, uint64_t flag);
using ByHashFn = uint64_t (*)(uint64_t obj, uint32_t hash);
PickGenreFn g_orig_genre = nullptr;
PickListFn g_orig_list = nullptr;
ByHashFn g_orig_hash = nullptr;
using TuneFn = uint64_t (*)(uint64_t emitter, uint64_t station, uint64_t list, uint64_t genre);
TuneFn g_orig_tune = nullptr;
uint8_t* g_base = nullptr;
thread_local WorldPick t_pick;   // whose radio this thread is picking for (inside detour_tune)
using PlaceFn = uint64_t (*)(uint64_t out, uint64_t settings);
PlaceFn g_orig_place = nullptr;
using SpeakerFn = uint64_t (*)(uint64_t who, uint32_t id);
SpeakerFn g_orig_speaker = nullptr, g_orig_room = nullptr;
LogFn g_log = nullptr;
struct InPlace { bool on = false; const char* how = nullptr; };
thread_local InPlace t_place;    // inside detour_place: which picker the place went through (null: none, a fixed station)
std::atomic<bool> g_place_music{false};
constexpr int kKeepMax = 32;
std::atomic<uint32_t> g_keep[kKeepMax];   // stations that stay in places

enum class Mode { genre, none, any };
std::atomic<Mode> g_mode{Mode::genre};
std::atomic<bool> g_hooks_allowed{false};  // wheel mode with game sound: the mod may hook the game's pickers
std::atomic<bool> g_hooks_needed{false};   // some station of ours is in mode none / any (the hooks are installed)
std::atomic<int> g_share{10};
std::atomic<int> g_car_share{-1}, g_place_share{-1};   // -1: g_share
std::atomic<bool> g_custom_off{false};   // Custom is off the wheel: never picked (as world_genre=none, for Custom alone)

int share_for(bool place)
{
    const int s = (place ? g_place_share : g_car_share).load();
    return s < 0 ? g_share.load() : s;
}

// The stations of your own (1..g_nown; 0 = Custom, which follows the general setting). Each
// has a mode (-1 = the general one) and a share (-1 = none of its own). world_share is the total for Custom and every
// station of yours without a share of its own, split evenly among them; a station's own share is its alone.
std::atomic<int> g_nown{0};
std::atomic<int> g_own_mode[kMaxExtraStations + 1];
std::atomic<int> g_own_share[kMaxExtraStations + 1];
std::atomic<bool> g_unheard[kMaxExtraStations + 1];   // not handed out now: an app station you aren't listening to

Mode mode_of(int i)
{
    if (i == 0 && g_custom_off.load(std::memory_order_relaxed)) return Mode::none;
    const int m = i >= 1 ? g_own_mode[i].load(std::memory_order_relaxed) : -1;
    return m < 0 ? g_mode.load(std::memory_order_relaxed) : (Mode)m;
}
bool any_hooks_needed()
{
    for (int i = 0; i <= g_nown.load(); ++i)
        if (mode_of(i) != Mode::genre) return true;
    return false;
}
// Each station's chance in 1/100 % (cars or places); 0 for a station that is not in "any" mode. now: 0 too for one
// that can't be heard from other radios at the moment.
void shares_bp(bool place, int* bp, int n, bool now = false)
{
    const auto any = [now](int i) { return mode_of(i) == Mode::any && !(now && g_unheard[i].load(std::memory_order_relaxed)); };
    int unset = 0;
    for (int i = 0; i <= n; ++i)
        if (any(i) && (i == 0 || g_own_share[i].load(std::memory_order_relaxed) < 0)) ++unset;
    const int pool = share_for(place) * 100;
    long sum = 0;
    for (int i = 0; i <= n; ++i) {
        const int own = i >= 1 ? g_own_share[i].load(std::memory_order_relaxed) : -1;
        bp[i] = !any(i) ? 0 : own >= 0 ? own * 100 : unset ? pool / unset : 0;
        sum += bp[i];
    }
    if (sum > 10000)   // more than every pick: scaled down so they share all of them
        for (int i = 0; i <= n; ++i) bp[i] = int(bp[i] * 10000L / sum);
}

struct Hook {
    uint8_t* target = nullptr;
    uint8_t saved[kStolen] = {};
};
Hook g_hook_genre, g_hook_list, g_hook_hash, g_hook_tune, g_hook_place, g_hook_speaker, g_hook_room;
uint8_t* g_page = nullptr;

std::mutex g_mu;   // roll()'s table

uint64_t mix64(uint64_t x)
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

// Share decision: a fresh roll for each pick, but the same answer while the same asker (calling code,
// its argument and the station the game chose) keeps asking within 2 seconds: some places ask every frame.
// Returns the station picked (0 = Custom, 1.. = yours) or -1 (the game's own pick stays); bp = each one's chance.
int roll(uint64_t key, const int* bp, int n)
{
    struct Seen { uint64_t key; uint64_t tick; int pick; };
    static Seen s_seen[64] = {};
    static uint64_t s_rng = GetTickCount64() ^ 0x5DEECE66Dull;
    const uint64_t now = GetTickCount64();
    std::lock_guard<std::mutex> lk(g_mu);
    Seen* oldest = &s_seen[0];
    for (Seen& s : s_seen) {
        if (s.key == key && s.tick && now - s.tick < 2000) { s.tick = now; return s.pick; }
        if (s.tick < oldest->tick) oldest = &s;
    }
    s_rng = mix64(s_rng);
    const int r = (int)(s_rng % 10000);
    int pick = -1, acc = 0;
    for (int i = 0; i <= n && pick < 0; ++i)
        if (bp[i] > 0 && r < (acc += bp[i])) pick = i;
    *oldest = {key, now, pick};
    return pick;
}

bool ours_left_out(uint64_t st, int n)   // one of the stations the game must not pick by itself (mode none / any)
{
    if (!st) return false;
    for (int i = 0; i <= n; ++i)
        if (mode_of(i) != Mode::genre && (uint64_t)wheel_native_station(i) == st) return true;
    return false;
}

// The mode applied to one pick. again() asks the game once more; who/what identify the asker.
template <class Again>
uint64_t apply(uint64_t st, Again again, uint64_t who, uint64_t what, bool place, const WorldPick& whose)
{
    if (!g_hooks_needed.load(std::memory_order_relaxed)) return st;
    if (!wheel_clone()) return st;
    const int n = g_nown.load(std::memory_order_relaxed);
    for (int i = 0; i < 8 && ours_left_out(st, n); ++i) st = again();
    if (ours_left_out(st, n)) st = 0;   // nothing but ours came up: no station, like an empty pick
    if (!st || whose.stays()) return st;   // your car, a mission's car, a radio a script tunes
    // The Mud Club's background cars and speakers are nobody's in particular; its broadcast stays there too (#132).
    if (wheel_station_hash((uintptr_t)st) == kMudClubHash) return st;
    int bp[kMaxExtraStations + 1];
    shares_bp(place, bp, n, true);
    const int pick = roll(mix64(who * 31 + mix64(what) + mix64(st)), bp, n);
    // Hand the game one of ours only while it is really in the station list (it can drop out until re-added).
    // (An answer kept from a moment ago may name a station that can't be heard any more.)
    if (pick >= 0 && !g_unheard[pick].load(std::memory_order_relaxed)) {
        const uintptr_t ours = wheel_native_station(pick);
        if (ours && wheel_station_on_wheel(ours)) st = ours;
    }
    return st;
}

// A place may play what the mod picks although the game fixed its music: place_music=1 and no mission running.
bool places_open()
{
    uint8_t running = 1;
    return g_place_music.load(std::memory_order_relaxed) && rd(g_base + kMissionRunningRva, &running, 1) && !running;
}
bool kept(uint32_t hash)
{
    for (const auto& k : g_keep) if (hash && k.load(std::memory_order_relaxed) == hash) return true;
    return false;
}

std::atomic<bool> g_any_replaced{false};   // a place got a station of ours

// One line per place and answer, so the log tells how each club and shop gets its music.
void say_place(const char* how, uint64_t id, uint32_t was, uint32_t now, bool picked = false)
{
    if (!g_log) return;
    static uint64_t s_said[256] = {};
    static int s_n = 0;
    const uint64_t key = mix64(id * 31 + mix64(uint64_t(was) << 32 | now)) | 1;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        for (int i = 0; i < s_n; ++i) if (s_said[i] == key) return;
        if (s_n == 256) return;
        s_said[s_n++] = key;
    }
    if (picked) g_log("places: %s %08X: plays station %08X", how, (unsigned)id, now);
    else if (was == now) g_log("places: %s %08X: station %08X stays", how, (unsigned)id, was);
    else g_log("places: %s %08X: station %08X -> %08X", how, (unsigned)id, was, now);
}

// A place's own station (fixed by the game's data or by a script), and what it plays instead.
uint64_t place_pick(uint64_t st, uint64_t who, uint64_t what)
{
    if (!st || !places_open() || kept(wheel_station_hash((uintptr_t)st))) return st;
    WorldPick whose;
    whose.open_place = true;
    const uint64_t now = apply(st, [&] { return st; }, who, what, true, whose);
    if (!now) return st;   // it is one of ours already
    if (now != st) g_any_replaced = true;
    return now;
}

// Did the place command ask for this override (kOverridePlace, one call further up)?
bool override_of_a_place()
{
    void* frames[8] = {};
    const USHORT n = CaptureStackBackTrace(0, 8, frames, nullptr);
    for (USHORT i = 0; i < n; ++i)
        if ((uintptr_t)frames[i] - (uintptr_t)g_base == kOverridePlace) return true;
    return false;
}

uint64_t detour_place(uint64_t out, uint64_t settings)
{
    const InPlace before = t_place;
    t_place = {true, nullptr};
    const uint64_t r = g_orig_place(out, settings);
    const char* how = t_place.how;
    t_place = before;
    uint64_t st = 0;
    uint32_t id = 0;
    if (!rd((const void*)out, &st, 8) || !st) return r;
    const uint32_t was = wheel_station_hash((uintptr_t)st);
    if (!how) {   // no picker asked: the one station the game's data names
        rd((const void*)(settings + kPlaceFixed), &id, 4);
        const uint64_t now = place_pick(st, kPlaceRva, settings);
        if (now != st) memcpy((void*)out, &now, 8);
        say_place("fixed station", id, was, wheel_station_hash((uintptr_t)now));
    } else {
        rd((const void*)(settings + (how[0] == 'l' ? kPlaceList : kPlaceGenre)), &id, 4);
        say_place(how, id, was, was, true);
    }
    return r;
}

// A speaker's or an interior's station. A list or a genre went through the pickers (and the mod's chance) already.
uint64_t speaker(SpeakerFn orig, uintptr_t rva, uint64_t who, uint32_t id, const char* named, const char* picked)
{
    const InPlace before = t_place;
    t_place = {true, nullptr};
    const uint64_t st = orig(who, id);
    const bool asked = t_place.how != nullptr;
    t_place = before;
    if (!st) return st;
    const uint32_t was = wheel_station_hash((uintptr_t)st);
    if (asked) { say_place(picked, id, was, was, true); return st; }
    const uint64_t now = place_pick(st, rva, id);
    say_place(named, id, was, wheel_station_hash((uintptr_t)now));
    return now;
}
uint64_t detour_speaker(uint64_t who, uint32_t id)
{
    return speaker(g_orig_speaker, kSpeakerRva, who, id, "speaker", "speaker with a list");
}
uint64_t detour_room(uint64_t who, uint32_t id)
{
    return speaker(g_orig_room, kRoomRva, who, id, "interior", "interior with a list");
}

uint64_t detour_genre(uint64_t obj, uint64_t genre)
{
    if (t_place.on) t_place.how = "genre";
    const uint64_t st = g_orig_genre(obj, genre);
    return apply(st, [&] { return g_orig_genre(obj, genre); }, (uint64_t)_ReturnAddress(), genre, t_place.on, t_pick);
}

uint64_t detour_list(uint64_t obj, uint64_t list, uint64_t flag)
{
    // A list meta_hook.cpp made for one of our stations (tuning a car or radio to it by name): that station, as the
    // radio wheel would tune it; nothing while it is off the wheel. The game never gets to read the list itself.
    if (void* s = meta_list_settings(list)) {
        const uintptr_t st = wheel_station_by_settings(s);
        return st && wheel_station_on_wheel(st) ? st : 0;
    }
    if (t_place.on) t_place.how = "list";
    WorldPick whose = t_pick;
    const uintptr_t from = (uintptr_t)_ReturnAddress() - (uintptr_t)g_base;
    if (from == kScriptPlace) {   // a script tunes a club or shop
        uint64_t st = g_orig_list(obj, list, flag);
        const int n = g_nown.load(std::memory_order_relaxed);
        for (int i = 0; i < 8 && ours_left_out(st, n); ++i) st = g_orig_list(obj, list, flag);
        if (ours_left_out(st, n)) st = 0;
        const uint64_t now = place_pick(st, kScriptPlace, list);
        if (st) say_place("tuned by a script, list", (uint32_t)mix64(list), wheel_station_hash((uintptr_t)st), wheel_station_hash((uintptr_t)now));
        return now;
    }
    if (from == kScriptObject) whose.script = true;   // a script tunes a thing or a person: stays
    if (from == kYourCarHidden) whose.car = whose.yours = true;
    const uint64_t st = g_orig_list(obj, list, flag);
    return apply(st, [&] { return g_orig_list(obj, list, flag); }, (uint64_t)_ReturnAddress(), list, !whose.car, whose);
}

uint64_t detour_hash(uint64_t obj, uint32_t hash)
{
    const uint64_t st = g_orig_hash(obj, hash);
    const uintptr_t from = (uintptr_t)_ReturnAddress() - (uintptr_t)g_base;
    if (from == kOverrideStation && st && hash != kAnyStationHash && override_of_a_place()) {
        const uint64_t now = place_pick(st, kOverridePlace, hash);
        say_place("another station by a script", hash, hash, wheel_station_hash((uintptr_t)now));
        return now;
    }
    if (hash != kAnyStationHash) return st;   // a named station (Custom included) stays what was asked
    return apply(st, [&] { return g_orig_hash(obj, hash); }, (uint64_t)_ReturnAddress(), hash, false, t_pick);
}

uint64_t detour_tune(uint64_t emitter, uint64_t station, uint64_t list, uint64_t genre)
{
    WorldPick p;
    p.script = (uintptr_t)_ReturnAddress() - (uintptr_t)g_base == kScriptCar;
    uint64_t owner = 0, radio = 0, yours = 0;
    uint8_t type = 0, running = 0;
    uint32_t flags = 0;
    if (rd((const void*)(emitter + kEmitterOwner), &owner, 8) && owner && rd((const void*)(owner + kEntityType), &type, 1) &&
        type == kTypeVehicle) {
        p.car = true;
        p.yours = rd(g_base + kRadioRva, &radio, 8) && rd((const void*)(radio + kRadioYourCar), &yours, 8) && yours == owner;
        // (With no mission running, scripts still own about half the cars around: those are ordinary traffic here.)
        p.mission = rd((const void*)(owner + kEntityFlags), &flags, 4) && (flags & kOwnedMask) == kOwnedMission &&
                    rd(g_base + kMissionRunningRva, &running, 1) && running;
    }
    const WorldPick before = t_pick;
    t_pick = p;
    const uint64_t st = g_orig_tune(emitter, station, list, genre);
    t_pick = before;
    return st;
}

uint8_t* alloc_near(uint8_t* where)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uintptr_t gran = si.dwAllocationGranularity;
    for (uintptr_t step = 1; step < 0x7000; ++step) {
        const uintptr_t at = ((uintptr_t)where & ~(gran - 1)) - step * gran;
        if (void* p = VirtualAlloc((void*)at, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE))
            return (uint8_t*)p;
    }
    return nullptr;
}

void put_abs_jmp(uint8_t* at, uint64_t to)
{
    at[0] = 0xFF; at[1] = 0x25;
    memset(at + 2, 0, 4);
    memcpy(at + 6, &to, 8);
}

// Replace the first 5 bytes at an 8-byte aligned address in one store (bytes 5-7 stay as they are).
void write5(uint8_t* at, const uint8_t* bytes)
{
    volatile LONG64* p = reinterpret_cast<volatile LONG64*>(at);
    LONG64 cur = *p, next;
    do {
        next = cur;
        memcpy(&next, bytes, kStolen);
    } while (InterlockedCompareExchange64(p, next, cur) != cur && ((cur = *p), true));
    FlushInstructionCache(GetCurrentProcess(), at, 8);
}

// Trampoline at page+off (stolen bytes, jump back), stub at page+off+32 (jump to the detour), then
// the 5-byte jump at the target. Returns the trampoline, or null.
uint8_t* hook(Hook& h, uint8_t* target, size_t off, void* detour)
{
    uint8_t* tramp = g_page + off;
    memcpy(tramp, target, kStolen);
    put_abs_jmp(tramp + kStolen, (uint64_t)(uintptr_t)(target + kStolen));
    uint8_t* stub = tramp + 32;
    put_abs_jmp(stub, (uint64_t)(uintptr_t)detour);
    const int64_t rel = (int64_t)(stub - (target + 5));
    if (rel > INT32_MAX || rel < INT32_MIN) return nullptr;
    if ((uintptr_t)target & 7) return nullptr;   // the one-store write below needs 8-byte alignment
    uint8_t patch[kStolen] = {0xE9};
    const int32_t r32 = (int32_t)rel;
    memcpy(patch + 1, &r32, 4);
    DWORD old = 0;
    if (!VirtualProtect(target, 8, PAGE_EXECUTE_READWRITE, &old)) return nullptr;
    memcpy(h.saved, target, kStolen);
    write5(target, patch);
    DWORD tmp;
    VirtualProtect(target, 8, old, &tmp);
    h.target = target;
    return tramp;
}

void unhook(Hook& h)
{
    if (!h.target) return;
    DWORD old = 0;
    if (VirtualProtect(h.target, 8, PAGE_EXECUTE_READWRITE, &old)) {
        write5(h.target, h.saved);
        DWORD tmp;
        VirtualProtect(h.target, 8, old, &tmp);
    }
    h.target = nullptr;   // the trampoline page stays: a call may still be running through it
}

bool install(LogFn L)
{
    if (g_hook_genre.target) return true;
    static bool s_failed = false;
    if (s_failed) return false;
    s_failed = true;
    uint8_t* base = find_game_base();
    if (!base) { s_failed = false; return false; }
    uint8_t a[8] = {}, b[8] = {}, h[sizeof kByHashBytes] = {}, u[sizeof kTuneBytes] = {};
    if (!rd(base + kPickGenreRva, a, 8) || memcmp(a, kPickGenreBytes, 8) != 0 ||
        !rd(base + kPickListRva, b, 8) || memcmp(b, kPickListBytes, 8) != 0 ||
        !rd(base + kByHashRva, h, sizeof h) || memcmp(h, kByHashBytes, sizeof h) != 0 ||
        !rd(base + kTuneRva, u, sizeof u) || memcmp(u, kTuneBytes, sizeof u) != 0) {
        L("world mix: the game's station pickers are not where expected; world_genre none/any off");
        return false;
    }
    if (!g_page) g_page = alloc_near(base);
    if (!g_page) { L("world mix: no memory near the game; world_genre none/any off"); return false; }
    g_base = base;
    g_log = L;
    uint8_t* t1 = hook(g_hook_genre, base + kPickGenreRva, 0, (void*)&detour_genre);
    if (t1) g_orig_genre = reinterpret_cast<PickGenreFn>(t1);
    uint8_t* t2 = t1 ? hook(g_hook_list, base + kPickListRva, 64, (void*)&detour_list) : nullptr;
    if (t2) g_orig_list = reinterpret_cast<PickListFn>(t2);
    uint8_t* t3 = t2 ? hook(g_hook_hash, base + kByHashRva, 128, (void*)&detour_hash) : nullptr;
    if (t3) g_orig_hash = reinterpret_cast<ByHashFn>(t3);
    g_orig_tune = reinterpret_cast<TuneFn>(g_page + 192);   // (set first: cars call it all the time)
    uint8_t* t4 = t3 ? hook(g_hook_tune, base + kTuneRva, 192, (void*)&detour_tune) : nullptr;
    if (!t1 || !t2 || !t3 || !t4) {
        unhook(g_hook_hash);
        unhook(g_hook_list);
        unhook(g_hook_genre);
        L("world mix: could not hook the game's station pickers; world_genre none/any off");
        return false;
    }
    // Places with one fixed station. Without this hook everything else works as before.
    uint8_t p[sizeof kPlaceBytes] = {};
    if (rd(base + kPlaceRva, p, sizeof p) && memcmp(p, kPlaceBytes, sizeof p) == 0) {
        g_orig_place = reinterpret_cast<PlaceFn>(g_page + 256);   // (set first: the game's sound thread may call it at once)
        if (!hook(g_hook_place, base + kPlaceRva, 256, (void*)&detour_place)) L("places: could not hook a place's setup; fixed stations stay");
    } else {
        L("places: a place's setup is not where expected; fixed stations stay");
    }
    uint8_t s[sizeof kSpeakerBytes] = {}, r[sizeof kRoomBytes] = {};
    if (rd(base + kSpeakerRva, s, sizeof s) && memcmp(s, kSpeakerBytes, sizeof s) == 0 &&
        rd(base + kRoomRva, r, sizeof r) && memcmp(r, kRoomBytes, sizeof r) == 0) {
        g_orig_speaker = reinterpret_cast<SpeakerFn>(g_page + 320);
        g_orig_room = reinterpret_cast<SpeakerFn>(g_page + 384);
        const bool one = hook(g_hook_speaker, base + kSpeakerRva, 320, (void*)&detour_speaker) != nullptr;
        const bool two = hook(g_hook_room, base + kRoomRva, 384, (void*)&detour_room) != nullptr;
        L("places: speakers %s, interiors %s", one ? "ready" : "NOT hooked", two ? "ready" : "NOT hooked");
    } else {
        L("places: the speakers' station pick is not where expected; their stations stay");
    }
    return true;
}

} // namespace

uint32_t world_genre_hash(const char* name)
{
    const std::string s = std::string("radio_genre_") + (name ? name : "");
    uint32_t h = 0;
    for (char ch : s) {
        h += (uint8_t)((ch >= 'A' && ch <= 'Z') ? ch - 'A' + 'a' : ch);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

bool replace_game_leaf(uint8_t* target, const uint8_t* code, size_t bytes)
{
    if ((uintptr_t)target & 7) return false;
    uint8_t* page = alloc_near(target);   // (stays for good: the game may be running through it at any time)
    if (!page) return false;
    memcpy(page, code, bytes);
    FlushInstructionCache(GetCurrentProcess(), page, bytes);
    const int64_t rel = (int64_t)(page - (target + 5));
    if (rel > INT32_MAX || rel < INT32_MIN) return false;
    uint8_t patch[kStolen] = {0xE9};
    const int32_t r32 = (int32_t)rel;
    memcpy(patch + 1, &r32, 4);
    DWORD old = 0, tmp;
    if (!VirtualProtect(target, 8, PAGE_EXECUTE_READWRITE, &old)) return false;
    write5(target, patch);
    VirtualProtect(target, 8, old, &tmp);
    return true;
}

void world_mix_set_policy(LogFn L, const char* world_genre, int share, bool hooks)
{
    std::string name;
    for (const char* p = world_genre ? world_genre : ""; *p; ++p)
        name += (*p >= 'A' && *p <= 'Z') ? char(*p - 'A' + 'a') : *p;
    const Mode mode = (name.empty() || name == "none" || name == "off" || name == "0") ? Mode::none
                    : name == "any" ? Mode::any : Mode::genre;
    g_share = share < 0 ? 0 : share > 100 ? 100 : share;
    g_hooks_allowed = hooks;
    if (!hooks) { g_mode = Mode::genre; g_hooks_needed = false; return; }
    const Mode was = g_mode;
    g_mode = mode;
    if (any_hooks_needed() && !install(L)) { g_mode = Mode::genre; g_hooks_needed = false; return; }
    g_hooks_needed = any_hooks_needed();
    if (was == mode) return;
    if (mode == Mode::none)
        L("world mix: never: a car or place whose pick lands on Custom picks again (world_genre=none)");
    else if (mode == Mode::any)
        L("world mix: any genre: about %d%% of the stations picked for cars and %d%% for places become Custom "
          "(world_genre=any)", share_for(false), share_for(true));
}

bool world_mix_places_changed() { return g_any_replaced.load(std::memory_order_relaxed); }

void world_mix_set_place_music(LogFn L, bool on, const std::string& keep)
{
    int n = 0;
    std::string names;
    for (const char* p = keep.c_str(); *p && n < kKeepMax;) {
        char* end = nullptr;
        const unsigned long v = std::strtoul(p, &end, 16);
        if (end == p) { ++p; continue; }
        if (v) { g_keep[n++] = (uint32_t)v; char b[16]; snprintf(b, sizeof b, " %08lX", v); names += b; }
        p = end;
    }
    for (int i = n; i < kKeepMax; ++i) g_keep[i] = 0;
    static int s_was = -1;
    g_place_music = on;
    if (s_was == int(on)) return;
    s_was = int(on);
    L("places: clubs, bars and shops with fixed music %s%s%s", on ? "can play your stations too (place_music=1), not during a mission"
      : "keep it (place_music=0)", n ? "; these stations stay:" : "", names.c_str());
}

void world_mix_set_own(LogFn L, const std::vector<WorldOwn>& own)
{
    const int n = (int)(own.size() < (size_t)kMaxExtraStations ? own.size() : (size_t)kMaxExtraStations);
    for (int i = 1; i <= kMaxExtraStations; ++i) {
        const bool have = i <= n;
        std::string name;
        if (have) for (char ch : own[i - 1].genre) name += (ch >= 'A' && ch <= 'Z') ? char(ch - 'A' + 'a') : ch;
        const int mode = !have || name.empty() ? -1 : (name == "none" || name == "off" || name == "0") ? (int)Mode::none
                       : name == "any" ? (int)Mode::any : (int)Mode::genre;
        g_own_mode[i] = mode;
        g_own_share[i] = have && own[i - 1].share >= 0 ? (own[i - 1].share > 100 ? 100 : own[i - 1].share) : -1;
    }
    g_nown = n;
    if (!g_hooks_allowed.load()) { g_hooks_needed = false; return; }
    if (any_hooks_needed() && !install(L)) { g_hooks_needed = false; return; }
    g_hooks_needed = any_hooks_needed();
    int bc[kMaxExtraStations + 1], bpl[kMaxExtraStations + 1];
    shares_bp(false, bc, n);
    shares_bp(true, bpl, n);
    for (int i = 0; i <= n; ++i) {
        const Mode m = mode_of(i);
        if (m == Mode::any)
            L("world mix: %s: about %d.%02d%% of the picks for cars and %d.%02d%% for places", i ? own[i - 1].name.c_str() : "Custom",
              bc[i] / 100, bc[i] % 100, bpl[i] / 100, bpl[i] % 100);
        else if (i && m == Mode::none)
            L("world mix: %s: never picked by cars or places", own[i - 1].name.c_str());
    }
}

bool world_mix_install_station_lists(LogFn L)
{
    // The pickers are hooked as for world_genre none/any; with no station of ours left out they pass every pick on.
    if (!install(L)) return false;
    L("world mix: the game's station list picker answers the mod's own station lists (tuning by name)");
    return true;
}

void world_mix_set_custom_off(LogFn L, bool off)
{
    if (g_custom_off.load() == off) return;
    g_custom_off = off;
    L("world mix: %s", off ? "Custom is off the radio wheel: cars and places don't pick it"
                           : "Custom is back on the radio wheel: cars and places pick it as before");
    if (!g_hooks_allowed.load()) return;
    if (any_hooks_needed() && !install(L)) { g_hooks_needed = false; return; }
    g_hooks_needed = any_hooks_needed();
}

void world_mix_set_unheard(int station, bool unheard)
{
    if (station >= 0 && station <= kMaxExtraStations) g_unheard[station].store(unheard, std::memory_order_relaxed);
}

void world_mix_set_shares(int cars, int places)
{
    g_car_share = cars < 0 ? -1 : cars > 100 ? 100 : cars;
    g_place_share = places < 0 ? -1 : places > 100 ? 100 : places;
}

void world_mix_uninstall()
{
    unhook(g_hook_room);
    unhook(g_hook_speaker);
    unhook(g_hook_place);
    unhook(g_hook_tune);
    unhook(g_hook_hash);
    unhook(g_hook_list);
    unhook(g_hook_genre);
}

} // namespace fm
