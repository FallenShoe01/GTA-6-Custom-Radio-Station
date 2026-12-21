// Included in menu_ui.cpp: share the model's formatting, units, defaults,
// field visibility, validation and exact numeric increments. No drawing here.
namespace fm::menu {
void NativePane::Library::load(Entries entries){
    cancel();
    const auto old=items.empty()?std::string{}:items[index].first;
    items=std::move(entries);
    index=std::clamp(index,0,std::max(0,int(items.size())-1));
    if(!old.empty()) for(int i=0;i<int(items.size());++i)
        if(items[i].first==old){index=i;break;}
}
// These two tabs are organized by where a control works, not by the INI
// field order. The layout must stay stable even if a dependency is off.
namespace {
constexpr int appearance_tab=4,controls_tab=5;
constexpr char wheel_section[]="Controller - Radio wheel";
constexpr char keyboard_section[]="Keyboard shortcuts";
constexpr char pad_section[]="Controller - Anytime";
constexpr char preset_section[]="Preset";
struct Placement {
    const char* key;
    int tab;
    const char* heading;
    const char* label;
    const char* wheel_key=nullptr;
};
constexpr Placement settings_order[]={
    {"controls_preset",controls_tab,preset_section,"Controls preset"},

    {"double_tap_custom",controls_tab,wheel_section,"Double-tap Right"},
    {"pad_wheel_next_track",controls_tab,wheel_section,"Next song"},
    {"pad_wheel_prev_track",controls_tab,wheel_section,"Previous song"},
    {"scrub_step_seconds",controls_tab,wheel_section,"Seek step (seconds)"},
    {"pad_wheel_source",controls_tab,wheel_section,"Next source"},
    {"pad_wheel_hold_next_source",controls_tab,wheel_section,"Next source (hold)"},
    {"pad_wheel_hold_prev_source",controls_tab,wheel_section,"Previous source (hold)"},
    {"source_hold_seconds",controls_tab,wheel_section,"Source hold (seconds)"},
    {"pad_wheel_pause",controls_tab,wheel_section,"Play / pause (hold)"},
    {"pause_hold_seconds",controls_tab,wheel_section,"Play / pause hold (seconds)"},
    {"pad_wheel_hold_repeat",controls_tab,wheel_section,"Repeat song (hold)"},
    {"repeat_hold_seconds",controls_tab,wheel_section,"Repeat hold (seconds)"},
    {"wheel_volume",controls_tab,wheel_section,"Wheel volume controls"},
    {"pad_wheel_vol_up",controls_tab,wheel_section,"Volume up"},
    {"pad_wheel_vol_down",controls_tab,wheel_section,"Volume down"},
    {"volume_step",controls_tab,wheel_section,"Volume step (%)"},

    {"key_pause",controls_tab,keyboard_section,"Play / pause"},
    {"key_next_track",controls_tab,keyboard_section,"Next song"},
    {"key_prev_track",controls_tab,keyboard_section,"Previous song"},
    {"key_next_source",controls_tab,keyboard_section,"Next source"},
    {"key_prev_source",controls_tab,keyboard_section,"Previous source"},
    {"key_vol_up",controls_tab,keyboard_section,"Volume up"},
    {"key_vol_down",controls_tab,keyboard_section,"Volume down"},
    {"key_scrub_fwd",controls_tab,keyboard_section,"Seek forward"},
    {"key_scrub_back",controls_tab,keyboard_section,"Rewind"},
    {"key_shuffle",controls_tab,keyboard_section,"Toggle shuffle"},
    {"key_repeat",controls_tab,keyboard_section,"Repeat song"},
    {"key_toggle",controls_tab,keyboard_section,"Toggle Custom Radio"},

    {"music_boost",advanced_tab,"Audio","Music boost"},
    {"level_mode",advanced_tab,"Audio","Loudness mode"},
    {"level_target",advanced_tab,"Audio","Target loudness"},
    {"now_playing_seconds",advanced_tab,"Playback","Now Playing time (ms)"},
    {"youtube_cache_mb",advanced_tab,"YouTube","Cache size (MiB)"},
    {"youtube_preload",advanced_tab,"YouTube","Preload"},
    {"youtube_preload_songs",advanced_tab,"YouTube","Preload songs"},
    {"youtube_preload_mb",advanced_tab,"YouTube","Preload size (MiB)"},
    {"spotify_player",advanced_tab,"Spotify","Player"},
    {"spotify_launch",advanced_tab,"Spotify","Open Spotify if closed"},
    {"spotify_boost",advanced_tab,"Spotify","Spotify boost"},
    {"soloist_prepare_early",advanced_tab,"Spotifast / Soloist","Prepare early"},
    {"soloist_volume_mode",advanced_tab,"Spotifast / Soloist","In-app mode"},
    {"soloist_game_volume",advanced_tab,"Spotifast / Soloist","In-app volume (%)"},
    {"soloist_restore_volume",advanced_tab,"Spotifast / Soloist","Restore on exit"},
    {"apple_music_player",advanced_tab,"Apple Music","Player"},
    {"apple_music_launch",advanced_tab,"Apple Music","Open Apple Music if closed"},
    {"apple_music_boost",advanced_tab,"Apple Music","Apple Music boost"},
    {"tidal_launch",advanced_tab,"TIDAL","Open TIDAL if closed"},

    {"pad_pause",advanced_tab,pad_section,"Play / pause"},
    {"pad_next_track",advanced_tab,pad_section,"Next song","pad_wheel_next_track"},
    {"pad_prev_track",advanced_tab,pad_section,"Previous song","pad_wheel_prev_track"},
    {"pad_next_source",advanced_tab,pad_section,"Next source","pad_wheel_source"},
    {"pad_prev_source",advanced_tab,pad_section,"Previous source"},
    {"pad_vol_up",advanced_tab,pad_section,"Volume up","pad_wheel_vol_up"},
    {"pad_vol_down",advanced_tab,pad_section,"Volume down","pad_wheel_vol_down"},
    {"pad_shuffle",advanced_tab,pad_section,"Toggle shuffle"},
    {"pad_repeat",advanced_tab,pad_section,"Repeat song"},
    {"pad_toggle",advanced_tab,pad_section,"Toggle Custom Radio"},
};
// The stock meter uses Value for the handle AND its integer readout.
// Negative minima split the fill at zero and displace the handle. Keep
// physical units in the label/editor and send only a percentage to the game.
bool audio_meter(const Field& f){
    return f.key=="music_boost" || f.key=="level_target" || f.key=="spotify_boost" || f.key=="apple_music_boost";
}
constexpr int full_scale=100;
// Wheel hold times move in tenths of a second; Now Playing time in milliseconds.
bool hold_time(const Field& f){
    return f.key=="pause_hold_seconds" || f.key=="repeat_hold_seconds" || f.key=="source_hold_seconds";
}
int slider_scale(const Field& f){return f.key=="outside_volume"?100:f.key=="now_playing_seconds"?1000:hold_time(f)?10:1;}
const Placement* placement(const Field& f){
    for(const auto& p:settings_order)if(f.key==p.key)return &p;
    return nullptr;
}
// Use keycap names on screen, not the tokens stored in the settings file.
std::string keycap(const Field& f,std::string name){
    if(f.kind!="key" || name.size()<2 || name=="Unassigned" || name.starts_with("0x"))return name;
    static constexpr std::pair<const char*,const char*> keys[]={
        {"PGUP","Page Up"},{"PGDN","Page Down"},{"NUMPLUS","Numpad +"},{"NUMMINUS","Numpad -"},
        {"CAPSLOCK","Caps Lock"},{"NUMLOCK","Num Lock"},{"SCROLLLOCK","Scroll Lock"},
        {"PRINTSCREEN","Print Screen"},{"LSHIFT","Left Shift"},{"RSHIFT","Right Shift"},
        {"LCTRL","Left Ctrl"},{"RCTRL","Right Ctrl"},{"LALT","Left Alt"},{"RALT","Right Alt"}
    };
    for(auto [token,label]:keys)if(name==token)return label;
    for(size_t i=1;i<name.size();++i)name[i]=char(std::tolower((unsigned char)name[i]));
    return name;
}
std::string control_name(const Field& f){
    const auto p=placement(f);
    return p?std::string(p->heading)+": "+p->label:f.label;
}
} // namespace
// Renaming a station of your own: edited like Station name, saved to the station's station.ini.
Field station_rename_field{"@station_name","Station name","Music sources","","text","",0,0,false,Tier::regular,
                           "Change the name shown on the radio wheel."};
// A new group, made from the Advanced tab: its name is also its folder's.
Field group_name_field{"@group_name","Group name","Music sources","","text","",0,0,false,Tier::regular,
                       "The group's name on the radio wheel. Its folder gets the same name."};
void NativePane::layout(){
    if(!pages[0].empty())return;
    for(const auto& p:settings_order){
        if(auto f=field(p.key); f && f->tier!=Tier::ini)pages[p.tab].push_back(f);
    }
    for(const auto& f:fields()){
        if(f.tier==Tier::ini || placement(f))continue;
        int t=advanced_tab;
        if(f.tier!=Tier::advanced){
            t=0;
            while(t<advanced_tab && groups[t]!=f.group)++t;
        }
        // Prompt style controls the wheel legend, not a key binding.
        if(f.key=="button_names")t=appearance_tab;
        pages[t].push_back(&f);
    }
}
void NativePane::seed(){layout();refresh();}
void NativePane::open(const Actions& a){
    close();
    menu.act=a;
    menu.open();
    layout();
    current_tab=-1;
    status_due=0;
    status.clear();
    load_stations();   // the Advanced tab's Groups
    refresh();
}
void NativePane::cancel(){
    files.cancel(); links.cancel();
    station_list=false;from_advanced=false;source_list=false;
    page=Page::root;focus_id.clear();return_id.clear();
    ++edit_token;
    menu.spec=nullptr;
    menu.draft.clear();
    if(menu.visible())menu.go(4);
    menu.message.clear();
    feedback.clear();
    picker=0;fine=false;review=false;
}
void NativePane::close(){
    menu.close();
    cancel();
    files.load({});links.load({});stations.load({});station_kinds.clear();station_volumes.clear();station_info.clear();
    station_start=0;
    rows.clear();
    current_tab=-1;
}
void NativePane::tab(unsigned t){
    if(!active() || t>=pages.size() || int(t)==current_tab)return;
    menu.flush_slider();
    cancel();
    current_tab=int(t);
    if(current_tab==stations_tab){   // a list, shown in place of the tab's own row (the switch, also the list's first)
        station_list=true;stations.load({});
        load_library();navigate(Page::library);
    }
    if(current_tab==advanced_tab)load_stations();   // a group renamed since
    refresh();
}
bool NativePane::open_exit_confirmation(){
    if(!active() || current_tab<0 || page!=Page::root || !menu.act.request_exit_game)return false;
    // The sidebar can open Settings on any tab. Keep the prompt, focus and
    // possible error feedback on the tab the game is actually displaying.
    auto from=std::string("game.exit");
    if(current_tab!=advanced_tab){
        auto tab_name=upper(std::string(stock::tabs[current_tab].title));
        const auto first=std::find_if(rows.begin(),rows.end(),[&](const NativeRow& r){return r.tab==tab_name;});
        if(first==rows.end())return false;
        from=first->id;
    }
    menu.flush_slider();
    cancel();
    return_id=std::move(from);
    navigate(Page::exit_confirm,"exit.cancel");
    refresh();
    return true;
}
// Use the same comparison for the prompt, native footer and actual write.
static bool differs_from_default(const Field& f,const std::string& value){
    if(value==f.def)return false;
    if(numeric(f) && valid(f,value))
        return std::strtod(value.c_str(),nullptr)!=std::strtod(f.def.c_str(),nullptr);
    if(shortcut(f) || f.kind=="choice" || f.kind=="color")return upper(value)!=upper(f.def);
    return true;
}
void NativePane::add(int t,const std::string& section,const std::string& id,
                     std::string label,std::string help,NativeRow::Kind kind,
                     int value,int max,bool enabled){
    if(!menu.loaded && active() && field(id))
        help="Could not load your settings. Close and reopen this menu.";
    const bool child=rows.size()>=roots;
    if(!child && id==feedback && !menu.message.empty())help=menu.message+"\n\n"+help;
    rows.push_back({id,upper(std::string(stock::tabs[t].title)),upper(section),std::move(label),
                    std::move(help),kind,value,std::max(1,max),enabled && active(),edit_token});
    auto& item=rows.back();
    if(child)item.flags|=NativeRow::child;
    if(id==focus_id)item.flags|=NativeRow::focus;
}
void NativePane::refresh(){
    rows.clear();
    roots=~0u;
    for(int t=0;t<=advanced_tab;++t){
        const auto begin=rows.size();
        bool modified=false;
        if(t==sources_tab){
            add(t,"Library","files.open","Local Files","Browse your songs, open the music folder or remove a song from your library.",NativeRow::action,0,1,true);
            add(t,"Library","links.open","YouTube Links","Add or remove YouTube and YouTube Music links, or retry a failed link.\n\n"+youtube_access,NativeRow::action,0,1,true);
            if(menu.act.sources)
                add(t,"Library","sources.open","Your sources",
                    "Turn each music source on or off: the music folder, each link, stream and playlist, and the apps.\n\n"
                    "Off: it isn't one of Custom's sources. With Multiple stations, it doesn't get a station of its own "
                    "(from the next time the game starts).",NativeRow::action,0,1,true);
        }
        if(t==advanced_tab){
            // Groups: several stations in one place on the radio wheel. Each opens its page (name, place, world radios).
            // These rows are the tab's own, which the game keeps for the whole session: their number must not change
            // while the game runs. It doesn't: groups are found when the game starts, and the menu is set up after.
            const int lines=int(station_kinds.size());
            for(int g=0;g<lines;++g){
                if(!group_line(g))continue;
                int members=0;
                while(g+1+members<lines && station_kinds[g+1+members]==4)++members;
                add(t,"Groups","grp."+std::to_string(g),stations.items[g].second+" ("+std::to_string(members)+(members==1?" station)":" stations)"),
                    stations.items[g].first,NativeRow::action,0,1,true);
            }
            add(t,"Groups","groups.new","New group...",
                "Type a name for the new group. Its folder is made in the stations folder.\n\nThen open each station you want in it "
                "(Stations tab), set Group to the new group, and restart the game.",
                NativeRow::action,0,1,true);
            add(t,"Groups","groups.how","How to make a group",
                "A group holds several stations in one place on the radio wheel. While it plays, the source button switches between them.\n\n"
                "In the menu: New group, then set Group on each station's page (Stations tab), and restart the game.\n\n"
                "By hand: in the stations folder, make a folder with an empty file called group.ini in it, move station folders "
                "into it, and restart the game.\n\nLogo: a logo.png in the group's folder, or else its first station's.\n"
                "Each station keeps its own name, volume and shuffle.\n\n"
                "Needs Multiple stations on (Stations tab). Select to open the stations folder.",
                NativeRow::action,0,1,true);
        }
        for(const auto f:pages[t]){
            auto p=placement(*f);
            auto section=p?std::string(p->heading):short_tab(f->group);
            if(f->key=="volume" || f->key=="game_radio_volume")section="Volume";
            if(spotify_vehicle_option(*f) || parking_option(*f))section="Spotify in cars";
            if(spotify_fade_level(*f) || spotify_timing(*f))section="Spotify fades";
            if(f->key=="button_names")section=short_tab(groups[appearance_tab]);
            auto label=p?std::string(p->label):f->label;
            if(f->key=="volume")label="Custom Radio";
            if(f->key=="game_radio_volume")label="Built-in stations";
            if(!label.empty())label[0]=(char)std::toupper((unsigned char)label[0]);
            const auto v=menu.numeric_value(*f);
            const auto display=keycap(*f,menu.display(*f,v));
            const bool enabled=menu.loaded && menu.show_field(*f,f->tier);
            // Keep the explanation, controls and default visually separate.
            const auto& key=f->key;
            auto value=[&](const char* id){return menu.setting(*field(id));};
            auto button=[&](const char* id){
                const auto& opt=*field(id);
                return menu.display(opt,menu.setting(opt));
            };
            std::string help=f->description;
            auto paragraph=[&](const std::string& text){
                if(!text.empty())help+="\n\n"+text;
            };
            const bool original_text=(key=="station_name" || key=="song_lines") && value("custom_text")=="0";
            if(enabled && !original_text)paragraph(f->note);
            if(key=="wheel_volume"){
                paragraph("Volume up: "+button("pad_wheel_vol_up")+
                    "\nVolume down: "+button("pad_wheel_vol_down")+
                    "\nStep: "+menu.numeric_value(*field("volume_step"))+"%");
            }else if(key=="scrub_step_seconds"){
                paragraph(menu.binding_xbox()?"RT: Fast-forward\nLT: Rewind":"R2: Fast-forward\nL2: Rewind");
            }else if(enabled && key=="world_genre"){
                paragraph("Applies the next time a station is chosen.");
            }else if(original_text){
                paragraph("Custom station text is off. The wheel will keep its original text.");
            }else if(enabled && shortcut(*f) && !key.starts_with("key_scrub_")){
                if(key.starts_with("pad_wheel_"))
                    paragraph("Assign the button only, not the one that opens the wheel.");
                else{
                    paragraph("Works without opening the wheel.");
                    if(p && p->wheel_key)help+="\nWheel shortcut: "+button(p->wheel_key);
                }
            }
            if(!enabled){
                if(shortcut(*f) && menu.preset_active() && preset_binding(key))
                    paragraph("Set Controls preset to Custom to change this.");
                else if(key.starts_with("pad_wheel_vol_") || key=="volume_step")
                    paragraph("Turn on \"Wheel volume controls\" first.");
                else if(key.starts_with("soloist_"))
                    paragraph(value("game_sound")!="1" || upper(value("mode"))!="WHEEL" ?
                        "Soloist needs wheel mode and game sound. Separate playback uses the standard player." :
                        value("spotify")!="1" || upper(value("spotify_player"))=="BROWSER" ?
                        "Enable Spotify, select Automatic or Desktop app, then restart the game." :
                        value("soloist_prepare_early")!="1" ?
                        "Enable Prepare early and restart the game." :
                        "Choose Limit or Fixed to manage the app volume.");
                else if(key=="level_target" || key=="level_mode")
                    paragraph("Turn on \"Even out song volume\" in Playback.");
                else if(key=="game_sound")
                    paragraph("Available in radio wheel mode.");
                else if(key.starts_with("spotify_") && value("spotify")!="1")
                    paragraph("Turn on Spotify in Sources.");
                else if(parking_option(*f) || spotify_fade_level(*f) || spotify_timing(*f) || spotify_vehicle_option(*f)){
                    if(menu.audio_path()==AudioPath::starting)
                        paragraph("Game audio is starting. Reopen Settings in a moment.");
                    else if(parking_option(*f) && value("play_outside_car")!="1")
                        paragraph("Turn on outside playback first.");
                    else if(value("spotify")!="1")
                        paragraph("Turn on Spotify in Sources.");
                    else if(upper(value("mode"))!="WHEEL")
                        paragraph("Available in radio wheel mode.");
                    else if(menu.audio_path()==AudioPath::game && upper(value("spotify_player"))=="BROWSER")
                        paragraph("Set Player to Automatic or Desktop app.");
                    else if(key=="spotify_parked_seconds")
                        paragraph("Turn off Follow car radio power and enable outside playback and Keep Spotify near parked car.");
                    else if(key=="spotify_double_tap")
                        paragraph("Turn on \"Keep Spotify near parked car\" first.");
                    else if(key=="spotify_door_muffle")
                        paragraph("Turn on outside playback first.");
                }
                else if(key.starts_with("spotify_") && upper(value("spotify_player"))=="BROWSER")
                    paragraph("Set Player to Automatic or Desktop app.");
                else if(key.starts_with("youtube_preload") && std::atoi(value("youtube_cache_mb").c_str())<=0)
                    paragraph("Turn on the cache first: set Cache size above 0.");
                else if(key=="youtube_preload_songs")
                    paragraph("Set Preload to Songs first.");
                else if(key=="youtube_preload_mb")
                    paragraph("Set Preload to Size first.");
                else if(key.starts_with("apple_music_") && value("apple_music")!="1")
                    paragraph("Turn on Apple Music in Sources.");
                else if(key.starts_with("apple_music_") && upper(value("apple_music_player"))=="BROWSER")
                    paragraph("Set Player to Automatic, Desktop app or App window.");
                else if(key=="key_toggle" || key=="pad_toggle")
                    paragraph("Custom Radio already plays when the car radio is off.");
                else if(menu.audio_path()!=AudioPath::game)
                    paragraph(menu.audio_path()==AudioPath::starting
                        ?"Game audio is starting. Reopen Settings in a moment."
                        :"Only available when music plays through the game.");
                else if(key=="world_share")
                    paragraph("Set the genre filter to Any taste first.");
                else if(key=="spotify_boost")
                    paragraph("The game could not get audio from the Spotify app.");
                else if(key=="apple_music_boost")
                    paragraph("The game could not get audio from the Apple Music app.");
            }
            int now=0,max=1,minimum=0,stride=1;
            auto kind=NativeRow::slider;
            if(f->kind=="bool"){
                now=v=="1";kind=NativeRow::toggle;
            }else if(f->kind=="choice"){
                kind=NativeRow::choice;
                auto choices=split(f->choices);
                max=int(choices.size())-1;
                for(int i=0;i<=max;++i)if(upper(v)==upper(choices[i]))now=i;
                label+=": "+display;
            }else if(numeric(*f)){
                const double x=std::strtod((valid(*f,v)?v:f->def).c_str(),nullptr);
                const bool duration=f->key=="now_playing_seconds";
                const int scale=slider_scale(*f);
                if(audio_meter(*f)){
                    max=full_scale;
                    auto position=[&](double val){
                        return std::clamp(int(std::round((val-f->low)*max/(f->high-f->low))),0,max);
                    };
                    now=position(x);
                    label+=std::string(": ")+(x>0?"+":"")+number(x)+unit(*f);
                    // The game shows a 0-100 scale next to the actual dB/LUFS value.
                    if(enabled)paragraph("Current: "+display+" ("+std::to_string(now)+"% on the slider)");
                    if(enabled && f->high>0 && x!=0)help+="\nNo boost: "+std::to_string(position(0))+"% (0 dB)";
                }else{
                    minimum=int(std::round(f->low*scale));
                    max=int(std::round(f->high*scale))-minimum;
                    now=std::clamp(int(std::round(x*scale))-minimum,0,max);
                    if(f->key=="spotify_parked_seconds")label+=" (seconds)";
                    else if(f->key=="outside_range")label+=" (m)";
                    else if(spotify_timing(*f))label+=" (ms)";
                    else if(!p && !unit(*f).empty())label+=" ("+unit(*f)+")";
                }
                if(cache_size(*f)){
                    // Give ordinary caches useful pointer travel. Expand for
                    // larger saved limits, never clip or rewrite an exact size.
                    const auto& saved=menu.setting(*f);
                    int previous=valid(*f,saved)?std::atoi(saved.c_str()):0;
                    max=std::min(max,std::max(ordinary_cache_mib,((std::max(now,previous)+1023)/1024)*1024));
                    stride=256;
                    if(auto warning=cache_warning(*f,v); !warning.empty())help=warning+"\n\n"+help;
                    if(enabled)paragraph("Select for presets or an exact size.");
                }else if(f->key=="youtube_preload_mb"){
                    // Never past the cache: the slider ends at the cache size.
                    const int cache=std::atoi(menu.setting(*field("youtube_cache_mb")).c_str());
                    max=std::clamp(std::min(cache,ordinary_cache_mib)-minimum,1,max);
                    now=std::min(now,max);
                    stride=50;
                    if(enabled)paragraph("Current: "+display+" of "+std::to_string(cache)+" MiB cache"
                        "\nSelect to enter an exact size.");
                }else if(f->key=="spotify_parked_seconds"){
                    stride=60;
                    if(enabled)paragraph("Current setting is "+display+". Select to enter exact seconds from 0 to 3600.");
                }else if(spotify_timing(*f)){
                    stride=int(step(*f));
                    if(enabled)paragraph("Select to enter an exact time in milliseconds.");
                }else if(hold_time(*f)){
                    stride=5;   // half a second
                    if(enabled)paragraph("Current: "+display+"\nSelect to enter a time in seconds.");
                }else if(duration){
                    stride=100;
                    if(enabled)paragraph("Current: "+display+"\nSelect to enter a time in seconds.");
                }else if(enabled && f->key!="outside_volume")help+="\nSelect to enter an exact value.";
                if(v!=menu.setting(*f) && menu.pending_slider!=f)
                    paragraph("The closest allowed value is shown. Your original setting has not changed.");
            }else{
                kind=NativeRow::action;
                label+=": "+display;
            }
            if(f->key=="controls_preset")paragraph("Restart the game after choosing a preset. Until then your current controls stay active.");
            else if(f->restart)paragraph("Restart the game for this change to take effect.");
            paragraph("Default: "+keycap(*f,menu.display(*f,f->def)));
            add(t,section,f->key,label,help,kind,now,max,enabled);
            if(menu.loaded && differs_from_default(*f,menu.pending_slider==f?menu.pending_value:menu.setting(*f))){
                modified=true;
                if(enabled)rows.back().flags|=NativeRow::reset;
            }
            // The parked volume slider covers each whole percent directly. The raw editor expects a fraction.
            if(numeric(*f) && f->key!="outside_volume")rows.back().flags|=NativeRow::exact;
            rows.back().minimum=minimum;
            rows.back().step=stride;
        }
        // Restore All belongs to the category, even when a library link is focused.
        if(modified)for(auto i=begin;i<rows.size();++i)rows[i].flags|=NativeRow::reset_all;
    }
    // Last root row keeps all existing indices stable. This action never resets settings.
    if(menu.act.request_exit_game)
        add(advanced_tab,"Game","game.exit","Exit Game",
            std::string("Exit the game after confirmation.\n\n")+exit_warning,
            NativeRow::action,0,1,true);
    roots=unsigned(rows.size());
    if(page!=Page::root && current_tab>=0)context_rows();
    if(roots<rows.size() && !menu.message.empty()){
        // What the last action did: on the row it was for, or the one in focus if that row is gone. While typing, on all.
        auto find=[&](const std::string& id){
            for(size_t i=roots;i<rows.size();++i)if(rows[i].id==id)return i;
            return rows.size();
        };
        size_t at=page==Page::value?rows.size():find(feedback);
        if(at==rows.size() && page!=Page::value)at=find(focus_id);
        for(size_t i=roots;i<rows.size();++i)
            if(at==rows.size() || i==at)rows[i].help=menu.message+"\n\n"+rows[i].help;
    }
}
void NativePane::action(std::string section,std::string id,std::string label,std::string help,bool enabled){
    add(current_tab,section,id,std::move(label),std::move(help),NativeRow::action,0,1,enabled);
}
void NativePane::navigate(Page next,std::string focus){
    page=next;focus_id=std::move(focus);++edit_token;
}
void NativePane::back(){
    if(station_list && page==Page::value){   // renaming a station: back to its page
        menu.spec=nullptr;menu.draft.clear();
        if(menu.visible())menu.go(4);
        navigate(Page::item,"st.name");
        return;
    }
    if(page==Page::world){navigate(Page::item,"st.world");return;}
    if(page==Page::remove){files.cancel();links.cancel();navigate(Page::item,"item.remove");}
    else if(page==Page::item){
        if(from_advanced){   // a group's page: back to the Advanced tab, on that group
            const auto id=return_id;
            cancel();load_stations();navigate(Page::root,id);
            return;
        }
        auto& lib=lib_now();
        if(station_list){
            load_library();   // a new name, or a change that waits for a restart
            const int at=lib.index;
            if(at>0 && at<int(station_kinds.size()) && station_kinds[at]==4){   // a station in a group: its group's page
                int g=at;
                while(g>0 && station_kinds[g]==4)--g;
                lib.index=g;
                navigate(Page::item,"entry."+std::to_string(at));
                return;
            }
        }
        navigate(Page::library,"entry."+std::to_string(lib.index));
    }else{
        auto id=return_id;
        cancel();navigate(Page::root,id);
    }
}
void NativePane::restore(const Field* f,std::string from){
    // A pending drag is superseded by a reset of that row/tab. Never write
    // its transient value first (especially when shrinking a disk cache).
    if(!f || menu.pending_slider==f)menu.pending_slider=nullptr;
    else menu.flush_slider();
    if(current_tab<0 || current_tab>advanced_tab)return;
    std::vector<SettingEdit> edits;
    // Under a preset the shortcut rows show the preset, not the file: reset the preset to
    // Custom and leave them. Your own shortcuts then reappear and can be reset in turn.
    const bool preset=menu.preset_active();
    for(const auto* entry:pages[current_tab]){
        if(preset && preset_binding(entry->key))continue;
        if((!f || entry==f) && differs_from_default(*entry,menu.setting(*entry)))
            edits.push_back({entry,menu.setting(*entry),entry->def});
    }
    std::string failure;
    if(!edits.empty()){
        failure=menu.act.save_batch ? menu.act.save_batch(edits) : "Settings unavailable.";
        if(failure.empty()){
            for(const auto& edit:edits){
                menu.data[edit.field->key]=edit.after;
                if(menu.failed_inline==edit.field){
                    menu.failed_inline=nullptr;
                    menu.inline_error.clear();
                }
            }
            for(const auto& edit:edits)menu.reload_after(*edit.field);
        }
    }
    cancel();navigate(Page::root,from);feedback=from;
    menu.message=!failure.empty()?"Could not restore defaults. "+failure:
        (f?"Default restored.":"Defaults restored for this tab.");
}
void NativePane::load_stations(){
    Entries entries;
    station_kinds.clear();station_volumes.clear();
    if(menu.act.stations)for(auto& s:menu.act.stations()){
        entries.emplace_back(std::move(s.details),std::move(s.name));
        station_kinds.push_back(s.kind);
        station_volumes.push_back(s.volume);
    }
    // Opened: the top of the list. Else the place in it is kept (it keeps its order until a restart).
    const bool opened=stations.items.empty();
    const int at=opened?0:stations.index;
    if(opened)station_start=0;
    stations.cancel();
    stations.items.clear();
    stations.load(std::move(entries));
    stations.index=std::clamp(at,0,std::max(0,int(stations.items.size())-1));
    station_info=menu.act.stations_info?menu.act.stations_info():std::map<std::string,std::string>{};
}
void NativePane::load_library(){
    if(source_list){
        source_items=menu.act.sources?menu.act.sources():std::vector<SourceRow>{};
        status.clear();status_due=0;
        return;
    }
    auto& lib=lib_now();
    lib.cancel();
    if(station_list){
        load_stations();
        status.clear();status_due=0;
        return;
    }
    if(youtube && menu.act.links)lib.load(menu.act.links());
    if(!youtube && menu.act.local_files)lib.load(menu.act.local_files());
    status.clear();status_due=0;
}
// Bound the number of live native widgets. Overflow is navigable in both directions.
static constexpr int library_window=128;
// The Stations page: the stations on the wheel in wheel order, a group as one row in its place (it opens a page with
// its stations, each with a page of its own), then what is not on the wheel (only when there is some). A group's own
// settings are in the Advanced tab. A station's page has the everyday settings first; what needs a restart is under a
// heading that says so.
bool NativePane::group_line(int at) const {
    return at>=0 && at+1<int(station_kinds.size()) && station_kinds[at]==1 && station_kinds[at+1]==4;
}
void NativePane::station_rows(){
    auto info=[&](const char* k){const auto it=station_info.find(k);return it==station_info.end()?std::string():it->second;};
    if(page==Page::library){
        // What waits for a restart is said in the heading: information, not a row to select.
        const int waiting=std::atoi(info("pending").c_str());
        const std::string top=waiting>0?"Restart the game to apply "+std::to_string(waiting)+(waiting==1?" change":" changes"):"Stations";
        const bool started=info("started")=="1";   // off: everything is on Custom, so there is nothing to list
        if(const Field* f=field("separate_stations")){
            const bool can=menu.loaded && menu.show_field(*f,f->tier);
            std::string help=std::string(f->description)+"\n\n"+f->note;
            if(!can)help+=menu.setting(*field("game_sound"))!="1"
                ?"\n\nNeeds music through the game's speakers: set game_sound=1 in radio.ini and restart the game."
                :"\n\nNeeds the radio wheel mode: set mode=wheel in radio.ini.";
            help+="\n\nRestart the game for this change to take effect. Turning it off keeps your folders and their settings, but songs that are only in the stations folder don't play.";
            if(waiting>0)help="Saved, and used the next time the game starts:\n"+info("changes")+"\n\n"+help;
            add(current_tab,top,"st.separate",f->label,help,NativeRow::toggle,menu.setting(*f)=="1",1,can);
        }
        // Custom on the radio wheel: live, so only while Multiple stations runs.
        if(const Field* f=field("show_custom"); f && started && menu.setting(*field("separate_stations"))=="1")
            add(current_tab,top,"st.custom",f->label,std::string(f->description)+"\n\n"+f->note,NativeRow::toggle,
                menu.setting(*f)!="0",1,menu.loaded);
        // Where double-tap D-pad Right goes: your previous station, or one of your stations on the wheel now.
        if(const Field* f=field("double_tap_station"); f && started && menu.setting(*field("separate_stations"))=="1"){
            tap_targets=menu.act.tap_targets?menu.act.tap_targets():std::vector<std::pair<std::string,std::string>>{};
            const std::string v=menu.setting(*f);
            int cur=0;
            for(int i=0;i<int(tap_targets.size());++i)if(upper(tap_targets[i].first)==upper(v))cur=i+1;
            add(current_tab,top,"st.tap",std::string(f->label)+": "+(cur?tap_targets[cur-1].second:std::string("Previous station")),
                std::string(f->description)+"\n\n"+f->note,NativeRow::choice,cur,int(tap_targets.size()),menu.loaded);
        }
        struct Line{std::string section,id,label,help;};
        std::vector<Line> shown;
        if(started){
            const int lines=int(station_kinds.size());
            auto with_volume=[&](int i){
                const auto& name=stations.items[i].second;
                return station_volumes[i]<0?name:name+" - "+std::to_string(station_volumes[i])+"%";
            };
            // The places left on the wheel, only when few are left.
            const int left=std::atoi(info("room").c_str())-std::atoi(info("used").c_str());
            const std::string on=left<=0?"On the radio wheel: full"
                :left<=5?"On the radio wheel: "+std::to_string(left)+(left==1?" place left":" places left"):"On the radio wheel";
            for(int i=0;i<lines;++i){
                const int kind=station_kinds[i];
                const std::string id="entry."+std::to_string(i);
                if(kind==0)shown.push_back({on,id,stations.items[i].second,stations.items[i].first});
                else if(kind==1 && group_line(i)){
                    int members=0;
                    while(i+1+members<lines && station_kinds[i+1+members]==4)++members;
                    shown.push_back({on,id,stations.items[i].second+" (group of "+std::to_string(members)+")",stations.items[i].first+
                        "\n\nSelect to see its stations. The group's own name, place and world radios: Advanced tab, Groups."});
                }
                else if(kind==1)shown.push_back({on,id,with_volume(i),stations.items[i].first});
            }
            for(int i=0;i<lines;++i)if(station_kinds[i]==2 || station_kinds[i]==3)
                shown.push_back({"Not on the radio wheel","entry."+std::to_string(i),stations.items[i].second,stations.items[i].first});
        }
        const int count=int(shown.size());
        const int start=count>library_window?std::clamp(station_start,0,(count-1)/library_window*library_window):0;
        const int end=std::min(count,start+library_window);
        if(start)action(shown[start].section,"prev","Previous stations","Go back to the previous part of the list.");
        for(int n=start;n<end;++n)action(shown[n].section,shown[n].id,shown[n].label,shown[n].help);
        if(end<count)action(shown[end-1].section,"next","More stations","Show the next part of the list.");        action("Folders","stations.folder","Open stations folder","Each folder in it is a station: put songs and a logo.png in it.\n\nNew folders show up after a restart"+std::string(started?".":", with Multiple stations on."));
        for(size_t i=roots;i<rows.size();++i)rows[i].flags|=NativeRow::top;
        return;
    }
    if(stations.items.empty())return;
    const auto& [details,listed]=stations.items[stations.index];
    const auto st=menu.act.station_get?menu.act.station_get(stations.index):std::map<std::string,std::string>{};
    auto get=[&](const char* k){const auto it=st.find(k);return it==st.end()?std::string():it->second;};
    const std::string title=st.empty()?listed:get("name");
    const int kind=std::atoi(get("kind").c_str());
    const std::string about=title+"\n\n"+details;
    action(page==Page::item && get("is_group")=="1"?"Group: "+title:title,"list",page==Page::world?(get("is_group")=="1"?"Return to "+title+" settings":"Return to station"):from_advanced?"Return to Advanced":kind==4?"Return to "+get("group"):"Return to list",about);
    if(page==Page::world){   // its place in the world: genre and chance (used at once)
        const Field* wg=field("world_genre");
        if(st.empty() || !wg)return;
        const auto choices=split(wg->choices);
        int cur=0;
        for(int i=0;i<int(choices.size());++i)if(upper(choices[i])==upper(get("world_genre")))cur=i+1;
        const std::string general=get("general_genre");
        add(current_tab,title,"st.world_genre","World genre: "+(cur?menu.display(*wg,choices[cur-1]):"Same as Custom ("+menu.display(*wg,general)+")"),
            "Choose which cars and places can play this station.\n\nSame as Custom: Custom's genre filter.\nAny taste: set the chance below.\nOff: only you can tune in.\nA genre: cars and places that like it may tune in.",
            NativeRow::choice,cur,int(choices.size()),true);
        const bool any_taste=upper(cur?choices[cur-1]:general)=="ANY";
        const int share=std::clamp(std::atoi(get("world_share").c_str()),-1,100);
        add(current_tab,title,"st.world_share",share<0?std::string("World chance: shared"):"World chance: "+std::to_string(share)+"%",
            any_taste?"How often cars and places choose this station.\n\nShared (far left): Custom Radio chance is shared by Custom and the stations without a chance of their own."
                     :"Only with the Any taste genre.",
            NativeRow::slider,share+1,101,any_taste);
        return;
    }
    if(st.empty())return;   // a note
    const bool group=get("is_group")=="1";
    if(group && !from_advanced){   // in the Stations tab: its stations, each with a page of its own
        const int lines=int(station_kinds.size());
        std::vector<int> members;
        for(int m=stations.index+1;m<lines && station_kinds[m]==4;++m)members.push_back(m);
        const int count=int(members.size());
        const int start=count>library_window?std::clamp(member_start,0,(count-1)/library_window*library_window):0;
        const int end=std::min(count,start+library_window);
        const std::string in="Stations in "+title;
        if(start)action(in,"prev","Previous stations","Go back to the previous part of the list.");
        for(int n=start;n<end;++n){
            const int m=members[n];
            const auto& name=stations.items[m].second;
            action(in,"entry."+std::to_string(m),station_volumes[m]<0?name:name+" - "+std::to_string(station_volumes[m])+"%",stations.items[m].first);
        }
        if(end<count)action(in,"next","More stations","Show the next part of the list.");
        return;
    }
    if(group){   // its stations are in the list, each with a page of its own
        const std::string own="Group: "+title;
        action(own,"st.name","Name: "+get("name"),"Change the group's name on the radio wheel.\n\nReopen the radio wheel to see it.");
        action(own,"st.world","World radios...","Choose which cars and places can play this group, and how often.");
        action(own,"st.open","Open folder",about);
    }
    if(!group && (kind==1 || kind==4)){
        action(title,"st.name","Name: "+get("name"),kind==4?"Change the station's name.":"Change the name shown on the radio wheel.\n\nReopen the radio wheel to see it.");
        const bool local=get("local")=="1",engine=get("has_engine")=="1";
        const int vol=std::clamp(std::atoi(get("volume").c_str()),0,100);
        add(current_tab,title,"st.volume","Volume: "+std::to_string(vol)+"%",engine?"Set this station's volume.\n\nThe volume keys change it too while the station plays in your car."
            :kind==4?"This station has no songs yet: put some in its folder and restart the game."
            :"This station plays Custom's music, at Custom's volume.",NativeRow::slider,vol,100,engine);
        rows.back().step=5;
        add(current_tab,title,"st.shuffle","Shuffle",local?"Play this station's songs in random order.\n\nStarts with the next song."
            :"Only for stations that play the songs in their folder.",NativeRow::toggle,get("shuffle")=="1",1,local);
    }
    // Its group: which one it is in (or will be after the next start), chosen from the group folders.
    auto group_row=[&](const std::string& section){
        station_groups=menu.act.groups?menu.act.groups():std::vector<std::pair<std::string,std::string>>{};
        const std::string to=get("group_to");
        const std::string now=to.empty()?get("group_at"):to=="-"?std::string():to;
        int cur=0;
        for(int i=0;i<int(station_groups.size());++i)if(upper(station_groups[i].first)==upper(now))cur=i+1;
        const bool any=!station_groups.empty();
        add(current_tab,section,"st.group","Group: "+(cur?station_groups[cur-1].second:std::string("None")),
            std::string("The group this station is in. None: a station on its own.\n\nA group takes one place on the radio "
                        "wheel; while it plays, the source button switches between its stations.\n\n")+
            (any?"Its folder moves the next time the game starts."
                :"No groups yet: make one in the Advanced tab (Groups, New group)."),
            NativeRow::choice,cur,int(station_groups.size()),any);
    };
    if(kind==4){
        group_row("After a restart");
        action("More","st.open","Open folder",about);
        return;
    }
    const std::string wheel="Radio wheel - after a restart";
    add(current_tab,wheel,"st.on_wheel","Show on the radio wheel","Off: not on the wheel and not played in the world. Its folder, music and settings are kept.\n\nTakes effect the next time the game starts.",
        NativeRow::toggle,get("on_wheel")=="1",1,true);
    {
        const int positions=std::max(1,std::atoi(get("positions").c_str()));
        const int pos=std::clamp(std::atoi(get("position").c_str()),0,positions);
        const std::string place=get("place");
        add(current_tab,wheel,"st.position",pos?"Position: "+std::to_string(pos):"Position: automatic"+(place!="0"?" (now "+place+")":std::string()),
            "Its place among your stations on the radio wheel: 1 is right after Custom.\n\nAutomatic: the next free place, by station number.\n\nTakes effect the next time the game starts.",
            NativeRow::slider,pos,positions,true);
    }
    if(group)return;
    if(kind==1)group_row(wheel);
    action("More","st.world","World radios...",std::string("Choose which cars and places can play this station, and how often.")+
        (kind==2 || kind==3?"\n\nOnly while it's on the radio wheel.":""));
    action("More","st.open","Open folder",about);
}
// Your sources: one switch per music source Custom has (Actions::sources).
void NativePane::source_rows(){
    const std::string title="Your sources";
    action(title,"list","Return to Music sources",
        "Each switch turns a music source on or off. Off: it isn't one of Custom's sources, and with Multiple stations it "
        "doesn't get a station of its own (from the next time the game starts). Its link, playlist or files are kept.");
    if(source_items.empty())action(title,"empty","No sources yet","Add songs, links, streams or a playlist first.",false);
    for(size_t i=0;i<source_items.size() && i<size_t(library_window);++i){
        const auto& s=source_items[i];
        add(current_tab,title,"src."+std::to_string(i),s.label,s.help,NativeRow::toggle,s.on?1:0,1,true);
    }
}
void NativePane::context_rows(){
    if(page==Page::value){draft_rows();return;}
    if(page==Page::exit_confirm){
        action("Exit Game?","exit.cancel","Cancel",exit_warning);
        action("Exit Game?","exit.confirm","Exit Game",exit_warning);
        return;
    }
    if(station_list){station_rows();return;}
    if(source_list){source_rows();return;}
    auto& lib=youtube?links:files;
    const std::string title=youtube?"YouTube links":"Local files";
    if(page==Page::library){
        if(youtube)action(title,"links.add","Add copied link","Copy a YouTube video or playlist link, then select this option to add it.\n\n"+youtube_access);
        else action(title,"files.folder","Open music folder","Add songs to this folder, then refresh the list.");
        action(title,"refresh","Refresh list",youtube?"Check for new or removed links.":"Check for new or removed songs.");
        const int total=int(lib.items.size());
        const int start=lib.index/library_window*library_window;
        if(!total)action(title,"empty",youtube?"No links yet":"No music found",youtube?"Copy a video or playlist link, then choose Add copied link.\n\n"+youtube_access:"Open the music folder to add songs, then refresh the list.",false);
        if(start)action(title,"prev",youtube?"Previous links":"Previous songs","Go back to the previous part of the list.");
        for(int i=start;i<std::min(total,start+library_window);++i){
            const auto& [key,name]=lib.items[i];
            action(title,"entry."+std::to_string(i),name.empty()?key:name,
                std::to_string(i+1)+" / "+std::to_string(total)+"\n\n"+key+(youtube?"\n\nSelect to check the link or remove it.":"\n\nSelect to manage this song."));
        }
        if(start+library_window<total)action(title,"next",youtube?"More links":"More songs","Show the next part of the list.");
        return;
    }
    if(lib.items.empty())return;
    const auto& [key,name]=lib.items[lib.index];
    auto info=name.empty() || name==key ? key : name+"\n"+key;
    if(youtube && page!=Page::remove){
        if(status=="Failed")info+="\n\nCould not play this link.\n\n"+youtube_access;
        else if(status=="No free slot")info+="\n\nSource limit reached. Remove an unused source and restart the game.";
        else if(!status.empty())info+=status=="Ready"?"\n\nReady to play.":"\n\nChecking link...";
    }
    if(page==Page::remove){
        const std::string warning=info+(youtube?"\n\nRemove this link? Music already saved on disk will stay there.":"\n\nMove this song to removed-music? To restore it, move it back to the music folder.");
        action("Confirm removal","no","Cancel",warning);
        action("Confirm removal","yes",youtube?"Remove link":"Move song",warning);
    }else{
        action(title,"list","Return to list",info);
        if(youtube)action(title,"links.retry","Retry link",info,status=="Failed");
        action(title,"item.remove",youtube?"Remove link...":"Remove song...",info);
    }
}
void NativePane::library_event(const std::string& id,int value){
    auto& lib=lib_now();
    auto& a=menu.act;
    if(id=="list" || id=="no"){back();return;}
    if(source_list){
        if(id.starts_with("src.") && a.source_set){
            const size_t i=std::stoul(id.substr(4));
            if(i<source_items.size())menu.message=a.source_set(source_items[i].id,value!=0);
            load_library();navigate(Page::library,id);
        }
        return;
    }
    if(station_list){
        if(id=="stations.folder" && a.stations_folder)menu.message=a.stations_folder();
        if(id=="prev" || id=="next"){
            int& from=page==Page::item?member_start:station_start;
            from=std::max(0,from+(id=="next"?library_window:-library_window));
            navigate(page,id=="next"?"prev":"next");
        }
        if(id=="st.separate"){
            if(const Field* f=field("separate_stations")){
                menu.write_inline(*f,value?"1":"0");
                if(menu.failed_inline!=f)menu.message.clear();   // saved: the heading says the rest
            }
            load_library();navigate(Page::library,id);   // the heading changes: a new page
        }
        if(id=="st.tap"){
            if(const Field* f=field("double_tap_station")){
                const std::string to=value>0 && value<=int(tap_targets.size())?tap_targets[value-1].first:std::string("previous");
                menu.write_inline(*f,to);
            }
            navigate(page,id);
        }
        if(id=="st.custom"){
            if(const Field* f=field("show_custom")){
                menu.write_inline(*f,value?"1":"0");
                if(menu.failed_inline!=f)menu.message=value?"Custom is back on the radio wheel.":"Custom is off the radio wheel.";
            }
            navigate(page,id);
        }
        if(id=="st.open"){
            if(a.station_open)menu.message=a.station_open(lib.index);
        }
        if(id=="st.world")navigate(Page::world,"list");
        if(id.starts_with("entry.")){
            if(page==Page::library)member_start=0;   // a group's page opens at its top
            lib.index=std::stoi(id.substr(6));
            navigate(Page::item,"list");
            return;
        }
        if((page==Page::item || page==Page::world) && a.station_get && a.station_set){
            if(id=="st.name"){
                auto st=a.station_get(lib.index);
                if(st.empty())return;
                station_rename_field.def=st["folder"];
                menu.data[station_rename_field.key]=st["name"];
                menu.start_edit(station_rename_field,4);
                menu.capture=false;
                navigate(Page::value,"save");
            }
            if(id=="st.shuffle")menu.message=a.station_set(lib.index,"shuffle",value?"1":"0");
            if(id=="st.on_wheel")menu.message=a.station_set(lib.index,"on_wheel",value?"1":"0");
            if(id=="st.world_genre"){
                if(const Field* wg=field("world_genre")){
                    const auto choices=split(wg->choices);
                    const std::string msg=a.station_set(lib.index,"world_genre",value>0 && value<=int(choices.size())?choices[value-1]:std::string());
                    if(!msg.empty())menu.message=msg;
                }
            }
            if(id=="st.world_share"){
                const std::string msg=a.station_set(lib.index,"world_share",std::to_string(std::max(0,value)-1));
                if(!msg.empty())menu.message=msg;
            }
            if(id=="st.group"){
                const std::string to=value>0 && value<=int(station_groups.size())?station_groups[value-1].first:std::string();
                menu.message=a.station_set(lib.index,"group",to);
            }
            if(id=="st.position")menu.message=a.station_set(lib.index,"position",std::to_string(std::max(0,value)));
            if(id=="st.volume")a.station_set(lib.index,"volume",std::to_string(std::clamp((value+2)/5*5,0,100)));
        }
        return;
    }
    if(id=="files.folder" && a.folder)menu.message=a.folder();
    if(id=="refresh" || id=="links.add"){
        if(id=="links.add" && a.add)menu.message=a.add();
        else menu.message="List refreshed.";
        load_library();
        navigate(Page::library,id);
    }
    if(id=="prev" || id=="next"){
        lib.index=(lib.index/library_window+(id=="next"?1:-1))*library_window;
        navigate(Page::library,"entry."+std::to_string(lib.index));
    }
    if(id.starts_with("entry.")){
        lib.index=std::stoi(id.substr(6)); // IDs are generated above, never filenames.
        status.clear();status_due=0;
        navigate(Page::item,"list");
    }
    if(lib.items.empty())return;
    auto key=lib.items[lib.index].first;
    if(id=="links.retry" && a.retry){menu.message=a.retry(key);status_due=0;}
    if(id=="item.remove"){
        if(!youtube && a.prepare_local_move)lib.move=a.prepare_local_move(key);
        if(youtube || lib.move)navigate(Page::remove,"no");
        else menu.message="This song is no longer available. Refresh the list.";
    }
    if(page==Page::remove && id=="yes"){
        auto move=std::move(lib.move);
        if(youtube && a.remove)menu.message=a.remove(key);
        else if(!youtube && move){
            menu.message=move();
            if(menu.message.empty())menu.message="Moved to removed-music.";
        }
        load_library();
        navigate(Page::library,lib.items.empty()?"refresh":"entry."+std::to_string(lib.index));
    }
}

void NativePane::select_edit(const Field& f){
    menu.flush_slider();
    cancel();return_id=f.key;
    menu.start_edit(f,4);
    if(cache_size(f))menu.go(5);
    menu.capture=false; // no input is consumed until Change is selected
    navigate(Page::value,shortcut(f)?"record":"save");
}
void NativePane::binding_rows(const Field& f){
    const bool pad=f.kind=="pad";
    const auto name=control_name(f);
    const auto current=keycap(f,menu.display(f,menu.original));
    const auto draft=keycap(f,menu.display(f,menu.draft));
    std::string detail="Current: "+current+"\nDefault: "+keycap(f,menu.display(f,f.def));
    if(menu.capturing()){
        detail=std::string(pad?"Release all buttons, then press and release the new button or combination.":
            "Release all keys, then press the new key.")+"\n\nPress Esc to cancel.\n\n"+detail;
        action(name,"listen",pad?"Press your buttons":"Press a key",detail);
    }else if(review){
        const bool clearing=menu.draft.empty();
        detail=(clearing?"Remove this shortcut?":"New: "+draft)+"\n"+detail;
        if(clearing)action(name,"cancel","Cancel",detail);
        action(name,"save",clearing?"Remove shortcut":"Save: "+draft,detail);
        if(!clearing){
            action(name,"record","Try again",detail);
            action(name,"cancel","Cancel",detail);
        }
    }else{
        detail=std::string(pad?"Choose a button or press several buttons together.":"Choose a new key for this action.")+"\n\n"+detail;
        action(name,"record",pad?"Change button":"Change key",detail);
        if(!menu.original.empty())action(name,"clear","Unassign",detail);
        action(name,"cancel","Cancel",detail);
    }
}
void NativePane::mark_input(){
    for(size_t i=roots;i<rows.size();++i){
        if(menu.capturing()){
            rows[i].flags|=NativeRow::recording;
            if(menu.spec->kind=="pad")rows[i].flags|=NativeRow::pad_capture;
        }
        if(typing())rows[i].flags|=NativeRow::typing;
    }
}
void NativePane::draft_rows(){
    const auto f=menu.spec;
    if(shortcut(*f)){binding_rows(*f);mark_input();return;}
    const std::string title=f->label;
    if(f->key=="station_name" || f->key==station_rename_field.key || f->key==group_name_field.key){
        const auto& name=menu.draft;
        const auto detail="Type a new name, paste one, or pick characters with Character and Insert character.\n\nEnter: Save\nEsc: Cancel\nBackspace: Delete a character\n\nNew name: "+
            (name.empty()?std::string("(empty)"):name)+"\nCurrent: "+menu.original+"\nDefault: "+f->def;
        action(title,"save",name.empty()?"Enter a name":"Save: "+name,detail);
        // A controller can't type: pick characters one at a time, as the number fields do.
        add(current_tab,title,"picker","Character: "+picker_label(picker),detail,
            NativeRow::choice,picker,backspace_key,true);
        action(title,"append","Insert character",detail);
        action(title,"paste","Paste name",detail);
        action(title,"clear","Clear",detail);
        action(title,"cancel","Cancel",detail);
        mark_input();
        return;
    }
    auto detail="Type a number or use the controls below.\n\nRange: "+number(f->low)+" to "+
        number(f->high)+unit(*f)+"\nNew value: "+(menu.draft.empty()?std::string("Not set"):menu.draft+unit(*f))+
        "\nDefault: "+menu.display(*f,f->def)+"\n\nEnter: Save\nEsc: Cancel";
    if(auto warning=cache_warning(*f,menu.draft); !warning.empty())detail=warning+"\n\n"+detail;
    action(title,"save",menu.draft.empty()?"Enter a number":"Save: "+menu.display(*f,menu.draft),detail);
    action(title,"cancel","Cancel",detail);
    if(cache_size(*f)){
        const int preset=cache_preset(menu.draft);
        add(current_tab,title,"preset",std::string("Preset: ")+cache_labels[preset],
            detail,NativeRow::choice,preset,int(std::size(cache_values)),true);
    }
    if(numeric(*f)){
        add(current_tab,title,"fine","Fine adjustment",detail+"\n\nStep: "+number(increment(*f,fine))+unit(*f),NativeRow::toggle,fine,1,true);
        action(title,"less","Decrease",detail);
        action(title,"more","Increase",detail);
    }
    add(current_tab,title,"picker","Character: "+picker_label(picker),detail,
        NativeRow::choice,picker,backspace_key,true);
    action(title,"append","Insert character",detail);
    action(title,"paste","Paste",detail);
    action(title,"clear","Clear",detail);
    action(title,"default","Restore default",detail,!menu.capturing() &&
           (differs_from_default(*f,menu.setting(*f)) || differs_from_default(*f,menu.draft)));
    mark_input();
}
void NativePane::draft_event(const std::string& id,int value){
    auto f=menu.spec;
    if(!f)return;
    if(id=="record"){
        menu.capture=true;menu.replace_input=true;review=false;
        navigate(Page::value,"listen");return;
    }
    if(id=="clear" && shortcut(*f)){
        menu.draft.clear();review=true;navigate(Page::value,"cancel");return;
    }
    if(id=="cancel"){back();return;}
    if(id=="default"){restore(f,f->key);return;}
    if(id=="preset" && cache_size(*f)){
        menu.draft=value<int(std::size(cache_values))?cache_values[value]:menu.original;
        menu.replace_input=true;
    }
    if(id=="picker"){picker=value;menu.capture=false;}
    if(id=="append"){
        menu.capture=false;
        if(picker==clear_key){menu.draft.clear();menu.replace_input=false;}
        else if(picker==backspace_key)menu.erase();
        else menu.type(std::string(1,alphabet[picker]));
    }
    if(id=="paste" && menu.act.paste){
        auto s=menu.act.paste();
        if(s.empty() || s.size()>1024 || s.find_first_of("\r\n")!=s.npos)menu.message="Copy one line of text first.";
        else{menu.draft=s;menu.capture=false;menu.replace_input=false;}
    }
    if(id=="clear"){menu.draft.clear();menu.capture=false;menu.replace_input=false;}
    if(id=="fine"){menu.fine=fine=value!=0;}
    if(id=="more" || id=="less")menu.adjust_number(id=="more"?1:-1);
    if(id=="save" && f->key==group_name_field.key){
        const auto msg=menu.act.group_new?menu.act.group_new(menu.draft):std::string("Settings unavailable.");
        if(!msg.starts_with("Made")){menu.message=msg;return;}   // refused: fix it here
        back();menu.message=msg;feedback="groups.new";
        return;
    }
    if(id=="save" && f->key==station_rename_field.key){
        const auto msg=menu.act.station_set?menu.act.station_set(stations.index,"name",menu.draft):std::string("Settings unavailable.");
        if(!msg.starts_with("Saved") && msg!="No changes."){menu.message=msg;return;}   // refused: fix it here
        back();menu.message=msg;feedback="st.name";
        return;
    }
    if(id=="save" && !menu.capture){
        menu.save();
        if(!menu.editing()){
            const auto msg=menu.message;
            back();menu.message=msg;
            feedback=f->key;
        }
    }
}

bool NativePane::command(unsigned event,unsigned ix,uint32_t token){
    if(!active() || current_tab<0 || token!=edit_token)return false;
    if(event==7){
        if(page==Page::root || tab_top())return false;
        menu.message.clear();
        if(page==Page::value && menu.capturing()){
            menu.capture=false;review=false;menu.draft=menu.original;navigate(Page::value,"record");
        }
        else back();
        refresh();return true;
    }
    if(page!=Page::root || !menu.loaded || ix>=roots)return false;
    const auto row=rows[ix];
    if(row.tab!=upper(std::string(stock::tabs[current_tab].title)))return false;
    const auto f=field(row.id);
    if(event==9 && (row.flags & NativeRow::reset_all)){
        restore(nullptr,row.id);
    }else if(event==8 && f && row.enabled && (row.flags & NativeRow::reset))restore(f,row.id);
    else if(event==6 && f && row.enabled && (row.flags & NativeRow::exact))select_edit(*f);
    else return false;
    refresh();return true;
}
bool NativePane::apply(unsigned ix,int value,uint32_t token){
    if(!active() || ix>=rows.size() || current_tab<0 || (ix<roots)!=(page==Page::root))return false;
    const auto row=rows[ix];
    const auto& id=row.id;
    if(row.tab!=upper(std::string(stock::tabs[current_tab].title)) ||
       !row.enabled || value<0 || value>row.maximum || row.token!=token ||
       (row.kind==NativeRow::action && value!=1))return false;
    const auto f=field(id);
    if(menu.pending_slider && menu.pending_slider!=f)menu.flush_slider();
    feedback=id; menu.message.clear();

    if(page==Page::exit_confirm){
        if(id!="exit.cancel" && id!="exit.confirm")return false;
        back(); // Retire the confirmation token before dispatching the request.
        feedback=focus_id;
        if(id=="exit.confirm")menu.message=confirmed_game_exit(menu.act);
    }else if(id=="game.exit")return open_exit_confirmation();
    else if(page==Page::value)draft_event(id,value);
    else if(page!=Page::root)library_event(id,value);
    else if(id.starts_with("grp.")){   // a group's page, in this tab
        const int g=std::stoi(id.substr(4));
        cancel();return_id=id;station_list=true;from_advanced=true;
        load_library();stations.index=std::clamp(g,0,std::max(0,int(stations.items.size())-1));
        navigate(Page::item,"list");
    }
    else if(id=="groups.new"){   // type the new group's name
        cancel();return_id=id;
        group_name_field.def.clear();
        menu.data[group_name_field.key].clear();
        menu.start_edit(group_name_field,4);
        menu.capture=false;
        navigate(Page::value,"save");
    }
    else if(id=="groups.how"){
        if(menu.act.stations_folder)menu.message=menu.act.stations_folder();
    }
    else if(id=="sources.open"){
        cancel();return_id=id;source_list=true;
        load_library();navigate(Page::library,source_items.empty()?"list":"src.0");
    }
    else if(id=="files.open" || id=="links.open"){
        cancel();return_id=id;youtube=id=="links.open";
        load_library();navigate(Page::library,youtube?"links.add":"files.folder");
    }else if(f && menu.loaded && menu.show_field(*f,f->tier)){
        if(row.kind==NativeRow::action)select_edit(*f);
        else {
            if(menu.editing())cancel();
            feedback=id;
            if(f->kind=="bool")menu.write_inline(*f,value?"1":"0");
            else if(f->kind=="choice")menu.write_inline(*f,split(f->choices)[value]);
            else if(numeric(*f)){
                const int offset=std::min(row.maximum,((value+row.step/2)/row.step)*row.step);
                const int raw=row.minimum+offset;
                menu.pending_slider=f;
                double result=raw;
                if(audio_meter(*f))result=f->low+(f->high-f->low)*offset/full_scale;
                else result/=slider_scale(*f);
                menu.pending_value=number(result);
                menu.slider_due=GetTickCount64()+190;
            }
        }
    }else return false;
    if(feedback.empty())feedback=id;
    refresh();
    return true;
}
bool NativePane::input(std::string text,bool erase,bool recorded){
    if(!active() || !menu.editing())return false;
    if(recorded && menu.capturing()){
        review=!text.empty() && valid(*menu.spec,text);
        menu.captured(text);menu.replace_input=false;
        if(review)menu.message.clear();
        else menu.message="That shortcut is not supported. Try another.";
        navigate(Page::value,review?"save":"record");
    }
    else if(typing()){if(erase)menu.erase();else menu.type_from_keyboard(text);}
    else return false;
    feedback=menu.spec->key;
    refresh();
    return true;
}
bool NativePane::update(uint64_t now){
    if(!active())return false;
    bool changed=false;
    if(menu.pending_slider && now>=menu.slider_due){
        feedback=menu.pending_slider->key;
        menu.flush_slider();
        changed=true;
    }
    if(page==Page::item && youtube && now>=status_due){
        status_due=now+750;
        auto next=links.items.empty() || !menu.act.link_status?"":menu.act.link_status(links.items[links.index].first);
        if(status!=next){status=next;changed=true;}
    }
    if(changed)refresh();
    return changed;
}
} // namespace fm::menu
