// Which station the radio's buttons control, which one the source button switches, and what the "Now playing" card
// shows. No game, Windows or sound code in here, so tests/station_controls_test.cpp can play thousands of made-up
// sessions through the same decisions the plugin makes.
#pragma once
#include <cstdint>
#include <string>

namespace fm {

using Ms = unsigned long long;

// You drive with the radio off or on another station, and a car or place you pass has Custom on: does Custom's music run
// for it? The game plays it there, at that car; your own car's radio is not touched. (On foot it always did.)
struct PassingCustom {
    bool game_sound = false;      // the music goes through the game, which places it at the other car
    bool in_vehicle = false;
    bool own_car = false;         // your car plays Custom: its music runs anyway
    bool world_mix = false;       // cars and places can pick Custom
    bool streaming_app = false;   // Spotify, Apple Music, TIDAL: not started and paused for every car that passes
    bool heard = false;           // the game is reading Custom's sound now
    bool plays() const { return game_sound && in_vehicle && !own_car && world_mix && !streaming_app && heard; }
};

// The game picks a station for a radio in the world: may the mod give it Custom (or a station of yours) instead? It
// depends on whose radio it is, never on which station it is. Traffic, parked cars, shops, bars and clubs: yes.
struct WorldPick {
    bool script = false;    // a mission script tunes this radio
    bool car = false;       // a vehicle's radio (else a shop's, a bar's, a radio standing somewhere)
    bool yours = false;     // the car you are in, driving or not
    bool mission = false;   // a mission is running, and a script created this car or took it over
    bool open_place = false;   // a club, bar or shop whose music a script or the game's data fixes, with place_music=1
                               // and no mission running: the mod may change that too
    bool stays() const { return (script && !open_place) || (car && (yours || mission)); }
};

// You are on foot and the game plays Custom somewhere: is it a place's own radio (a club, a bar, a shop)? Then the game
// does the distance and the walls, and the music has to run at its full level, whatever the source is. Only your own
// parked car's radio has other rules (its range, its volume by distance), so it must not be taken for a place.
struct PlaceMusic {
    double left = 0.0;    // rides out the moment between two voices of the game
    bool here = false;
    struct In {
        bool allowed = false;     // place_music=1, game sound, wheel mode, places may pick Custom
        bool on_foot = false;
        bool indoors = false;
        bool own_car_near = false;   // your car, left with Custom on, is close enough to hear
        bool heard = false;       // the game is playing Custom's sound now
    };
    bool update(const In& in, double dt)
    {
        if (!in.allowed || !in.on_foot || (in.own_car_near && !in.indoors)) { left = 0.0; return here = false; }
        if (in.heard) left = 3.0;
        else left -= dt > 0.0 ? dt : 0.0;
        return here = left > 0.0;
    }
};

// A station that plays an app (Spotify, Apple Music, TIDAL, the Media app). The app is one player, yours: other radios
// can share what it plays while you listen, but they don't start it. Without you, a car given that station is silent.
struct AppStation {
    static constexpr Ms kVisit = 4000;   // a short visit to another station doesn't pause the app
    bool app = false;                    // it plays an app now (false: files, YouTube, streams)
    bool yours = false;                  // your car's radio is on it, playing
    bool world_picks() const { return !app || yours; }   // may cars and places be given it
    // A station of your own that is heard nearby: does its music run? left = how long ago your car's radio was on it.
    bool runs(bool heard, bool in_vehicle, Ms left) const { return heard && (!app || yours || !in_vehicle || left < kVisit); }
};

// A station is its index among your own stations; -1 is Custom.
struct StationControls {
    int cur = -1;        // the station whose engine the controls, song bar and card follow
    bool live = false;   // in a vehicle, radio on, one of your stations tuned
    bool foot = false;   // on foot, the radio you used last is on one of your stations
    bool here() const { return live || foot; }

    // In a vehicle: tuned = the station of yours it is tuned to (-1 = Custom, a game station, none).
    // True when the controls moved to another station.
    bool in_car(int tuned, bool radio_on)
    {
        // (A radio that is off plays nothing: a button pressed for Custom on a speaker nearby must not reach it.)
        const int next = radio_on ? tuned : -1;
        const bool moved = next != cur;
        cur = next;
        live = cur >= 0;
        foot = false;
        return moved;
    }

    // On foot: the radio whose wheel you used last (station as above), while that was a moment ago or its station can
    // still be heard.
    bool on_foot(int station, Ms asked, Ms now, bool heard)
    {
        const bool recent = asked && now - asked < 10000;
        const int next = station >= 0 && (recent || heard) ? station : -1;
        const bool moved = next != cur;
        cur = next;
        live = false;
        foot = cur >= 0;
        return moved;
    }
};

enum class SourceOf { none, custom, station };

// The source keys: they work with the wheel closed. sources = how many the followed station has.
inline SourceOf key_source(const StationControls& c, int sources, bool custom_selected, int custom_sources)
{
    if (c.here()) return sources > 1 ? SourceOf::station : SourceOf::none;   // (never Custom's, under your station)
    return custom_selected && custom_sources > 1 ? SourceOf::custom : SourceOf::none;
}

// The source button on the open wheel (car_wheel, or a speaker's), and the held buttons, which were checked already.
inline SourceOf wheel_source(const StationControls& c, int sources, bool pressed, bool held, bool car_wheel,
                             bool speaker_wheel, bool custom_live, int custom_sources)
{
    if (c.here()) return sources > 1 && ((pressed && (car_wheel || speaker_wheel)) || held) ? SourceOf::station : SourceOf::none;
    return custom_sources > 1 && ((pressed && ((car_wheel && custom_live) || speaker_wheel)) || held) ? SourceOf::custom
                                                                                                      : SourceOf::none;
}

struct CardSong {
    std::string title, artist;   // title empty: no song (yet)
};

struct NowPlayingCard {
    static constexpr Ms kWait = 20000;         // a skip or a new source: how long its song may take
    static constexpr int kGameStation = -2;

    std::string title, artist;
    Ms card_ms = 0;        // when the card was started (0 = none)
    int card_of = -1;      // whose song it shows
    unsigned card_seq = 0; // that engine's song counter then
    Ms skip_ms = 0;        // when you last skipped (0 = not waiting for the next song)
    Ms radio_ms = 0;       // the radio came on or changed station: waiting for its song
    Ms src_ms = 0;         // a source was switched: waiting for its song
    int skip_of = -1, src_of = -1;
    unsigned src_seq = 0;  // that engine's song counter at the switch
    uint32_t tuned_to = 0; // the station the card last followed (0 = none yet)
    unsigned seq = 0;      // the followed engine's song counter
    int engine = -1;

    void clear() { card_ms = skip_ms = radio_ms = src_ms = 0; }
    void skipped(int of, Ms now) { skip_ms = now; skip_of = of; }
    void source_switched(int of, unsigned now_seq, Ms now) { src_ms = now; src_of = of; src_seq = now_seq; }

    // The car's radio is on, on this station (0 = still starting).
    void tuned(uint32_t station, bool enabled, Ms now)
    {
        if (!station || station == tuned_to) return;
        if (tuned_to && enabled) radio_ms = now;
        tuned_to = station;
        card_ms = skip_ms = src_ms = 0;   // the last station's card (or a wait for one) ends here
    }

    void show(const CardSong& s, int of, Ms now) { title = s.title; artist = s.artist; card_of = of; card_ms = now; }

    struct Tick {
        Ms now;
        unsigned seq;       // the followed engine's song counter
        bool custom_live;   // in a car, radio on, Custom tuned
        bool custom_tuned;  // the car's station is Custom
        int mode;           // now_playing: 0 off, 1 after a skip or a switch, 2 every song
        float seconds;      // how long a card stays
    };
    // Once a frame. song() reads the followed engine's song. Returns why a card was shown, or nullptr.
    template <class F> const char* tick(const StationControls& c, const Tick& t, F&& song)
    {
        const char* why = nullptr;
        const bool our_live = t.custom_live || c.live;
        if (skip_ms && (t.now - skip_ms > kWait || skip_of != c.cur)) skip_ms = 0;   // nothing came, or you moved on
        if (src_ms && src_of != c.cur) src_ms = 0;
        if ((our_live || c.foot) && card_of != c.cur) card_ms = 0;   // another radio's card (a car, a speaker)
        if (engine != c.cur) { engine = c.cur; seq = t.seq; }   // another station: not a new song
        // A song that changes while its card is up updates the card: a streaming app's a moment after you tune in, or
        // one that came while you were out of the car for a second.
        const bool up = (our_live || c.foot) && card_ms && t.now - card_ms < t.seconds * 1000.f;
        if (t.seq != seq || (up && t.seq != card_seq)) {
            seq = t.seq;
            const CardSong s = song();   // read after the counter: at least that new
            const bool skip = skip_ms != 0;
            skip_ms = 0;
            if (((t.mode == 2 && our_live) || (t.mode && (skip || up))) && !s.title.empty()) {
                show(s, c.cur, t.now);
                why = skip ? "skip" : up ? "update" : "new song";
            }
        }
        // The car radio just came on, on Custom or one of your stations, or you switched to it: its song, once it has
        // one (a station of yours with a YouTube link may take a few seconds to start).
        if (radio_ms && (t.custom_tuned || c.live)) {
            const CardSong s = song();
            if (!s.title.empty()) {
                show(s, c.cur, t.now);
                radio_ms = 0;
                why = "station";
            } else if (t.now - radio_ms > (c.live ? kWait : 6000)) {
                radio_ms = 0;
            }
        }
        // A source was just switched: the new source's song, once it has one.
        if (src_ms) {
            const CardSong s = song();
            if (t.seq != src_seq && !s.title.empty()) {
                show(s, c.cur, t.now);
                src_ms = 0;
                why = "source";
            } else if (t.now - src_ms > kWait) {
                src_ms = 0;
            }
        }
        if (why) card_seq = t.seq;
        return why;
    }
};

} // namespace fm
