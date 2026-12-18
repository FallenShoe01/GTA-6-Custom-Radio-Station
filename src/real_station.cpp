// real_station.cpp  --  PROTOTYPE. Custom as a real station: no hidden song file underneath.
//
// Found in game_scarlett_master.exe (1.0.2.1), see real-station-research.md:
//   * A radio track player (vtable 0x61DA120, 0x3B0 bytes) creates its sound in 0x245BA80 through
//     0x149E6E0(radio entity, sound hash, &handle at player+0x340, params): a type-8 streaming sound that
//     plays a song file. The track ends by the station clock (player+0x70), not by the sound.
//   * A TV makes an external stream sound (type 0x21) instead: ref from 0x51FCD00(hash 0xEEA3A4FD),
//     0xF29110(owner, ref, &handle, params), then 0x1AD06B0(sound, ring buffer, 2, 48000). The game
//     plays whatever PCM is in that ring buffer (16-bit stereo, 48 kHz).
// This hooks 0x149E6E0 when it is called for Custom's track player and makes Custom's sound an external
// stream sound with a ring buffer the plugin fills with your music. Every other call goes through
// unchanged; if any step fails, Custom's call goes through unchanged too (today's method).

#include "real_station.hpp"
#include "game_audio.hpp"
#include "game_capture.hpp"
#include "wheel_inject.hpp"
#include "wheel_probe.hpp"

#include <windows.h>
#include <MinHook.h>
#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <string>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace fm {
namespace {

// ---- game 1.0.2.1 -----------------------------------------------------------------------
constexpr uintptr_t kCreateRva = 0x149E6E0;       // hooked
constexpr uintptr_t kPrepareRva = 0x8404B0;       // prepare and play (sound, wave slot or null, allow load, mode)
constexpr uintptr_t kPrepareRetRadio = 0x245BDC0; // its return address in the radio, right after the create
constexpr uintptr_t kClockRva = 0x245AEE0;
constexpr uintptr_t kRadioUpdateRva = 0x245D970;  // the radio's per-frame update (a job in the audio update; hooked, auto test)        // track player vtable [12]: per-frame clock check (hooked, auto test)
constexpr uintptr_t kCreateRetRva = 0x245BD6D;    // its return address inside 0x245BA80
constexpr uintptr_t kPlayerVtRva = 0x61DA120;
constexpr uintptr_t kCreateByRefRva = 0xF29110;
constexpr uintptr_t kRefLookupRva = 0x51FCD00;
constexpr uintptr_t kRefCheckRva = 0x5213EE0;
constexpr uintptr_t kRefTableRva = 0x9CE1DA8;     // qword, and the dword at +0xC
constexpr uintptr_t kResolveRva = 0x4DA31B0;
constexpr uintptr_t kFindChildRva = 0x5181870;
constexpr uintptr_t kAttachRva = 0x1AD06B0;
constexpr uintptr_t kRbWriteRva = 0x4E64F00;
constexpr uintptr_t kAllocAlignedRva = 0x4D9C140;
constexpr uintptr_t kAllocRva = 0x4F97130;
constexpr uintptr_t kRbCtorRva = 0x4EE9870;
constexpr uintptr_t kRbInitRva = 0x4EE9AE0;
constexpr uintptr_t kPlayRva = 0x4A7A60;          // play: request bit 1 (was wrongly called "stop" before)
constexpr uintptr_t kStopRva = 0x318010;          // stop (sound, release ms): request bit 2
constexpr uintptr_t kParamsInitRva = 0x52B3070;
constexpr uintptr_t kApplyReqRva = 0x520A870;
constexpr uintptr_t kLeafUpdateRva = 0x17050;      // type 17 sound vtable [14]: per-frame, hands its voice to the mixer
constexpr uintptr_t kVoiceStartRva = 0x7FC70;     // voice vtable (65F4F10): makes the voice's decoder ([voice+0x60])     // sound vtable [12]: applies the creation request (route at request+0x8C)
constexpr uintptr_t kFlagByteRva = 0x6D82750;      // the byte the TV and the radio put at params+0x391
constexpr uintptr_t kTvAttachRet1 = 0x1AD03E2, kTvAttachRet2 = 0x1AD0647;   // the TV's two attach calls
// The game's external stream sounds: the TV's, and the TV code's fallback. Tried in turn, one per new
// Custom sound (each retune), to find one that is heard.
constexpr uint32_t kStreamSoundHashes[2] = {0xEEA3A4FDu, 0x36E3A96Bu};
std::atomic<unsigned> g_try{0};
constexpr uint32_t kRbBytes = 96000;               // 0.5 s of 48 kHz stereo 16-bit
constexpr size_t kParamsBytes = 0x3D0;
constexpr size_t kStartOffsetAt = 0x2F0;           // params+0x30 (sub-struct) +0x2C0: start offset, ms
constexpr size_t kVolumeAt = 0x14C;                // float dB; the radio starts at -100 and fades in, the TV sets its volume

struct Check { uintptr_t rva; uint8_t b[12]; const char* name; };
const Check kChecks[] = {
    {kCreateRva, {0x41,0x56,0x56,0x57,0x53,0x48,0x83,0xEC,0x28,0x4C,0x8D,0x74}, "radio sound create"},
    {kCreateRetRva - 5, {0xE8,0x73,0x29,0x04,0xFF,0x48,0x89,0xD9,0xE8,0x3B,0x74,0x94}, "radio create call site"},
    {kCreateByRefRva, {0x56,0x57,0x48,0x83,0xEC,0x28,0x4D,0x85,0xC0,0x74,0x26,0x4C}, "sound create by ref"},
    {kRefLookupRva, {0x41,0x57,0x41,0x56,0x41,0x54,0x56,0x57,0x55,0x53,0x48,0x83}, "sound ref lookup"},
    {kRefCheckRva, {0x56,0x57,0x53,0x48,0x83,0xEC,0x30,0x48,0x89,0xCF,0x8B,0x49}, "sound ref check"},
    {kResolveRva, {0x44,0x0F,0xB6,0x41,0x06,0x44,0x89,0xC2,0x83,0xE2,0x0F,0x48}, "handle lookup"},
    {kFindChildRva, {0x41,0x57,0x41,0x56,0x56,0x57,0x53,0x48,0x83,0xEC,0x20,0x44}, "child sound lookup"},
    {kAttachRva, {0x41,0x56,0x56,0x57,0x53,0x48,0x83,0xEC,0x28,0x49,0x89,0xCE}, "ring buffer attach"},
    {kRbWriteRva, {0x56,0x57,0x55,0x53,0x48,0x83,0xEC,0x58,0x45,0x85,0xC0,0x0F}, "ring buffer write"},
    {kAllocAlignedRva, {0x48,0x89,0xC8,0x48,0x89,0xD1,0x48,0x89,0xC2,0xE9,0x12,0x00}, "allocator (aligned)"},
    {kAllocRva, {0xBA,0x10,0x00,0x00,0x00,0xE9,0x36,0x50,0xE0,0xFF,0xCC,0xCC}, "allocator"},
    {kRbCtorRva, {0x48,0x89,0xC8,0x48,0xC7,0x01,0x00,0x00,0x00,0x00,0xB9,0x7F}, "ring buffer constructor"},
    {kRbInitRva, {0x56,0x57,0x48,0x83,0xEC,0x28,0x8B,0x7C,0x24,0x60,0x4C,0x89}, "ring buffer init"},
    {kPlayRva, {0x56,0x48,0x83,0xEC,0x20,0x0F,0xB7,0xB1,0xD4,0x00,0x00,0x00}, "sound play"},
    {kStopRva, {0x56,0x57,0x48,0x83,0xEC,0x28,0x48,0x8B,0x05,0xFB,0x62,0x9D}, "sound stop"},
    {kPrepareRva, {0x41,0x56,0x56,0x57,0x53,0x48,0x83,0xEC,0x28,0x44,0x89,0xCE}, "prepare and play"},
    {kRadioUpdateRva, {0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x55,0x53}, "radio update"},
    {kClockRva, {0x56,0x48,0x83,0xEC,0x20,0x48,0x89,0xCE,0x48,0x8B,0x41,0x78}, "track player clock"},
    {kParamsInitRva, {0x56,0x57,0x48,0x83,0xEC,0x28,0xC5,0xFA,0x10,0x0D,0x5A,0x3E}, "sound settings init"},
    {kApplyReqRva, {0x56,0x57,0x55,0x53,0x48,0x83,0xEC,0x28,0xF6,0x82,0x8F,0x00}, "sound request apply"},
    {kVoiceStartRva, {0x56,0x57,0x55,0x53,0x48,0x83,0xEC,0x68,0x8B,0x81,0x14,0x01}, "voice start"},
    {0x1488D00, {0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x55,0x53}, "block request"},
    {0x6EF0, {0x41,0x56,0x56,0x57,0x55,0x53,0x48,0x83,0xEC,0x60,0x48,0x8B}, "block submit"},
    {0x11CA840, {0x41,0x57,0x41,0x56,0x56,0x57,0x53,0x48,0x83,0xEC,0x30,0x48}, "block cache get"},
    {0x245AEE0, {0x56,0x48,0x83,0xEC,0x20,0x48,0x89,0xCE,0x48,0x8B,0x41,0x78}, "track end check"},
    {0x245BA80, {0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x55,0x53}, "track start"},
    {0x4DD3330, {0x56,0x48,0x83,0xEC,0x30,0x48,0x89,0xD6,0x48,0x8D,0x54,0x24}, "sound name lookup"},
    {0x8404B0, {0x41,0x56,0x56,0x57,0x53,0x48,0x83,0xEC,0x28,0x44,0x89,0xCE}, "sound prepare"},
    {0x4E7E150, {0x56,0x48,0x83,0xEC,0x40,0x44,0x88,0x4C,0x24,0x28,0x44,0x89}, "record find by id"},
    {0x4E66290, {0x56,0x57,0x48,0x83,0xEC,0x28,0x83,0xF9,0xFD,0x77,0x2C,0xB8}, "id to ref"},
    {0x4DD3390, {0x8D,0x42,0x02,0x83,0xF8,0x03,0x73,0x03,0x31,0xC0,0xC3,0x0F}, "record lookup"},
    {kLeafUpdateRva, {0x41,0x57,0x41,0x56,0x41,0x54,0x56,0x57,0x55,0x53,0x48,0x83}, "leaf sound update"},
    {0x513D130, {0x44,0x0F,0xB6,0x51,0x7E,0x4C,0x8B,0x05,0x64,0x69,0xA3,0x05}, "sound slot value"},
    {kTvAttachRet1 - 5, {0xE8,0xCE,0x02,0x00,0x00,0x41,0x80,0x64,0x24,0x3C,0xFD,0x48}, "TV attach call 1"},
    {kTvAttachRet2 - 5, {0xE8,0x69,0x00,0x00,0x00,0x80,0xA6,0x54,0x01,0x00,0x00,0xFD}, "TV attach call 2"},
};

using CreateFn = void*(__fastcall*)(void* entity, uint32_t hash, void* handle_at, void* params);
using CreateByRefFn = bool(__fastcall*)(void* owner, uint64_t ref, void* handle_at, void* params);
using RefLookupFn = void*(__fastcall*)(uint64_t table, uint32_t n, uint64_t* out, uint32_t hash);
using RefCheckFn = void*(__fastcall*)(const uint64_t* ref, uint64_t* out);   // writes 8 bytes
using ResolveFn = void*(__fastcall*)(const void* handle);
using FindChildFn = void*(__fastcall*)(void* sound, uint32_t type, bool deep);
using AttachFn = bool(__fastcall*)(void* sound, void* rb, uint32_t channels, uint32_t rate);
using RbWriteFn = uint32_t(__fastcall*)(void* rb, const void* data, uint32_t bytes, uint32_t a, uint8_t b);
using AllocAlignedFn = void*(__fastcall*)(uint64_t align, uint64_t size);
using AllocFn = void*(__fastcall*)(uint64_t size);
using RbCtorFn = void*(__fastcall*)(void* rb);
using RbInitFn = void(__fastcall*)(void* rb, void* buf, uint32_t size, uint8_t owns, uint32_t e);
using StopFn = void(__fastcall*)(void* sound, uint32_t release_ms);
using PlayFn = void(__fastcall*)(void* sound);
using ParamsInitFn = void(__fastcall*)(void* params);
AttachFn o_attach = nullptr;

LogFn g_log = nullptr;
uint8_t* g_base = nullptr;
CreateFn o_create = nullptr;
std::atomic<bool> g_enabled{false};
bool g_long_show = false;
bool g_full_volume = false;   // real_station_volume=1: start the sound at 0 dB instead of the radio's -100 dB
constexpr bool kLinkProbe = true;    // slot probe build: Custom plays the normal way
constexpr bool kMixProbe = false;
constexpr bool kSlotProbe = false;
constexpr bool kOwnDecoder = true;
constexpr bool kOwnTone = false;
constexpr bool kLookupTrace = false;
constexpr bool kTrackTrace = false; // probe track2: watch The Vault's track list ids from game start; each lookup (function, id, caller) logged once, records dumped // probe: log every record lookup of Custom's ids/refs and who called it
constexpr bool kTrackProbe = false;
constexpr bool kLeftProbe = true;   // probe leftovers1: what ids 002000B2 / 0012B423 / 0012B424 are; Custom's second table (+0x3D0) over time  // probe: dump Custom's track table (station +0x3B8: buckets, nodes, values, entries)
constexpr bool kOwnSongRecords = false;  // own_song1: a copied sound record in a plugin chunk -> creation failed, then a crash
constexpr bool kOwnRec = true;      // own_rec1: Custom's track gets the plugin's own sound record (id, ref and record answered by the lookup hooks)
constexpr bool kOwnSong = true;     // prototype: Custom plays its own song (own sound record, song number and header), not The Vault's
constexpr bool kRecordProbe = false; // probe: follow Custom's track record through the game's metadata (where does asset F8D come from)
constexpr bool kHeaderProbe = true; // probe: log the song's header block (block -1); once it has loaded, the plugin answers it from its own copy
constexpr bool kOwnBlocks = true;    // clean-up: the plugin answers the block reads of Custom's song (no disk read)
constexpr bool kFastEnd = false;    // test: Custom's song jumps to 90 s before its end (track end + song end within minutes)
constexpr bool kKeepTrack = false;   // off: the end check runs only after the voice has ended; blocking it left Custom silent (fastend2)    // clean-up: Custom's track never ends (no song change every 84 minutes)     // own decoder plays the test beep instead of your music   // test: Custom's song voice gets the plugin's decoder pump (test tone)    // option 2: read Custom's wave slot (block loader) details
constexpr bool kMonoTest = false;   // mix3: our stream attached as mono   // compare our stream's leaf with a song's leaf on the radio route
thread_local int t_f8d = -1, t_f8e = -1;
thread_local bool t_ours = false;   // inside our own test sound's create

template <class F> F fn(uintptr_t rva) { return reinterpret_cast<F>(g_base + rva); }

bool rd(const void* a, void* out, size_t n)
{
    __try { memcpy(out, a, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
uint64_t rq(const void* a) { uint64_t v = 0; rd(a, &v, 8); return v; }

int sound_type(const void* s)
{
    uint64_t meta = 0;
    uint8_t t = 0;
    if (!s || !rd(static_cast<const uint8_t*>(s) + 0x18, &meta, 8) || meta < 0x10000 ||
        !rd(reinterpret_cast<const void*>(meta), &t, 1))
        return -1;
    return t;
}

// ---- Custom's track players and their ring buffers --------------------------------------

struct Feed {
    uint8_t* player = nullptr;     // the track player (one per radio playing Custom)
    void* rb = nullptr;            // the game's ring buffer object; we keep one reference forever
    uint64_t cursor = 0;           // position in the music ring
    bool cursor_set = false;
    uint64_t sound_handle = 0;     // copy of the current handle (to tell if it's still alive)
    DWORD last_accept = 0;         // last time the game took music from it
    // for the log
    uint64_t frames_total = 0, frames_window = 0;
    uint32_t dry = 0, full = 0, sounds = 0;
    uint64_t read_window = 0;
    int32_t last_fill = 0;
    void* s21 = nullptr;           // the stream part of the current sound (for the dumps)
    DWORD created_ms = 0;
    bool dumped1 = false, dumped5 = false, dumped30 = false;
};
std::mutex g_mx;
std::vector<Feed> g_feeds;

// TV test: a TV's stream sound gets our ring buffer with a 440 Hz tone. Heard: buffer, format and writer
// are right, and only how Custom's sound is made is wrong.
struct TvFeed { void* rb; double phase; uint64_t frames; };
std::vector<TvFeed> g_tv;   // under g_mx
constexpr bool kTvTone = false;   // proven in prototype 4; off so TVs sound normal

// The game's per-sound settings record (where 0x4A7AD0 puts the creation settings): pool
// [0xAB73AA0] + bucket (sound+0x7E) * 0x8AD0, record list at +0x8AC0, slot sound+0xD4, size [0xAB73A8C].
constexpr size_t kRecordBytes = 0x660;
void* record_of(const void* s)
{
    if (!s) return nullptr;
    uint8_t bucket = 0;
    uint16_t slot = 0xFFFF;
    if (!rd(static_cast<const uint8_t*>(s) + 0x7E, &bucket, 1) || !rd(static_cast<const uint8_t*>(s) + 0xD4, &slot, 2) ||
        slot == 0xFFFF)
        return nullptr;
    const uint64_t pool = rq(g_base + 0xAB73AA0);
    uint32_t size = 0;
    rd(g_base + 0xAB73A8C, &size, 4);
    if (!pool || !size) return nullptr;
    const uint64_t list = rq(reinterpret_cast<void*>(pool + bucket * 0x8AD0ull + 0x8AC0));
    return list ? reinterpret_cast<void*>(list + uint64_t(slot) * size) : nullptr;
}
// A few normal radio songs, to dump their records again a while after they start.
struct SongWatch { void* handle_at; DWORD created_ms; int n; bool done; };
std::vector<SongWatch> g_songs;   // under g_mx

// ---- AUTO TEST (research build) --------------------------------------------------------
// While you sit in a car on Custom, the plugin makes test sounds by itself (one change each), plays a
// beeping two-tone in a known on/off pattern into them, records the game's own output and checks if the
// pattern is in it. Custom's own music is not fed meanwhile, so only the test sounds can be heard.
constexpr bool kAutoTest = false;   // link probe build: Custom plays the normal way
constexpr bool kAtRun = true;
constexpr bool kListenOnly = false;
constexpr bool kFlagTest = false;
constexpr bool kRouteTest = true;    // our beeps on each station route while a normal station plays     // route flags test: the radio's settings with request bytes +8D/+8E forced   // runs from the radio's own per-frame update (the audio job), not the plugin tick
std::atomic<int> g_stack_logs{0};
void log_stack(const char* what)
{
    if (g_stack_logs.fetch_add(1) >= 12) return;
    void* frames[24] = {};
    const USHORT n = RtlCaptureStackBackTrace(1, 24, frames, nullptr);
    char line[700];
    int k = std::snprintf(line, sizeof line, "thread: %s on thread %lu, callers:", what, GetCurrentThreadId());
    for (USHORT i = 0; i < n && k < int(sizeof line) - 24; ++i) {
        const uintptr_t a = uintptr_t(frames[i]);
        const uintptr_t b = uintptr_t(g_base);
        if (a >= b && a < b + 0x10000000)
            k += std::snprintf(line + k, sizeof line - k, " game+%llX", (unsigned long long)(a - b));
        else
            k += std::snprintf(line + k, sizeof line - k, " %p", frames[i]);
    }
    g_log("%s", line);
}
constexpr int kAtCount = 14, kAtCycles = 3;
constexpr uint32_t kAtSlotFrames = 12000;          // 250 ms per on/off slot
constexpr uint32_t kAtPattern = 0xB4E29D17u;       // slot n is on when bit (n % 32) is set
struct AutoTest {
    // game thread only
    bool have_base = false;
    alignas(16) uint8_t base[0x3D0];   // Custom's radio settings, from its last sound
    void* entity = nullptr;
    uint8_t* player = nullptr;
    void* radio_slot = nullptr;   // the wave slot the radio prepares Custom's sound with
    DWORD base_ms = 0;
    int idx = 0, cycle = 0, phase = 0;   // phase 0 idle, 1 playing, 2 gap
    double t0 = 0, last_stop = 0;
    int stops = 0, leftovers = 0;
    bool warm = false;
    int hold = 0;
    double result = 0, lag = 0, ratio = 0;
    void* sound = nullptr;
    uint64_t handle = 0;
    bool done = false, announced = false;
    double r_sum[kAtCount] = {}, best[kAtCount] = {};
    int heard[kAtCount] = {};
    // shared with the writer (under g_mx)
    void* rb = nullptr;
    bool active = false;
    uint64_t frames = 0;
    std::vector<double> slot_ms;
    bool wrote = false;
    int32_t last_fill = 0;
    uint64_t read_bytes = 0;
    double first_read_ms = 0;   // when the game first read the test buffer (0: not yet)
    // game thread
    double last_status = 0;
    std::vector<uint64_t> old_handles;   // test sounds that would not stop yet   // estimated play time of each slot's first frame
};
AutoTest g_at;
const char* const kAtNames[kAtCount] = {
    "control A: fresh settings as a TV makes them (should be heard)",
    "control B: the radio's settings as they are (silent so far)",
    "radio settings, mode (+308..+328) back to default",
    "radio settings, group (+391) FF: the game picks one",
    "radio settings, +396 bit 10 cleared (sound +7F like a radio song: 02)",
    "radio settings, sound +7F set to 02 after creation (as a radio song)",
    "radio settings, sound +78 set to 0A after creation (as a radio song)",
    "radio settings, sound +7F = 02 and +78 = 0A after creation",
    "radio settings, routing hash list cleared",
    "radio settings, station index (+384) FFFF",
    "radio settings, player pointer (+398) cleared",
    "radio settings, +396 flags back to default (90)",
    "radio settings, prepared with the radio's wave slot (as Custom's own sound is)",
    "fresh TV settings, prepared with the radio's wave slot",
};
using PrepareFn = int(__fastcall*)(void* sound, void* slot, uint8_t allow_load, uint32_t mode);
PrepareFn o_prepare = nullptr;
std::atomic<int> g_prep_logs{0};
int __fastcall d_prepare(void* sound, void* slot, uint8_t allow_load, uint32_t mode)
{
    const int r = o_prepare(sound, slot, allow_load, mode);
    if (uintptr_t(_ReturnAddress()) == uintptr_t(g_base + kPrepareRetRadio)) {
        const int t = sound_type(sound);
        if (t == 0x21) {
            g_at.radio_slot = slot;
            g_log("real station: the radio prepared Custom's stream sound %p with wave slot %p (load %u, mode %u): "
                  "result %d", sound, slot, allow_load, mode, r);
        } else if (g_prep_logs.fetch_add(1) < 6) {
            g_log("real station: the radio prepared a song sound %p (type %d) with wave slot %p: result %d", sound, t,
                  slot, r);
        }
    }
    return r;
}
bool g_tv_test = true;
void dump_sound(const char* when, Feed& f);

void dump_bytes(const char* tag, const void* p, size_t n)
{
    uint8_t b[0x700];
    if (n > sizeof b) n = sizeof b;
    if (!p || !rd(p, b, n)) { g_log("real station: %s %p unreadable", tag, p); return; }
    g_log("real station: %s at %p", tag, p);
    for (size_t o = 0; o < n; o += 32) {
        char line[220];
        int k = std::snprintf(line, sizeof line, "real station: %s +%03zX:", tag, o);
        for (size_t i = o; i < o + 32 && i < n; i += 4) {
            uint32_t d = 0;
            memcpy(&d, b + i, (n - i) < 4 ? (n - i) : 4);
            k += std::snprintf(line + k, sizeof line - k, " %08X", d);
        }
        g_log("%s", line);
    }
}

void* new_ring_buffer()
{
    void* buf = fn<AllocAlignedFn>(kAllocAlignedRva)(0x10, kRbBytes);
    if (!buf) return nullptr;
    memset(buf, 0, kRbBytes);
    void* rb = fn<AllocFn>(kAllocRva)(0x60);
    if (!rb) return nullptr;
    fn<RbCtorFn>(kRbCtorRva)(rb);
    *reinterpret_cast<int32_t*>(static_cast<uint8_t*>(rb) + 0x58) = 1;   // our own reference, never given back
    fn<RbInitFn>(kRbInitRva)(rb, buf, kRbBytes, 1, 1);
    return rb;
}

std::atomic<int> g_diag{0};

// Custom's player? Its station slot (+0x78) points at the station; Custom's is the wheel's clone.
bool is_custom(uint8_t* player, const char** how)
{
    const uint64_t slot = rq(player + 0x78);
    const uint64_t station = slot ? rq(reinterpret_cast<void*>(slot)) : 0;
    const uintptr_t clone = wheel_clone();
    if (clone && station == clone) { *how = "station"; return true; }
    double len = 0;
    rd(player + 0x350, &len, 8);
    if (g_long_show && std::fabs(len - 5014.08) < 0.5) { *how = "show length"; return true; }
    return false;
}

void log_player(const char* what, uint8_t* player, uint32_t hash)
{
    const uint64_t slot = rq(player + 0x78);
    const uint64_t station = slot ? rq(reinterpret_cast<void*>(slot)) : 0;
    uint16_t idx = 0;
    if (slot) rd(reinterpret_cast<uint8_t*>(slot) + 8, &idx, 2);
    double len = 0, start = 0, end = 0;
    rd(player + 0x350, &len, 8);
    rd(player + 0x80, &start, 8);
    rd(player + 0x70, &end, 8);
    g_log("real station: %s player %p hash %08X, slot %llX station %llX (index %u, Custom %llX), length %.2f, "
          "start %.3f end %.3f",
          what, player, hash, (unsigned long long)slot, (unsigned long long)station, idx,
          (unsigned long long)wheel_clone(), len, start, end);
}

// Make Custom's sound an external stream sound. False: nothing was changed (the caller goes the normal way).
bool make_stream(void* entity, uint8_t* player, void* handle_at, void* params)
{
    const uint64_t table = rq(g_base + kRefTableRva);
    uint32_t n = 0;
    rd(g_base + kRefTableRva + 0xC, &n, 4);
    uint64_t ref = 0;
    const uint32_t kStreamSoundHash = kStreamSoundHashes[0];
    // Prototype 6: only resetting +384..+38C and +391..+397 together made it audible (still not in the
    // car). The stream path (0x4674D0) copies each of these into the sound's request; one at a time now.
    // Route probe: odd tune-ins keep the radio's route (expected silent), even ones reset +394 (heard, 2D).
    const unsigned variant = kMixProbe ? 0u : ((g_try.fetch_add(1) % 2) ? 6u : 0u);
    fn<RefLookupFn>(kRefLookupRva)(table, n, &ref, kStreamSoundHash);
    g_log("real station: trying stream sound %08X (ref %llX)", kStreamSoundHash, (unsigned long long)ref);
    uint64_t ok = 0;
    fn<RefCheckFn>(kRefCheckRva)(&ref, &ok);
    if (!ref || uint32_t(ok) - 1u > 0xFFFFFFFCu) {   // as the TV: valid when 1..0xFFFFFFFD
        g_log("real station: the stream sound %08X is not known to the game (ref %llX, check %llX)", kStreamSoundHash,
              (unsigned long long)ref, (unsigned long long)ok);
        return false;
    }
    alignas(16) uint8_t p[kParamsBytes];
    alignas(16) uint8_t def[kParamsBytes];   // the defaults, as the TV starts from
    memset(def, 0, sizeof def);
    fn<ParamsInitFn>(kParamsInitRva)(def);
    memcpy(p, params, kParamsBytes);
    const auto put_back = [&](size_t from, size_t to) { memcpy(p + from, def + from, to - from); };
    static const char* const kNames[] = {"nothing changed (radio route kept, expected silent)",
                                         "+384 word (station index) back to default",
                                         "+386..+388 back to default",
                                         "+388 float back to default",
                                         "+391 byte (sound group) back to default",
                                         "+392..+394 bytes back to default",
                                         "+394 byte back to default",
                                         "+395 byte back to default",
                                         "+396 byte (flags) back to default"};
    switch (variant) {
    case 1: put_back(0x384, 0x386); break;
    case 2: put_back(0x386, 0x388); break;
    case 3: put_back(0x388, 0x38C); break;
    case 4: put_back(0x391, 0x392); break;
    case 5: put_back(0x392, 0x394); break;
    case 6: put_back(0x394, 0x395); break;
    case 7: put_back(0x395, 0x396); break;
    case 8: put_back(0x396, 0x397); break;
    }
    {
        char a[80], b[80];
        int ka = 0, kb = 0;
        for (size_t o = 0x384; o < 0x398; ++o) {
            ka += std::snprintf(a + ka, sizeof a - ka, "%02X", static_cast<uint8_t*>(params)[o]);
            kb += std::snprintf(b + kb, sizeof b - kb, "%02X", def[o]);
        }
        g_log("real station: +384..+397 radio %s, default %s", a, b);
    }
    uint32_t hashes[10] = {};
    int32_t nh = 0;
    memcpy(&nh, static_cast<uint8_t*>(params) + 0x36C, 4);
    if (nh > 0 && nh <= 10) memcpy(hashes, static_cast<uint8_t*>(params) + 0x344, nh * 4);
    g_log("real station: tune-in variant %u: radio settings with %s (routing hashes %d: %08X %08X %08X, mode %u)",
          variant, kNames[variant], nh, hashes[0], hashes[1], hashes[2],
          *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(params) + 0x308));
    int32_t offset_ms = 0;
    memcpy(&offset_ms, p + kStartOffsetAt, 4);
    memset(p + kStartOffsetAt, 0, 4);
    float start_db = 0;
    memcpy(&start_db, p + kVolumeAt, 4);
    if (g_full_volume) { const float zero = 0.0f; memcpy(p + kVolumeAt, &zero, 4); }
    const uint8_t flags397 = p[0x397];
    p[0x397] |= 8;   // as the TV sets for its stream sound
    t_ours = true;
    const bool made = fn<CreateByRefFn>(kCreateByRefRva)(entity, ref, handle_at, p);
    t_ours = false;
    void* s = fn<ResolveFn>(kResolveRva)(handle_at);
    if (!made || !s) {
        g_log("real station: the game did not create the stream sound (made %d, sound %p)", made ? 1 : 0, s);
        return false;
    }
    const int top_type = sound_type(s);
    void* s21 = top_type == 0x21 ? s : fn<FindChildFn>(kFindChildRva)(s, 0x21, true);
    if (!s21) {
        g_log("real station: the new sound (type %d) has no stream part; stopping it", top_type);
        fn<StopFn>(kStopRva)(s, 0);
        return false;
    }
    std::lock_guard<std::mutex> lk(g_mx);
    Feed* f = nullptr;
    for (Feed& x : g_feeds) if (x.player == player) f = &x;
    if (!f) {
        void* rb = new_ring_buffer();
        if (!rb) {
            g_log("real station: no memory for a ring buffer; stopping the sound");
            fn<StopFn>(kStopRva)(s, 0);
            return false;
        }
        g_feeds.push_back(Feed{});
        f = &g_feeds.back();
        f->player = player;
        f->rb = rb;
    }
    // mix3: mono test (radio songs are split into mono leaves). The stereo music is read as mono, so it plays
    // too fast and choppy: only whether it is heard matters.
    const bool attached = fn<AttachFn>(kAttachRva)(s21, f->rb, kMonoTest ? 1 : 2, 48000);
    if (!attached) {
        g_log("real station: could not attach the ring buffer; stopping the sound");
        fn<StopFn>(kStopRva)(s, 0);
        return false;
    }
    memcpy(&f->sound_handle, handle_at, 8);
    f->last_accept = GetTickCount();
    ++f->sounds;
    f->s21 = s21;
    f->created_ms = GetTickCount();
    f->dumped1 = f->dumped5 = f->dumped30 = false;
    f->last_fill = 0;
    g_log("real station: settings flags +397 were %02X (now %02X)", flags397, flags397 | 8);
    dump_sound("new", *f);
    dump_bytes("record new", record_of(f->s21), kRecordBytes);
    dump_bytes("stream meta", reinterpret_cast<void*>(rq(static_cast<uint8_t*>(s) + 0x18)), 0x100);
    dump_bytes("custom params", params, kParamsBytes);
    int32_t refs = 0;
    rd(static_cast<uint8_t*>(f->rb) + 0x58, &refs, 4);
    g_log("real station: Custom's sound #%u is a stream: sound %p (type %d), stream part %p, ring buffer %p "
          "(refs %d), start offset dropped %d ms, start volume %.1f dB%s",
          f->sounds, s, top_type, s21, f->rb, refs, offset_ms, start_db, g_full_volume ? " (set to 0 dB)" : "");
    return true;
}

void* new_ring_buffer();
bool __fastcall d_attach(void* sound, void* rb, uint32_t channels, uint32_t rate)
{
    if (!kTvTone) return o_attach(sound, rb, channels, rate);
    const uintptr_t ret = uintptr_t(_ReturnAddress());
    if (!g_tv_test || (ret != uintptr_t(g_base + kTvAttachRet1) && ret != uintptr_t(g_base + kTvAttachRet2)))
        return o_attach(sound, rb, channels, rate);
    void* mine = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        if (g_tv.size() < 16) {
            mine = new_ring_buffer();
            if (mine) g_tv.push_back(TvFeed{mine, 0.0, 0});
        }
    }
    g_log("real station: TV test: a TV's stream sound %p (%u ch, %u Hz) gets %s", sound, channels, rate,
          mine ? "our 440 Hz tone buffer" : "its own buffer (test limit reached)");
    return o_attach(sound, mine ? mine : rb, mine ? 2 : channels, mine ? 48000 : rate);
}

// ---- LINK PROBE: from Custom's song sound to its decoder stream ------------------------
std::atomic<int> g_custom_route{-1};
std::atomic<DWORD> g_custom_route_ms{0};
std::mutex g_lmx;
std::vector<void*> g_custom_leaves;   // type 17 sounds on Custom's route (under g_lmx)
std::vector<void*> g_custom_tops;
// Custom's song ids (song sound+0x7C = voice+0x68 = wave slot index); stored as id+1, 0 = empty
std::atomic<uint32_t> g_cid[8];
std::atomic<uint32_t> g_cid_n{0};
void note_cid(uint32_t id, const char* how)
{
    if (id >= 0xFFFF) return;
    for (auto& x : g_cid)
        if (x.load() == id + 1) return;
    g_cid[g_cid_n.fetch_add(1) & 7] = id + 1;
    g_log("slot: Custom song id %04X (from %s)", id, how);
}
bool is_cid(uint32_t id)
{
    for (auto& x : g_cid)
        if (x.load(std::memory_order_relaxed) == id + 1) return true;
    return false;
}     // Custom's song sounds (under g_lmx)

void* __fastcall d_create(void* entity, uint32_t hash, void* handle_at, void* params)
{
    if (!g_enabled.load() || uintptr_t(_ReturnAddress()) != uintptr_t(g_base + kCreateRetRva))
        return o_create(entity, hash, handle_at, params);
    uint8_t* player = static_cast<uint8_t*>(handle_at) - 0x340;
    const bool second = rq(player) != uint64_t(uintptr_t(g_base + kPlayerVtRva));
    if (second) player = static_cast<uint8_t*>(handle_at) - 0x348;
    if (rq(player) != uint64_t(uintptr_t(g_base + kPlayerVtRva))) return o_create(entity, hash, handle_at, params);
    const char* how = nullptr;
    const bool custom = is_custom(player, &how);
    log_stack(custom ? "radio creates Custom's sound" : "radio creates a song sound");
    if (!custom) {
        const int n = g_diag.fetch_add(1);
        if (n < 30) log_player("not Custom:", player, hash);
        if (n < 400) {
            const uint64_t slot = rq(player + 0x78);
            uint16_t idx = 0;
            if (slot) rd(reinterpret_cast<uint8_t*>(slot) + 8, &idx, 2);
            g_log("real station: song for station index %u on route %02X (+395 %02X)", idx,
                  static_cast<uint8_t*>(params)[0x394], static_cast<uint8_t*>(params)[0x395]);
        }
        void* r = o_create(entity, hash, handle_at, params);
        if (n < 3) {   // a normal radio song's sound and description, to compare with Custom's stream
            void* s = fn<ResolveFn>(kResolveRva)(handle_at);
            char tag[48];
            std::snprintf(tag, sizeof tag, "radio song %d", n + 1);
            dump_bytes(tag, s, 0x120);
            std::snprintf(tag, sizeof tag, "radio song %d meta", n + 1);
            dump_bytes(tag, s ? reinterpret_cast<void*>(rq(static_cast<uint8_t*>(s) + 0x18)) : nullptr, 0x100);
            std::snprintf(tag, sizeof tag, "radio song %d params", n + 1);
            dump_bytes(tag, params, kParamsBytes);
            std::snprintf(tag, sizeof tag, "radio song %d record", n + 1);
            dump_bytes(tag, record_of(s), kRecordBytes);
            std::lock_guard<std::mutex> lk(g_mx);
            g_songs.push_back({handle_at, GetTickCount(), n + 1, false});
        }
        return r;
    }
    log_player(second ? "Custom (second sound):" : "Custom:", player, hash);
    if (second) {
        g_log("real station: Custom's second sound is left to the game (found by %s)", how);
        return o_create(entity, hash, handle_at, params);
    }
    g_log("real station: found Custom's player by %s", how);
    if (kAutoTest) {
        memcpy(g_at.base, params, kParamsBytes);
        g_at.entity = entity;
        g_at.player = player;
        if (!g_at.have_base) g_at.base_ms = GetTickCount();
        g_at.have_base = true;
    }
    if (kLinkProbe) {   // Custom's song is made the normal way; only its pieces are noted
        void* r = o_create(entity, hash, handle_at, params);
        void* top = fn<ResolveFn>(kResolveRva)(handle_at);
        g_custom_route = static_cast<uint8_t*>(params)[0x394] & 0x7F;
        g_custom_route_ms = GetTickCount();
        {
            std::lock_guard<std::mutex> lk(g_lmx);
            g_custom_tops.push_back(top);
            if (g_custom_tops.size() > 32) g_custom_tops.erase(g_custom_tops.begin());
        }
        g_log("link: Custom's song sound %p (type %d) on route %02X", top, sound_type(top), g_custom_route.load());
        if (kSlotProbe && top) {
            uint16_t id = 0xFFFF;
            rd(static_cast<uint8_t*>(top) + 0x7C, &id, 2);
            note_cid(id, "Custom's song sound");
        }
        return r;
    }
    if (make_stream(entity, player, handle_at, params)) return nullptr;
    g_log("real station: falling back to the hidden song for this one");
    return o_create(entity, hash, handle_at, params);
}

// ---- the writer: your music into each ring buffer ---------------------------------------

// The game's ring buffer: one section here (init with 1), described at [rb+0x38] as
// { read pos, write pos, fill (bytes), base }. Writes raise the fill, the game's reads lower it; the
// write itself never refuses (it wraps), so the fill is what tells how much the game has left.
struct Section { uint32_t read, write; int32_t fill; uint32_t base; };
bool section(void* rb, Section* out)
{
    const uint64_t arr = rq(static_cast<uint8_t*>(rb) + 0x38);
    return arr && rd(reinterpret_cast<void*>(arr), out, sizeof *out);
}

void dump_sound(const char* when, Feed& f)
{
    uint8_t b[0x120];
    if (!f.s21 || !rd(f.s21, b, sizeof b)) { g_log("real station: sound %p unreadable (%s)", f.s21, when); return; }
    for (size_t o = 0; o < sizeof b; o += 32) {
        char line[200];
        int k = std::snprintf(line, sizeof line, "real station: sound %s +%03zX:", when, o);
        for (size_t i = o; i < o + 32; i += 4) {
            uint32_t d;
            memcpy(&d, b + i, 4);
            k += std::snprintf(line + k, sizeof line - k, " %08X", d);
        }
        g_log("%s", line);
    }
}

constexpr int32_t kTargetFill = 14400 * 4;   // keep 0.3 s in the game's buffer

void own_readers(uint64_t* slowest, bool* any);
void writer()
{
    std::vector<int16_t> pcm(4800 * 2);
    DWORD last_log = GetTickCount();
    for (;;) {
        Sleep(5);
        const DWORD now = GetTickCount();
        std::lock_guard<std::mutex> lk(g_mx);
        uint64_t slowest = ~0ull;
        bool any = false;
        if (kAutoTest && g_at.active && g_at.rb) {   // the test pattern
            Section sec{};
            if (section(g_at.rb, &sec)) {
                if (g_at.wrote && sec.fill < g_at.last_fill) {
                    g_at.read_bytes += uint64_t(g_at.last_fill - sec.fill);
                    if (g_at.first_read_ms <= 0) g_at.first_read_ms = gcap_now_ms();
                }
                const int32_t want = kTargetFill - sec.fill;
                if (want >= 4) {
                    size_t frames = size_t(want / 4);
                    if (frames > 4800) frames = 4800;
                    const double now_ms = gcap_now_ms();
                    for (size_t i = 0; i < frames; ++i) {
                        const uint64_t n = g_at.frames + i;
                        const uint64_t slot = n / kAtSlotFrames;
                        if (n % kAtSlotFrames == 0) {
                            if (g_at.slot_ms.size() <= slot) g_at.slot_ms.resize(size_t(slot) + 1, 0.0);
                            g_at.slot_ms[size_t(slot)] = now_ms + (sec.fill / 4 + double(i)) / 48.0;
                        }
                        const bool on = (kAtPattern >> (slot % 32)) & 1;
                        const double t = double(n) / 48000.0;
                        const int16_t v = on ? int16_t(5000.0 * std::sin(6.28318530717959 * 440.0 * t) +
                                                       4000.0 * std::sin(6.28318530717959 * 1320.0 * t))
                                             : int16_t(0);
                        pcm[i * 2] = pcm[i * 2 + 1] = v;
                    }
                    fn<RbWriteFn>(kRbWriteRva)(g_at.rb, pcm.data(), uint32_t(frames * 4), 0, 1);
                    g_at.frames += frames;
                    g_at.wrote = true;
                }
                Section after{};
                g_at.last_fill = section(g_at.rb, &after) ? after.fill : sec.fill;
            }
        }
        for (Feed& f : g_feeds) {
            if (kAutoTest) break;   // Custom's own music is not fed during the auto test
            const bool alive = fn<ResolveFn>(kResolveRva)(&f.sound_handle) != nullptr;
            if (!alive) continue;
            any = true;
            if (!f.cursor_set) { f.cursor = game_feed_reader_start(48000 * 35 / 100); f.cursor_set = true; }
            if (f.cursor < slowest) slowest = f.cursor;
            Section sec{};
            if (!section(f.rb, &sec)) continue;
            if (sec.fill < f.last_fill) f.read_window += uint64_t(f.last_fill - sec.fill);   // the game read this much
            const int32_t want = kTargetFill - sec.fill;
            if (want < 4) { f.last_fill = sec.fill; ++f.full; continue; }
            size_t frames = size_t(want / 4);
            if (frames > 4800) frames = 4800;
            const size_t got = game_feed_peek(&f.cursor, pcm.data(), frames);
            if (!got) { ++f.dry; f.last_fill = sec.fill; continue; }
            fn<RbWriteFn>(kRbWriteRva)(f.rb, pcm.data(), uint32_t(got * 4), 0, 1);
            f.cursor += got;
            f.frames_total += got;
            f.frames_window += got;
            Section after{};
            f.last_fill = section(f.rb, &after) ? after.fill : sec.fill + int32_t(got * 4);
            if (f.cursor < slowest) slowest = f.cursor;
        }
        own_readers(&slowest, &any);
        game_feed_set_reader(any ? slowest : 0, any);
        for (TvFeed& t : g_tv) {   // the TV test tone
            Section sec{};
            if (!section(t.rb, &sec)) continue;
            const int32_t want = kTargetFill - sec.fill;
            if (want < 4) continue;
            size_t frames = size_t(want / 4);
            if (frames > 4800) frames = 4800;
            for (size_t i = 0; i < frames; ++i) {
                const int16_t v = int16_t(std::sin(t.phase) * 8000.0);
                pcm[i * 2] = pcm[i * 2 + 1] = v;
                t.phase += 2.0 * 3.14159265358979 * 440.0 / 48000.0;
                if (t.phase > 6.28318530717959) t.phase -= 6.28318530717959;
            }
            fn<RbWriteFn>(kRbWriteRva)(t.rb, pcm.data(), uint32_t(frames * 4), 0, 1);
            t.frames += frames;
        }
        for (SongWatch& w : g_songs) {
            if (w.done || now - w.created_ms < 5000) continue;
            w.done = true;
            char tag[48];
            std::snprintf(tag, sizeof tag, "radio song %d record 5s", w.n);
            dump_bytes(tag, record_of(fn<ResolveFn>(kResolveRva)(w.handle_at)), kRecordBytes);
        }
        for (Feed& f : g_feeds) {
            const DWORD age = now - f.created_ms;
            if (!f.dumped1 && age >= 1000) { f.dumped1 = true; dump_sound("1s", f); }
            if (!f.dumped5 && age >= 5000) {
                f.dumped5 = true;
                dump_sound("5s", f);
                dump_bytes("record 5s", record_of(f.s21), kRecordBytes);
            }
            if (!f.dumped30 && age >= 30000) { f.dumped30 = true; dump_sound("30s", f); }
        }
        // Every second for the first 10 s of a sound, then every 5 s.
        bool young = false;
        for (Feed& f : g_feeds) if (now - f.created_ms < 10000) young = true;
        if (now - last_log >= (young ? 1000u : 5000u)) {
            const double secs = (now - last_log) / 1000.0;
            last_log = now;
            for (Feed& f : g_feeds) {
                const bool alive = fn<ResolveFn>(kResolveRva)(&f.sound_handle) != nullptr;
                if (!alive && !f.frames_window) continue;
                int32_t state = 0, refs = 0;
                rd(f.player + 0x94, &state, 4);
                rd(static_cast<uint8_t*>(f.rb) + 0x58, &refs, 4);
                Section sec{};
                section(f.rb, &sec);
                g_log("real station: player %p %s, state %d, refs %d; to the game %.0f frames/s, the game read "
                      "%.0f frames/s; buffer read %u write %u fill %d; music ahead %lld, dry %u, full %u, sounds %u",
                      f.player, alive ? "playing" : "no sound", state, refs, f.frames_window / secs,
                      f.read_window / 4.0 / secs, sec.read, sec.write, sec.fill, game_feed_reader_ahead(f.cursor),
                      f.dry, f.full, f.sounds);
                f.frames_window = f.read_window = 0;
                f.dry = f.full = 0;
            }
            for (TvFeed& t : g_tv) {
                Section sec{};
                section(t.rb, &sec);
                g_log("real station: TV test buffer %p: %llu tone frames written, read %u write %u fill %d", t.rb,
                      (unsigned long long)t.frames, sec.read, sec.write, sec.fill);
            }
        }
    }
}

// The auto test's verdict for the last window: Pearson r between the recorded energy and the on/off
// pattern, best over the delay between writing and hearing.
void at_judge(double from, double to, double* r_out, double* lag_out, double* ratio_out)
{
    std::vector<EnergyBlock> blocks;
    gcap_blocks(from, to, blocks);
    std::vector<double> slots;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        slots = g_at.slot_ms;
    }
    *r_out = 0; *lag_out = 0; *ratio_out = 0;
    if (blocks.size() < 100 || slots.size() < 8) return;
    double best = -2, best_lag = 0, best_ratio = 0;
    for (double lag = -200; lag <= 1500; lag += 10) {
        double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0, on_e = 0, off_e = 0;
        int n = 0, n_on = 0, n_off = 0;
        for (const EnergyBlock& b : blocks) {
            const double tt = b.t_ms - lag;
            auto it = std::upper_bound(slots.begin(), slots.end(), tt);
            if (it == slots.begin()) continue;
            const size_t si = size_t(it - slots.begin()) - 1;
            if (slots[si] <= 0 || tt - slots[si] > 260) continue;
            const double x = ((kAtPattern >> (si % 32)) & 1) ? 1.0 : 0.0;
            const double y = std::sqrt(double(b.e));
            sx += x; sy += y; sxx += x * x; syy += y * y; sxy += x * y; ++n;
            if (x > 0) { on_e += y; ++n_on; } else { off_e += y; ++n_off; }
        }
        if (n < 100 || !n_on || !n_off) continue;
        const double vx = sxx - sx * sx / n, vy = syy - sy * sy / n;
        if (vx <= 0 || vy <= 1e-12) continue;
        const double r = (sxy - sx * sy / n) / std::sqrt(vx * vy);
        if (r > best) {
            best = r;
            best_lag = lag;
            best_ratio = (on_e / n_on) / std::max(1e-9, off_e / n_off);
        }
    }
    *r_out = best < -1 ? 0 : best;
    *lag_out = best_lag;
    *ratio_out = best_ratio;
}

// ---- the automatic search ---------------------------------------------------------------
// A search thread asks for tests ("fresh TV settings with these byte ranges taken from the radio's
// settings") and waits; the radio update (the audio job) runs each test: makes the sound, plays the
// beep pattern into it, judges, stops it, and hands back the match.
using Ranges = std::vector<std::pair<int, int>>;
struct AtReq {
    Ranges ranges;
    bool invert = false;      // true: the radio's settings with these ranges put back to fresh instead
    int hold_ms = 0;          // >0: just play it this long (for listening), no verdict
    int f8d = -1, f8e = -1;
    int route = -1;           // >=0: params+0x394 (the output route) set to this   // >=0: force the sound request's byte +8D / +8E to this (route flags)
    std::string label;
};
std::mutex g_rq_mx;
std::condition_variable g_rq_cv;
bool g_rq_pending = false, g_rq_done = false;
AtReq g_rq;
double g_rq_r = 0;

void at_build(const AtReq& q, uint8_t* p)
{
    alignas(16) uint8_t fresh[kParamsBytes];
    memset(fresh, 0, sizeof fresh);
    fn<ParamsInitFn>(kParamsInitRva)(fresh);
    fresh[0x391] = g_base[kFlagByteRva];
    if (!q.invert) {
        memcpy(p, fresh, kParamsBytes);
        for (const auto& r : q.ranges) memcpy(p + r.first, g_at.base + r.first, size_t(r.second - r.first));
    } else {
        memcpy(p, g_at.base, kParamsBytes);
        for (const auto& r : q.ranges) memcpy(p + r.first, fresh + r.first, size_t(r.second - r.first));
    }
    memset(p + kStartOffsetAt, 0, 4);
    const float zero = 0.0f;
    memcpy(p + kVolumeAt, &zero, 4);
    p[0x397] |= 8;
    if (q.route >= 0) p[0x394] = uint8_t(q.route);
}

void* at_make_p(const uint8_t* p_in)
{
    const uint64_t table = rq(g_base + kRefTableRva);
    uint32_t n = 0;
    rd(g_base + kRefTableRva + 0xC, &n, 4);
    uint64_t ref = 0;
    fn<RefLookupFn>(kRefLookupRva)(table, n, &ref, kStreamSoundHashes[0]);
    uint64_t ok = 0;
    fn<RefCheckFn>(kRefCheckRva)(&ref, &ok);
    if (!ref || uint32_t(ok) - 1u > 0xFFFFFFFCu) { g_log("auto test: stream sound not known to the game"); return nullptr; }
    alignas(16) uint8_t p[kParamsBytes];
    memcpy(p, p_in, kParamsBytes);
    g_at.handle = 0;
    t_ours = true;
    const bool made_ok = fn<CreateByRefFn>(kCreateByRefRva)(g_at.entity, ref, &g_at.handle, p);
    t_ours = false;
    if (!made_ok) {
        g_log("auto test: the game did not create the sound");
        return nullptr;
    }
    void* s = fn<ResolveFn>(kResolveRva)(&g_at.handle);
    void* s21 = s && sound_type(s) == 0x21 ? s : (s ? fn<FindChildFn>(kFindChildRva)(s, 0x21, true) : nullptr);
    if (!s21) {
        g_log("auto test: no stream part");
        if (s) fn<StopFn>(kStopRva)(s, 0);
        return nullptr;
    }
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_at.rb = new_ring_buffer();
        if (!g_at.rb) return s;
        g_at.frames = 0;
        g_at.slot_ms.clear();
        g_at.active = false;
        g_at.wrote = false;
        g_at.last_fill = 0;
        g_at.read_bytes = 0;
        g_at.first_read_ms = 0;
    }
    if (!fn<AttachFn>(kAttachRva)(s21, g_at.rb, 2, 48000)) {
        g_log("auto test: could not attach the buffer");
        fn<StopFn>(kStopRva)(s, 0);
        return nullptr;
    }
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_at.active = true;
    }
    fn<PrepareFn>(kPrepareRva)(s, nullptr, 1, 0);
    fn<PlayFn>(kPlayRva)(s);
    return s;
}

// Runs inside the radio's per-frame update (an audio job on a worker thread), right after the game's own work.
void at_step(uint8_t*)
{
    if (!kAutoTest || !g_at.have_base) return;
    const double t = gcap_now_ms();
    if (g_at.phase == 0) {
        AtReq q;
        {
            std::lock_guard<std::mutex> lk(g_rq_mx);
            if (!g_rq_pending) return;
            q = g_rq;
        }
        alignas(16) uint8_t p[kParamsBytes];
        at_build(q, p);
        t_f8d = q.f8d;
        t_f8e = q.f8e;
        g_at.hold = q.hold_ms;
        g_at.sound = at_make_p(p);
        g_at.t0 = t;
        g_at.phase = g_at.sound ? 1 : 2;
        g_at.result = 0;
        return;
    }
    if (g_at.phase == 1) {
        double read_start = 0;
        {
            std::lock_guard<std::mutex> lk(g_mx);
            read_start = g_at.first_read_ms;
        }
        bool end = false;
        if (g_at.hold > 0) {
            end = t - g_at.t0 >= g_at.hold;
        } else if (read_start > 0 && t - read_start >= 7500) {
            double r = 0, lag = 0, ratio = 0;
            at_judge(read_start + 1200, read_start + 7300, &r, &lag, &ratio);
            g_at.result = r;
            g_at.lag = lag;
            g_at.ratio = ratio;
            end = true;
        } else if (read_start <= 0 && t - g_at.t0 >= 15000) {
            g_log("auto test: the test sound never started");
            g_at.result = -1;
            end = true;
        }
        if (!end) return;
        {
            std::lock_guard<std::mutex> lk(g_mx);
            g_at.active = false;
        }
        void* s = fn<ResolveFn>(kResolveRva)(&g_at.handle);
        if (s) fn<StopFn>(kStopRva)(s, 0);
        g_at.phase = 2;
        g_at.t0 = t;
        g_at.last_stop = t;
        return;
    }
    if (g_at.phase == 2) {
        void* s = fn<ResolveFn>(kResolveRva)(&g_at.handle);
        if (s && t - g_at.last_stop >= 200) { fn<StopFn>(kStopRva)(s, 0); g_at.last_stop = t; }
        if ((s && t - g_at.t0 < 3000) || t - g_at.t0 < 700) return;
        if (s) g_log("auto test: a test sound would not stop");
        g_at.phase = 0;
        std::lock_guard<std::mutex> lk(g_rq_mx);
        g_rq_r = g_at.result;
        g_rq_pending = false;
        g_rq_done = true;
        g_rq_cv.notify_all();
    }
}

std::string ranges_text(const Ranges& rs)
{
    std::string s;
    char b[32];
    for (const auto& r : rs) {
        std::snprintf(b, sizeof b, "%s+%X..+%X", s.empty() ? "" : " ", r.first, r.second);
        s += b;
    }
    return s.empty() ? "nothing" : s;
}

// One test, from the search thread: the match (or -1 if the sound did not start).
double at_run(const AtReq& q)
{
    std::unique_lock<std::mutex> lk(g_rq_mx);
    g_rq = q;
    g_rq_done = false;
    g_rq_pending = true;
    g_rq_cv.wait(lk, [] { return g_rq_done; });
    return g_rq_r;
}

int g_tests_since_control = 0;
bool at_control_ok()
{
    for (int attempt = 0; attempt < 30; ++attempt) {
        AtReq c;
        c.label = "control (fresh TV settings)";
        const double r = at_run(c);
        g_log("auto test: control: match %.2f%s", r, r >= 0.5 ? " (the recording hears the test sounds)" : " - NOT heard");
        if (r >= 0.5) { g_tests_since_control = 0; return true; }
        g_log("auto test: the control is not heard: stay in the car on Custom with the wheel closed. Trying again.");
        Sleep(5000);
    }
    return false;
}

// 1: silent, 0: heard. Repeats unclear results; re-checks the control now and then.
int at_silent(const Ranges& rs)
{
    if (++g_tests_since_control > 8) at_control_ok();
    double sum = 0;
    int n = 0;
    for (int i = 0; i < 3; ++i) {
        AtReq q;
        q.ranges = rs;
        const double r = at_run(q);
        sum += r < 0 ? 0 : r;
        ++n;
        if (i == 0 && (r >= 0.55 || (r >= 0 && r < 0.3))) break;
    }
    const double avg = sum / n;
    const int silent = avg < 0.42 ? 1 : 0;
    g_log("auto test: fresh settings + radio bytes %s -> %s (match %.2f over %d try/tries)", ranges_text(rs).c_str(),
          silent ? "SILENT" : "heard", avg, n);
    return silent;
}

Ranges join(Ranges a, const Ranges& b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// The smallest part of x that, added to fixed, makes the sound silent (fixed + x is silent).
Ranges at_search(const Ranges& fixed, std::pair<int, int> x, int depth)
{
    if (x.second - x.first <= 4 || depth > 12) return {x};
    const int mid = x.first + ((x.second - x.first) / 2 / 4) * 4;
    const std::pair<int, int> l{x.first, mid}, r{mid, x.second};
    if (at_silent(join(fixed, {l}))) return at_search(fixed, l, depth + 1);
    if (at_silent(join(fixed, {r}))) return at_search(fixed, r, depth + 1);
    g_log("auto test: %s needs something from both halves; looking for each part", ranges_text({x}).c_str());
    const Ranges a = at_search(join(fixed, {r}), l, depth + 1);
    const Ranges b = at_search(join(fixed, a), r, depth + 1);
    return join(a, b);
}

void at_search_main()
{
    while (!(g_at.have_base && gcap_ok())) Sleep(500);
    Sleep(8000);
    g_log(kListenOnly ? "auto test: LISTENING TEST starting (control, then part A 3 min, then part B 3 min)"
                      : "auto test: SEARCH starting: which of the radio's settings make Custom's stream silent "
                        "(about 5-8 minutes; stay in the car on Custom with the wheel closed)");
    if (!kRouteTest && !at_control_ok()) { g_log("auto test: the control was never heard; search stopped"); return; }
    if (kRouteTest) {
        g_log("auto test: ROUTE TEST 2: our beeps on the radio's 5 channels (5E..62) while a normal station plays");
        constexpr int kFirst = 0x5E, kLast = 0x62, kN = kLast - kFirst + 1;
        double sum[kN] = {}, ctl = 0;
        int cnt[kN] = {}, nctl = 0;
        for (int round = 0; round < 4; ++round) {
            AtReq c;
            c.label = "control (fresh TV settings, follows you)";
            const double rc = at_run(c);
            ctl += rc < 0 ? 0 : rc;
            ++nctl;
            g_log("auto test: ROUTE round %d control -> match %.2f", round + 1, rc);
            for (int k = 0; k < kN; ++k) {
                const int i = (k + round * 2) % kN;   // a different order each round
                AtReq q;
                q.invert = true;   // the radio's own settings, whole, with only the route changed
                q.route = kFirst + i;
                char lab[64];
                std::snprintf(lab, sizeof lab, "route %02X", kFirst + i);
                q.label = lab;
                const double r = at_run(q);
                sum[i] += r < 0 ? 0 : r;
                ++cnt[i];
                g_log("auto test: ROUTE round %d route %02X -> match %.2f", round + 1, kFirst + i, r);
            }
        }
        g_log("auto test: ROUTE averages: control %.2f", ctl / (nctl ? nctl : 1));
        int best = 0;
        for (int i = 0; i < kN; ++i) {
            g_log("auto test: ROUTE average route %02X: %.2f", kFirst + i, sum[i] / (cnt[i] ? cnt[i] : 1));
            if (sum[i] / cnt[i] > sum[best] / cnt[best]) best = i;
        }
        g_log("auto test: LISTENING TOUR: each channel 25 s, 10 s quiet between. Listen in the car, then get out.");
        for (int i = 0; i < kN; ++i) {
            AtReq q;
            q.invert = true;
            q.route = kFirst + i;
            q.hold_ms = 25000;
            g_log("auto test: TOUR channel %02X playing now (25 s)", kFirst + i);
            at_run(q);
            g_log("auto test: TOUR channel %02X over", kFirst + i);
            Sleep(10000);
        }
        g_log("auto test: route test finished (best channel by average %02X)", kFirst + best);
        return;
    }
    if (kFlagTest) {
        struct V { int d, e; const char* name; };
        const V vs[] = {{-1, -1, "1: radio settings, nothing forced (expected silent)"},
                        {0x80, 0x0A, "2: radio settings + flags 80/0A (as radio songs)"},
                        {0x40, 0x05, "3: radio settings + flags 40/05 (as the TV's stream)"},
                        {0x80, -1, "4: radio settings + 8D=80 only"},
                        {-1, 0x0A, "5: radio settings + 8E=0A only"},
                        {0x40, -1, "6: radio settings + 8D=40 only"},
                        {-1, 0x05, "7: radio settings + 8E=05 only"}};
        int heard_first = -1;
        for (int round = 0; round < 2; ++round)
            for (int i = 0; i < int(sizeof vs / sizeof vs[0]); ++i) {
                if (++g_tests_since_control > 6) at_control_ok();
                AtReq q;
                q.invert = true;   // no ranges: the radio's own settings, whole
                q.f8d = vs[i].d;
                q.f8e = vs[i].e;
                q.label = vs[i].name;
                const double r = at_run(q);
                g_log("auto test: FLAGS round %d variant %s -> %s (match %.2f)", round + 1, vs[i].name,
                      r >= 0.5 ? "HEARD" : (r >= 0.42 ? "unclear" : "silent"), r);
                if (r >= 0.5 && heard_first < 0 && i > 0) heard_first = i;
            }
        if (heard_first > 0) {
            AtReq q;
            q.invert = true;
            q.f8d = vs[heard_first].d;
            q.f8e = vs[heard_first].e;
            q.hold_ms = 180000;
            g_log("auto test: LISTEN NOW (3 minutes): variant %s. Get out, walk around the car: does it stay at the car?",
                  vs[heard_first].name);
            at_run(q);
            g_log("auto test: listening over");
        } else {
            g_log("auto test: no forced variant was heard");
        }
        g_log("auto test: flags test finished");
        return;
    }
    if (kListenOnly) {   // the search found +394..+398 (2026-12-17); now only listening tests
        const struct { Ranges r; const char* name; } parts[2] = {
            {{{0x394, 0x395}}, "A: the radio's settings with only +394 put back to default"},
            {{{0x394, 0x398}}, "B: the radio's settings with +394..+397 put back to default"}};
        for (const auto& part : parts) {
            AtReq q;
            q.ranges = part.r;
            q.invert = true;
            const double r = at_run(q);
            g_log("auto test: part %s -> %s (match %.2f)", part.name, r >= 0.5 ? "HEARD" : "silent", r);
            g_log("auto test: LISTEN NOW (3 minutes): part %s. Get out, walk around the car: does it stay at the car?",
                  part.name);
            q.hold_ms = 180000;
            at_run(q);
            g_log("auto test: part %s over", part.name);
        }
        g_log("auto test: listening tests finished");
        return;
    }
    if (!at_silent({{0, int(kParamsBytes)}})) {
        g_log("auto test: the radio's full settings are heard this time; nothing to search. Stopped.");
        return;
    }
    const Ranges found = at_search({}, {0, int(kParamsBytes)}, 0);
    char hex[200];
    int k = 0;
    for (const auto& r : found)
        for (int o = r.first; o < r.second && k < 180; ++o)
            k += std::snprintf(hex + k, sizeof hex - k, "%02X", g_at.base[o]);
    g_log("auto test: FOUND: the radio's bytes %s (value %s) make the stream silent", ranges_text(found).c_str(), hex);
    const int confirm = at_silent(found);
    AtReq inv;
    inv.ranges = found;
    inv.invert = true;
    const double ri = at_run(inv);
    g_log("auto test: confirm: fresh + only those bytes -> %s; the radio's settings without them -> %s (match %.2f)",
          confirm ? "silent" : "heard", ri >= 0.5 ? "HEARD" : "silent", ri);
    at_control_ok();
    g_log("auto test: LISTEN NOW: for 60 s the radio's settings without those bytes play the beep. Get out and walk "
          "around the car: does it stay at the car?");
    inv.hold_ms = 60000;
    at_run(inv);
    g_log("auto test: listening test over. Search finished.");
}

// ---- ROUTE PROBE: which sounds the game puts on which output route ---------------------
// 0x520A870 (every sound's request apply) settles request+0x8C & 0x7F: the request's own value, or the
// sound type's default. The radio asks for 0x5B + station slot ("station N in the car"). Logged: every new
// (class, type, route, parent type) combination once, every sound on a radio route (limited), memory of the
// first two of each radio-route kind, and a count table each minute.
// ---- MIX PROBE: a radio-route leaf (type 17) of a song vs of our stream ----------------
struct MixLeaf { std::atomic<void*> s{nullptr}; uint8_t route = 0; bool ours = false; DWORD born = 0; int logged = 0; };
MixLeaf g_ml[64];
std::atomic<uint32_t> g_ml_n{0};
std::atomic<int> g_ml_lines{0};
void mix_note(void* s, uint8_t route, bool ours)
{
    // ours: made by the plugin (Custom's stream; its leaf is created inside make_stream's create)
    const uint32_t i = g_ml_n.fetch_add(1) & 63;
    g_ml[i].s = nullptr;
    g_ml[i].route = route;
    g_ml[i].ours = ours;
    g_ml[i].born = GetTickCount();
    g_ml[i].logged = 0;
    g_ml[i].s = s;
}

constexpr bool kRouteProbe = false;
using ApplyReqFn = uint64_t(__fastcall*)(void* sound, uint8_t* req, void* local, void* a4);
ApplyReqFn o_apply = nullptr;
struct RouteKey { uint32_t vt; int type; uint8_t route; int ptype; uint32_t n; uint32_t dumps; };
std::mutex g_rmx;
std::vector<RouteKey> g_routes;   // under g_rmx
std::atomic<int> g_route_lines{0};
std::atomic<DWORD> g_route_sum{0};
bool radio_route(uint8_t r) { return r >= 0x5B && r <= 0x72; }
uint64_t __fastcall d_apply(void* sound, uint8_t* req, void* local, void* a4)
{
    if (t_ours && sound && req) {   // our test sound: force the route flags before and after the game's apply
        if (t_f8d >= 0) req[0x8D] = uint8_t(t_f8d);
        if (t_f8e >= 0) req[0x8E] = uint8_t(t_f8e);
    }
    const uint64_t r = o_apply(sound, req, local, a4);
    if (kMixProbe) {
        uint8_t b = 0;
        if (!sound || !req || !rd(req + 0x8C, &b, 1)) return r;
        const uint8_t route = b & 0x7F;
        if (route < 0x5B || route > 0x6A || sound_type(sound) != 17) return r;
        mix_note(sound, route, t_ours);
        return r;
    }
    if (kLinkProbe) {   // light: only Custom's pieces, one byte read per sound
        const int cr = g_custom_route.load();
        if (cr < 0 || !sound || !req || GetTickCount() - g_custom_route_ms.load() > 15000) return r;
        uint8_t b = 0;
        if (!rd(req + 0x8C, &b, 1) || (b & 0x7F) != cr) return r;
        {
            std::lock_guard<std::mutex> lk(g_lmx);
            g_custom_leaves.push_back(sound);
            if (g_custom_leaves.size() > 64) g_custom_leaves.erase(g_custom_leaves.begin());
        }
        g_log("link: Custom piece sound %p class %X type %d route %02X", sound,
              unsigned(uintptr_t(rq(sound)) - uintptr_t(g_base)), sound_type(sound), cr);
        return r;
    }
    if (t_ours && sound && req) {
        uint8_t before[4] = {};
        rd(req + 0x8C, before, 4);
        if (t_f8d >= 0) req[0x8D] = uint8_t(t_f8d);
        if (t_f8e >= 0) req[0x8E] = uint8_t(t_f8e);
        g_log("route: OURS sound %p class %X type %d: after apply 8C..8F %02X %02X %02X %02X%s", sound,
              unsigned(uintptr_t(rq(sound)) - uintptr_t(g_base)), sound_type(sound), before[0], before[1], before[2],
              before[3], (t_f8d >= 0 || t_f8e >= 0) ? " (forced back)" : "");
    }
    uint8_t rq8[4] = {};
    if (!sound || !rd(req + 0x8C, rq8, 4)) return r;
    const uint8_t route = rq8[0] & 0x7F;
    const uint32_t vt = uint32_t(uintptr_t(rq(sound)) - uintptr_t(g_base));
    const int type = sound_type(sound);
    void* parent = reinterpret_cast<void*>(rq(static_cast<uint8_t*>(sound) + 0x78));
    const int ptype = sound_type(parent);
    const bool radio = radio_route(route);
    if (kLinkProbe && route == g_custom_route.load() && GetTickCount() - g_custom_route_ms.load() < 15000) {
        {
            std::lock_guard<std::mutex> lk(g_lmx);
            g_custom_leaves.push_back(sound);
            if (g_custom_leaves.size() > 64) g_custom_leaves.erase(g_custom_leaves.begin());
        }
        g_log("link: Custom piece sound %p class %X type %d route %02X", sound, vt, type, route);
    }
    bool first = false, dump = false;
    uint32_t n = 0;
    {
        std::lock_guard<std::mutex> lk(g_rmx);
        RouteKey* k = nullptr;
        for (RouteKey& x : g_routes)
            if (x.vt == vt && x.type == type && x.route == route && x.ptype == ptype) { k = &x; break; }
        if (!k && g_routes.size() < 400) { g_routes.push_back({vt, type, route, ptype, 0, 0}); k = &g_routes.back(); first = true; }
        if (k) { n = ++k->n; if (radio && k->dumps < 2) { ++k->dumps; dump = true; } }
    }
    uint8_t b7e[2] = {};
    rd(static_cast<uint8_t*>(sound) + 0x7E, b7e, 2);
    if (first && !kLinkProbe)
        g_log("route: %s sound %p class %X type %d route %02X%s (req 8C..8F %02X %02X %02X %02X, +7E %02X +7F %02X) "
              "+78 %p (type %d), #%u",
              first ? "NEW" : "radio", sound, vt, type, route, radio ? " RADIO" : "", rq8[0], rq8[1], rq8[2], rq8[3],
              b7e[0], b7e[1], parent, ptype, n);
    if (dump) {
        char tag[64];
        std::snprintf(tag, sizeof tag, "route sound %X type %d route %02X", vt, type, route);
        dump_bytes(tag, sound, 0x140);
        std::snprintf(tag, sizeof tag, "route request %X type %d", vt, type);
        dump_bytes(tag, req, 0xA0);
        std::snprintf(tag, sizeof tag, "route meta %X type %d", vt, type);
        dump_bytes(tag, reinterpret_cast<void*>(rq(static_cast<uint8_t*>(sound) + 0x18)), 0x80);
    }
    const DWORD now = GetTickCount();
    DWORD last = g_route_sum.load();
    if (now - last > 60000 && g_route_sum.compare_exchange_strong(last, now)) {
        std::vector<RouteKey> copy;
        { std::lock_guard<std::mutex> lk(g_rmx); copy = g_routes; }
        g_log("route: table (%zu kinds)", copy.size());
        for (const RouteKey& x : copy)
            g_log("route:   class %X type %d route %02X%s parent type %d: %u", x.vt, x.type, x.route,
                  radio_route(x.route) ? " RADIO" : "", x.ptype, x.n);
    }
    return r;
}

// ---- the plugin's own decoder (test): Custom's song voice keeps the game's decoder object, but its per-tick
// pump (vtable [5]) is the plugin's: it fills the decoder's PCM ring (decoder+0x100) itself instead of asking
// the audio hardware to decode the song. Nothing is decoded, no pieces are used up, the song never ends.
constexpr uintptr_t kXApuDecVtRva = 0x65F4730;   // the hardware (format 11) decoder's class
constexpr uintptr_t kDecPumpRva = 0x4E641F0;     // its vtable [5]
constexpr uintptr_t kRingWriteRva = 0x4E64F00;   // (ring, data, bytes, section, commit) -> bytes written
constexpr uint32_t kCustomAsset = 0xF8D;         // Custom's hidden long show (the slot probe saw it as Custom's song)
using RingWriteFn = uint32_t(__fastcall*)(void* ring, const void* data, uint32_t bytes, uint32_t section, uint8_t commit);
uint64_t g_myvt[64];
bool g_myvt_ready = false;
std::atomic<uint32_t> g_pump_calls{0};
std::atomic<uint64_t> g_pump_bytes{0};
std::atomic<int> g_pump_logs{0};
std::atomic<DWORD> g_pump_sum{0};
std::atomic<int32_t> g_pump_minfill{0x7FFFFFFF};
std::atomic<uint32_t> g_pump_dry{0};   // pumps that got less music than there was room for
double g_tone_phase = 0.0;
uint64_t g_tone_n = 0;
struct Taken {
    std::atomic<void*> voice{nullptr};
    std::atomic<uint64_t> dec{0};
    DWORD born = 0;
    uint16_t sid = 0;
    uint8_t entry = 0;
    std::atomic<uint64_t> cursor{0};     // this voice's place in your music (like a listener of a live station)
    std::atomic<bool> cursor_set{false};
    std::atomic<DWORD> last_pump{0};
    std::atomic<uint32_t> total{0};      // the song file's length (samples, both channels): the voice ends there
};
Taken g_tk[8];
std::atomic<uint32_t> g_tk_n{0};
std::atomic<DWORD> g_last_pump{0};
std::atomic<uint32_t> g_pump_low{0};
std::atomic<uint64_t> g_last_dec{0};
using Fn4 = uint64_t(__fastcall*)(void*, void*, void*, void*);
Taken* taken_by_dec(uint64_t dec)
{
    for (Taken& t : g_tk)
        if (t.dec.load() == dec) return &t;
    return nullptr;
}
// One line with everything that could tell why the game stops the voice.
void life_state(const char* why, uint64_t dec)
{
    Taken* t = taken_by_dec(dec);
    uint8_t* v = t ? static_cast<uint8_t*>(t->voice.load()) : nullptr;
    uint8_t* d = reinterpret_cast<uint8_t*>(uintptr_t(dec));
    uint32_t vf = 0, vfc = 0, ve8 = 0, vac = 0;
    if (v) { rd(v + 0x114, &vf, 4); rd(v + 0xFC, &vfc, 4); rd(v + 0xE8, &ve8, 4); rd(v + 0xAC, &vac, 4); }
    uint32_t dd0 = 0, de8 = 0, df4 = 0;
    rd(d + 0xD0, &dd0, 4); rd(d + 0xE8, &de8, 4); rd(d + 0xF4, &df4, 4);
    uint32_t b[2][6] = {};
    uint8_t last[2] = {};
    for (int i = 0; i < 2; ++i) {
        uint8_t* bb = d + 0x10 + i * 0x60;
        rd(bb + 0x10, &b[i][0], 4); rd(bb + 0x2C, &b[i][1], 4); rd(bb + 0x38, &b[i][2], 4);
        rd(bb + 0x48, &b[i][3], 4); rd(bb + 0x4C, &b[i][4], 4); rd(bb + 0x50, &b[i][5], 4); rd(bb + 0x59, &last[i], 1);
    }
    uint32_t enext = 0;
    uint8_t elast = 0;
    if (t) {
        const uint64_t tb = rq(g_base + 0xA9246E8);
        if (tb) {
            uint8_t* e = reinterpret_cast<uint8_t*>(uintptr_t(tb + uint64_t(t->sid) * 0x868 + 0x4E0 + uint64_t(t->entry) * 0x10));
            rd(e + 4, &enext, 4); rd(e + 0xF, &elast, 1);
        }
    }
    g_log("own decoder: %s: voice %p age %lu s, voice flags %08X starve %u e8 %u ac %u | decoder state %u blocks-left %u cur %u | "
          "buf0 [%X %u %u %u %u/%u last %u] buf1 [%X %u %u %u %u/%u last %u] | slot listener next %u last %u",
          why, v, t ? (GetTickCount() - t->born) / 1000 : 0, vf, vfc, ve8, vac, dd0, de8, df4, b[0][0], b[0][1], b[0][2],
          b[0][3], b[0][4], b[0][5], last[0], b[1][0], b[1][1], b[1][2], b[1][3], b[1][4], b[1][5], last[1], enext, elast);
}
uint64_t g_orig_dtor = 0;
uint64_t __fastcall my_dtor(void* dec, void* a2, void* a3, void* a4)
{
    life_state("DECODER DESTROYED (the game ended the voice)", uint64_t(uintptr_t(dec)));
    if (Taken* t = taken_by_dec(uint64_t(uintptr_t(dec)))) { t->dec = 0; t->voice = nullptr; }
    return reinterpret_cast<Fn4>(g_orig_dtor)(dec, a2, a3, a4);
}
uint64_t g_orig_deact = 0;
uint64_t __fastcall my_deact(void* dec, void* a2, void* a3, void* a4)
{
    life_state("decoder deactivated", uint64_t(uintptr_t(dec)));
    return reinterpret_cast<Fn4>(g_orig_deact)(dec, a2, a3, a4);
}
void fe_pull_end();
void life_watch()
{
    bool stopped = false;
    DWORD last_beat = GetTickCount();
    for (;;) {
        Sleep(500);
        const DWORD lp = g_last_pump.load();
        if (!lp) continue;
        const DWORD now = GetTickCount();
        if (!stopped && now - lp > 1500) {
            stopped = true;
            g_log("own decoder: pumps STOPPED %lu ms ago", now - lp);
            life_state("state at stop", g_last_dec.load());
        } else if (stopped && now - lp < 500) {
            stopped = false;
            g_log("own decoder: pumps RESUMED");
        }
        if (kFastEnd) fe_pull_end();
        if (!stopped && now - last_beat > (kFastEnd ? 15000u : 60000u)) {
            last_beat = now;
            life_state(kFastEnd ? "15 s check" : "60 s check", g_last_dec.load());
        }
    }
}
void own_readers(uint64_t* slowest, bool* any)
{
    if (!kOwnDecoder || kOwnTone) return;
    const DWORD now = GetTickCount();
    for (Taken& t : g_tk) {
        if (!t.dec.load() || !t.cursor_set.load() || now - t.last_pump.load() > 1000) continue;
        const uint64_t c = t.cursor.load();
        if (c < *slowest) *slowest = c;
        *any = true;
    }
}
uint64_t __fastcall my_pump(void* dec, void*, void*, void*)
{
    g_last_pump = GetTickCount();
    g_last_dec = uint64_t(uintptr_t(dec));
    // The game ends a streamed voice when its song position (voice +0xAC) reaches the song file's length (fastend2:
    // Custom went quiet at 481352480 of 481352000). The plugin is Custom's decoder and nothing is read from the file,
    // so the position only counts: it is moved back by half the song (whole blocks) before it gets there.
    if (Taken* tw = taken_by_dec(uint64_t(uintptr_t(dec)))) {
        uint8_t* vv = static_cast<uint8_t*>(tw->voice.load());
        const uint32_t tot = tw->total.load();
        uint32_t ac = 0;
        if (vv && tot && rd(vv + 0xAC, &ac, 4) && uint64_t(ac) + 96000ull * 20 >= tot) {
            const uint32_t half = (tot / 2 / 0x2CA600u) * 0x2CA600u;
            if (half && ac > half) {
                const uint32_t na = ac - half;
                memcpy(vv + 0xAC, &na, 4);
                static std::atomic<int> k{0};
                if (k.fetch_add(1) < 20)
                    g_log("own decoder: Custom's song position %u (%.1f s) moved back to %u (%.1f s): the song file's end "
                          "(%.1f s) is never reached", ac, ac / 96000.0, na, na / 96000.0, tot / 96000.0);
            }
        }
    }
    uint8_t* d = static_cast<uint8_t*>(dec);
    uint8_t* ring = d + 0x100;
    uint32_t cap = 0;
    memcpy(&cap, ring + 0xC, 4);
    uint64_t arr = 0;
    memcpy(&arr, ring + 0x38, 8);
    if (!arr || !cap) return 0;
    int32_t fill = 0;
    memcpy(&fill, reinterpret_cast<uint8_t*>(uintptr_t(arr)) + 8, 4);
    const uint32_t calls = g_pump_calls.fetch_add(1) + 1;
    if (fill < g_pump_minfill.load()) g_pump_minfill = fill;
    int32_t space = int32_t(cap) - fill - 0x400;
    space &= ~3;
    uint32_t written = 0;
    if (space > 0) {
        thread_local int16_t buf[0x5A00 / 2];
        if (space > int32_t(sizeof buf)) space = int32_t(sizeof buf);
        const int frames = space / 4;
        const double step = 2.0 * 3.14159265358979 * 440.0 / 48000.0;
        if (!kOwnTone) {
            Taken* t = taken_by_dec(uint64_t(uintptr_t(dec)));
            size_t got = 0;
            if (t) {
                if (!t->cursor_set.load()) {
                    t->cursor = game_feed_reader_start(48000 * 45 / 100);
                    t->cursor_set = true;
                }
                uint64_t c = t->cursor.load();
                // Safety margin: stay at least 0.3 s behind the newest music, so a hiccup of the source
                // (Spotify's recording comes in bursts) never empties the game's buffer. The margin is there to be
                // used: when the game's own buffer (120 ms) is under a third full, the voice may read into it.
                const bool low = fill < int32_t(cap / 3);
                const long long ahead = game_feed_reader_ahead(c) - (low ? 0 : 48000LL * 30 / 100);
                if (low) g_pump_low.fetch_add(1);
                size_t allow = ahead > 0 ? size_t(ahead) : 0;
                if (allow > size_t(frames)) allow = size_t(frames);
                got = allow ? game_feed_peek(&c, buf, allow) : 0;
                t->cursor = c + got;
                t->last_pump = GetTickCount();
            }
            if (got < size_t(frames)) g_pump_dry.fetch_add(1);
            if (got) {
                written = fn<RingWriteFn>(kRingWriteRva)(ring, buf, uint32_t(got * 4), 0, 1);
                g_pump_bytes.fetch_add(written);
            }
            space = int32_t(got * 4);
        } else
        for (int i = 0; i < frames; ++i) {
            const bool on = ((g_tone_n / 48000) % 2) == 0;
            const int16_t v = on ? int16_t(8000.0 * std::sin(g_tone_phase)) : int16_t(0);
            buf[2 * i] = v;
            buf[2 * i + 1] = v;
            g_tone_phase += step;
            if (g_tone_phase > 6.283185307179586) g_tone_phase -= 6.283185307179586;
            ++g_tone_n;
        }
        if (kOwnTone) {
            written = fn<RingWriteFn>(kRingWriteRva)(ring, buf, uint32_t(space), 0, 1);
            g_pump_bytes.fetch_add(written);
        }
    }
    if (g_pump_logs.load() < 6) {
        g_pump_logs.fetch_add(1);
        int32_t after = 0;
        memcpy(&after, reinterpret_cast<uint8_t*>(uintptr_t(arr)) + 8, 4);
        g_log("own decoder: pump #%u on %p: ring cap %u fill %d -> wrote %u (asked %d) -> fill %d", calls, dec, cap, fill,
              written, space, after);
    }
    const DWORD now = GetTickCount();
    DWORD last = g_pump_sum.load();
    if (now - last > 30000 && g_pump_sum.compare_exchange_strong(last, now)) {
        Taken* t = taken_by_dec(uint64_t(uintptr_t(dec)));
        g_log("own decoder: %u pumps, %llu bytes written so far (%.1f s of audio), lowest fill since last %d bytes, short pumps %u, "
              "margin used %u, music ready ahead of this voice %lld frames", calls, (unsigned long long)g_pump_bytes.load(),
              double(g_pump_bytes.load()) / 192000.0, g_pump_minfill.load(), g_pump_dry.exchange(0), g_pump_low.exchange(0),
              t ? game_feed_reader_ahead(t->cursor.load()) : -1ll);
        g_pump_minfill = 0x7FFFFFFF;
    }
    return 0;
}
void own_decoder_init()
{
    const uint8_t* vt = g_base + kXApuDecVtRva;
    if (rq(vt + 5 * 8) != uint64_t(uintptr_t(g_base + kDecPumpRva))) {
        g_log("own decoder: the decoder class is not what was expected; test off");
        return;
    }
    if (!rd(vt - 8, g_myvt, sizeof g_myvt)) { g_log("own decoder: could not copy the decoder class; test off"); return; }
    g_myvt[1 + 5] = uint64_t(uintptr_t(&my_pump));
    g_orig_dtor = g_myvt[1 + 0];
    g_myvt[1 + 0] = uint64_t(uintptr_t(&my_dtor));
    g_orig_deact = g_myvt[1 + 2];
    g_myvt[1 + 2] = uint64_t(uintptr_t(&my_deact));
    std::thread(life_watch).detach();
    g_myvt_ready = true;
    g_log("own decoder: ready (Custom's song voice, asset %X, gets the plugin's pump: %s)", kCustomAsset,
          kOwnTone ? "440 Hz tone, 1 s on / 1 s off" : "your music, every Custom voice from the same live feed");
}
constexpr uint32_t kOwnAsset = 0xFF7E;      // Custom's own song number (no game song uses it)
constexpr uint32_t kOwnHash = 0x5C0570DEu;  // Custom's own sound name
// own_rec2: Custom's own wave name. The game's names keep flags in the top 3 bits (The Vault's wave 69B3F224, its
// stream 29B3F224 and 09B3F224 in the song header share the low 29 bits); the plugin's keep the same flags.
constexpr bool kOwnWave = false;  // own_rec2: an own wave name in the header -> the game rejected the header (silence)
constexpr uint32_t kOwnWaveLow = 0x05C070DEu;
constexpr uint32_t wave_name(uint32_t game) { return kOwnWave ? ((game & 0xE0000000u) | kOwnWaveLow) : game; }
alignas(16) uint8_t g_hdr_blk[0xB0];   // header probe: the plugin's copy of the song's header block
void own_decoder_take(uint8_t* v, uint64_t dec, uint32_t flags)
{
    if (!kOwnDecoder || !g_myvt_ready || !dec || !((flags >> 27) & 1)) return;
    uint16_t sid = 0xFFFF;
    memcpy(&sid, v + 0x68, 2);
    if (sid == 0xFFFF) return;
    const uint64_t tb = rq(g_base + 0xA9246E8);
    if (!tb) return;
    const uint64_t c0 = rq(reinterpret_cast<void*>(uintptr_t(tb + uint64_t(sid) * 0x868 + 0xC0)));
    uint32_t asset = 0;
    if (!c0 || !rd(reinterpret_cast<void*>(uintptr_t(c0 + 4)), &asset, 4)) return;
    static std::atomic<int> seen{0};
    if (seen.fetch_add(1) < 20) g_log("own decoder: streamed voice %p slot %04X asset %X", v, sid, asset);
    if (asset != kCustomAsset && !(kOwnSong && asset == kOwnAsset)) return;
    uint64_t* obj = reinterpret_cast<uint64_t*>(uintptr_t(dec));
    if (*obj != uint64_t(uintptr_t(g_base + kXApuDecVtRva))) {
        g_log("own decoder: Custom's voice %p has an unexpected decoder class; left alone", v);
        return;
    }
    uint32_t d4 = 0, e0 = 0;
    memcpy(&d4, reinterpret_cast<uint8_t*>(uintptr_t(dec)) + 0xD4, 4);
    memcpy(&e0, reinterpret_cast<uint8_t*>(uintptr_t(dec)) + 0xE0, 4);
    {
        Taken& t = g_tk[g_tk_n.fetch_add(1) & 7];
        t.born = GetTickCount();
        t.sid = sid;
        t.entry = v[0xBE];
        t.cursor_set = false;
        t.last_pump = 0;
        t.dec = dec;
        t.voice = v;
    }
    *obj = uint64_t(uintptr_t(&g_myvt[1]));
    {
        // The song file's length, from the slot's wave header ([blocks][block size][1][hash][samples][rate]).
        const uint64_t hdr = rq(reinterpret_cast<void*>(uintptr_t(tb + uint64_t(sid) * 0x868 + 0xD0)));
        uint32_t hs[6] = {};
        uint32_t ac = 0;
        memcpy(&ac, v + 0xAC, 4);
        if (hdr && rd(reinterpret_cast<void*>(uintptr_t(hdr)), hs, sizeof hs)) {
            static std::atomic<int> k{0};
            if (k.fetch_add(1) < 5)
                g_log("own decoder: song file: %u blocks, %u samples (%.1f s); voice starts at %u (%.1f s)", hs[0], hs[4],
                      hs[4] / 96000.0, ac, ac / 96000.0);
            if (Taken* tt = taken_by_dec(dec)) tt->total = hs[4] > 96000u * 120 ? hs[4] : 0;
        }
        if (kHeaderProbe) {
            const uint64_t hb = rq(reinterpret_cast<void*>(uintptr_t(tb + uint64_t(sid) * 0x868 + 0xC0)));
            const uint64_t hbd = hb ? rq(reinterpret_cast<void*>(uintptr_t(hb + 0xA0))) : 0;
            static std::atomic<int> k{0};
            if (k.fetch_add(1) < 10)
                g_log("header probe: Custom's slot %04X header block %llX (%s), its data %llX, slot header ptr %llX (data %+lld)",
                      sid, (unsigned long long)hb, hb == uint64_t(uintptr_t(g_hdr_blk)) ? "the plugin's" : "the game's",
                      (unsigned long long)hbd, (unsigned long long)hdr, (long long)(hdr - hbd));
        }
    }
    g_log("own decoder: TOOK Custom's voice %p (slot %04X) decoder %llX: channels %u, rate %u, dec+D4 %u, dec+E0 %u", v, sid,
          (unsigned long long)dec, unsigned(v[0x78]), unsigned(*reinterpret_cast<uint16_t*>(v + 0xBC)), d4, e0);
}

// ---- clean-up: no disk read, no track end ----------------------------------------------------------
// The block cache get (11CA840: cache, key = block << 32 | asset, ...) -> block object. For Custom's song the
// plugin answers with its own placeholder blocks: a valid header (one stream, 0xFE packets, seek table) and
// zeroed data. The data is never decoded (the plugin is the decoder), so nothing is read from the song file.
using CacheGetFn = void*(__fastcall*)(void* cache, uint64_t key, uint32_t a3, uint32_t a4, uint8_t prio);
CacheGetFn o_cache_get = nullptr;
alignas(16) uint8_t g_blk[4][0xB0];
uint8_t* g_blk_data = nullptr;
std::atomic<int> g_blk_logs{0};
void own_blocks_init()
{
    g_blk_data = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x80000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!g_blk_data) return;
    uint32_t* h = reinterpret_cast<uint32_t*>(g_blk_data);
    h[0] = 0xFFFFFFFFu;    // stream descriptor marker (0x18-byte descriptors)
    h[1] = 0xFE;           // 2 KB packets in the block
    h[2] = 0;
    h[3] = 0x2CA600;       // samples (all channels) in the block, as the game's own blocks
    h[4] = 0;
    h[5] = 0;
    uint32_t* seek = h + 6;   // seek table: 0xFE entries
    for (uint32_t i = 0; i < 0xFE; ++i) seek[i] = i * (0x2CA600u / 0xFE);
    for (int b = 0; b < 4; ++b) {
        uint8_t* o = g_blk[b];
        memset(o, 0, sizeof g_blk[b]);
        const uint64_t key = (uint64_t(b) << 32) | kCustomAsset;
        memcpy(o + 4, &key, 8);
        const uint32_t st = 4, ref = 0x100000, sz = 0x2290, bs = 0x80000;
        memcpy(o + 0xC, &st, 4);
        memcpy(o + 0x8C, &ref, 4);
        memcpy(o + 0x90, &sz, 4);
        memcpy(o + 0x98, &bs, 4);
        const uint64_t dp = uint64_t(uintptr_t(g_blk_data));
        memcpy(o + 0xA0, &dp, 8);
    }
}
// ---- own song ---------------------------------------------------------------------------------------
// Custom's track names its sound by hash (track record +0xC). The hash leads (4DD3330) to a ref into the sound store,
// a streaming sound record (type 0x08) with its wave record (type 0x0C) inline at +0x19: song number (u16 at +2) and
// wave id. At the first Custom track start the plugin copies that record (from the game's memory, as a template) into
// a chunk of its own added to the sound store, gives it Custom's own song number, and from then on passes Custom's own
// sound name. The song's header block (block -1) and audio blocks are answered by the plugin, so the game never opens
// a song file for Custom.
void* rec_store(int i);
uint8_t* rec_find(void* store, uint32_t ref);
using HashRefFn0 = void(__fastcall*)(uint32_t hash, uint32_t* ref);
HashRefFn0 o_hash_ref = nullptr;
std::atomic<uint32_t> g_own_ref{0};
std::atomic<bool> g_own_ready{false};
std::atomic<bool> g_own_failed{false};
uint8_t* g_song_mem = nullptr;
uint8_t* g_own_hdr = nullptr;
alignas(16) uint8_t g_own_hdr_blk[0xB0];
constexpr uint32_t kOwnBlockCount = 0xA5;
uint8_t (*g_oblk)[0xB0] = nullptr;
void __fastcall d_hash_ref(uint32_t hash, uint32_t* ref)
{
    if (hash == kOwnHash && g_own_ready.load()) { *ref = g_own_ref.load(); return; }
    o_hash_ref(hash, ref);
}
// Custom's song header, built from the layout of the game's own song containers ("ADAT"): one stream, 165 blocks
// of 512 KB, 48 kHz, the same codec as the radio's songs, a seek table and no markers. No audio in it.
void own_build_header()
{
    g_own_hdr = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x6000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!g_own_hdr) return;
    static const uint32_t table[18] = {0x54414441, 0xFF250001, 0x00000002, 0x00000048, 0x00030000, 0x04408737,
                                       0x00000000, 0xE38FAA84, 0x60000000, wave_name(0x29B3F224), 0xC00002DC, 0x48000001,
                                       0x00002290, 0x55524100, 0x40000048, 0xA3000029, 0x000002F8, 0xBD000000};
    memcpy(g_own_hdr, table, sizeof table);   // the last entry: the marker chunk, with size 0
    uint32_t* seek = reinterpret_cast<uint32_t*>(g_own_hdr + 0x48);
    for (uint32_t i = 0; i < kOwnBlockCount; ++i) seek[i] = i * 0x2CA600u;
    const uint32_t fmt[7] = {kOwnBlockCount, 0x80000, 1, wave_name(0x09B3F224), 0x1CB0D940, 0xBB80FF9A, 0xFFFF020B};
    memcpy(g_own_hdr + 0x2DC, fmt, sizeof fmt);
    uint8_t* o = g_own_hdr_blk;
    memset(o, 0, 0xB0);
    auto put32 = [&](uint32_t off, uint32_t v) { memcpy(o + off, &v, 4); };
    put32(0x0, 0x00C00000);
    const uint64_t key = (uint64_t(0xFFFFFFFFu) << 32) | kOwnAsset;
    memcpy(o + 4, &key, 8);
    put32(0xC, 4);
    put32(0x10, 0x80);
    put32(0x18, 0x10);
    put32(0x20, 0xFFFFFFFFu);
    put32(0x30, 0x6000); put32(0x38, 0x6000); put32(0x50, 0x6000); put32(0x58, 0x6000); put32(0x94, 0x6000);
    put32(0x70, 0xFFFFFFFFu); put32(0x80, 0xFFFFFFFFu); put32(0x84, 0xFFFFFFFFu);
    put32(0x8C, 0x100000);
    const uint64_t dp = uint64_t(uintptr_t(g_own_hdr));
    memcpy(o + 0xA0, &dp, 8);
    put32(0xA8, 0x080081FF);
}
// The sound prepare (8404B0: sound, wave slot, ...), called by the track start right after the sound is created:
// for Custom's track (flag set around the track start on this thread) the streaming-wave child (type 0xC) gets
// Custom's song number before the sound opens its song (43D3310 reads child +0x130 while sound +0x1C0 is unset).
thread_local bool tl_custom_start = false;
std::atomic<bool> g_rec_ready{false};
std::atomic<bool> g_rec_off{false};
using SongPrepareFn = uint64_t(__fastcall*)(void* sound, void* slot, uint64_t a3, uint64_t a4);
SongPrepareFn o_song_prepare = nullptr;
uint64_t __fastcall d_song_prepare(void* sound, void* slot, uint64_t a3, uint64_t a4)
{
    if (tl_custom_start && g_own_ready.load() && sound) {
        uint8_t* ch = fn<uint8_t*(__fastcall*)(void*, uint32_t, uint32_t)>(0x5181870)(sound, 0xC, 0);
        uint32_t a130 = 0, a100 = 0, s1c0 = 0;
        if (ch) { rd(ch + 0x130, &a130, 4); rd(ch + 0x100, &a100, 4); }
        rd(static_cast<uint8_t*>(sound) + 0x1C0, &s1c0, 4);
        static std::atomic<int> k{0};
        const bool kk = k.fetch_add(1) < 12;
        static std::atomic<int> dumps{0};
        if (ch && dumps.fetch_add(1) < 2) dump_bytes("own song: wave child +100 (before prepare)", ch + 0x100, 0x38);
        const bool rec_on = kOwnRec && g_rec_ready.load() && !g_rec_off.load();
        if (ch && (a130 == kCustomAsset || (rec_on && a130 != kOwnAsset))) {
            const uint32_t own = kOwnAsset;
            memcpy(ch + 0x130, &own, 4);
            if (a100 == kCustomAsset) memcpy(ch + 0x100, &own, 4);
            if (s1c0 == kCustomAsset) memcpy(static_cast<uint8_t*>(sound) + 0x1C0, &own, 4);
            if (kk) g_log("own song: Custom's sound %p gets song number %X (was %X; sound +1C0 %X)", sound, kOwnAsset, a130, s1c0);
        } else if (kk) {
            g_log("own song: Custom's sound %p not changed (wave child %p, song %X, sound +1C0 %X)", sound, ch, a130, s1c0);
        }
    }
    return o_song_prepare(sound, slot, a3, a4);
}
void own_song_prepare(uint32_t hash)
{
    if (g_own_ready.load() || g_own_failed.load() || (kOwnSongRecords && !o_hash_ref)) return;
    g_own_failed = true;   // until it all worked
    if (!kOwnSongRecords) {
        // own_song2: no records; only the song (header and blocks) is the plugin's, and Custom's live sound object
        // gets the song number when it is prepared (d_prepare).
        own_build_header();
        g_oblk = static_cast<uint8_t(*)[0xB0]>(VirtualAlloc(nullptr, kOwnBlockCount * 0xB0, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!g_own_hdr || !g_oblk || !g_blk_data) { g_log("own song: memory for the song failed"); return; }
        for (uint32_t b = 0; b < kOwnBlockCount; ++b) {
            uint8_t* o = g_oblk[b];
            const uint64_t key = (uint64_t(b) << 32) | kOwnAsset;
            memcpy(o + 4, &key, 8);
            const uint32_t st4 = 4, big = 0x100000, sz = 0x2290, bs = 0x80000;
            memcpy(o + 0xC, &st4, 4);
            memcpy(o + 0x8C, &big, 4);
            memcpy(o + 0x90, &sz, 4);
            memcpy(o + 0x98, &bs, 4);
            const uint64_t dp = uint64_t(uintptr_t(g_blk_data));
            memcpy(o + 0xA0, &dp, 8);
        }
        g_own_failed = false;
        g_own_ready = true;
        g_log("own song: READY: song number %X with the plugin's own header and blocks (Custom's sound objects get it when prepared)", kOwnAsset);
        return;
    }
    uint32_t ref = 0xFFFFFFFFu;
    o_hash_ref(hash, &ref);
    void* st = nullptr;
    uint8_t* rec = nullptr;
    int si = -1;
    for (int i = 0; i < 8 && !rec; ++i)
        if (void* s2 = rec_store(i))
            if (uint8_t* r = rec_find(s2, ref)) {
                uint8_t h[0x20] = {};
                uint16_t a = 0;
                if (rd(r, h, 0x20) && h[0] == 0x08 && h[0x19] == 0x0C && rd(r + 0x1B, &a, 2) && a == kCustomAsset) {
                    rec = r; st = s2; si = i;
                }
            }
    if (!rec) {
        g_log("own song: Custom's sound record (hash %08X, ref %08X) not as expected; Custom keeps The Vault's song", hash, ref);
        return;
    }
    g_song_mem = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!g_song_mem || !rd(rec, g_song_mem + 0x100, 0x2E)) { g_log("own song: record copy failed"); return; }
    const uint16_t own = uint16_t(kOwnAsset);
    memcpy(g_song_mem + 0x100 + 0x1B, &own, 2);
    // The plugin's chunk, added to the sound store (the chunk table is copied one entry larger; the old one stays).
    uint16_t n = 0;
    uint64_t arr = 0;
    rd(static_cast<uint8_t*>(st) + 0x60, &n, 2);
    rd(static_cast<uint8_t*>(st) + 0x58, &arr, 8);
    if (!n || n >= 250 || !arr) { g_log("own song: sound store not as expected (%u chunks)", n); return; }
    uint8_t* na = static_cast<uint8_t*>(VirtualAlloc(nullptr, (n + 1u) * 0xF8u, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!na || !rd(reinterpret_cast<void*>(uintptr_t(arr)), na, n * 0xF8u)) { g_log("own song: chunk table copy failed"); return; }
    uint8_t* e = na + n * 0xF8u;
    memcpy(e, na, 0xF8);
    const uint64_t base = uint64_t(uintptr_t(g_song_mem));
    const uint32_t size = 0x1000;
    memcpy(e + 0x10, &base, 8);
    memcpy(e + 0x18, &size, 4);
    e[0xF1] = 1;
    const uint64_t nap = uint64_t(uintptr_t(na));
    memcpy(static_cast<uint8_t*>(st) + 0x58, &nap, 8);
    MemoryBarrier();
    const uint16_t n1 = uint16_t(n + 1);
    memcpy(static_cast<uint8_t*>(st) + 0x60, &n1, 2);
    const uint32_t myref = (uint32_t(n) << 24) | 0x100;
    uint8_t* back = rec_find(st, myref);
    if (back != g_song_mem + 0x100) { g_log("own song: the plugin's chunk does not resolve (%p); Custom keeps The Vault's song", back); return; }
    own_build_header();
    g_oblk = static_cast<uint8_t(*)[0xB0]>(VirtualAlloc(nullptr, kOwnBlockCount * 0xB0, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!g_own_hdr || !g_oblk || !g_blk_data) { g_log("own song: memory for the song failed"); return; }
    for (uint32_t b = 0; b < kOwnBlockCount; ++b) {
        uint8_t* o = g_oblk[b];
        const uint64_t key = (uint64_t(b) << 32) | kOwnAsset;
        memcpy(o + 4, &key, 8);
        const uint32_t st4 = 4, big = 0x100000, sz = 0x2290, bs = 0x80000;
        memcpy(o + 0xC, &st4, 4);
        memcpy(o + 0x8C, &big, 4);
        memcpy(o + 0x90, &sz, 4);
        memcpy(o + 0x98, &bs, 4);
        const uint64_t dp = uint64_t(uintptr_t(g_blk_data));
        memcpy(o + 0xA0, &dp, 8);
    }
    g_own_ref = myref;
    g_own_failed = false;
    g_own_ready = true;
    dump_bytes("own song: Custom's sound record", g_song_mem + 0x100, 0x2E);
    g_log("own song: READY: Custom's sound %08X -> ref %08X (store %d, chunk %u), song number %X with its own header; "
          "The Vault's sound was %08X (ref %08X)", kOwnHash, myref, si, unsigned(n), kOwnAsset, hash, ref);
}

// Header probe. The slot loads a song with 43B2580: slot +0xC0 = this cache get with block index -1, the song's
// header block (20CDFE0 then wants its state 4 and slot +0xD0 set). The first time The Vault's header comes back
// loaded, the plugin logs it and keeps a copy; from then on it answers block -1 itself, so nothing at all is read
// from the song file.
uint8_t* g_hdr_data = nullptr;
uint32_t g_hdr_size = 0;
std::atomic<bool> g_hdr_ready{false};
std::atomic<int> g_hdr_logs{0};
void hdr_note(void* r)
{
    uint8_t* o = static_cast<uint8_t*>(r);
    uint32_t st = 0, ref = 0, s30 = 0, s38 = 0;
    uint64_t key = 0, data = 0;
    rd(o + 4, &key, 8); rd(o + 0xC, &st, 4); rd(o + 0x8C, &ref, 4); rd(o + 0x30, &s30, 4); rd(o + 0x38, &s38, 4);
    rd(o + 0xA0, &data, 8);
    const int nlog = g_hdr_logs.fetch_add(1);
    if (nlog < 8)
        g_log("header probe: the game's header block %p: key %llX state %u ref %u size +30 %X +38 %X data %llX", r,
              (unsigned long long)key, st, ref, s30, s38, (unsigned long long)data);
    if (nlog < 2) {
        if (data) dump_bytes("header probe: header data", reinterpret_cast<void*>(uintptr_t(data)), 0x60);
        dump_bytes("header probe: header block object", r, 0xB0);
    }
    if (st != 4 || !data || g_hdr_ready.load()) return;
    // The header block keeps its size at +0x30 (0x6000 for The Vault's show; the audio blocks use +0x98).
    const uint32_t n = (s30 && s30 <= 0x100000) ? s30 : (s38 && s38 <= 0x100000 ? s38 : 0);
    if (!n) { g_log("header probe: header size not understood (+30 %X, +38 %X); not copied", s30, s38); return; }
    uint8_t* copy = static_cast<uint8_t*>(VirtualAlloc(nullptr, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!copy || !rd(reinterpret_cast<void*>(uintptr_t(data)), copy, n)) { g_log("header probe: header copy failed"); return; }
    // The whole block object is copied (any field the game reads is there), then made the plugin's: its own data,
    // loaded, and a user count that never runs down (so the game never frees or unlinks it).
    if (!rd(r, g_hdr_blk, sizeof g_hdr_blk)) { g_log("header probe: header block unreadable"); return; }
    const uint32_t st4 = 4, big = 0x100000;
    memcpy(g_hdr_blk + 0xC, &st4, 4);
    memcpy(g_hdr_blk + 0x8C, &big, 4);
    const uint64_t cp = uint64_t(uintptr_t(copy));
    memcpy(g_hdr_blk + 0xA0, &cp, 8);
    g_hdr_data = copy;
    g_hdr_size = n;
    g_hdr_ready = true;
    g_log("header probe: copied The Vault's header (%u bytes); from now on the plugin answers it", n);
    HMODULE me = nullptr;
    wchar_t path[MAX_PATH] = {};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&hdr_note), &me) &&
        GetModuleFileNameW(me, path, MAX_PATH)) {
        std::wstring f(path);
        f = f.substr(0, f.find_last_of(L"\\/") + 1) + L"gta6-custom-radio\\vault_header.bin";
        if (FILE* fp = _wfopen(f.c_str(), L"wb")) {
            fwrite(copy, 1, n, fp);
            fclose(fp);
            g_log("header probe: header saved to plugins\\gta6-custom-radio\\vault_header.bin");
        }
    }
}
void* __fastcall d_cache_get(void* cache, uint64_t key, uint32_t a3, uint32_t a4, uint8_t prio)
{
    if (kOwnSong && uint32_t(key) == kOwnAsset && g_own_ready.load()) {
        const uint32_t b = uint32_t(key >> 32);
        static std::atomic<int> k{0};
        const int kk = k.fetch_add(1);
        if (b == 0xFFFFFFFFu) {
            const uint32_t big = 0x100000;
            memcpy(g_own_hdr_blk + 0x8C, &big, 4);
            if (kk < 20) g_log("own song: Custom's song header answered by the plugin");
            return g_own_hdr_blk;
        }
        uint8_t* o = g_oblk[b % kOwnBlockCount];
        const uint32_t big = 0x100000;
        memcpy(o + 0x8C, &big, 4);
        if (kk < 20) g_log("own song: block %u of Custom's song answered by the plugin", b);
        return o;
    }
    if (kHeaderProbe && uint32_t(key) == kCustomAsset && uint32_t(key >> 32) == 0xFFFFFFFFu) {
        if (g_hdr_ready.load()) {
            uint32_t ref = 0x100000;
            memcpy(g_hdr_blk + 0x8C, &ref, 4);
            static std::atomic<int> k{0};
            if (k.fetch_add(1) < 12) g_log("header probe: Custom's song header answered by the plugin (no disk read)");
            return g_hdr_blk;
        }
        void* r = o_cache_get(cache, key, a3, a4, prio);
        if (r) hdr_note(r);
        else g_log("header probe: the game's header request returned nothing yet");
        return r;
    }
    if (g_blk_data && uint32_t(key) == kCustomAsset && (key >> 32) < 4) {
        const uint32_t b = uint32_t(key >> 32);
        uint32_t ref = 0x100000;
        memcpy(g_blk[b] + 0x8C, &ref, 4);   // never runs down to zero
        if (g_blk_logs.fetch_add(1) < 12) g_log("own decoder: block %u of Custom's song answered by the plugin (no disk read)", b);
        return g_blk[b];
    }
    return o_cache_get(cache, key, a3, a4, prio);
}
// The track end check (player vtable [12], 245AEE0): ends the track when the station clock reaches its end.
// Custom's track is the plugin's endless song: skipped for Custom's player.
using TrackEndFn = uint64_t(__fastcall*)(void* player);
TrackEndFn o_track_end = nullptr;
std::atomic<int> g_keep_logs{0};
uint64_t __fastcall d_track_end(void* player)
{
    static std::atomic<int> s_any{0};
    if (s_any.fetch_add(1) < 3) g_log("own decoder: track end check called (player %p)", player);
    if (player && rq(player) == uint64_t(uintptr_t(g_base + kPlayerVtRva))) {
        const char* how = "";
        uint8_t* pl = static_cast<uint8_t*>(player);
        const uint64_t slot = rq(pl + 0x78);
        const uint64_t station = slot ? rq(reinterpret_cast<void*>(uintptr_t(slot))) : 0;
        const uintptr_t clone = wheel_clone();
        (void)how;
        if (clone && station == clone) {
            double end = 0;
            rd(pl + 0x70, &end, 8);
            const uint64_t st = rq(pl + 0x78);
            uint16_t idx = 0;
            if (st) rd(reinterpret_cast<uint8_t*>(uintptr_t(st)) + 8, &idx, 2);
            static double s_logged_end = -1;
            if (end != s_logged_end && g_keep_logs.fetch_add(1) < 20) {
                s_logged_end = end;
                g_log("own decoder: Custom's track end (%.1f) checked: kept playing (endless song)", end);
            }
            // As the game's own "not yet" path: it returns the station clock entry.
            return uint64_t(uintptr_t(fn<void*(__fastcall*)(uint32_t)>(0x51D3C40)(idx)));
        }
    }
    return o_track_end(player);
}

// Fast-end test, on the track start (245BA80: player, hash, &handle, params, 4 more on the stack). The start offset
// there is clock - start + [player+0x88]: the test raises +0x88 so Custom's track starts 90 s before its end, and
// brings the track's end time (+0x70) to 90 s from now, so both 83-minute events come within two minutes.
using TrackStartFn = uint64_t(__fastcall*)(void*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
TrackStartFn o_track_start = nullptr;
std::atomic<uint8_t*> g_fe_player{nullptr};
std::atomic<const double*> g_fe_clock{nullptr};
std::atomic<bool> g_fe_end_done{false};
void fe_log(const char* what, uint8_t* pl, const double* clk)
{
    double len = 0, start = 0, end = 0, x88 = 0;
    rd(pl + 0x350, &len, 8); rd(pl + 0x80, &start, 8); rd(pl + 0x70, &end, 8); rd(pl + 0x88, &x88, 8);
    g_log("fast end: %s: player %p clock %.1f start %.1f end %.1f +88 %.1f length %.1f", what, pl, clk ? *clk : -1.0, start,
          end, x88, len);
}
void fe_pull_end()
{
    uint8_t* pl = g_fe_player.load();
    const double* clk = g_fe_clock.load();
    if (!pl || !clk || g_fe_end_done.load()) return;
    double end = 0;
    rd(pl + 0x70, &end, 8);
    const double now = *clk;
    if (end <= 0 || end - now < 120.0) return;
    const double ne = now + 90.0;
    memcpy(pl + 0x70, &ne, 8);
    g_fe_end_done = true;
    g_log("fast end: Custom's track end %.1f -> %.1f (clock %.1f): the track's end time comes in 90 s", end, ne, now);
}
// Record probe. Metadata refs are (chunk << 24) | offset into the store's loaded chunks (4DD3390: store+0x58 array
// of 0xF8-byte chunk entries, +0x10 base, +0x18 size; bounds-checked, returns 0 when not valid); 4DD3330 turns a
// name hash into a ref. Starting at Custom's track (player +0x2F8, sound name hash at +0xC), each dword of a record
// is tried as a ref and as a hash, two levels deep, and any record holding the asset id F8D is reported.
using RefFindFn = uint8_t*(__fastcall*)(void* store, uint32_t ref);
using HashRefFn = void(__fastcall*)(uint32_t hash, uint32_t* ref);
std::atomic<int> g_rec_runs{0};
int g_rec_found = 0;
uint8_t* rec_find(void* store, uint32_t ref) { return ref + 2 >= 3 ? fn<RefFindFn>(0x4DD3390)(store, ref) : nullptr; }
// The record stores (4DDB100(i), filled at runtime): those that look sane (chunk table and a small chunk count).
void* rec_store(int i)
{
    void* st = fn<void*(__fastcall*)(int)>(0x4DDB100)(i);
    if (!st) return nullptr;
    uint16_t n = 0;
    uint64_t tab = 0;
    if (!rd(static_cast<uint8_t*>(st) + 0x60, &n, 2) || !rd(static_cast<uint8_t*>(st) + 0x58, &tab, 8) || !n || n > 64 || !tab)
        return nullptr;
    return st;
}
uint8_t* rec_find_any(uint32_t ref, int* which)
{
    for (int i = 0; i < 8; ++i)
        if (void* st = rec_store(i))
            if (uint8_t* r = rec_find(st, ref)) { if (which) *which = i; return r; }
    return nullptr;
}
using HandleSoundFn = uint8_t*(__fastcall*)(void* handle);
using ChildFn = uint8_t*(__fastcall*)(void* sound, uint32_t type, uint32_t flag);
// After the track start: the game's own sound object for Custom's track, its metadata and its streaming-wave child
// (type 0xC, asset at +0x130), with their metadata.
void record_probe_after(uint8_t* pl)
{
    static std::atomic<int> k{0};
    if (k.fetch_add(1) >= 2) return;
    uint8_t* snd = fn<HandleSoundFn>(0x4DA31B0)(pl + 0x340);
    g_log("record probe: Custom's sound object %p", snd);
    if (!snd) return;
    dump_bytes("record probe: sound object", snd, 0x40);
    const uint64_t md = rq(snd + 0x18);
    g_log("record probe: sound metadata %llX", (unsigned long long)md);
    if (md) dump_bytes("record probe: sound metadata", reinterpret_cast<void*>(uintptr_t(md)), 0x80);
    uint8_t* ch = fn<ChildFn>(0x5181870)(snd, 0xC, 0);
    uint32_t asset = 0;
    if (ch) rd(ch + 0x130, &asset, 4);
    g_log("record probe: streaming-wave child %p, asset %X", ch, asset);
    if (!ch) return;
    dump_bytes("record probe: wave child object", ch, 0x140);
    const uint64_t cmd = rq(ch + 0x18);
    g_log("record probe: wave child metadata %llX", (unsigned long long)cmd);
    if (cmd) dump_bytes("record probe: wave child metadata", reinterpret_cast<void*>(uintptr_t(cmd)), 0x80);
}
void rec_walk(void* store, uint8_t* rec, const char* path, int depth)
{
    uint8_t b[0x200] = {};
    if (!rd(rec, b, sizeof b)) return;
    for (int i = 0; i + 4 <= int(sizeof b); i += 4) {
        uint32_t d;
        memcpy(&d, b + i, 4);
        if (d == kCustomAsset)
            g_log("record probe: ASSET %X at %s +%X (record %p, type %02X)", kCustomAsset, path, i, rec, b[0]);
    }
    if (depth >= 2) return;
    for (int i = 4; i + 4 <= 0x80; i += 4) {
        uint32_t d;
        memcpy(&d, b + i, 4);
        if (!d || d == 0xFFFFFFFFu) continue;
        uint8_t* c = rec_find(store, d);
        const char* how = "ref";
        int which = -1;
        if (!c) { c = rec_find_any(d, &which); how = "ref (other store)"; }
        if (!c) {
            uint32_t ref = 0xFFFFFFFFu;
            fn<HashRefFn>(0x4DD3330)(d, &ref);
            if (ref != 0xFFFFFFFFu) { c = rec_find(store, ref); how = "hash"; if (!c) { c = rec_find_any(ref, &which); how = "hash (other store)"; } }
        }
        if (!c || c == rec || g_rec_found > 40) continue;
        ++g_rec_found;
        char sub[96];
        snprintf(sub, sizeof sub, "%s+%X(%s %08X)", path, i, how, d);
        uint8_t t = 0;
        rd(c, &t, 1);
        g_log("record probe: %s -> record %p type %02X", sub, c, t);
        dump_bytes(sub, c, 0x60);
        rec_walk(store, c, sub, depth + 1);
    }
}
void record_probe(uint8_t* pl)
{
    if (g_rec_runs.fetch_add(1) >= 2) return;
    g_rec_found = 0;
    const uint64_t trk = rq(pl + 0x2F8), t2 = rq(pl + 0x2F0);
    g_log("record probe: Custom's player %p, track metadata %llX, +2F0 %llX", pl, (unsigned long long)trk, (unsigned long long)t2);
    if (trk) dump_bytes("record probe: track +2F8", reinterpret_cast<void*>(uintptr_t(trk)), 0x40);
    if (t2) dump_bytes("record probe: +2F0", reinterpret_cast<void*>(uintptr_t(t2)), 0x40);
    if (!trk) return;
    void* store = fn<void*(__fastcall*)(int)>(0x4DDB100)(2);
    uint32_t hash = 0, ref = 0xFFFFFFFFu;
    rd(reinterpret_cast<void*>(uintptr_t(trk + 0xC)), &hash, 4);
    fn<HashRefFn>(0x4DD3330)(hash, &ref);
    uint8_t* rec = (store && ref != 0xFFFFFFFFu) ? rec_find(store, ref) : nullptr;
    uint16_t nchunks = 0;
    if (store) rd(static_cast<uint8_t*>(store) + 0x60, &nchunks, 2);
    g_log("record probe: store %p (%u chunks), sound hash %08X -> ref %08X -> record %p", store, nchunks, hash, ref, rec);
    for (int i = 0; i < 8; ++i) {
        void* st = rec_store(i);
        uint16_t n = 0;
        if (st) rd(static_cast<uint8_t*>(st) + 0x60, &n, 2);
        uint8_t* direct = st ? rec_find(st, hash) : nullptr;
        uint8_t* viahash = (st && ref != 0xFFFFFFFFu) ? rec_find(st, ref) : nullptr;
        g_log("record probe: store %d %p (%u chunks): sound id as ref -> %p, via hash -> %p", i, st, n, direct, viahash);
        if (direct) dump_bytes("record probe: sound record (direct)", direct, 0x80);
        if (direct && !rec) { rec = direct; store = st; }
    }
    if (!rec) return;
    dump_bytes("record probe: sound record", rec, 0x80);
    rec_walk(store, rec, "sound", 0);
    rec_walk(store, reinterpret_cast<uint8_t*>(uintptr_t(trk)), "track", 1);
    g_log("record probe: done (%d records followed)", g_rec_found);
}
// Track probe: the station's runtime track lists (pointer +0x3B8 / count +0x3C0 / +0x3C8, and +0x3D0/+0x3D8/+0x3E0).
// The first is a hash table: buckets of nodes {u32 key, +8 value, +0x10 next}; a value is {+4 count, +8 entries of
// 0x10 bytes}, an entry starts with a pointer to an object with a name hash at +0x44 (1CC4A0).
uint32_t rd32p(uintptr_t a) { uint32_t v = 0; rd(reinterpret_cast<void*>(a), &v, 4); return v; }
void track_probe_list(const char* tag, uintptr_t tab, uint32_t cnt)
{
    g_log("track probe: %s: table %llX, %u buckets", tag, (unsigned long long)tab, cnt);
    if (!tab || cnt > 64) return;
    int nodes = 0;
    for (uint32_t i = 0; i < cnt; ++i) {
        uint64_t nd = rq(reinterpret_cast<void*>(tab + 8ull * i));
        for (int depth = 0; nd && depth < 8 && nodes < 24; ++depth, ++nodes) {
            uint32_t key = 0;
            rd(reinterpret_cast<void*>(uintptr_t(nd)), &key, 4);
            const uint64_t val = rq(reinterpret_cast<void*>(uintptr_t(nd + 8)));
            g_log("track probe: %s bucket %u node %llX key %08X value %llX", tag, i, (unsigned long long)nd, key, (unsigned long long)val);
            char t[96];
            snprintf(t, sizeof t, "track probe: %s node %08X", tag, key);
            dump_bytes(t, reinterpret_cast<void*>(uintptr_t(nd)), 0x20);
            if (val) {
                snprintf(t, sizeof t, "track probe: %s value of %08X", tag, key);
                dump_bytes(t, reinterpret_cast<void*>(uintptr_t(val)), 0x20);
                uint32_t n = 0;
                rd(reinterpret_cast<void*>(uintptr_t(val + 4)), &n, 4);
                const uint64_t arr = rq(reinterpret_cast<void*>(uintptr_t(val + 8)));
                for (uint32_t j = 0; arr && j < n && j < 6; ++j) {
                    const uint64_t ent = arr + 0x10ull * j;
                    snprintf(t, sizeof t, "track probe: %s %08X entry %u", tag, key, j);
                    dump_bytes(t, reinterpret_cast<void*>(uintptr_t(ent)), 0x10);
                    const uint64_t obj = rq(reinterpret_cast<void*>(uintptr_t(ent)));
                    if (obj) {
                        snprintf(t, sizeof t, "track probe: %s %08X entry %u object", tag, key, j);
                        dump_bytes(t, reinterpret_cast<void*>(uintptr_t(obj)), 0x80);
                    }
                }
            }
            nd = rq(reinterpret_cast<void*>(uintptr_t(nd + 0x10)));
        }
    }
}
// Leftovers probe: Custom's second table (+0x3D0: buckets of nodes {key, value, next}; value {count, cap, entries of
// 0x10 with a record pointer at +8}). Logged at Custom's first track start and at later starts at least 60 s apart.
void list2_summary(const char* when)
{
    const uintptr_t st = wheel_clone();
    if (!st) return;
    const uintptr_t tab = uintptr_t(rq(reinterpret_cast<void*>(st + 0x3D0)));
    const uint32_t cnt = rd32p(st + 0x3D8);
    g_log("leftovers: Custom's second table (%s): %llX, %u buckets", when, (unsigned long long)tab, cnt);
    if (!tab || cnt > 64) return;
    int nodes = 0;
    for (uint32_t i = 0; i < cnt; ++i)
        for (uint64_t nd = rq(reinterpret_cast<void*>(tab + 8ull * i)); nd && nodes < 40; nd = rq(reinterpret_cast<void*>(uintptr_t(nd + 0x10))), ++nodes) {
            uint32_t key = 0, n = 0, cap = 0;
            rd(reinterpret_cast<void*>(uintptr_t(nd)), &key, 4);
            const uint64_t val = rq(reinterpret_cast<void*>(uintptr_t(nd + 8)));
            if (val) { rd(reinterpret_cast<void*>(uintptr_t(val)), &n, 4); rd(reinterpret_cast<void*>(uintptr_t(val + 4)), &cap, 4); }
            const uint64_t arr = val ? rq(reinterpret_cast<void*>(uintptr_t(val + 8))) : 0;
            char line[512];
            int o = snprintf(line, sizeof line, "leftovers:   %08X count %u cap %u:", key, n, cap);
            for (uint32_t j = 0; arr && j < n && j < 16 && o < 440; ++j) {
                uint8_t e[0x10] = {};
                if (!rd(reinterpret_cast<void*>(uintptr_t(arr + 0x10ull * j)), e, 0x10)) break;
                uint64_t ptr = 0, t0 = 0;
                memcpy(&t0, e, 8);
                memcpy(&ptr, e + 8, 8);
                if (!ptr && !t0) continue;
                uint32_t h[3] = {};
                if (ptr) rd(reinterpret_cast<void*>(uintptr_t(ptr)), h, 12);
                double tv = 0;
                memcpy(&tv, &t0, 8);
                o += snprintf(line + o, sizeof line - o, " [%u: t %.1f rec %llX %08X %08X]", j, tv, (unsigned long long)ptr, h[0], h[2]);
            }
            g_log("%s", line);
        }
}
void left_probe_start()
{
    static std::atomic<int> dumps{0};
    static std::atomic<DWORD> last{0};
    const DWORD now = GetTickCount();
    if (dumps.load() >= 3 || (dumps.load() > 0 && now - last.load() < 60000)) return;
    const int d = dumps.fetch_add(1);
    last = now;
    char w[48];
    snprintf(w, sizeof w, "Custom track start #%d", d + 1);
    list2_summary(w);
}
void left_probe_ids()
{
    for (uint32_t id : {0x002000B2u, 0x0012B423u, 0x0012B424u, 0x00202359u}) {
        uint32_t name = 0xFFFFFFFFu, ref = 0xFFFFFFFFu;
        const bool hn = fn<bool(__fastcall*)(uint32_t, uint32_t*)>(0x4E66290)(id, &name);
        fn<void(__fastcall*)(uint32_t, uint32_t*)>(0x4DD3330)(id, &ref);
        g_log("leftovers: id %08X: name %s%08X, ref %08X", id, hn ? "" : "(none) ", name, ref);
        for (int i = 0; i < 8 && ref + 2 >= 3; ++i)
            if (void* st = rec_store(i))
                if (uint8_t* r = rec_find(st, ref)) {
                    char t[64];
                    snprintf(t, sizeof t, "leftovers: id %08X in store %d", id, i);
                    dump_bytes(t, r, 0x40);
                }
    }
}
void track_probe(uint8_t* pl)
{
    static std::atomic<int> k{0};
    if (k.fetch_add(1) >= 1) return;
    const uintptr_t st = wheel_clone();
    if (!st) return;
    dump_bytes("track probe: Custom station +3A0", reinterpret_cast<void*>(st + 0x3A0), 0x60);
    track_probe_list("list 1", uintptr_t(rq(reinterpret_cast<void*>(st + 0x3B8))), rd32p(st + 0x3C0));
    track_probe_list("list 2", uintptr_t(rq(reinterpret_cast<void*>(st + 0x3D0))), rd32p(st + 0x3D8));
    dump_bytes("track probe: Custom's player +2C0", pl + 0x2C0, 0xA0);
    const uint64_t trk = rq(pl + 0x2F8);
    if (trk) dump_bytes("track probe: track record", reinterpret_cast<void*>(uintptr_t(trk)), 0x60);
    double len = 0, start = 0;
    rd(pl + 0x350, &len, 8);
    rd(pl + 0x80, &start, 8);
    g_log("track probe: player length %.2f start %.2f, track record %llX", len, start, (unsigned long long)trk);
}
// Lookup trace: which lookup functions resolve Custom's ids and refs, and from where.
std::atomic<uint32_t> g_watch[32];
std::atomic<int> g_watch_n{0};
std::atomic<int> g_trace_logs{0};
std::atomic<bool> g_trace_on{false};
bool watched(uint32_t v)
{
    if (!g_trace_on.load(std::memory_order_relaxed) || v + 2 < 3) return false;
    const int n = g_watch_n.load(std::memory_order_relaxed);
    for (int i = 0; i < n && i < 32; ++i)
        if (g_watch[i].load(std::memory_order_relaxed) == v) return true;
    return false;
}
void watch_add_seed(uint32_t v)
{
    const int i = g_watch_n.load();
    if (i >= 32) return;
    g_watch[i] = v;
    g_watch_n = i + 1;
}
void watch_add(uint32_t v)
{
    if (v + 2 < 3 || watched(v)) return;
    const int i = g_watch_n.load();
    if (i >= 32) return;
    g_watch[i] = v;
    g_watch_n = i + 1;
}
std::atomic<uint64_t> g_trace_seen[512];
bool trace_new(uint64_t key)
{
    if (!key) key = 1;
    for (auto& s : g_trace_seen) {
        uint64_t cur = s.load(std::memory_order_relaxed);
        if (cur == key) return false;
        if (!cur) {
            if (s.compare_exchange_strong(cur, key)) return true;
            if (cur == key) return false;
        }
    }
    return false;
}
void trace_log(const char* fnm, uint32_t v, const void* res, const void* ret)
{
    if (kTrackTrace) {
        const uint64_t key = (uint64_t(uintptr_t(fnm)) << 48) ^ (uint64_t(v) << 24) ^ uint64_t(uintptr_t(ret) - uintptr_t(g_base));
        if (!trace_new(key)) return;
        if (g_trace_logs.fetch_add(1) >= 400) return;
        g_log("track trace: %s(%08X) -> %p, from game+%llX (thread %lu)", fnm, v, res,
              (unsigned long long)(uintptr_t(ret) - uintptr_t(g_base)), GetCurrentThreadId());
        if (res && uintptr_t(res) > 0x10000 && strstr(fnm, "record") && trace_new(0xD000000000000000ull ^ uintptr_t(res))) {
            char t[64];
            snprintf(t, sizeof t, "track trace: record of %08X", v);
            dump_bytes(t, res, 0x80);
        }
        return;
    }
    if (g_trace_logs.fetch_add(1) >= 120) return;
    g_log("lookup trace: %s(%08X) -> %p, called from game+%llX (thread %lu)", fnm, v, res,
          (unsigned long long)(uintptr_t(ret) - uintptr_t(g_base)), GetCurrentThreadId());
}
using HashRef2Fn = void(__fastcall*)(uint32_t hash, uint32_t* ref);
HashRef2Fn o_hash_ref2 = nullptr;
// own_rec1: Custom's own sound record. A copy of Custom's streaming sound record (type 0x08 with its wave record
// 0x0C inline, song number set to the plugin's own) in plugin memory. Its id keeps the store bits (20-23) of the
// game's track sound ids; its ref has a chunk number no store has. The lookup hooks answer both, so nothing is added
// to the game's stores.
constexpr uint32_t kOwnSoundId = 0x002FFE96u;
constexpr uint32_t kOwnSoundName = 0x5C0570DEu;
constexpr uint32_t kOwnSoundRef = 0xFE000100u;
// own_rec3: the record's child list (+0x13: type 0x0C, count 1, child id) names its wave record by id; the game's id
// resolves to the original record +0x19 in game memory, so the copy's song number was never read. The copy gets its
// own child id, answered with the copy's +0x19.
constexpr bool kOwnChild = true;
constexpr uint32_t kOwnChildId = 0x002FFE97u;
constexpr uint32_t kOwnChildName = 0x5C0570DFu;
constexpr uint32_t kOwnChildRef = kOwnSoundRef + 0x19;
uint8_t* g_rec_mem = nullptr;
std::atomic<bool> g_rec_tried{false};
std::atomic<uint32_t> g_rec_from{0};
std::atomic<int> g_rec_logs{0};
void rec_log(const char* what, uint32_t v, const void* res, const void* ret)
{
    if (g_rec_logs.fetch_add(1) >= 60) return;
    g_log("own record: %s(%08X) answered %p for game+%llX (thread %lu)", what, v, res,
          (unsigned long long)(uintptr_t(ret) - uintptr_t(g_base)), GetCurrentThreadId());
}
void own_rec_prepare(uint32_t id)
{
    if (g_rec_tried.exchange(true) || !o_hash_ref2) return;
    uint32_t ref = 0xFFFFFFFFu;
    o_hash_ref2(id, &ref);
    int which = -1;
    uint8_t* r = nullptr;
    uint8_t h[0x2E] = {};
    for (int i = 0; i < 8 && !r && ref + 2 >= 3; ++i)
        if (void* st = rec_store(i))
            if (uint8_t* c = rec_find(st, ref)) {
                uint8_t t[0x2E] = {};
                uint16_t a = 0;
                const bool ok = rd(c, t, 0x2E) && t[0] == 0x08 && t[0x19] == 0x0C && (memcpy(&a, t + 0x1B, 2), a == kCustomAsset);
                g_log("own record: store %d ref %08X -> %p (%s)", i, ref, c, ok ? "Custom's sound record" : "something else");
                if (!ok) dump_bytes("own record: not it", c, 0x2E);
                if (ok) { r = c; which = i; memcpy(h, t, 0x2E); }
            }
    if (!r) {
        g_log("own record: Custom's sound (id %08X, ref %08X) not found in any store; Custom keeps own_song2", id, ref);
        return;
    }
    g_rec_mem = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!g_rec_mem) return;
    memcpy(g_rec_mem + 0x100, h, 0x2E);
    const uint16_t own = uint16_t(kOwnAsset);
    memcpy(g_rec_mem + 0x100 + 0x1B, &own, 2);
    uint32_t wv = 0;
    memcpy(&wv, h + 0x1F, 4);
    const uint32_t nw = wave_name(wv);
    memcpy(g_rec_mem + 0x100 + 0x1F, &nw, 4);
    g_log("own record: wave name %08X -> %08X (header streams %08X / %08X)", wv, nw, wave_name(0x29B3F224), wave_name(0x09B3F224));
    // Probe: the record's child list at +0x13 (type 0x0C, count, then a u32 that looks like a ref or id): what does it
    // point at in each store, as a ref and as an id?
    uint32_t cref = 0;
    memcpy(&cref, h + 0x15, 4);
    g_log("own record: child list at +13: type %02X count %u value %08X", h[0x13], h[0x14], cref);
    if (kOwnChild && h[0x13] == 0x0C && h[0x14] == 1) {
        const uint32_t cid = kOwnChildId;
        memcpy(g_rec_mem + 0x100 + 0x15, &cid, 4);
        g_log("own record: child id %08X -> own %08X (ref %08X = the copy +19)", cref, kOwnChildId, kOwnChildRef);
    }
    for (int i = 0; i < 8 && !kOwnChild; ++i)
        if (void* st = rec_store(i))
            if (uint8_t* c = rec_find(st, cref)) {
                g_log("own record: child %08X as a ref in store %d -> %p", cref, i, c);
                dump_bytes("own record: child (ref)", c, 0x60);
            }
    uint32_t cr2 = 0xFFFFFFFFu;
    o_hash_ref2(cref, &cr2);
    g_log("own record: child %08X as an id -> ref %08X", cref, cr2);
    if (cr2 + 2 >= 3)
        for (int i = 0; i < 8 && !kOwnChild; ++i)
            if (void* st = rec_store(i))
                if (uint8_t* c = rec_find(st, cr2)) {
                    g_log("own record: child id %08X -> ref %08X in store %d -> %p", cref, cr2, i, c);
                    dump_bytes("own record: child (id)", c, 0x60);
                }
    g_rec_from = id;
    g_rec_ready = true;
    dump_bytes("own record: Custom's own sound record", g_rec_mem + 0x100, 0x2E);
    g_log("own record: READY: Custom's sound id %08X -> ref %08X -> plugin record %p (song %X); copied from id %08X ref %08X (store %d)",
          kOwnSoundId, kOwnSoundRef, g_rec_mem + 0x100, kOwnAsset, id, ref, which);
}
// Many Custom track starts in a row (the game normally does 2-4 per tune-in) means the game turned the own record down (own_song1 did that, then crashed):
// stop handing it out and go back to own_song2.
bool rec_burst()
{
    static std::atomic<uint64_t> t[8];
    static std::atomic<int> n{0};
    const uint64_t now = GetTickCount64();
    const int i = n.fetch_add(1);
    const uint64_t old = t[i & 7].exchange(now);
    return i >= 7 && now - old < 3000;
}
// own_list1: Custom's own track list. The plugin's records, built from fixed bytes at start (no template from The
// Vault at runtime): the sound record (as own_rec3), a track record (type 0x0F: name, sound id), a track list (type
// 0x02: count, track ids), a show (type 0x11, +0x44 = list id) and Custom's own track table (11 buckets; category
// 2BE42A81 -> one entry -> the show; F2E0DEB8 empty, as the game's). A watcher sets the table on Custom's station
// (the clone took The Vault's shared table); The Vault keeps its own.
constexpr bool kOwnList = true;
// own_hist1: Custom's second table (+0x3D0 pointer, +0x3D8 buckets, +0x3E0 nodes) is a played history that the clone
// shared with its template station. Cleared, so the game builds Custom's own (its tables create their buckets when
// the count is 0); cleared again only if the template's table comes back (clone rebuilt).
constexpr bool kOwnHistory = false;  // own_hist1: cleared -> the game never rebuilt it and every pick fell back to The Vault's track
constexpr bool kHistProbe = true; 
// own_hist2: the pick checks Custom's category (2BE42A81) against the second table; the game never makes that table
// for the clone, so the plugin builds Custom's own (one node 2BE42A81 -> an empty 16-entry list, shaped as the game's)
// with the game's allocator, on the game thread that runs the check, right before the first check.
constexpr bool kOwnHistory2 = false;  // own_hist2: crashed at once (the node value is a larger pool: +0x10..+0x30 ring, free count, pointer arrays)
std::atomic<uint64_t> g_hist_mine{0};
std::atomic<bool> g_hist_failed{false};   // probe hist2: log the pick's history check (D6AEB0) for Custom's station
uint64_t g_hist_shared = 0;
constexpr uint32_t kOwnListId = 0x002FFE94u, kOwnListName = 0x5C0570E1u, kOwnListRef = 0xFE000200u;
constexpr uint32_t kOwnTrackId = 0x002FFE95u, kOwnTrackName = 0x5C0570E0u, kOwnTrackRef = 0xFE000240u;
constexpr uint32_t kVaultSoundId = 0x00217A96u;
std::atomic<bool> g_list_ready{false};
std::atomic<bool> g_list_off{false};
uint8_t* g_tab_mem = nullptr;
uint8_t g_tab_orig[0x18];
std::atomic<bool> g_tab_orig_set{false};
void p32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
void p64(uint8_t* p, uint64_t v) { memcpy(p, &v, 8); }
void own_records_build()
{
    g_rec_mem = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    g_tab_mem = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!g_rec_mem || !g_tab_mem) { g_log("own list: memory failed"); return; }
    // Sound record (type 0x08) with its wave part (type 0x0C at +0x19), as the game's streaming radio sounds.
    static const uint8_t snd[0x2E] = {0x08, 0x0B, 0x00, 0x01, 0x02, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xA8, 0xAA,
                                      0xAA, 0x00, 0x00, 0x43, 0x82, 0x4C, 0x00, 0x0C, 0x01, 0x00, 0x00, 0x00,
                                      0x00, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x24, 0xF2, 0xB3, 0x69, 0x00,
                                      0x00, 0x02, 0x23, 0xB4, 0x12, 0x00, 0x24, 0xB4, 0x12, 0x00};
    uint8_t* sr = g_rec_mem + 0x100;
    memcpy(sr, snd, sizeof snd);
    p32(sr + 0x15, kOwnChildId);
    const uint16_t own = uint16_t(kOwnAsset);
    memcpy(sr + 0x1B, &own, 2);
    uint8_t* lr = g_rec_mem + 0x200;   // track list
    p32(lr, 0xAAAAAA02u); p32(lr + 4, 0xAAu); p32(lr + 8, 1); p32(lr + 0xC, kOwnTrackId);
    uint8_t* tr = g_rec_mem + 0x240;   // track
    p32(tr, 0xAAAAAA0Fu); p32(tr + 4, 0xAAu); p32(tr + 8, kOwnTrackName); p32(tr + 0xC, kOwnSoundId); p32(tr + 0x10, 0xFFFFFFFFu);
    uint8_t* sh = g_rec_mem + 0x300;   // show
    p32(sh, 0xAA800011u); p32(sh + 4, 0xAAu); p32(sh + 8, 0x002000B2u); p32(sh + 0x10, 0x00000A00u); p32(sh + 0x44, kOwnListId);
    // Table: buckets (11) at +0, nodes at +0x100/+0x120 {key, value, next}, values at +0x200/+0x220 {count, cap,
    // entries}, the entry at +0x300 {show, +8 as the game's entry}.
    uint8_t* t = g_tab_mem;
    uint8_t* n1 = t + 0x100; uint8_t* n2 = t + 0x120;
    uint8_t* v1 = t + 0x200; uint8_t* v2 = t + 0x220;
    uint8_t* e1 = t + 0x300;
    p32(n1, 0x2BE42A81u); p64(n1 + 8, uint64_t(uintptr_t(v1)));
    p32(n2, 0xF2E0DEB8u); p64(n2 + 8, uint64_t(uintptr_t(v2)));
    p32(v1, 1); p32(v1 + 4, 1); p64(v1 + 8, uint64_t(uintptr_t(e1)));
    p64(e1, uint64_t(uintptr_t(sh)));
    p64(t + 8 * (0x2BE42A81u % 11), uint64_t(uintptr_t(n1)));
    p64(t + 8 * (0xF2E0DEB8u % 11), uint64_t(uintptr_t(n2)));
    g_rec_from = kVaultSoundId;
    g_rec_tried = true;
    g_rec_ready = true;
    g_list_ready = true;
    g_log("own list: READY: Custom's table %p -> show %p (list %08X) -> list %p (track %08X) -> track %p (name %08X, sound %08X) "
          "-> sound %p (wave part %08X, song %X)", t, sh, kOwnListId, lr, kOwnTrackId, tr, kOwnTrackName, kOwnSoundId, sr, kOwnChildId, kOwnAsset);
}
// Puts Custom's table on its station (and again if anything replaces it); stops once the fallback ran.
void list_watch()
{
    int logs = 0;
    bool compared = false;
    for (;;) {
        Sleep(250);
        if (g_list_off.load() || !g_list_ready.load()) continue;
        const uintptr_t c = wheel_clone();
        if (!c) continue;
        if (!compared && o_hash_ref2) {
            // Compare the game's sound record for The Vault's track with the plugin's fixed bytes (game version check).
            uint32_t ref = 0xFFFFFFFFu;
            o_hash_ref2(kVaultSoundId, &ref);
            void* st = rec_store(1);
            uint8_t* gr = (st && ref + 2 >= 3) ? rec_find(st, ref) : nullptr;
            uint8_t gb[0x2E] = {};
            if (gr && rd(gr, gb, 0x2E)) {
                compared = true;
                int diff = 0;
                for (int i = 0; i < 0x2E; ++i)
                    if ((i < 0x15 || i > 0x18) && (i < 0x1B || i > 0x1C) && gb[i] != g_rec_mem[0x100 + i]) ++diff;
                g_log("own list: the game's sound record for %08X %s the plugin's (%d bytes differ)", kVaultSoundId,
                      diff ? "DIFFERS FROM" : "matches", diff);
                if (diff) dump_bytes("own list: the game's sound record", gr, 0x2E);
                if (kLeftProbe && false) left_probe_ids();
            }
        }
        uint8_t* cs = reinterpret_cast<uint8_t*>(c);
        if (kOwnHistory) {
            uint64_t h = 0;
            memcpy(&h, cs + 0x3D0, 8);
            if (h && (!g_hist_shared || h == g_hist_shared)) {
                uint32_t hb = 0, hn = 0;
                memcpy(&hb, cs + 0x3D8, 4);
                memcpy(&hn, cs + 0x3E0, 4);
                if (!g_hist_shared) g_hist_shared = h;
                const uint32_t z = 0;
                memcpy(cs + 0x3D8, &z, 4);
                memcpy(cs + 0x3E0, &z, 4);
                const uint64_t z8 = 0;
                memcpy(cs + 0x3D0, &z8, 8);
                g_log("own history: Custom's played history cleared (was the template station's %llX: %u buckets, %u categories)",
                      (unsigned long long)h, hb, hn);
            }
        }
        uint64_t cur = 0;
        memcpy(&cur, cs + 0x3B8, 8);
        if (cur == uint64_t(uintptr_t(g_tab_mem))) continue;
        uint8_t old[0x18];
        memcpy(old, cs + 0x3B8, 0x18);
        uint32_t cnt = 0;
        memcpy(&cnt, old + 8, 4);
        // The entry's other fields as the game's (its entry for 2BE42A81 in the table being replaced).
        if (cur && cnt == 11) {
            const uint64_t nd = rq(reinterpret_cast<void*>(uintptr_t(cur + 8 * (0x2BE42A81u % 11))));
            uint32_t key = 0;
            if (nd && rd(reinterpret_cast<void*>(uintptr_t(nd)), &key, 4) && key == 0x2BE42A81u) {
                const uint64_t val = rq(reinterpret_cast<void*>(uintptr_t(nd + 8)));
                const uint64_t ents = val ? rq(reinterpret_cast<void*>(uintptr_t(val + 8))) : 0;
                if (ents) rd(reinterpret_cast<void*>(uintptr_t(ents + 8)), g_tab_mem + 0x308, 8);
            }
        }
        if (!g_tab_orig_set.exchange(true)) memcpy(g_tab_orig, old, 0x18);
        const uint32_t eleven = 11, two = 2;
        memcpy(cs + 0x3C0, &eleven, 4);
        memcpy(cs + 0x3C8, &two, 4);
        const uint64_t mine = uint64_t(uintptr_t(g_tab_mem));
        memcpy(cs + 0x3B8, &mine, 8);
        if (logs++ < 10)
            g_log("own list: Custom's station %llX gets its own track table %p (was %llX, %u buckets)", (unsigned long long)c,
                  g_tab_mem, (unsigned long long)cur, cnt);
    }
}
// The pick's check (D6AEB0: station, track record): the track's category (track +0x1C id -> type 0x1C record, else
// the track's +8) must have a node in the station's second table; returns the node's value or null (rejected).
using HistCheckFn = void*(__fastcall*)(void* station, uint8_t* track);
HistCheckFn o_hist_check = nullptr;
void own_history_install(uint8_t* cs)
{
    uint64_t cur = 0;
    memcpy(&cur, cs + 0x3D0, 8);
    // Only once, and again only if the shared table comes back (clone rebuilt); a table the game made or grew for
    // Custom is left alone.
    static uint64_t shared = 0;
    if (g_hist_failed.load() || (cur && cur == g_hist_mine.load())) return;
    if (g_hist_mine.load() && cur != shared) return;
    static std::atomic<bool> busy{false};
    if (busy.exchange(true)) return;
    struct Done { ~Done() { busy = false; } } done;
    if (!shared) shared = cur;
    auto alloc = fn<uint8_t*(__fastcall*)(size_t)>(0x4F97130);
    // The shape of the shared table's node for 2BE42A81 (value: count, cap, entries, then two more dwords).
    uint8_t tv[0x20] = {};
    uint32_t tb = 0;
    memcpy(&tb, cs + 0x3D8, 4);
    if (cur && tb && tb < 1024) {
        for (uint64_t nd = rq(reinterpret_cast<void*>(uintptr_t(cur + 8ull * (0x2BE42A81u % tb)))); nd; nd = rq(reinterpret_cast<void*>(uintptr_t(nd + 0x10)))) {
            uint32_t key = 0;
            if (!rd(reinterpret_cast<void*>(uintptr_t(nd)), &key, 4)) break;
            if (key == 0x2BE42A81u) { const uint64_t v = rq(reinterpret_cast<void*>(uintptr_t(nd + 8))); if (v) rd(reinterpret_cast<void*>(uintptr_t(v)), tv, 0x20); break; }
        }
    }
    constexpr uint32_t kBuckets = 11, kSlots = 16;
    uint8_t* buckets = alloc(8 * kBuckets);
    uint8_t* node = alloc(0x18);
    uint8_t* val = alloc(0x20);
    uint8_t* ents = alloc(0x10 * kSlots);
    if (!buckets || !node || !val || !ents) { g_hist_failed = true; g_log("own history: allocation failed; Custom keeps the shared history"); return; }
    memset(buckets, 0, 8 * kBuckets);
    memset(node, 0, 0x18);
    memset(ents, 0, 0x10 * kSlots);
    memcpy(val, tv, 0x20);
    p32(val, kSlots); p32(val + 4, kSlots); p64(val + 8, uint64_t(uintptr_t(ents)));
    if (!tv[0x10] && !tv[0x11]) { p32(val + 0x10, kSlots); p32(val + 0x14, kSlots); }
    p32(node, 0x2BE42A81u); p64(node + 8, uint64_t(uintptr_t(val)));
    p64(buckets + 8 * (0x2BE42A81u % kBuckets), uint64_t(uintptr_t(node)));
    const uint32_t nb = kBuckets, nn = 1;
    memcpy(cs + 0x3D8, &nb, 4);
    memcpy(cs + 0x3E0, &nn, 4);
    const uint64_t bp = uint64_t(uintptr_t(buckets));
    memcpy(cs + 0x3D0, &bp, 8);
    g_hist_mine = bp;
    g_log("own history: Custom gets its own second table %p (1 category 2BE42A81, empty; the game's memory) instead of the shared %llX "
          "(%u buckets); shape from the shared node: %08X %08X .. %08X %08X (thread %lu)", buckets, (unsigned long long)cur, tb,
          rd32p(uintptr_t(tv)), rd32p(uintptr_t(tv + 4)), rd32p(uintptr_t(tv + 0x10)), rd32p(uintptr_t(tv + 0x14)), GetCurrentThreadId());
}
// Probe hist3: the whole node value the check returns for Custom (a pool: D6AF90 uses +0x10 ring size, +0x14 free,
// +0x18 index, +0x1C head, +0x20 slot pointer array, +0x28 cap, +0x2C count, +0x30 used array).
void hist_dump_value(void* v)
{
    static std::atomic<int> k{0};
    if (!v || k.fetch_add(1) >= 2) return;
    uint8_t* p = static_cast<uint8_t*>(v);
    dump_bytes("history value: node value", p, 0x60);
    uint64_t a8 = 0, a20 = 0, a30 = 0;
    uint32_t ring = 0, cap = 0, cnt = 0;
    rd(p + 8, &a8, 8); rd(p + 0x20, &a20, 8); rd(p + 0x30, &a30, 8);
    rd(p + 0x10, &ring, 4); rd(p + 0x28, &cap, 4); rd(p + 0x2C, &cnt, 4);
    g_log("history value: +8 %llX, +10 ring %u, +20 %llX, +28 cap %u, +2C count %u, +30 %llX", (unsigned long long)a8, ring,
          (unsigned long long)a20, cap, cnt, (unsigned long long)a30);
    if (a8) dump_bytes("history value: +8 array", reinterpret_cast<void*>(uintptr_t(a8)), 0x60);
    if (a20) dump_bytes("history value: +20 array", reinterpret_cast<void*>(uintptr_t(a20)), ring && ring <= 64 ? ring * 8 : 0x80);
    if (a30) dump_bytes("history value: +30 array", reinterpret_cast<void*>(uintptr_t(a30)), cap && cap <= 64 ? cap * 8 : 0x80);
}
// own_hist3: Custom's own second table holding an exact copy of the shared 2BE42A81 entry (value 0x50: +8 storage of
// cap x 0x10 slots, +0x20 ring x slot pointers into it, +0x30 cap2 x used slot pointers into it), all with the game's
// allocator, pointers rebased onto the copies; built on the check's game thread just before the first check.
constexpr bool kOwnHistory3 = true;   // own_hist3b: the entry is 0x68 bytes (the game frees it with size 0x68; own_hist3 copied 0x50 -> heap overrun, crash)
constexpr size_t kHistValueSize = 0x68;
void own_history_copy(uint8_t* cs)
{
    static uint64_t shared = 0;
    static std::atomic<bool> busy{false};
    uint64_t cur = 0;
    memcpy(&cur, cs + 0x3D0, 8);
    if (g_hist_failed.load() || !cur || cur == g_hist_mine.load()) return;
    if (g_hist_mine.load() && cur != shared) return;   // a table the game made for Custom: leave it
    if (busy.exchange(true)) return;
    struct Done { ~Done() { busy = false; } } done;
    auto fail = [&](const char* why) { g_hist_failed = true; g_log("own history: %s; Custom keeps the shared history", why); };
    uint32_t tb = 0;
    memcpy(&tb, cs + 0x3D8, 4);
    if (!tb || tb > 1024) return fail("shared table not as expected");
    uint64_t sv = 0;
    for (uint64_t nd = rq(reinterpret_cast<void*>(uintptr_t(cur + 8ull * (0x2BE42A81u % tb)))); nd; nd = rq(reinterpret_cast<void*>(uintptr_t(nd + 0x10)))) {
        uint32_t key = 0;
        if (!rd(reinterpret_cast<void*>(uintptr_t(nd)), &key, 4)) break;
        if (key == 0x2BE42A81u) { sv = rq(reinterpret_cast<void*>(uintptr_t(nd + 8))); break; }
    }
    uint8_t v[kHistValueSize] = {};
    if (!sv || !rd(reinterpret_cast<void*>(uintptr_t(sv)), v, kHistValueSize)) return fail("no shared entry for 2BE42A81");
    uint32_t cap = 0, ring = 0, cap2 = 0, cnt2 = 0, key = 0;
    uint64_t st = 0, sp = 0, up = 0;
    memcpy(&cap, v + 4, 4); memcpy(&st, v + 8, 8); memcpy(&ring, v + 0x10, 4); memcpy(&sp, v + 0x20, 8);
    memcpy(&cap2, v + 0x28, 4); memcpy(&cnt2, v + 0x2C, 4); memcpy(&up, v + 0x30, 8); memcpy(&key, v + 0x38, 4);
    if (!cap || cap > 256 || !st || ring > cap || (ring && !sp) || cnt2 > cap2 || cap2 > 256 || (cap2 && !up) || key != 0x2BE42A81u)
        return fail("shared entry not as expected");
    auto alloc = fn<uint8_t*(__fastcall*)(size_t)>(0x4F97130);
    uint8_t* ns = alloc(size_t(cap) * 0x10);
    uint8_t* np = ring ? alloc(size_t(ring) * 8) : nullptr;
    uint8_t* nu = cap2 ? alloc(size_t(cap2) * 8) : nullptr;
    uint8_t* nv = alloc(kHistValueSize);
    uint8_t* nn = alloc(0x18);
    constexpr uint32_t kBuckets = 11;
    uint8_t* nb = alloc(8 * kBuckets);
    if (!ns || (ring && !np) || (cap2 && !nu) || !nv || !nn || !nb) return fail("allocation failed");
    if (!rd(reinterpret_cast<void*>(uintptr_t(st)), ns, size_t(cap) * 0x10)) return fail("storage unreadable");
    const uint64_t lo = st, hi = st + uint64_t(cap) * 0x10;
    int outside = 0;
    auto rebase = [&](uint8_t* arr, uint64_t src, uint32_t n) {
        rd(reinterpret_cast<void*>(uintptr_t(src)), arr, size_t(n) * 8);
        for (uint32_t i = 0; i < n; ++i) {
            uint64_t q = 0;
            memcpy(&q, arr + 8ull * i, 8);
            if (q >= lo && q < hi) q = uint64_t(uintptr_t(ns)) + (q - lo);
            else if (q) ++outside;
            memcpy(arr + 8ull * i, &q, 8);
        }
    };
    if (ring) rebase(np, sp, ring);
    if (cap2) { memset(nu, 0, size_t(cap2) * 8); rebase(nu, up, cnt2); }
    if (outside) return fail("slot pointers outside the storage");
    memcpy(nv, v, kHistValueSize);
    p64(nv + 8, uint64_t(uintptr_t(ns)));
    p64(nv + 0x20, uint64_t(uintptr_t(np)));
    p64(nv + 0x30, uint64_t(uintptr_t(nu)));
    memset(nn, 0, 0x18);
    p32(nn, 0x2BE42A81u);
    p64(nn + 8, uint64_t(uintptr_t(nv)));
    memset(nb, 0, 8 * kBuckets);
    p64(nb + 8 * (0x2BE42A81u % kBuckets), uint64_t(uintptr_t(nn)));
    if (!shared) shared = cur;
    const uint32_t b11 = kBuckets, one = 1;
    memcpy(cs + 0x3D8, &b11, 4);
    memcpy(cs + 0x3E0, &one, 4);
    const uint64_t bp = uint64_t(uintptr_t(nb));
    memcpy(cs + 0x3D0, &bp, 8);
    g_hist_mine = bp;
    g_log("own history: Custom gets its own second table %p: a copy of the shared 2BE42A81 entry (%u slots, ring %u, used %u/%u) "
          "in the game's memory, instead of the shared %llX (%u buckets) (thread %lu)", nb, cap, ring, cnt2, cap2,
          (unsigned long long)cur, tb, GetCurrentThreadId());
}
void* __fastcall d_hist_check(void* station, uint8_t* track)
{
    if (kOwnHistory3 && station && uintptr_t(station) == wheel_clone()) own_history_copy(static_cast<uint8_t*>(station));
    if (kOwnHistory2 && station && uintptr_t(station) == wheel_clone()) own_history_install(static_cast<uint8_t*>(station));
    void* r = o_hist_check(station, track);
    const uintptr_t c = wheel_clone();
    if (c && uintptr_t(station) == c && track) {
        hist_dump_value(r);
        static std::atomic<int> k{0};
        uint32_t h[8] = {};
        rd(track, h, 0x20);
        uint32_t ckey = 0;
        uint32_t ref = 0xFFFFFFFFu;
        if (h[7] && o_hash_ref2) {
            o_hash_ref2(h[7], &ref);
            void* st2 = rec_store(2);
            uint8_t* cr = (st2 && ref + 2 >= 3) ? rec_find(st2, ref) : nullptr;
            if (cr) rd(cr + 8, &ckey, 4);
        }
        const uint64_t key = (uint64_t(h[2]) << 32) | (r ? 1u : 0u);
        static std::atomic<uint64_t> seen[64];
        bool fresh = true;
        for (auto& x : seen) {
            uint64_t cur = x.load();
            if (cur == key) { fresh = false; break; }
            if (!cur && x.compare_exchange_strong(cur, key)) break;
        }
        if (fresh && k.fetch_add(1) < 60)
            g_log("history check: Custom's pick tests track %p (type %02X, name %08X, sound %08X, +14 %08X %08X, category id %08X -> key %08X): %s %p (from game+%llX)",
                  track, h[0] & 0xFF, h[2], h[3], h[5], h[6], h[7], ckey, r ? "ACCEPTED" : "rejected", r,
                  (unsigned long long)(uintptr_t(_ReturnAddress()) - uintptr_t(g_base)));
    }
    return r;
}
void own_list_fallback(const char* why)
{
    if (g_list_off.exchange(true)) return;
    const uintptr_t c = wheel_clone();
    if (c && g_tab_orig_set.load()) memcpy(reinterpret_cast<uint8_t*>(c) + 0x3B8, g_tab_orig, 0x18);
    g_log("own list: FALLBACK (%s): Custom's station gets The Vault's track table back", why);
}
using IdRefFn = bool(__fastcall*)(uint32_t id, uint32_t* ref);
IdRefFn o_id_ref = nullptr;
bool __fastcall d_id_ref(uint32_t id, uint32_t* ref)
{
    if (kOwnList && (id == kOwnListId || id == kOwnTrackId) && g_list_ready.load(std::memory_order_relaxed)) {
        if (ref) *ref = id == kOwnListId ? kOwnListName : kOwnTrackName;
        rec_log("list id->name 4E66290", id, reinterpret_cast<void*>(uintptr_t(*ref)), _ReturnAddress());
        return true;
    }
    if (kOwnRec && kOwnChild && id == kOwnChildId && g_rec_ready.load(std::memory_order_relaxed)) {
        if (ref) *ref = kOwnChildName;
        rec_log("child id->name 4E66290", id, reinterpret_cast<void*>(uintptr_t(kOwnChildName)), _ReturnAddress());
        return true;
    }
    if (kOwnRec && id == kOwnSoundId && g_rec_ready.load(std::memory_order_relaxed)) {
        if (ref) *ref = kOwnSoundName;
        rec_log("id->name 4E66290", id, reinterpret_cast<void*>(uintptr_t(kOwnSoundName)), _ReturnAddress());
        return true;
    }
    const bool r = o_id_ref(id, ref);
    if (watched(id)) { trace_log("id->ref 4E66290", id, reinterpret_cast<void*>(uintptr_t(r && ref ? *ref : 0xFFFFFFFFu)), _ReturnAddress()); if (r && ref) watch_add(*ref); }
    return r;
}
void __fastcall d_hash_ref2(uint32_t hash, uint32_t* ref)
{
    if (kOwnList && (hash == kOwnListId || hash == kOwnTrackId) && g_list_ready.load(std::memory_order_relaxed)) {
        *ref = hash == kOwnListId ? kOwnListRef : kOwnTrackRef;
        rec_log("list id->ref 4DD3330", hash, reinterpret_cast<void*>(uintptr_t(*ref)), _ReturnAddress());
        return;
    }
    if (kOwnRec && kOwnChild && hash == kOwnChildId && g_rec_ready.load(std::memory_order_relaxed)) {
        *ref = kOwnChildRef;
        rec_log("child id->ref 4DD3330", hash, reinterpret_cast<void*>(uintptr_t(kOwnChildRef)), _ReturnAddress());
        return;
    }
    if (kOwnRec && hash == kOwnSoundId && g_rec_ready.load(std::memory_order_relaxed)) {
        *ref = kOwnSoundRef;
        rec_log("id->ref 4DD3330", hash, reinterpret_cast<void*>(uintptr_t(kOwnSoundRef)), _ReturnAddress());
        return;
    }
    o_hash_ref2(hash, ref);
    if (watched(hash)) { trace_log("hash->ref 4DD3330", hash, reinterpret_cast<void*>(uintptr_t(*ref)), _ReturnAddress()); watch_add(*ref); }
}
using RefRecFn = uint8_t*(__fastcall*)(void* store, uint32_t ref);
RefRecFn o_ref_rec = nullptr;
uint8_t* __fastcall d_ref_rec(void* store, uint32_t ref)
{
    if (kOwnList && (ref == kOwnListRef || ref == kOwnTrackRef) && g_list_ready.load(std::memory_order_relaxed)) {
        uint8_t* r = g_rec_mem + (ref & 0xFFFFFFu);
        rec_log("list ref->record 4DD3390", ref, r, _ReturnAddress());
        return r;
    }
    if (kOwnRec && kOwnChild && ref == kOwnChildRef && g_rec_ready.load(std::memory_order_relaxed)) {
        rec_log("child ref->record 4DD3390", ref, g_rec_mem + 0x119, _ReturnAddress());
        return g_rec_mem + 0x119;
    }
    if (kOwnRec && ref == kOwnSoundRef && g_rec_ready.load(std::memory_order_relaxed)) {
        rec_log("ref->record 4DD3390", ref, g_rec_mem + 0x100, _ReturnAddress());
        return g_rec_mem + 0x100;
    }
    uint8_t* r = o_ref_rec(store, ref);
    if (watched(ref)) trace_log("ref->record 4DD3390", ref, r, _ReturnAddress());
    return r;
}
using IdRecFn = uint8_t*(__fastcall*)(void* store, uint32_t id, uint32_t type, uint8_t flag);
IdRecFn o_id_rec = nullptr;
uint8_t* __fastcall d_id_rec(void* store, uint32_t id, uint32_t type, uint8_t flag)
{
    if (kOwnList && (id == kOwnListId || id == kOwnTrackId || id == kOwnTrackName) && g_list_ready.load(std::memory_order_relaxed)) {
        uint8_t* r = g_rec_mem + (id == kOwnListId ? 0x200 : 0x240);
        rec_log("list id->record 4E7E150", id, r, _ReturnAddress());
        return r;
    }
    if (kOwnRec && kOwnChild && id == kOwnChildId && g_rec_ready.load(std::memory_order_relaxed)) {
        rec_log("child id->record 4E7E150", id, g_rec_mem + 0x119, _ReturnAddress());
        return g_rec_mem + 0x119;
    }
    if (kOwnRec && id == kOwnSoundId && g_rec_ready.load(std::memory_order_relaxed)) {
        rec_log("id->record 4E7E150", id, g_rec_mem + 0x100, _ReturnAddress());
        return g_rec_mem + 0x100;
    }
    uint8_t* r = o_id_rec(store, id, type, flag);
    if (watched(id)) trace_log("id->record 4E7E150", id, r, _ReturnAddress());
    return r;
}
void trace_start(uint8_t* pl)
{
    if (g_trace_on.load()) return;
    const uint64_t trk = rq(pl + 0x2F8);
    uint32_t snd = 0, nm = 0, x1c = 0;
    if (trk) { rd(reinterpret_cast<void*>(uintptr_t(trk + 0xC)), &snd, 4); rd(reinterpret_cast<void*>(uintptr_t(trk + 8)), &nm, 4); rd(reinterpret_cast<void*>(uintptr_t(trk + 0x1C)), &x1c, 4); }
    watch_add(snd); watch_add(nm); watch_add(x1c);
    watch_add(snd - 1); watch_add(snd - 2);   // the show's list and show ids sit just before (00217A94/95)
    g_trace_on = true;
    g_log("lookup trace: watching Custom's ids %08X %08X %08X %08X %08X (and the refs they resolve to)", snd, nm, x1c, snd - 1, snd - 2);
}
uint64_t __fastcall d_track_start(void* player, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                                  uint64_t a8)
{
    uint8_t* pl = static_cast<uint8_t*>(player);
    bool custom = false;
    const double* clk = nullptr;
    if (pl && rq(pl) == uint64_t(uintptr_t(g_base + kPlayerVtRva))) {
        const uint64_t slot = rq(pl + 0x78);
        const uint64_t station = slot ? rq(reinterpret_cast<void*>(uintptr_t(slot))) : 0;
        const uintptr_t clone = wheel_clone();
        custom = clone && station == clone;
        if (custom) {
            uint16_t idx = 0;
            rd(reinterpret_cast<uint8_t*>(uintptr_t(slot)) + 8, &idx, 2);
            clk = fn<double*(__fastcall*)(uint32_t)>(0x51D3C40)(idx);
            static std::atomic<int> k{0};
            if (k.fetch_add(1) < 20) fe_log("Custom's track starts (before)", pl, clk);
            if (kFastEnd && clk && g_fe_player.load() != pl) {
                double len = 0, start = 0;
                rd(pl + 0x350, &len, 8);
                rd(pl + 0x80, &start, 8);
                if (len > 300.0 && start >= 0) {
                    const double add = (len - 90.0) - (*clk - start);
                    memcpy(pl + 0x88, &add, 8);
                    g_fe_player = pl;
                    g_fe_clock = clk;
                    g_fe_end_done = false;
                    g_log("fast end: Custom's track will start at %.1f s of %.1f (offset +88 = %.1f): 90 s before its end",
                          len - 90.0, len, add);
                }
            }
        }
    }
    if (custom && kRecordProbe) record_probe(pl);
    if (custom && kTrackProbe) track_probe(pl);
    if (custom && kLeftProbe) left_probe_start();
    if (custom && kLookupTrace) trace_start(pl);
    if (custom && kOwnSong) {
        own_song_prepare(uint32_t(a2));
        if (g_own_ready.load() && kOwnSongRecords) {
            static std::atomic<int> k{0};
            if (k.fetch_add(1) < 10) g_log("own song: Custom's track starts with its own sound (instead of %08X)", uint32_t(a2));
            a2 = kOwnHash;
        }
        if (kOwnList && uint32_t(a2) == kOwnSoundId) {
            static std::atomic<int> k{0};
            if (k.fetch_add(1) < 10) g_log("own list: Custom's track comes from its own track list (sound %08X)", kOwnSoundId);
            if (rec_burst()) own_list_fallback("8 Custom track starts within 3 s");
        }
        if (kOwnRec && g_own_ready.load() && !g_rec_off.load()) {
            own_rec_prepare(uint32_t(a2));
            if (g_rec_ready.load() && uint32_t(a2) == g_rec_from.load()) {
                if (rec_burst()) {
                    g_rec_off = true;
                    g_log("own record: FALLBACK: 8 Custom track starts within 3 s; the game turns the own record down, back to own_song2");
                } else {
                    static std::atomic<int> k{0};
                    if (k.fetch_add(1) < 10) g_log("own record: Custom's track starts with its own sound %08X (instead of %08X)", kOwnSoundId, uint32_t(a2));
                    a2 = kOwnSoundId;
                }
            }
        }
    }
    const bool was_custom_start = tl_custom_start;
    tl_custom_start = custom && kOwnSong;
    const uint64_t r = o_track_start(player, a2, a3, a4, a5, a6, a7, a8);
    tl_custom_start = was_custom_start;
    if (custom && kRecordProbe) record_probe_after(pl);
    if (custom) {
        static std::atomic<int> k{0};
        if (k.fetch_add(1) < 20) fe_log("Custom's track started (after)", pl, clk);
        if (kFastEnd) fe_pull_end();
    }
    return r;
}

using VoiceStartFn = uint64_t(__fastcall*)(void* voice, void* a2, void* a3, void* a4);
VoiceStartFn o_voice = nullptr;
std::atomic<int> g_voice_logs{0};
struct VoiceNote { void* voice; uint64_t dec; uint32_t sid; DWORD ms; };
VoiceNote g_vn[256];
std::atomic<uint32_t> g_vn_n{0};
uint64_t __fastcall d_voice(void* voice, void* a2, void* a3, void* a4)
{
    const uint64_t r = o_voice(voice, a2, a3, a4);
    if (!voice) return r;
    uint8_t* v = static_cast<uint8_t*>(voice);
    uint64_t dec = 0;
    uint32_t flags = 0, sid = 0xFFFFFFFF;
    memcpy(&dec, v + 0x60, 8);
    memcpy(&flags, v + 0x114, 4);
    if (dec && ((flags >> 17) & 0xF) == 0xB) memcpy(&sid, reinterpret_cast<uint8_t*>(dec) + 0x5B58, 4);
    const uint32_t i = g_vn_n.fetch_add(1) & 255;
    g_vn[i] = VoiceNote{voice, dec, sid, GetTickCount()};
    own_decoder_take(v, dec, flags);
    if (kSlotProbe) {
        uint16_t id = 0xFFFF;
        memcpy(&id, v + 0x68, 2);
        const unsigned codec = (flags >> 17) & 0xF;
        const uint64_t dvt = dec ? rq(reinterpret_cast<void*>(uintptr_t(dec))) : 0;
        const unsigned long long dcls = dvt ? (unsigned long long)(dvt - uint64_t(uintptr_t(g_base))) : 0ull;
        if (id != 0xFFFF && is_cid(id)) {
            static std::atomic<int> k{0};
            const int kk = k.fetch_add(1);
            if (kk < 20) {
                g_log("slot: CUSTOM voice start %p id %04X codec %u flags %08X entry %u decoder %llX class %llX", voice,
                      id, codec, flags, unsigned(v[0xBE]), (unsigned long long)dec, dcls);
                if (kk < 2) dump_bytes("custom voice start", voice, 0x120);
            }
        } else if ((flags >> 27) & 1) {
            static std::atomic<int> k{0};
            if (k.fetch_add(1) < 15)
                g_log("slot: other streamed voice %p id %04X codec %u flags %08X decoder class %llX", voice, id, codec,
                      flags, dcls);
        }
    }
    return r;
}

// Pure compare (no reads through the values): which 8-byte slots of a hold one of the addresses.
void cross(const char* what, const void* obj, size_t n, const std::vector<std::pair<uint64_t, const char*>>& addrs)
{
    uint64_t b[0x100] = {};
    n = n > sizeof b ? sizeof b : n;
    if (!rd(obj, b, n)) return;
    for (size_t i = 0; i < n / 8; ++i)
        for (const auto& a : addrs)
            if (a.first && (b[i] == a.first || (b[i] >= a.first && b[i] < a.first + 0x200)))
                g_log("link:   %s %p +%zX = %llX -> %s%s", what, obj, i * 8, (unsigned long long)b[i], a.second,
                      b[i] == a.first ? "" : " (inside)");
}
} // namespace (reopened below)
void real_station_custom_stream(uint32_t sid)
{
    static std::atomic<int> times{0};
    if (!kLinkProbe || !g_enabled.load() || times.fetch_add(1) >= 4) return;
    VoiceNote vn{};
    const uint32_t n = g_vn_n.load();
    for (uint32_t k = 0; k < 256 && k < n; ++k) {
        const VoiceNote& x = g_vn[(n - 1 - k) & 255];
        if (x.sid == sid) { vn = x; break; }
    }
    std::vector<void*> leaves, tops;
    { std::lock_guard<std::mutex> lk(g_lmx); leaves = g_custom_leaves; tops = g_custom_tops; }
    g_log("link: CUSTOM STREAM %u (from fingerprint): voice %p decoder %llX (noted %lu ms ago); %zu Custom songs, %zu pieces",
          sid, vn.voice, (unsigned long long)vn.dec, vn.voice ? GetTickCount() - vn.ms : 0, tops.size(), leaves.size());
    if (!vn.voice) return;
    if (kSlotProbe) {
        uint16_t id = 0xFFFF;
        rd(static_cast<uint8_t*>(vn.voice) + 0x68, &id, 2);
        note_cid(id, "game_audio's Custom stream");
        if (times.load() > 1) return;
    }
    std::vector<std::pair<uint64_t, const char*>> snd;
    for (size_t i = tops.size() > 2 ? tops.size() - 2 : 0; i < tops.size(); ++i) snd.push_back({uint64_t(uintptr_t(tops[i])), "Custom song"});
    for (size_t i = leaves.size() > 8 ? leaves.size() - 8 : 0; i < leaves.size(); ++i) snd.push_back({uint64_t(uintptr_t(leaves[i])), "Custom piece"});
    cross("voice", vn.voice, 0x400, snd);
    cross("decoder", reinterpret_cast<void*>(vn.dec), 0x100, snd);
    const std::vector<std::pair<uint64_t, const char*>> vd = {{uint64_t(uintptr_t(vn.voice)), "the voice"}, {vn.dec, "the decoder"}};
    for (const auto& x : snd) cross(x.second, reinterpret_cast<void*>(x.first), 0x300, vd);
    if (times.load() <= 2) {
        dump_bytes("custom voice", vn.voice, 0x200);
        for (const auto& x : snd) dump_bytes(x.second, reinterpret_cast<void*>(x.first), 0x300);
    }
}
namespace {
using LeafUpdateFn = uint64_t(__fastcall*)(void* leaf, void* a2, void* a3, void* a4);
LeafUpdateFn o_leaf = nullptr;
constexpr bool kForce4F = false;   // our stream's leaf gets the flag a song's parent sets (settings+0x4F = 1)
using SoundDwordFn = uint32_t(__fastcall*)(void* sound);   // 513D130: the value sent with voice parameter 0x0CCD73F9
uint64_t __fastcall d_leaf(void* leaf, void* a2, void* a3, void* a4)
{
    if (kForce4F && a3) {
        for (MixLeaf& m : g_ml)
            if (m.s.load(std::memory_order_relaxed) == leaf) {
                if (m.ours) static_cast<uint8_t*>(a3)[0x4F] = 1;
                break;
            }
    }
    const uint64_t r = o_leaf(leaf, a2, a3, a4);
    for (MixLeaf& m : g_ml) {
        if (m.s.load(std::memory_order_relaxed) != leaf) continue;
        const DWORD age = GetTickCount() - m.born;
        const DWORD at[4] = {300, 2000, 8000, 30000};
        if (m.logged >= 4 || age < at[m.logged] || g_ml_lines.load() > 400) break;
        ++m.logged;
        uint8_t* l = static_cast<uint8_t*>(leaf);
        uint8_t f[0x28] = {};
        rd(l + 0x218, f, sizeof f);
        uint16_t w21c, w21e, w220, w22c, w22e, w230;
        memcpy(&w21c, f + 4, 2); memcpy(&w21e, f + 6, 2); memcpy(&w220, f + 8, 2);
        memcpy(&w22c, f + 0x14, 2); memcpy(&w22e, f + 0x16, 2); memcpy(&w230, f + 0x18, 2);
        uint8_t fl[6] = {};
        rd(l + 0x239, fl, 6);
        g_log("mix: %s leaf %p settings+4F %u value %08X", m.ours ? "OURS" : "song", leaf,
              a3 ? static_cast<uint8_t*>(a3)[0x4F] : 0xFFu, fn<SoundDwordFn>(0x513D130)(leaf));
        g_log("mix: %s leaf %p route %02X age %lu ms: ret %llu, 21C %04X 21E %04X 220 %04X 22C %04X 22E %04X 230 %04X, "
              "239..23E %02X %02X %02X %02X %02X %02X", m.ours ? "OURS" : "song", leaf, m.route, age,
              (unsigned long long)r, w21c, w21e, w220, w22c, w22e, w230, fl[0], fl[1], fl[2], fl[3], fl[4], fl[5]);
        g_ml_lines.fetch_add(1);
        const uint64_t tbl = rq(g_base + 0x9CE1160);
        if (tbl && w22e != 0xFFFF) {
            const uint8_t* e = reinterpret_cast<const uint8_t*>(tbl + uint64_t(w22e) * 0x5C0);
            uint32_t a[12] = {};
            rd(e + 0x590, a, sizeof a);
            uint32_t e500 = 0;
            rd(e + 0x500, &e500, 4);
            uint16_t ridx = 0xFFFF;
            rd(e + 0x5B6, &ridx, 2);
            g_log("mix:   group %04X: +500 %08X, +590.. %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X",
                  w22e, e500, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
            const uint64_t g = rq(g_base + 0xA924088);
            const uint64_t ro = g ? rq(reinterpret_cast<void*>(g + 0x28)) : 0;
            if (ro && ridx <= 0xFE) {
                uint32_t b[8] = {};
                rd(reinterpret_cast<void*>(ro + uint64_t(ridx) * 0x600 + 0x5A0), b, sizeof b);
                g_log("mix:   route object %u: +5A0.. %08X %08X %08X %08X state(+5B0) %u %08X %08X %08X", ridx, b[0], b[1],
                      b[2], b[3], b[4], b[5], b[6], b[7]);
            } else {
                g_log("mix:   route object index %04X (none)", ridx);
            }
        }
        if (m.logged == 2) {
            char tag[48];
            std::snprintf(tag, sizeof tag, "%s leaf", m.ours ? "OURS" : "song");
            static std::atomic<int> dumps{0};
            if (dumps.fetch_add(1) < 6) dump_bytes(tag, leaf, 0x260);
        }
        break;
    }
    return r;
}

// ---- option 2 slot probe (read only): the wave slot's block loader --------------------------
constexpr uintptr_t kBlockReqRva = 0x1488D00;   // (slot, block): asks the block cache for one block of the song file
constexpr uintptr_t kSubmitRva = 0x6EF0;        // (voice, desc): builds the decoder's block description and submits it
constexpr uintptr_t kSlotTableRva = 0xA9246E8;  // wave slots, 0x868 bytes each, indexed by the song id
void* P(uint64_t a) { return reinterpret_cast<void*>(uintptr_t(a)); }
int slot_id(const void* slot)
{
    const uint64_t tb = rq(g_base + kSlotTableRva);
    if (!tb || !slot) return -1;
    const int64_t d = int64_t(uintptr_t(slot)) - int64_t(tb);
    if (d < 0 || d % 0x868 || d / 0x868 >= 8192) return -1;
    return int(d / 0x868);
}
std::atomic<int> g_slot_lines{0};
void log_slot(const char* who, uint8_t* s, int id, bool full)
{
    const uint64_t c0 = rq(s + 0xC0), c8 = rq(s + 0xC8), d0 = rq(s + 0xD0);
    uint32_t c0v[4] = {}, d0v[6] = {}, last = 0;
    if (c0) rd(P(c0), c0v, sizeof c0v);
    if (d0) rd(P(d0), d0v, sizeof d0v);
    if (d0 && d0v[0] && d0v[0] < 1000000) rd(P(d0 + 8 + uint64_t(d0v[0] - 1) * 4), &last, 4);
    uint8_t b840 = 0, b860 = 0;
    uint32_t w854 = 0, w85c = 0, w818 = 0;
    rd(s + 0x840, &b840, 1); rd(s + 0x860, &b860, 1); rd(s + 0x854, &w854, 4); rd(s + 0x85C, &w85c, 4); rd(s + 0x818, &w818, 4);
    g_log("slot: %s slot %04X %p: C0 %llX [%08X %08X %08X %08X] C8 %llX D0 %llX [count %u, %08X | %08X %08X %08X %08X .. "
          "last %08X] 840 %u 854 %08X 85C %u 860 %u 818 %u",
          who, id, s, (unsigned long long)c0, c0v[0], c0v[1], c0v[2], c0v[3], (unsigned long long)c8,
          (unsigned long long)d0, d0v[0], d0v[1], d0v[2], d0v[3], d0v[4], d0v[5], last, b840, w854, w85c, b860, w818);
    if (!full) return;
    for (int n = 0; n < 32; ++n) {
        uint8_t e[16] = {};
        if (!rd(s + 0x4E0 + n * 16, e, 16)) break;
        if (!e[0xC]) continue;
        uint32_t a = 0, b = 0;
        memcpy(&a, e, 4); memcpy(&b, e + 4, 4);
        g_log("slot:   listener %d: +0 %08X next %u state %u +D %u +E %u last %u", n, a, b, e[0xC], e[0xD], e[0xE], e[0xF]);
    }
}
using BlockReqFn = void(__fastcall*)(void* slot, uint32_t block);
BlockReqFn o_blockreq = nullptr;
std::atomic<uint32_t> g_sreq[8192];
std::atomic<int> g_other_lines{0};
void __fastcall d_blockreq(void* slot, uint32_t block)
{
    uint8_t* s = static_cast<uint8_t*>(slot);
    uint8_t flip = 0;
    if (s) rd(s + 0x860, &flip, 1);
    o_blockreq(slot, block);
    const int id = slot_id(slot);
    if (id < 0) return;
    const uint32_t n = g_sreq[id].fetch_add(1) + 1;
    const bool cust = is_cid(uint32_t(id));
    bool want = false, full = false;
    if (cust) { want = n <= 30 || n % 25 == 0; full = n <= 3 || n % 100 == 0; }
    else want = n <= 2 && g_other_lines.fetch_add(1) < 60;
    if (!want || g_slot_lines.fetch_add(1) > 1500) return;
    const uint64_t ob = rq(s + 0x6E0 + (flip & 1) * 0x18);
    uint64_t key = 0, data = 0;
    uint32_t st = 0, rc = 0, sz = 0, x98 = 0;
    uint8_t pr = 0;
    if (ob) {
        rd(P(ob + 4), &key, 8); rd(P(ob + 0xC), &st, 4); rd(P(ob + 0x8C), &rc, 4); rd(P(ob + 0x90), &sz, 4);
        rd(P(ob + 0x98), &x98, 4); data = rq(P(ob + 0xA0)); rd(P(ob + 0xAA), &pr, 1);
    }
    const char* who = cust ? "CUSTOM" : "other";
    g_log("slot: %s request block %u (#%u) on slot %04X: obj %llX key %016llX state %u ref %u size %u 98 %u data %llX prio %u",
          who, block, n, id, (unsigned long long)ob, (unsigned long long)key, st, rc, sz, x98, (unsigned long long)data, pr);
    log_slot(who, s, id, full);
    if (cust && n <= 2 && ob) dump_bytes("custom block obj", P(ob), 0xB0);
}
using SubmitFn = uint64_t(__fastcall*)(void* voice, void* desc, void* a3, void* a4);
SubmitFn o_submit = nullptr;
uint64_t __fastcall d_submit(void* voice, void* desc, void* a3, void* a4)
{
    if (voice && desc) {
        uint8_t* v = static_cast<uint8_t*>(voice);
        uint16_t id = 0xFFFF;
        rd(v + 0x68, &id, 2);
        if (id != 0xFFFF && is_cid(id)) {
            static std::atomic<uint32_t> n{0};
            const uint32_t k = n.fetch_add(1);
            if (k < 8 || k % 50 == 0) {
                uint32_t fl = 0;
                rd(v + 0x114, &fl, 4);
                g_log("slot: CUSTOM submit #%u voice %p id %04X codec %u flags %08X", k, voice, id, (fl >> 17) & 0xF, fl);
                dump_bytes("custom submit desc", desc, 0x38);
            }
        }
    }
    return o_submit(voice, desc, a3, a4);
}

using RadioUpdateFn = void(__fastcall*)(void* radio);
RadioUpdateFn o_radio_update = nullptr;
void __fastcall d_radio_update(void* radio)
{
    o_radio_update(radio);
    if (kAutoTest && kAtRun && g_enabled.load()) at_step(g_at.player);
}
using ClockFn = uint64_t(__fastcall*)(void* player);
ClockFn o_clock = nullptr;
uint64_t __fastcall d_clock(void* player) { return o_clock(player); }

} // namespace

void real_station_tick() {}

bool real_station_install(LogFn L, bool long_show, bool full_volume)
{
    static bool done = false;
    if (done) return g_enabled.load();
    done = true;
    g_log = L;
    g_long_show = long_show;
    g_full_volume = full_volume;
    g_base = find_game_base();
    if (!g_base) { L("real station: game not found"); return false; }
    for (const Check& c : kChecks) {
        uint8_t cur[12];
        if (!rd(g_base + c.rva, cur, 12) || memcmp(cur, c.b, 12) != 0) {
            L("real station: %s at game+%X is not what was expected (another game version?); off", c.name,
              (unsigned)c.rva);
            return false;
        }
    }
    if (rq(g_base + kPlayerVtRva) != uint64_t(uintptr_t(g_base + 0x807B80))) {
        L("real station: track player class not where expected; off");
        return false;
    }
    const MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) { L("real station: hook library failed; off"); return false; }
    void* target = g_base + kCreateRva;
    if (MH_CreateHook(target, (void*)&d_create, (void**)&o_create) != MH_OK || MH_EnableHook(target) != MH_OK) {
        L("real station: could not hook the radio sound create; off");
        return false;
    }
    void* at = g_base + kAttachRva;
    if (MH_CreateHook(at, (void*)&d_attach, (void**)&o_attach) != MH_OK || MH_EnableHook(at) != MH_OK)
        L("real station: TV test hook failed (the test is off)");
    if (kAutoTest) {
        void* pr = g_base + kPrepareRva;
        if (MH_CreateHook(pr, (void*)&d_prepare, (void**)&o_prepare) != MH_OK || MH_EnableHook(pr) != MH_OK)
            L("auto test: could not hook prepare and play (only logging is lost)");
        void* ru = g_base + kRadioUpdateRva;
        if (MH_CreateHook(ru, (void*)&d_radio_update, (void**)&o_radio_update) != MH_OK || MH_EnableHook(ru) != MH_OK)
            L("auto test: could not hook the radio update (the auto test is off)");
        gcap_start(L);
        std::thread(at_search_main).detach();
    }
    if (kRouteProbe) {
        void* ap = g_base + kApplyReqRva;
        g_route_sum = GetTickCount();
        if (MH_CreateHook(ap, (void*)&d_apply, (void**)&o_apply) != MH_OK || MH_EnableHook(ap) != MH_OK)
            L("route probe: could not hook the request apply (probe off)");
        else
            L("route probe: on");
    }
    if (kMixProbe) {
        void* lu = g_base + kLeafUpdateRva;
        if (MH_CreateHook(lu, (void*)&d_leaf, (void**)&o_leaf) != MH_OK || MH_EnableHook(lu) != MH_OK)
            L("mix probe: could not hook the leaf update");
        else
            L("mix probe: on");
    }
    if (kOwnDecoder) own_decoder_init();
    if (kOwnDecoder && kOwnBlocks) {
        own_blocks_init();
        void* cg = g_base + 0x11CA840;
        if (!g_blk_data || MH_CreateHook(cg, (void*)&d_cache_get, (void**)&o_cache_get) != MH_OK || MH_EnableHook(cg) != MH_OK)
            L("own decoder: could not hook the block cache (Custom's song is read from disk as before)");
        else
            L("own decoder: Custom's song blocks come from the plugin");
    }
    if (kOwnDecoder && (kLookupTrace || kOwnRec)) {
        struct H { uintptr_t rva; void* d; void** o; const char* n; } hs[] = {
            {0x4E66290, (void*)&d_id_ref, (void**)&o_id_ref, "id->ref"},
            {0x4DD3330, (void*)&d_hash_ref2, (void**)&o_hash_ref2, "hash->ref"},
            {0x4DD3390, (void*)&d_ref_rec, (void**)&o_ref_rec, "ref->record"},
            {0x4E7E150, (void*)&d_id_rec, (void**)&o_id_rec, "id->record"}};
        for (auto& h : hs) {
            void* t = g_base + h.rva;
            if (MH_CreateHook(t, h.d, h.o) != MH_OK || MH_EnableHook(t) != MH_OK) L("lookup trace: could not hook %s", h.n);
        }
        if (kHistProbe) {
            void* hc = g_base + 0xD6AEB0;
            if (MH_CreateHook(hc, (void*)&d_hist_check, (void**)&o_hist_check) != MH_OK || MH_EnableHook(hc) != MH_OK)
                L("history check: could not hook the pick's check");
            else
                L("history check: PROBE: logging the pick's history check for Custom");
        }
        if (kOwnList) {
            own_records_build();
            std::thread(list_watch).detach();
        }
        if (kTrackTrace) {
            for (uint32_t v : {0x2BE42A81u, 0xF2E0DEB8u, 0x00217A94u, 0x00217A95u, 0xBFDB2016u, 0x002160A1u, 0xE6C6CA55u, 0x68DCF72Cu})
                watch_add_seed(v);
            g_trace_on = true;
            L("track trace: PROBE: watching The Vault's track list ids from game start (each lookup logged once)");
        }
        L(kLookupTrace ? "lookup trace: PROBE: logging the lookups of Custom's ids at its first track start" : "own record: PROTOTYPE: Custom gets its own sound record (lookups answered by the plugin)");
    }
    if (kOwnDecoder && kOwnSong && !kOwnSongRecords) {
        void* pp = g_base + 0x8404B0;
        if (MH_CreateHook(pp, (void*)&d_song_prepare, (void**)&o_song_prepare) != MH_OK || MH_EnableHook(pp) != MH_OK)
            L("own song: could not hook the sound prepare; Custom keeps The Vault's song");
        else
            L("own song: PROTOTYPE 2: Custom's sound gets its own song number %X (header and blocks from the plugin)", kOwnAsset);
    }
    if (kOwnDecoder && kOwnSong && kOwnSongRecords) {
        void* hr = g_base + 0x4DD3330;
        if (MH_CreateHook(hr, (void*)&d_hash_ref, (void**)&o_hash_ref) != MH_OK || MH_EnableHook(hr) != MH_OK)
            L("own song: could not hook the sound name lookup; Custom keeps The Vault's song");
        else
            L("own song: PROTOTYPE: Custom gets its own song (sound %08X, song number %X)", kOwnHash, kOwnAsset);
    }
    if (kOwnDecoder && (kFastEnd || kRecordProbe || kOwnSong)) {
        void* ts = g_base + 0x245BA80;
        if (MH_CreateHook(ts, (void*)&d_track_start, (void**)&o_track_start) != MH_OK || MH_EnableHook(ts) != MH_OK)
            L("fast end: could not hook the track start; test off");
        else
            L(kFastEnd ? "fast end: TEST BUILD: Custom's track starts 90 s before its end, and its end time comes 90 s later" : "record probe: watching Custom's track start");
    }
    if (kOwnDecoder && kKeepTrack) {
        void* te = g_base + 0x245AEE0;
        if (MH_CreateHook(te, (void*)&d_track_end, (void**)&o_track_end) != MH_OK || MH_EnableHook(te) != MH_OK)
            L("own decoder: could not hook the track end (Custom's song changes every 84 minutes as before)");
        else
            L("own decoder: Custom's track never ends");
    }
    if (kSlotProbe) {
        void* br = g_base + kBlockReqRva;
        void* sb = g_base + kSubmitRva;
        const bool a = MH_CreateHook(br, (void*)&d_blockreq, (void**)&o_blockreq) == MH_OK && MH_EnableHook(br) == MH_OK;
        const bool b = MH_CreateHook(sb, (void*)&d_submit, (void**)&o_submit) == MH_OK && MH_EnableHook(sb) == MH_OK;
        L("slot probe: block request hook %s, submit hook %s", a ? "on" : "FAILED", b ? "on" : "FAILED");
    }
    if (kLinkProbe) {
        void* vs = g_base + kVoiceStartRva;
        if (MH_CreateHook(vs, (void*)&d_voice, (void**)&o_voice) != MH_OK || MH_EnableHook(vs) != MH_OK)
            L("link probe: could not hook voice start");
        else
            L("link probe: on");
    }
    std::thread(writer).detach();
    g_enabled = true;
    L("real station: PROTOTYPE on: Custom's sound will be a stream the plugin feeds (no hidden song)");
    return true;
}

} // namespace fm
