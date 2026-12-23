#include "../src/spotify_dialogue.hpp"
#include <cassert>
#include <cstdio>
#include <limits>
using Duck = fm::SpotifyDialogue;
static bool near(float a, float b) { return std::fabs(a-b)<0.00001f; }
int main() {
    // One call spans radio changes, focus loss and manual pause.
    {
        fm::CallPlayback p;
        bool phone = false;
        int reads = 0;
        auto poll = [&] { ++reads; return phone; };
        p.update(0.0, false, poll);
        assert(reads == 1 && p.running(false,false,true,false));
        phone = true;
        p.update(0.25, false, poll);
        assert(reads == 2 && !p.running(false,false,true,false));
        p.update(0.01, true, poll);
        assert(reads == 3 && p.connected && p.running(false,false,true,false));
        assert(!p.running(true,false,true,false) && !p.running(false,true,true,false));
        assert(!p.running(false,false,false,true) && p.running(false,false,false,false));
        for (int level : {0,15,100}) {
            Duck f;
            float gain = 0;
            for (int i=0; i<40; ++i) {
                p.update(0.01, true, poll);
                gain = f.mix(p.running(false,false,true,false),0.01,[&] {
                    return Duck::choose(p.connected,true,true,level,20,25);
                }, {});
            }
            assert(near(gain, level/100.f));
        }
        p.update(0.001, false, poll);
        assert(!p.running(false,false,true,false));
        phone = false;
        p.update(0.25, false, poll);
        assert(!p.running(true,false,true,false) && !p.running(false,true,true,false));
        assert(p.running(false,false,true,false));
        puts("PASS call in progress across station switches, 0/15/100 levels, manual pause, focus and resume");
    }
    for (int fps : { 15, 24, 30, 60, 120, 240 }) {
        Duck d;
        const double dt = 1.0 / fps;
        int polls = 0;
        bool speech = false;
        const auto step = [&](bool enabled=true) {
            return d.tick(enabled, dt, [&]{ ++polls; return speech; });
        };
        for (int i=0;i<fps;++i) assert(near(step(),1));
        assert(polls > 0 && polls <= 35);
        speech = true;
        float v=1;
        for (int i=0;i<fps;++i) {
            const float next=step(); assert(next<=v && next>=0.25f); v=next;
            if((i+1)*dt >= 0.20) assert(near(v,0.25f));
        }
        speech=false;
        for(int i=0;i<fps/2;++i) assert(near(step(),0.25f));
        speech=true;
        for(int i=0;i<fps;++i) assert(near(step(),0.25f));
        speech=false;
        for(int i=0;i<2*fps;++i) {
            const float next=step(); assert(next>=v && next<=1.0f); v=next;
            if((i+1)*dt <= 0.59) assert(near(v,0.25f));
            if(i+1==fps) assert(v>0.45f && v<0.63f);
            if((i+1)*dt >= 1.56) assert(near(v,1));
        }
        speech=true;
        for(int i=0;i<fps;++i) v=step();
        assert(near(v,0.25f));
        int calls=polls;
        assert(near(step(false),1) && polls==calls);
        speech=false;
        assert(near(step(),1));
        std::printf("%d FPS: attack, hold, second line, release, reset, polling OK\n",fps);
    }
    // Short lines with gaps, as your character talks: one dip, not one for every line. (With 0.6 s: up and down.)
    for (int speech_hold : {0, 3000}) {
        Duck d;
        int dips = 0;
        bool low = false;
        for (int i = 0; i < 60 * 20; ++i) {
            const double t = i / 60.0;
            const bool talks = t < 12.0 && std::fmod(t, 2.5) < 1.0;
            const float v = d.mix(true, 1.0 / 60, [&] { return talks ? 25 : -1; },
                                  {120, fm::hold_after(true, 600, speech_hold), 900, 10000});
            if (v < 0.5f && !low) { low = true; ++dips; }
            if (v > 0.6f) low = false;
        }
        assert(speech_hold ? dips == 1 : dips == 5);
        assert(near(d.mix(true, 0.016, [] { return -1; }, {}), 1));   // and it does come back up
    }
    assert(fm::hold_after(false, 600, 3000) == 600 && fm::hold_after(true, 4000, 3000) == 4000);
    std::puts("one dip for a whole conversation OK");
    assert(near(Duck::direct(1,0.9f,0.25f),0.225f));
    assert(near(Duck::direct(1,0.9f*0.3f,0.25f),0.0675f));
    assert(near(Duck::direct(1,0,0.25f),0));
    for(int m : {0,2,3}) assert(near(Duck::direct(m,0.8f,0.25f),0.8f));
    Duck d;
    for(double t : {-3.0, 0.0, std::numeric_limits<double>::quiet_NaN()})
        assert(near(d.tick(true,t,[]{return true;}),1));
    std::puts("Spotify volume, parked fade, mute, other sources, invalid dt OK");
}
