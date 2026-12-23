#include "../src/radio_hud.hpp"
#include "../src/menu_shared_pause.hpp"
// The Stations page: the list with group headings, the restart line, a station's page, the world page and Advanced's Groups.
static int check_stations_page(fm::menu::Actions a,std::map<std::string,std::string>& data){
    using namespace fm::menu;
    const auto kept=data;
    data["mode"]="wheel";data["game_sound"]="1";data["separate_stations"]="1";
    std::vector<StationRow> list{{"Folder","Rock",1},{"Group","Retro",1},
        {"In it","1991",4},{"In it","1993",4,40},{"Link","Mr Robot (YouTube)",1},{"Hidden","Jazz (hidden)",2},{"Full","Late (no room)",3}};
    bool locked=false;
    a.save=[&](const Field& f,const std::string&,const std::string& v)->std::string{if(locked)return "File locked";data[f.key]=v;return {};};   // not counted as the caller's
    std::string set,opened;
    int waiting=0;
    bool started=true;
    std::string room="41";
    a.stations=[&]{return list;};
    a.tap_targets=[&]{return std::vector<std::pair<std::string,std::string>>{{"F60CF1EA","Custom"},{"0000ABCD","Rock"}};};
    a.stations_info=[&]{return std::map<std::string,std::string>{{"started",started?"1":"0"},{"used","3"},{"room",room},
        {"pending",std::to_string(waiting+(data["separate_stations"]!="1"))},{"changes","\n- something"}};};
    a.station_get=[&](int i){
        std::map<std::string,std::string> m;
        if(i<0 || i>=int(list.size()))return m;
        m["name"]=list[i].name;m["kind"]=std::to_string(list[i].kind);
        m["folder"]=list[i].name;m["local"]=m["has_engine"]="1";m["shuffle"]="0";m["volume"]="70";
        if(list[i].kind==4){m["group"]="Retro";m["group_at"]="Retro";return m;}
        m["is_group"]=i+1<int(list.size()) && list[i+1].kind==4?"1":"0";
        m["on_wheel"]=list[i].kind==2?"0":"1";m["position"]="0";m["positions"]="5";m["place"]="1";
        m["world_genre"]="";m["world_share"]="-1";m["general_genre"]="ANY";
        return m;
    };
    a.station_set=[&](int i,const std::string& k,const std::string& v)->std::string{
        set=std::to_string(i)+" "+k+"="+v;
        if(k=="on_wheel")++waiting;
        if(k=="name")list[i].name=v;
        return "Saved.";
    };
    a.stations_folder=[]()->std::string{return "Opened stations";};
    std::string made;
    a.groups=[]{return std::vector<std::pair<std::string,std::string>>{{"Retro","Retro"},{"Rock","Rock"}};};
    a.group_new=[&](const std::string& n)->std::string{if(n.empty())return "Enter a group name.";made=n;return "Made the group "+n+".";};
    a.station_open=[&](int i)->std::string{opened=list[i].name;return "Opened";};
    // Your sources (Music sources tab): in the first layout of this session, so its tab row is published with it.
    std::vector<SourceRow> sources{{"local","Local Music","Your music folder.",true},{"yt:1","Mr Robot","A link.",true},
                                   {"stream:2","Jazz FM","A stream.",false}};
    std::string switched;
    a.sources=[&]{return sources;};
    a.source_set=[&](const std::string& id,bool on)->std::string{
        switched=id+(on?" on":" off");
        for(auto& s:sources)if(s.id==id)s.on=on;
        return on?"On.":"Off.";
    };
    NativePane p;
    p.open(a);p.tab(2);
    auto ix=[&](const std::string& id){
        const auto& r=p.items();
        return unsigned(std::find_if(r.begin(),r.end(),[&](auto& x){return x.id==id;})-r.begin());
    };
    auto has=[&](const std::string& id){return ix(id)<p.items().size();};
    auto row=[&](const std::string& id){if(ix(id)>=p.items().size())std::fprintf(stderr,"no row: %s\n",id.c_str());return p.items().at(ix(id));};
    auto change=[&](const std::string& id,int v=1){
        const auto i=ix(id);
        return i<p.items().size() && p.apply(i,v,p.items()[i].token) && fm::pause_row::publish(p);
    };
    REQUIRE(fm::pause_row::publish(p));
    // The tab is the list itself: Back leaves Settings from it, and goes up a page below it.
    auto back=[&]{const auto i=ix(has("list")?"list":"st.separate");return p.command(7,i,p.items()[i].token);};
    REQUIRE(has("entry.0") && row("st.separate").current==1 && row("st.separate").label=="Multiple stations" && row("st.separate").section=="STATIONS");
    REQUIRE((row("st.separate").flags & NativeRow::top) && !back());
    // Custom on the radio wheel: a live switch under Multiple stations.
    REQUIRE(has("st.custom") && row("st.custom").current==1 && row("st.custom").label=="Custom on the radio wheel");
    REQUIRE(change("st.custom",0) && data["show_custom"]=="0" && row("st.custom").current==0);
    REQUIRE(change("st.custom",1) && data["show_custom"]=="1" && row("st.custom").current==1 && has("entry.0"));
    // Where double-tap D-pad Right goes: Previous station, or one of the stations on the wheel.
    REQUIRE(has("st.tap") && row("st.tap").label=="Double-tap Right goes to: Previous station" && row("st.tap").maximum==2);
    REQUIRE(change("st.tap",2) && data["double_tap_station"]=="0000ABCD" && row("st.tap").label=="Double-tap Right goes to: Rock");
    REQUIRE(change("st.tap",0) && data["double_tap_station"]=="previous" && row("st.tap").current==0);
    REQUIRE(change("entry.0") && !(row("list").flags & NativeRow::top) && back() && has("entry.0"));
    p.tab(1);REQUIRE(fm::pause_row::publish(p) && !has("entry.0") && !has("stations.open"));
    p.tab(2);REQUIRE(fm::pause_row::publish(p) && has("entry.0"));
    // The wheel in order, a group as one row in its place, then what is not on the wheel.
    REQUIRE(row("entry.0").section=="ON THE RADIO WHEEL" && row("entry.4").section==row("entry.0").section && row("entry.0").label=="Rock");
    REQUIRE(row("entry.1").label=="Retro (group of 2)" && row("entry.1").section==row("entry.0").section && !has("entry.2") && !has("entry.3"));
    REQUIRE(row("entry.5").section=="NOT ON THE RADIO WHEEL" && row("entry.6").section==row("entry.5").section);
    REQUIRE(ix("entry.0")<ix("entry.1") && ix("entry.1")<ix("entry.4") && ix("entry.4")<ix("entry.5"));
    // A group's page here: its stations, nothing else (its own settings are in Advanced).
    REQUIRE(change("entry.1") && row("list").label=="Return to list" && row("list").section=="GROUP: RETRO");
    REQUIRE(row("entry.2").label=="1991" && row("entry.3").label=="1993 - 40%" && row("entry.2").section=="STATIONS IN RETRO" && !has("st.name") && !has("st.on_wheel"));
    // A station in it: how it sounds; its place is the group's. Back: the group's page, then the list.
    REQUIRE(change("entry.3") && row("list").label=="Return to Retro" && has("st.volume") && has("st.shuffle") && !has("st.on_wheel") && !has("st.world"));
    REQUIRE(change("st.volume",30) && set=="3 volume=30" && change("st.shuffle",1) && set=="3 shuffle=1");
    REQUIRE(change("st.open") && opened=="1993");
    REQUIRE(row("st.group").label=="Group: Retro" && row("st.group").section=="AFTER A RESTART" && change("st.group",0) && set=="3 group=");
    REQUIRE(change("st.name") && p.input("Nineties") && change("save") && set=="3 name=Nineties");
    REQUIRE(back() && (row("entry.3").flags & NativeRow::focus) && row("entry.3").label=="Nineties - 40%" && row("list").section=="GROUP: RETRO");
    REQUIRE(back() && (row("entry.1").flags & NativeRow::focus) && has("entry.4") && !has("entry.3"));
    // A station after the group: settings reach its own line.
    REQUIRE(change("entry.4") && ix("st.name")<ix("st.volume") && ix("st.shuffle")<ix("st.on_wheel"));
    REQUIRE(row("st.on_wheel").section=="RADIO WHEEL - AFTER A RESTART" && row("st.position").section==row("st.on_wheel").section);
    REQUIRE(change("st.volume",43) && set=="4 volume=45");
    REQUIRE(row("st.group").label=="Group: None" && row("st.group").section=="RADIO WHEEL - AFTER A RESTART" && change("st.group",2) && set=="4 group=Rock");
    REQUIRE(!has("st.world_genre") && change("st.world") && has("st.world_genre") && !has("st.volume"));
    REQUIRE(change("st.world_share",26) && set=="4 world_share=25" && change("st.world_genre",0) && set=="4 world_genre=");
    REQUIRE(change("list") && (row("st.world").flags & NativeRow::focus));
    // A change that waits for a restart is announced on the list, not by moving this page's rows.
    const auto count=p.items().size();
    REQUIRE(change("st.on_wheel",0) && set=="4 on_wheel=0" && p.items().size()==count);
    REQUIRE(change("list") && row("st.separate").section=="RESTART THE GAME TO APPLY 1 CHANGE" && row("st.separate").help.find("- something")!=std::string::npos);
    REQUIRE((row("entry.4").flags & NativeRow::focus));
    // What an action did is said on its own row only.
    REQUIRE(change("stations.folder") && row("stations.folder").help.starts_with("Opened stations") && row("entry.0").help=="Folder" &&
            row("st.separate").help.find("Opened stations")==std::string::npos);
    // Renaming shows in the list.
    REQUIRE(change("entry.0") && change("st.name") && p.input("Metal") && change("save") && set=="0 name=Metal");
    REQUIRE(change("list") && row("entry.0").label.ends_with("Metal"));
    // Hidden: the wheel and world settings only.
    REQUIRE(change("entry.5") && !has("st.name") && has("st.on_wheel") && has("st.world") && change("list"));
    // The switch. A failed save says why.
    locked=true;
    REQUIRE(change("st.separate",0) && row("st.separate").current==1 && row("st.separate").help.find("File locked")!=std::string::npos);
    locked=false;
    REQUIRE(change("st.separate",0) && data["separate_stations"]=="0" && row("st.separate").section=="RESTART THE GAME TO APPLY 2 CHANGES");
    REQUIRE(row("st.separate").current==0 && (row("st.separate").flags & NativeRow::focus));
    // Far more than fit at once: in parts.
    for(int i=0;i<200;++i)list.push_back({"Hidden","H"+std::to_string(i),2});
    REQUIRE(change("entry.5") && change("list") && has("next") && change("next") && (row("prev").flags & NativeRow::focus));
    REQUIRE(has("entry.206") && !has("entry.0") && row("prev").section=="NOT ON THE RADIO WHEEL" && change("prev") && has("entry.0") && !has("entry.206"));
    // The places left: said only when few are left.
    room="5";REQUIRE(change("entry.0") && change("list") && row("entry.0").section=="ON THE RADIO WHEEL: 2 PLACES LEFT");
    room="3";REQUIRE(change("entry.0") && change("list") && row("entry.0").section=="ON THE RADIO WHEEL: FULL");
    room="41";
    // A group's settings are in the Advanced tab: its page there, and Back to it.
    p.tab(6);
    REQUIRE(fm::pause_row::publish(p) && row("grp.1").label=="Retro (2 stations)" && row("grp.1").section=="GROUPS" && has("groups.how") && !has("entry.0"));
    REQUIRE(change("grp.1") && row("st.name").section=="GROUP: RETRO" && row("list").label=="Return to Advanced" && (row("list").flags & NativeRow::child));
    REQUIRE(has("st.on_wheel") && has("st.world") && !has("st.volume") && !has("st.shuffle"));
    REQUIRE(change("st.position",2) && set=="1 position=2");
    REQUIRE(change("st.world") && row("list").label=="Return to Retro settings" && back() && (row("st.world").flags & NativeRow::focus));
    REQUIRE(back() && has("grp.1") && (row("grp.1").flags & NativeRow::focus) && !has("st.name"));
    REQUIRE(change("groups.how") && row("groups.how").help.starts_with("Opened stations"));
    // A new group: its name typed; refused here until it is right, then back on the row.
    REQUIRE(change("groups.new") && has("save") && change("save") && has("save") && row("save").help.find("Enter a group name")!=std::string::npos);
    REQUIRE(p.input("Rock") && change("save") && made=="Rock" && !has("save"));
    REQUIRE((row("groups.new").flags & NativeRow::focus) && row("groups.new").help.starts_with("Made the group Rock"));
    {   // A big group: its page in parts. (One group, as in the Advanced tab's rows published first.)
        const auto all=list;
        list.assign(1,{"Group","Big",1});
        for(int i=0;i<140;++i)list.push_back({"In it","M"+std::to_string(i),4});
        p.close();p.open(a);p.tab(2);
        REQUIRE(fm::pause_row::publish(p) && row("entry.0").label=="Big (group of 140)" && !has("entry.1"));
        REQUIRE(change("entry.0") && has("entry.1") && !has("entry.140") && has("next") && change("next") && (row("prev").flags & NativeRow::focus));
        REQUIRE(has("entry.140") && !has("entry.1") && change("entry.140") && back() && (row("entry.140").flags & NativeRow::focus));
        REQUIRE(change("prev") && has("entry.1") && back() && (row("entry.0").flags & NativeRow::focus));
        REQUIRE(change("entry.0") && has("entry.1"));   // opened again: from its top
        list=all;
    }
    p.close();
    // Off: only the switch and the folder.
    started=false;
    p.open(a);p.tab(2);
    REQUIRE(fm::pause_row::publish(p) && has("st.separate") && has("stations.folder") && !has("entry.0") && !has("next"));
    REQUIRE(change("st.separate",1) && data["separate_stations"]=="1" && !has("entry.0"));
    p.tab(6);REQUIRE(fm::pause_row::publish(p) && has("groups.how") && row("groups.how").help.find("Needs Multiple stations")!=std::string::npos);
    p.close();
    data["game_sound"]="0";
    p.open(a);p.tab(2);
    REQUIRE(!row("st.separate").enabled && row("st.separate").help.find("game_sound=1")!=std::string::npos);
    p.close();
    data=kept;
    std::cout<<"PASS stations page: wheel order, groups, restart line, station and world pages.\n";
    // Your sources: one switch per source; a switch calls source_set with the source's id.
    data=kept;data["mode"]="wheel";data["game_sound"]="1";
    p.open(a);p.tab(1);
    REQUIRE(fm::pause_row::publish(p) && has("sources.open") && row("sources.open").section=="LIBRARY");
    REQUIRE(change("sources.open") && has("src.0") && has("src.2") && (row("src.0").flags & NativeRow::child));
    REQUIRE(row("src.0").label=="Local Music" && row("src.0").kind==NativeRow::toggle && row("src.0").current==1);
    REQUIRE(row("src.2").current==0 && row("src.1").section=="YOUR SOURCES" && (row("src.0").flags & NativeRow::focus));
    REQUIRE(change("src.1",0) && switched=="yt:1 off" && row("src.1").current==0 && (row("src.1").flags & NativeRow::focus));
    REQUIRE(change("src.2",1) && switched=="stream:2 on" && row("src.2").current==1);
    REQUIRE(change("list") && has("sources.open") && !has("src.0") && (row("sources.open").flags & NativeRow::focus));
    p.close();
    data=kept;
    std::cout<<"PASS your sources page: a switch per source, its id to source_set, back to the tab.\n";
    return 0;
}
// No game, graphics, real profile or filesystem activity. Use the same native
// data model and Rust publication boundary that on_tick uses.
static int check_native_radio(bool stations_only=false){
    using namespace fm::menu;
    using List=std::vector<std::pair<std::string,std::string>>;
    List music{{"a/song.mp3","song.mp3"},{"b/song.mp3","song.mp3"}};
    List links{{"https://youtu.be/12345678901","First"},{"https://youtu.be/12345678902","Second"}};
    int saves=0,folders=0,adds=0,retries=0,moves=0,removes=0;
    std::map<std::string,std::string> data{{"volume","78"},{"station_name","Existing"},{"shuffle","0"}};
    Actions a;
    a.load=[&](auto& out){out=data;return true;};
    a.save=[&](const Field& f,const std::string& old,const std::string& v)->std::string{
        if(!valid(f,v) || f.tier==Tier::ini)return "Invalid";
        if((data.count(f.key)?data.at(f.key):f.def)!=old)return "Concurrent edit";
        ++saves;data[f.key]=v;return {};
    };
    a.save_batch=[&](const std::vector<SettingEdit>& edits)->std::string{
        auto next=data;
        for(const auto& edit:edits){
            const auto& f=*edit.field;
            if(!valid(f,edit.after) || f.tier==Tier::ini)return "Invalid";
            if((data.count(f.key)?data.at(f.key):f.def)!=edit.before)return "Concurrent edit";
            next[f.key]=edit.after;
        }
        data.swap(next);
        saves+=int(edits.size());
        return {};
    };
    std::string target;
    a.local_files=[&]{return music;};
    a.prepare_local_move=[&](auto key)->LocalMove{
        return [&,key]{++moves;target=key;music.pop_back();return std::string{};};
    };
    a.folder=[&]{++folders;return "Opened";};
    a.links=[&]{return links;};
    a.add=[&]{++adds;return "Added";};
    a.remove=[&](auto url){++removes;target=url;links.pop_back();return "Removed";};
    a.link_status=[](auto){return "Failed";};
    a.retry=[&](auto){++retries;return "Retrying";};
    a.paste=[](){return "paste";};
    a.pad_label=[](const std::string& key,int xbox){
        return xbox<0?pad_name(parse_pad(key)):pad_name(parse_pad(key),xbox==1);
    };
    data["custom_logo"]="private.png";
    data["pad_wheel_vol_up"]="Y";data["pad_wheel_vol_down"]="X";data["pad_wheel_source"]="START";
    REQUIRE(integrated_radio_off("radio.custom = Off\r\n"));
    REQUIRE(!integrated_radio_off("; radio.custom = 0\nradio.custom=1"));
    REQUIRE(!integrated_radio_off(""));
    {
        using Panel=fm::pause_row::SharedPause;
        NativePane view;
        view.open(a); view.tab(1);
        const auto& items=view.items();
        const auto pos=unsigned(std::find_if(items.begin(),items.end(),[](const auto& r){return r.id=="files.open";})-items.begin());
        REQUIRE(pos<items.size());
        const auto token=items[pos].token;
        REQUIRE(Panel::dispatch(view,{Panel::select,pos,token}));
        REQUIRE(view.items().back().flags & NativeRow::child);
        REQUIRE(!Panel::dispatch(view,{Panel::select,pos,token}));
        REQUIRE(Panel::dispatch(view,{Panel::back,pos,view.items().back().token}));
        REQUIRE(!(view.items().back().flags & NativeRow::child));
        view.close();
        std::cout<<"PASS shared pause: library, stale command, back; integrated radio off guard.\n";
    }
    // A run of its own: its Advanced tab has a group, and the game keeps a tab's own rows as first published.
    if(stations_only)return check_stations_page(a,data);
    NativePane n;
    n.seed();
    const auto layout=n.items();
    REQUIRE(fm::pause_row::publish(n));
    n.open(a);
    n.tab(0);
    auto ix=[&](const std::string& key){
        auto& rows=n.items();
        return unsigned(std::find_if(rows.begin(),rows.end(),[&](auto& x){return key==x.id;})-rows.begin());
    };
    auto row=[&](const std::string& key){if(ix(key)>=n.items().size())std::fprintf(stderr,"no row: %s\n",key.c_str());return n.items().at(ix(key));};
    auto change=[&](std::string key,int value=1){
        auto i=ix(key);
        if(i>=n.items().size() || !n.apply(i,value,n.items()[i].token))return false;
        return fm::pause_row::publish(n);
    };
    std::vector<std::string> titles;
    std::vector<std::string> first_sections;
    for(const auto& item:n.items()){
        REQUIRE(item.section!="EDITOR");
        if(titles.empty() || item.tab!=titles.back()){
            titles.push_back(item.tab);
            first_sections.push_back(item.section);
        }
    }
    const std::vector<std::string> wanted{"PLAYBACK","SOURCES","STATIONS","WORLD","APPEARANCE","CONTROLS","ADVANCED"};
    REQUIRE(titles==wanted);
    REQUIRE(first_sections.front()=="VOLUME" && first_sections[5]=="PRESET" && row("controls_preset").tab=="CONTROLS");
    REQUIRE(row("volume").enabled && row("shuffle").enabled);
    REQUIRE(row("volume").kind==NativeRow::slider && row("world_genre").kind==NativeRow::choice);
    REQUIRE(row("files.open").kind==NativeRow::action && row("station_name").kind==NativeRow::action);
    auto command=[&](unsigned event,std::string id){
        auto i=ix(id);
        return i<n.items().size() && n.command(event,i,n.items()[i].token) && fm::pause_row::publish(n);
    };
    int expected=0,hidden=0;
    for(const auto& f:fields()){
        auto i=ix(f.key);
        if(f.tier==Tier::ini){++hidden;REQUIRE(i==n.items().size());continue;}
        ++expected;
        REQUIRE(i<n.items().size());
        REQUIRE(row(f.key).help.find("Default:")!=std::string::npos);
        const auto help=row(f.key).help;
        REQUIRE(help.starts_with(f.description));
        REQUIRE(help.find("\n\nDefault: ")!=std::string::npos);
        REQUIRE(!help.ends_with(' ') && help.find("\n\n\n")==std::string::npos);
        REQUIRE(help.find("hook")==std::string::npos && help.find("INI")==std::string::npos);
        REQUIRE(help.find("Saves automatically.")==std::string::npos);
    }
    REQUIRE(!field("pad_scrub_hold") && ix("pad_scrub_hold")==n.items().size());
    REQUIRE(expected==103 && hidden==30);
    REQUIRE(row("game_sound").tab=="PLAYBACK" && row("game_sound").kind==NativeRow::toggle);
    REQUIRE(row("game_sound").enabled && row("game_sound").current==1);
    REQUIRE(row("game_sound").help.find("Restart the game")!=std::string::npos);
    REQUIRE(row("outside_range").tab=="PLAYBACK" && row("outside_volume").tab=="PLAYBACK");
    REQUIRE(row("outside_range").minimum==5 && row("outside_range").maximum==95 && row("outside_range").current==30);
    REQUIRE(row("outside_volume").current==70 && row("outside_volume").maximum==100);
    REQUIRE(row("outside_range").enabled && row("outside_volume").enabled);
    REQUIRE(row("spotify_dialogue_volume").tab=="PLAYBACK");
    REQUIRE(row("spotify_dialogue_volume").kind==NativeRow::slider);
    REQUIRE(row("spotify_dialogue_volume").current==25);
    for(auto id:{"spotify_call_volume","spotify_cutscene_volume","spotify_fade_ms","spotify_hold_ms","spotify_recovery_ms",
                 "spotify_car_memory","spotify_follow_game_radio","spotify_double_tap","spotify_door_muffle"}){
        const auto r=row(id);
        REQUIRE(r.tab=="PLAYBACK" && r.enabled && r.section.starts_with("SPOTIFY"));
        REQUIRE(r.current+r.minimum==std::stoi(field(id)->def));
    }
    REQUIRE(row("spotify_fade_ms").step==10 && row("spotify_recovery_ms").step==50);
    REQUIRE(row("spotify_door_muffle").maximum==80 && row("spotify_double_tap").kind==NativeRow::toggle);
    REQUIRE(row("volume").label=="Custom Radio (%)" && row("game_radio_volume").label=="Built-in stations (%)");
    REQUIRE(row("volume").help.find("100%")!=std::string::npos);
    REQUIRE(row("key_pause").label=="Play / pause: Pause");
    REQUIRE(row("key_next_source").label=="Next source: Page Down");
    REQUIRE(row("key_prev_source").help.ends_with("Default: Page Up"));
    REQUIRE(row("now_playing").help.find("\nEvery song:")!=std::string::npos);
    REQUIRE(row("spotify_player").help.find("\nWeb player:")!=std::string::npos);
    REQUIRE(row("world_genre").help.find("\nOff:")!=std::string::npos);
    std::cout<<"PASS menu copy: "<<expected<<" settings; separate defaults, controls, options and tips.\n";
    REQUIRE(row("volume").current==78 && row("volume").help.find("90%")!=std::string::npos);
    REQUIRE(change("volume",62) && change("volume",63) && !saves);
    REQUIRE(n.update(UINT64_MAX) && saves==1 && data["volume"]=="63");
    REQUIRE(command(6,"volume") && n.typing() && n.input("38"));
    REQUIRE(change("fine") && change("more") && change("save") && data["volume"]=="39");
    REQUIRE(command(8,"volume") && data["volume"]=="90");
    REQUIRE(ix("yes")==n.items().size() && ix("no")==n.items().size());
    REQUIRE(!command(8,"volume") && (row("shuffle").flags & NativeRow::reset));
    // A later row changed on disk. The first row and the other tab stay
    // untouched, including the in-memory menu values.
    REQUIRE(change("volume",67) && n.update(UINT64_MAX));
    data["shuffle"]="1";
    const auto before_conflict=saves;
    REQUIRE(command(9,"volume") && saves==before_conflict && data["volume"]=="67");
    REQUIRE(row("volume").current==67 && data["station_name"]=="Existing");
    data["shuffle"]="0";
    REQUIRE(command(9,"volume") && data["shuffle"]=="1" && data["volume"]=="90");
    REQUIRE(data["station_name"]=="Existing");
    REQUIRE(ix("yes")==n.items().size() && ix("no")==n.items().size());
    const int before_reset=saves;
    REQUIRE(change("volume",33) && command(8,"volume") && row("volume").current==90);
    REQUIRE(!n.update(UINT64_MAX) && saves==before_reset && data["volume"]=="90");
    REQUIRE(command(6,"volume") && n.input("77") && change("default"));
    REQUIRE(!n.typing() && saves==before_reset && data["volume"]=="90");
    REQUIRE(!command(9,"shuffle") && !command(8,"shuffle"));
    REQUIRE(change("volume",89) && (row("volume").flags & NativeRow::reset_all));
    REQUIRE(change("volume",90) && !(row("volume").flags & (NativeRow::reset|NativeRow::reset_all)));
    REQUIRE(change("level_songs",0) && !row("level_target").enabled);
    REQUIRE(!change("world_share",55));
    n.tab(3);REQUIRE(change("world_genre",1) && !row("world_share").enabled);
    REQUIRE(!change("world_share",45));
    REQUIRE(row("world_share").help.find("Any taste first.")!=std::string::npos);
    REQUIRE(row("level_target").help.find("Even out song volume")!=std::string::npos);
    REQUIRE(change("world_genre",0) && change("world_share",45));
    n.tab(1);REQUIRE(data["world_share"]=="45");
    REQUIRE(change("files.open") && change("files.folder") && folders==1);
    REQUIRE(row("entry.0").help.find("a/song.mp3")!=std::string::npos);
    REQUIRE(change("entry.0") && change("item.remove") && !moves);
    REQUIRE(row("yes").help.find("move it back to the music folder")!=std::string::npos);
    auto stale=row("yes");
    REQUIRE(command(7,"no") && change("list") && !moves);
    REQUIRE(change("entry.1") && change("item.remove") && !n.apply(ix("yes"),1,stale.token) && !moves);
    REQUIRE(change("yes") && moves==1 && target=="b/song.mp3");
    REQUIRE(!change("yes") && change("refresh") && command(7,"refresh"));
    REQUIRE(row("links.open").help.find("public or unlisted")!=std::string::npos);
    REQUIRE(change("links.open"));
    REQUIRE(row("links.add").help.find("Private links")!=std::string::npos);
    REQUIRE(change("links.add") && adds==1 && change("entry.0"));
    n.update(UINT64_MAX);
    REQUIRE(change("links.retry") && retries==1);
    REQUIRE(change("item.remove"));n.tab(4);n.tab(1);REQUIRE(!change("yes") && !removes);
    REQUIRE(change("links.open") && change("entry.1") && change("item.remove") && change("yes"));
    REQUIRE(removes==1 && target=="https://youtu.be/12345678902");
    for(int i=0;i<300;i++)links.emplace_back(std::to_string(i),"Track "+std::to_string(i));
    REQUIRE(change("refresh") && change("next") && change("next") && change("entry.300"));
    REQUIRE(command(7,"list") && change("prev") && change("prev") && removes==1);
    links.resize(1);
    n.tab(4);
    REQUIRE(change("station_name") && n.typing() && n.input("Draft"));
    REQUIRE(row("cancel").enabled && row("save").enabled);
    REQUIRE(row("save").label=="Save: Draft");
    // A controller types the name with the character picker (24 = 'X').
    REQUIRE(ix("picker")<n.items().size() && ix("append")<n.items().size() && ix("clear")<n.items().size());
    REQUIRE(change("picker",24) && change("append") && row("save").label=="Save: DraftX");
    REQUIRE(change("picker",n.items().at(ix("picker")).maximum) && change("append") && row("save").label=="Save: Draft");
    {
        NativeEditorInput input;
        auto sample=[&](uint64_t time,int key=0){
            std::array<BYTE,256> keys{};
            if(key)keys[key]=0x80;
            input.sample(n,keys,time);
        };
        const auto token=row("save").token;
        REQUIRE(row("save").flags & NativeRow::typing);
        sample(1);
        sample(5,VK_BACK);sample(88,VK_BACK);
        REQUIRE(n.typing() && row("save").label=="Save: Draf");
        sample(415,VK_BACK);sample(470,VK_BACK);sample(471);
        REQUIRE(n.typing() && row("save").label=="Save: Dr");
        sample(480,VK_CONTROL);sample(500);
        REQUIRE(n.typing() && row("save").token==token);
        REQUIRE(n.input(narrow(L"Q F B \u0416")));
        sample(501,VK_BACK);sample(510);
        REQUIRE(n.typing() && row("save").label=="Save: DrQ F B ");
        REQUIRE(data["station_name"]=="Existing");
        sample(530,VK_ESCAPE);
        REQUIRE(!n.typing() && data["station_name"]=="Existing");
        REQUIRE(change("station_name") && n.input("Cancel on pad"));
        sample(705);
        const auto old_pad=g_pad_now,old_prev=g_pad_prev;
        g_pad_prev=0;g_pad_now=XINPUT_GAMEPAD_B;
        sample(733);
        g_pad_now=old_pad;g_pad_prev=old_prev;
        REQUIRE(!n.typing() && data["station_name"]=="Existing");
        REQUIRE(change("station_name") && n.input("New FM"));
        sample(800);sample(820,VK_RETURN);
        REQUIRE(!n.typing() && data["station_name"]=="New FM");
        REQUIRE(change("station_name") && n.input("Existing") && change("save"));
        REQUIRE(change("station_name") && n.input("Draft"));
    }
    REQUIRE(change("cancel") && data["station_name"]=="Existing");
    REQUIRE(change("station_name") && change("paste") && change("save") && data["station_name"]=="paste");
    REQUIRE(change("station_name") && n.input("Studio FM") && change("save") && data["station_name"]=="Studio FM");
    n.tab(5);
    REQUIRE(ix("key_menu")==n.items().size() && ix("pad_menu")==n.items().size());
    for(auto id:{"pad_wheel_vol_up","pad_wheel_vol_down","pad_wheel_source","volume_step",
                 "pad_wheel_next_track","pad_wheel_prev_track","scrub_step_seconds"})
        REQUIRE(row(id).section=="CONTROLLER - RADIO WHEEL" && row(id).tab=="CONTROLS");
    for(auto id:{"pad_next_track","pad_prev_track","pad_vol_up","pad_vol_down","pad_next_source","pad_prev_source"}){
        REQUIRE(row(id).tab=="ADVANCED" && row(id).section=="CONTROLLER - ANYTIME");
        REQUIRE(row(id).help.find("without opening the wheel")!=std::string::npos);
    }
    std::vector<std::string> controls,advanced;
    for(const auto& item:n.items()){
        if(item.tab=="CONTROLS" && (controls.empty() || controls.back()!=item.section))controls.push_back(item.section);
        if(item.tab=="ADVANCED" && (advanced.empty() || advanced.back()!=item.section))advanced.push_back(item.section);
        const auto spec=field(item.id);
        if(!spec)continue;
        if(spec->kind=="key")REQUIRE(item.section=="KEYBOARD SHORTCUTS" && item.tab=="CONTROLS");
        if(spec->kind=="pad" && !item.id.starts_with("pad_wheel_"))
            REQUIRE(item.tab=="ADVANCED" && item.section=="CONTROLLER - ANYTIME");
        if(spec->kind=="int" || spec->kind=="float")
        {
            REQUIRE(item.kind==NativeRow::slider);
            if (item.id=="outside_volume") {
                // Every value in the displayed percent range is reachable by slider.
                // The unscaled fractional text editor is not offered for this row.
                REQUIRE(!(item.flags & NativeRow::exact));
                REQUIRE(item.minimum==0 && item.maximum==100 && item.step==1);
            } else REQUIRE(item.flags & NativeRow::exact);
        }
    }
    REQUIRE(controls==std::vector<std::string>({"PRESET","CONTROLLER - RADIO WHEEL","KEYBOARD SHORTCUTS"}));
    REQUIRE(advanced==std::vector<std::string>({"GROUPS","AUDIO","PLAYBACK","YOUTUBE","SPOTIFY","SPOTIFAST / SOLOIST","APPLE MUSIC","TIDAL","CONTROLLER - ANYTIME"}));
    if(n.items().size()!=size_t(expected+4))std::fprintf(stderr,"native rows: %zu\n",n.items().size());
    REQUIRE(n.items().size()==size_t(expected+4));
    REQUIRE(change("key_vol_down") && change("record") && n.input("[",false,true) && change("save"));
    REQUIRE(change("key_vol_up") && change("record") && n.input("]",false,true) && change("save"));
    REQUIRE(command(8,"key_vol_up") && data["key_vol_up"]=="=" && data["key_vol_down"]=="[");
    REQUIRE(command(8,"key_vol_down") && data["key_vol_down"]=="-");
    REQUIRE(!(row("key_vol_up").flags & NativeRow::reset) && !(row("key_vol_down").flags & NativeRow::reset));
    REQUIRE(change("key_scrub_back") && change("record") && n.input("H",false,true) && change("save"));
    REQUIRE(change("key_scrub_fwd") && change("record") && n.input("G",false,true) && change("save"));
    REQUIRE(command(8,"key_scrub_back") && data["key_scrub_back"]=="U" && data["key_scrub_fwd"]=="G");
    REQUIRE(command(8,"key_scrub_fwd") && data["key_scrub_fwd"]=="O");
    REQUIRE(!(row("key_scrub_back").flags & NativeRow::reset) && !(row("key_scrub_fwd").flags & NativeRow::reset));
    REQUIRE(row("key_toggle").label=="Toggle Custom Radio: Unassigned");
    REQUIRE(!(row("key_toggle").flags & NativeRow::reset));
    REQUIRE(change("key_toggle") && change("record") && n.input("F8",false,true) && change("save"));
    REQUIRE(data["key_toggle"]=="F8" && command(8,"key_toggle") && data["key_toggle"].empty());
    REQUIRE(row("button_names").tab=="APPEARANCE" && row("button_names").section==row("show_controls").section);
    REQUIRE(row("pad_wheel_next_track").label.find(pad_name(parse_pad("UP")))!=std::string::npos);
    REQUIRE(row("pad_wheel_prev_track").label.find(pad_name(parse_pad("DOWN")))!=std::string::npos);
    REQUIRE(row("pad_vol_up").help.find(pad_name(parse_pad("Y")))!=std::string::npos);
    REQUIRE(row("wheel_volume").help.find(pad_name(parse_pad("X")))!=std::string::npos);
    // Wheel steps have a nonzero minimum. Native events are offsets, not the
    // numbers printed on the slider. Neither limit changes station volumes.
    for(const auto id:{"scrub_step_seconds","volume_step"}){
        const int limit=std::string(id)=="volume_step"?10:20;
        const auto& spec=*field(id);
        REQUIRE(spec.low==1 && spec.high==limit && spec.def=="5");
        REQUIRE(row(id).minimum==1 && row(id).maximum==limit-1 && row(id).current==4);
        REQUIRE(valid(spec,"1") && valid(spec,std::to_string(limit)));
        REQUIRE(!valid(spec,"0") && !valid(spec,std::to_string(limit+1)));
        REQUIRE(!change(id,-1) && !change(id,limit));
        REQUIRE(change(id,0) && n.update(UINT64_MAX) && data[id]=="1");
        REQUIRE(change(id,limit-1) && n.update(UINT64_MAX) && data[id]==std::to_string(limit));
        REQUIRE(command(8,id) && data[id]=="5");
    }
    REQUIRE(field("volume")->high==100 && field("game_radio_volume")->high==100);
    REQUIRE(change("wheel_volume",0) && !row("pad_wheel_vol_up").enabled && row("pad_vol_up").enabled);
    REQUIRE(!row("volume_step").enabled && !change("volume_step",3));
    REQUIRE(row("scrub_step_seconds").enabled && row("scrub_step_seconds").minimum==1 &&
            row("scrub_step_seconds").maximum==19);
    REQUIRE(row("scrub_step_seconds").help.find("R2: Fast-forward")!=std::string::npos);
    REQUIRE(row("scrub_step_seconds").help.find("L2: Rewind")!=std::string::npos);
    REQUIRE(row("key_scrub_back").help.find("wheel can stay closed")==std::string::npos);
    REQUIRE(row("key_scrub_fwd").help.find("wheel or speaker screen")!=std::string::npos);
    REQUIRE(change("scrub_step_seconds",7) && n.update(UINT64_MAX) && data["scrub_step_seconds"]=="8");
    REQUIRE(row("pad_wheel_next_track").enabled && row("pad_wheel_prev_track").enabled);
    REQUIRE(change("pad_wheel_next_track") && change("record") && n.input("RIGHT",false,true) && change("save"));
    REQUIRE(data["pad_wheel_next_track"]=="RIGHT");
    REQUIRE(change("wheel_volume",1) && row("pad_wheel_vol_up").enabled);
    // Controls preset: a choice at the top of Controls. Its shortcuts replace the rows, which stay
    // read-only until Custom is chosen again; the hold times still apply and stay editable.
    REQUIRE(row("controls_preset").kind==NativeRow::choice && row("controls_preset").label=="Controls preset: Custom");
    REQUIRE(change("controls_preset",2) && data["controls_preset"]=="xbox");
    REQUIRE(row("controls_preset").label=="Controls preset: Xbox");
    REQUIRE(row("controls_preset").help.find("Restart the game after choosing a preset")!=std::string::npos);
    REQUIRE(!row("pad_wheel_next_track").enabled && !row("key_pause").enabled && !row("pad_wheel_pause").enabled);
    REQUIRE(row("pad_wheel_next_track").help.find("Set Controls preset to Custom")!=std::string::npos);
    REQUIRE(row("source_hold_seconds").enabled && row("pause_hold_seconds").enabled);
    // The Xbox preset's rows use Xbox names, whatever controller is in use; DualSense uses PlayStation names.
    {
        const auto vol=row("pad_wheel_vol_up").label;
        REQUIRE(vol.find(": Y")!=std::string::npos && vol.find("Triangle")==std::string::npos);
    }
    REQUIRE(!change("pad_wheel_next_track"));
    REQUIRE(command(8,"controls_preset") && data["controls_preset"]=="custom" && row("pad_wheel_next_track").enabled);
    REQUIRE(data["pad_wheel_next_track"]=="RIGHT");
    REQUIRE(change("controls_preset",3) && data["controls_preset"]=="dualsense");
    REQUIRE(row("pad_wheel_vol_up").label.find(": Triangle")!=std::string::npos);
    REQUIRE(command(8,"controls_preset") && data["controls_preset"]=="custom");
    REQUIRE(change("controls_preset",1) && row("controls_preset").label=="Controls preset: Automatic");
    REQUIRE(command(8,"controls_preset") && data["controls_preset"]=="custom");
    for(auto id:{"pad_wheel_hold_next_source","pad_wheel_hold_prev_source","pad_wheel_pause","pad_wheel_hold_repeat",
                 "source_hold_seconds","pause_hold_seconds","repeat_hold_seconds"})
        REQUIRE(row(id).section=="CONTROLLER - RADIO WHEEL" && row(id).tab=="CONTROLS");
    REQUIRE(row("pad_wheel_pause").label=="Play / pause (hold): Unassigned");
    // Hold times move in half seconds on the slider; Select allows any tenth.
    REQUIRE(row("pause_hold_seconds").minimum==0 && row("pause_hold_seconds").maximum==100 &&
            row("pause_hold_seconds").step==5 && row("pause_hold_seconds").current==20);
    REQUIRE(row("source_hold_seconds").current==40 && row("source_hold_seconds").label=="Source hold (seconds)");
    REQUIRE(change("pause_hold_seconds",15) && n.update(UINT64_MAX) && data["pause_hold_seconds"]=="1.5");
    REQUIRE(change("source_hold_seconds",0) && n.update(UINT64_MAX) && data["source_hold_seconds"]=="0");
    REQUIRE(command(8,"pause_hold_seconds") && data["pause_hold_seconds"]=="2");
    REQUIRE(command(8,"source_hold_seconds") && data["source_hold_seconds"]=="4");
    REQUIRE(change("key_pause") && n.recording().empty() && change("record") && n.recording()=="key");
    REQUIRE(ix("picker")==n.items().size() && ix("paste")==n.items().size() && ix("save")==n.items().size());
    REQUIRE(command(7,"listen") && n.recording().empty() && !data.count("key_pause"));
    REQUIRE(change("record") && n.input("F5",false,true) && !data.count("key_pause"));
    REQUIRE(change("save") && data["key_pause"]=="F5");
    REQUIRE(!change("pad_next_track") && !change("pad_pause"));
    n.tab(6);
    for(auto id:{"pad_pause","pad_next_track","pad_prev_track"}){
        REQUIRE(field(id)->def.empty() && row(id).label.ends_with(": Unassigned"));
        REQUIRE(!(row(id).flags & NativeRow::reset));
    }
    REQUIRE(change("pad_pause") && ix("clear")==n.items().size() && change("record"));
    REQUIRE(n.input("L1+X",false,true) && change("save") && data["pad_pause"]=="L1+X");
    REQUIRE(change("pad_pause") && change("clear") && change("cancel") && data["pad_pause"]=="L1+X");
    REQUIRE(change("pad_pause") && change("clear") && change("save") && data["pad_pause"].empty());
    REQUIRE(change("pad_pause") && change("record") && n.input("L1",false,true));
    REQUIRE(change("save") && data["pad_pause"]=="L1");
    n.tab(6);
    REQUIRE(change("pad_next_track") && change("record") && n.input("L1+CIRCLE",false,true) && change("save"));
    REQUIRE(data["pad_next_track"]=="L1+CIRCLE");
    REQUIRE(row("now_playing_seconds").minimum==500 && row("now_playing_seconds").step==100);
    REQUIRE(row("now_playing_seconds").maximum==9500 && !change("now_playing_seconds",9501));
    REQUIRE(change("now_playing_seconds",9500) && n.update(UINT64_MAX) && data["now_playing_seconds"]=="10");
    REQUIRE(command(6,"now_playing_seconds") && n.input("10.1") && change("save"));
    REQUIRE(n.typing() && change("cancel") && data["now_playing_seconds"]=="10");
    REQUIRE(change("now_playing_seconds",0) && n.update(UINT64_MAX) && data["now_playing_seconds"]=="0.5");
    REQUIRE(change("now_playing_seconds",3800) && n.update(UINT64_MAX) && data["now_playing_seconds"]=="4.3");
    REQUIRE(row("youtube_cache_mb").step==256 && row("youtube_cache_mb").maximum==16384);
    REQUIRE(change("youtube_cache_mb",4096) && !n.typing() && n.update(UINT64_MAX));
    REQUIRE(data["youtube_cache_mb"]=="4096");
    REQUIRE(command(6,"youtube_cache_mb") && change("preset",1) && change("save"));
    REQUIRE(data["youtube_cache_mb"]=="1024");
    // The last preset is ordinary. A larger exact value warns before the write,
    // without shrinking the accepted range or turning a cancelled edit into a save.
    auto warned=[&](const char* id){return row(id).help.find("Warning:")!=std::string::npos;};
    REQUIRE(command(6,"youtube_cache_mb") && n.input("16384") && !warned("save"));
    REQUIRE(change("cancel") && command(6,"youtube_cache_mb") && n.input("16385") && warned("save"));
    REQUIRE(data["youtube_cache_mb"]=="1024" && change("cancel") && !warned("youtube_cache_mb"));
    REQUIRE(command(6,"youtube_cache_mb") && n.input("1000000") && warned("save"));
    REQUIRE(change("save") && data["youtube_cache_mb"]=="1000000" && warned("youtube_cache_mb"));
    REQUIRE(row("youtube_cache_mb").maximum==1000000 && !valid(*field("youtube_cache_mb"),"1000001"));
    REQUIRE(change("youtube_cache_mb",16384) && !warned("youtube_cache_mb") && n.update(UINT64_MAX));
    REQUIRE(command(6,"youtube_cache_mb") && n.typing() && n.input("2359"));
    REQUIRE(change("save") && data["youtube_cache_mb"]=="2359");
    // Preload rows follow their mode, and the size slider ends at the cache size.
    REQUIRE(row("youtube_preload").label=="Preload: Off" && !row("youtube_preload_mb").enabled);
    REQUIRE(row("youtube_preload_mb").help.find("Set Preload to Size first.")!=std::string::npos);
    REQUIRE(change("youtube_preload",2) && data["youtube_preload"]=="size");
    REQUIRE(row("youtube_preload_mb").enabled && !row("youtube_preload_songs").enabled);
    REQUIRE(row("youtube_preload_mb").maximum==2359-50 && row("youtube_preload_mb").step==50);
    REQUIRE(change("youtube_preload",1) && row("youtube_preload_songs").enabled && !row("youtube_preload_mb").enabled);
    REQUIRE(change("youtube_preload",0) && data["youtube_preload"]=="off");
    REQUIRE(ix("custom_logo")==n.items().size() && !change("custom_logo"));
    REQUIRE(data["custom_logo"]=="private.png");
    // UIMeter and its number both read Value. No negative lower bounds
    // or signed values may reach the native percentage track.
    for(auto id:{"music_boost","level_target","spotify_boost","apple_music_boost"}){
        const auto m=row(id);
        REQUIRE(m.kind==NativeRow::slider && m.minimum==0 && m.maximum==100 && m.step==1);
        REQUIRE(m.flags & NativeRow::exact);
    }
    REQUIRE(row("music_boost").current==60 && row("music_boost").label=="Music boost: +6 dB");
    REQUIRE(row("level_target").current==80 && row("level_target").label=="Target loudness: -12 LUFS");
    REQUIRE(row("spotify_boost").current==40 && row("spotify_boost").label=="Spotify boost: 0 dB");
    REQUIRE(row("soloist_game_volume").kind==NativeRow::slider && row("soloist_game_volume").current==75);
    REQUIRE(row("soloist_game_volume").maximum==100 && row("soloist_game_volume").minimum==0);
    REQUIRE(row("soloist_game_volume").help.find("damage hearing")!=std::string::npos);
    REQUIRE(change("soloist_game_volume",61) && n.update(UINT64_MAX) && data["soloist_game_volume"]=="61");
    REQUIRE(row("spotify_boost").current==40);
    REQUIRE(change("soloist_volume_mode",1) && !row("soloist_game_volume").enabled);
    REQUIRE(change("soloist_volume_mode",0) && row("soloist_game_volume").enabled);
    REQUIRE(command(8,"soloist_game_volume") && data["soloist_game_volume"]=="75");
    REQUIRE(row("spotify_player").help.find("direction")!=std::string::npos);
    REQUIRE(row("spotify_player").help.find("browser")!=std::string::npos);
    REQUIRE(change("music_boost",0) && n.update(UINT64_MAX) && data["music_boost"]=="-12");
    REQUIRE(change("music_boost",100) && n.update(UINT64_MAX) && data["music_boost"]=="18");
    REQUIRE(change("music_boost",40) && n.update(UINT64_MAX) && data["music_boost"]=="0");
    REQUIRE(change("music_boost",20) && n.update(UINT64_MAX) && data["music_boost"]=="-6");
    REQUIRE(command(6,"music_boost") && n.input("-5.6") && change("save"));
    REQUIRE(row("music_boost").help.find("-5.6 dB")!=std::string::npos);
    REQUIRE(row("music_boost").label=="Music boost: -5.6 dB" && row("music_boost").current==21);
    n.tab(0);REQUIRE(data["music_boost"]=="-5.6");
    REQUIRE(change("level_songs",1));n.tab(6);
    REQUIRE(change("level_target",0) && n.update(UINT64_MAX) && data["level_target"]=="-20");
    REQUIRE(change("level_target",100) && n.update(UINT64_MAX) && data["level_target"]=="-10");
    REQUIRE(command(6,"level_target") && n.input("-9.9") && change("save"));
    REQUIRE(n.typing() && change("cancel") && data["level_target"]=="-10");
    n.tab(1);REQUIRE(change("apple_music",1));n.tab(6);
    for(auto id:{"music_boost","level_target","spotify_boost","apple_music_boost"}){
        const auto* spec=field(id);
        REQUIRE(!change(id,-1) && !change(id,101));
        for(int pc=0;pc<=100;++pc){
            REQUIRE(change(id,pc) && n.update(UINT64_MAX));
            const auto expected=spec->low+(spec->high-spec->low)*pc/100.;
            REQUIRE(row(id).current==pc && std::abs(std::stod(data[id])-expected)<0.000001);
        }
        REQUIRE(command(8,id) && data[id]==spec->def);
    }
    REQUIRE(change("spotify_player",2) && !row("spotify_boost").enabled && !row("spotify_launch").enabled);
    REQUIRE(!row("spotify_dialogue_volume").enabled && !row("outside_range").enabled);
    REQUIRE(row("spotify_boost").help.find("Automatic or Desktop app")!=std::string::npos);
    REQUIRE(change("spotify_player",0) && row("spotify_boost").enabled);
    REQUIRE(row("spotify_dialogue_volume").enabled && row("outside_range").enabled);
    REQUIRE(row("apple_music_player").enabled && row("apple_music_boost").enabled);
    REQUIRE(change("apple_music_player",2) && !row("apple_music_boost").enabled && !row("apple_music_launch").enabled);
    REQUIRE(row("apple_music_boost").help.find("Automatic, Desktop app or App window")!=std::string::npos);
    REQUIRE(change("apple_music_player",3) && row("apple_music_boost").enabled && row("apple_music_launch").enabled);
    REQUIRE(change("apple_music_player",0));
    n.tab(1);REQUIRE(change("apple_music",0));n.tab(6);
    REQUIRE(!row("apple_music_player").enabled);
    std::cout<<"PASS native audio meters: 303 positions, signed labels, exact entry, reset and Spotify / Apple Music routing.\n";
    n.tab(0);
    data["shuffle"]="external";REQUIRE(change("shuffle",0) && data["shuffle"]=="external");
    REQUIRE(row("shuffle").help.find("Concurrent edit")!=std::string::npos);
    n.close();
    int writes=saves;
    a.audio=[](){return AudioPath::fallback;};
    n.open(a);
    REQUIRE(!row("music_boost").enabled && !row("world_genre").enabled);
    REQUIRE(row("outside_range").enabled && row("outside_volume").enabled);
    REQUIRE(row("music_boost").help.find("through the game")!=std::string::npos);
    REQUIRE(row("music_boost").help.find("Select to")==std::string::npos);
    for(unsigned i=0;i<7;++i){n.tab(i);REQUIRE(fm::pause_row::publish(n));}
    REQUIRE(layout.size()==n.items().size());
    for(size_t i=0;i<layout.size();++i)REQUIRE(n.items()[i].id==layout[i].id);
    n.close();
    a.load=[](auto&){return false;};n.open(a);n.tab(0);
    REQUIRE(!change("volume",50) && !command(8,"volume"));
    n.close();REQUIRE(writes==saves && music.size()==1 && links.size()==1);
    a.load=[&](auto& out){out=data;return true;};
    data["volume"]="31";data["shuffle"]="0";data["private_test"]="keep";
    n.open(a);n.tab(0);
    REQUIRE(command(9,"volume") && ix("yes")==n.items().size());
    REQUIRE(data["volume"]=="90" && data["shuffle"]=="1" && data["private_test"]=="keep");
    REQUIRE(moves==1 && removes==1);
    REQUIRE(!command(9,"volume") && !command(8,"volume"));
    REQUIRE(data["station_name"]=="Studio FM" && data["world_share"]=="45" && data["key_pause"]=="F5");
    REQUIRE(data["custom_logo"]=="private.png" && data["youtube_cache_mb"]=="2359");
    n.tab(1);
    REQUIRE(!command(9,"files.open") && change("spotify",0));
    REQUIRE(!command(8,"links.open") && command(9,"files.open") && ix("yes")==n.items().size());
    REQUIRE(data["spotify"]=="1" && !command(9,"files.open"));
    REQUIRE(links.size()==1 && music.size()==1 && data["station_name"]=="Studio FM");
    n.tab(6);
    REQUIRE(command(9,"youtube_cache_mb") && ix("yes")==n.items().size());
    REQUIRE(data["custom_logo"]=="private.png" && data["pad_wheel_vol_down"]=="X");
    REQUIRE(data["pad_wheel_next_track"]=="RIGHT" && data["pad_next_track"].empty() && data["pad_pause"].empty());
    REQUIRE(data["scrub_step_seconds"]=="8" && !change("scrub_step_seconds",1));
    n.tab(5);
    REQUIRE(command(9,"wheel_volume") && ix("yes")==n.items().size());
    REQUIRE(data["custom_logo"]=="private.png" && data["pad_wheel_vol_down"]=="B");
    REQUIRE(data["pad_wheel_next_track"]=="UP" && data["scrub_step_seconds"]=="5");
    n.close();
    data.clear();data["spotify_boost"]="0.0";
    n.open(a);
    for(const auto& x:n.items())REQUIRE(!(x.flags & (NativeRow::reset|NativeRow::reset_all)));
    n.close();
    {
        const auto old_prompts=g_pad_prompts;
        const int old_names=g_cfg.button_names;
        g_cfg.button_names=0;
        a.xbox_prompts=xbox_names;
        data={{"scrub_step_seconds","600"},{"volume_step","100"},{"pad_wheel_source","SQUARE"},
              {"pad_pause","RB+X"},{"now_playing_seconds","0.1"},{"level_target","-5"}};
        const auto before=data;
        const auto old_saves=saves;
        g_pad_prompts.update(parse_pad("SQUARE"),0,true,false);
        n.open(a);n.tab(5);
        REQUIRE(row("scrub_step_seconds").current==19 && row("volume_step").current==9);
        REQUIRE(row("now_playing_seconds").current==0 && row("level_target").current==100);
        REQUIRE(row("level_target").label=="Target loudness: -10 LUFS");
        REQUIRE(row("wheel_volume").help.find("Step: 10%")!=std::string::npos);
        REQUIRE(row("pad_wheel_source").label=="Next source: Square");
        REQUIRE(row("pad_pause").label=="Play / pause: R1 + Square");
        REQUIRE(parse_pad("SQUARE")==parse_pad("X"));
        n.close();
        g_pad_prompts.update(0,parse_pad("X"),false,true);
        n.open(a);n.tab(5);
        REQUIRE(row("pad_wheel_source").label=="Next source: X");
        REQUIRE(row("scrub_step_seconds").help.find("RT: Fast-forward\nLT: Rewind")!=std::string::npos);
        REQUIRE(row("scrub_step_seconds").help.find("R2:")==std::string::npos);
        REQUIRE(row("pad_pause").label=="Play / pause: RB + X");
        REQUIRE(row("pad_wheel_vol_down").label=="Volume down: B");
        REQUIRE(row("pad_wheel_vol_up").label=="Volume up: Y");
        n.close();
        REQUIRE(data==before && saves==old_saves);
        a.xbox_prompts={};
        g_pad_prompts=old_prompts;
        g_cfg.button_names=old_names;
        std::cout<<"PASS wheel caps: 1-20 s, 1-10 points; old values preserved, auto PS/Xbox labels.\n";
    }
    {
        using fm::hud::route;
        using fm::hud::Route;
        REQUIRE(route(5000,0,5000)==Route::layers);           // unbound or failed
        REQUIRE(route(5000,5000,5000)==Route::bridge);
        REQUIRE(route(6499,5000,6480)==Route::bridge);        // short hitch
        REQUIRE(route(6500,5000,5000)==Route::waiting);       // whole game frozen
        REQUIRE(route(6500,5000,6150)==Route::waiting);       // stale game updates
        REQUIRE(route(6500,5000,6480)==Route::layers);        // host stopped dispatching
        REQUIRE(route(605000,5000,604990)==Route::layers);    // no permanent latch
        REQUIRE(route(605001,605001,604990)==Route::bridge);  // automatic handoff
        REQUIRE(route(605001,605002,604990)==Route::bridge);  // renderer raced clock
        std::cout<<"PASS HUD routing: unbound, live, hitch, freeze, stale, resumed.\n";
    }
    // Exercise both cards together with exaggerated metadata on the radios' safe area.
    for(const float w:{1280.f,1920.f,2560.f}){
        const float h=w*9.f/16;
        fm::OverlayState hud;
        hud.controls_title="CUSTOM RADIO CONTROLS";
        hud.controls=controls_list(true);
        REQUIRE(!hud.controls.empty());
        hud.controls.resize(10,{"Previous song","F10","L1 + R2"});
        hud.controls[0]={"Skip","END","D-pad Left + Triangle"};
        // Both renderers sample the inventory audio timeline, including when
        // the progress bar is enabled but the user has hidden the legend.
        auto& motion=hud.wheel_fade;
        hud.wheel_open=true;
        motion.begin(1000);
        REQUIRE(motion.sample(1000)==0 && motion.sample(1099)==0 && motion.sample(1100)==0);
        REQUIRE(std::abs(motion.sample(1150)-.506f)<.002f && motion.sample(1200)==1);
        float previous=0;
        for(uint64_t t=1000;t<=1200;++t){
            const float alpha=motion.sample(t);
            REQUIRE(alpha>=previous && alpha<=1);
            previous=alpha;
        }
        auto bar_only=hud;
        bar_only.wheel_open=false;bar_only.controls.clear();
        REQUIRE(bar_only.wheel_fade.sample(1150)==motion.sample(1150));
        motion.end(1300);
        REQUIRE(motion.sample(1300)==1 && motion.sample(1310)<1);
        REQUIRE(std::abs(motion.sample(1350)-.494f)<.002f);
        REQUIRE(motion.sample(1400)==0 && motion.sample(1450)==0);
        motion.begin(1500);
        motion.end(1550); // quick tap never reaches the details phase
        REQUIRE(motion.sample(1600)==0 && motion.sample(1700)==0);
        motion.begin(1800);
        motion.end(1950);
        const float interrupted=motion.sample(1980);
        REQUIRE(interrupted>0 && interrupted<.51f);
        motion.begin(1980);
        REQUIRE(motion.sample(1980)==interrupted && motion.sample(2080)==1);
        for(int i=0;i<150;++i)hud.np_title+="\xD0\x96";
        hud.np_artist="Artist";
        auto measure=[h](fm::hud::Face f,const std::string& t){
            const float em=h*(f==fm::hud::button?.02f:f==fm::hud::body?.023f:.027f);
            return fm::hud::Size{em*.56f*float(t.size()),em};
        };
        auto cards=fm::hud::layout(hud,w,h,true,true,measure);
        REQUIRE(cards.controls.labels.size()>=1+hud.controls.size());
        const auto& glyphs=cards.controls.glyphs;
        REQUIRE(glyphs.size()>=3 && std::string(glyphs[0].image)=="kbd-end" &&
            std::string(glyphs[1].image)=="ps-left" && std::string(glyphs[2].image)=="ps-y");
        for(const auto& icon:glyphs)REQUIRE(icon.x>=0 && icon.x+icon.w<=cards.controls.w &&
            icon.y>=0 && icon.y+icon.h<=cards.controls.h);
        auto xb=hud;xb.xbox_names=true;xb.controls={{"Skip","A","LB + A"},{"Pause","PAUSE",""}};
        const auto test=fm::hud::layout(xb,w,h,true,false,measure);
        const auto& icons=test.controls.glyphs;
        REQUIRE(icons.size()==4 && icons[0].keyboard && !icons[0].image && !icons[2].keyboard);
        REQUIRE(std::string(icons[1].image)=="xbox-lb" && std::string(icons[2].image)=="xbox-a");
        REQUIRE(!icons[3].image && icons[3].w>icons[3].tw);
        int shapes=0,texts=0;
        for(const auto& g:glyphs)fm::hud::keycap(g,
            [&](float,float,float,float,float,float){++shapes;},
            [&](float,float,const std::string&){++texts;});
        REQUIRE(shapes>int(glyphs.size())*2 && texts<int(glyphs.size()));

        REQUIRE(cards.track.labels.size()==3 && cards.track.y+cards.track.h<cards.controls.y);
        REQUIRE(fm::hud::card_px(w,h)==int(std::lround(h*.020f)));
        REQUIRE(std::abs(cards.controls.y+cards.controls.h-h*.955f)<.01f);
        const auto solo=fm::hud::layout(hud,w,h,false,true,measure);
        REQUIRE(std::abs(solo.track.y+solo.track.h-h*.695f)<.01f);
        const auto fixed=fm::hud::layout(hud,w,h,true,false,measure);
        REQUIRE(fixed.controls.y==cards.controls.y && fixed.controls.h==cards.controls.h);

        auto visible=hud;
        visible.corners.map=fm::WheelHud::shown;
        const auto map=fm::hud::layout(visible,w,h,true,true,measure);
        const auto radar=fm::hud::Obstacles(visible.corners,w,h).map;
        REQUIRE(map.controls.y+map.controls.h<radar.y);
        REQUIRE(map.controls.w==cards.controls.w && map.controls.h==cards.controls.h);
        REQUIRE(map.track.h==cards.track.h && map.track.w==cards.track.w);
        REQUIRE(fm::hud::layout(visible,w,h,false,true,measure).track.y==solo.track.y);
        visible.corners.gps=fm::WheelHud::shown;
        REQUIRE(fm::hud::layout(visible,w,h,true,true,measure).controls.y<map.controls.y);
        visible.corners.map=visible.corners.gps=fm::WheelHud::hidden;
        visible.corners.scale=1.5f;
        REQUIRE(fm::hud::layout(visible,w,h,true,true,measure).controls.y==cards.controls.y);

        auto right=hud;right.np_x=.95f;right.np_y=1;
        right.corners.map=fm::WheelHud::shown;
        const auto rightCards=fm::hud::layout(right,w,h,false,true,measure);
        REQUIRE(std::abs(rightCards.track.y+rightCards.track.h-h)<.01f);
        right.corners.vehicle=fm::WheelHud::shown;
        const auto shifted=fm::hud::layout(right,w,h,false,true,measure);
        REQUIRE(shifted.track.y+shifted.track.h<fm::hud::Obstacles(right.corners,w,h).vehicle.y);
        auto left=hud;left.corners.vehicle=fm::WheelHud::shown;
        REQUIRE(fm::hud::layout(left,w,h,true,true,measure).controls.y==cards.controls.y);
        REQUIRE(fm::hud::layout(left,w,h,false,true,measure).track.y==solo.track.y);
        auto present=corner_visibility([](uint32_t key){
            if(key==vise::game::joaat32("hud_radar"))return fm::WheelHud::shown;
            if(key==vise::game::joaat32("hud_stat_info_panel"))return fm::WheelHud::hidden;
            return fm::WheelHud::unknown;
        });
        REQUIRE(present.map==fm::WheelHud::shown && present.gps==fm::WheelHud::unknown &&
                present.vehicle==fm::WheelHud::hidden);
        // A host can report no separate HUD slots at all. Enter a car,
        // open quick-select and release it with the same song still visible.
        fm::hud::CornerTracker tracker;
        auto car=hud;
        car.corners.context=tracker.update(1000,true,false,false,0);
        REQUIRE(car.corners.radar_space() && !car.corners.name_space());
        car.corners.context=tracker.update(3000,true,true,true,2800);
        REQUIRE(car.corners.stats_space() && !car.corners.radar_space());
        const auto inWheel=fm::hud::layout(car,w,h,true,true,measure);
        REQUIRE(inWheel.controls.y==cards.controls.y && inWheel.track.y==cards.track.y);
        REQUIRE(fm::hud::layout(car,w,h,false,true,measure).track.y==solo.track.y);
        car.corners.context=tracker.update(5200,true,true,false,2800);
        REQUIRE(car.corners.name_space() && !car.corners.stats_space());
        const auto released=fm::hud::layout(car,w,h,false,true,measure);
        // Independently measured upper edge of the left vehicle name at 1440p.
        REQUIRE(released.track.y+released.track.h<932.f*h/1440.f);
        REQUIRE(released.track.y+released.track.h>910.f*h/1440.f);
        REQUIRE(released.track.w==solo.track.w && released.track.h==solo.track.h);
        car.corners.map=fm::WheelHud::hidden;
        REQUIRE(fm::hud::layout(car,w,h,false,true,measure).track.y==solo.track.y);
        car.corners.map=fm::WheelHud::unknown;
        auto elsewhere=car;elsewhere.np_x=.65f;
        REQUIRE(fm::hud::layout(elsewhere,w,h,false,true,measure).track.y==solo.track.y);
        car.corners.context=tracker.update(11201,true,true,false,2800);
        REQUIRE(car.corners.name_space());
        car.corners.context=tracker.update(11202,true,true,false,11202);
        REQUIRE(!car.corners.name_space());
        REQUIRE(fm::hud::layout(car,w,h,false,true,measure).track.y==solo.track.y);
        car.corners.context=tracker.update(12000,true,false,false,11999);
        REQUIRE(car.corners.name_space());
        car.corners.context=tracker.update(12001,false,false,false,11999);
        REQUIRE(!car.corners.name_space() && !car.corners.stats_space());
        car.corners.context=tracker.update(12002,false,false,true,11999);
        REQUIRE(!car.corners.radar_space() && !car.corners.stats_space());
        REQUIRE(fm::hud::layout(car,w,h,true,true,measure).controls.y==cards.controls.y);
        RadarPlacement p;
        p.parse("[picture]\nhud_scale = 125%\nhud_placement = screen edges\n");
        REQUIRE(p.scale==1.25f && p.edges);
        p.parse("hud_scale = 1.5\n");REQUIRE(p.scale==1.5f);
        p.parse("hud_scale = 125%%\n");REQUIRE(p.scale==1.f);
        p.parse("hud_scale = nan\n");REQUIRE(p.scale==1.f);
        REQUIRE(cards.track.labels[2].text=="ARTIST" && hud.np_artist=="Artist");
        REQUIRE(cards.controls.labels[1].text=="SKIP" && hud.controls[0].action=="Skip");
        REQUIRE(fm::hud::caption("PTSD (Edit)")=="PTSD (EDIT)");
        auto& clipped=cards.track.labels[1].text;
        REQUIRE(clipped.size()%2==1 && clipped.substr(clipped.size()-3)=="...");
        for(auto panel:{&cards.track,&cards.controls}){
            REQUIRE(panel->x>=0 && panel->y>=0 && panel->x+panel->w<=w && panel->y+panel->h<=h);
            for(auto& l:panel->labels)REQUIRE(l.x>=0 && l.y>=0 && l.x+l.width<=panel->w && l.y+l.height<=panel->h);
        }
        hud.np_artist.clear();hud.np_y=0;hud.np_x=1;
        cards=fm::hud::layout(hud,w,h,false,true,measure);
        REQUIRE(cards.track.labels.size()==2 && !cards.controls.h && !cards.track.y && cards.track.x+cards.track.w<=w);
    }
    {
        const auto saved=g_cfg;
        const auto old_pad=g_pad_now,old_prev=g_pad_prev;
        g_cfg=Config{};
        g_cfg.pad_next_track=g_cfg.pad_prev_track=0;
        g_cfg.show_controls=g_cfg.wheel_volume=g_cfg.song_bar=false;
        const WORD left=parse_pad("LEFT"),up=parse_pad("UP"),down=parse_pad("DOWN");
        REQUIRE(g_cfg.pad_wheel_next_track==up && g_cfg.pad_wheel_prev_track==down);
        g_pad_prev=left;g_pad_now=left|up;
        REQUIRE(track_step(false,false,true,970,1000)==1);
        REQUIRE(track_step(true,false,true,970,1000)==1);
        REQUIRE(!track_step(false,false,false,970,1000));
        REQUIRE(!track_step(false,false,true,0,1000));
        REQUIRE(!track_step(false,false,true,800,1000));
        g_pad_prev=g_pad_now;
        REQUIRE(!track_step(false,false,true,970,1000));
        g_pad_prev=left;g_pad_now=left|down;
        REQUIRE(track_step(false,false,true,970,1000)==-1);
        g_pad_prev=0;g_pad_now=up;
        REQUIRE(track_step(false,false,true,970,1000)==1);
        REQUIRE(!track_step(false,false,true,400,1000));
        REQUIRE(track_step(false,true,false,0,1000)==-1);
        g_pad_now=up|down;
        REQUIRE(!track_step(false,false,true,970,1000));
        auto hint=[](bool speaker,const std::string& name){
            for(const auto& item:controls_list(!speaker,speaker))if(item.action==name)return item.buttons;
            return std::string();
        };
        REQUIRE(hint(false,"Next song")==pad_name(up) && hint(false,"Previous song")==pad_name(down));
        REQUIRE(hint(true,"Next song")==pad_name(up) && hint(true,"Previous song")==pad_name(down));
        REQUIRE(hint(true,"Volume up").empty());
        g_cfg.wheel_volume=true;
        for(bool speaker:{false,true}){
            REQUIRE(hint(speaker,"Volume up")==pad_name(g_cfg.pad_wheel_vol_up));
            REQUIRE(hint(speaker,"Volume down")==pad_name(g_cfg.pad_wheel_vol_down));
            bool previous=false;
            for(const auto& item:controls_list(!speaker,speaker,2))
                if(item.action=="Previous source")previous=item.keyboard==key_label(g_cfg.key_prev);
            REQUIRE(previous);
            for(const auto& item:controls_list(!speaker,speaker,1))
                REQUIRE(item.action!="Next source" && item.action!="Previous source");
        }
        {
            WheelKeys b;
            b.parse("DpadLeft=F5,Mouse4 # list\nradio_wheel = \n");
            REQUIRE(b.radio.empty() && b.arrows==std::vector<int>({VK_F5,VK_XBUTTON1}));
            b.parse("dpadleft=Z\n");
            REQUIRE(b.arrows.size()==1 && b.arrows[0]=='Z');
            b.parse("[vehicle]\nJ=toggle:key:F15 toggle:layer:radio # renamed\n[radio : -]\nMouse2=layer:radio_tabs\n",true);
            REQUIRE(b.arrows.empty() && b.radio.empty() && b.toggles.size()==1 && b.toggles[0]=='J');
            using fm::WheelHud;
            REQUIRE(!b.toggle(true,true,WheelHud::hidden,100));
            REQUIRE(b.toggle(true,false,WheelHud::shown,310));
            REQUIRE(b.toggle(true,false,WheelHud::shown,1520));
            REQUIRE(!b.toggle(true,true,WheelHud::shown,1600));
            REQUIRE(!b.toggle(true,false,WheelHud::shown,1800));
            REQUIRE(!b.toggle(true,true,WheelHud::unknown,2100));
            REQUIRE(!b.toggle(false,false,WheelHud::hidden,2200));
            REQUIRE(!b.toggle(true,false,WheelHud::shown,2300));
            std::cout<<"PASS wheel mappings: controls.ini, DpadLeft, mouse alias, unbound and TrueKeys toggle/close.\n";
        }
        WheelKeys keys;
        keys.parse("radio_wheel = K, O ; override\ndpad_left = LEFT\n");
        REQUIRE(keys.radio.size()==2 && keys.radio[0]=='K' && keys.radio[1]=='O');
        REQUIRE(keys.arrows.size()==1 && keys.arrows.front()==VK_LEFT);
        {
            using fm::WheelHud;
            WheelSession car;
            // Pre-open queries: holding the button alone must not even start
            // the timer. Vary the hold time instead of assuming a threshold.
            for(uint64_t t=100;t<730;t+=10){
                REQUIRE(!car.update(true,true,true,t,t,WheelHud::hidden));
                REQUIRE(!car.first && !car.visible && !car.fade.sample(t));
            }
            REQUIRE(car.update(true,true,true,730,730,WheelHud::shown));
            REQUIRE(car.update(true,true,true,830,830,WheelHud::shown));
            REQUIRE(car.visible && car.fade.edge==730 && !car.fade.sample(830));
            REQUIRE(car.update(true,true,true,930,930,WheelHud::shown) && car.fade.sample(930)==1);
            REQUIRE(!car.update(true,true,false,940,940,WheelHud::shown) && car.fade.edge==940);
            REQUIRE(!car.update(true,true,false,995,995,WheelHud::hidden) && car.fade.edge==940);
            REQUIRE(!car.update(true,true,false,1040,1040,WheelHud::hidden) && !car.visible);
            REQUIRE(!car.update(true,true,false,1060,1060,WheelHud::shown) && !car.visible);
            // A low frame rate spaces the car queries 140-160 ms apart: while the game shows the
            // wheel it stays open, with no fade edge, until the opener is released.
            WheelSession slow;
            REQUIRE(slow.update(true,true,true,2000,2000,WheelHud::shown));
            REQUIRE(slow.update(true,true,true,2150,2150,WheelHud::shown) && slow.visible);
            const auto edge=slow.fade.edge;
            for(uint64_t t=2150;t<3000;t+=150){
                REQUIRE(slow.update(true,true,true,t,t+140,WheelHud::shown) && slow.visible);
                REQUIRE(slow.update(true,true,true,t+150,t+150,WheelHud::shown) && slow.fade.edge==edge);
            }
            REQUIRE(!slow.update(true,true,false,3000,3010,WheelHud::shown));
            REQUIRE(!slow.update(true,true,true,3000,3200,WheelHud::unknown));
            WheelSession sp;
            REQUIRE(sp.update(true,false,false,1100,1110,WheelHud::hidden) && sp.fade.edge==1100);
            REQUIRE(sp.update(true,false,false,1100,1120,WheelHud::shown) && sp.speaker_hud);
            REQUIRE(!sp.update(true,false,false,1100,1300,WheelHud::unknown));
            REQUIRE(sp.visible && !sp.fade.exiting && sp.fade.sample(1300)==1);
            REQUIRE(sp.update(true,false,false,1410,1410,WheelHud::shown));
            REQUIRE(!sp.update(true,false,false,1410,1420,WheelHud::hidden));
            REQUIRE(sp.fade.edge==1420 && sp.fade.exiting && sp.fade.sample(1420)==1);
            REQUIRE(!sp.update(true,false,false,1450,1470,WheelHud::hidden));
            REQUIRE(sp.fade.edge==1420 && sp.fade.sample(1470)<.5f);
            REQUIRE(!sp.update(true,false,false,1510,1520,WheelHud::hidden) && !sp.visible);
            REQUIRE(!sp.update(true,false,false,1510,1530,WheelHud::unknown) && !sp.visible);
            REQUIRE(!sp.update(true,false,false,1510,1540,WheelHud::hidden) && !sp.visible);
            REQUIRE(sp.update(true,false,false,1550,1550,WheelHud::shown) && sp.visible);
            REQUIRE(!sp.update(false,false,false,1550,1570,WheelHud::shown) && !sp.visible);
            std::cout<<"PASS HUD edges: car waits for quick-select, speaker exits on hide; entry, release and input freshness preserved.\n";
        }
        WheelSession gate;
        for(uint64_t t=100;t<500;t+=20)
            REQUIRE(!gate.update(true,true,false,t,t) && !gate.visible);
        REQUIRE(!gate.update(true,true,true,0,500));
        REQUIRE(gate.update(true,true,true,510,510) && !gate.visible);
        REQUIRE(gate.update(true,true,true,600,600) && gate.visible && !gate.fade.sample(600));
        REQUIRE(gate.update(true,true,true,620,620) && gate.fade.sample(620)>0);
        REQUIRE(gate.update(true,true,true,710,710) && gate.fade.sample(710)==1);
        REQUIRE(!gate.update(true,true,false,711,711) && gate.visible);
        REQUIRE(!gate.update(true,true,false,751,751) && gate.fade.sample(751)<1);
        REQUIRE(!gate.update(true,true,false,811,811) && !gate.visible);
        // A speaker can skip queries during the entire details fade. Stale
        // samples keep the display alive but cannot activate any controls.
        REQUIRE(gate.update(true,false,false,900,900) && gate.visible);
        REQUIRE(!gate.update(true,false,false,900,1050) && gate.fade.sample(1050)>.50f);
        REQUIRE(!gate.update(true,false,false,900,1100) && gate.fade.sample(1100)==1);
        for(uint64_t t=1110;t<2760;t+=10){
            const uint64_t seen=900+((t-900)/310)*310;
            REQUIRE(gate.update(true,false,false,seen,t)==(t-seen<80));
            REQUIRE(gate.visible && gate.speaker && gate.fade.sample(t)==1);
        }
        REQUIRE(!gate.update(true,false,false,2450,2849) && gate.visible);
        REQUIRE(!gate.update(true,false,false,2450,2850) && gate.fade.sample(2850)==1);
        REQUIRE(!gate.update(true,false,false,2450,2900) && gate.fade.sample(2900)<.5f);
        REQUIRE(!gate.update(true,false,false,2450,2950) && !gate.visible);
        REQUIRE(gate.update(true,false,false,3000,3000) && gate.visible);
        REQUIRE(!gate.update(true,true,false,3010,3010) && !gate.visible);
        REQUIRE(gate.update(true,true,true,3150,3150));
        REQUIRE(gate.update(true,true,true,3200,3200));
        REQUIRE(!gate.update(false,true,true,3280,3280) && !gate.visible);
        REQUIRE(!gate.update(true,false,false,3400,3300));
        std::cout<<"PASS native audio timing: list 0-100, prompts and details 100-200, exit 0-100 ms; shared clock, car release, speaker gaps, independent input.\n";
        for(bool xbox:{false,true}){
            std::vector<fm::hud::Glyph> icons;
            fm::hud::triggers(xbox,100,200,50,[](const auto&){return fm::hud::Size{20,22};},
                               [&](const auto& icon){icons.push_back(icon);});
            REQUIRE(icons.size()==2 && icons[0].key==(xbox?"LT":"L2") && icons[1].key==(xbox?"RT":"R2"));
            REQUIRE(icons[0].image && icons[1].image);
            REQUIRE(std::string(icons[0].image)==(xbox?"xbox-lt":"ps-lt"));
            REQUIRE(std::string(icons[1].image)==(xbox?"xbox-rt":"ps-rt"));
            REQUIRE(icons[0].x+icons[0].w<=100.01f && icons[1].x==200);
        }
        for(bool vertical:{false,true}){
            fm::OverlayState state;
            std::vector<fm::hud::Box> boxes;
            auto draw=[&](const auto& b){boxes.push_back(b);};
            fm::hud::meter(state,vertical,0,0,vertical?8:100,vertical?100:8,0,1,draw);
            REQUIRE(boxes.size()==4);
            boxes.clear();
            fm::hud::meter(state,vertical,0,0,vertical?8:100,vertical?100:8,.6f,.5f,draw);
            REQUIRE(boxes.size()==5 && boxes[2].a==.5f && boxes[2].b>.65f);
            REQUIRE(std::abs((vertical?boxes[2].h:boxes[2].w)-60.f)<.01f);
            if(vertical)REQUIRE(std::abs(boxes[2].y-40.f)<.01f);
        }
        std::cout<<"PASS wheel HUD: idle car, opener, speaker, native two-stage reveal, concurrent exit, legends, PS/Xbox triggers and meters.\n";
        g_cfg.button_names=1;
        REQUIRE(hint(true,"Seek forward")=="R2" && hint(true,"Seek back")=="L2");
        REQUIRE(hint(false,"Seek forward")=="R2" && hint(false,"Seek back")=="L2");
        g_cfg.button_names=2;
        REQUIRE(hint(true,"Seek forward")=="RT" && hint(true,"Seek back")=="LT");
        REQUIRE(hint(false,"Seek forward")=="RT" && hint(false,"Seek back")=="LT");
        const auto defaults=parse_config(kDefaultIni);
        REQUIRE(defaults.key_scrub_back=='U' && defaults.key_scrub_fwd=='O');
        REQUIRE(Config{}.key_scrub_back=='U' && Config{}.key_scrub_fwd=='O');
        const auto existing=parse_config("key_scrub_fwd=\r\nkey_scrub_back=LEFT\r\n");
        REQUIRE(!existing.key_scrub_fwd && existing.key_scrub_back==VK_LEFT);
        const auto car=controls_list(true,false);
        REQUIRE(std::any_of(car.begin(),car.end(),[](const auto& h){return h.action=="Seek back" && h.keyboard=="U";}));
        REQUIRE(std::any_of(car.begin(),car.end(),[](const auto& h){return h.action=="Seek forward" && h.keyboard=="O";}));
        std::cout<<"PASS keyboard seek: U back / O forward; defaults, reset, legacy and empty overrides, car hints.\n";
        g_cfg.key_scrub_fwd='G';g_cfg.key_scrub_back='H';
        const auto speakerKeys=controls_list(false,true);
        REQUIRE(std::any_of(speakerKeys.begin(),speakerKeys.end(),[](const auto& h){return h.action=="Seek back" && h.keyboard=="H";}));
        REQUIRE(std::any_of(speakerKeys.begin(),speakerKeys.end(),[](const auto& h){return h.action=="Seek forward" && h.keyboard=="G";}));
        {
            using fm::WheelHud;
            WheelSession speaker;
            WheelSeek scrub;
            auto poll=[&](uint64_t t,WheelHud hud,BYTE l,BYTE r,bool f,bool b){
                bool live=speaker.update(true,false,false,1000,t,hud);
                auto stamp=seek_sample(speaker,false,live,false,hud,1000,t);
                return scrub.poll(stamp!=0,stamp,t,l,r,f,b,5);
            };
            REQUIRE(!poll(1000,WheelHud::shown,0,0,false,false));
            REQUIRE(poll(1020,WheelHud::shown,0,255,false,false)==5);
            REQUIRE(poll(1120,WheelHud::shown,255,0,false,false)==-5);
            REQUIRE(poll(1200,WheelHud::shown,0,0,true,false)==1);
            REQUIRE(poll(1250,WheelHud::shown,0,0,false,true)==-1);
            REQUIRE(!poll(1255,WheelHud::hidden,0,255,false,false));
            REQUIRE(!poll(1490,WheelHud::shown,255,0,false,false));
            REQUIRE(!seek_sample(speaker,true,true,false,WheelHud::shown,1500,1501));
            std::cout<<"PASS speaker seek: U/O, rebinds, both trigger families, query gaps, hidden and expired.\n";
        }
        for(const auto& item:controls_list(false))
            REQUIRE(item.action!="Seek forward" && item.action!="Seek back");
        // Driving into the wheel must not seek. Releasing just one trigger
        // re-arms it independently. No modifier button is needed.
        WheelSeek seek;
        g_pad_prev=g_pad_now=0;
        REQUIRE(!seek.poll(false,0,800,0,255,false,false,5));
        REQUIRE(!seek.poll(true,970,1000,0,255,false,false,5));
        REQUIRE(!seek.poll(true,1240,1250,0,255,false,false,5));
        REQUIRE(seek.poll(true,1270,1280,120,255,false,false,5)==-1);
        REQUIRE(!seek.poll(true,1290,1300,0,0,false,false,5));
        REQUIRE(seek.poll(true,1310,1320,0,255,false,false,8)==8);
        REQUIRE(!seek.poll(true,1540,1569,0,255,false,false,8));
        REQUIRE(seek.poll(true,1550,1570,0,200,false,false,8)==1);
        REQUIRE(seek.poll(true,1590,1600,201,0,false,false,8)==-8);
        REQUIRE(!seek.poll(true,1601,1610,255,255,false,false,8));
        REQUIRE(!seek.poll(true,1611,1620,30,30,false,false,8));
        REQUIRE(seek.poll(true,1630,1640,0,31,false,false,8)==1);
        REQUIRE(!seek.poll(true,1645,1650,0,0,false,false,8));
        // Same frame, stale wheel, future timestamp, non-Custom or no
        // wheel: neither the keyboard shortcuts nor the triggers may seek.
        REQUIRE(!seek.poll(true,1645,1660,255,0,false,false,8));
        REQUIRE(!seek.poll(true,1700,1820,0,255,false,false,8));
        REQUIRE(!seek.poll(true,1851,1850,0,0,true,false,8));
        REQUIRE(!seek.poll(false,1870,1880,0,255,true,false,8));
        REQUIRE(!seek.poll(true,0,1900,255,0,false,true,8));
        REQUIRE(!seek.poll(true,1910,1920,0,0,false,false,8));
        REQUIRE(seek.poll(true,1930,1940,0,0,true,false,8)==1);
        REQUIRE(seek.poll(true,1950,1960,0,0,false,true,8)==-1);
        REQUIRE(!seek.poll(false,0,2500,0,0,false,true,8));
        REQUIRE(!seek.poll(true,2510,2520,0,0,false,true,8));
        REQUIRE(!seek.poll(true,2530,2540,0,0,false,false,8));
        REQUIRE(seek.poll(true,2550,2560,255,0,false,false,600)==-20);
        REQUIRE(seek.poll(true,2820,2830,0,255,false,false,20)==20);
        std::cout<<"PASS wheel seek: triggers, driving guard, repeat, closed/stale wheel, keys, prompts, Controls reset.\n";
        g_cfg.pad_wheel_next_track=0;g_pad_now=up;
        REQUIRE(!track_step(false,false,true,970,1000));
        g_pad_now=old_pad;g_pad_prev=old_prev;g_cfg=saved;
        std::cout<<"PASS wheel songs: Up/Down, held opener, single press, closed wheel, HUD, independent rebinding and Advanced reset.\n";
    }
    std::cout<<"PASS Controls split by device, Advanced sections, percentage meters, decimal entry, cache presets, immediate single/tab restore.\n";
    std::cout<<"PASS native radio: "<<expected<<" settings, "<<hidden<<" INI-only, 6 tabs; meters, choices, contextual drafts, pause-only access, tab-scoped reset, disabled prompts, files, links, direct rename, rebinding, HUD layout, PS/Xbox/key icons and fades; Backspace repeat, UTF-8 erase and editor keys\n";
    return check_pause_entry(nullptr);
}
