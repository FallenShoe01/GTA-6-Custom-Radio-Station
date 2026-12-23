#include "../src/menu_settings.hpp"
#include "../src/menu_native.hpp"
#include "../src/wheel_hold.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
using namespace fm::menu;
#define T(x)                                                                                                           \
    if (!(x)) {                                                                                                        \
        std::cerr << "FAIL line " << __LINE__ << ": " << #x << "\n";                                                   \
        return 1;                                                                                                      \
    }
#include "menu_ux_checks.inc"
#include "../src/menu_motion.hpp"
static int exit_confirmation_flow() {
    Menu m;
    int requests=0;
    std::string response="Could not request exit.";
    m.act.load=[](auto &){return true;};
    m.act.request_exit_game=[&]{++requests;return response;}; // No window operations.
    m.open();
    T(open_advanced(m) && focus_row(m,"Exit Game"));
    auto area=row_area(m.view().selected-m.view().first);
    m.click(area.x+.02f,area.y+.02f);
    auto v=m.view();
    T(requests==0 && v.title=="Exit Game?" && v.description=="Unsaved progress may be lost.");
    T(v.selected==0 && v.rows.size()==2 && v.rows[0]=="Cancel" && v.rows[1]=="Exit Game");
    m.choose();
    T(requests==0 && m.view().title=="Advanced settings");
    m.choose();m.move(1);m.back();
    T(requests==0 && m.view().title=="Advanced settings");
    m.choose();m.move(1);m.choose();
    T(requests==1 && m.view().message==response && m.view().title=="Advanced settings");
    m.close();

    NativePane n;
    T(!n.open_exit_confirmation());
    n.open(m.act);
    T(!n.open_exit_confirmation());
    n.tab(6);   // Advanced (after #128's Stations tab)
    const unsigned root=unsigned(n.items().size()-1),cancel=root+1,confirm=root+2;
    auto row=[&](unsigned i){return n.items().at(i);};
    auto select=[&](unsigned i){return n.apply(i,1,row(i).token);};
    T(row(root).id=="game.exit" && row(root).label=="Exit Game" && row(root).tab=="ADVANCED");
    T(row(root).enabled && row(root).kind==NativeRow::action && !(row(root).flags & NativeRow::reset_all));
    auto original=row(root).token;
    T(select(root) && requests==1 && !n.apply(root,1,original));
    T(row(cancel).label=="Cancel" && (row(cancel).flags & NativeRow::focus));
    T(row(confirm).label=="Exit Game" && !(row(confirm).flags & NativeRow::focus));
    T(row(confirm).help=="Unsaved progress may be lost." && row(cancel).help==row(confirm).help);
    const auto stale=row(confirm).token;
    T(n.command(7,confirm,stale) && requests==1 && n.items().size()==root+1);
    T(select(root) && !n.apply(confirm,1,stale) && select(cancel) && requests==1);
    T(select(root) && !n.apply(confirm,0,row(confirm).token) && requests==1);
    n.tab(0);n.tab(6);
    T(n.items().size()==root+1 && requests==1);
    T(select(root) && select(confirm) && requests==2 && row(root).help.starts_with(response));
    response.clear();
    T(select(root));
    const auto approved=row(confirm).token;
    T(select(confirm) && !n.apply(confirm,1,approved) && requests==3 && row(root).help.starts_with("Exit requested."));
    n.close();
    n.open(m.act);n.tab(0);
    T(n.open_exit_confirmation() && !n.open_exit_confirmation() && requests==3);
    T(row(cancel).tab=="PLAYBACK" && row(cancel).label=="Cancel" && (row(cancel).flags & NativeRow::focus));
    T(row(confirm).tab=="PLAYBACK" && row(confirm).help=="Unsaved progress may be lost.");
    const auto sidebar=row(confirm).token;
    T(n.command(7,confirm,sidebar) && (row(0).flags & NativeRow::focus) && requests==3);
    T(n.open_exit_confirmation() && !n.apply(confirm,1,sidebar) && select(cancel) && requests==3);
    response="Could not request exit.";
    T(n.open_exit_confirmation() && select(confirm) && requests==4 && row(0).help.starts_with(response));
    n.close();
    m.act.request_exit_game={};
    n.open(m.act);n.tab(6);
    T(n.items().size()==root && !n.open_exit_confirmation() && requests==4);
    for(const auto& r:n.items())T(r.id!="game.exit" && r.section!="GAME");
    n.close();
    m.open();
    T(open_advanced(m) && !focus_row(m,"Exit Game"));
    m.close();
    std::cout<<"Exit Game: both menus, Cancel default, Back, stale events, tab switch and stub requests passed.\n";
    return 0;
}
static int save_help_flow() {
    Menu m;
    m.act.load=[](auto &){return true;};
    m.open();
    auto help=[&] {
        std::string out;
        paint(m.view(), [](auto...){}, [&](float x,float y,const std::string &s,unsigned){
            if(x==info_x && y>info_heading_y) {if(!out.empty()) out+=" "; out+=s;}
        });
        return out;
    };
    T(focus_row(m,"Shuffle") && help().find("Saves immediately.")!=std::string::npos);
    T(focus_row(m,"Even out song volume") && help().find("next track")!=std::string::npos);
    T(select_category(m,"Wheel & appearance") && focus_row(m,"Station name"));
    m.choose();
    T(help().find("Select Save to keep your edit.")!=std::string::npos);
    T(help().find("Reopen the radio wheel")!=std::string::npos);
    m.back();
    T(select_category(m,"World radios") && focus_row(m,"Genre filter"));
    m.choose();
    T(help().find("Choosing an option saves it.")!=std::string::npos);
    std::cout<<"Save guidance: instant switches, explicit edits, choice commits and restart notices passed.\n";
    return 0;
}
static int audio_range_and_text_edits() {
    Menu m;
    std::map<std::string,std::string> disk{{"music_boost","24"},{"spotify_boost","-29"}};
    int writes=0;
    m.act.load=[&](auto &dst){dst=disk;return true;};
    m.act.save=[&](auto &f,auto &before,auto &after)->std::string{
        ++writes;
        if((disk.count(f.key)?disk[f.key]:f.def)!=before) return "Conflict";
        disk[f.key]=after;return {};
    };
    T(browse_settings(m,"Playback & volume",true));
    T(focus_row(m,field("music_boost")->label));
    auto viewed=[&]{auto v=m.view();return v.values.at(v.selected-v.first);};
    T(viewed()=="18 dB" && m.adjusting_slider());
    m.change(1);m.flush_slider();T(writes==0);
    m.choose();m.choose();T(writes==0 && disk["music_boost"]=="24");
    m.change(-1);m.flush_slider();T(writes==1 && disk["music_boost"]=="17");
    T(browse_settings(m,"Music sources",true));
    T(focus_row(m,field("spotify_boost")->label) && viewed()=="-12 dB");
    m.change(1);m.flush_slider();T(writes==2 && disk["spotify_boost"]=="-11");
    T(browse_settings(m,"Wheel & appearance"));
    T(focus_row(m,"Station name"));m.choose();m.type("   ");m.choose();
    T(m.editing() && m.message=="Enter a station name." && writes==2);
    m.back();m.choose();m.type("  My FM  ");m.choose();
    T(!m.editing() && disk["station_name"]=="My FM" && writes==3);
    T(!valid(*field("station_name"),"   "));
    std::cout<<"Effective boost ranges, legacy INI preservation and text normalization passed.\n";
    return 0;
}
static int audited_layout_flow() {
    Menu m;
    std::map<std::string,std::string> disk;
    m.act.load=[&](auto &dst){dst=disk;return true;};
    m.act.save=[&](auto &f,auto &,auto &after)->std::string{disk[f.key]=after;return {};};
    m.act.xbox_prompts=[] {return true;};
    auto footer=[&](const std::string &token) {
        bool found=false;
        paint(m.view(),[](auto...){},[&](float,float y,const std::string &s,unsigned,Face){
            if(y>=footer_y && s==token) found=true;
        }); return found;
    };
    m.open();
    T(select_category(m,"Music sources") && m.view().services_sections);
    T(m.view().rows.at(0)=="Local Files" && m.view().rows.at(1)=="YouTube Links");
    T(select_category(m,"Wheel & appearance") && focus_row(m,"Now Playing"));
    auto arrow=[&](bool right) {
        const auto v=m.view();
        auto a=choice_arrow(row_area(v.selected-v.first,false,v.first),right);
        m.click(a.x+a.w/2,a.y+a.h/2);
    };
    arrow(true);T(!m.editing() && disk["now_playing"]=="2");
    arrow(false);T(!m.editing() && disk["now_playing"]=="1");
    m.change(-1);T(disk["now_playing"]=="0");
    m.choose();T(m.editing() && m.view().rows.size()==3);m.back();
    T(focus_row(m,"Station name"));m.choose();
    T(m.view().text_entry && footer("Tab") && footer("Move focus") && !footer("WASD"));m.back();
    T(select_category(m,"Controls") && focus_row(m,"Play / pause"));m.choose();
    T(focus_row(m,"Keyboard"));m.choose();
    T(m.view().recording_key && footer("Stop recording") && !footer("WASD"));m.back();m.back();m.back();
    T(select_category(m,"World radios") && focus_row(m,"Genre filter"));
    const auto v=m.view();T(v.widgets.at(v.selected-v.first).choices==0);
    m.change(1);T(!disk.count("world_genre"));
    m.choose();T(m.editing());
    for (const auto [w,h]:{std::pair{3440.f,1440.f},std::pair{1024.f,768.f},std::pair{2560.f,1440.f}}) {
        Shape s=Shape::switch_part;
        const auto a=viewport_shape({.455f,.4f,42.f/3840.f,42.f/2160.f},s,w,h);
        T(s==Shape::capsule && std::abs(a.w*w-a.h*h)<.01f);
    }
    std::cout<<"In-list choice chevrons, hierarchical picker, contextual prompts, source sections and round switches across three aspect ratios passed.\n";
    return 0;
}
static int spotify_dialogue_flow() {
    const auto f=field("spotify_dialogue_volume");
    T(f && f->def=="25" && f->tier==Tier::regular && !f->restart);
    T(valid(*f,"0") && valid(*f,"100") && !valid(*f,"-1") && !valid(*f,"101"));
    Menu m;
    auto audio=AudioPath::compatibility;
    std::string ini="spotify=1\r\ngame_sound=0\r\nvolume=80 ; preserve\r\n";
    const auto original=ini;
    m.act.audio=[&]{return audio;};
    m.act.load=[&](auto &v){v=values(ini);return true;};
    m.act.save=[&](const Field &row,const std::string &before,const std::string &after)->std::string{
        const auto disk=values(ini);
        if (&row!=f || !valid(row,after) || before!=(disk.count(row.key)?disk.at(row.key):row.def))
            return "Invalid setting";
        ini=edited(ini,row.key,after);
        return {};
    };
    auto browse=[&]{return browse_settings(m,"Playback & volume",false) && focus_row(m,f->label);};
    auto value=[&]{const auto v=m.view();return v.values.at(v.selected-v.first);};
    T(browse() && m.adjusting_slider() && value()=="25%");
    m.change(1);m.flush_slider();
    T(ini==original+"spotify_dialogue_volume=26\r\n");
    T(browse() && value()=="26%");
    m.change(100);m.flush_slider();
    T(browse() && value()=="100%");
    m.change(-100);m.flush_slider();
    T(ini==original+"spotify_dialogue_volume=0\r\n");
    audio=AudioPath::game;T(browse() && value()=="0%");
    ini=edited(ini,"spotify_player","browser");T(!browse());
    ini=edited(ini,"spotify_player","app");T(browse());
    audio=AudioPath::fallback;T(browse() && value()=="0%");
    ini=edited(ini,"spotify","0");T(!browse());
    std::cout<<"Spotify dialogue slider, default, save, limits and source visibility passed.\n";
    return 0;
}
static int spotify_preview_flow() {
    struct Option { const char *key; int def, low, high, step; const char *unit,*section; };
    const Option options[] = {
        {"spotify_call_volume",15,0,100,1,"%","SPOTIFY FADES"},
        {"spotify_cutscene_volume",20,0,100,1,"%","SPOTIFY FADES"},
        {"spotify_fade_ms",120,40,500,10," ms","SPOTIFY FADES"},
        {"spotify_hold_ms",600,0,2000,50," ms","SPOTIFY FADES"},
        {"spotify_recovery_ms",900,100,3000,50," ms","SPOTIFY FADES"},
        {"spotify_car_memory",1,0,1,1,"","SPOTIFY IN CARS"},
        {"spotify_follow_game_radio",0,0,1,1,"","SPOTIFY IN CARS"},
        {"spotify_double_tap",1,0,1,1,"","SPOTIFY IN CARS"},
        {"spotify_door_muffle",35,0,80,1,"%","SPOTIFY IN CARS"},
    };
    Menu m;
    auto audio=AudioPath::compatibility;
    std::string ini="spotify=1\r\ngame_sound=0\r\nvolume=80 ; preserve\r\n";
    const auto original=ini;
    m.act.audio=[&]{return audio;};
    m.act.load=[&](auto &v){v=values(ini);return true;};
    m.act.save=[&](const Field &row,const std::string &before,const std::string &after)->std::string{
        const auto disk=values(ini);
        if (!valid(row,after) || before!=(disk.count(row.key)?disk.at(row.key):row.def)) return "Invalid";
        ini=edited(ini,row.key,after);return {};
    };
    auto browse=[&](const Field &f){return browse_settings(m,"Playback & volume",false) && focus_row(m,f.label);};
    auto value=[&]{const auto v=m.view();return v.values.at(v.selected-v.first);};
    for(const auto &opt:options) {
        const auto f=field(opt.key);
        T(f && f->def==std::to_string(opt.def) && !f->restart && f->tier==Tier::regular && browse(*f));
        T(valid(*f,std::to_string(opt.low)) && valid(*f,std::to_string(opt.high)));
        T(!valid(*f,std::to_string(opt.low-1)) && !valid(*f,std::to_string(opt.high+1)));
        if(f->kind=="bool") {
            m.choose();T(values(ini).at(opt.key)==std::to_string(!opt.def));
            T(browse(*f));m.choose();T(values(ini).at(opt.key)==f->def);
        } else {
            T(m.adjusting_slider() && value()==f->def+opt.unit);
            m.change(1);m.flush_slider();
            T(browse(*f) && value()==std::to_string(opt.def+opt.step)+opt.unit);
            m.change(5000);m.flush_slider();
            T(browse(*f) && value()==std::to_string(opt.high)+opt.unit);
            m.change(-5000);m.flush_slider();
            T(browse(*f) && value()==std::to_string(opt.low)+opt.unit);
        }
    }
    T(ini.starts_with(original));
    ini=original;
    NativePane n;
    n.open(m.act);n.tab(0);
    auto index=[&](const std::string &key){
        const auto& rows=n.items();
        return unsigned(std::find_if(rows.begin(),rows.end(),[&](auto& r){return r.id==key;})-rows.begin());
    };
    auto apply=[&](const std::string& key,int val){
        const auto i=index(key);
        return i<n.items().size() && n.apply(i,val,n.items()[i].token);
    };
    for(const auto &opt:options) {
        const auto r=n.items().at(index(opt.key));
        T(r.tab=="PLAYBACK" && r.section==opt.section && r.enabled);
        T(r.minimum==opt.low && r.current+r.minimum==opt.def && r.maximum+r.minimum==opt.high && r.step==opt.step);
        T(!apply(opt.key,-1) && !apply(opt.key,r.maximum+1));
        const int changeTo=opt.def==opt.high ? opt.low : opt.high;
        T(apply(opt.key,changeTo-opt.low));
        if(r.kind==NativeRow::slider)T(n.update(UINT64_MAX));
        T(values(ini).at(opt.key)==std::to_string(changeTo));
    }
    T(apply("spotify_exit_y",0) && !apply("spotify_double_tap",0));
    T(!n.items().at(index("spotify_double_tap")).enabled);
    T(apply("spotify_exit_y",1) && apply("spotify_double_tap",0));
    n.close();
    ini=edited(original,"spotify_exit_y","0");
    T(!browse(*field("spotify_double_tap")) && browse(*field("spotify_door_muffle")));
    ini=edited(original,"play_outside_car","0");
    T(!browse(*field("spotify_door_muffle")));
    ini=original;
    audio=AudioPath::game;
    const auto *route=field("game_sound");
    T(route && route->tier==Tier::regular && route->restart && route->def=="1");
    T(browse(*route) && value()=="Off" && m.view().detail.find("Restart")!=std::string::npos);
    m.choose();
    T(values(ini).at("game_sound")=="1" && m.message.find("restart")!=std::string::npos);
    T(browse(*route) && value()=="On");
    ini=edited(ini,"spotify_player","app");
    for(const auto &opt:options)T(browse(*field(opt.key)));
    n.open(m.act);n.tab(0);
    const auto routeRow=n.items().at(index("game_sound"));
    T(routeRow.label=="Use game audio" && routeRow.tab=="PLAYBACK" && routeRow.kind==NativeRow::toggle);
    T(routeRow.enabled && routeRow.current==1 && routeRow.help.find("Restart the game")!=std::string::npos);
    T(apply("game_sound",0) && values(ini).at("game_sound")=="0");
    T(apply("game_sound",1) && values(ini).at("game_sound")=="1");
    for(const auto &opt:options)T(n.items().at(index(opt.key)).enabled);
    const auto timer=n.items().at(index("spotify_parked_seconds"));
    T(timer.enabled && timer.current==0 && timer.minimum==0 && timer.maximum==3600 && timer.step==60);
    T(apply(timer.id,60) && n.update(UINT64_MAX) && values(ini).at(timer.id)=="60");
    T((timer.flags & NativeRow::exact) && valid(*field(timer.id),"73"));
    T(apply("spotify_exit_y",0) && !n.items().at(index(timer.id)).enabled);
    T(apply("spotify_exit_y",1) && n.items().at(index(timer.id)).enabled);
    const auto power=n.items().at(index("spotify_follow_game_radio"));
    T(power.label=="Follow car radio power" && power.kind==NativeRow::toggle && !power.current);
    T(power.help.find("When on")!=std::string::npos && power.help.find("When off")!=std::string::npos);
    T(power.help.find("game audio")!=std::string::npos && power.help.find("tuned to Custom")!=std::string::npos);
    T(apply(power.id,1) && values(ini).at(power.id)=="1" && values(ini).at("game_sound")=="1");
    n.close();n.open(m.act);n.tab(0);
    T(!n.items().at(index(timer.id)).enabled);
    T(n.items().at(index(power.id)).current==1 && apply(power.id,0) && values(ini).at(power.id)=="0");
    T(n.items().at(index(timer.id)).current==60 && apply(timer.id,0) && n.update(UINT64_MAX));
    n.close();
    ini=edited(ini,"spotify_player","browser");
    for(const auto &opt:options)T(!browse(*field(opt.key)));
    ini=edited(ini,"spotify_player","auto");
    for(const auto &opt:options)T(browse(*field(opt.key)));
    ini=edited(ini,"mode","hotkey");
    T(!browse(*route));
    ini=edited(ini,"mode","wheel");
    audio=AudioPath::fallback;
    for(const auto &opt:options)T(browse(*field(opt.key)));
    ini=edited(ini,"spotify","0");
    for(const auto &opt:options)T(!browse(*field(opt.key)));
    std::cout<<"Spotify preview: nine desktop/native controls, car radio power, percentages, millisecond steps, INI and dependencies passed.\n";
    return 0;
}
static int parking_controls_flow() {
    const auto *range=field("outside_range"), *level=field("outside_volume");
    T(range && level && range->tier==Tier::regular && level->tier==Tier::regular && !range->restart && !level->restart);
    T(range->def=="35" && level->def=="0.7");
    T(valid(*range,"5") && valid(*range,"100") && !valid(*range,"4") && !valid(*range,"101"));
    T(valid(*level,"0") && valid(*level,"1") && !valid(*level,"-0.01") && !valid(*level,"1.01"));
    Menu m;
    auto audio=AudioPath::compatibility;
    std::string ini="game_sound=0\r\nplay_outside_car=1\r\nvolume=76 ; preserve\r\n";
    const auto original=ini;
    m.act.audio=[&]{return audio;};
    m.act.load=[&](auto &v){v=values(ini);return true;};
    m.act.save=[&](const Field &f,const std::string &before,const std::string &after)->std::string {
        const auto disk=values(ini);
        if (!valid(f,after) || before!=(disk.count(f.key)?disk.at(f.key):f.def)) return "Invalid";
        ini=edited(ini,f.key,after);
        return {};
    };
    auto browse=[&](const Field &f){return browse_settings(m,"Playback & volume",false) && focus_row(m,f.label);};
    auto value=[&]{const auto v=m.view();return v.values.at(v.selected-v.first);};
    T(browse(*range) && value()=="35 m" && m.adjusting_slider());
    m.change(1);m.flush_slider();T(value()=="36 m" && values(ini).at("outside_range")=="36");
    T(browse(*level) && value()=="70%" && m.adjusting_slider());
    m.change(1);m.flush_slider();T(value()=="71%" && values(ini).at("outside_volume")=="0.71");
    T(m.reset_selected_slider() && value()=="70%" && values(ini).at("outside_volume")=="0.7");
    ini=edited(ini,"outside_volume","0.42");T(browse(*level) && value()=="42%");
    NativePane n;
    n.open(m.act);n.tab(0);
    auto index=[&](const std::string &key){
        const auto& rows=n.items();
        return unsigned(std::find_if(rows.begin(),rows.end(),[&](auto& r){return r.id==key;})-rows.begin());
    };
    auto apply=[&](const std::string& key,int val){
        const auto i=index(key);
        return i<n.items().size() && n.apply(i,val,n.items()[i].token) && n.update(UINT64_MAX);
    };
    auto r=n.items().at(index(range->key)), v=n.items().at(index(level->key));
    T(r.tab=="PLAYBACK" && r.section=="SPOTIFY IN CARS" && r.current==31 && r.minimum==5 && r.maximum==95 && r.step==1);
    T(v.tab=="PLAYBACK" && v.section==r.section && v.current==42 && v.minimum==0 && v.maximum==100 && v.step==1);
    T(r.label=="Parked car range (m)" && v.label=="Parked car volume (%)");
    T(!apply(range->key,-1) && !apply(range->key,96) && !apply(level->key,101));
    for(int i=0;i<=100;++i) {
        T(apply(level->key,i));
        T(std::abs(std::stod(values(ini).at(level->key))-double(i)/100.0)<0.000001);
        T(n.items().at(index(level->key)).current==i);
    }
    for(int i=0;i<=95;++i) {
        T(apply(range->key,i));
        T(values(ini).at(range->key)==std::to_string(i+5));
    }
    T(ini.starts_with(original));
    n.close();
    ini=edited(original,"play_outside_car","0");T(!browse(*level) && !browse(*range));
    n.open(m.act);n.tab(0);
    T(!n.items().at(index(range->key)).enabled && !n.items().at(index(level->key)).enabled);
    n.close();
    ini=edited(original,"spotify","0");T(browse(*level) && browse(*range));
    audio=AudioPath::game;T(!browse(*level) && !browse(*range));
    ini=edited(ini,"spotify","1");T(browse(*level) && browse(*range));
    ini=edited(ini,"spotify_player","browser");T(!browse(*level) && !browse(*range));
    ini=edited(ini,"spotify_player","app");T(browse(*level) && browse(*range));
    audio=AudioPath::starting;T(!browse(*level) && !browse(*range));
    audio=AudioPath::fallback;T(browse(*level) && browse(*range));
    std::cout<<"Parked car controls: native + desktop, 101 percentages, 96 distances, visibility and persistence passed.\n";
    return 0;
}
int main(int argc, char **argv) {
    T(exit_confirmation_flow()==0);
    T(parking_controls_flow()==0);
    T(spotify_preview_flow()==0);
    T(spotify_dialogue_flow()==0);
    T(audited_layout_flow()==0);
    T(audio_range_and_text_edits()==0);
    {
        fm::surface::Scene scene{};scene.count=2; scene.items[1].x=.25f;
        scene.glides=1;scene.thumb[0]={1,.125f,1000};
        auto first=scene,mid=scene,last=scene;
        T(fm::surface::animate_scene(first,1000)==1150 && first.items[1].x==.25f);
        T(fm::surface::animate_scene(mid,1075)==1150 && mid.items[1].x==.34375f);
        T(fm::surface::animate_scene(last,1200)==1150 && last.items[1].x==.375f);
        std::cout<<"Helper-time thumb interpolation: three visual frames from one model snapshot.\n";
    }
    T(save_help_flow() == 0);
    T(direct_settings_flow() == 0);
    T(inline_slider_flow() == 0);
    {
        fm::surface::Scene s{};s.total=25;s.generation=1;
        fm::surface::ListMotion anim;
        anim.accept(s,1000);
        T(anim.opacity(1000)==0 && anim.opacity(1080)>0 && anim.opacity(1180)==1);
        T(anim.row_age(0,1060)>anim.row_age(4,1060) && !anim.moving(1400));
        s.selected=1;
        anim.accept(s,1500);
        T(anim.focus.value(1540)>row_y && anim.focus.value(1540)<row_y+row_h);
        T(!anim.moving(1600));
        s.selected=8;s.first=1;anim.accept(s,1700);
        const float old=anim.first.value(1740);
        T(old>0 && old<1 && anim.first.value(1756)>old);
        s.first=2;s.selected=9;anim.accept(s,1740);
        T(anim.first.value(1740)==old && anim.first.value(1756)>old);
        const float before=anim.first.value(1810);
        s.first=1;s.selected=8;anim.accept(s,1810);
        T(anim.first.value(1810)==before && anim.first.value(1826)<before);
        T(anim.first.value(2010)==1 && !anim.moving(2010));
        s.generation=2;s.first=s.selected=0;anim.accept(s,2070);
        T(anim.first.value(2070)==0 && anim.row_age(0,2070)==0 && anim.opacity(2070)==1);
        std::cout<<"Helper-clock opening, stagger, highlight, smooth scroll retarget and reversal passed.\n";
    }
    T(wheel_flow()==0);
    T(footer_and_slider_flow() == 0);
    T(settings_flow() == 0);
    T(setting_description_flow() == 0);
    T(stock_settings_layout() == 0);
    T(stock_reference_geometry() == 0);
    T(stock_exit_flow<Menu>() == 0);
    T(organized_settings_flow() == 0);
    T(argc == 2);
    std::string cfg, err;
    T(read_file(std::filesystem::path(argv[1]), cfg));
    std::set<std::string> keys;
    for (auto &f : fields()) {
        T(keys.insert(f.key).second);
        T(valid(f, f.def));
        T(!f.description.empty() && f.description.size() <= 74);
    }
    // Controls, audio route, Soloist startup and Multiple stations are picked at launch.
    for(const auto &f:fields()) if(f.tier!=Tier::ini) { T(!f.restart || f.key == "controls_preset" || f.key == "soloist_prepare_early" || f.key == "game_sound" || f.key == "separate_stations"); }
    T(field("radio_clock")->label=="Radio Clock" && field("radio_clock")->def=="1");
    T(field("pause_when_unfocused")->label=="Pause when unfocused" && field("pause_when_unfocused")->def=="0");
    T(values(cfg).at("radio_clock")=="1" && values(cfg).at("pause_when_unfocused")=="0");
    T(keys.size() == 133 && !keys.count("pad_scrub_hold"));
    T(keys.count("key_add_youtube") == 0 && keys.count("pad_add_youtube") == 0);
    T(field("now_playing") && field("now_playing")->def == "1" && valid(*field("now_playing"), "2"));
    T(field("now_playing_x")->tier == Tier::ini && field("now_playing_y")->tier == Tier::ini);
    for (const char *k : {"mute_game_radio", "play_outside_car",
                          "car_muffle", "play_from_radios", "radio_range", "radio_volume", "spatial_sound", "mode",
                          "media_slider", "station_icon", "youtube_auto_update", "custom_logo"})
        T(field(k) && field(k)->tier == Tier::ini);
    // The controls preset and the held wheel actions live in Settings -> Controls and apply at once.
    for (const char *k : {"controls_preset", "pad_wheel_pause", "pad_wheel_hold_next_source",
                          "pad_wheel_hold_prev_source", "pause_hold_seconds", "repeat_hold_seconds",
                          "source_hold_seconds"})
        T(field(k) && field(k)->tier == Tier::regular && field(k)->group == "Controls" &&
          field(k)->restart == (std::string(k) == "controls_preset"));
    for (const char *k : {"level_mode", "level_target", "music_boost", "spotify_player", "spotify_boost",
                          "apple_music_player", "apple_music_launch", "apple_music_boost", "volume_step",
                          "youtube_cache_mb", "key_toggle"})
        T(field(k) && field(k)->tier == Tier::advanced);
    for (const char *k : {"volume", "shuffle", "world_genre", "world_share", "key_pause", "pad_pause", "wheel_volume", "apple_music"})
        T(field(k) && field(k)->tier == Tier::regular);
    const auto packaged = values(cfg);
    T(packaged.at("spotify_parked_seconds")=="0");
    T(packaged.at("spotify_follow_game_radio")=="0");
    T(packaged.at("outside_range")=="35" && packaged.at("outside_volume")=="0.7");
    for (auto &kv : packaged)
        T(keys.count(kv.first));
    // The remaining catalog keys are unshipped compatibility settings.
    for (const auto &key : keys)
        T(packaged.count(key) || key == "media_slider" || key == "speaker_bar_x" || key == "speaker_bar_y");
    T(!field("key_menu") && !field("pad_menu"));
    {
        // Tap / hold on one wheel button (src/wheel_hold.hpp).
        using G = fm::WheelHold;
        constexpr uint16_t start = 0x0010, rs = 0x0080, rb = 0x0200;
        G s;
        // Tap shorter than the hold time: the song skip fires on release, never the hold.
        T(s.poll(start, true, true, 4000, true, start, 1000) == G::none);
        T(s.poll(start, true, true, 4000, true, start, 4999) == G::none);
        T(s.poll(start, true, true, 4000, true, 0, 5000) == G::tap);
        // Held for the hold time: the hold fires once, and releasing does not also skip.
        s = {};
        T(s.poll(start, true, true, 4000, true, start, 1000) == G::none);
        T(s.poll(start, true, true, 4000, true, start, 5000) == G::hold);
        T(s.poll(start, true, true, 4000, true, start, 9000) == G::none);
        T(s.poll(start, true, true, 4000, true, 0, 9100) == G::none);
        // No hold action on the button: the tap fires on press, as wheel buttons always did.
        s = {};
        T(s.poll(start, true, false, 0, true, start, 1000) == G::tap);
        T(s.poll(start, true, false, 0, true, 0, 1100) == G::none);
        // Hold only (R3 play / pause): nothing on a short press, the hold after two seconds.
        s = {};
        T(s.poll(rs, false, true, 2000, true, rs, 1000) == G::none);
        T(s.poll(rs, false, true, 2000, true, 0, 2500) == G::none);
        T(s.poll(rs, false, true, 2000, true, rs, 3000) == G::none);
        T(s.poll(rs, false, true, 2000, true, rs, 5000) == G::hold);
        // 0 seconds = on press.
        s = {};
        T(s.poll(rs, false, true, 0, true, rs, 1000) == G::hold);
        // Closing the wheel cancels; a press that started with the wheel closed never counts.
        s = {};
        T(s.poll(start, true, true, 4000, true, start, 1000) == G::none);
        T(s.poll(start, true, true, 4000, false, start, 2000) == G::none);
        T(s.poll(start, true, true, 4000, true, start, 6000) == G::none);
        T(s.poll(start, true, true, 4000, true, 0, 6100) == G::none);
        s = {};
        T(s.poll(start, true, true, 4000, false, start, 1000) == G::none);
        T(s.poll(start, true, true, 4000, true, start, 6000) == G::none);
        // An extra bumper makes it a different shortcut; unbound never fires.
        s = {};
        T(s.poll(start, true, false, 0, true, start | rb, 1000) == G::none);
        T(G{}.poll(0, true, true, 0, true, 0xffff, 1000) == G::none);
        // The legend shows the hold time from radio.ini; 0 s acts on press, so no "hold".
        T(fm::hold_label("Next source", 4) == "Next source (hold 4s)");
        T(fm::hold_label("Play / pause", 2) == "Play / pause (hold 2s)");
        T(fm::hold_label("Play / pause", 1.5f) == "Play / pause (hold 1.5s)");
        T(fm::hold_label("Play / pause", 0.25f) == "Play / pause (hold 0.3s)");
        T(fm::hold_label("Next source", 0) == "Next source");
    }
    {
        // Every preset is a complete, valid binding set, built for the hold D-pad Left radio wheel.
        size_t bindings = 0;
        for (auto &f : fields()) bindings += f.kind == "key" || f.kind == "pad";
        T(bindings == 31);
        // Shuffle and Custom on/off stay the user's own under every preset.
        for (const char *kept : {"key_shuffle", "pad_shuffle", "key_toggle", "pad_toggle"})
            T(field(kept) && !preset_binding(kept));
        T(preset_binding("key_pause") && preset_binding("pad_wheel_vol_up"));
        // Repeat belongs to the preset; the anytime controller repeat is only for Custom.
        T(preset_binding("key_repeat") && preset_binding("pad_wheel_hold_repeat") && preset_binding("pad_repeat"));
        bindings = binding_keys().size();
        T(bindings == 27);
        std::string choices = "custom";
        for (auto &p : controls_presets()) {
            choices += "|" + p.name;
            T(p.bindings.size() == bindings);
            for (size_t i = 0; i < bindings; ++i) {
                const auto &[key, value] = p.bindings[i];
                T(key == binding_keys()[i] && valid(*field(key), value));
                const bool pad = field(key)->kind == "pad";
                // A preset only binds its own device: no stray keyboard keys on a controller preset.
                // auto is the one preset with both: the keyboard keys and the controller wheel buttons.
                T(value.empty() || p.name == "auto" || pad == (p.name != "keyboard"));
                if (!pad || value.empty()) continue;
                T(key.starts_with("pad_wheel_"));   // wheel closed = driving: no anytime pad shortcuts
                // D-pad Left is held, the bumpers change stations and A / Cross turns the radio off.
                // R3 is only for the held play / pause, where clicking the right stick is deliberate.
                for (const char *busy : {"LEFT", "RIGHT", "UP", "DOWN", "RB", "LB", "R1", "L1", "LS", "L3", "A", "CROSS",
                                         "RS", "R3"}) {
                    std::string chord = "+" + value + "+";
                    const bool r3 = std::string(busy) == "RS" || std::string(busy) == "R3";
                    if (r3 && key == "pad_wheel_pause") continue;
                    T(chord.find(std::string("+") + busy + "+") == std::string::npos);
                }
            }
        }
        T(field("controls_preset")->choices == choices && field("controls_preset")->def == "custom");
        T(controls_preset(" XBox ") && controls_preset(" XBox ")->name == "xbox");
        T(!controls_preset("custom") && !controls_preset("") && !controls_preset("xbox360"));
        std::map<std::string, std::string> m{{"controls_preset", "dualsense"}, {"pad_wheel_vol_up", "UP"}, {"volume", "5"}};
        apply_controls_preset(m);
        T(m.at("pad_wheel_vol_up") == "TRIANGLE" && m.at("pad_wheel_next_track") == "OPTIONS" && m.at("key_pause").empty() && m.at("volume") == "5");
        // Songs on a tap, sources on a hold of the same button, play / pause on a held R3.
        for (auto &p : controls_presets()) {
            if (p.name == "keyboard") continue;
            std::map<std::string, std::string> b(p.bindings.begin(), p.bindings.end());
            T(b.at("pad_wheel_hold_next_source") == b.at("pad_wheel_next_track"));
            T(b.at("pad_wheel_hold_prev_source") == b.at("pad_wheel_prev_track"));
            T(b.at("pad_wheel_pause") == (p.name == "dualsense" ? "R3" : "RS"));
            T(b.at("pad_wheel_source").empty());   // sources are on the held song buttons
            // Repeat on its own face button, never sharing R3 with play / pause.
            T(b.at("pad_wheel_hold_repeat") == (p.name == "dualsense" ? "SQUARE" : "X"));
        }
        // No two actions of a preset on the same key or button, except a song tap and its source hold.
        for (auto &p : controls_presets()) {
            std::map<std::string, std::string> owner;
            for (auto &[key, value] : p.bindings) {
                if (value.empty()) continue;
                const bool held_source = key.starts_with("pad_wheel_hold_") && key.ends_with("_source");
                if (!held_source) {
                    T(!owner.count(value));
                    owner[value] = key;
                }
            }
        }
        {
            const auto &kb = controls_preset("keyboard")->bindings;
            const std::map<std::string, std::string> keyboard(kb.begin(), kb.end());
            T(keyboard.at("key_repeat") == "[");
        }
        // auto = the keyboard preset's keys plus the Xbox preset's buttons (DualSense: the same buttons).
        for (size_t i = 0; i < bindings; ++i) {
            const auto &a = controls_preset("auto")->bindings[i].second;
            const auto &x = controls_preset("xbox")->bindings[i].second;
            const auto &k = controls_preset("keyboard")->bindings[i].second;
            T((x.empty() || k.empty()) && a == x + k);
        }
        T(field("pause_hold_seconds")->def == "2" && field("source_hold_seconds")->def == "4");
        T(field("repeat_hold_seconds")->def == "2" && valid(*field("repeat_hold_seconds"), "0") &&
          !valid(*field("repeat_hold_seconds"), "11"));
        for (auto &p : controls_presets())
            for (auto &[key, value] : p.bindings)
                if (key == "pad_repeat") T(value.empty());
        T(valid(*field("source_hold_seconds"), "0") && !valid(*field("source_hold_seconds"), "11"));
        m = {{"controls_preset", "custom"}, {"pad_wheel_vol_up", "UP"}};
        apply_controls_preset(m);
        T(m.size() == 2 && m.at("pad_wheel_vol_up") == "UP");
    }
    T(!packaged.count("key_menu") && !packaged.count("pad_menu"));
    T(!valid(*field("volume"), "nan"));
    T(!valid(*field("volume"), "1.5"));
    T(!valid(*field("volume"), "101"));
    T(valid(*field("pad_pause"), "CREATE+R3"));
    T(!valid(*field("pad_pause"), "R3+TYPO"));
    T(valid(*field("station_name"), "abc" /* utf8 tested on disk below */));
    T(!valid(*field("station_name"), "A\nB"));
    T(!valid(*field("key_pause"), "F7junk"));
    std::string a = "\xef\xbb\xbf; header\r\nVolume = 11 ; quiet\r\nunknown=z\r\nvolume=20\r\n";
    auto b = edited(a, "volume", "72");
    T(b == "\xef\xbb\xbf; header\r\nVolume = 72 ; quiet\r\nunknown=z\r\nvolume=72\r\n");
    T(values(b).at("volume") == "72");
    T(edited("test=yes", "key_pause", "F7") == "test=yes\r\nkey_pause=F7\r\n");
    const std::string old_binds = "key_next_source=PGDN\r\nKey_Next = F9 ; keep\r\npad_prev=LEFT\r\nkey_skip=F8\r\n";
    T(values(old_binds).at("key_next_source") == "F9");
    T(values(old_binds).at("pad_prev_source") == "LEFT" && values(old_binds).at("key_next_track") == "F8");
    T(values("key_next=F9\nkey_next_source=F10\n").at("key_next_source") == "F10");
    T(edited(old_binds, "key_next_source", "F10") ==
        "key_next_source=F10\r\nKey_Next = F10 ; keep\r\npad_prev=LEFT\r\nkey_skip=F8\r\n");

    T(link_url("Mix=https://music.youtube.com/watch?v=a") == "https://music.youtube.com/watch?v=a");
    T(stream_url("KISSTORY=https://stream-kiss.hellorayo.co.uk/kisstory.aac?x=1&y=2") ==
      "https://stream-kiss.hellorayo.co.uk/kisstory.aac?x=1&y=2");
    T(stream_url("BBC=https://example.com/live/audio=320000.m3u8") ==
      "https://example.com/live/audio=320000.m3u8");
    T(stream_url("# https://example.com/live").empty());
    T(stream_url("https:///live").empty());
    T(stream_url("https://example.com/live\" -i other").empty());
    T(stream_url("file://local.aac").empty());
    T(link_url("https://example.com/youtube.com/abc").empty());
    T(link_url("https://youtube.com@fake.test/a").empty());
    T(link_url("Sets=https://soundcloud.com/artist/sets/chill") == "https://soundcloud.com/artist/sets/chill");
    T(link_url("https://soundcloud.com.fake.test/artist").empty());
    T(youtube_identity("https://soundcloud.com/Artist/Sets/Chill/?si=x") == "https://soundcloud.com/artist/sets/chill");
    T(youtube_identity("https://m.soundcloud.com/artist/track") == youtube_identity("https://soundcloud.com/artist/track"));
    T(youtube_identity("https://soundcloud.com/").empty());
    T(without_link("# keep\r\nOther=https://youtu.be/other\r\nMine=https://youtu.be/id\r\n", "https://youtu.be/id") ==
      "# keep\r\nOther=https://youtu.be/other\r\n");
    T(without_link("other=unchanged ; comment https://youtu.be/id\r\nMine=https://youtu.be/id\r\n",
                   "https://youtu.be/id") == "other=unchanged ; comment https://youtu.be/id\r\n");
    T(!field("song_lines")->restart && field("play_from_radios")->restart && field("show_song")->restart);
    auto path = std::filesystem::temp_directory_path() /
                std::filesystem::path(L"Radio menu test \u0416 " + std::to_wstring(GetCurrentProcessId()) + L".ini");
    {
        std::ofstream o(path, std::ios::binary);
        o << a;
    }
    T(replace_file(path, a, b, err));
    std::string got;
    T(read_file(path, got) && got == b);
    T(read_file(path.wstring() + L".before-menu", got) && got == a);
    T(!replace_file(path, a, "bad", err));
    T(read_file(path, got) && got == b);
    std::filesystem::remove(path);
    std::filesystem::remove(path.wstring() + L".before-menu");
    std::cout << "Menu file, validation and catalog checks passed (" << keys.size() << " settings).\n";
}
