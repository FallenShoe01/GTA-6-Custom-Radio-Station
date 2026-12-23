// real_station.cpp  --  Custom as a native station of the game (see real_station.hpp).
//
// Found in game_scarlett_master.exe (1.0.2.1). Custom's station (the wheel's clone, wheel_inject.cpp)
// gets records of its own, answered by the plugin through the game's record lookups, and nothing of another station:
//
//   track table (station +0x3B8) -> show (category 2BE42A81) -> track list -> track -> sound -> wave part (song FF7E)
//
// The game picks, starts and times Custom's track like any station's. Its song (number FF7E) has a header and blocks
// that the plugin answers from memory (no file is read), and the song's voice gets the plugin's decoder: each tick it
// fills the voice's PCM ring with your music from game_audio's music ring. So Custom is mixed, placed and faded by the
// game like its own stations, with no hidden song of another station underneath and no packets swapped.
//
// Lookups (all hooked): 4E66290 id -> name, 4DD3330 id -> ref, 4DD3390 ref -> record, 4E7E150 id -> record. A ref is
// chunk << 24 | offset; the plugin's refs use chunk 0xFE. Ids keep the store in bits 20-23.
// The pick (245DDB0 ...) checks the track's category against the station's second table (+0x3D0, a shuffle bag per
// category) with D6AEB0; the clone shares the template's, so Custom gets a copy of its own there (game memory).
// The station clear (2430EE0) frees the table entries with the game's allocator (4D9C130): list nodes 0x18, list
// values 0x28 and their entry arrays, bag nodes 0x18 and bag values 0x68. So everything the game may free is made with
// the game's allocator (4F97130), on a game thread, in exactly those sizes. The records are metadata: never freed.
//
// Custom and the stations of your own (wheel_native_station(1..kMaxExtraStations)). Each has its own
// ids, refs, records, song number, track table and shuffle bag, and plays its own music buffer (game_audio).
//
// Safety: every hooked or called function is checked byte for byte first (another game version: off, Custom works as
// in 1.9.1). If the game keeps restarting Custom's track (8 starts within 3 s), Custom goes back one step: first to
// The Vault's track table (with its own sound), then to The Vault's sound as well.

#include "real_station.hpp"
#include "game_audio.hpp"
#include "world_mix.hpp"
#include "beat_gate.hpp"
#include "wheel_inject.hpp"
#include "wheel_probe.hpp"

#include <windows.h>
#include <intrin.h>
#include <MinHook.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <thread>

namespace fm {
namespace {

// ---- game 1.0.2.1 -----------------------------------------------------------------------
constexpr uintptr_t kPlayerVtRva = 0x61DA120;     // radio track player class
constexpr uintptr_t kVoiceStartRva = 0x7FC70;     // voice start: makes the voice's decoder ([voice+0x60]) (hooked)
constexpr uintptr_t kXApuDecVtRva = 0x65F4730;    // the hardware (format 11) decoder's class
constexpr uintptr_t kDecPumpRva = 0x4E641F0;      // its vtable [5]: per-tick pump
constexpr uintptr_t kRingWriteRva = 0x4E64F00;    // (ring, data, bytes, section, commit) -> bytes written
constexpr uintptr_t kSlotTableRva = 0xA9246E8;    // wave slots: table + slot * 0x868 (+0xC0 header block, +0xD0 header)
constexpr uintptr_t kCacheGetRva = 0x11CA840;     // block cache get (cache, key = block << 32 | song, ...) (hooked)
constexpr uintptr_t kTrackStartRva = 0x245BA80;   // track start (player, sound id, ...) (hooked)
constexpr uintptr_t kIdNameRva = 0x4E66290;       // (hooked)
constexpr uintptr_t kIdRefRva = 0x4DD3330;        // (hooked)
constexpr uintptr_t kRefRecRva = 0x4DD3390;       // (hooked)
constexpr uintptr_t kIdRecRva = 0x4E7E150;        // (hooked)
constexpr uintptr_t kBagCheckRva = 0xD6AEB0;      // the pick's category check (station, track) (hooked)
constexpr uintptr_t kBeatRva = 0x4AEFE0;          // the beat of a track player (player, float* seconds to the next beat,
                                                  // float* bpm, int* beat of the bar) -> bool: known (hooked for club_lights)
constexpr uint8_t kBeatBytes[12] = {0x41,0x56,0x56,0x57,0x53,0x48,0x83,0xEC,0x28,0x48,0x89,0xCB};
constexpr uintptr_t kStoreRva = 0x4DDB100;        // record store i
constexpr uintptr_t kAllocRva = 0x4F97130;        // the game's allocator (size) -> 16-byte aligned memory

struct Check { uintptr_t rva; uint8_t b[12]; const char* name; };
const Check kChecks[] = {
    {kVoiceStartRva, {0x56,0x57,0x55,0x53,0x48,0x83,0xEC,0x68,0x8B,0x81,0x14,0x01}, "voice start"},
    {kDecPumpRva, {0x41,0x57,0x41,0x56,0x56,0x57,0x55,0x53,0x48,0x83,0xEC,0x28}, "decoder pump"},
    {kRingWriteRva, {0x56,0x57,0x55,0x53,0x48,0x83,0xEC,0x58,0x45,0x85,0xC0,0x0F}, "ring buffer write"},
    {kCacheGetRva, {0x41,0x57,0x41,0x56,0x56,0x57,0x53,0x48,0x83,0xEC,0x30,0x48}, "block cache get"},
    {kTrackStartRva, {0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x55,0x53}, "track start"},
    {kIdNameRva, {0x56,0x57,0x48,0x83,0xEC,0x28,0x83,0xF9,0xFD,0x77,0x2C,0xB8}, "id to name"},
    {kIdRefRva, {0x56,0x48,0x83,0xEC,0x30,0x48,0x89,0xD6,0x48,0x8D,0x54,0x24}, "id to ref"},
    {kRefRecRva, {0x8D,0x42,0x02,0x83,0xF8,0x03,0x73,0x03,0x31,0xC0,0xC3,0x0F}, "record lookup"},
    {kIdRecRva, {0x56,0x48,0x83,0xEC,0x40,0x44,0x88,0x4C,0x24,0x28,0x44,0x89}, "record find by id"},
    {kBagCheckRva, {0x41,0x56,0x56,0x57,0x53,0x48,0x83,0xEC,0x38,0x48,0x85,0xD2}, "pick category check"},
    {kStoreRva, {0x48,0x63,0xC1,0x48,0x8D,0x15,0x96,0x32,0x87,0x02,0x48,0x8B}, "record store"},
    {kAllocRva, {0xBA,0x10,0x00,0x00,0x00,0xE9,0x36,0x50,0xE0,0xFF,0xCC,0xCC}, "allocator"},
};

// ---- Custom's ids and records -----------------------------------------------------------
constexpr uint32_t kCategory = 0x2BE42A81u;       // the show category Custom's table and bag use
constexpr uint32_t kOtherCategory = 0xF2E0DEB8u;  // the game's tables carry it too (empty)
constexpr uint32_t kVaultSong = 0xF8D;            // The Vault's show (the last fallback plays it, with your music)
constexpr uint32_t kVaultSoundId = 0x00217A96u;   // The Vault's show sound
// Each station's ids (store 2, chunk 0, past the game's), names and song number (no game song uses them). Its refs are
// chunk 0xFE, offset station << 12 | part: the parts are where its records lie in g_rec (station << 12 + part).
// Station i: song FF7E + i, ids and names 4 * i on from Custom's.
constexpr int kStations = 1 + kMaxExtraStations;
static_assert(kStations <= kFeeds, "a music buffer per station");
struct Ids { uint32_t song, sound, wave, list, track, sound_name, wave_name, list_name, track_name; };
constexpr Ids make_ids(int i)
{
    const uint32_t a = 4u * uint32_t(i);
    return {0xFF7Eu + uint32_t(i), 0x002FFE96u + a, 0x002FFE97u + a, 0x002FFE94u + a, 0x002FFE95u + a,
            0x5C0570DEu + a, 0x5C0570DFu + a, 0x5C0570E1u + a, 0x5C0570E0u + a};
}
struct IdTable {
    Ids v[kStations];
    constexpr IdTable() : v() { for (int i = 0; i < kStations; ++i) v[i] = make_ids(i); }
};
constexpr IdTable kIdTable{};
constexpr const Ids* kIds = kIdTable.v;
constexpr uint32_t kRefChunk = 0xFE000000u;
constexpr uint32_t kPartSound = 0x100, kPartWave = 0x119, kPartList = 0x200, kPartTrack = 0x240, kPartShow = 0x300;
constexpr uint32_t ref_of(int i, uint32_t part) { return kRefChunk | uint32_t(i) << 12 | part; }
const char* const kStationName[] = {"Custom", "station 1", "station 2", "station 3", "station 4", "station 5", "station 6", "station 7", "station 8", "station 9", "station 10", "station 11", "station 12", "station 13", "station 14", "station 15", "station 16", "station 17", "station 18", "station 19", "station 20", "station 21", "station 22", "station 23", "station 24", "station 25", "station 26", "station 27", "station 28", "station 29", "station 30", "station 31", "station 32", "station 33", "station 34", "station 35", "station 36", "station 37", "station 38", "station 39", "station 40", "station 41", "station 42", "station 43", "station 44", "station 45", "station 46", "station 47", "station 48", "station 49", "station 50", "station 51", "station 52", "station 53", "station 54", "station 55", "station 56", "station 57", "station 58", "station 59", "station 60", "station 61", "station 62", "station 63", "station 64", "station 65", "station 66", "station 67", "station 68", "station 69", "station 70", "station 71", "station 72", "station 73", "station 74", "station 75", "station 76", "station 77", "station 78", "station 79", "station 80", "station 81", "station 82", "station 83", "station 84", "station 85", "station 86", "station 87", "station 88", "station 89"};
static_assert(0x002FFE96u + 4u * kStations < 0x00300000u, "the stations' ids stay below the next id block");
static_assert(0xFF7Eu + kStations <= 0xFFFFu, "song numbers stay 16-bit");
static_assert(sizeof(kStationName) / sizeof(kStationName[0]) == kStations, "a name per station");
constexpr uint32_t kShowCategoryId = 0x002000B2u; // category 2BE42A81's id (generic, not The Vault's)
constexpr uint32_t kBuckets = 11;
constexpr size_t kListNode = 0x18, kListValue = 0x28, kBagNode = 0x18, kBagValue = 0x68;

LogFn g_log = nullptr;
uint8_t* g_base = nullptr;
std::atomic<bool> g_enabled{false};

template <class F> F fn(uintptr_t rva) { return reinterpret_cast<F>(g_base + rva); }
bool rd(const void* a, void* out, size_t n)
{
    __try { memcpy(out, a, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
uint64_t rq(const void* a) { uint64_t v = 0; rd(a, &v, 8); return v; }
uint64_t rq(uint64_t a) { return rq(reinterpret_cast<const void*>(uintptr_t(a))); }
void p32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
void p64(uint8_t* p, uint64_t v) { memcpy(p, &v, 8); }
uint64_t u(const void* p) { return uint64_t(uintptr_t(p)); }
uint8_t* game_alloc(size_t n) { return fn<uint8_t*(__fastcall*)(size_t)>(kAllocRva)(n); }

// The native station a track player plays (0 = Custom, 1 = the second), or -1 for a game station's.
int station_of_player(uint8_t* pl)
{
    if (!pl || rq(pl) != u(g_base + kPlayerVtRva)) return -1;
    const uint64_t slot = rq(pl + 0x78);
    const uint64_t st = slot ? rq(slot) : 0;
    if (!st) return -1;
    for (int i = 0; i < kStations; ++i)
        if (const uintptr_t c = wheel_native_station(i)) if (st == c) return i;
    return -1;
}
int station_of_song(uint32_t song)
{
    for (int i = 0; i < kStations; ++i)
        if (song == kIds[i].song) return i;
    return -1;
}

// Fallback steps (game thread): 0 everything Custom's own, 1 The Vault's track table, 2 The Vault's sound too.
std::atomic<int> g_step{0};

// ---- the records (fixed bytes, built once at start) ------------------------------------
uint8_t* g_rec = nullptr;   // per station (0x1000 each): +0x100 sound (+0x119 its wave part), +0x200 track list,
                            // +0x240 track, +0x300 show
uint8_t* rec(int i) { return g_rec + (size_t(i) << 12); }

void build_records()
{
    g_rec = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000 * kStations, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!g_rec) return;
    for (int i = 0; i < kStations; ++i) {
    const Ids& k = kIds[i];
    // Sound (type 0x08) with its wave part (type 0x0C at +0x19), as the game's streaming radio sounds: child list at
    // +0x13 (type 0x0C, count 1, child id), song number at +0x1B, wave name at +0x1F. 0012B423/24: shared settings.
    static const uint8_t snd[0x2E] = {0x08, 0x0B, 0x00, 0x01, 0x02, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xA8, 0xAA,
                                      0xAA, 0x00, 0x00, 0x43, 0x82, 0x4C, 0x00, 0x0C, 0x01, 0x00, 0x00, 0x00,
                                      0x00, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x24, 0xF2, 0xB3, 0x69, 0x00,
                                      0x00, 0x02, 0x23, 0xB4, 0x12, 0x00, 0x24, 0xB4, 0x12, 0x00};
    uint8_t* sr = rec(i) + kPartSound;
    memcpy(sr, snd, sizeof snd);
    p32(sr + 0x15, k.wave);
    const uint16_t song = uint16_t(k.song);
    memcpy(sr + 0x1B, &song, 2);
    uint8_t* lr = rec(i) + kPartList;   // track list (type 0x02): one track
    p32(lr, 0xAAAAAA02u); p32(lr + 4, 0xAAu); p32(lr + 8, 1); p32(lr + 0xC, k.track);
    uint8_t* tr = rec(i) + kPartTrack;  // track (type 0x0F): name, sound
    p32(tr, 0xAAAAAA0Fu); p32(tr + 4, 0xAAu); p32(tr + 8, k.track_name); p32(tr + 0xC, k.sound); p32(tr + 0x10, 0xFFFFFFFFu);
    uint8_t* sh = rec(i) + kPartShow;   // show (type 0x11): category, list
    p32(sh, 0xAA800011u); p32(sh + 4, 0xAAu); p32(sh + 8, kShowCategoryId); p32(sh + 0x10, 0x00000A00u); p32(sh + 0x44, k.list);
    }
}

// ---- the song: header and blocks from memory --------------------------------------------
// The song container ("ADAT"), shaped as the game's radio songs: one stream, 165 blocks of 512 KB, 48 kHz, a seek
// table and no markers. The block objects (as the block cache's 0xB0-byte ones: key, state 4 = loaded, a user count
// that never runs down) all point at one zeroed block: the plugin is the decoder, so nothing is ever decoded from it.
constexpr uint32_t kBlocks = 0xA5;
uint8_t* g_hdr = nullptr;
uint8_t* g_blk_data = nullptr;
alignas(16) uint8_t g_hdr_blk[kStations][0xB0];   // per station (the key holds its song number)
uint8_t (*g_blk[kStations])[0xB0] = {};

bool build_song()
{
    g_hdr = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x6000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    g_blk_data = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x80000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    for (int i = 0; i < kStations; ++i) {
        g_blk[i] = static_cast<uint8_t(*)[0xB0]>(VirtualAlloc(nullptr, kBlocks * 0xB0, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!g_blk[i]) return false;
    }
    if (!g_hdr || !g_blk_data) return false;
    static const uint32_t table[18] = {0x54414441, 0xFF250001, 0x00000002, 0x00000048, 0x00030000, 0x04408737,
                                       0x00000000, 0xE38FAA84, 0x60000000, 0x29B3F224, 0xC00002DC, 0x48000001,
                                       0x00002290, 0x55524100, 0x40000048, 0xA3000029, 0x000002F8, 0xBD000000};
    memcpy(g_hdr, table, sizeof table);
    uint32_t* seek = reinterpret_cast<uint32_t*>(g_hdr + 0x48);
    for (uint32_t i = 0; i < kBlocks; ++i) seek[i] = i * 0x2CA600u;
    const uint32_t fmt[7] = {kBlocks, 0x80000, 1, 0x09B3F224, 0x1CB0D940, 0xBB80FF9A, 0xFFFF020B};
    memcpy(g_hdr + 0x2DC, fmt, sizeof fmt);
    for (int i = 0; i < kStations; ++i) {
    uint8_t* o = g_hdr_blk[i];
    memset(o, 0, 0xB0);
    p32(o, 0x00C00000);
    p64(o + 4, (uint64_t(0xFFFFFFFFu) << 32) | kIds[i].song);
    p32(o + 0xC, 4); p32(o + 0x10, 0x80); p32(o + 0x18, 0x10); p32(o + 0x20, 0xFFFFFFFFu);
    p32(o + 0x30, 0x6000); p32(o + 0x38, 0x6000); p32(o + 0x50, 0x6000); p32(o + 0x58, 0x6000); p32(o + 0x94, 0x6000);
    p32(o + 0x70, 0xFFFFFFFFu); p32(o + 0x80, 0xFFFFFFFFu); p32(o + 0x84, 0xFFFFFFFFu);
    p32(o + 0x8C, 0x100000);
    p64(o + 0xA0, u(g_hdr));
    p32(o + 0xA8, 0x080081FF);
    }
    // The block data: a stream descriptor block (0xFE packets of 2 KB, the game's block length) and its seek table.
    uint32_t* h = reinterpret_cast<uint32_t*>(g_blk_data);
    h[0] = 0xFFFFFFFFu; h[1] = 0xFE; h[3] = 0x2CA600;
    for (uint32_t i = 0; i < 0xFE; ++i) h[6 + i] = i * (0x2CA600u / 0xFE);
    for (int i = 0; i < kStations; ++i)
    for (uint32_t b = 0; b < kBlocks; ++b) {
        uint8_t* k = g_blk[i][b];
        p64(k + 4, (uint64_t(b) << 32) | kIds[i].song);
        p32(k + 0xC, 4); p32(k + 0x8C, 0x100000); p32(k + 0x90, 0x2290); p32(k + 0x98, 0x80000);
        p64(k + 0xA0, u(g_blk_data));
    }
    return true;
}

using CacheGetFn = void*(__fastcall*)(void* cache, uint64_t key, uint32_t a3, uint32_t a4, uint8_t prio);
CacheGetFn o_cache_get = nullptr;
void* __fastcall d_cache_get(void* cache, uint64_t key, uint32_t a3, uint32_t a4, uint8_t prio)
{
    const int i = station_of_song(uint32_t(key));
    if (i >= 0) {
        const uint32_t b = uint32_t(key >> 32);
        uint8_t* o = b == 0xFFFFFFFFu ? g_hdr_blk[i] : g_blk[i][b % kBlocks];
        p32(o + 0x8C, 0x100000);   // the user count never runs down: the game never frees or reuses it
        return o;
    }
    return o_cache_get(cache, key, a3, a4, prio);
}

// ---- record lookups -------------------------------------------------------------------
using IdNameFn = bool(__fastcall*)(uint32_t id, uint32_t* name);
using IdRefFn = void(__fastcall*)(uint32_t id, uint32_t* ref);
using RefRecFn = uint8_t*(__fastcall*)(void* store, uint32_t ref);
using IdRecFn = uint8_t*(__fastcall*)(void* store, uint32_t id, uint32_t type, uint8_t flag);
IdNameFn o_id_name = nullptr;
IdRefFn o_id_ref = nullptr;
RefRecFn o_ref_rec = nullptr;
IdRecFn o_id_rec = nullptr;

// The part of one of the stations' records an id names (0 = none of ours); `name` gets its name.
uint32_t part_of_id(uint32_t id, int& station, uint32_t* name = nullptr)
{
    // (quick: all our ids lie in 002FFE94 .. 002FFE96 + 4 * kStations; past 26 stations they reach 002FFFxx)
    if (id < 0x002FFE94u || id >= 0x002FFE96u + 4u * kStations) return 0;
    for (int i = 0; i < kStations; ++i) {
        const Ids& k = kIds[i];
        station = i;
        if (id == k.sound) { if (name) *name = k.sound_name; return kPartSound; }
        if (id == k.wave) { if (name) *name = k.wave_name; return kPartWave; }
        if (id == k.list) { if (name) *name = k.list_name; return kPartList; }
        if (id == k.track) { if (name) *name = k.track_name; return kPartTrack; }
    }
    return 0;
}
bool __fastcall d_id_name(uint32_t id, uint32_t* name)
{
    int i = 0;
    uint32_t n = 0;
    if (!part_of_id(id, i, &n)) return o_id_name(id, name);
    if (name) *name = n;
    return true;
}
void __fastcall d_id_ref(uint32_t id, uint32_t* ref)
{
    int i = 0;
    if (const uint32_t part = part_of_id(id, i)) { *ref = ref_of(i, part); return; }
    o_id_ref(id, ref);
}
uint8_t* __fastcall d_ref_rec(void* store, uint32_t ref)
{
    if ((ref & 0xFF000000u) == kRefChunk) {
        const uint32_t off = ref & 0xFFFFFFu, part = off & 0xFFF;
        if ((off >> 12) < uint32_t(kStations) && (part == kPartSound || part == kPartWave || part == kPartList || part == kPartTrack))
            return g_rec + off;
    }
    return o_ref_rec(store, ref);
}
uint8_t* __fastcall d_id_rec(void* store, uint32_t id, uint32_t type, uint8_t flag)
{
    int i = 0;
    if (const uint32_t part = part_of_id(id, i)) return rec(i) + part;
    for (int k = 0; k < kStations; ++k)
        if (id == kIds[k].track_name) return rec(k) + kPartTrack;
    return o_id_rec(store, id, type, flag);
}

// The game's own sound record for The Vault's show should hold the same bytes as the plugin's sound (apart from the
// child id and the song number): a check that this game's records are what the fixed bytes were made from.
void compare_records()
{
    uint32_t ref = 0xFFFFFFFFu;
    o_id_ref(kVaultSoundId, &ref);
    void* st = fn<void*(__fastcall*)(int)>(kStoreRva)(1);
    uint8_t* gr = (st && ref + 2 >= 3) ? o_ref_rec(st, ref) : nullptr;
    uint8_t gb[0x2E] = {};
    if (!gr || !rd(gr, gb, sizeof gb)) { g_log("native radio: The Vault's sound record not found (records not compared)"); return; }
    int diff = 0;
    for (int i = 0; i < 0x2E; ++i)
        if ((i < 0x15 || i > 0x18) && (i < 0x1B || i > 0x1C) && gb[i] != g_rec[0x100 + i]) ++diff;
    if (diff) g_log("native radio: NOTE: this game's sound records differ from Custom's in %d bytes", diff);
}

// ---- Custom's track table (station +0x3B8), game memory, set from the plugin tick --------
// Each station's own tables (game memory) and what it had before.
struct Own {
    std::atomic<uint64_t> table{0};   // its track table's bucket array
    uint8_t table_orig[0x18] = {};    // what the station had (The Vault's table, for step 1)
    bool table_orig_set = false;
    uint64_t entry8 = 0;
    bool compared = false;
    int logs = 0;
    std::atomic<uint64_t> bag{0};     // its shuffle bag's bucket array
    uint8_t bag_orig[0x18] = {};      // the shared bag it had (every category's), for ad breaks
    bool bag_orig_set = false;
    std::atomic<bool> bag_failed{false};
    uint64_t shared = 0;
    std::atomic<bool> busy{false};
};
Own g_own[kStations];
// Ad and news breaks (#106): one station (Custom or one of your own) has the break table (see real_station_break_begin)
// for a moment. Meanwhile the table and bag upkeep leaves that station alone.
std::atomic<int> g_break{-1};
std::atomic<uint64_t> g_break_grace{0};   // until then, track starts are an ad break's skips (not a loop)

uint8_t* make_table(int i, uint64_t entry8)
{
    uint8_t* b = game_alloc(8 * kBuckets);
    uint8_t* n1 = game_alloc(kListNode);
    uint8_t* n2 = game_alloc(kListNode);
    uint8_t* v1 = game_alloc(kListValue);
    uint8_t* v2 = game_alloc(kListValue);
    uint8_t* e1 = game_alloc(0x10);
    if (!b || !n1 || !n2 || !v1 || !v2 || !e1) return nullptr;   // (a failed piece is not given back: rare, small)
    memset(b, 0, 8 * kBuckets); memset(n1, 0, kListNode); memset(n2, 0, kListNode);
    memset(v1, 0, kListValue); memset(v2, 0, kListValue); memset(e1, 0, 0x10);
    p64(e1, u(rec(i) + kPartShow)); p64(e1 + 8, entry8);        // the show
    p32(v1, 1); p32(v1 + 4, 1); p64(v1 + 8, u(e1));               // {count, cap, entries}
    p32(n1, kCategory); p64(n1 + 8, u(v1));
    p32(n2, kOtherCategory); p64(n2 + 8, u(v2));
    p64(b + 8 * (kCategory % kBuckets), u(n1));
    p64(b + 8 * (kOtherCategory % kBuckets), u(n2));
    return b;
}

void table_tick_one(int i)
{
    if (g_break.load() == i) return;
    Own& w = g_own[i];
    const uintptr_t c = wheel_native_station(i);
    if (!c) return;
    uint8_t* cs = reinterpret_cast<uint8_t*>(c);
    uint64_t cur = 0;
    uint32_t count = 0, nodes = 0;
    memcpy(&cur, cs + 0x3B8, 8); memcpy(&count, cs + 0x3C0, 4); memcpy(&nodes, cs + 0x3C8, 4);
    if (cur && cur == w.table.load() && nodes) return;
    if (i == 0 && !w.compared) { w.compared = true; compare_records(); }
    // The entry's second field as the game's (from the table being replaced, if it has the category).
    uint64_t& entry8 = w.entry8;
    const bool again = cur && cur == w.table.load();
    if (cur && !again && count && count < 1024) {
        for (uint64_t nd = rq(cur + 8ull * (kCategory % count)); nd; nd = rq(nd + 0x10)) {
            uint32_t key = 0;
            if (!rd(reinterpret_cast<void*>(uintptr_t(nd)), &key, 4)) break;
            if (key == kCategory) { const uint64_t v = rq(nd + 8), e = v ? rq(v + 8) : 0; if (e) entry8 = rq(e + 8); break; }
        }
        if (!w.table_orig_set) { memcpy(w.table_orig, cs + 0x3B8, 0x18); w.table_orig_set = true; }
    }
    uint8_t* t = make_table(i, entry8);
    if (!t) { g_log("native radio: no memory for %s's track table", kStationName[i]); g_step = 1; return; }
    const uint32_t eleven = kBuckets, two = 2;
    memcpy(cs + 0x3C0, &eleven, 4);
    memcpy(cs + 0x3C8, &two, 4);
    p64(cs + 0x3B8, u(t));
    w.table = u(t);
    if (w.logs++ < 10)
        g_log("native radio: %s gets its own track table%s", kStationName[i], again ? " again (the game had cleared it)" : "");
}
void table_tick()
{
    if (g_step.load() >= 1) return;
    for (int i = 0; i < kStations; ++i) table_tick_one(i);
}

// ---- ad and news breaks (#106) -------------------------------------------------------------
// Custom's own table holds only its show, so the game never gives it an advert or the news. For a break, Custom gets a
// table with its own show plus every other category of the table it had before (The Vault's: adverts, news, the DJ's
// lines), and the shared shuffle bag (which has all of them). Those items are the game's own records and sounds: their
// voices are not Custom's song, so the game plays them itself. As soon as an advert or the news is on, Custom gets its
// own table back, so what follows is your music again. Made with the game's allocator in the game's sizes like
// Custom's own table (the game may clear and free it), and kept for the next break.
uint8_t* g_break_tbl[kStations] = {};    // per station: kept for its next break
uint32_t g_break_nodes[kStations] = {};
// The categories with items in a track table (buckets ob, oc of them), the show's left out. Only reads.
int count_categories(uint64_t ob, uint32_t oc)
{
    if (!ob || !oc || oc > 1024) return 0;
    int n = 0;
    for (uint32_t k = 0; k < oc; ++k) {
        int guard = 0;
        for (uint64_t nd = rq(ob + 8ull * k); nd && guard++ < 64; nd = rq(nd + 0x10)) {
            uint8_t node[kListNode] = {};
            if (!rd(reinterpret_cast<void*>(uintptr_t(nd)), node, kListNode)) break;
            uint32_t key = 0, cnt = 0, cap = 0;
            uint64_t ov = 0;
            memcpy(&key, node, 4);
            memcpy(&ov, node + 8, 8);
            uint8_t val[kListValue] = {};
            if (key == kCategory || !ov || !rd(reinterpret_cast<void*>(uintptr_t(ov)), val, kListValue)) continue;
            memcpy(&cnt, val, 4); memcpy(&cap, val + 4, 4);
            if (cnt && cnt <= cap && cap <= 4096) ++n;
        }
    }
    return n;
}
// Where a break's adverts and news come from: the station's old table (the long show's) has none of them, so the game
// station whose track table has the most categories with items (a music station: adverts, news, the DJ's lines);
// the station the copies were made from first when it has some, as the shared bag a break uses is its.
uint32_t g_break_from = 0;   // that station's name hash, for the log
uint8_t* make_break_table(const Own& w, int i, uint32_t& nodes, int& categories)
{
    nodes = 0;
    categories = 0;
    uint64_t ob = 0;
    uint32_t oc = 0;
    memcpy(&ob, w.table_orig, 8);
    memcpy(&oc, w.table_orig + 8, 4);
    g_break_from = 0;
    if (count_categories(ob, oc) == 0) {
        int best = 0;
        for (const auto& [st, hash] : wheel_game_stations()) {
            const uint64_t tb = rq(uint64_t(st) + 0x3B8);
            uint32_t tc = 0;
            rd(reinterpret_cast<void*>(st + 0x3C0), &tc, 4);
            int n = count_categories(tb, tc);
            if (n && st == wheel_template_station()) n += 1000;
            if (n > best) { best = n; ob = tb; oc = tc; g_break_from = hash; }
        }
    }
    if (!ob || !oc || oc > 1024) return nullptr;
    uint8_t* b = game_alloc(8 * kBuckets);
    uint8_t* n1 = game_alloc(kListNode);
    uint8_t* v1 = game_alloc(kListValue);
    uint8_t* e1 = game_alloc(0x10);
    if (!b || !n1 || !v1 || !e1) return nullptr;
    memset(b, 0, 8 * kBuckets); memset(n1, 0, kListNode); memset(v1, 0, kListValue); memset(e1, 0, 0x10);
    p64(e1, u(rec(i) + kPartShow)); p64(e1 + 8, w.entry8);       // the station's own show, as in its own table
    p32(v1, 1); p32(v1 + 4, 1); p64(v1 + 8, u(e1));
    p32(n1, kCategory); p64(n1 + 8, u(v1));
    p64(b + 8 * (kCategory % kBuckets), u(n1));
    nodes = 1;
    for (uint32_t k = 0; k < oc; ++k) {
        int guard = 0;
        for (uint64_t nd = rq(ob + 8ull * k); nd && guard++ < 64; nd = rq(nd + 0x10)) {
            uint8_t node[kListNode] = {};
            if (!rd(reinterpret_cast<void*>(uintptr_t(nd)), node, kListNode)) break;
            uint32_t key = 0;
            uint64_t ov = 0;
            memcpy(&key, node, 4);
            memcpy(&ov, node + 8, 8);
            if (key == kCategory) continue;   // the show category: Custom's own show only
            uint8_t val[kListValue] = {};
            if (!ov || !rd(reinterpret_cast<void*>(uintptr_t(ov)), val, kListValue)) continue;
            uint32_t cnt = 0, cap = 0;
            uint64_t ents = 0;
            memcpy(&cnt, val, 4); memcpy(&cap, val + 4, 4); memcpy(&ents, val + 8, 8);
            if (cnt > cap || cap > 4096 || (cap && !ents)) continue;
            uint8_t* nv = game_alloc(kListValue);
            uint8_t* ne = cap ? game_alloc(size_t(cap) * 0x10) : nullptr;
            uint8_t* nn = game_alloc(kListNode);
            if (!nv || (cap && !ne) || !nn) return nullptr;
            memset(nv, 0, kListValue);
            if (ne) {
                memset(ne, 0, size_t(cap) * 0x10);
                if (cnt && !rd(reinterpret_cast<void*>(uintptr_t(ents)), ne, size_t(cnt) * 0x10)) cnt = 0;
            }
            p32(nv, cnt); p32(nv + 4, cap); p64(nv + 8, u(ne));
            memset(nn, 0, kListNode);
            p32(nn, key); p64(nn + 8, u(nv));
            uint8_t* slot = b + 8 * (key % kBuckets);
            uint64_t head = 0;
            memcpy(&head, slot, 8);
            p64(nn + 0x10, head);
            p64(slot, u(nn));
            ++nodes;
            if (cnt) ++categories;
        }
    }
    return b;
}

void back_one_step(const char* why)
{
    const int s = g_step.fetch_add(1) + 1;
    if (s == 1) {
        for (int i = 0; i < kStations; ++i) {
            const uintptr_t c = wheel_native_station(i);
            if (c && g_own[i].table_orig_set) memcpy(reinterpret_cast<uint8_t*>(c) + 0x3B8, g_own[i].table_orig, 0x18);
        }
        g_log("native radio: FALLBACK (%s): the stations get The Vault's track table back (still with their own sound)", why);
    } else if (s == 2) {
        g_log("native radio: FALLBACK (%s): the stations play The Vault's sound again (your music still replaces it)", why);
    }
}

// ---- Custom's shuffle bag (station +0x3D0), a copy of the shared one, made on the pick's thread ----------
using BagCheckFn = void*(__fastcall*)(void* station, uint8_t* track);
BagCheckFn o_bag_check = nullptr;
void own_bag(int i, uint8_t* cs)
{
    if (g_break.load() == i) return;   // an ad break has the shared bag on this station for a moment
    Own& w = g_own[i];
    uint64_t& shared = w.shared;
    std::atomic<bool>& busy = w.busy;
    uint64_t cur = 0;
    memcpy(&cur, cs + 0x3D0, 8);
    if (w.bag_failed.load() || !cur || cur == w.bag.load()) return;
    if (w.bag.load() && cur != shared) return;   // a table the game made for this station: leave it
    if (busy.exchange(true)) return;
    struct Done { std::atomic<bool>& b; ~Done() { b = false; } } done{busy};
    auto fail = [&](const char* why) {
        w.bag_failed = true;
        g_log("native radio: %s; %s keeps the shared shuffle bag", why, kStationName[i]);
    };
    uint32_t tb = 0;
    memcpy(&tb, cs + 0x3D8, 4);
    if (!tb || tb > 1024) return fail("shared bag table not as expected");
    uint64_t sv = 0;
    for (uint64_t nd = rq(cur + 8ull * (kCategory % tb)); nd; nd = rq(nd + 0x10)) {
        uint32_t key = 0;
        if (!rd(reinterpret_cast<void*>(uintptr_t(nd)), &key, 4)) break;
        if (key == kCategory) { sv = rq(nd + 8); break; }
    }
    // The value: +4 cap, +8 storage (cap x {u64, track}), +0x10 ring, +0x20 ring x slot pointers, +0x28 cap2,
    // +0x2C count2, +0x30 used slot pointers, +0x38 key.
    uint8_t v[kBagValue] = {};
    if (!sv || !rd(reinterpret_cast<void*>(uintptr_t(sv)), v, kBagValue)) return fail("no shared bag entry");
    uint32_t cap = 0, ring = 0, cap2 = 0, cnt2 = 0, key = 0;
    uint64_t st = 0, sp = 0, up = 0;
    memcpy(&cap, v + 4, 4); memcpy(&st, v + 8, 8); memcpy(&ring, v + 0x10, 4); memcpy(&sp, v + 0x20, 8);
    memcpy(&cap2, v + 0x28, 4); memcpy(&cnt2, v + 0x2C, 4); memcpy(&up, v + 0x30, 8); memcpy(&key, v + 0x38, 4);
    if (!cap || cap > 256 || !st || ring > cap || (ring && !sp) || cnt2 > cap2 || cap2 > 256 || (cap2 && !up) || key != kCategory)
        return fail("shared bag entry not as expected");
    uint8_t* ns = game_alloc(size_t(cap) * 0x10);
    uint8_t* np = ring ? game_alloc(size_t(ring) * 8) : nullptr;
    uint8_t* nu = cap2 ? game_alloc(size_t(cap2) * 8) : nullptr;
    uint8_t* nv = game_alloc(kBagValue);
    uint8_t* nn = game_alloc(kBagNode);
    uint8_t* nb = game_alloc(8 * kBuckets);
    if (!ns || (ring && !np) || (cap2 && !nu) || !nv || !nn || !nb) return fail("no memory for the bag");
    if (!rd(reinterpret_cast<void*>(uintptr_t(st)), ns, size_t(cap) * 0x10)) return fail("bag storage unreadable");
    const uint64_t lo = st, hi = st + uint64_t(cap) * 0x10;
    int outside = 0;
    auto rebase = [&](uint8_t* arr, uint64_t src, uint32_t n) {
        rd(reinterpret_cast<void*>(uintptr_t(src)), arr, size_t(n) * 8);
        for (uint32_t i = 0; i < n; ++i) {
            uint64_t q = 0;
            memcpy(&q, arr + 8ull * i, 8);
            if (q >= lo && q < hi) q = u(ns) + (q - lo);
            else if (q) ++outside;
            memcpy(arr + 8ull * i, &q, 8);
        }
    };
    if (ring) rebase(np, sp, ring);
    if (cap2) { memset(nu, 0, size_t(cap2) * 8); rebase(nu, up, cnt2); }
    if (outside) return fail("bag slot pointers outside the storage");
    memcpy(nv, v, kBagValue);
    p64(nv + 8, u(ns)); p64(nv + 0x20, u(np)); p64(nv + 0x30, u(nu));
    memset(nn, 0, kBagNode);
    p32(nn, kCategory); p64(nn + 8, u(nv));
    memset(nb, 0, 8 * kBuckets);
    p64(nb + 8 * (kCategory % kBuckets), u(nn));
    if (!shared) shared = cur;
    if (!w.bag_orig_set) { memcpy(w.bag_orig, cs + 0x3D0, 0x18); w.bag_orig_set = true; }
    const uint32_t b11 = kBuckets, one = 1;
    memcpy(cs + 0x3D8, &b11, 4);
    memcpy(cs + 0x3E0, &one, 4);
    p64(cs + 0x3D0, u(nb));
    w.bag = u(nb);
    g_log("native radio: %s gets its own shuffle bag (%u slots)", kStationName[i], cap);
}
void* __fastcall d_bag_check(void* station, uint8_t* track)
{
    if (station)
        for (int i = 0; i < kStations; ++i)
            if (uintptr_t(station) == wheel_native_station(i)) { own_bag(i, static_cast<uint8_t*>(station)); break; }
    return o_bag_check(station, track);
}

// ---- track start: the fallback watch, and Custom's sound when it plays The Vault's track ---------------
using TrackStartFn = uint64_t(__fastcall*)(void*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
TrackStartFn o_track_start = nullptr;
// Separate stations (many stations of yours on the wheel): scrolling back and forth over a station tunes it in again
// and again (2 to 4 track starts each time), which looked like a loop to the old watch. Then only the station your
// car is tuned to counts, a loop takes 20 track starts within 3 s, and each step starts the count afresh.
std::atomic<bool> g_many{false};
std::atomic<int> g_tuned{-1};
bool start_burst(int s)   // 8 track starts of one station within 3 s (a tune-in normally makes 2 to 4)
{
    static uint64_t t[kStations][8];
    static int n[kStations] = {};
    const uint64_t now = GetTickCount64();
    if (g_many.load(std::memory_order_relaxed)) {
        constexpr int kLoop = 20;
        static uint64_t tm[kStations][kLoop];
        static int nm[kStations] = {};
        if (s != g_tuned.load(std::memory_order_relaxed)) return false;
        const int i = nm[s]++;
        const uint64_t old = tm[s][i % kLoop];
        tm[s][i % kLoop] = now;
        if (i < kLoop - 1 || now - old >= 3000) return false;
        for (int k = 0; k < kStations; ++k) nm[k] = 0;   // one burst, one step
        return true;
    }
    const int i = n[s]++;
    const uint64_t old = t[s][i & 7];
    t[s][i & 7] = now;
    return i >= 7 && now - old < 3000;
}
uint64_t __fastcall d_track_start(void* player, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                                  uint64_t a8)
{
    const int s = station_of_player(static_cast<uint8_t*>(player));
    if (s >= 0) {
        // An ad break's search skips through the station's items quickly on purpose (and, just after it, the skip back
        // to your song): not a loop. It counted as one and sent every station back to The Vault's table for the rest
        // of the session.
        const bool break_skips = g_break.load() == s || GetTickCount64() < g_break_grace.load();
        if (!break_skips && start_burst(s))
            back_one_step(g_many.load(std::memory_order_relaxed) ? "20 track starts of the station you're tuned to within 3 s"
                          : s ? "8 track starts of one of your stations within 3 s" : "8 Custom track starts within 3 s");
        if (uint32_t(a2) == kVaultSoundId && g_step.load() < 2) a2 = kIds[s].sound;   // The Vault's track: the station's sound
        static int logs[kStations] = {};
        if (logs[s]++ < 6) g_log("native radio: %s's track starts (sound %08X)", kStationName[s], uint32_t(a2));
    }
    return o_track_start(player, a2, a3, a4, a5, a6, a7, a8);
}

// ---- the decoder: Custom's song voice keeps the game's decoder object with the plugin's pump -----------
// The pump (vtable [5]) fills the decoder's PCM ring (decoder+0x100) from the music ring; the voice takes it from
// there as from any decoded song. A copy of the class's vtable with the pump and destructor replaced is given to each
// of Custom's decoders, so no other voice is touched.
using RingWriteFn = uint32_t(__fastcall*)(void* ring, const void* data, uint32_t bytes, uint32_t section, uint8_t commit);
using Fn4 = uint64_t(__fastcall*)(void*, void*, void*, void*);
uint64_t g_myvt[64];
bool g_myvt_ready = false;
uint64_t g_orig_dtor = 0;
struct Voice {
    std::atomic<void*> voice{nullptr};
    std::atomic<uint64_t> dec{0};
    std::atomic<uint64_t> cursor{0};     // this voice's place in your music (like a listener of a live station)
    std::atomic<bool> cursor_set{false};
    std::atomic<DWORD> last_pump{0};
    std::atomic<uint32_t> total{0};      // the song's length (samples, both channels): the voice would end there
    std::atomic<bool> filling{true};     // waiting for a cushion of music before it plays (start, skip, ran low)
    std::atomic<int> feed{0};            // the music buffer it plays (game_audio: its station's)
    std::atomic<DWORD> born{0};          // when the game handed it to us (for the log when it ends)
    std::atomic<DWORD> fill_since{0};    // when it last started waiting for music (0: playing)
    std::atomic<bool> said_wait{false};
    std::atomic<double> heard_base{0.0}; // the buffer frame you hear = this + the clock (clock_frames)
    std::atomic<bool> heard_set{false};
};
// The clock in frames of 48 kHz.
double clock_frames()
{
    static const double k = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 48000.0 / double(f.QuadPart); }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) * k;
}
// The buffer each station plays (the second station plays Custom's until it has music).
std::atomic<int> g_station_feed[kStations] = {};
Voice g_voices[32];
std::atomic<uint32_t> g_voice_n{0};
std::atomic<DWORD> g_last_pump{0};
std::atomic<uint64_t> g_pump_bytes{0};
std::atomic<int32_t> g_pump_minfill{0x7FFFFFFF};
std::atomic<uint32_t> g_pump_short{0}, g_pump_low{0}, g_refills{0}, g_fill_pumps{0};
std::atomic<uint64_t> g_frames_taken{0};   // frames Custom's voices took from the buffer (for the log)
// The cushion: music ready ahead of each voice. A live source (Spotify recorded as it plays) arrives exactly as fast as
// it plays and in bursts, so the cushion is what carries the voice over a burst that comes late. It is built before a
// voice plays (at its start, after a skip or a source switch, and if it ever runs out) and then kept: the voice only
// reads into it while the game's own buffer is low, and never below the floor.
constexpr long long kCushion = 48000LL * 30 / 100;   // 0.3 s
constexpr long long kFloor = 48000LL * 5 / 100;      // 0.05 s

Voice* voice_by_dec(uint64_t dec)
{
    for (Voice& v : g_voices)
        if (v.dec.load() == dec) return &v;
    return nullptr;
}

uint64_t __fastcall my_dtor(void* dec, void* a2, void* a3, void* a4)
{
    if (Voice* v = voice_by_dec(u(dec))) {
        // Why music cuts out: whether the game ended the voice while it was playing or while it waited for music.
        static int logs = 0;
        if (logs++ < 40) {
            const DWORD now = GetTickCount(), fs = v->fill_since.load();
            uint32_t ac = 0;
            if (uint8_t* vv = static_cast<uint8_t*>(v->voice.load())) rd(vv + 0xAC, &ac, 4);
            const long long ready = v->cursor_set.load() ? game_feed_reader_ahead(v->cursor.load(), v->feed.load()) : -1;
            g_log("native radio: a voice of station buffer %d ended after %.1f s (%s; position %u of %u; %.2f s of music ready)",
                  v->feed.load(), (now - v->born.load()) / 1000.0, v->filling.load() ? "waiting for music" : "playing",
                  ac, v->total.load(), ready / 48000.0);
            if (fs && v->filling.load()) g_log("native radio: ... it had waited %.1f s for music", (now - fs) / 1000.0);
        }
        v->dec = 0;
        v->voice = nullptr;
    }
    return reinterpret_cast<Fn4>(g_orig_dtor)(dec, a2, a3, a4);
}

uint64_t __fastcall my_pump(void* dec, void*, void*, void*)
{
    g_last_pump = GetTickCount();
    Voice* t = voice_by_dec(u(dec));
    const int feed = t ? t->feed.load() : 0;
    game_audio_note_heard(feed);   // the station is heard here (its music may not be running yet: this starts it)
    // The game ends a streamed voice when its song position (voice +0xAC) reaches the song's length. Nothing is read
    // from the song, so the position only counts: it goes back by half the song (whole blocks) before the end.
    if (t) {
        uint8_t* vv = static_cast<uint8_t*>(t->voice.load());
        const uint32_t tot = t->total.load();
        uint32_t ac = 0;
        if (vv && tot && rd(vv + 0xAC, &ac, 4) && uint64_t(ac) + 96000ull * 20 >= tot) {
            const uint32_t half = (tot / 2 / 0x2CA600u) * 0x2CA600u;
            if (half && ac > half) { const uint32_t na = ac - half; memcpy(vv + 0xAC, &na, 4); }
        }
    }
    uint8_t* ring = static_cast<uint8_t*>(dec) + 0x100;
    uint32_t cap = 0;
    uint64_t arr = 0;
    memcpy(&cap, ring + 0xC, 4);
    memcpy(&arr, ring + 0x38, 8);
    if (!arr || !cap || !t) return 0;
    int32_t fill = 0;
    memcpy(&fill, reinterpret_cast<uint8_t*>(uintptr_t(arr)) + 8, 4);
    if (fill < g_pump_minfill.load()) g_pump_minfill = fill;
    if (t->cursor_set.load() && !t->filling.load()) {
        // What you hear now: where this voice has read to, less what still waits in the game's own buffer.
        const double base = double(t->cursor.load()) - double(fill / 4) - clock_frames();
        const double was = t->heard_base.load();
        const bool near_it = t->heard_set.load() && base - was < 4800.0 && was - base < 4800.0;
        t->heard_base = near_it ? was + 0.1 * (base - was) : base;   // (the buffer empties in steps: smoothed)
        t->heard_set = true;
    }
    int32_t space = (int32_t(cap) - fill - 0x400) & ~3;
    if (space <= 0) return 0;
    thread_local int16_t buf[0x5A00 / 2];
    if (space > int32_t(sizeof buf)) space = int32_t(sizeof buf);
    const size_t frames = size_t(space / 4);
    if (!t->cursor_set.load()) { t->cursor = game_feed_reader_start(48000 * 45 / 100, feed); t->cursor_set = true; }
    uint64_t c = t->cursor.load();
    t->last_pump = GetTickCount();
    const bool low = fill < int32_t(cap / 3);
    const long long ready = game_feed_reader_ahead(c, feed);
    if (t->filling.load()) {
        if (!t->fill_since.load()) t->fill_since = GetTickCount();
        if (ready < kCushion) {
            g_fill_pumps.fetch_add(1);
            static int logs = 0;
            if (!t->said_wait.load() && GetTickCount() - t->fill_since.load() > 2000 && logs++ < 30) {
                t->said_wait = true;
                g_log("native radio: a voice of station buffer %d has waited 2 s for music (%.2f s ready)", feed, ready / 48000.0);
            }
            return 0;   // building the cushion first
        }
        t->filling = false;
        t->fill_since = 0;
        t->said_wait = false;
    } else if (low && ready <= kFloor) {
        t->filling = true;   // ran out: one short quiet moment to build the cushion again, instead of many tiny gaps
        t->fill_since = GetTickCount();
        g_refills.fetch_add(1);
        return 0;
    }
    if (low) g_pump_low.fetch_add(1);
    const long long ahead = ready - (low ? kFloor : kCushion);
    size_t allow = ahead > 0 ? size_t(ahead) : 0;
    if (allow > frames) allow = frames;
    const size_t got = allow ? game_feed_peek(&c, buf, allow, feed) : 0;
    t->cursor = c + got;
    if (got < frames) g_pump_short.fetch_add(1);
    if (got) {
        g_frames_taken.fetch_add(got);
        g_pump_bytes.fetch_add(fn<RingWriteFn>(kRingWriteRva)(ring, buf, uint32_t(got * 4), 0, 1));
    }
    return 0;
}

void take_voice(uint8_t* v, uint64_t dec, uint32_t flags)
{
    if (!g_myvt_ready || !dec || !((flags >> 27) & 1)) return;   // streamed voices only
    uint16_t sid = 0xFFFF;
    memcpy(&sid, v + 0x68, 2);
    const uint64_t tb = rq(g_base + kSlotTableRva);
    if (sid == 0xFFFF || !tb) return;
    const uint64_t slot = tb + uint64_t(sid) * 0x868;
    const uint64_t hb = rq(slot + 0xC0);
    uint32_t song = 0;
    if (!hb || !rd(reinterpret_cast<void*>(uintptr_t(hb + 4)), &song, 4)) return;
    const int station = station_of_song(song);
    if (station < 0 && song != kVaultSong) return;
    uint64_t* obj = reinterpret_cast<uint64_t*>(uintptr_t(dec));
    if (*obj != u(g_base + kXApuDecVtRva)) { g_log("native radio: Custom's voice has an unexpected decoder; left alone"); return; }
    Voice& t = g_voices[g_voice_n.fetch_add(1) & 31];
    t.cursor_set = false;
    t.last_pump = 0;
    t.total = 0;
    t.filling = true;
    t.feed = station >= 0 ? g_station_feed[station].load() : 0;
    t.born = GetTickCount();
    t.fill_since = 0;
    t.said_wait = false;
    t.heard_set = false;
    uint32_t hs[6] = {};   // the slot's song header: [blocks][block size][1][name][samples][rate]
    const uint64_t hdr = rq(slot + 0xD0);
    if (hdr && rd(reinterpret_cast<void*>(uintptr_t(hdr)), hs, sizeof hs) && hs[4] > 96000u * 120) t.total = hs[4];
    t.dec = dec;
    t.voice = v;
    *obj = u(&g_myvt[1]);
    static int logs = 0;
    if (logs++ < 12)
        g_log("native radio: %s's voice plays your music (song %X%s, buffer %d)", station >= 0 ? kStationName[station] : "Custom",
              song, song == kVaultSong ? ", The Vault's" : "", t.feed.load());
}

using VoiceStartFn = uint64_t(__fastcall*)(void* voice, void* a2, void* a3, void* a4);
VoiceStartFn o_voice = nullptr;
uint64_t __fastcall d_voice(void* voice, void* a2, void* a3, void* a4)
{
    const uint64_t r = o_voice(voice, a2, a3, a4);
    if (voice) {
        uint8_t* v = static_cast<uint8_t*>(voice);
        uint64_t dec = 0;
        uint32_t flags = 0;
        memcpy(&dec, v + 0x60, 8);
        memcpy(&flags, v + 0x114, 4);
        take_voice(v, dec, flags);
    }
    return r;
}

// ---- the beat for the game's lights and dancers -----------------------------------------
// The game asks a track player for its beat and answers from marks stored with the song. A song of yours has none, so
// its answer comes from the beat finder (beat_track.hpp), at the moment of the music you hear.
using BeatFn = uint64_t(__fastcall*)(void* player, float* next, float* bpm, int* beat);
BeatFn o_beat = nullptr;
std::atomic<bool> g_beat_on{false};
void say_tempo(int s, const Beat& b)
{
    static std::atomic<float> s_bpm{0.f};
    static std::atomic<int> s_logs{0};
    const float was = s_bpm.load(std::memory_order_relaxed);
    if (b.ok && (was <= 0.f || b.bpm > was * 1.03f || b.bpm < was * 0.97f) && s_logs.fetch_add(1) < 60) {
        s_bpm = b.bpm;
        g_log("club lights: %s: %.1f beats per minute", kStationName[s], b.bpm);
    }
}

// The beat of a station of yours, at the moment of the music you hear.
Beat beat_now(int s)
{
    const int feed = g_station_feed[s].load();
    const Voice* v = nullptr;
    const DWORD now = GetTickCount();
    for (const Voice& t : g_voices)   // the station's voice that played last
        if (t.dec.load() && t.feed.load() == feed && t.heard_set.load() && !t.filling.load() && now - t.last_pump.load() < 500 &&
            (!v || int32_t(t.born.load() - v->born.load()) > 0)) v = &t;
    if (!v) return Beat{};
    // Where you are in the music is corrected a little all the time. A step back at a beat would make it beat twice.
    static std::atomic<double> s_last[kStations] = {};
    double at = v->heard_base.load() + clock_frames();
    const double last = s_last[s].load(std::memory_order_relaxed);
    if (at < last && last - at < 9600.0) at = last;
    else s_last[s].store(at, std::memory_order_relaxed);
    return game_feed_beat(at, feed);
}

uint64_t __fastcall d_beat(void* player, float* next, float* bpm, int* beat)
{
    const int s = g_beat_on.load(std::memory_order_relaxed) ? station_of_player(static_cast<uint8_t*>(player)) : -1;
    if (s < 0) return o_beat(player, next, bpm, beat);
    const Beat b = beat_now(s);
    say_tempo(s, b);
    if (!b.ok) return 0;   // as for a song without marks
    *next = b.next;
    *bpm = b.bpm;
    *beat = b.bar;
    return 1;
}

// Dancers also read the player's own fields (beat_gate.hpp): tempo, seconds to the next beat, beat of the bar. The game
// fills them from the song's marks (game+245B240). Your station still has those of the song it was copied from, which
// would make people dance to that song. So for your stations the fields are filled here, after the player's update of
// each frame (it always runs: it also takes a song from loading to playing). For the game's songs without marks the tempo is cleared: one left from the song before would count as yours.
constexpr uintptr_t kUpdateRva = 0x126F60;
constexpr uint8_t kUpdateBytes[13] = {0x41,0x57,0x41,0x56,0x56,0x57,0x53,0x48,0x83,0xEC,0x30,0xC5,0xF9};
constexpr uintptr_t kBeatGateRva = 0x4AF040;
using UpdateFn = uint64_t(__fastcall*)(void* player);
UpdateFn o_update = nullptr;
uint64_t __fastcall d_update(void* player)
{
    const uint64_t r = o_update(player);   // (the caller still uses the player afterwards, whatever this says)
    uint8_t* p = static_cast<uint8_t*>(player);
    uint32_t state = 0, marks = 0;
    if (!g_beat_on.load(std::memory_order_relaxed) || rq(p) != u(g_base + kPlayerVtRva) || !rd(p + 0x94, &state, 4) ||
        state != 2 || !rd(p + 0xCC, &marks, 4)) return r;
    const int s = station_of_player(p);
    if (s < 0) {
        if (!marks) memset(p + 0x360, 0, 4);
        return r;
    }
    const Beat b = beat_now(s);
    const float tempo = b.ok ? b.bpm : 0.f;
    if (b.ok) {
        memcpy(p + 0x364, &b.next, 4);
        memcpy(p + 0x36C, &b.bar, 4);
    }
    memcpy(p + 0x360, &tempo, 4);
    return r;
}

// The game's songs are divided into parts: {from ms, to ms, type}. A club's lights choose their show, and dancers their
// moves, by the type of the part that plays. Your station still has the parts of the song it was copied from, at places
// that mean nothing for your music, so the lights stayed in the show they had (after one of the DJ's songs: a wild one).
// For your stations the type comes from your music instead (song_part.hpp).
//   +0x317510  part* part_now(player)            +0x1775B50  int energy(player, ms): 0, 1, 2 for the types 1, 2, 3
//   +0x8DC370  part* part_from(player, type)     the next part of a type; only asked for the end (5) and "no beat" (6)
struct Part { int32_t from, to; uint32_t type; };
constexpr Part kParts[4] = {{0, 0x7FFFFFFF, 1}, {1, 0x7FFFFFFF, 1}, {2, 0x7FFFFFFF, 2}, {3, 0x7FFFFFFF, 3}};
constexpr uintptr_t kPartRva = 0x317510, kEnergyRva = 0x1775B50, kPartFromRva = 0x8DC370;
constexpr uint8_t kPartBytes[11] = {0x56,0x48,0x83,0xEC,0x20,0x48,0x8B,0x01,0x48,0x89,0xCE};
constexpr uint8_t kEnergyBytes[14] = {0x56,0x57,0x48,0x83,0xEC,0x28,0x89,0xD6,0x8B,0x51,0x54,0x83,0xFA,0x05};
constexpr uint8_t kPartFromBytes[9] = {0x56,0x57,0x48,0x83,0xEC,0x28,0x48,0x8B,0x01};
const Part* (__fastcall* o_part)(void*) = nullptr;
int (__fastcall* o_energy)(void*, int) = nullptr;
const Part* (__fastcall* o_part_from)(void*, int) = nullptr;
// The part of your music for a player of one of your stations; 0: one of the game's songs.
int part_of(void* player)
{
    if (!player || !g_beat_on.load(std::memory_order_relaxed)) return 0;
    const int s = station_of_player(static_cast<uint8_t*>(player));
    return s < 0 ? 0 : std::clamp(game_feed_part(g_station_feed[s].load()), 1, 3);
}
const Part* __fastcall d_part(void* player)
{
    const int t = part_of(player);
    return t ? &kParts[t] : o_part(player);
}
int __fastcall d_energy(void* player, int ms)
{
    const int t = part_of(player);
    return t ? t - 1 : o_energy(player, ms);
}
const Part* __fastcall d_part_from(void* player, int type)
{
    return part_of(player) ? nullptr : o_part_from(player, type);   // (your music never "ends" or lacks a beat)
}
template <size_t N> bool as_expected(uintptr_t rva, const uint8_t (&bytes)[N])
{
    uint8_t b[N];
    return rd(g_base + rva, b, N) && memcmp(b, bytes, N) == 0;
}
bool hook(uintptr_t rva, void* detour, void** orig, const char* name);
bool hook_parts()
{
    if (!as_expected(kPartRva, kPartBytes) || !as_expected(kEnergyRva, kEnergyBytes) ||
        !as_expected(kPartFromRva, kPartFromBytes)) return false;
    return hook(kPartRva, (void*)&d_part, (void**)&o_part, "part of a song") &&
           hook(kEnergyRva, (void*)&d_energy, (void**)&o_energy, "energy of a song") &&
           hook(kPartFromRva, (void*)&d_part_from, (void**)&o_part_from, "next part of a song");
}
bool decoder_init()
{
    const uint8_t* vt = g_base + kXApuDecVtRva;
    if (rq(vt + 5 * 8) != u(g_base + kDecPumpRva)) return false;
    if (!rd(vt - 8, g_myvt, sizeof g_myvt)) return false;   // [-1] the class info, then the methods
    g_myvt[1 + 5] = u(&my_pump);
    g_orig_dtor = g_myvt[1 + 0];
    g_myvt[1 + 0] = u(&my_dtor);
    g_myvt_ready = true;
    return true;
}

// The music ring is paced by the slowest of Custom's voices (game_feed_depth); a status line once a minute.
void reader_thread()
{
    bool stopped = true;
    DWORD last_sum = GetTickCount();
    uint64_t sum_in = game_feed_written(), sum_taken = g_frames_taken.load();
    for (;;) {
        Sleep(10);
        const DWORD now = GetTickCount();
        uint64_t slowest[kFeeds];
        bool any[kFeeds] = {};
        for (int f = 0; f < kFeeds; ++f) slowest[f] = ~0ull;
        for (Voice& t : g_voices) {
            if (!t.dec.load() || !t.cursor_set.load() || now - t.last_pump.load() > 1000) continue;
            const int f = t.feed.load();
            if (f < 0 || f >= kFeeds) continue;
            const uint64_t c = t.cursor.load();
            if (c < slowest[f]) slowest[f] = c;
            any[f] = true;
        }
        for (int f = 0; f < kFeeds; ++f) game_feed_set_reader(any[f] ? slowest[f] : 0, any[f], f);
        const DWORD lp = g_last_pump.load();
        if (!lp) continue;
        if (!stopped && now - lp > 1500) {
            stopped = true;
            g_log("native radio: Custom's voice stopped");
        } else if (stopped && now - lp < 500) {
            stopped = false;
            g_log("native radio: Custom's voice playing");
        }
        if (!stopped && now - last_sum > 60000) {
            const double secs = (now - last_sum) / 1000.0;
            last_sum = now;
            const uint64_t in = game_feed_written(), taken = g_frames_taken.load();
            const double in_rate = double(in - sum_in) / secs, taken_rate = double(taken - sum_taken) / secs;
            sum_in = in;
            sum_taken = taken;
            long long cushion = -1;
            for (Voice& t : g_voices)
                if (t.dec.load() && t.cursor_set.load() && now - t.last_pump.load() < 1000) {
                    const long long r = game_feed_reader_ahead(t.cursor.load(), t.feed.load());
                    if (cushion < 0 || r < cushion) cushion = r;
                }
            g_log("native radio: %.0f s of music played; music in %.1f/s, taken %.1f/s (%+.3f%%); cushion %.2f s, "
                  "rebuilt %u, waiting pumps %u; lowest game buffer %d bytes, short pumps %u, cushion used %u",
                  double(g_pump_bytes.load()) / 192000.0, in_rate, taken_rate,
                  in_rate > 0 ? (taken_rate - in_rate) * 100.0 / in_rate : 0.0, cushion / 48000.0, g_refills.exchange(0),
                  g_fill_pumps.exchange(0), g_pump_minfill.exchange(0x7FFFFFFF), g_pump_short.exchange(0),
                  g_pump_low.exchange(0));
            if (g_beat_on.load()) {
                static const char* const kPartName[4] = {"?", "calm", "normal", "wild"};
                const Beat b = game_feed_beat(double(game_feed_written()) - 24000.0);
                char tempo[32] = "no beat found";
                if (b.ok) snprintf(tempo, sizeof tempo, "%.1f beats per minute", b.bpm);
                g_log("club lights: your music now: %s, a %s part", tempo, kPartName[std::clamp(game_feed_part(), 0, 3)]);
            }
        }
    }
}

bool hook(uintptr_t rva, void* detour, void** orig, const char* name)
{
    void* t = g_base + rva;
    if (MH_CreateHook(t, detour, orig) == MH_OK && MH_EnableHook(t) == MH_OK) return true;
    g_log("native radio: could not hook the %s", name);
    return false;
}

} // namespace

bool real_station_break_begin(int i)
{
    g_break_grace = GetTickCount64() + 6000;
    if (i < 0 || i >= kStations) return false;
    if (g_step.load() >= 1) return true;   // fallback: the stations have their old tables, with the adverts, already
    Own& w = g_own[i];
    const uintptr_t c = wheel_native_station(i);
    if (!c || !w.table_orig_set || !w.table.load() || g_break.load() >= 0) return false;
    uint8_t* cs = reinterpret_cast<uint8_t*>(c);
    uint64_t cur = 0;
    memcpy(&cur, cs + 0x3B8, 8);
    if (cur != w.table.load()) return false;   // the game is just giving the station a new table
    if (!g_break_tbl[i]) {
        int categories = 0;
        g_break_tbl[i] = make_break_table(w, i, g_break_nodes[i], categories);
        if (!g_break_tbl[i]) { g_log("native radio: break: couldn't make station %d's break table", i); return false; }
        g_log("native radio: break: station %d's table with %d categories of station %08X's (%u entries)", i,
              categories, g_break_from, g_break_nodes[i]);
        if (!categories) { g_break_tbl[i] = nullptr; return false; }
    }
    g_break = i;
    p64(cs + 0x3B8, u(g_break_tbl[i]));
    const uint32_t buckets = kBuckets, nodes = g_break_nodes[i];
    memcpy(cs + 0x3C0, &buckets, 4);
    memcpy(cs + 0x3C8, &nodes, 4);
    if (w.bag_orig_set && w.bag.load()) memcpy(cs + 0x3D0, w.bag_orig, 0x18);   // the shared bag: every category's
    return true;
}

void real_station_break_end()
{
    g_break_grace = GetTickCount64() + 6000;   // the skip back to your song comes next
    const int i = g_break.exchange(-1);
    if (i < 0 || i >= kStations) return;
    Own& w = g_own[i];
    const uintptr_t c = wheel_native_station(i);
    if (!c) { g_break_tbl[i] = nullptr; return; }
    uint8_t* cs = reinterpret_cast<uint8_t*>(c);
    uint64_t cur = 0, bag = 0;
    memcpy(&cur, cs + 0x3B8, 8);
    if (g_break_tbl[i] && cur == u(g_break_tbl[i])) {
        p64(cs + 0x3B8, w.table.load());
        const uint32_t buckets = kBuckets, two = 2;
        memcpy(cs + 0x3C0, &buckets, 4);
        memcpy(cs + 0x3C8, &two, 4);
    } else {
        g_break_tbl[i] = nullptr;   // the game cleared the station meanwhile (it freed that table): made again next time
    }
    memcpy(&bag, cs + 0x3D0, 8);
    if (w.bag.load() && w.shared && bag == w.shared) {
        p64(cs + 0x3D0, w.bag.load());
        const uint32_t buckets = kBuckets, one = 1;
        memcpy(cs + 0x3D8, &buckets, 4);
        memcpy(cs + 0x3E0, &one, 4);
    }
}

std::atomic<bool> g_gave_up{false};
bool real_station_gave_up() { return g_gave_up.load(); }

void real_station_set_many(bool many) { g_many.store(many); }
void real_station_set_beat(bool on) { g_beat_on.store(on, std::memory_order_relaxed); }
void real_station_set_tuned(int station) { g_tuned.store(station, std::memory_order_relaxed); }

void real_station_set_feed(int station, int feed)
{
    if (station >= 0 && station < kStations && feed >= 0 && feed < kFeeds) g_station_feed[station] = feed;
}

void real_station_tick()
{
    if (g_enabled.load()) table_tick();
}

bool real_station_install(LogFn L)
{
    static bool done = false;   // set once the game is found: a version check or hook that fails is final
    if (done) return g_enabled.load();
    g_log = L;
    g_base = find_game_base();
    if (!g_base) { L("native radio: game not found yet"); return false; }
    done = true;
    g_gave_up = true;   // until it is on
    for (const Check& c : kChecks) {
        uint8_t cur[12];
        if (!rd(g_base + c.rva, cur, 12) || memcmp(cur, c.b, 12) != 0) {
            L("native radio: %s at game+%X is not what was expected (another game version?); off", c.name, unsigned(c.rva));
            return false;
        }
    }
    if (rq(g_base + kPlayerVtRva) != u(g_base + 0x807B80)) { L("native radio: track player class not as expected; off"); return false; }
    build_records();
    if (!g_rec || !build_song()) { L("native radio: out of memory; off"); return false; }
    if (!decoder_init()) { L("native radio: the decoder class is not as expected; off"); return false; }
    const MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) { L("native radio: hook library failed; off"); return false; }
    // The song and the decoder first: from here on a voice of song FF7E always plays your music.
    if (!hook(kCacheGetRva, (void*)&d_cache_get, (void**)&o_cache_get, "block cache") ||
        !hook(kVoiceStartRva, (void*)&d_voice, (void**)&o_voice, "voice start")) {
        L("native radio: off");
        return false;
    }
    // Then the records, the shuffle bag and the track start. If one fails, the game never meets Custom's records.
    if (!hook(kIdNameRva, (void*)&d_id_name, (void**)&o_id_name, "id lookup") ||
        !hook(kIdRefRva, (void*)&d_id_ref, (void**)&o_id_ref, "ref lookup") ||
        !hook(kRefRecRva, (void*)&d_ref_rec, (void**)&o_ref_rec, "record lookup") ||
        !hook(kIdRecRva, (void*)&d_id_rec, (void**)&o_id_rec, "record find") ||
        !hook(kBagCheckRva, (void*)&d_bag_check, (void**)&o_bag_check, "pick check") ||
        !hook(kTrackStartRva, (void*)&d_track_start, (void**)&o_track_start, "track start")) {
        L("native radio: Custom plays The Vault's song with your music instead");
        g_step = 2;
    }
    uint8_t beat[sizeof kBeatBytes];
    if (!rd(g_base + kBeatRva, beat, sizeof beat) || memcmp(beat, kBeatBytes, sizeof beat) != 0)
        L("club lights: the game's beat is not where expected; lights don't follow your music");
    else if (hook(kBeatRva, (void*)&d_beat, (void**)&o_beat, "beat"))
        L("club lights: ready (the game's lights and dancers can follow the beat of your music)");
    uint8_t update[sizeof kUpdateBytes], gate[sizeof kBeatGateGame];
    if (o_beat && rd(g_base + kUpdateRva, update, sizeof update) && memcmp(update, kUpdateBytes, sizeof update) == 0 &&
        rd(g_base + kBeatGateRva, gate, sizeof gate) && beat_gate_matches(gate) &&
        hook(kUpdateRva, (void*)&d_update, (void**)&o_update, "track update") &&
        replace_game_leaf(g_base + kBeatGateRva, kBeatGateCode, sizeof kBeatGateCode))
        L("club lights: dancers ready");
    else L("club lights: the game's dance checks are not as expected; people may not dance to your music");
    if (o_beat && hook_parts()) L("club lights: calm and wild parts ready");
    else L("club lights: the game's song parts are not as expected; lights may keep one show");
    std::thread(reader_thread).detach();
    g_gave_up = false;
    g_enabled = true;
    L("native radio: on (Custom is a station of its own: own track, song and decoder); %d native stations", kStations);
    return true;
}

} // namespace fm
