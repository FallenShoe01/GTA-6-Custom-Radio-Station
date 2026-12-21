// radio_engine.hpp  --  GTA6 Custom Radio: audio side (no game code here).
//
// Owns one worker thread that decodes the current station and feeds it to the
// Windows waveOut device. The game thread only sends commands through the
// thread-safe methods below; nothing here touches game memory.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "spatial_dsp.hpp"
#include "youtube.hpp"

namespace fm {

using LogFn = void (*)(const char* fmt, ...);

// The streaming apps (Spotify, Apple Music, TIDAL) and their recording are steered by
// one engine at a time: the one feeding this buffer (0 = Custom's, the default). An engine with an app source takes
// over when it starts playing. -1 = none yet.
void engine_set_media_owner(int feed);
// The station tuned in your car plays an app (its buffer; -1 = none): it keeps the apps while that lasts, even when
// another station's engine starts playing one.
void engine_pin_media_owner(int feed);
// The station tuned in your car (its buffer; -1 = none), for the app recording's watchdog.
void engine_set_tuned_feed(int feed);

struct Station {
    std::wstring name;   // shown in the log
    std::string  url;    // empty = local music station
    bool youtube = false;   // url is a YouTube / YouTube Music link (songs come from set_tracks)
    int  media = 0;         // 1 = Spotify, 2 = Apple Music, 3 = TIDAL: an app / web player steered through Windows' media controls
    bool live_ffmpeg = false; // direct internet radio decoded by ffmpeg
    // A local source with songs of its own (a station folder in a group); null = the
    // engine's local files (start's local_files, set_files).
    std::shared_ptr<const std::vector<std::wstring>> files;
};

struct NowPlaying {
    std::string text;     // "Artist - Title" (or the title / file name / stream title alone)
    std::string title;    // song title alone
    std::string artist;   // empty when the file has no artist tag
    double pos_s = 0, len_s = 0;   // position / length of the current song in seconds (0 = unknown)
    std::wstring file;    // the file the sound comes from (empty for streams and streaming apps)
    std::shared_ptr<const std::vector<uint8_t>> art;   // encoded cover picture from the streaming app, if any
};

class RadioEngine {
public:
    RadioEngine() {
        for (auto& v : src_volume_) v = -1;
        for (auto& v : src_shuffle_) v = -1;
    }
    void start(LogFn log, std::vector<Station> stations, std::vector<std::wstring> local_files,
               bool shuffle, int volume, int start_station);
    void stop();

    // Commands (any thread).
    void set_playing(bool playing);   // false = paused (device paused, stream dropped after a while)
    // Merely loading a saved source or hearing a distant car is not a player request.
    bool request_media() {
        const int i=station_.load();
        if(!is_spotify(i))return false;
        requested_media_=i;
        return true;
    }
    bool media_requested(int index) const { return index>=0 && requested_media_.load()==index; }
    bool select_station(int index); // restore a previously saved, now available source
    void next_station();
    void prev_station();
    void next_track();                // local music: next file; stream: next station
    void prev_track();                // local music: previous file (restart if >3 s in); stream: previous station
    void change_volume(int delta);
    void set_volume(int v);           // of the sources without a volume of their own
    // A group of stations: each source has its own volume and shuffle (-1 = the ones all sources share).
    void set_source_volume(int i, int v);
    void set_source_shuffle(int i, int on);
    void set_gain(float g) { gain_ = g; }
    void set_spotify_dialogue_gain(float g) { spotify_dialogue_gain_ = g; }
    void set_spotify_car_offset(int steps) { spotify_car_offset_ = steps; }
    // The car can be on a stock station, or already powered down. In those cases
    // use the buffered speaker if possible, otherwise play Spotify directly.
    void set_spotify_direct(bool direct) { spotify_direct_ = direct; }
    void set_spotify_follow_power(bool v) { spotify_follow_power_ = v; }
    void set_spotify_speaker(float outside, bool seated, float cabin) {
        spotify_outside_=outside;
        spotify_cabin_=cabin;
        spotify_seated_=seated;
    }
    void set_spotify_native_selected(bool here) { spotify_native_selected_ = here; }
    bool spotify_fallback() const { return spotify_fallback_.load(); }
    // true: the music goes to the game's sound engine (game_audio.cpp) and this engine's own output is silent.
    void set_game_feed(bool on) { game_feed_ = on; }
    // Which native station's buffer this engine feeds (0 = Custom's). Before start.
    void set_feed(int f) { feed_ = f; }   // extra 0..1 factor (e.g. distance to the car), smoothed
    // Where the sound comes from, for playback heard from outside (see spatial_dsp.hpp); smoothed.
    void set_spatial(const SpatialParams& p) { std::lock_guard<std::mutex> lk(spatial_mx_); spatial_ = p; }
    void seek_by(int ms);             // scrub the current song (local files); negative = back
    void set_shuffle(bool on);
    // Repeat (issue #57): the song playing now is marked to play again, repeat_count times (0 = until
    // the mark is taken off). Changing the song or the source takes it off; so does using it up.
    void set_repeat(bool on) { repeat_left_ = repeat_count_.load(); repeat_ = on; }
    void set_repeat_count(int n) { repeat_count_ = n < 0 ? 0 : n; repeat_left_ = repeat_count_.load(); }
    bool repeat() const { return repeat_; }
    // Radio clock: while Custom isn't heard but the game runs on (another station, out of the car,
    // radio off), its music "keeps playing"; coming back skips ahead by that time, across songs.
    void set_radio_clock(bool on) { clock_on_ = on; }
    // false while the time shouldn't count: paused by you, the pause menu, the game in the background.
    void set_clock_running(bool on) { clock_running_ = on; }
    void heartbeat();                 // called every game tick; audio pauses if ticks stop (game paused)
    void set_tracks(int station, std::vector<YtTrack> tracks);   // a YouTube station's songs (any thread)
    int track_list_state(int station); // 0 checking, 1 ready, 2 failed
    // A new list of local music files (any thread): new songs join the play order at random places among
    // the ones not played yet, removed ones drop out, the song playing goes on.
    void set_files(std::vector<std::wstring> files);
    // Remember song position (#94): the song to start a source on, and where in it. Used once, on that source.
    void set_resume(int station, std::wstring song, double pos_s) {
        std::lock_guard<std::mutex> lk(resume_mu_);
        resume_station_ = station; resume_song_ = std::move(song); resume_pos_ = pos_s;
    }
    // The song playing now (its file, or its YouTube / server id) and where in it. False for streams and apps.
    bool now_song(int& station, std::wstring& song, double& pos_s) const {
        std::lock_guard<std::mutex> lk(resume_mu_);
        if (cur_song_.empty() || cur_station_ < 0) return false;
        const unsigned rate = np_rate_.load();
        station = cur_station_; song = cur_song_; pos_s = rate ? (double)np_pos_.load() / rate : 0.0;
        return true;
    }

    int          volume() const { return source_volume(station_.load()); }   // of the source playing
    int          source_volume(int i) const {
        const int own = i >= 0 && i < kMaxStations ? src_volume_[i].load() : -1;
        return own < 0 ? volume_.load() : own;
    }
    bool         source_shuffle(int i) const {
        const int own = i >= 0 && i < kMaxStations ? src_shuffle_[i].load() : -1;
        return own < 0 ? shuffle_.load() : own != 0;
    }
    int          station_index() const { return station_.load(); }
    bool         media_source(int i) const { return is_spotify(i); }   // Spotify, Apple Music or TIDAL
    size_t       station_count() const { return (size_t)count(); }
    // Adds a music source while running (any thread; e.g. a YouTube link added in game). Returns its
    // index, or -1 when the list is full (kMaxStations).
    int          add_station(Station s);
    static constexpr int kMaxLibraryStations=64, kMaxStations=kMaxLibraryStations+4; // Spotify, Apple Music, TIDAL and Media app each have a slot
    std::wstring station_name(int i) const;
    // Takes a source off Custom (or puts it back), e.g. a link removed from youtube.txt while the game
    // runs. Its place stays (indices don't move); switching sources skips it. Taking off the source that
    // plays moves to the next one.
    void         set_station_off(int i, bool off);
    bool         station_off(int i) const { return i >= 0 && i < kMaxStations && off_[i].load(); }
    int          visible_count() const;          // sources on Custom (not taken off)
    int          visible_pos(int i) const;       // its place among them, from 0

    // Now playing, from the file's tags (or the file name / stream title).
    // now_playing_seq() changes every time it changes, so callers can poll cheaply.
    NowPlaying   now_playing() const;
    unsigned     now_playing_seq() const { return title_seq_.load(); }

private:
    void worker();
    void publish_title(const std::string& text, const std::string& song, const std::string& artist,
                       const std::wstring& file = {}, std::shared_ptr<const std::vector<uint8_t>> art = {});

    mutable std::mutex title_mx_;
    NowPlaying np_;
    std::atomic<unsigned> title_seq_{0};

    LogFn log_ = nullptr;
    // Room for kMaxStations is reserved at start, so adding one never moves the others: readers on
    // other threads use count() and the entries below it, which never change once counted.
    std::vector<Station> stations_;
    std::atomic<int> nst_{0};
    std::mutex add_mu_;
    int count() const { return nst_.load(std::memory_order_acquire); }
    std::vector<std::wstring> files_;        // worker thread only (after start)
    std::mutex files_mu_;
    std::vector<std::wstring> new_files_;    // from set_files, picked up by the worker
    std::atomic<bool> files_new_{false};
    std::mutex yt_mu_;
    using Playlist = std::shared_ptr<const std::vector<YtTrack>>;
    std::vector<Playlist> yt_;   // immutable per-station snapshots; null = loading, empty = failed
    std::atomic<bool> shuffle_{true};
    std::atomic<bool> repeat_{false};
    std::atomic<int> repeat_count_{1}, repeat_left_{1};
    std::atomic<bool> clock_on_{false};
    std::atomic<bool> clock_running_{false};
    std::atomic<bool> reshuffle_req_{false};

    std::thread thread_;
    std::atomic<bool> quit_{false};
    std::atomic<int> requested_media_{-1};
    std::atomic<bool> playing_{false};
    std::atomic<int>  volume_{90};
    std::atomic<int>  src_volume_[kMaxStations];    // -1 = the shared one
    std::atomic<int>  src_shuffle_[kMaxStations];
    std::atomic<float> gain_{1.0f};
    std::atomic<float> spotify_dialogue_gain_{1.0f};
    std::atomic<int> spotify_car_offset_{0};
    std::atomic<bool> spotify_direct_{false}, spotify_fallback_{false};
    std::atomic<bool> spotify_native_selected_{false};
    std::atomic<float> spotify_outside_{0.f}, spotify_cabin_{0.f};
    std::atomic<bool> spotify_seated_{false};
    std::atomic<bool> spotify_follow_power_{false};
    std::atomic<bool> game_feed_{false};
    int feed_ = 0;
    mutable std::mutex spatial_mx_;
    SpatialParams spatial_{};
    SpatialParams spatial() const { std::lock_guard<std::mutex> lk(spatial_mx_); return spatial_; }
    std::atomic<int>  station_{0};
    std::array<std::atomic<bool>, kMaxStations> off_{};
    std::atomic<int>  station_gen_{0};   // bumped on station change / skip
    std::atomic<unsigned long long> hb_ms_{0};
    std::atomic<int>  track_cmd_{0};
    std::atomic<int>  seek_ms_{0};     // 0 = next file, 2 = previous file
    std::atomic<unsigned long long> np_pos_{0}, np_len_{0};   // frames
    std::atomic<unsigned> np_rate_{0};
    mutable std::mutex resume_mu_;
    int resume_station_ = -1;
    std::wstring resume_song_;
    double resume_pos_ = 0;
    int cur_station_ = -1;
    std::wstring cur_song_;
    bool is_stream(int i) const { return i >= 0 && i < count() && !stations_[i].url.empty() && !stations_[i].youtube; }
    bool is_spotify(int i) const { return i >= 0 && i < count() && stations_[i].media != 0; }
};

} // namespace fm
