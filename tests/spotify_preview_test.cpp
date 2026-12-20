#include "../src/spotify_game_signals.hpp"
#include "../src/spotify_dialogue.hpp"
#include "../src/vehicle_music.hpp"
#include <cassert>
#include <cstdio>
#include <limits>
using namespace fm;
namespace N = vise::natives;
bool eq(float x, float y){return std::fabs(x-y)<0.0001f;}
struct Fake { int doors=4, broken=-1; bool scene=false; float ratio=0; bool missing=false; };
static vise_status_t VISE_CALL cap(void*, vise_str_view_t, int32_t* p){*p=1;return VISE_OK;}
static vise_status_t VISE_CALL native(void* ctx, uint64_t hash, vise_native_ctx_v1* c){
    const auto& s=*static_cast<Fake*>(ctx);
    auto& r=c->returns[0]; c->return_count=1;
    if(hash==N::ANIMSCENE::_IS_CUTSCENE_PLAYING){assert(c->arg_count==0);r=s.scene;return VISE_OK;}
    assert(c->arg_count==3 && c->args[0]==42 && c->args[1]==76);
    const int i=int(c->args[2]);assert(i>=0 && i<4);
    if(hash==N::VEHICLE::_DOES_VEHICLE_HAVE_DOOR)r=i<s.doors;
    else if(hash==N::VEHICLE::_IS_VEHICLE_DOOR_BROKEN){assert(i<s.doors);r=i==s.broken;}
    else if(hash==N::VEHICLE::GET_VEHICLE_DOOR_ANGLE_RATIO) {
        if(s.missing)return static_cast<vise_status_t>(1);
        assert(i<s.doors && i!=s.broken);
        float value=i==s.doors-1?s.ratio:0;
        std::memcpy(&r,&value,sizeof value);
    } else assert(false);
    return VISE_OK;
}
int main(){
    using D=SpotifyDialogue;
    Fake s; vise_host_api_v1 host{};
    host.size=sizeof host;host.ctx=&s;host.query_capability=cap;host.invoke_native=native;
    const vise::game::NativeInvoker inv(&host);
    auto pick=[&](bool call,bool dialogue){return D::choose(call,vise::game::AnimScene(inv).is_cutscene_playing(),dialogue,15,20,25);};
    assert(pick(false,false)==-1 && pick(false,true)==25);
    s.scene=true;assert(pick(false,false)==20 && pick(false,true)==20 && pick(true,true)==15);
    assert(D::choose(false,true,true,0,100,25)==100);
    puts("PASS cutscene query, calls > scenes > speech, no compounded attenuation");
    D fade;
    int event=25;
    auto step=[&](FadeTimes times=FadeTimes{}){return fade.mix(true,0.01,[&]{return event;},times);};
    float v=1;
    for(int i=0;i<12;++i){auto n=step();assert(n<v);v=n;}
    assert(eq(v,0.25f));event=15;
    for(int i=0;i<20;++i){auto n=step();assert(n<=v);v=n;}
    assert(eq(v,0.15f));event=20;
    for(int i=0;i<100;++i){auto n=step();assert(n>=v && n<=0.20f);v=n;}
    assert(eq(v,0.20f));event=-1;
    for(int i=0;i<60;++i)assert(eq(step(),0.20f));
    for(int i=0;i<96;++i)v=step();assert(eq(v,1));
    event=0;
    const FadeTimes slower{500,0,100};
    for(int i=0;i<25;++i)v=step(slower);
    assert(v>=0.49f && v<0.60f);
    for(int i=0;i<30;++i)v=step(slower);assert(eq(v,0));
    event=-1;for(int i=0;i<15;++i)v=step(slower);assert(eq(v,1));
    puts("PASS smooth transitions, hold and recovery, custom timing, mute, normal volume");
    CarLevels levels;CarLevels::Key a{42,76},b{42,77};
    assert(levels.offset(a)==0 && levels.offset(a)==0);
    assert(levels.adjust(a,80,-10)==70 && levels.offset(a)==-10 && levels.offset(a)==-10);
    assert(levels.offset(b)==0);
    assert(levels.adjust(b,80,20)==100 && levels.offset(a)==-10);
    assert(CarLevels::effective(70,levels.offset(a))==60);
    assert(CarLevels::effective(0,levels.offset(b))==0);
    assert(levels.adjust(a,80,-90)==0 && levels.offset(a)==-80);
    for(int i=0;i<65;++i)levels.adjust({uint64_t(i+200),123},80,5);
    assert(levels.offset(a)==0);
    puts("PASS individual vehicles, same low ID, relative global volume, mute and bounded memory");
    const auto read=[&] {return widest_cabin_door(inv,{42,76});};
    assert(eq(read(),0));s.ratio=0.8f;assert(eq(read(),0.8f));
    s.broken=0;assert(eq(read(),1));s.broken=-1;s.doors=0;assert(eq(read(),-1));
    s.doors=2;s.missing=true;assert(eq(read(),-1));s.missing=false;
    s.ratio=std::numeric_limits<float>::quiet_NaN();assert(eq(read(),-1));
    assert(eq(CabinDoors::level(-1,35),1));
    assert(eq(CabinDoors::level(0,35),0.65f));
    assert(eq(CabinDoors::level(1,35),1));
    assert(eq(CabinDoors::level(0.5f,35),0.825f));
    CabinDoors doors;s.ratio=0;
    int reads=0;auto fresh=[&]{++reads;return read();};
    for(int i=0;i<100;++i)v=doors.tick(a,i*10,0.01,35,fresh);
    assert(reads==10 && eq(v,0.65f+0.35f*std::pow(0.93f,100.f)));
    s.ratio=1;auto first=doors.tick(a,1000,0.01,35,fresh);assert(first>v && first<1);
    assert(eq(doors.tick({},1010,0.01,35,fresh),1));assert(reads==11);
    assert(eq(doors.tick(a,1020,0.01,0,fresh),1) && reads==11);
    puts("PASS open/closed/broken/no doors, invalid data, 100 ms polling, smoothing, re-entry and disable");
}
