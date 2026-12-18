// Custom's own logo picture: see custom_logo.hpp.
//
// The texture (radio_mudclub, Thrillbilly Mud Club Radio) is 256x256 BC7 in the console's tiled layout
// (Gfx10 S4K: 16 x 16 blocks of 16 bytes per 4 KiB tile), 65536 bytes, one mip. The game reads it
// with DirectStorage when the wheel's logos load; the plugin hands that read the encoded picture.
#include "custom_logo.hpp"
#include "wheel_inject.hpp"
#include "wheel_probe.hpp"

#include <windows.h>
#include <wincodec.h>
#include <MinHook.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <thread>

namespace fm {
namespace {

using Microsoft::WRL::ComPtr;

constexpr int kSize = 256;                 // pixels
constexpr int kBlocks = kSize / 4;         // 64 x 64 BC7 blocks
constexpr size_t kTexBytes = 65536;

LogFn g_log = nullptr;
std::thread g_thread;
std::atomic<bool> g_stop{false};

// ---- the picture -------------------------------------------------------------------------------
// Read the PNG from this module (the ASI, or the offline test executable).
HRESULT open_picture(IWICImagingFactory* factory, const std::wstring& path, IWICBitmapDecoder** out)
{
    if (!path.empty())
        return factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, out);
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&open_picture), &self))
        return HRESULT_FROM_WIN32(GetLastError());
    const auto info = FindResourceW(self, L"RADIO_DEFAULT_LOGO", MAKEINTRESOURCEW(10)); // RCDATA
    if (!info) return HRESULT_FROM_WIN32(GetLastError());
    const auto data = LoadResource(self, info);
    auto bytes = data ? static_cast<BYTE*>(LockResource(data)) : nullptr;
    const auto size = SizeofResource(self, info);
    if (!bytes || !size) return E_FAIL;
    ComPtr<IWICStream> stream;
    HRESULT hr = factory->CreateStream(&stream);
    if (FAILED(hr)) return hr;
    hr = stream->InitializeFromMemory(bytes, size);
    if (FAILED(hr)) return hr;
    return factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, out);
}

bool load_rgba(const std::wstring& path, std::vector<uint8_t>& rgba, std::string& error)
{
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool ok = false;
    {
        ComPtr<IWICImagingFactory> f;
        ComPtr<IWICBitmapDecoder> dec;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> conv;
        ComPtr<IWICBitmapScaler> scaler;
        UINT w = 0, h = 0;
        HRESULT hr = S_OK;
        char code[32];
        if (FAILED(hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) {
            std::snprintf(code, sizeof(code), " (%08lX)", (unsigned long)hr);
            error = std::string("Windows' image decoder is not available") + code;
        } else if (FAILED(hr = open_picture(f.Get(), path, &dec))) {
            std::snprintf(code, sizeof(code), " (%08lX)", (unsigned long)hr);
            error = std::string("cannot open the picture (missing, or not a format Windows can read)") + code;
        }
        else if (FAILED(dec->GetFrame(0, &frame)) || FAILED(frame->GetSize(&w, &h)) || !w || !h)
            error = "cannot read the picture";
        else if (FAILED(f->CreateFormatConverter(&conv)) ||
                 FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom)))
            error = "cannot convert the picture to RGBA";
        else {
            IWICBitmapSource* src = conv.Get();
            if (w != kSize || h != kSize) {
                if (FAILED(f->CreateBitmapScaler(&scaler)) ||
                    FAILED(scaler->Initialize(conv.Get(), kSize, kSize, WICBitmapInterpolationModeHighQualityCubic))) {
                    error = "cannot resize the picture";
                    src = nullptr;
                } else {
                    src = scaler.Get();
                }
            }
            rgba.assign(size_t(kSize) * kSize * 4, 0);
            if (src && SUCCEEDED(src->CopyPixels(nullptr, kSize * 4, (UINT)rgba.size(), rgba.data())))
                ok = true;
            else if (src)
                error = "cannot read the picture's pixels";
        }
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return ok;
}

// ---- BC7 mode 6 (one subset, RGBA 7.7.7.7 endpoints with a p-bit each, 4-bit indices) ---------
constexpr int kWeights[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};

struct Fit {
    long long err = -1;
    int e0[4]{}, e1[4]{}, pb0 = 0, pb1 = 0, idx[16]{};
};

void encode_block(const int p[16][4], uint8_t out[16])
{
    int lo[4], hi[4];
    for (int c = 0; c < 4; ++c) {
        lo[c] = 255; hi[c] = 0;
        for (int i = 0; i < 16; ++i) { lo[c] = std::min(lo[c], p[i][c]); hi[c] = std::max(hi[c], p[i][c]); }
    }
    Fit best;
    for (int round = 0; round < 2; ++round) {
        for (int pb0 = 0; pb0 < 2; ++pb0)
            for (int pb1 = 0; pb1 < 2; ++pb1) {
                Fit f;
                f.pb0 = pb0; f.pb1 = pb1;
                int c0[4], c1[4];
                for (int c = 0; c < 4; ++c) {
                    f.e0[c] = std::clamp((lo[c] - pb0 + 1) >> 1, 0, 127);
                    f.e1[c] = std::clamp((hi[c] - pb1 + 1) >> 1, 0, 127);
                    c0[c] = (f.e0[c] << 1) | pb0;
                    c1[c] = (f.e1[c] << 1) | pb1;
                }
                int pal[16][4];
                for (int k = 0; k < 16; ++k)
                    for (int c = 0; c < 4; ++c) pal[k][c] = ((64 - kWeights[k]) * c0[c] + kWeights[k] * c1[c] + 32) >> 6;
                f.err = 0;
                for (int i = 0; i < 16; ++i) {
                    int bk = 0;
                    long long bd = -1;
                    for (int k = 0; k < 16; ++k) {
                        long long d = 0;
                        for (int c = 0; c < 4; ++c) { const long long t = p[i][c] - pal[k][c]; d += t * t; }
                        if (bd < 0 || d < bd) { bd = d; bk = k; }
                    }
                    f.idx[i] = bk;
                    f.err += bd;
                }
                if (best.err < 0 || f.err < best.err) best = f;
            }
        // Endpoints refit once by least squares on the chosen indices.
        double a11 = 0, a12 = 0, a22 = 0;
        for (int i = 0; i < 16; ++i) {
            const double w = kWeights[best.idx[i]] / 64.0;
            a11 += (1 - w) * (1 - w); a12 += (1 - w) * w; a22 += w * w;
        }
        const double det = a11 * a22 - a12 * a12;
        if (det > 1e-9) {
            for (int c = 0; c < 4; ++c) {
                double b1 = 0, b2 = 0;
                for (int i = 0; i < 16; ++i) {
                    const double w = kWeights[best.idx[i]] / 64.0;
                    b1 += (1 - w) * p[i][c]; b2 += w * p[i][c];
                }
                lo[c] = std::clamp((int)std::nearbyint((a22 * b1 - a12 * b2) / det), 0, 255);
                hi[c] = std::clamp((int)std::nearbyint((a11 * b2 - a12 * b1) / det), 0, 255);
            }
        }
    }
    // The first pixel's index must have its top bit clear: swap the endpoints if it does not.
    if (best.idx[0] >= 8) {
        for (int c = 0; c < 4; ++c) std::swap(best.e0[c], best.e1[c]);
        std::swap(best.pb0, best.pb1);
        for (int& i : best.idx) i = 15 - i;
    }
    std::memset(out, 0, 16);
    int pos = 0;
    auto put = [&](uint32_t v, int bits) {
        for (int b = 0; b < bits; ++b, ++pos)
            if (v >> b & 1) out[pos >> 3] |= uint8_t(1u << (pos & 7));
    };
    put(1u << 6, 7);                                   // mode 6
    for (int c = 0; c < 4; ++c) { put(best.e0[c], 7); put(best.e1[c], 7); }
    put(best.pb0, 1);
    put(best.pb1, 1);
    put(best.idx[0], 3);
    for (int i = 1; i < 16; ++i) put(best.idx[i], 4);
}

// Byte offset of block (x, y) in the tiled texture: 4 KiB tiles of 16 x 16 blocks, row-major, and
// inside a tile the block's bits in the order y0 y1 x0 x1 y2 x2 y3 x3.
size_t tiled_offset(int x, int y)
{
    static constexpr struct { bool is_x; int bit; } kEq[8] = {
        {false, 0}, {false, 1}, {true, 0}, {true, 1}, {false, 2}, {true, 2}, {false, 3}, {true, 3}};
    unsigned a = 0;
    for (int k = 0; k < 8; ++k) a |= unsigned(((kEq[k].is_x ? x % 16 : y % 16) >> kEq[k].bit) & 1) << k;
    const size_t tile = size_t(y / 16) * (kBlocks / 16) + x / 16;
    return tile * 4096 + a * 16;
}

// ---- the game's DirectStorage --------------------------------------------------------------------
// The title reads the texture with one DirectStorage request: zlib data from ttdb_ui.ttpf, inflated
// into its memory. Runners provide XCRDAPI.dll's interface (larp in its own code), and the title calls
// it through its objects' method tables; the plugin replaces two methods: opening a file (to know
// ttdb_ui.ttpf's file objects) and enqueuing a request. The texture's request is passed on reading
// the encoded picture from memory instead.

// A read request as the title builds it, 0x48 bytes.
struct DsRequest {
    uint64_t options;
    void* destination;
    uint64_t page_offset;
    uint32_t destination_size;
    uint32_t pad0;
    const void* source;          // a file object, or with kMemorySource an address
    uint64_t offset;
    uint32_t source_size;
    uint32_t intermediate_size;
    uint64_t tag;
    const char* name;
};
static_assert(sizeof(DsRequest) == 0x48, "DirectStorage request layout");

struct DsQueueDesc {
    uint64_t source_type;
    uint16_t capacity;
    int8_t priority;
    const char* name;
    uint64_t unknown;
};

constexpr uint64_t kZlib = 1;
constexpr uint64_t kBcpack = 0xFull << 1;
constexpr uint64_t kPageDestination = 1ull << 21;
constexpr uint64_t kMemorySource = 1ull << 22;

// GTA VI 1.0.2.1 (game_scarlett_master.exe): where XCRDAPI.dll!DStorageGetFactory's address is kept,
// and where the texture's compressed data lies in ttdb_ui.ttpf.
constexpr uintptr_t kGetFactoryIatRva = 0x6793FB8;
constexpr uint64_t kLogoOffset = 0xDE2B600;
constexpr uint32_t kLogoPacked = 55167;
constexpr GUID kFactoryIid = {0x62959D11, 0xD45F, 0x4884, {0xA0, 0xA3, 0xF7, 0x86, 0x2E, 0xA2, 0x43, 0xAE}};
constexpr int kOpenFileSlot = 4, kCreateQueueSlot = 10, kEnqueueSlot = 3;

using GetFactoryFn = HRESULT (*)(const GUID*, void**);
using OpenFileFn = HRESULT (*)(void*, const wchar_t*, const GUID*, void**);
using CreateQueueFn = HRESULT (*)(void*, const DsQueueDesc*, const GUID*, void**);
using EnqueueFn = void (*)(void*, const DsRequest*);

std::vector<uint8_t> g_picture;                // the encoded picture; set before the hooks go in
std::atomic<OpenFileFn> g_open_file{nullptr};
std::atomic<EnqueueFn> g_enqueue{nullptr};
void** g_open_file_slot = nullptr;
void** g_enqueue_slot = nullptr;
std::atomic<void*> g_ui_files[8]{};            // ttdb_ui.ttpf's file objects, as they are opened
std::atomic<int> g_logged{0};
std::atomic<int> g_swapped{0};
std::atomic<bool> g_seen_read{false};

bool ends_with_ui_pool(const wchar_t* path)
{
    static constexpr wchar_t kName[] = L"ttdb_ui.ttpf";
    constexpr size_t n = sizeof(kName) / sizeof(kName[0]) - 1;
    const size_t len = std::wcslen(path);
    return len >= n && _wcsicmp(path + len - n, kName) == 0 && (len == n || path[len - n - 1] == L'\\' || path[len - n - 1] == L'/');
}

HRESULT hooked_open_file(void* factory, const wchar_t* path, const GUID* iid, void** out)
{
    const HRESULT hr = g_open_file.load()(factory, path, iid, out);
    if (SUCCEEDED(hr) && path && out && *out && ends_with_ui_pool(path)) {
        for (auto& slot : g_ui_files) {
            void* expected = nullptr;
            if (slot.compare_exchange_strong(expected, *out)) break;
        }
    }
    return hr;
}

// 0: not the texture; 1: the texture's request from a known ttdb_ui.ttpf; 2: from a file not seen opened.
int logo_request(const DsRequest& r)
{
    if (r.offset != kLogoOffset || r.source_size != kLogoPacked || r.destination_size != kTexBytes) return 0;
    if (r.options & (kMemorySource | kPageDestination | kBcpack) || !(r.options & kZlib)) return 0;
    bool any_known = false;
    for (auto& slot : g_ui_files) {
        void* f = slot.load();
        if (!f) break;
        any_known = true;
        if (f == r.source) return 1;
    }
    return any_known ? 0 : 2;
}


// ---- EXPERIMENT (branch logo-research): a logo texture of our own ------------------------------------
// The game reads ttdb_ui.ttpf's texture index (chunk 0, stored as is) through DirectStorage: a 16-byte header with the
// texture count N, N 16-byte descriptors, N 8-byte codes; it sorts the codes itself. Texture data is found through the
// pack's chunk table (pack object +0x20, count +0x28, logical size +8), loaded with plain file reads when the pack opens
// (f435f0). The plugin adds kExtra textures: extra chunks past the end of the pack (at positions past the end of the
// file, answered from memory), and descriptors / codes in the index reads. Custom's wheel record then uses texture 0.
constexpr uintptr_t kPackOpenRva = 0xF435F0;
constexpr uint8_t kPackOpenHead[12] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48};
constexpr uintptr_t kAllocRva = 0x4F97130;      // the game's allocator (size) -> memory
// The game's own imports (the runner maps the game's paths through them): CreateFileW, ReadFile, CloseHandle.
constexpr uintptr_t kCreateFileIatRva = 0x6793900, kReadFileIatRva = 0x6793970, kCloseHandleIatRva = 0x67939E0;
constexpr uintptr_t kPoolCountRva = 0x929CF18;  // u32: texture pools
constexpr uintptr_t kPoolsRva = 0x929CF20;      // pool pointers
constexpr uint32_t kUiChunks = 11912;           // chunk entries, the end marker included
constexpr uint64_t kUiEndPage = 0x52E74;        // the end marker's page (4 KiB pages)
constexpr uint32_t kUiTextures = 10013;
constexpr uint64_t kIndexRaw = 0x17500;         // the index in the file
constexpr uint64_t kTemplateCode = 0x4565E7460CD71E92ull;   // Thrillbilly's logo: the descriptor new logos copy
constexpr int kExtra = 1;
constexpr uint64_t kFakeRaw = 0x40000000;       // where the new logos "lie" in the file (past its end), 64 KiB apart
constexpr uint64_t kLogoPages = kTexBytes / 4096;

using PackOpenFn = void* (*)(void*, const wchar_t*, void*, void*);
PackOpenFn o_pack_open = nullptr;
uint8_t* g_game = nullptr;
std::vector<uint8_t> g_hdr, g_descs, g_codes;   // the index as the game gets it
uint64_t g_extra_code[kExtra] = {};
std::atomic<const void*> g_main_ui{nullptr};    // data\ttdb\ui\ttdb_ui.ttpf's file object, once extended
std::atomic<bool> g_tried{false};               // only the first ui pack the game opens (the main one)
std::atomic<bool> g_extra_active{false};        // Custom's wheel record uses the new texture
std::atomic<int> g_index_served{0}, g_extra_served{0};
uint8_t g_blank[kTexBytes] = {};                // until the picture is ready
// EXPERIMENT (cover test): where the new logo was read into, and a second picture to swap in.
std::atomic<void*> g_dest{nullptr};
std::vector<uint8_t> g_picture_b;

bool gsame(const void* a, const void* b, size_t n)
{
    __try { return memcmp(a, b, n) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool grd(const void* a, void* out, size_t n)
{
    if (uintptr_t(a) < 0x10000) return false;
    __try { memcpy(out, a, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool gwr(void* a, const void* in, size_t n)
{
    if (uintptr_t(a) < 0x10000) return false;
    __try { memcpy(a, in, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
uint64_t gq(const void* a) { uint64_t v = 0; grd(a, &v, 8); return v; }

bool is_main_ui(const wchar_t* path)
{
    static constexpr wchar_t kTail[] = L"data\\ttdb\\ui\\ttdb_ui.ttpf";
    wchar_t buf[520] = {};
    if (!grd(path, buf, sizeof(buf) - sizeof(wchar_t))) return false;
    const size_t len = wcslen(buf), n = wcslen(kTail);
    return len >= n && _wcsicmp(buf + len - n, kTail) == 0;
}

// The game's index, from the file, with the new textures added. False if it is not the one expected.
bool build_index(const wchar_t* path)
{
    using CreateFileFn = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    using ReadFileFn = BOOL(WINAPI*)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
    using CloseFn = BOOL(WINAPI*)(HANDLE);
    const auto create = reinterpret_cast<CreateFileFn>(gq(g_game + kCreateFileIatRva));
    const auto read = reinterpret_cast<ReadFileFn>(gq(g_game + kReadFileIatRva));
    const auto close = reinterpret_cast<CloseFn>(gq(g_game + kCloseHandleIatRva));
    char shown[260] = {};
    for (size_t i = 0; i + 1 < sizeof shown && path[i]; ++i) shown[i] = path[i] < 128 ? char(path[i]) : '?';
    if (!create || !read || !close) { g_log("logo-extra: the game's file functions were not found"); return false; }
    const HANDLE f = create(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE || !f) { g_log("logo-extra: cannot open %s to read its index (%lu)", shown, GetLastError()); return false; }
    std::vector<uint8_t> idx(16 + size_t(kUiTextures) * 24);
    OVERLAPPED at{};
    at.Offset = DWORD(kIndexRaw);
    DWORD got = 0;
    const bool ok = read(f, idx.data(), DWORD(idx.size()), &got, &at) && got == idx.size();
    close(f);
    if (!ok) { g_log("logo-extra: cannot read the index of %s (%lu, %lu bytes)", shown, GetLastError(), got); return false; }
    uint32_t magic = 0, n = 0;
    memcpy(&magic, idx.data(), 4);
    memcpy(&n, idx.data() + 8, 4);
    if (!ok || magic != 0x46505445 || n != kUiTextures) { g_log("logo-extra: the ui index is not as expected (%08X, %u textures)", magic, n); return false; }
    const uint8_t* descs = idx.data() + 16;
    const uint8_t* codes = descs + size_t(n) * 16;
    auto has = [&](uint64_t code) {
        for (uint32_t i = 0; i < n; ++i) { uint64_t c; memcpy(&c, codes + 8ull * i, 8); if (c == code) return int(i); }
        return -1;
    };
    const int tpl = has(kTemplateCode);
    if (tpl < 0) { g_log("logo-extra: Thrillbilly's logo is not in the ui index"); return false; }
    uint64_t lo, hi;
    memcpy(&lo, descs + 16ull * tpl, 8);
    memcpy(&hi, descs + 16ull * tpl + 8, 8);
    g_hdr.assign(idx.begin(), idx.begin() + 16);
    const uint32_t n2 = n + kExtra;
    memcpy(g_hdr.data() + 8, &n2, 4);
    g_descs.assign(descs, descs + size_t(n) * 16);
    g_codes.assign(codes, codes + size_t(n) * 8);
    for (int i = 0; i < kExtra; ++i) {
        uint64_t code = 0xC0570C0570000000ull + uint64_t(i) * 0x101;   // "custom" logo codes, checked to be new
        while (has(code) >= 0) ++code;
        g_extra_code[i] = code;
        const uint64_t h = (hi & ~0x1FFFFFull) | (kUiEndPage + uint64_t(i) * kLogoPages);
        g_descs.insert(g_descs.end(), reinterpret_cast<const uint8_t*>(&lo), reinterpret_cast<const uint8_t*>(&lo) + 8);
        g_descs.insert(g_descs.end(), reinterpret_cast<const uint8_t*>(&h), reinterpret_cast<const uint8_t*>(&h) + 8);
        g_codes.insert(g_codes.end(), reinterpret_cast<const uint8_t*>(&code), reinterpret_cast<const uint8_t*>(&code) + 8);
    }
    g_log("logo-extra: index ready: %u + %d textures (template descriptor %016llX %016llX)", n, kExtra, (unsigned long long)lo,
          (unsigned long long)hi);
    return true;
}

// Called when the game opens a pack (on its thread, before it reads anything from it).
void extend_pack(void* obj, void* file, const wchar_t* path)
{
    uint8_t* o = static_cast<uint8_t*>(obj);
    uint32_t count = 0;
    grd(o + 0x28, &count, 4);
    const uint64_t* tab = reinterpret_cast<const uint64_t*>(gq(o + 0x20));
    const uint64_t size = gq(o + 8), last = tab ? gq(tab + count - 1) : 0;
    if (gq(o) != uint64_t(file) || count != kUiChunks || size != kUiEndPage * 4096 || ((last >> 30) & 0x3FFFFF) != kUiEndPage) {
        g_log("logo-extra: the ui pack is not as expected (chunks %u, size %llX); no logos of our own", count, (unsigned long long)size);
        return;
    }
    if (!build_index(path)) return;
    auto alloc = reinterpret_cast<void* (*)(size_t)>(g_game + kAllocRva);
    uint64_t* nt = static_cast<uint64_t*>(alloc(size_t(kUiChunks + kExtra) * 8));
    if (!nt || !grd(tab, nt, size_t(kUiChunks - 1) * 8)) { g_log("logo-extra: cannot copy the chunk table"); return; }
    for (int i = 0; i <= kExtra; ++i)   // the new chunks (stored as is), then the end marker
        nt[kUiChunks - 1 + i] = ((kUiEndPage + uint64_t(i) * kLogoPages) << 30) | (((kFakeRaw + uint64_t(i) * kTexBytes) >> 8) & 0xFFFFFF);
    const uint32_t c2 = kUiChunks + kExtra;
    const uint64_t s2 = (kUiEndPage + kExtra * kLogoPages) * 4096;
    if (!gwr(o + 0x20, &nt, 8) || !gwr(o + 0x28, &c2, 4) || !gwr(o + 8, &s2, 8)) { g_log("logo-extra: cannot change the pack"); return; }
    g_main_ui = file;   // the index reads that follow get the new textures
    g_log("logo-extra: ui pack extended: %d new logo texture(s) at page %llX on (chunks %u -> %u)", kExtra,
          (unsigned long long)kUiEndPage, kUiChunks, c2);
}

void* d_pack_open(void* file, const wchar_t* path, void* c, void* d)
{
    void* obj = o_pack_open(file, path, c, d);
    if (obj && is_main_ui(path) && !g_tried.exchange(true)) extend_pack(obj, file, path);
    return obj;
}

// Our answer to a read of the main ui pack (the index, or a new logo), or null to let it through.
const uint8_t* extra_answer(const DsRequest& r)
{
    const uint64_t off = r.offset, n = r.source_size;
    if (off == kIndexRaw && n == g_hdr.size()) return g_hdr.data();
    if (off == kIndexRaw + 16 && n == g_descs.size()) return g_descs.data();
    if (off == kIndexRaw + 16 + g_descs.size() && n == g_codes.size()) return g_codes.data();
    if (off >= kFakeRaw && off < kFakeRaw + kExtra * kTexBytes) {
        const uint64_t within = (off - kFakeRaw) % kTexBytes;
        if (within + n > kTexBytes) return nullptr;
        const uint8_t* pic = g_picture.size() == kTexBytes ? g_picture.data() : g_blank;
        return pic + within;
    }
    return nullptr;
}

// After the index is read: is the new texture really in the game's ui pool? Then Custom's record uses it.
bool check_pool()
{
    const uint32_t pools = uint32_t(gq(g_game + kPoolCountRva));
    for (uint32_t i = 0; i < (pools & 0xFF); ++i) {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(gq(g_game + kPoolsRva + 8ull * i));
        uint32_t n = 0;
        if (!p || !grd(p + 0x20, &n, 4) || n != kUiTextures + kExtra) continue;
        const uint8_t* codes = reinterpret_cast<const uint8_t*>(gq(p + 0x10));
        uint32_t lo = 0, hi = n;
        while (lo < hi) { const uint32_t m = (lo + hi) / 2; if (gq(codes + 8ull * m) < g_extra_code[0]) lo = m + 1; else hi = m; }
        if (lo < n && gq(codes + 8ull * lo) == g_extra_code[0]) {
            g_log("logo-extra: the game's ui pool (%u textures) has the new logo %016llX (entry %u)", n, (unsigned long long)g_extra_code[0], lo);
            return true;
        }
    }
    return false;
}

bool install_pack_hook()
{
    g_game = find_game_base();
    if (!g_game) return false;
    uint8_t head[12] = {};
    if (!grd(g_game + kPackOpenRva, head, 12) || memcmp(head, kPackOpenHead, 12) != 0) { g_log("logo-extra: pack opener not as expected; off"); return false; }
    const MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) return false;
    void* t = g_game + kPackOpenRva;
    if (MH_CreateHook(t, reinterpret_cast<void*>(&d_pack_open), reinterpret_cast<void**>(&o_pack_open)) != MH_OK || MH_EnableHook(t) != MH_OK) {
        g_log("logo-extra: cannot hook the pack opener; off");
        return false;
    }
    g_log("logo-extra: EXPERIMENT: adding %d logo texture(s) of our own to the game's ui pack", kExtra);
    return true;
}

void hooked_enqueue(void* queue, const DsRequest* request)
{
    const EnqueueFn next = g_enqueue.load();
    if (!g_seen_read.exchange(true)) g_log("logo: the game's DirectStorage reads now pass through the plugin");
    if (request && request->source == g_main_ui.load() && !(request->options & kMemorySource))
        if (const uint8_t* answer = extra_answer(*request)) {
            DsRequest mine = *request;
            mine.options = (request->options & ~kZlib) | kMemorySource;
            mine.source = answer;
            mine.offset = 0;
            mine.intermediate_size = 0;
            const bool logo = request->offset >= kFakeRaw;
            if (logo && request->offset == kFakeRaw && request->source_size == kTexBytes && request->destination)
                g_dest = request->destination;   // where the game keeps the new logo (the flip test writes there)
            if (logo ? g_extra_served.fetch_add(1) < 24 : g_index_served.fetch_add(1) < 3)
                g_log("logo-extra: %s read answered (offset %llX, %u -> %u bytes, options %llX, into %p, t=%llu s)",
                      logo ? "new logo" : "index", (unsigned long long)request->offset, request->source_size,
                      request->destination_size, (unsigned long long)request->options, request->destination,
                      (unsigned long long)(GetTickCount64() / 1000));
            next(queue, &mine);
            return;
        }
    if (request && request->offset == kLogoOffset && !g_extra_active.load()) {
        if (const int how = logo_request(*request)) {
            DsRequest mine = *request;
            mine.options = (request->options & ~kZlib) | kMemorySource;
            mine.source = g_picture.data();
            mine.offset = 0;
            mine.source_size = uint32_t(kTexBytes);
            mine.intermediate_size = 0;
            if (g_swapped.fetch_add(1) < 4)
                g_log("logo: the game is loading the logo texture; it gets your picture%s",
                      how == 2 ? " (the pool file was opened before the plugin started; matched by position)" : "");
            next(queue, &mine);
            return;
        }
        if (g_logged.fetch_add(1) < 4)
            g_log("logo: a read at the logo's position that is not the logo (options %llX, %u -> %u bytes); left alone",
                  (unsigned long long)request->options, request->source_size, request->destination_size);
    }
    next(queue, request);
}

bool readable_ptr(const void* p, size_t n, bool exec)
{
    MEMORY_BASIC_INFORMATION mbi{};
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
        return false;
    if (exec && !(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        return false;
    return static_cast<const uint8_t*>(p) + n <= static_cast<const uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
}

// Calls into the runner, guarded: a runner that does not offer these the way larp does fails here
// instead of taking the game down.
HRESULT seh_get_factory(GetFactoryFn fn, void** out)
{
    __try {
        return fn(&kFactoryIid, out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return E_FAIL;
    }
}

HRESULT seh_create_queue(CreateQueueFn fn, void* factory, const DsQueueDesc* desc, void** out)
{
    __try {
        return fn(factory, desc, nullptr, out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return E_FAIL;
    }
}

bool patch_slot(void** slot, void* fn, void** old)
{
    DWORD prot = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &prot)) return false;
    *old = InterlockedExchangePointer(slot, fn);
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), prot, &ignored);
    FlushInstructionCache(GetCurrentProcess(), slot, sizeof(void*));
    return true;
}

// Finds the runner's DirectStorage methods and puts the hooks in. Empty on success, else why not.
std::string install_hooks()
{
    uint8_t* const game = find_game_base();
    if (!game) return "the game was not found in memory";
    auto** const iat = reinterpret_cast<void**>(game + kGetFactoryIatRva);
    if (!readable_ptr(iat, sizeof(void*), false)) return "the game's DirectStorage import is not readable (another game version?)";
    auto* const get_factory = reinterpret_cast<GetFactoryFn>(*iat);
    if (!readable_ptr(reinterpret_cast<void*>(get_factory), 1, true)) return "DirectStorage is not set up yet";

    void* factory = nullptr;
    if (FAILED(seh_get_factory(get_factory, &factory)) || !readable_ptr(factory, sizeof(void*), false))
        return "DirectStorage did not hand out its factory";
    auto** const factory_methods = *static_cast<void***>(factory);
    if (!readable_ptr(factory_methods, sizeof(void*) * (kCreateQueueSlot + 1), false)) return "DirectStorage's factory looks different";

    // A queue of our own shows the method table every queue shares. It stays open and empty.
    const DsQueueDesc desc{0, 128, 0, "custom-radio logo", 1};
    void* queue = nullptr;
    auto* const create_queue = reinterpret_cast<CreateQueueFn>(factory_methods[kCreateQueueSlot]);
    if (!readable_ptr(reinterpret_cast<void*>(create_queue), 1, true) ||
        FAILED(seh_create_queue(create_queue, factory, &desc, &queue)) || !readable_ptr(queue, sizeof(void*), false))
        return "DirectStorage did not make a queue";
    auto** const queue_methods = *static_cast<void***>(queue);
    if (!readable_ptr(queue_methods, sizeof(void*) * (kEnqueueSlot + 1), false) ||
        !readable_ptr(queue_methods[kEnqueueSlot], 1, true) || !readable_ptr(factory_methods[kOpenFileSlot], 1, true))
        return "DirectStorage's queue looks different";

    g_enqueue = reinterpret_cast<EnqueueFn>(queue_methods[kEnqueueSlot]);
    g_open_file = reinterpret_cast<OpenFileFn>(factory_methods[kOpenFileSlot]);
    void* old = nullptr;
    if (!patch_slot(&factory_methods[kOpenFileSlot], reinterpret_cast<void*>(&hooked_open_file), &old))
        return "cannot change DirectStorage's file method";
    g_open_file_slot = &factory_methods[kOpenFileSlot];
    if (!patch_slot(&queue_methods[kEnqueueSlot], reinterpret_cast<void*>(&hooked_enqueue), &old)) {
        patch_slot(g_open_file_slot, reinterpret_cast<void*>(g_open_file.load()), &old);
        g_open_file_slot = nullptr;
        return "cannot change DirectStorage's queue method";
    }
    g_enqueue_slot = &queue_methods[kEnqueueSlot];
    return {};
}

void remove_hooks()
{
    void* old = nullptr;
    if (g_enqueue_slot) patch_slot(g_enqueue_slot, reinterpret_cast<void*>(g_enqueue.load()), &old);
    if (g_open_file_slot) patch_slot(g_open_file_slot, reinterpret_cast<void*>(g_open_file.load()), &old);
    g_enqueue_slot = g_open_file_slot = nullptr;
}

void sleep_for(double seconds)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(int(seconds * 1000));
    while (!g_stop.load() && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

std::vector<uint8_t> encode_rgba(const std::vector<uint8_t>& rgba)
{
    std::vector<uint8_t> tiled(kTexBytes);
    int px[16][4];
    for (int by = 0; by < kBlocks; ++by)
        for (int bx = 0; bx < kBlocks; ++bx) {
            for (int i = 0; i < 16; ++i) {
                const uint8_t* s = &rgba[(size_t(by * 4 + i / 4) * kSize + bx * 4 + i % 4) * 4];
                for (int c = 0; c < 4; ++c) px[i][c] = s[c];
            }
            encode_block(px, &tiled[tiled_offset(bx, by)]);
        }
    return tiled;
}

bool writable(void* p, size_t n)
{
    MEMORY_BASIC_INFORMATION mbi{};
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    if (!(mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) return false;
    return static_cast<uint8_t*>(p) + n <= static_cast<uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
}

// EXPERIMENT (cover test): can a logo change while the game runs? Swap the new logo's memory between two pictures
// every 3 s, as long as the memory holds exactly what was last put there (else the game reuses it: stop).
void flip_test()
{
    for (int t = 0; !g_stop.load() && !g_dest.load() && t < 2400; ++t) sleep_for(0.25);   // up to 10 minutes
    void* dest = g_dest.load();
    if (!dest) { g_log("cover-test: the new logo was never read; no test"); return; }
    sleep_for(3.0);
    dest = g_dest.load();
    if (g_picture_b.size() != kTexBytes) { g_log("cover-test: no second picture; no test"); return; }
    MEMORY_BASIC_INFORMATION mbi{};
    VirtualQuery(dest, &mbi, sizeof(mbi));
    g_log("cover-test: the new logo lies at %p (memory state %lX, protection %lX, type %lX)", dest, mbi.State, mbi.Protect, mbi.Type);
    if (!gsame(dest, g_picture.data(), kTexBytes)) {
        g_log("cover-test: that memory does not hold the picture (a copy the game moved elsewhere?); no test");
        return;
    }
    if (!writable(dest, kTexBytes)) { g_log("cover-test: that memory is not writable; no test"); return; }
    g_log("cover-test: the memory holds the picture; swapping it every 3 s (open the radio wheel and watch Custom's logo)");
    const uint8_t* last = g_picture.data();
    int flips = 0;
    for (int t = 0; !g_stop.load() && t < 200; ++t) {   // 10 minutes
        sleep_for(3.0);
        if (g_dest.load() != dest) {
            dest = g_dest.load();
            g_log("cover-test: the game read the logo again, into %p", dest);
            last = g_picture.data();
            sleep_for(1.0);
            if (!gsame(dest, last, kTexBytes) || !writable(dest, kTexBytes)) { g_log("cover-test: the new place is not usable; stopped"); return; }
        }
        if (!gsame(dest, last, kTexBytes)) {
            g_log("cover-test: the memory changed under us (the game reused it); stopped after %d swaps", flips);
            return;
        }
        const uint8_t* next = last == g_picture.data() ? g_picture_b.data() : g_picture.data();
        if (!gwr(dest, next, kTexBytes)) { g_log("cover-test: writing failed; stopped after %d swaps", flips); return; }
        last = next;
        if (++flips <= 4) g_log("cover-test: swap %d: now the %s picture", flips, last == g_picture.data() ? "normal" : "inverted");
    }
    if (last != g_picture.data()) gwr(dest, g_picture.data(), kTexBytes);   // leave the normal picture
    g_log("cover-test: done, %d swaps", flips);
}

void worker(std::wstring path)
{
    std::string error;
    g_picture = custom_logo_encode(path, error);
    if (g_picture.empty()) {
        g_log("logo: %s; Custom shows the Thrillbilly logo instead", error.c_str());
        return;
    }
    // DirectStorage is set up early; give it a minute in case the plugin starts first.
    for (int tries = 0; !g_stop.load(); ++tries) {
        error = install_hooks();
        if (error.empty()) {
            g_log("logo: your picture is ready (%zu bytes); the game will get it when it loads the logo", g_picture.size());
            // EXPERIMENT: once the game's ui pool has the new texture, Custom's wheel record uses it.
            for (int t = 0; !g_stop.load() && t < 1200; ++t) {   // 5 minutes
                if (g_main_ui.load() && g_index_served.load() >= 3 && check_pool()) {
                    g_extra_active = true;
                    wheel_set_custom_logo_code(g_extra_code[0]);
                    // EXPERIMENT (cover test): a colour-inverted copy of the picture to swap in.
                    std::vector<uint8_t> rgba;
                    std::string e2;
                    if (load_rgba(path, rgba, e2)) {
                        for (size_t i = 0; i + 3 < rgba.size(); i += 4)
                            for (int c = 0; c < 3; ++c) rgba[i + c] = uint8_t(255 - rgba[i + c]);
                        g_picture_b = encode_rgba(rgba);
                    }
                    flip_test();
                    return;
                }
                sleep_for(0.25);
            }
            g_log("logo-extra: the new logo never showed up in the game's ui pool (pack %s, index reads answered %d); Custom keeps "
                  "Thrillbilly's slot", g_main_ui.load() ? "extended" : "not extended", g_index_served.load());
            return;
        }
        if (tries >= 60) break;
        sleep_for(1.0);
    }
    if (!g_stop.load()) g_log("logo: %s; Custom shows the Thrillbilly logo instead", error.c_str());
}

} // namespace

std::vector<uint8_t> custom_logo_encode(const std::wstring& image_path, std::string& error)
{
    std::vector<uint8_t> rgba;
    if (!load_rgba(image_path, rgba, error)) return {};
    return encode_rgba(rgba);
}

bool custom_logo_start(LogFn log, const std::wstring& image_path)
{
    if (g_thread.joinable()) return false;
    g_log = log;
    g_stop = false;
    install_pack_hook();   // EXPERIMENT: must be in before the game opens its ui pack (a few seconds after start)
    g_thread = std::thread(worker, image_path);
    return true;
}

void custom_logo_stop()
{
    g_stop = true;
    if (g_thread.joinable()) g_thread.join();
    remove_hooks();
}

} // namespace fm
