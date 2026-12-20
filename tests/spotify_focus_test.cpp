#include "../src/spotify_game_signals.hpp"
#include "../src/spotify_dialogue.hpp"
#include "../src/vehicle_music.hpp"
#include <cassert>
#include <cstdio>
using namespace fm;
namespace N = vise::natives;
using P = vise::game::Protagonist;
struct Sim {
    unsigned speaker=0, member=0, recipient=0;
    bool script=false, partner=false, npc=false, story=true, missing=false;
};
static vise_status_t VISE_CALL cap(void*,vise_str_view_t,int32_t* out){*out=1; return VISE_OK;}
static vise_status_t VISE_CALL native(void* ctx,uint64_t hash,vise_native_ctx_v1* c) {
    const auto& s=*static_cast<Sim*>(ctx);
    auto& result=c->returns[0];
    const auto* a=c->args;
    c->return_count=1;
    switch(hash) {
    case N::ENTITY::DOES_ENTITY_EXIST: assert(c->arg_count==2);result=a[0] && a[1]==0x77;break;
    case N::PLAYER::GET_PLAYER_INDEX: result=0;break;
    case N::PLAYER::_GET_PLAYER_CHARACTER_HASH: result=s.story?P::kPersCharJason:123;break;
    case N::PLAYER::_IS_SWITCH_PARTNER_ACTIVE: result=s.partner;break;
    case N::PLAYER::_GET_PARTNER_PLAYER_CHARACTER_HASH: assert(s.partner);result=P::kPersCharLucia;break;
    case N::PLAYER::_GET_PARTNER_PED: assert(s.partner);result=2;c->returns[1]=0x77;c->return_count=2;break;
    case N::AUDIO::_GET_PLAYING_SPEECH_CONTEXT: assert(c->arg_count==2);result=s.speaker==a[0]?0xabcd:0;break;
    case N::PLAYER::GET_PLAYER_INTERACTION_TARGET_ENTITY:
        assert(c->arg_count==4 && a[0]==0 && !a[2] && !a[3]);
        if(s.npc) *reinterpret_cast<vise::NativeHandle*>(a[1])={3,0x77};
        result=s.npc;break;
    case N::ENTITY::IS_ENTITY_A_PED: result=s.npc;break;
    case N::PED::_GET_IS_PED_SAYING_HELLO_TO_PED:
    case N::PED::_GET_IS_PED_INSULTING_PED:
        assert(c->arg_count==4 && a[0]==3 && a[1]==0x77 && a[3]==0x77);
        result=s.recipient==a[2];break;
    case N::AUDIO::_IS_PED_IN_ANY_CONVERSATION:
        assert(c->arg_count==3 && !a[2]);
        if(s.missing) return static_cast<vise_status_t>(1);
        result=s.member==a[0];break;
    case N::AUDIO::_IS_ANY_SCRIPTED_CONVERSATION_PLAYING:
        assert(c->arg_count==1 && !a[0]);result=s.script;break;
    default: assert(false);
    }
    return VISE_OK;
}
static vise_status_t VISE_CALL phone_check(void* p,vise_gameui_phone_call_info_t* info) {
    assert(info->size==sizeof *info);
    const int state=*static_cast<int*>(p);
    info->screen_registered=state&1;
    info->is_on_call=(state>>1)&1;
    return state>=4 ? static_cast<vise_status_t>(1) : VISE_OK;
}
int main(){
    Sim s;
    vise_host_api_v1 host{};
    host.size=sizeof host;host.ctx=&s;host.query_capability=cap;host.invoke_native=native;
    const vise::game::NativeInvoker inv(&host);
    DialogueFilter f;
    uint64_t now=5000;
    auto step=[&](){now+=50;return f.update(now,read_story_voice(inv,{1,0x77},false));};
    s.script=true;
    for(int i=0;i<7200;++i)assert(step()==Voice::none); // 6 min unrelated conversation
    s.speaker=1;assert(step()==Voice::player);
    s.story=false;assert(step()==Voice::none);s.story=true;
    s.speaker=2;assert(step()==Voice::none);
    s.partner=true;assert(step()==Voice::partner);
    s.speaker=3;s.npc=true;assert(step()==Voice::none); // bystander
    s.recipient=1;assert(step()==Voice::interaction);
    s.recipient=2;assert(step()==Voice::interaction);
    s.speaker=0;assert(step()==Voice::none);
    s.member=1;s.script=false;assert(step()==Voice::none);
    s.script=true;s.missing=true;assert(step()==Voice::none);
    s.missing=false;assert(step()==Voice::participant);
    for(int i=0;i<239;++i)assert(step()==Voice::participant);
    for(int i=0;i<400;++i)assert(step()==Voice::none);
    s.member=0;for(int i=0;i<20;++i)assert(step()==Voice::none);
    s.member=2;assert(step()==Voice::participant);
    s.speaker=1;assert(step()==Voice::player);
    assert(!read_story_voice(inv,{},false).player);
    assert(read_story_voice(inv,{},true).call);
    RadioCallReader reader;
    int state=0; reader.ui.ctx=&state;reader.ui.phone_call_state=phone_check;
    for(state=0;state<8;++state)assert(reader.connected(now)==(state==3));
    StoryVoice call{};call.call=true;
    for(int i=0;i<900;++i){now+=50;assert(f.update(now,call)==Voice::call);}
    assert(f.update(now+50,{})==Voice::none);
    puts("PASS: mock VISE player, partner, direct replies, call vs ring, no global trigger, stale listener, missing queries");
    SpotifyDialogue d;
    for(int level : {0,5,25,45,80,100}){
        for(int i=0;i<30;++i)d.tick(true,0.02,[]{return true;},level);
        const float val=d.tick(true,0.02,[]{return true;},level);
        assert(std::fabs(val-0.01f*level)<0.0001f);
        assert(d.tick(false,0.02,[]{return true;},level)==1);
    }
    puts("PASS: dialogue levels 0/5/25/45/80/100 percent");
    using R=RadioPriority;
    constexpr uint32_t custom=0xF60CF1EA;
    VehicleMusic car;
    for(unsigned hash : {0xCBC02B72u,0x89290E4Eu,0xA7E557A1u}){
        car.enter(true);
        int vol=80;
        auto tune=[&](unsigned station,bool power){
            bool chosen=car.follow(station,power)||(power&&station==custom);
            return R::level(R::block_stock(true,true,chosen,true,station,custom),vol);
        };
        assert(tune(0,false)==0);
        for(int i=0;i<180;++i)assert(tune(hash,false)==0);
        assert(R::refresh_mute(true,hash,hash,true,true));
        assert(tune(hash,true)==0);
        vol=65;
        for(int i=0;i<2400;++i)assert(tune(hash,true)==0);
        assert(tune(0xBD3EE99Fu,true)==65);
        assert(!R::allow_speakers(false,true,true,false));
        assert(R::allow_speakers(false,true,false,false));
        assert(R::allow_speakers(true,false,true,true));
        assert(!R::block_stock(true,false,true,true,hash,custom));
        assert(!R::block_stock(true,true,true,false,hash,custom));
        assert(!R::block_stock(false,true,true,true,hash,custom));
        assert(!R::block_stock(true,true,true,true,custom,custom));
        car.enter(true);assert(tune(hash,true)==0);assert(tune(hash,false)==65);
    }
    puts("PASS: three stock stations with delayed startup, new car, restore after OFF / tune, seated speakers");
}
