// TEMPORARY research build: see logo_probe.hpp. Game 1.0.2.1 (game_scarlett_master.exe) addresses.
//
// What it answers:
//  1. When the texture index of ttdb_ui.ttpf is parsed (3bdd340) compared with when the plugin starts.
//  2. The pack object the game builds for ttdb_ui.ttpf (f435f0): chunk table, count.
//  3. Which game code issues the logo reads (call stacks), to find how a texture's place becomes a chunk read.
//  4. The ui texture pool as built: count, tables, and three known logos' entries.
#include "logo_probe.hpp"
#include "wheel_probe.hpp"

#include <windows.h>
#include <MinHook.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <thread>

namespace fm {
namespace {

constexpr uintptr_t kParserRva = 0x3BDD340;    // texture index parser ("ETPF")
constexpr uintptr_t kPackOpenRva = 0xF435F0;   // pack opener ("RDS5")
constexpr uintptr_t kDeviceRva = 0x9C3E068;    // the file device the parser reads through
constexpr uintptr_t kPoolCountRva = 0x929CF18; // u32: texture pools so far
constexpr uintptr_t kPoolsRva = 0x929CF20;     // pool pointers
constexpr uintptr_t kTexTotalRva = 0x929D718;  // u32: textures in all pools
constexpr uint8_t kParserHead[12] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53};
constexpr uint8_t kPackOpenHead[12] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48};

struct Known {
    const char* name;
    uint64_t code;
};
constexpr Known kKnown[] = {
    {"Thrillbilly", 0x4565E7460CD71E92ull},
    {"The Safe Trap", 0x9356B9F36943ED24ull},
    {"Stockton FM", 0x105ACB2A26A0E144ull},
};

LogFn g_log = nullptr;
uint8_t* g_base = nullptr;
size_t g_size = 0;
const auto g_t0 = std::chrono::steady_clock::now();
std::atomic<void*> g_ui_pack{nullptr};
std::atomic<int> g_parses{0}, g_opens{0}, g_ds_opens{0}, g_ui_reads{0}, g_stacks{0}, g_logo_reads{0};
std::thread g_thread;

using Fn4 = uint64_t (*)(void*, void*, void*, void*);
Fn4 o_parser = nullptr, o_pack_open = nullptr;

unsigned ms() { return unsigned(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_t0).count()); }

bool rd(const void* a, void* out, size_t n)
{
    if (uintptr_t(a) < 0x10000) return false;
    __try { memcpy(out, a, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
uint64_t rq(const void* a) { uint64_t v = 0; rd(a, &v, 8); return v; }
uint32_t rd32(const void* a) { uint32_t v = 0; rd(a, &v, 4); return v; }

void hexdump(const char* tag, const void* a, size_t n)
{
    for (size_t off = 0; off < n; off += 32) {
        uint8_t b[32] = {};
        const bool ok = rd(static_cast<const uint8_t*>(a) + off, b, 32);
        char line[160];
        int k = snprintf(line, sizeof line, "logo-probe: %s +%03zX:", tag, off);
        for (int i = 0; i < 32 && ok; ++i) k += snprintf(line + k, sizeof line - k, i % 8 ? "%02x" : " %02x", b[i]);
        if (!ok) snprintf(line + k, sizeof line - k, " <unreadable>");
        g_log("%s", line);
    }
}

// "g+RVA" inside the game, "module+offset" elsewhere.
void where(const void* p, char* out, size_t n)
{
    const uint8_t* a = static_cast<const uint8_t*>(p);
    if (a >= g_base && a < g_base + g_size) { snprintf(out, n, "g+%X", unsigned(a - g_base)); return; }
    HMODULE m = nullptr;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(p), &m) && m) {
        GetModuleFileNameA(m, name, sizeof name);
        const char* s = strrchr(name, '\\');
        snprintf(out, n, "%s+%X", s ? s + 1 : name, unsigned(a - reinterpret_cast<const uint8_t*>(m)));
    } else {
        snprintf(out, n, "%p", p);
    }
}

void log_stack(const char* what)
{
    void* frames[28] = {};
    const USHORT got = RtlCaptureStackBackTrace(1, 28, frames, nullptr);
    char line[1024];
    int k = snprintf(line, sizeof line, "logo-probe: stack (%s):", what);
    for (USHORT i = 0; i < got && k < int(sizeof line) - 48; ++i) {
        char w[96];
        where(frames[i], w, sizeof w);
        k += snprintf(line + k, sizeof line - k, " %s", w);
    }
    g_log("%s", line);
}

bool ends_with(const wchar_t* path, const wchar_t* tail)
{
    wchar_t buf[512] = {};
    if (!rd(path, buf, sizeof(buf) - sizeof(wchar_t))) return false;
    buf[511] = 0;
    const size_t len = wcslen(buf), n = wcslen(tail);
    return len >= n && _wcsicmp(buf + len - n, tail) == 0;
}

void narrow_path(const wchar_t* path, char* out, size_t n)
{
    wchar_t buf[260] = {};
    out[0] = 0;
    if (!rd(path, buf, sizeof(buf) - sizeof(wchar_t))) return;
    buf[259] = 0;
    const wchar_t* s = buf;
    if (const wchar_t* d = wcsstr(buf, L"data\\")) s = d;   // shorten: from "data\" on
    size_t i = 0;
    for (; s[i] && i + 1 < n; ++i) out[i] = s[i] < 128 ? char(s[i]) : '?';
    out[i] = 0;
}

void dump_pool(unsigned i)
{
    const uint8_t* pools = g_base + kPoolsRva;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(rq(pools + 8ull * i));
    if (!p) { g_log("logo-probe: pool %u: null", i); return; }
    const uint32_t n = rd32(p + 0x20), id = rd32(p + 0x24);
    uint8_t f[3] = {};
    rd(p + 0x30, f, 3);
    g_log("logo-probe: pool %u at %p: %u textures, pack id %08X, flags %u mask %02X value %02X, info %p codes %p places %p buckets %p "
          "(t=%u ms)", i, p, n, id, f[0], f[1], f[2], (void*)rq(p), (void*)rq(p + 0x10), (void*)rq(p + 0x18), (void*)rq(p + 0x28), ms());
    if (n != 10013) return;   // the ui pack: look closer
    hexdump("ui pool", p, 0x38);
    const uint8_t* codes = reinterpret_cast<const uint8_t*>(rq(p + 0x10));
    const uint8_t* info = reinterpret_cast<const uint8_t*>(rq(p));
    const uint8_t* places = reinterpret_cast<const uint8_t*>(rq(p + 0x18));
    g_log("logo-probe: ui codes: first %016llX last %016llX", (unsigned long long)rq(codes),
          (unsigned long long)rq(codes + 8ull * (n - 1)));
    for (const Known& k : kKnown) {
        uint32_t lo = 0, hi = n;
        while (lo < hi) {
            const uint32_t mid = (lo + hi) / 2;
            if (rq(codes + 8ull * mid) < k.code) lo = mid + 1; else hi = mid;
        }
        if (lo >= n || rq(codes + 8ull * lo) != k.code) { g_log("logo-probe: %s %016llX not in the ui pool", k.name, (unsigned long long)k.code); continue; }
        const uint64_t word = rq(places + 8ull * (lo / 3));
        const uint32_t place = uint32_t(word >> (21 * (lo % 3))) & 0x1FFFFF;
        g_log("logo-probe: %s: index %u, info %016llX, place %05X (unit %X)", k.name, lo, (unsigned long long)rq(info + 8ull * lo),
              place, place >> 2);
    }
}

void dump_pack(const char* when)
{
    const uint8_t* o = static_cast<const uint8_t*>(g_ui_pack.load());
    if (!o) return;
    g_log("logo-probe: ui pack object %p (%s): chunks %llu at %p", o, when, (unsigned long long)rq(o + 0x28), (void*)rq(o + 0x20));
    hexdump("ui pack", o, 0x48);
    const uint8_t* tab = reinterpret_cast<const uint8_t*>(rq(o + 0x20));
    if (tab) hexdump("ui chunks", tab, 0x40);
}

uint64_t d_parser(void* a, void* b, void* c, void* d)
{
    const unsigned before = rd32(g_base + kPoolCountRva);
    const int n = g_parses.fetch_add(1);
    if (n < 64) g_log("logo-probe: index parser called (%p) at t=%u ms, pools before %u", a, ms(), before);
    if (n < 2) { hexdump("parser arg", a, 0x40); log_stack("index parser"); }
    const uint64_t r = o_parser(a, b, c, d);
    const unsigned after = rd32(g_base + kPoolCountRva);
    if (n < 64) g_log("logo-probe: index parser returned %llu, pools now %u", (unsigned long long)(r & 0xFF), after);
    if (after > before && after <= 256 && n < 64) dump_pool(after - 1);
    return r;
}

uint64_t d_pack_open(void* file, void* path, void* c, void* d)
{
    const uint64_t r = o_pack_open(file, path, c, d);
    const int n = g_opens.fetch_add(1);
    char p[200];
    narrow_path(static_cast<const wchar_t*>(path), p, sizeof p);
    if (n < 80) g_log("logo-probe: pack open %s -> %p (file %p) at t=%u ms", p, (void*)r, file, ms());
    if (r && ends_with(static_cast<const wchar_t*>(path), L"ttdb_ui.ttpf")) {
        g_ui_pack = reinterpret_cast<void*>(r);
        dump_pack("just opened");
        log_stack("ui pack open");
    }
    return r;
}

bool hook(uintptr_t rva, const uint8_t* head, void* detour, void** orig, const char* name)
{
    uint8_t cur[12] = {};
    if (!rd(g_base + rva, cur, 12) || memcmp(cur, head, 12) != 0) { g_log("logo-probe: %s is not as expected; not hooked", name); return false; }
    if (MH_CreateHook(g_base + rva, detour, orig) == MH_OK && MH_EnableHook(g_base + rva) == MH_OK) return true;
    g_log("logo-probe: could not hook the %s", name);
    return false;
}

void watch()
{
    unsigned seen = 0;
    for (int t = 0; t < 1500; ++t) {   // 5 minutes
        const unsigned c = rd32(g_base + kPoolCountRva);
        if (c <= 256)
            for (; seen < c; ++seen)
                if (g_parses.load() == 0 || t == 0) dump_pool(seen);   // pools the parser hook did not see
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    g_log("logo-probe: done watching; %u pools, %u textures in all, %d index parses seen, %d pack opens", rd32(g_base + kPoolCountRva),
          rd32(g_base + kTexTotalRva), g_parses.load(), g_opens.load());
}

} // namespace

void logo_probe_start(LogFn log)
{
    g_log = log;
    g_base = find_game_base();
    if (!g_base) { log("logo-probe: game not found; off"); return; }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_base + dos->e_lfanew);
    g_size = nt->OptionalHeader.SizeOfImage;
    log("logo-probe: RESEARCH BUILD (logs only). At start: %u texture pools, %u textures", rd32(g_base + kPoolCountRva),
        rd32(g_base + kTexTotalRva));
    const void* dev = reinterpret_cast<const void*>(rq(g_base + kDeviceRva));
    const uint8_t* vt = dev ? reinterpret_cast<const uint8_t*>(rq(dev)) : nullptr;
    char w1[96] = "?", w2[96] = "?";
    if (vt) { where(reinterpret_cast<void*>(rq(vt + 0x28)), w1, sizeof w1); where(reinterpret_cast<void*>(rq(vt + 0x60)), w2, sizeof w2); }
    log("logo-probe: file device %p: open %s, read %s", dev, w1, w2);
    const MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) { log("logo-probe: hook library failed"); return; }
    const bool a = hook(kParserRva, kParserHead, (void*)&d_parser, (void**)&o_parser, "texture index parser");
    const bool b = hook(kPackOpenRva, kPackOpenHead, (void*)&d_pack_open, (void**)&o_pack_open, "pack opener");
    log("logo-probe: hooks: index parser %s, pack opener %s (t=%u ms)", a ? "on" : "off", b ? "on" : "off", ms());
    g_thread = std::thread(watch);
    g_thread.detach();
}

void logo_probe_ds_open(const wchar_t* path, void* file)
{
    if (!g_log || !path || !wcsstr(path, L"ttdb")) return;
    if (g_ds_opens.fetch_add(1) >= 60) return;
    char p[200];
    narrow_path(path, p, sizeof p);
    g_log("logo-probe: DirectStorage opens %s -> %p (t=%u ms)", p, file, ms());
}

void logo_probe_ds_read(const void* source, uint64_t offset, uint32_t source_size, uint32_t destination_size, uint64_t options,
                        bool ui_file, bool logo)
{
    if (!g_log) return;
    if (logo) {
        const int n = g_logo_reads.fetch_add(1);
        if (n < 3) {
            g_log("logo-probe: logo read: offset %llX, %u -> %u bytes, options %llX (t=%u ms)", (unsigned long long)offset,
                  source_size, destination_size, (unsigned long long)options, ms());
            log_stack("logo read");
            if (n == 0) dump_pack("at the logo read");
        }
        return;
    }
    if (!ui_file) return;
    const int n = g_ui_reads.fetch_add(1);
    if (n < 40)
        g_log("logo-probe: ui read #%d: file %p offset %llX, %u -> %u bytes, options %llX (t=%u ms)", n, source,
              (unsigned long long)offset, source_size, destination_size, (unsigned long long)options, ms());
    if (n < 3 && g_stacks.fetch_add(1) < 3) log_stack("ui read");
}

} // namespace fm
