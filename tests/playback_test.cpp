// Tests the real decoder and worker. Replace the waveOut endpoint (CI need not have speakers)
// and have a server's song cache "download" a local WAV; no external players or downloaders are started.
#include "../src/radio_engine.hpp"
#include "../src/server_music.hpp"
#include <windows.h>
#include <mmsystem.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {
DWORD rate_hz, frame_size;
MMRESULT test_open(HWAVEOUT* dev, UINT, LPCWAVEFORMATEX fmt, DWORD_PTR, DWORD_PTR, DWORD) {
    rate_hz = fmt->nSamplesPerSec;
    frame_size = fmt->nBlockAlign;
    *dev = reinterpret_cast<HWAVEOUT>(1);
    return MMSYSERR_NOERROR;
}
MMRESULT test_device(HWAVEOUT) { return MMSYSERR_NOERROR; }
MMRESULT test_header(HWAVEOUT, WAVEHDR*, UINT) { return MMSYSERR_NOERROR; }
MMRESULT test_write(HWAVEOUT, WAVEHDR* hdr, UINT) {
    Sleep(hdr->dwBufferLength * 1000 / (rate_hz * frame_size));
    hdr->dwFlags |= WHDR_DONE;
    return MMSYSERR_NOERROR;
}
}
namespace fm {
SongCache fixture_plex("plex-"), fixture_subsonic("subsonic-");
SongCache* test_server_songs(const std::string& id) {
    for (SongCache* c : {&fixture_plex, &fixture_subsonic}) if (c->owns(id)) return c;
    return nullptr;
}
}
#define server_songs test_server_songs
#define waveOutOpen test_open
#define waveOutClose test_device
#define waveOutPause test_device
#define waveOutRestart test_device
#define waveOutReset test_device
#define waveOutPrepareHeader test_header
#define waveOutUnprepareHeader test_header
#define waveOutWrite test_write
#include "../src/radio_engine.cpp"

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {
void silent(const char*, ...) {}
void write_silence(const fs::path& path) {
    std::ofstream f(path, std::ios::binary);
    auto u16 = [&](uint16_t n) { f.write(reinterpret_cast<const char*>(&n), 2); };
    auto u32 = [&](uint32_t n) { f.write(reinterpret_cast<const char*>(&n), 4); };
    constexpr uint32_t rate = 22050, bytes = rate * 2 * 12;
    f.write("RIFF", 4); u32(36 + bytes); f.write("WAVEfmt ", 8); u32(16);
    u16(1); u16(1); u32(rate); u32(rate * 2); u16(2); u16(16);
    f.write("data", 4); u32(bytes); f << std::string(bytes, '\0');
}
struct Fixture {
    fm::RadioEngine engine;
    explicit Fixture(const std::vector<std::wstring>& files, const std::wstring& resume = {}) {
        if (!resume.empty()) engine.set_resume(0, resume, 4.0);
        engine.start(silent, {{L"Local",""}, {L"Offline Spotify","",false,1},
                              {L"Offline playlist","fixture",true}}, files, false, 0, 0);
        engine.set_radio_clock(true);
        engine.set_clock_running(true);
        engine.heartbeat();
        engine.set_playing(true);
    }
    ~Fixture() { engine.stop(); }
    void pump(std::chrono::milliseconds ms) {
        auto until = std::chrono::steady_clock::now() + ms;
        do { engine.heartbeat(); Sleep(10); } while (std::chrono::steady_clock::now() < until);
    }
    template<class P> bool until(P accepts) {
        auto deadline = std::chrono::steady_clock::now() + 2500ms;
        do {
            if (accepts(engine.now_playing())) return true;
            pump(10ms);
        } while (std::chrono::steady_clock::now() < deadline);
        auto n = engine.now_playing();
        std::cerr << " (observed " << n.title << " at " << n.pos_s << " s)";
        return false;
    }
    bool hear(const char* title, double after = 0) {
        return until([&](const fm::NowPlaying& n) { return n.title == title && n.pos_s >= after && n.len_s > 0; });
    }
};
#define CHECK(expr) do { if (!(expr)) { std::cerr << " FAIL line " << __LINE__ << ": " #expr << '\n'; return false; } } while (0)
bool resume_in_order(const std::vector<std::wstring>& files, bool remote) {
    Fixture f(files, remote ? L"" : files[1]);
    if (remote) {
        f.engine.set_resume(2, L"plex-b", 4.0);
        f.engine.set_tracks(2, {{"plex-a","A","",12}, {"plex-b","B","",12}, {"plex-c","C","",12}});
        f.engine.prev_station();
    }
    CHECK(f.hear("B", 3.9));
    f.engine.next_track(); CHECK(f.hear("C"));
    f.engine.next_track(); CHECK(f.hear("A"));
    f.engine.next_track(); CHECK(f.hear("B"));
    return true;
}
bool unreadable_resume(std::vector<std::wstring> files) {
    files.back() += L".missing";
    Fixture f(files, files.back());
    CHECK(f.hear("A"));
    CHECK(f.engine.now_playing().pos_s < 3.0);
    return true;
}
bool refresh(const std::vector<std::wstring>& files, bool ready) {
    Fixture f(files);
    CHECK(f.hear("A", 0.1));
    f.engine.next_track(); CHECK(f.hear("B"));
    f.engine.set_tracks(2, ready ? std::vector<fm::YtTrack>{{"fixture","Fixture","",12}}
                                : std::vector<fm::YtTrack>{});
    CHECK(f.engine.track_list_state(2) == (ready ? 1 : 2));
    f.pump(150ms); f.engine.next_track();
    CHECK(f.hear("C"));
    return true;
}
bool remove_current(const std::vector<std::wstring>& files, const std::wstring& added, int scenario) {
    Fixture f(files);
    CHECK(f.hear("A", 0.1));
    if (scenario == 1) {
        f.engine.next_track(); CHECK(f.hear("B"));
        // Later old entries vanished too: prefer the old round's wrapped A to the new 0.
        f.engine.set_files({added, files[0]});
    } else {
        f.engine.set_files({files[1], files[2]});
        if (scenario == 2) {
            // A is still playing but no longer in the list. Inserting a file must not skip B.
            f.pump(160ms); f.engine.set_files({added, files[1], files[2]});
        }
    }
    f.pump(160ms); f.engine.next_track();
    CHECK(f.hear(scenario == 1 ? "A" : "B"));
    return true;
}
bool remote_refresh(const std::vector<std::wstring>& files, const std::string& server) {
    Fixture f(files);
    CHECK(f.hear("A", 0.1));
    std::vector<fm::YtTrack> list = {{server + "a","Remote A","",12}, {server + "b","Remote B","",12}};
    f.engine.set_tracks(2, list);
    f.engine.prev_station();
    CHECK(f.hear("Remote A"));
    int other = f.engine.add_station({L"Other playlist","fixture2",true});
    CHECK(other == 3);
    f.engine.set_tracks(other, {});
    f.engine.next_track(); CHECK(f.hear("Remote B"));
    f.engine.set_tracks(2, {{server + "c","Remote C","",12}});
    f.engine.next_track(); CHECK(f.hear("Remote C"));
    return true;
}
// Songs the server can't give are passed over, and seeking works in the ones it can.
bool server_trouble(const std::vector<std::wstring>& files) {
    Fixture f(files);
    f.engine.set_tracks(2, {{"subsonic-a","Remote A","Band",12}, {"subsonic-broken","Broken","",12}, {"subsonic-b","Remote B","",12}});
    f.engine.prev_station();
    CHECK(f.hear("Remote A", 0.1));
    CHECK(f.engine.now_playing().artist == "Band" && f.engine.now_playing().len_s == 12);
    f.engine.seek_by(5000); CHECK(f.hear("Remote A", 4.5));
    f.engine.next_track(); CHECK(f.hear("Remote B"));
    f.engine.set_tracks(2, {{"subsonic-broken","Broken","",12}});
    f.engine.next_track(); f.pump(300ms);
    f.engine.next_station(); CHECK(f.hear("A"));   // nothing playable there: other sources still work
    return true;
}
bool clock_off(const std::vector<std::wstring>& files, bool spotify) {
    Fixture f(files);
    f.engine.set_radio_clock(false);
    CHECK(f.hear("A", 0.1));
    f.engine.next_track(); CHECK(f.hear("B"));
    f.engine.seek_by(3200); CHECK(f.hear("B", 3.0));
    const double before = f.engine.now_playing().pos_s;
    if (spotify) {
        f.engine.next_station();
        CHECK(f.until([](const fm::NowPlaying& n) { return n.len_s == 0; }));
    } else {
        f.engine.set_tracks(2, {{"plex-x","Remote X","",12}});
        f.engine.prev_station(); CHECK(f.hear("Remote X"));
    }
    f.pump(950ms);
    if (spotify) f.engine.prev_station(); else f.engine.next_station();
    CHECK(f.hear("B"));
    double moved = f.engine.now_playing().pos_s - before;
    CHECK(moved >= -0.10 && moved < 0.50);
    f.engine.next_track(); CHECK(f.hear("C"));
    return true;
}
bool detour(const std::vector<std::wstring>& files, bool pause, bool cross_end) {
    Fixture f(files);
    CHECK(f.hear("A", 0.15));
    if (cross_end) { f.engine.seek_by(10700); CHECK(f.hear("A", 10.7)); }
    const auto before = f.engine.now_playing().pos_s;
    f.engine.next_station();
    CHECK(f.until([](const fm::NowPlaying& n) { return n.len_s == 0; }));
    if (pause) f.engine.set_clock_running(false);
    f.pump(cross_end ? 1900ms : 1300ms);
    f.engine.set_clock_running(true);
    f.engine.prev_station();
    if (cross_end) { CHECK(f.hear("B")); CHECK(f.engine.now_playing().pos_s > 0.25); }
    else {
        // Check the first restored position, not where the song eventually gets to.
        CHECK(f.hear("A"));
        double moved = f.engine.now_playing().pos_s - before;
        std::cout << " detour progress=" << moved << " s";
        CHECK(pause ? moved < 0.50 : moved >= 1.0 && moved < 2.0);
    }
    return true;
}
}
// A group: each source has its own volume, or the one all share.
static bool check_source_settings() {
    fm::RadioEngine e;
    e.start(silent, {{L"One", ""}, {L"Two", ""}, {L"Three", ""}}, {}, true, 60, 0);
    e.set_source_volume(0, 80);
    e.set_source_volume(1, 20);
    e.set_source_shuffle(1, 0);
    bool ok = e.volume() == 80 && e.source_shuffle(0) && !e.source_shuffle(1);
    e.next_station();
    ok = ok && e.volume() == 20;
    e.set_source_volume(1, 25);
    e.set_volume(50);
    ok = ok && e.volume() == 25 && e.source_volume(0) == 80;
    e.next_station();
    ok = ok && e.volume() == 50;
    e.set_shuffle(false);
    ok = ok && !e.source_shuffle(0) && !e.source_shuffle(2);
    e.stop();
    return ok;
}
int wmain(int argc, wchar_t** argv) {
    if (argc == 5 && std::wstring(argv[1]) == L"--live") {
        fm::YtConfig cfg;
        cfg.dir = argv[2];
        cfg.auto_download = false;
        cfg.auto_update = false;
        fm::yt_start(silent, cfg, {}, [](int, std::vector<fm::YtTrack>) {});
        const auto tools_deadline = std::chrono::steady_clock::now() + 10s;
        while (!fm::yt_tools_ready() && std::chrono::steady_clock::now() < tools_deadline) Sleep(20);
        if (!fm::yt_tools_ready()) {
            std::cerr << "Live test tools are unavailable.\n";
            fm::yt_stop();
            return 1;
        }
        fm::Station a{L"AAC", fm::narrow(argv[3])};
        fm::Station b{L"HLS", fm::narrow(argv[4])};
        a.live_ffmpeg = b.live_ffmpeg = true;
        fm::RadioEngine engine;
        engine.start(silent, {a, b}, {}, false, 0, 0);
        engine.set_playing(true);
        auto hear_live = [&](const char* title) {
            const auto deadline = std::chrono::steady_clock::now() + 45s;
            while (std::chrono::steady_clock::now() < deadline) {
                engine.heartbeat();
                auto np = engine.now_playing();
                if (np.title == title && np.pos_s > 0.3 && np.len_s == 0) return true;
                Sleep(20);
            }
            return false;
        };
        const bool aac = hear_live("AAC");
        engine.next_station();
        const bool hls = hear_live("HLS");
        engine.stop();
        fm::yt_stop();
        std::cout << "AAC: " << (aac ? "PASS" : "FAIL") << "\nHLS: " << (hls ? "PASS" : "FAIL") << '\n';
        return aac && hls ? 0 : 1;
    }
    if (argc != 2 || !fs::create_directories(argv[1])) {
        std::cerr << "Supply a fresh fixture directory.\n"; return 2;
    }
    fs::path root = argv[1];
    std::vector<std::wstring> files;
    for (auto name : {L"A.wav", L"B.wav", L"C.wav"}) {
        write_silence(root / name); files.push_back((root / name).wstring());
    }
    auto added = (root / L"0.wav").wstring(); write_silence(added);
    const auto download = [&](const std::string& id, const std::wstring& to) -> std::string {
        std::error_code ec;
        return id.ends_with("broken") || !fs::copy_file(files[0], to, ec) ? "" : ".wav";
    };
    fm::fixture_plex.start(silent, (root / L"plex").wstring(), 256, download);
    fm::fixture_subsonic.start(silent, (root / L"subsonic").wstring(), 256, download);
    int failures = 0;
    auto run = [&](const char* name, bool pass) {
        std::cout << ' ' << name << (pass ? ": PASS\n" : ": FAIL\n"); failures += !pass;
    };
    run("resume in order, local", resume_in_order(files, false));
    run("resume in order, server", resume_in_order(files, true));
    run("unreadable last song on resume wraps to first", unreadable_resume(files));
    run("unrelated playlist ready", refresh(files, true));
    run("unrelated playlist empty", refresh(files, false));
    run("removed current", remove_current(files, added, 0));
    run("removed current and successors, wrap old order", remove_current(files, added, 1));
    run("two updates while removed track still plays", remove_current(files, added, 2));
    run("Spotify detour", detour(files, false, false));
    run("paused Spotify detour", detour(files, true, false));
    run("Spotify detour across track end", detour(files, false, true));
    run("current versus unrelated remote playlist refresh", remote_refresh(files, "plex-"));
    run("the same with Subsonic", remote_refresh(files, "subsonic-"));
    run("Subsonic songs that can't be had", server_trouble(files));
    run("clock Off, Spotify detour holds position and order", clock_off(files, true));
    run("clock Off, library detour holds position and order", clock_off(files, false));
    run("a group: volume and shuffle for each source", check_source_settings());
    fm::fixture_plex.stop();
    fm::fixture_subsonic.stop();
    return failures ? 1 : 0;
}
