// text_hook.cpp  --  give the Custom station its own wheel name (no other text is touched).
//
// Found in game_scarlett_master.exe (1.0.2.1):
//   0x375D280  GetText(ctx, labelHash, flag)            -> text source, then source->vfunc[1]
//   0x37580D0  FindTextSource(ctx, labelHash, ...)      (locked by 0xAB444B8)
//   0x3758400  walk loaded text dictionaries             -> calls 0x4FFE10 per dictionary
//   0x4FFE10   DictLookup(u32 dictionary, u32 labelHash) -> text object*, or null
//              (swiss table: 16-byte groups, entries {u32 hash, ..., object* at +8}); one caller.
//
// The PS5 mod hooked text lookup for the borrowed label and rewrote the string. Here 0x4FFE10 is
// hooked instead: a NEW label (kCustomLabel) returns a private copy of a real text object whose
// string pointer points at the user's name. Every other label goes straight to the original
// function, so no station's text is modified.

#include "text_hook.hpp"
#include <vise_game.hpp>
#include "wheel_probe.hpp"
#include "wheel_inject.hpp"

#include <MinHook.h>

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>

namespace fm {
namespace {

constexpr uintptr_t kDictLookupRva = 0x4FFE10;
constexpr uint8_t kPrologue[14] = {0x56, 0x48, 0x83, 0xEC, 0x20, 0x89, 0xC8, 0xF7, 0xD0, 0xA9, 0xFF, 0xFF, 0x3F, 0x00};

using DictLookupFn = void*(__fastcall*)(uint32_t dict, uint32_t hash);
DictLookupFn g_orig = nullptr;
std::atomic<void*> g_template{nullptr};   // a real text object (for the template label)
std::atomic<void*> g_fake{nullptr};       // our object for kCustomLabel
uint32_t g_template_label = 0;
// g_mem layout: +0x000 Custom's name object, +0x020 song title object, +0x030 artist object,
// +0x400 / +0x800 name buffers, +0x1000 trampoline, +0x2000 / +0x2400 title buffers,
// +0x2800 / +0x2C00 artist buffers. Each text object is {vtable, text pointer}; the pointer is
// switched between its two buffers so a reader on another thread never sees half-written text.
uint8_t* g_mem = nullptr;
bool g_installed = false;
int g_kind = 0;                           // 1 = UTF-8, 2 = UTF-16 (as the template uses)
int g_active = 0;                         // which name buffer the fake object points at

// The names of the stations of your own (up to 89, as many as the wheel takes): text objects at
// +0x4000 + 0x10 * i (kNameObjBase; up to +0x4590 for 89), their two text buffers after the song lines' (0x800 each, +0x400 for the second);
// label i is the station's hash.
constexpr int kMaxNames = 89;
constexpr int kSongStations = 90;   // song lines: Custom and every station of your own (see SongText below)
constexpr size_t kNameObjBase = 0x4000;   // the names' text objects (0x4000..0x8000 is free: up to 0x400 names)
constexpr size_t kNameBufBase = 0x8000 + 0x800 * (2 * size_t(kSongStations));
constexpr size_t kMemSize = (kNameBufBase + 0x800 * size_t(kMaxNames) + 0xFFF) & ~size_t(0xFFF);
constexpr size_t name_buf(int i, int which) { return kNameBufBase + 0x800 * size_t(i) + 0x400 * size_t(which); }
std::vector<std::pair<uint32_t, std::string>> g_pending_names;
uint32_t g_name_label[kMaxNames] = {};
int g_name_active[kMaxNames] = {};   // which of its two buffers a name's object points at (name_buf)
std::atomic<int> g_nnames{0};
constexpr size_t kNameBuf[2] = {0x400, 0x800};   // two 0x400-byte buffers (trampoline is at +0x1000)

// The wheel's song lines: labels joaat("<id>S") / joaat("<id>A") for a made-up text id that changes
// with every song (so the wheel never keeps stale text). 0 = no label.
constexpr uint32_t kSongTextIdBase = 9900000;
struct SongText {
    size_t obj;
    size_t buf[2];
    int active;
    std::atomic<uint32_t> label;
};
// [station][title, artist]: station 0 = Custom (as before); stations 1..89 of your own: objects
// at +0x3400 + 0x10 * (2 * station + line), buffers at +0x8000 + 0x800 * (2 * station + line) (two of 0x400), below the
// name buffers (kSongStations is set above, with the names).
constexpr size_t kSongObjBase = 0x3400;
static_assert(0x8000 + 0x800 * (2 * kSongStations) <= kNameBufBase, "song buffers below the name buffers");
static_assert(kSongObjBase + 0x10 * (2 * kSongStations) <= kNameObjBase && kNameObjBase + 0x10 * kMaxNames <= 0x8000, "text objects apart");
static_assert(kNameBufBase + 0x800 * kMaxNames <= kMemSize, "name buffers inside the block");
// Raising kMaxExtraStations must raise these too (a smaller number left stations without names / song lines).
static_assert(kMaxNames >= kMaxExtraStations, "a wheel name for every station of yours");
static_assert(kSongStations >= 1 + kMaxExtraStations, "song lines for Custom and every station of yours");
SongText g_song[kSongStations][2] = {{{0x20, {0x2000, 0x2400}, 0, {0}}, {0x30, {0x2800, 0x2C00}, 0, {0}}}};
std::atomic<bool> g_song_ready{false};
uint32_t g_song_n[kSongStations] = {};
void song_layout()
{
    for (int st = 1; st < kSongStations; ++st)
        for (int w = 0; w < 2; ++w) {
            const size_t k = size_t(2 * st + w);
            g_song[st][w].obj = kSongObjBase + 0x10 * k;
            g_song[st][w].buf[0] = 0x8000 + 0x800 * k;
            g_song[st][w].buf[1] = 0x8000 + 0x800 * k + 0x400;
        }
}

// Writes text into a 0x400-byte buffer in the template's encoding. Returns false if it can't be encoded.
bool write_text(uint8_t* str, const std::string& text)
{
    memset(str, 0, 0x400);
    if (g_kind == 1) {
        size_t n = text.size() < 0x3FF ? text.size() : 0x3FF;
        while (n > 0 && n < text.size() && ((unsigned char)text[n] & 0xC0) == 0x80) --n;   // whole characters only
        memcpy(str, text.data(), n);
        return true;
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, reinterpret_cast<wchar_t*>(str), 0x1FF);
    if (n <= 0) {
        // Too long for the buffer: take the longest prefix that fits.
        std::wstring w(text.size() + 1, L'\0');
        const int m = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, w.data(), (int)w.size());
        if (m <= 0) return false;
        wchar_t* ws = reinterpret_cast<wchar_t*>(str);
        wcsncpy(ws, w.c_str(), 0x1FE);
        ws[0x1FE] = 0;   // the failed call may have left bytes here
    }
    return true;
}

// "Open": the radio wheel asks for this prompt every frame while it is on screen (song bar signal).
constexpr uint32_t kWheelOpenLabel = 0x6CE078BDu;
std::atomic<unsigned long long> g_open_ms{0};

// Dictionaries the game has looked text up in (text_hook_lookup tries them for a label).
constexpr int kDicts = 8;
std::atomic<uint32_t> g_dicts[kDicts];
std::atomic<int> g_ndicts{0};

std::atomic<bool> menu_dictionary{false};
void* menu_label(uint32_t dict,uint32_t hash);
void* __fastcall detour(uint32_t dict, uint32_t hash)
{
    {
        const int n = g_ndicts.load(std::memory_order_relaxed);
        bool seen = false;
        for (int i = 0; i < n && !seen; ++i) seen = g_dicts[i].load(std::memory_order_relaxed) == dict;
        if (!seen && n < kDicts) { g_dicts[n].store(dict, std::memory_order_relaxed); g_ndicts.store(n + 1, std::memory_order_release); }
    }
    if (hash == kWheelOpenLabel) g_open_ms.store(GetTickCount64(), std::memory_order_relaxed);
    if (hash == kCustomLabel) {
        if (void* f = g_fake.load()) return f;
    }
    for (int i = 0, n = g_nnames.load(std::memory_order_acquire); i < n; ++i)
        if (hash == g_name_label[i]) return g_mem + kNameObjBase + 0x10 * i;
    if (g_song_ready.load(std::memory_order_acquire) && hash) {
        for (const auto& st : g_song)
            for (const SongText& s : st)
                if (hash == s.label.load(std::memory_order_acquire)) return g_mem + s.obj;
    }
    if(((hash & 0xfffff000u)==0xc6ad0000u || hash==0x7021d371u) &&
       menu_dictionary.load(std::memory_order_acquire)){
        if(auto label=menu_label(dict,hash))return label;
    }
    void* r = g_orig(dict, hash);
    if (r && hash == g_template_label && !g_template.load()) g_template = r;
    return r;
}

uint32_t joaat(const char* s)
{
    uint32_t h = 0;
    for (; *s; ++s) {
        char c = *s;
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        h += (uint8_t)c;
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

bool rd(uintptr_t a, void* out, size_t n)
{
    if (a < 0x10000) return false;
    __try { memcpy(out, reinterpret_cast<const void*>(a), n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// NUL-terminated printable text (UTF-8) or UTF-16 at p? Returns 1 = UTF-8, 2 = UTF-16, 0 = no.
int text_kind(uintptr_t p, char* preview, size_t pn)
{
    uint8_t b[128];
    if (p < 0x10000 || p > 0x7FFFFFFFFFFFull || !rd(p, b, sizeof b)) return 0;
    size_t n = 0;
    while (n < sizeof b && b[n] && (b[n] >= 0x20 || b[n] == '\t')) ++n;
    if (n >= 2 && n < sizeof b && b[n] == 0) {
        snprintf(preview, pn, "%.*s", (int)n, reinterpret_cast<char*>(b));
        return 1;
    }
    size_t w = 0;
    while (w * 2 + 1 < sizeof b && b[w * 2 + 1] == 0 && b[w * 2] >= 0x20) ++w;
    if (w >= 2 && w * 2 + 1 < sizeof b && b[w * 2] == 0 && b[w * 2 + 1] == 0) {
        size_t k = 0;
        for (; k < w && k + 1 < pn; ++k) preview[k] = (char)b[k * 2];
        preview[k] = 0;
        return 2;
    }
    return 0;
}

void* safe_lookup(uint32_t dict, uint32_t hash)
{
    __try { return g_orig(dict, hash); } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

extern "C" const char* cr_radio_label(uint32_t hash);
void* menu_label(uint32_t dict,uint32_t hash){
    // Borrow the Settings label type, not the station-name buffers. The Rust
    // side owns the UTF-8 text rings. Keep stable objects for both generations.
    const char* text=cr_radio_label(hash);
    if(!text)return nullptr;
    struct Label { std::atomic<uintptr_t> type{}; std::atomic<const char*> text{}; };
    static_assert(sizeof(Label)==16);
    static Label labels[4097];
    static std::atomic<uintptr_t> type{};
    auto vt=type.load(std::memory_order_acquire);
    if(!vt){
        constexpr uint32_t settings=0x2226fb22u;
        auto source=safe_lookup(dict,settings);
        if(!source)source=safe_lookup(0xffffffffu,settings);
        uintptr_t object[2]{};
        if(!source || !rd(uintptr_t(source),object,sizeof(object)))return nullptr;
        auto base=uintptr_t(find_game_base());
        if(!base || object[0]<base || object[0]>=base+0x10000000u)return nullptr;
        char sample[8]{};
        if(text_kind(object[1],sample,sizeof(sample))!=1)return nullptr;
        vt=object[0];
        type.store(vt,std::memory_order_release);
    }
    auto& slot=labels[hash==0x7021d371u?4096u:hash&4095u];
    slot.type.store(vt,std::memory_order_relaxed);
    slot.text.store(text,std::memory_order_release);
    return &slot;
}
} // namespace

bool radio_menu_dictionary(bool enable){
    menu_dictionary.store(enable && g_installed,std::memory_order_release);
    return g_installed;
}

std::string text_hook_lookup(uint32_t hash)
{
    if (!g_orig || !hash || !g_kind) return {};
    void* obj = safe_lookup(0xFFFFFFFFu, hash);   // all dictionaries
    for (int i = 0, n = g_ndicts.load(std::memory_order_acquire); !obj && i < n; ++i)
        obj = safe_lookup(g_dicts[i].load(std::memory_order_relaxed), hash);
    if (!obj) return {};
    uint64_t p = 0;
    if (!rd((uintptr_t)obj + 8, &p, 8) || p < 0x10000 || p > 0x7FFFFFFFFFFFull) return {};
    uint8_t b[512] = {};
    if (!rd((uintptr_t)p, b, sizeof b - 2)) return {};
    if (g_kind == 1) {
        size_t n = 0;
        while (n < sizeof b - 2 && b[n]) ++n;
        return std::string(reinterpret_cast<char*>(b), n);
    }
    const wchar_t* w = reinterpret_cast<const wchar_t*>(b);
    size_t n = 0;
    while (n < (sizeof b - 2) / 2 && w[n]) ++n;
    if (!n) return {};
    const int m = WideCharToMultiByte(CP_UTF8, 0, w, (int)n, nullptr, 0, nullptr, nullptr);
    std::string out(m > 0 ? m : 0, '\0');
    if (m > 0) WideCharToMultiByte(CP_UTF8, 0, w, (int)n, out.data(), m, nullptr, nullptr);
    return out;
}

bool text_hook_install(LogFn L, uint32_t template_label)
{
    if (g_installed) return true;
    uint8_t* base = find_game_base();
    if (!base) { L("text: game image not found"); return false; }
    uint8_t* target = base + kDictLookupRva;
    uint8_t cur[14] = {};
    if (!rd((uintptr_t)target, cur, 14)) {
        L("text: dictionary lookup not readable, using fallback name");
        return false;
    }
    // Another plugin (a translation mod, #121) may already have put a jump here. Then go through
    // MinHook, which keeps that plugin's jump in its trampoline, so both hooks stay in the chain.
    const bool other_hook = memcmp(cur, kPrologue, 14) != 0 &&
        (cur[0] == 0xE9 || cur[0] == 0xE8 || (cur[0] == 0xFF && cur[1] == 0x25) || (cur[0] == 0x48 && cur[1] == 0xB8) ||
         (cur[0] == 0x49 && cur[1] == 0xBB));
    if (memcmp(cur, kPrologue, 14) != 0 && !other_hook) {
        L("text: dictionary lookup not where expected (different game build?), using fallback name");
        return false;
    }
    g_template_label = template_label;
    g_mem = static_cast<uint8_t*>(VirtualAlloc(nullptr, kMemSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_mem) { L("text: alloc failed"); return false; }
    if (other_hook) {
        const MH_STATUS init = MH_Initialize();
        void* orig = nullptr;
        MH_STATUS st = (init == MH_OK || init == MH_ERROR_ALREADY_INITIALIZED)
                           ? MH_CreateHook(target, reinterpret_cast<void*>(&detour), &orig) : init;
        if (st == MH_OK) {
            g_orig = reinterpret_cast<DictLookupFn>(orig);
            st = MH_EnableHook(target);
        }
        if (st != MH_OK) {
            L("text: another plugin already hooks the dictionary lookup and chaining failed (%s); using fallback name",
              MH_StatusToString(st));
            g_orig = nullptr;
            return false;
        }
        g_installed = true;
        L("text: another plugin already hooks the dictionary lookup at game+%X (a translation mod?); chained after it, Custom label %08X",
          (unsigned)kDictLookupRva, kCustomLabel);
        return true;
    }

    // Trampoline: the 14 original bytes, then jmp [rip] back to target+14.
    uint8_t* tramp = g_mem + 0x1000;
    memcpy(tramp, kPrologue, 14);
    const uint8_t jmp_abs[6] = {0xFF, 0x25, 0, 0, 0, 0};
    memcpy(tramp + 14, jmp_abs, 6);
    const uint64_t back = (uint64_t)(uintptr_t)(target + 14);
    memcpy(tramp + 20, &back, 8);
    g_orig = reinterpret_cast<DictLookupFn>(tramp);

    // Patch: jmp [rip] -> detour (exactly 14 bytes, over whole instructions).
    uint8_t patch[14];
    memcpy(patch, jmp_abs, 6);
    const uint64_t to = (uint64_t)(uintptr_t)&detour;
    memcpy(patch + 6, &to, 8);
    DWORD old = 0;
    if (!VirtualProtect(target, 14, PAGE_EXECUTE_READWRITE, &old)) { L("text: VirtualProtect failed"); return false; }
    memcpy(target, patch, 14);
    FlushInstructionCache(GetCurrentProcess(), target, 14);
    DWORD tmp;
    VirtualProtect(target, 14, old, &tmp);
    g_installed = true;
    L("text: hooked dictionary lookup at game+%X; Custom label %08X", (unsigned)kDictLookupRva, kCustomLabel);
    return true;
}

void text_hook_set_station_names(std::vector<std::pair<uint32_t, std::string>> names) { g_pending_names = std::move(names); }

bool text_hook_rename_station(uint32_t label, const std::string& name)
{
    if (name.empty()) return false;
    for (auto& p : g_pending_names)
        if (p.first == label) p.second = name;   // (before the names are built: they're built with it)
    if (!g_fake.load() || !g_kind) return true;
    for (int i = 0, n = g_nnames.load(std::memory_order_acquire); i < n; ++i) {
        if (g_name_label[i] != label) continue;
        // Fill the buffer the game is not reading, then switch the text pointer in one store.
        const int next = g_name_active[i] ^ 1;
        uint8_t* b = g_mem + name_buf(i, next);
        if (!write_text(b, name)) return false;
        InterlockedExchange64(reinterpret_cast<volatile LONG64*>(g_mem + kNameObjBase + 0x10 * i + 8), (LONG64)(uintptr_t)b);
        g_name_active[i] = next;
        return true;
    }
    return false;
}

bool text_hook_have_template() { return g_template.load() != nullptr; }
bool text_hook_ready() { return g_fake.load() != nullptr; }
void text_hook_disable()
{
    g_song_ready = false;
    g_nnames = 0;
    g_fake = nullptr;
}

bool text_hook_build(LogFn L, const std::string& name)
{
    if (g_fake.load()) return true;
    const uintptr_t t = (uintptr_t)g_template.load();
    if (!t || name.empty()) return false;
    uint8_t obj[0x100] = {};
    if (!rd(t, obj, sizeof obj)) { L("text: template object unreadable"); return false; }
    for (int off = 0; off < 0x40; off += 16) {
        L("text: template +%02X: %016llx %016llx", off, *reinterpret_cast<unsigned long long*>(obj + off),
          *reinterpret_cast<unsigned long long*>(obj + off + 8));
    }
    // Text objects are { vtable (in the game image), const char* text }: on 1.0.2.1 the text is at +8.
    const uintptr_t base = (uintptr_t)find_game_base();
    const uint64_t vt = *reinterpret_cast<uint64_t*>(obj);
    if (!base || vt < base || vt >= base + 0x10000000ull) {
        L("text: template object has no vtable at +0 (%llx); using fallback name", (unsigned long long)vt);
        return false;
    }
    const int field = 8;
    char preview[96] = {};
    const int kind = text_kind((uintptr_t)*reinterpret_cast<uint64_t*>(obj + field), preview, sizeof preview);
    if (!kind) { L("text: template +8 is not text; using fallback name"); return false; }
    L("text: template text at +%02X (%s): \"%s\"", field, kind == 1 ? "UTF-8" : "UTF-16", preview);

    uint8_t* fake = g_mem;
    memset(g_mem, 0, 0x1000);
    memcpy(fake, obj, 0x10);   // vtable + text pointer only
    g_kind = kind;
    g_active = 0;
    if (!write_text(g_mem + kNameBuf[0], name)) return false;
    const uint64_t sp = (uint64_t)(uintptr_t)(g_mem + kNameBuf[0]);
    memcpy(fake + field, &sp, 8);
    // The song title / artist objects: same model, each pointing at its first (empty) buffer.
    song_layout();
    for (auto& st : g_song)
    for (SongText& s : st) {
        memcpy(g_mem + s.obj, obj, 0x10);
        memset(g_mem + s.buf[0], 0, 0x400);
        const uint64_t bp = (uint64_t)(uintptr_t)(g_mem + s.buf[0]);
        memcpy(g_mem + s.obj + field, &bp, 8);
        s.active = 0;
        s.label = 0;
    }
    g_song_ready.store(true, std::memory_order_release);
    int names = 0;
    for (const auto& [label, text] : g_pending_names) {
        if (names >= kMaxNames) break;
        uint8_t* o = g_mem + kNameObjBase + 0x10 * names;
        uint8_t* b = g_mem + name_buf(names, 0);
        memcpy(o, obj, 0x10);
        if (!write_text(b, text)) continue;
        const uint64_t bp = (uint64_t)(uintptr_t)b;
        memcpy(o + field, &bp, 8);
        g_name_active[names] = 0;
        g_name_label[names++] = label;
        L("text: station label %08X reads \"%s\"", label, text.c_str());
    }
    g_nnames.store(names, std::memory_order_release);
    g_fake = fake;
    L("text: Custom label %08X now reads \"%s\"", kCustomLabel, name.c_str());
    return true;
}

bool text_hook_set(const std::string& text)
{
    if (!g_fake.load() || !g_kind || text.empty()) return false;
    // Fill the buffer the game is NOT reading, then switch the text pointer in one aligned
    // 8-byte store, so a lookup on another thread sees either the old or the new name.
    const int next = g_active ^ 1;
    if (!write_text(g_mem + kNameBuf[next], text)) return false;
    InterlockedExchange64(reinterpret_cast<volatile LONG64*>(g_mem + 8), (LONG64)(uintptr_t)(g_mem + kNameBuf[next]));
    g_active = next;
    return true;
}

bool text_hook_set_song(const std::string& title, const std::string& artist, int station)
{
    if (!g_fake.load() || !g_kind || !g_song_ready.load() || station < 0 || station >= kSongStations) return false;
    const uint32_t id = kSongTextIdBase + uint32_t(station) * 10000 + (g_song_n[station]++ % 10000);
    const std::string* text[2] = {&title, &artist};
    for (int i = 0; i < 2; ++i) {
        SongText& s = g_song[station][i];
        if (text[i]->empty()) { s.label.store(0, std::memory_order_release); continue; }
        // Fill the buffer the game is not reading, switch the pointer, then publish the new label.
        const int next = s.active ^ 1;
        if (!write_text(g_mem + s.buf[next], *text[i])) { s.label.store(0, std::memory_order_release); continue; }
        InterlockedExchange64(reinterpret_cast<volatile LONG64*>(g_mem + s.obj + 8), (LONG64)(uintptr_t)(g_mem + s.buf[next]));
        s.active = next;
        char b[16];
        snprintf(b, sizeof b, "%u%c", id, i == 0 ? 'S' : 'A');
        s.label.store(joaat(b), std::memory_order_release);
    }
    return true;
}

uint32_t text_hook_song_label(bool artist, int station)
{
    if (!g_fake.load(std::memory_order_relaxed) || station < 0 || station >= kSongStations) return 0;
    return g_song[station][artist ? 1 : 0].label.load(std::memory_order_acquire);
}

unsigned long long text_hook_wheel_open_ms() { return g_open_ms.load(); }

} // namespace fm
