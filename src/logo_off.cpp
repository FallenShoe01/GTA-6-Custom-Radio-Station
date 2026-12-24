// logo_off.cpp  --  the off picture as Custom's logo on the wheel (see logo_off.hpp).
#include "logo_off.hpp"

#include "cover_art.hpp"
#include "wheel_inject.hpp"

#include <vise.h>
#include <windows.h>
#include <wincodec.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <iterator>
#include <memory>
#include <vector>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

namespace fm {

namespace {

// The start of VISE's game UI table, vise_gameui_api_v1 (core/include/vise/game_ui.hpp; the same layout in VISE
// 0.4 to 0.7), up to picture_bind. The table only grows at its end. The 33 entries from status to radio_tile_set
// aren't used.
struct GameUi {
    uint32_t size, version, available, reserved;
    void* ctx;
    void* unused[33];
    vise_status_t (VISE_CALL* picture_load)(void* ctx, const char* path, const char* name, uint64_t* out_key);
    vise_status_t (VISE_CALL* picture_release)(void* ctx, uint64_t key);
    vise_status_t (VISE_CALL* picture_bind)(void* ctx, uint64_t asset_key, uint64_t picture_key);
};
static_assert(offsetof(GameUi, picture_load) == 0x18 + 33 * sizeof(void*), "VISE game UI table layout");
using GetGameUi = int (VISE_CALL*)(void* out_api, uint32_t api_size);

LogFn g_log = nullptr;
bool g_started = false;
// The pictures VISE shows on Custom's logo slot (issue #101: no DirectStorage hook where VISE can do this).
struct Picture {
    std::wstring source;     // the user's file; empty: the CUSTOM artwork inside this plugin
    std::wstring file;       // its square copy in VISE's scripts folder
    const char* name = "";
    uint64_t key = 0;        // loaded into VISE (0 = not yet)
    bool failed = false;     // can't be used; not tried again
};
Picture g_on;                // Custom's logo
bool g_custom = false;       // Custom's logo comes from VISE (logo_pictures_start)
// The stations of your own: their pictures (Picture::name points into `name`) and their keys on the wheel.
struct StationPicture {
    Picture p;
    std::string name;
    uint64_t asset = 0;      // the key the station's place on the wheel asks for (its slot, pointed at a picture)
    bool done = false;       // loaded, or its fallback (Custom's logo) bound
    int index = 0;           // the station's number (1 = your first station)
    bool plain = false;      // no logo of its own: Custom's picture, until a song cover takes its place (#145)
};
std::vector<StationPicture> g_stations;
int g_station_failed = 0;
Picture g_off;               // the off logo (optional: no source file)
bool g_has_off = false;
std::wstring g_dir;          // gta6-custom-radio-logo in VISE's scripts folder, with a '\' at the end
// The song's cover on the wheel (#145): [0] Custom, [n] your station n.
struct Cover {
    std::shared_ptr<const CoverImage> want;    // the cover of the song playing on the station (null: none)
    bool have_want = false;                    // a song has played on it
    std::shared_ptr<const CoverImage> shown;   // the cover on the wheel now (null: the station's logo)
    uint64_t key = 0;                          // that cover, loaded into VISE
    std::wstring file;
};
std::vector<std::unique_ptr<Cover>> g_covers;
int g_cover_mode = 0;        // 0 off, 1 stations without a logo of their own, 2 every station
bool g_custom_own = false;   // Custom has a logo of its own (not the CUSTOM artwork)
bool g_covers_off = false;   // VISE has no room for them
uint32_t g_cover_seq = 0;
uint64_t g_cover0 = 0;       // Custom's cover in VISE (show() puts it on Custom's place)
struct Spent { uint64_t key; std::wstring file; };
std::vector<Spent> g_spent;  // covers off the wheel, to give back to VISE
GameUi g_ui{};
bool g_ui_ok = false;
bool g_ui_off = false;       // this VISE has no pictures: the plugin's own logo hook takes over
double g_timer = 0, g_ui_wait = 0;
uint64_t g_bound = 0;        // the picture on Custom's logo now (0 = the game's own)
int g_release_tries = 0;

#define LOG(...) do { if (g_log) g_log(__VA_ARGS__); } while (0)

template <typename T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }

std::string utf8(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring trim(std::wstring s)
{
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t' || s.back() == L'\r' || s.back() == L'"')) s.pop_back();
    size_t a = 0;
    while (a < s.size() && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'"')) ++a;
    return s.substr(a);
}

// VISE's scripts folder: scripts_dir= in vise.ini beside vise_core.dll, "scripts" when it isn't set.
std::wstring scripts_folder(const std::wstring& root)
{
    std::wstring dir = L"scripts";
    if (FILE* f = _wfopen((root + L"\\vise.ini").c_str(), L"rb")) {
        char line[1024];
        while (fgets(line, sizeof line, f)) {
            std::string s(line);
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
            const size_t eq = s.find('=');
            if (eq == std::string::npos) continue;
            std::string k = s.substr(0, eq);
            while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
            while (!k.empty() && (k.front() == ' ' || k.front() == '\t')) k.erase(k.begin());
            if (k != "scripts_dir") continue;
            const std::string v = s.substr(eq + 1);
            std::wstring w(v.size(), L'\0');
            w.resize(MultiByteToWideChar(CP_UTF8, 0, v.data(), (int)v.size(), w.data(), (int)w.size()));
            w = trim(w);
            if (!w.empty()) dir = w;
        }
        fclose(f);
    }
    return dir.size() > 1 && dir[1] == L':' ? dir : root + L"\\" + dir;
}

// `src` (w x h) cut to a square from its middle (one that isn't 1:1 isn't squeezed), at most px wide, as JPEG
// bytes. Empty when it can't be encoded.
std::string encode_square(IWICImagingFactory* f, IWICBitmapSource* src, UINT w, UINT h, int px, float quality)
{
    std::string out;
    if (!f || !src || px <= 0 || !w || !h) return out;
    IWICBitmapClipper* clip = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* conv = nullptr;
    IStream* mem = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* fe = nullptr;
    IPropertyBag2* props = nullptr;
    const UINT side = std::min(w, h);
    const WICRect middle{(INT)((w - side) / 2), (INT)((h - side) / 2), (INT)side, (INT)side};
    const UINT to = std::min<UINT>(side, (UINT)px);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
    if (SUCCEEDED(f->CreateBitmapClipper(&clip)) && SUCCEEDED(clip->Initialize(src, &middle)) &&
        SUCCEEDED(f->CreateBitmapScaler(&scaler)) &&
        SUCCEEDED(scaler->Initialize(clip, to, to, WICBitmapInterpolationModeFant)) &&
        SUCCEEDED(f->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(scaler, GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0,
                                   WICBitmapPaletteTypeCustom)) &&
        SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &mem)) &&
        SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &enc)) &&
        SUCCEEDED(enc->Initialize(mem, WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&fe, &props))) {
        PROPBAG2 opt{};
        opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_R4;
        v.fltVal = quality;
        props->Write(1, &opt, &v);
        HGLOBAL g = nullptr;
        STATSTG st{};
        if (SUCCEEDED(fe->Initialize(props)) && SUCCEEDED(fe->SetSize(to, to)) && SUCCEEDED(fe->SetPixelFormat(&fmt)) &&
            IsEqualGUID(fmt, GUID_WICPixelFormat24bppBGR) && SUCCEEDED(fe->WriteSource(conv, nullptr)) &&
            SUCCEEDED(fe->Commit()) && SUCCEEDED(enc->Commit()) && SUCCEEDED(GetHGlobalFromStream(mem, &g)) &&
            SUCCEEDED(mem->Stat(&st, STATFLAG_NONAME)))
            if (const void* p = GlobalLock(g)) {
                out.assign((const char*)p, (size_t)st.cbSize.QuadPart);
                GlobalUnlock(g);
            }
    }
    release(props); release(fe); release(enc); release(mem); release(conv); release(scaler); release(clip);
    return out;
}

// The picture in `file` as a square JPEG (encode_square). Empty when it can't be read.
std::string square_jpeg(const std::wstring& file, int px, float quality)
{
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::string out;
    IWICImagingFactory* f = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    UINT w = 0, h = 0;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
        SUCCEEDED(f->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)))
        out = encode_square(f, frame, w, h, px, quality);
    release(frame); release(dec); release(f);
    if (SUCCEEDED(init)) CoUninitialize();
    return out;
}

// A decoded picture (straight-alpha RGBA, rows top to bottom) as a square JPEG (encode_square).
std::string square_jpeg_rgba(const CoverImage& img, int px, float quality)
{
    if (img.w <= 0 || img.h <= 0 || img.rgba.size() < size_t(img.w) * img.h * 4) return {};
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::string out;
    IWICImagingFactory* f = nullptr;
    IWICBitmap* bmp = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
        SUCCEEDED(f->CreateBitmapFromMemory((UINT)img.w, (UINT)img.h, GUID_WICPixelFormat32bppRGBA, (UINT)img.w * 4,
                                            (UINT)img.rgba.size(), const_cast<BYTE*>(img.rgba.data()), &bmp)))
        out = encode_square(f, bmp, (UINT)img.w, (UINT)img.h, px, quality);
    release(bmp); release(f);
    if (SUCCEEDED(init)) CoUninitialize();
    return out;
}

bool get_ui()
{
    HMODULE core = GetModuleHandleW(L"vise_core.dll");
    const auto get = core ? reinterpret_cast<GetGameUi>(GetProcAddress(core, "vise_core_get_gameui_api")) : nullptr;
    if (!get) {
        LOG("logo: this VISE has no game UI pictures");
        g_ui_off = true;
        return false;
    }
    GameUi ui{};
    if (!get(&ui, (uint32_t)sizeof ui)) return false;   // not published yet
    if (ui.version != 1 || ui.size < offsetof(GameUi, picture_bind) + sizeof ui.picture_bind || !ui.ctx ||
        !ui.picture_load || !ui.picture_release || !ui.picture_bind) {
        LOG("logo: this VISE can't show pictures on the wheel (VISE 0.4 or later can)");
        g_ui_off = true;
        return false;
    }
    g_ui = ui;
    g_ui_ok = true;
    return true;
}

// The CUSTOM artwork inside this plugin (a PNG resource), written out so it can be cut square like a user's file.
bool write_bundled(const std::wstring& to)
{
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&write_bundled), &self))
        return false;
    const HRSRC info = FindResourceW(self, L"RADIO_DEFAULT_LOGO", MAKEINTRESOURCEW(10));   // RCDATA
    const HGLOBAL data = info ? LoadResource(self, info) : nullptr;
    const void* bytes = data ? LockResource(data) : nullptr;
    const DWORD size = info ? SizeofResource(self, info) : 0;
    if (!bytes || !size) return false;
    FILE* f = _wfopen(to.c_str(), L"wb");
    if (!f) return false;
    bool ok = fwrite(bytes, 1, size, f) == size;
    ok = fclose(f) == 0 && ok;
    return ok;
}

// Loads one picture into VISE (once). True when it is loaded; a lasting failure marks it unusable.
bool load(Picture& p)
{
    if (p.key) return true;
    if (p.failed) return false;
    if (GetFileAttributesW(p.file.c_str()) == INVALID_FILE_ATTRIBUTES) {
        CreateDirectoryW(p.file.substr(0, p.file.find_last_of(L'\\')).c_str(), nullptr);
        std::wstring source = p.source;
        const std::wstring bundled = p.file + L".png";
        if (source.empty()) source = write_bundled(bundled) ? bundled : std::wstring{};
        // Square, cut from the middle: the wheel would squeeze a picture that isn't 1:1.
        const std::string jpeg = source.empty() ? std::string{} : square_jpeg(source, 256, 0.92f);
        if (p.source.empty()) DeleteFileW(bundled.c_str());
        bool written = false;
        if (!jpeg.empty())
            if (FILE* f = _wfopen(p.file.c_str(), L"wb")) {
                written = fwrite(jpeg.data(), 1, jpeg.size(), f) == jpeg.size();
                written = fclose(f) == 0 && written;
            }
        if (!written) {
            DeleteFileW(p.file.c_str());
            LOG(jpeg.empty() ? "logo: couldn't read %s" : "logo: couldn't put %s into VISE's scripts folder", p.name);
            p.failed = true;
            return false;
        }
    }
    const vise_status_t st = g_ui.picture_load(g_ui.ctx, utf8(p.file).c_str(), p.name, &p.key);
    if (st == VISE_OK && p.key) return true;
    p.key = 0;
    if (st != VISE_ERR_UNAVAILABLE) {   // UNAVAILABLE: not this moment, again next time
        LOG("logo: VISE didn't take %s (status %d%s)", p.name, (int)st,
            st == VISE_ERR_OUT_OF_MEMORY ? ": its pictures are all in use" : "");
        p.failed = true;
        DeleteFileW(p.file.c_str());
    }
    return false;
}

// Puts the right picture on Custom's logo: the off logo while Custom isn't playing, else Custom's logo.
void show(bool off)
{
    uint64_t want = 0;
    if (off && g_has_off && load(g_off)) want = g_off.key;
    else if (load(g_on)) want = g_cover0 ? g_cover0 : g_on.key;
    if (g_on.failed) {   // Custom's logo can't come from VISE: the plugin's own hook takes over
        if (g_bound && g_ui.picture_bind(g_ui.ctx, kCustomLogoAsset, 0) == VISE_OK) g_bound = 0;
        g_ui_off = true;
        return;
    }
    if (!want || want == g_bound) return;
    const vise_status_t st = g_ui.picture_bind(g_ui.ctx, kCustomLogoAsset, want);
    if (st == VISE_ERR_UNAVAILABLE) return;
    if (st != VISE_OK) {
        LOG("logo: VISE couldn't put the logo on the wheel (status %d)", (int)st);
        g_on.failed = true;
        g_ui_off = true;
        return;
    }
    if (!g_bound) LOG("logo: Custom's logo comes from VISE's pictures");
    g_bound = want;
}

StationPicture* station_at(int i)
{
    for (StationPicture& s : g_stations)
        if (s.index == i) return &s;
    return nullptr;
}

// Whether station i shows the cover of its song now (wheel_cover).
bool cover_wanted(int i)
{
    if (g_cover_mode <= 0) return false;
    if (g_cover_mode >= 2) return true;
    if (i == 0) return !g_custom_own;
    const StationPicture* s = station_at(i);
    return s && s->plain;
}

// One cover into VISE's scripts folder and VISE. 0 when it isn't there (yet: *retry).
uint64_t load_cover(int i, const CoverImage& img, std::wstring& file, bool& retry)
{
    retry = false;
    const std::string jpeg = square_jpeg_rgba(img, 256, 0.9f);
    if (jpeg.empty() || g_dir.empty()) return 0;
    const uint32_t seq = ++g_cover_seq;
    file = g_dir + L"cover-" + std::to_wstring(i) + L"-" + std::to_wstring(seq) + L".jpg";
    CreateDirectoryW(g_dir.substr(0, g_dir.size() - 1).c_str(), nullptr);
    bool written = false;
    if (FILE* f = _wfopen(file.c_str(), L"wb")) {
        written = fwrite(jpeg.data(), 1, jpeg.size(), f) == jpeg.size();
        written = fclose(f) == 0 && written;
    }
    if (!written) {
        DeleteFileW(file.c_str());
        return 0;
    }
    const std::string name = "gta6cr_cover_" + std::to_string(i) + "_" + std::to_string(seq);
    uint64_t key = 0;
    const vise_status_t st = g_ui.picture_load(g_ui.ctx, utf8(file).c_str(), name.c_str(), &key);
    if (st == VISE_OK && key) return key;
    DeleteFileW(file.c_str());
    if (st == VISE_ERR_UNAVAILABLE) retry = true;
    else if (st == VISE_ERR_OUT_OF_MEMORY) {
        LOG("logo: VISE has no room for song covers on the wheel (its pictures are all in use): logos stay");
        g_covers_off = true;
    } else {
        LOG("logo: VISE didn't take a song cover (status %d)", (int)st);
    }
    return 0;
}

// Puts each station's song cover on its place on the wheel, or its logo back (wheel_cover, #145).
void covers_tick()
{
    for (size_t i = 0; i < g_covers.size(); ++i) {
        Cover& c = *g_covers[i];
        if (!c.have_want) continue;
        const auto target = !g_covers_off && cover_wanted(int(i)) ? c.want : nullptr;
        if (target == c.shown) continue;
        StationPicture* s = i ? station_at(int(i)) : nullptr;
        if (i ? !s || !s->done : !g_custom || !g_on.key) continue;   // its place isn't ready yet
        uint64_t key = 0;
        std::wstring file;
        if (target) {
            bool retry = false;
            key = load_cover(int(i), *target, file, retry);
            if (!key && retry) return;   // VISE not this moment: again next time
            if (!key && !g_covers_off) { c.shown = target; continue; }   // this cover can't be shown: the logo stays
        }
        if (i == 0) {
            g_cover0 = key;   // show() puts it on Custom's place
        } else {
            const uint64_t to = key ? key : !s->plain && s->p.key ? s->p.key : g_on.key;
            const vise_status_t st = g_ui.picture_bind(g_ui.ctx, s->asset, to);
            if (st != VISE_OK) {
                if (key) g_spent.push_back({key, file});
                if (st == VISE_ERR_UNAVAILABLE) return;
                c.shown = target;
                continue;
            }
        }
        if (c.key) g_spent.push_back({c.key, c.file});
        c.key = key;
        c.file = file;
        c.shown = key ? target : nullptr;
    }
}

// Gives VISE back the covers that are off the wheel (after show() has moved Custom's place off them).
void covers_release()
{
    for (size_t i = 0; i < g_spent.size();) {
        if (g_spent[i].key == g_bound) { ++i; continue; }
        if (g_ui.picture_release(g_ui.ctx, g_spent[i].key) == VISE_ERR_UNAVAILABLE) { ++i; continue; }
        DeleteFileW(g_spent[i].file.c_str());
        g_spent.erase(g_spent.begin() + i);
    }
}

} // namespace
std::wstring logo_off_file(const std::wstring& logo)
{
    const size_t dot = logo.find_last_of(L'.'), slash = logo.find_last_of(L"\\/");
    const std::wstring off =
        (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash) ? logo.substr(0, dot) : logo) + L"-off.png";
    return GetFileAttributesW(off.c_str()) != INVALID_FILE_ATTRIBUTES ? off : std::wstring{};
}

std::wstring vise_scripts_folder()
{
    HMODULE core = GetModuleHandleW(L"vise_core.dll");
    wchar_t path[MAX_PATH * 2] = {};
    const DWORD n = core ? GetModuleFileNameW(core, path, (DWORD)std::size(path)) : 0;
    if (!n || n >= std::size(path)) return {};
    const std::wstring file(path);
    return scripts_folder(file.substr(0, file.find_last_of(L"\\/")));
}

bool logo_pictures_start(LogFn log, const std::wstring& logo, const std::wstring& off)
{
    g_log = log;
    HMODULE core = GetModuleHandleW(L"vise_core.dll");
    wchar_t path[MAX_PATH * 2] = {};
    if (!core || !GetProcAddress(core, "vise_core_get_gameui_api") || !GetModuleFileNameW(core, path, (DWORD)std::size(path)))
        return false;
    std::wstring root(path);
    root = root.substr(0, root.find_last_of(L"\\/"));
    const std::wstring dir = scripts_folder(root) + L"\\gta6-custom-radio-logo\\";
    g_dir = dir;
    g_on = {};
    g_on.source = logo;
    g_on.file = dir + L"logo.jpg";
    g_on.name = "gta6cr_logo";
    g_off = {};
    g_off.source = off;
    g_off.file = dir + L"logo-off.jpg";
    g_off.name = "gta6cr_logo_off";
    g_has_off = !off.empty();
    // Made again from the user's pictures, which may have changed.
    DeleteFileW(g_on.file.c_str());
    DeleteFileW(g_off.file.c_str());
    g_ui_ok = g_ui_off = false;
    g_bound = 0;
    g_release_tries = 0;
    g_started = true;
    g_custom = true;
    return true;
}

std::vector<uint64_t> logo_pictures_stations(LogFn log, const std::vector<std::wstring>& logos)
{
    if (log) g_log = log;
    HMODULE core = GetModuleHandleW(L"vise_core.dll");
    wchar_t path[MAX_PATH * 2] = {};
    if (!core || !GetProcAddress(core, "vise_core_get_gameui_api") || !GetModuleFileNameW(core, path, (DWORD)std::size(path)))
        return {};
    std::wstring root(path);
    root = root.substr(0, root.find_last_of(L"\\/"));
    const std::wstring dir = scripts_folder(root) + L"\\gta6-custom-radio-logo\\";
    g_dir = dir;
    std::vector<uint64_t> keys(logos.size(), 0);
    g_stations.clear();
    g_stations.reserve(logos.size());   // Picture::name points into each entry's own string: no moves after this
    for (size_t i = 1; i < logos.size(); ++i) {
        StationPicture& s = g_stations.emplace_back();
        s.index = int(i);
        s.name = "gta6cr_station_" + std::to_string(i);
        // The station's place on the wheel asks for a slot of its own, which VISE points at its logo (or its song's
        // cover). Asking for the logo's own name made VISE always answer with the logo, so a cover never showed.
        s.asset = ui_texture_key("gta6cr_station_slot_" + std::to_string(i));
        // No logo of its own: a place of its own all the same, showing Custom's picture until a song's cover
        // takes it (wheel_cover, #145). Its place asks for it once the picture is bound (logo_off_tick).
        s.plain = logos[i].empty() || GetFileAttributesW(logos[i].c_str()) == INVALID_FILE_ATTRIBUTES;
        if (s.plain) continue;
        s.p.source = logos[i];
        s.p.file = dir + L"station-" + std::to_wstring(i) + L".jpg";
        s.p.name = s.name.c_str();
        DeleteFileW(s.p.file.c_str());      // made again from the station's logo, which may have changed
        keys[i] = s.asset;
    }
    g_station_failed = 0;
    if (!g_stations.empty()) g_started = true;
    return keys;
}

bool logo_pictures_failed() { return g_started && g_ui_off; }

void logo_off_tick(double dt, bool off)
{
    if (!g_started || g_ui_off) return;
    g_timer -= dt;
    if (g_timer > 0) return;
    g_timer = 0.25;
    if (!g_ui_ok) {
        g_ui_wait -= 0.25;
        if (g_ui_wait > 0) return;
        g_ui_wait = 2.0;
        if (!get_ui()) return;
    }
    covers_tick();
    if (g_custom) show(off);
    covers_release();
    // The stations of your own: one picture each (once). One VISE can't take shows Custom's logo instead.
    for (StationPicture& s : g_stations) {
        if (s.done) continue;
        if (s.plain) {   // only with song covers on (wheel_cover): until then its place shows the game's pick as before
            if (g_cover_mode <= 0 || !g_custom || !g_on.key) continue;
            const vise_status_t st = g_ui.picture_bind(g_ui.ctx, s.asset, g_on.key);
            if (st == VISE_ERR_UNAVAILABLE) break;
            s.done = true;
            if (st == VISE_OK) wheel_set_extra_logo(s.index, s.asset);
            continue;
        }
        if (load(s.p)) {
            const vise_status_t st = g_ui.picture_bind(g_ui.ctx, s.asset, s.p.key);
            if (st == VISE_ERR_UNAVAILABLE) break;   // not this moment: again next time
            s.done = true;
            if (st == VISE_OK) LOG("logo: %s's logo comes from VISE's pictures", s.name.c_str());
            else LOG("logo: VISE loaded %s's logo but didn't put it on its place (status %d)", s.name.c_str(), (int)st);
            continue;
        }
        if (!s.p.failed) break;   // not this moment: again next time
        if (!g_custom || !g_on.key) continue;   // Custom's own picture isn't there (yet) for the fallback
        const vise_status_t st = g_ui.picture_bind(g_ui.ctx, s.asset, g_on.key);
        if (st == VISE_ERR_UNAVAILABLE) break;
        s.done = true;
        ++g_station_failed;
        LOG("logo: %s shows Custom's logo (VISE couldn't take its own picture%s)", s.name.c_str(),
            st == VISE_OK ? "" : ", nor Custom's");
    }
}

void logo_cover_mode(int mode, bool custom_has_logo)
{
    g_cover_mode = mode;
    g_custom_own = custom_has_logo;
}

void logo_cover_set(int station, std::shared_ptr<const CoverImage> img)
{
    if (!g_started || g_ui_off || station < 0 || station > 512) return;
    while ((int)g_covers.size() <= station) g_covers.push_back(std::make_unique<Cover>());
    Cover& c = *g_covers[size_t(station)];
    c.want = std::move(img);
    c.have_want = true;
}

void logo_off_stop()
{
    if (!g_started) return;
    g_started = false;
    if (!g_ui_ok) return;
    for (size_t i = 1; i < g_covers.size(); ++i)   // the stations' covers off their places
        if (g_covers[i]->key)
            if (StationPicture* s = station_at(int(i))) g_ui.picture_bind(g_ui.ctx, s->asset, 0);
    for (StationPicture& s : g_stations) {
        if (s.done) g_ui.picture_bind(g_ui.ctx, s.asset, 0);
        if (s.p.key && g_ui.picture_release(g_ui.ctx, s.p.key) == VISE_OK) s.p.key = 0;
        if (!s.p.key) DeleteFileW(s.p.file.c_str());
    }
    g_stations.clear();
    if (g_custom && g_bound && g_ui.picture_bind(g_ui.ctx, kCustomLogoAsset, 0) == VISE_OK) g_bound = 0;
    for (auto& c : g_covers)
        if (c->key) g_spent.push_back({c->key, c->file});
    g_covers.clear();
    g_cover0 = 0;
    for (int tries = 0; !g_spent.empty() && tries < 4; ++tries) {
        covers_release();
        if (!g_spent.empty()) Sleep(50);
    }
    if (!g_custom) return;
    for (Picture* p : {&g_on, &g_off}) {
        g_release_tries = 0;
        while (p->key && !g_bound && g_release_tries++ < 4) {
            if (g_ui.picture_release(g_ui.ctx, p->key) != VISE_ERR_UNAVAILABLE) p->key = 0;
            else Sleep(50);
        }
        if (!p->key) DeleteFileW(p->file.c_str());
    }
}

} // namespace fm
