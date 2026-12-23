// Game tick integration. All UI, persistence and source mutations are serialized on the tick.
std::string key_label(int vk) {
    if (!vk)
        return "Off";
    if (auto name=fm::menu::key_name(vk); !name.empty()) return name;
    char s[10];
    std::snprintf(s, sizeof s, "0x%02X", vk);
    return s;
}
// The live levels change immediately. g_cfg retains the last saved values for
// the same optimistic file check used by Settings. Only the tick owns this queue.
static constexpr const char* outside_edit="Changed outside the menu. Close and reopen.";
struct VolumeSaves {
    struct Pending {
        uint64_t due=0;
        unsigned failures=0;
    } custom, builtin;
    uint64_t station_due=0;   // a station of your own's volume to save (D2)
    int station_ix=-1;
    int station_member=-1;    // the station in it that played, when it is a group
    int station_level=0;
    int adjust(bool is_custom, int delta, uint64_t now){
        // One of your stations plays in your car: the volume is that station's (kept in its station.ini).
        if(is_custom && x_here() && g_cur_x>=0 && g_xeng[g_cur_x]){
            auto& e=*g_xeng[g_cur_x];
            const int member=group_member(g_cur_x);
            const int before=e.volume();
            if(member>=0)e.set_source_volume(g_extras[g_cur_x].members[member].source,std::clamp(before+delta,0,100));
            else e.change_volume(delta);
            const int level=e.volume();
            if(level!=before){
                if(station_due && (station_ix!=g_cur_x || station_member!=member))flush(now,true);
                station_ix=g_cur_x;station_member=member;station_level=level;station_due=now+550;
                logf("custom-radio: %s volume %d",(member>=0?g_extras[g_cur_x].members[member].name:g_extras[g_cur_x].name).c_str(),level);
            }
            return level;
        }
        const int before=is_custom?g_engine.volume():g_game_vol;
        if(is_custom)g_engine.change_volume(delta);
        else g_game_vol=std::clamp(g_game_vol+delta,0,100);
        const int level=is_custom?g_engine.volume():g_game_vol;
        if(level!=before){
            auto& pending=is_custom?custom:builtin;
            pending={};
            if(level!=(is_custom?g_cfg.volume:g_cfg.game_radio_volume))pending.due=now+550;
            logf("custom-radio: %s volume %d",is_custom?"Custom":"built-in",level);
        }
        return level;
    }
    void flush(uint64_t now,bool force=false);
};
static VolumeSaves volume_saves;

// The file, live config and menu all use the same committed snapshot.
static void apply_live_option(const fm::menu::Field& f) {
    if (g_game_sound && (f.key=="world_genre" || f.key=="world_share")) {
        const char *genre=g_cfg.world_genre.c_str();
        if (f.key=="world_genre") {
            fm::wheel_set_world_genre(genre);
            fm::wheel_keep_genre(&logf);
        }
        fm::world_mix_set_policy(&logf,genre,g_cfg.world_share,g_cfg.wheel_mode);
    }
    if (f.key=="place_music" || f.key=="place_keep")
        fm::world_mix_set_place_music(&logf,g_game_sound && g_cfg.wheel_mode && g_cfg.place_music,g_cfg.place_keep);
    if (f.key=="club_lights") fm::real_station_set_beat(g_cfg.club_lights);
    if ((f.key=="station_name" || f.key=="song_lines") && g_cfg.wheel_mode && g_cfg.custom_text && fm::text_hook_ready()) {
        const auto np=g_engine.now_playing();
        if (f.key=="station_name") fm::text_hook_set(g_cfg.show_song ? wheel_label(np) : g_cfg.station_name);
        else fm::text_hook_set_song(g_cfg.song_lines ? cut_text(np.title) : "",g_cfg.song_lines ? cut_text(np.artist) : "");
    }
    if (f.key=="level_songs" || f.key=="level_mode" || f.key=="level_target")
        fm::level_configure({g_cfg.level_songs,g_cfg.level_target,g_cfg.level_album});
    if (f.key=="youtube_cache_mb") fm::yt_set_cache_limit(g_cfg.yt_cache_mb);
    if (f.key=="youtube_cache_mb" || f.key.starts_with("youtube_preload"))
        fm::yt_set_preload(g_cfg.yt_preload,g_cfg.yt_preload_songs,g_cfg.yt_preload_mb);
    apply_spotify_option(f.key);
    if (f.key == "wheel_text" || f.key == "song_max_chars")
        g_song_seq = ~0u;
    if (f.key == "volume") {
        volume_saves.custom={};
        g_engine.change_volume(g_cfg.volume - g_engine.volume());
        for (size_t i = 0; i < g_extras.size(); ++i)
            if (g_xeng[i] && g_extras[i].volume < 0) g_xeng[i]->set_volume(g_cfg.volume);
    }
    if (f.key == "now_playing" && g_cfg.now_playing == 0) {
        g_np.clear();
    }
    if (f.key == "shuffle") {
        g_engine.set_shuffle(g_cfg.shuffle);
        for (size_t i = 0; i < g_extras.size(); ++i)   // stations without their own setting follow Custom's
            if (g_xeng[i] && g_extras[i].shuffle < 0 && !g_extras[i].streaming) g_xeng[i]->set_shuffle(g_cfg.shuffle);
    }
    if (f.key == "repeat_count")
        g_engine.set_repeat_count(g_cfg.repeat_count);
    if (f.key == "radio_clock")
        g_engine.set_radio_clock(g_cfg.radio_clock);
    if (f.key == "game_radio_volume") {
        volume_saves.builtin={};
        g_game_vol = g_cfg.game_radio_volume;
    }
    if (f.key == "music_boost")
        fm::game_feed_set_boost_db(g_cfg.music_boost);
    if (f.key == "spotify_boost")
        fm::spotcap_set_boost_db(g_cfg.spotify_boost);
    if (f.key == "apple_music_boost")
        fm::spotcap_set_apple_boost_db(g_cfg.apple_music_boost);
}
static std::string save_options(const std::vector<fm::menu::SettingEdit>& edits) {
    if (edits.empty()) return {};
    const auto path = g_dir + L"\\radio.ini";
    std::string text, err;
    if (!fm::menu::read_file(path,text)) return "Could not load your radio settings.";
    const auto current = fm::menu::values(text);
    // The preset after this save: a batch that also sets Controls preset uses its new value.
    auto preset_value=current.count("controls_preset")?current.at("controls_preset"):std::string{};
    for(const auto& edit:edits) if(edit.field->key=="controls_preset") preset_value=edit.after;
    const auto* preset=fm::menu::controls_preset(preset_value);
    auto next=text;
    for(const auto& edit:edits){
        const auto& f=*edit.field;
        if(f.tier==fm::menu::Tier::ini) return "This setting is managed in radio.ini.";
        if(preset && fm::menu::preset_binding(f.key))
            return "Controls come from the "+preset->name+" preset. Set Controls preset to Custom to change them.";
        if(!fm::menu::valid(f,edit.after)) return "Invalid setting.";
        const auto it=current.find(f.key);
        const auto& actual=it==current.end()?f.def:it->second;
        if(actual!=edit.before){
            // The volume queue holds integers, while an INI may spell 90 as 090.
            // Still reject malformed tokens and genuine concurrent changes.
            if((f.key!="volume" && f.key!="game_radio_volume") ||
               !fm::menu::valid(f,actual) || !fm::menu::valid(f,edit.before) ||
               std::atoi(actual.c_str())!=std::atoi(edit.before.c_str()))return outside_edit;
        }
        if(auto failure=preflight_spotify_option(f.key,edit.after); !failure.empty()) return failure;
        next=fm::menu::edited(next,f.key,edit.after);
    }
    // The preload size can't be more than the cache. Lowering the cache lowers it with it.
    bool preload_follows=false;
    {
        const auto after=fm::menu::values(next);
        auto number=[&](const char* key){
            const auto it=after.find(key);
            return std::atoi((it==after.end()?fm::menu::field(key)->def:it->second).c_str());
        };
        const int cache=number("youtube_cache_mb"),preload=number("youtube_preload_mb");
        bool sets_preload=false,sets_cache=false;
        for(const auto& edit:edits){
            sets_preload|=edit.field->key=="youtube_preload_mb";
            sets_cache|=edit.field->key=="youtube_cache_mb";
        }
        if(sets_preload && cache>0 && preload>cache)
            return "The preload can't be more than the cache size ("+std::to_string(cache)+" MiB).";
        const int lowest=int(fm::menu::field("youtube_preload_mb")->low);
        if(sets_cache && !sets_preload && cache>=lowest && preload>cache){
            next=fm::menu::edited(next,"youtube_preload_mb",std::to_string(cache));
            preload_follows=true;
        }
    }
    const Config c=parse_config(next);
    if(!fm::menu::replace_file(path,text,next,err))return err;
    // Do not activate unrelated startup-only or externally edited fields.
    for(const auto& edit:edits){
        // Only read at startup and by the Stations tab, which says what waits for a restart.
        if(edit.field->key=="separate_stations")g_cfg.separate_stations=c.separate_stations;
        if(edit.field->restart)continue;
        const auto& f=*edit.field;
#define LIVE(name, member) if(f.key==name) g_cfg.member=c.member;
#include "menu_live.inc"
#undef LIVE
    }
    if(preload_follows)g_cfg.yt_preload_mb=c.yt_preload_mb;
    for(const auto& edit:edits) if(!edit.field->restart)apply_live_option(*edit.field);
    bool level=false, restore=false;
    for (const auto& edit:edits) if (edit.before!=edit.after) {
        const auto& key=edit.field->key;
        level |= key=="soloist_volume_mode" || key=="soloist_game_volume";
        restore |= key=="soloist_restore_volume";
    }
    if (level || restore) notify_soloist(level);
    return {};
}
std::string save_option(const fm::menu::Field &f, const std::string &expected, const std::string &value) {
    return save_options({{&f,expected,value}});
}
std::string clipboard_text() {
    if (!OpenClipboard(nullptr)) return {};
    std::string out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t *data = static_cast<const wchar_t *>(GlobalLock(h))) {
            const auto len = (std::min)(GlobalSize(h) / sizeof(*data), size_t{32768});
            const wchar_t *end = std::find(data, data + len, L'\0');
            if (end != data + len) out = narrow(std::wstring(data, end));
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

static std::wstring menu_youtube_file() {
    return (g_data_dir.empty() ? g_dir : g_data_dir) + L"\\youtube.txt";
}

struct MenuYouTubeLinks {
    std::wstring path;
    unsigned long long file_version = 0;
    std::vector<fm::Station> list;
    bool dirty = true;
    unsigned long long retry_at = 0;

    const std::vector<fm::Station> &load() {
        auto next = menu_youtube_file();
        // Same change counter as the upstream watcher. A sharing failure is not an empty list.
        if (path != next) {
            path = std::move(next);
            list.clear();
            dirty = true;
            retry_at = 0;
        }
        const auto now = GetTickCount64();
        if ((dirty || file_version != g_yt_txt_time) && now >= retry_at) {
            bool loaded = false;
            auto current = load_youtube(path, &loaded);
            if (loaded) {
                list = std::move(current);
                file_version = g_yt_txt_time;
                dirty = false;
            } else {
                retry_at = now + 500;
            }
        }
        return list;
    }
};
static MenuYouTubeLinks g_menu_youtube;

// Write the file once. The same upstream watcher applies this and external edits to sources.
static void menu_youtube_changed() {
    g_menu_youtube.dirty = true;
    g_menu_youtube.retry_at = 0;
    g_yt_txt_check = 0;
    g_yt_txt_time = 0;
}

std::string add_youtube_link_from_menu(const std::string &copied) {
    const auto url = fm::menu::link_url(copied);
    if (url.size()>2048 || fm::menu::youtube_identity(url).empty())
        return "Copy a YouTube, YouTube Music or SoundCloud link first.";
    const auto path = menu_youtube_file();
    std::string before, err;
    if (!fm::menu::read_file(path, before))
        return "Could not load your YouTube links.";
    if (fm::menu::without_link(before, url) != before)
        return "That link is already saved.";
    if (!g_yt_station.count(youtube_key(url)) && !can_add_nonlocal_source())
        return "Source limit reached.\n\nRemove an unused source, restart the game and add the link again.";
    const char *eol = before.find('\n') == before.npos || before.find("\r\n") != before.npos ? "\r\n" : "\n";
    std::string next = before;
    if (!next.empty() && next.back() != '\n') next += eol;
    next += url + eol;
    if (!fm::menu::replace_file(path, before, next, err)) return err;
    menu_youtube_changed();
    if (g_started_separate && g_cfg.separate_stations)
        return "Link added. Checking it now.\n\nIt gets its own station after a restart.";
    return "Link added. Checking it now.";
}

template<class Queue>
std::string retry_youtube_link(const std::string &url,Queue queue) {
    const auto key=youtube_key(url);
    bool ok=false;
    const auto current=load_youtube(menu_youtube_file(),&ok);
    if (!ok) return "Could not load your YouTube links.";
    auto it=std::find_if(current.begin(),current.end(),[&](const auto &s){return youtube_key(s.url)==key;});
    if (it==current.end()) return "This link is no longer in your list.";
    if (youtube_status(key)!="Failed") return "Only failed links need to be retried.";
    if (!g_yt_station.count(key) && !can_add_nonlocal_source())
        return "Source limit reached.\n\nRemove an unused source and restart the game.";
    queue(*it);
    return "Checking the link again.";
}

// Coalesce holds, including the wheel's first 450 ms repeat delay. Before
// Settings reads its snapshot and on clean shutdown, drain both fields now.
void VolumeSaves::flush(uint64_t now,bool force){
    auto persist=[&](Pending& pending,const char* key,int saved,int live){
        if(!pending.due || (!force && now<pending.due))return;
        if(saved==live){pending={};return;}
        const auto err=save_option(*fm::menu::field(key),std::to_string(saved),std::to_string(live));
        if(err.empty())return; // save_option also clears a superseded queued edit.
        logf("custom-radio: %s not saved: %s",key,err.c_str());
        // Never keep trying over an external change, or while Settings owns the file.
        if(!force && err!=outside_edit && ++pending.failures<=2)
            pending.due=now+1500;
        else pending={};
    };
    persist(custom,"volume",g_cfg.volume,g_engine.volume());
    if(station_due && (force || now>=station_due)){
        if(station_ix>=0 && station_ix<(int)g_extras.size() && g_xeng[station_ix])
            station_set(station_member>=0?station_in_group(station_ix,station_member):station_on_wheel(station_ix),"volume",std::to_string(station_level));
        station_due=0;station_ix=station_member=-1;
    }
    persist(builtin,"game_radio_volume",g_cfg.game_radio_volume,g_game_vol);
}

#include "menu_local_files.inc"
// Use the runner's normal system-close command, just like Alt+F4 in the
// surface host. Only a second, explicitly confirmed menu action invokes it.
// This never terminates a process or sends input to the desktop.
static bool request_game_window_close(HWND game) {
    DWORD owner = 0;
    if (!game || !IsWindow(game) || GetAncestor(game,GA_ROOT)!=game || GetWindow(game,GW_OWNER) ||
        !GetWindowThreadProcessId(game,&owner) || owner != GetCurrentProcessId()) return false;
    return PostMessageW(game,WM_SYSCOMMAND,SC_CLOSE,0)!=FALSE;
}
static std::string confirmed_window_close() {
    static ULONGLONG pending_until=0;
    if (!g_engine_started || !g_cfg.exit_game_menu)
        return "Exit Game is unavailable.";
    if (GetTickCount64()<pending_until) return "Exit already requested.";
    HWND game=static_cast<HWND>(fm::overlay_game_window());
    if (!game || !IsWindowEnabled(game) || !IsWindowVisible(game) ||
        !request_game_window_close(game))
        return "Could not request exit. Return to the game and try again.";
    pending_until=GetTickCount64()+3000;
    return {};
}
void setup_radio_menu() {
    auto &a = g_menu.act;
    if(g_cfg.exit_game_menu) a.request_exit_game=confirmed_window_close;
    else a.request_exit_game={};
    a.load = [](auto &m) {
        volume_saves.flush(GetTickCount64(),true);
        std::string t;
        if (!fm::menu::read_file(g_dir + L"\\radio.ini", t))
            return false;
        m = fm::menu::values(t);
        // Show the bindings in effect, not lines a preset overrides.
        fm::menu::apply_controls_preset(m);
        return true;
    };
    a.save = save_option;
    a.save_batch = save_options;
    a.audio = [] {
        using fm::menu::AudioPath;
        if (g_game_sound) return AudioPath::game;
        if (g_game_sound_tries > 0) return AudioPath::starting;
        return g_cfg.wheel_mode && g_cfg.game_sound ? AudioPath::fallback : AudioPath::compatibility;
    };
    a.spotify_capture_failed = [] { return fm::spotcap_failed(1); };
    a.apple_capture_failed = [] { return fm::spotcap_failed(2); };
    a.xbox_prompts=xbox_names;
    a.pad_label=[](const std::string &value,int xbox){
        return xbox<0 ? pad_name(parse_pad(value)) : pad_name(parse_pad(value),xbox==1);
    };
    a.paste = clipboard_text;
    a.local_files=[] {return menu_local_files(g_dir);};
    a.stations=[] {return menu_stations();};
    a.stations_info=[] {return menu_stations_info();};
    a.station_open=[](int ix) {return menu_station_open(ix);};
    a.station_get=[](int ix) {return menu_station_get(ix);};
    a.station_set=[](int ix,const std::string &k,const std::string &v) {return menu_station_set(ix,k,v);};
    a.groups=[] {return menu_groups();};
    a.tap_targets=[] {return menu_tap_targets();};
    a.sources=[] {return menu_sources();};
    a.source_set=[](const std::string &id,bool on) {return menu_source_set(id,on);};
    a.group_new=[](const std::string &name) {return menu_group_new(name);};
    a.stations_folder=[]() -> std::string {
        const auto folder=g_dir+L"\\stations";
        CreateDirectoryW(folder.c_str(),nullptr);
        auto result=ShellExecuteW(nullptr,L"open",folder.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
        return (INT_PTR)result>32?"Opened your stations folder.":"Could not open the stations folder.";
    };
    a.prepare_local_move=[](const std::string &path) {return prepare_local_move(g_dir,path);};
    a.folder = []() -> std::string {
        auto folder = g_dir + L"\\music";
        DWORD attr = GetFileAttributesW(folder.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY))
            return "Music folder not found.";
        auto result = ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return (INT_PTR)result > 32 ? "Opened your music folder." : "Could not open the music folder.";
    };
    a.add = [] { return add_youtube_link_from_menu(clipboard_text()); };
    a.links = [] {
        std::vector<std::pair<std::string, std::string>> result;
        for (const auto &s : g_menu_youtube.load()) {
            std::string label = narrow(s.name);
            auto found = g_yt_station.find(youtube_key(s.url));
            const bool active = found != g_yt_station.end() && found->second >= 0 &&
                found->second < (int)g_engine.station_count() && !g_engine.station_off(found->second);
            if (active) label = narrow(g_engine.station_name(found->second));
            if (label.empty()) label = s.url;
            // load_youtube reads youtube.txt only. Plex can use the same playback machinery but is not in this list.
            result.emplace_back(s.url, std::move(label));
        }
        return result;
    };
    a.link_status=[](const std::string &url){return youtube_status(youtube_key(url));};
    a.retry=[](const std::string &url){return retry_youtube_link(url,[](const fm::Station &s){queue_youtube_read(s,true);});};
    a.remove = [](const std::string &url) -> std::string {
        const auto path = menu_youtube_file();
        std::string before, err;
        if (!fm::menu::read_file(path, before))
            return "Could not load your YouTube links.";
        const auto normalized = fm::menu::link_url(url);
        if (normalized.empty()) return "This entry can be edited directly in youtube.txt.";
        auto next = fm::menu::without_link(before, normalized);
        if (next == before) return "This link has changed or was removed. Refresh the list.";
        if (!fm::menu::replace_file(path, before, next, err)) return err;
        menu_youtube_changed();
        return "Link removed. Downloaded music was kept.";
    };
}
#include "menu_native_input.inc"
