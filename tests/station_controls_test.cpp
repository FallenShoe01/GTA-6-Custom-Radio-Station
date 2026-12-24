// Plays thousands of made-up sessions through the plugin's station decisions (src/station_controls.hpp): in and out of
// cars, stations switched, skips, sources, speakers and headphones, songs that take a while to come. After every frame
// it checks what you would notice: the buttons act on the station you hear, and the card shows its song.
// It then brings known bugs back on purpose: a check that misses one of those is worth nothing.
// Usage: gta6cr_station_controls [sessions] [seed of one session to replay]
#include "../src/station_controls.hpp"
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
#include <string>

using fm::Ms;
namespace {
enum class Bug { none, foot_is_custom, no_card_for_yours, source_falls_through, silent_car };
constexpr int kOwn = 4, kGame = -2;   // stations: 0..3 yours, -1 Custom, -2 a station of the game

struct Engine {
    int sources = 1, source = 0, song = 0, skips = 0, switches = 0;
    unsigned seq = 0;
    Ms lag = 0, due = 0;
    std::string title;
};

struct Session {
    std::mt19937 rng;
    Bug bug;
    Ms now = 100000;
    Engine e[kOwn + 1];   // [0] = Custom, [i + 1] = yours
    fm::StationControls c;
    fm::NowPlayingCard card;
    int mode = 1;
    float seconds = 5;
    bool in_car = false, on = false, custom_live = false, wheel = false;
    int car = -1, radio = -1, asked_of = -1;
    int near_by = kGame;   // a radio that plays by itself near you
    int last_on = 0;
    Ms asked = 0, heard[kOwn + 1]{};
    Ms settled = 0;        // since when nothing about the station changed
    Ms want_card = 0;      // you switched to one of ours in the car: its card must come
    Ms skipped = 0;
    int skipped_of = -1;
    unsigned seen = 0;     // its song counter at the skip
    std::deque<std::string> events;
    std::string problem;

    Session(unsigned seed, Bug b) : rng(seed), bug(b) {
        const int sources[] = {3, 1, 3, 1, 2};
        for (int i = 0; i <= kOwn; ++i) {
            e[i].sources = sources[i];
            e[i].lag = pick(3) ? pick(3000) : 0;
            if (pick(2)) change(e[i]); else e[i].due = now + 1 + pick(5000);   // (or no song at first)
        }
        mode = pick(8) ? 1 + pick(2) : 0;
    }
    unsigned pick(unsigned n) { return rng() % n; }
    Engine& eng(int s) { return e[s + 1]; }
    static std::string name(int s) { return s == kGame ? "game" : s < 0 ? "Custom" : "own" + std::to_string(s); }
    void change(Engine& x) {
        ++x.song; ++x.seq; x.due = 0;
        x.title = name(int(&x - e) - 1) + " source " + std::to_string(x.source) + " song " + std::to_string(x.song);
    }
    void event(const std::string& s) {
        events.push_back(std::to_string(now) + " " + s);
        if (events.size() > 14) events.pop_front();
    }
    void fail(const std::string& s) { if (problem.empty()) problem = std::to_string(now) + " " + s; }

    void world() {   // what the player and the songs do
        for (int i = 0; i <= kOwn; ++i)
            if ((e[i].due && now >= e[i].due) || !pick(4000)) change(e[i]);
        if (pick(25)) return;
        const int any = int(pick(kOwn + 2)) - 2;
        settled = now;
        switch (pick(9)) {
        case 0: in_car = !in_car; wheel = false; want_card = 0; if (in_car) { car = any; on = pick(4) != 0; }
                event(in_car ? "into a car on " + name(car) + (on ? "" : ", radio off") : "out of the car"); break;
        case 1: case 2: case 3:
            if (in_car && on) {
                if (car != any && any != kGame && mode && card.tuned_to) want_card = now;
                else if (car != any) want_card = 0;
                car = any; event("car tuned to " + name(car));
            } else if (!in_car && wheel) { radio = any; event("speaker tuned to " + name(radio)); }
            break;
        case 4: if (in_car) { on = !on; want_card = 0; event(on ? "car radio on" : "car radio off"); } break;
        case 5: case 6: wheel = !wheel; if (!in_car && wheel) radio = any;
                event((wheel ? "wheel open" : "wheel closed") + (in_car ? std::string() : " at a speaker on " + name(radio))); break;
        case 7: near_by = any; event("a radio nearby plays " + name(near_by)); break;
        case 8: break;
        }
    }

    // The station you hear and mean, from the session itself (not from the code being tested). kGame: none of ours.
    int meant() const {
        if (in_car && on) return car;
        if (in_car) return near_by == -1 ? -1 : kGame;   // radio off: only Custom near you takes the buttons
        return wheel ? radio : kGame;
    }

    void frame() {
        now += 16 + pick(120);
        world();
        if (near_by > kGame) heard[near_by + 1] = now;
        if (!in_car && radio > kGame && wheel) { asked = now; asked_of = radio; heard[radio + 1] = now; }
        if (in_car && on && car > kGame) heard[car + 1] = now;
        Engine was[kOwn + 1];
        for (int i = 0; i <= kOwn; ++i) was[i] = e[i];
        const int target = meant();
        const bool steady = now - settled > 300 && target != kGame;
        const bool skip = steady && !pick(40), key = steady && !skip && !pick(60), button = steady && wheel && !skip && !key && !pick(40);

        // --- the plugin's frame, in its order ---
        const auto act = [&](fm::SourceOf s) {
            if (s == fm::SourceOf::none) return;
            const int of = s == fm::SourceOf::station ? c.cur : -1;
            Engine& x = eng(of);
            x.source = (x.source + 1) % x.sources; ++x.switches; x.due = now + 1 + x.lag;
            if (mode) card.source_switched(of, x.seq, now);
        };
        const auto broken = [&](fm::SourceOf s) {
            return bug == Bug::source_falls_through && s == fm::SourceOf::none && c.here() ? fm::SourceOf::custom : s;
        };
        const bool custom_selected = custom_live || c.here() || (heard[0] && now - heard[0] < 10000);
        if (key) act(broken(fm::key_source(c, eng(c.cur).sources, custom_selected, e[0].sources)));
        if (in_car) {
            if (int(on) != last_on) { card.radio_ms = on && mode && !last_on ? now : 0; last_on = on; }
            if (on) card.tuned(uint32_t(car + 10), mode != 0, now);
            if (card.radio_ms && on && car == kGame) { card.show({"game song", ""}, fm::NowPlayingCard::kGameStation, now); card.radio_ms = 0; }
            c.in_car(car >= 0 ? car : -1, on);
            if (bug == Bug::silent_car && !on && car >= 0) c.cur = car;
        } else {
            c.on_foot(asked_of, asked, now, asked_of >= 0 && now - heard[asked_of + 1] < 10000);
            if (bug == Bug::foot_is_custom) { c.cur = -1; c.foot = false; }
        }
        custom_live = in_car && on && car == -1;
        if (skip) { Engine& x = eng(c.cur); ++x.skips; x.due = now + 1 + x.lag; card.skipped(c.cur, now); }
        if (button) act(broken(fm::wheel_source(c, eng(c.cur).sources, true, false, in_car, !in_car, custom_live, e[0].sources)));
        if (bug == Bug::no_card_for_yours && c.live) card.radio_ms = 0;
        const char* why = card.tick(c, {now, eng(c.cur).seq, custom_live, in_car && car == -1, mode, seconds},
                                    [&] { return fm::CardSong{eng(c.cur).title, {}}; });

        // --- what you would notice ---
        for (int i = 0; i <= kOwn; ++i) {
            const int s = i - 1;
            const bool mine = s == target;
            if ((e[i].skips != was[i].skips) != (skip && mine))
                fail("a skip meant for " + name(target) + (mine ? " never reached it" : " went to " + name(s)));
            const bool pressed = key || button;
            // (On a radio that is off the wheel's button has nothing to switch; the keys reach Custom near you.)
            const bool expect = pressed && mine && e[i].sources > 1 && !(button && in_car && !on);
            if ((e[i].switches != was[i].switches) != expect)
                fail("the source button meant for " + name(target) + (mine ? " did nothing" : " switched " + name(s)));
        }
        if (skip) { event("skip on " + name(target)); skipped = now; skipped_of = target; seen = eng(target).seq; }
        if (key || button) event("source button on " + name(target));
        const bool up = card.card_ms && now - card.card_ms < Ms(seconds * 1000);
        if (why) event(std::string("card: ") + card.title + " (" + why + ")");
        if (up && !mode) fail("a card with the card switched off");
        const int playing = in_car ? (on ? car : kGame) : c.foot ? c.cur : kGame;
        if (up && playing > kGame) {
            const std::string& t = eng(playing).title;
            if (card.card_of != playing) fail("the card shows " + card.title + " on " + name(playing));
            else if (!t.empty() && card.title != t) fail("the card shows " + card.title + ", but " + t + " plays");
        }
        if (want_card && !eng(car).title.empty() && now - want_card < 15000) {
            if (card.card_ms < want_card) fail("no card after switching to " + name(car));
            want_card = 0;
        }
        if (skipped && !skip && mode && skipped_of == playing && e[playing + 1].seq != seen) {
            if (!up) fail("no card for the song after a skip on " + name(playing));
            skipped = 0;
        }
        if (skipped && (skipped_of != playing || now - skipped > 15000)) skipped = 0;
    }
};

// Sessions with a problem; the first one is told when asked.
int run(unsigned sessions, unsigned first, Bug bug, bool tell) {
    int bad = 0;
    for (unsigned s = first; s < first + sessions; ++s) {
        Session x(s, bug);
        for (int i = 0; i < 1500 && x.problem.empty(); ++i) x.frame();
        if (x.problem.empty()) continue;
        if (++bad == 1 && tell) {
            std::printf("session %u: %s\n", s, x.problem.c_str());
            for (const auto& l : x.events) std::printf("    %s\n", l.c_str());
        }
    }
    return bad;
}
}

// Custom at cars and places you drive past: every combination, against the rule in words.
bool passing_ok() {
    for (int m = 0; m < 64; ++m) {
        const auto on = [m](int bit) { return (m >> bit & 1) != 0; };
        const fm::PassingCustom p{on(0), on(1), on(2), on(3), on(4), on(5)};
        bool want = true;
        if (!p.game_sound || !p.heard) want = false;   // nothing in the game plays Custom
        if (!p.in_vehicle) want = false;               // on foot: the rule there decides
        if (p.own_car) want = false;                   // your own radio on Custom runs it already
        if (!p.world_mix) want = false;                // cars and places don't pick Custom
        if (p.streaming_app) want = false;             // an app isn't started for a car that passes
        if (p.plays() != want) { std::printf("FAIL: passing cars, case %d\n", m); return false; }
    }
    return fm::PassingCustom{true, true, false, true, false, true}.plays();
}

// Which of the game's picks world mix may replace: every combination, against the rule in words.
bool world_pick_ok() {
    for (int m = 0; m < 32; ++m) {
        const auto on = [m](int bit) { return (m >> bit & 1) != 0; };
        const fm::WorldPick p{on(0), on(1), on(2), on(3), on(4)};
        bool want = false;
        if (p.script && !p.open_place) want = true;   // what a mission asks for is what plays (a club outside one: yours)
        if (p.car && p.yours) want = true;        // your car's radio is yours
        if (p.car && p.mission) want = true;      // a mission's car keeps its station
        if (p.stays() != want) { std::printf("FAIL: world picks, case %d\n", m); return false; }
    }
    return !fm::WorldPick{false, true, false, false}.stays() && !fm::WorldPick{}.stays();   // traffic, places
}

// Stations that play an app: every combination, against the rule in words.
bool app_station_ok() {
    for (int m = 0; m < 32; ++m) {
        const auto on = [m](int bit) { return (m >> bit & 1) != 0; };
        const fm::AppStation a{on(0), on(1)};
        const bool heard = on(2), in_vehicle = on(3);
        const Ms left = on(4) ? 60000 : 1000;
        bool runs = heard;                                                   // nothing plays it: it stops
        if (a.app && in_vehicle && !a.yours && left == 60000) runs = false;  // a passing car doesn't start the app
        const bool picks = a.app ? a.yours : true;
        if (a.runs(heard, in_vehicle, left) != runs || a.world_picks() != picks) {
            std::printf("FAIL: app stations, case %d\n", m);
            return false;
        }
    }
    return true;
}

// Music for a club or shop you stand in: it must run without a break, and never for your own parked car alone.
bool place_ok() {
    using In = fm::PlaceMusic::In;
    for (int m = 0; m < 32; ++m) {
        const auto on = [m](int bit) { return (m >> bit & 1) != 0; };
        const In in{on(0), on(1), on(2), on(3), on(4)};
        const bool want = in.allowed && in.on_foot && in.heard && (in.indoors || !in.own_car_near);
        fm::PlaceMusic p;
        if (p.update(in, 0.016) != want) { std::printf("FAIL: place music, case %d\n", m); return false; }
    }
    fm::PlaceMusic p;
    const In club{true, true, true, false, true}, gap{true, true, true, false, false};
    // The game ends a voice and starts the next: a gap of 2 s must not stop the music.
    p.update(club, 0.016);
    for (int i = 0; i < 120; ++i) if (!p.update(gap, 1.0 / 60)) { std::puts("FAIL: place music stops in a short gap"); return false; }
    for (int i = 0; i < 120; ++i) p.update(gap, 1.0 / 60);
    if (p.here) { std::puts("FAIL: place music goes on after the place went quiet"); return false; }
    // Into your car, or out to your parked car: the place's rule ends at once.
    p.update(club, 0.016);
    if (p.update({true, false, false, false, true}, 0.016)) { std::puts("FAIL: place music in your car"); return false; }
    p.update(club, 0.016);
    if (p.update({true, true, false, true, true}, 0.016)) { std::puts("FAIL: your parked car taken for a place"); return false; }
    return true;
}

int main(int argc, char** argv) {
    if (!passing_ok() || !world_pick_ok() || !app_station_ok() || !place_ok()) return 1;
    if (argc > 2) return run(1, unsigned(std::atoi(argv[2])), Bug::none, true) != 0;
    const unsigned n = argc > 1 ? unsigned(std::atoi(argv[1])) : 3000;
    if (const int bad = run(n, 1, Bug::none, true)) {
        std::printf("FAIL: %d of %u made-up sessions\n", bad, n);
        return 1;
    }
    const struct { Bug bug; const char* name; } known[] = {
        {Bug::foot_is_custom, "on foot every button went to Custom"},
        {Bug::no_card_for_yours, "no card for your own stations"},
        {Bug::source_falls_through, "one source: the button switched Custom's"},
        {Bug::silent_car, "a car radio that is off took the buttons"}};
    for (const auto& k : known) {
        const int caught = run(300, 1, k.bug, false);
        if (!caught) { std::printf("FAIL: the checks miss a known bug: %s\n", k.name); return 1; }
        std::printf("  brought back \"%s\": caught in %d of 300 sessions\n", k.name, caught);
    }
    std::printf("PASS station controls: %u made-up sessions, %u frames\n", n, n * 1500);
}
