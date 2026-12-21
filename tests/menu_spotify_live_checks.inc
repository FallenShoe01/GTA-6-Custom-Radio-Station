static int check_spotify_live(const fs::path &root) {
    // These menu actions run against an idle engine only; no media controller, helper or capture starts.
    // The installed-app probe is stubbed so the checks run the same on every machine.
    auto apps_installed = [](int) { return true; };
    auto apps_missing = [](int) { return false; };
    fm::set_app_installed_probe(apps_installed);
    g_engine.stop();
    g_engine.start(&logf, {{L"Spotify", "", false, 1}}, {}, false, 35, 0);
    g_has_local = false;
    g_spotify_station = 0;
    g_apple_station = -1;
    g_user_paused = true;
    put(root/L"radio.ini", "spotify=1\r\nspotify_player=app\r\nspotify_launch=0\r\nforeign=keep\r\n");
    g_cfg = load_config((root/L"radio.ini").wstring());
    auto save = [](const char *key, const char *old, const char *next) {
        return save_option(*fm::menu::field(key), old, next);
    };
    {
        // A route toggle is stored now, while live settings keep the current audio route.
        const auto ini=(root/L"radio.ini").wstring();
        REQUIRE(g_cfg.game_sound && save("game_sound","1","0").empty());
        REQUIRE(g_cfg.game_sound && !load_config(ini).game_sound);
        REQUIRE(save("spotify_dialogue_volume","25","51").empty());
        REQUIRE(g_cfg.game_sound && g_cfg.spotify_dialogue_volume==51 && !load_config(ini).game_sound);
        REQUIRE(save("spotify_dialogue_volume","51","25").empty());
        REQUIRE(save("game_sound","0","1").empty() && load_config(ini).game_sound);
    }
    {
        REQUIRE(g_cfg.outside_range==35.f && g_cfg.outside_volume==0.7f);
        REQUIRE(save("outside_range","35","19").empty());
        REQUIRE(save("outside_volume","0.7","0.52").empty());
        REQUIRE(g_cfg.outside_range==19.f && g_cfg.outside_volume==0.52f);
        const auto saved=load_config((root/L"radio.ini").wstring());
        REQUIRE(saved.outside_range==19.f && saved.outside_volume==0.52f);
        REQUIRE(save("outside_range","19","35").empty());
        REQUIRE(save("outside_volume","0.52","0.7").empty());
        REQUIRE(g_cfg.outside_range==35.f && g_cfg.outside_volume==0.7f);
    }
    REQUIRE(g_cfg.spotify_dialogue_volume==25);
    REQUIRE(save("spotify_dialogue_volume","25","45").empty());
    REQUIRE(g_cfg.spotify_dialogue_volume==45 && g_cfg.spotify && g_user_paused);
    REQUIRE(load_config((root/L"radio.ini").wstring()).spotify_dialogue_volume==45);
    REQUIRE(save("spotify_dialogue_volume","45","25").empty());
    {
        const auto verify=[&](const auto &cfg,bool changed){
            return cfg.spotify_call_volume==(changed?45:15) && cfg.spotify_cutscene_volume==(changed?35:20) &&
                   cfg.spotify_fade_ms==(changed?180:120) && cfg.spotify_hold_ms==(changed?500:600) &&
                   cfg.spotify_recovery_ms==(changed?1200:900) && cfg.spotify_car_memory==!changed &&
                   cfg.spotify_follow_game_radio==changed &&
                   cfg.spotify_double_tap==!changed && cfg.spotify_door_muffle==(changed?65:35);
        };
        REQUIRE(verify(g_cfg,false));
        REQUIRE(g_cfg.spotify_parked_seconds==0);
        REQUIRE(save("spotify_parked_seconds","0","60").empty() && g_cfg.spotify_parked_seconds==60);
        REQUIRE(load_config((root/L"radio.ini").wstring()).spotify_parked_seconds==60);
        REQUIRE(save("spotify_parked_seconds","60","0").empty() && g_cfg.spotify_parked_seconds==0);
        struct Option {const char *key,*value;};
        const Option edits[]={{"spotify_call_volume","45"},{"spotify_cutscene_volume","35"},{"spotify_fade_ms","180"},
                              {"spotify_hold_ms","500"},{"spotify_recovery_ms","1200"},{"spotify_car_memory","0"},
                              {"spotify_follow_game_radio","1"},{"spotify_double_tap","0"},{"spotify_door_muffle","65"}};
        for(const auto &edit:edits)REQUIRE(save(edit.key,fm::menu::field(edit.key)->def.c_str(),edit.value).empty());
        REQUIRE(verify(g_cfg,true) && g_cfg.spotify && g_user_paused);
        REQUIRE(verify(load_config((root/L"radio.ini").wstring()),true));
        for(const auto &edit:edits)REQUIRE(save(edit.key,edit.value,fm::menu::field(edit.key)->def.c_str()).empty());
        REQUIRE(verify(g_cfg,false) && g_cfg.spotify && g_user_paused);
    }
    std::cout << "PASS Spotify dialogue live change and persistence.\n";
    REQUIRE(save("spotify","1","0").empty());
    REQUIRE(!g_cfg.spotify && g_engine.visible_count()==1 && g_engine.station_off(0));
    REQUIRE(g_has_local && g_engine.station_count()==2 && g_engine.station_index()==1);
    REQUIRE(g_engine.station_name(1)==L"Local Music" && g_saved_source=="Local Music" && g_user_paused);
    fm::set_app_installed_probe(apps_missing);
    REQUIRE(save("spotify","0","1")=="Spotify is not installed, so its source stays hidden." && !g_cfg.spotify);
    fm::set_app_installed_probe(apps_installed);
    for (int i=0;i<3;++i) {
        REQUIRE(save("spotify","0","1").empty());
        REQUIRE(g_spotify_station==0 && g_engine.station_count()==2 && !g_engine.station_off(0) && g_engine.station_index()==1);
        REQUIRE(save("spotify","1","0").empty());
    }
    REQUIRE(save("spotify_player","app","browser").empty());
    REQUIRE(save("spotify_launch","0","1").empty());
    REQUIRE(g_cfg.spotify_player=="browser" && g_cfg.spotify_launch && get(root/L"radio.ini").find("foreign=keep")!=std::string::npos);

    g_engine.stop();
    g_engine.start(&logf, {{L"Local Music",""}, {L"Spotify","plex:spotify",true}}, {}, false, 35, 0);
    g_has_local = true;
    g_spotify_station = -1;
    REQUIRE(save("spotify","0","1").empty());
    REQUIRE(g_spotify_station==2 && g_engine.visible_count()==3); // don't adopt a same-name Plex slot
    REQUIRE(save("spotify","1","0").empty() && !g_engine.station_off(1));
    // TIDAL applies live the same way: the toggle updates the config, adds and removes its own
    // station, and keeps the slot across repeated edits.
    REQUIRE(save("tidal","1","0").empty() && !g_cfg.tidal);
    REQUIRE(save("tidal","0","1").empty() && g_tidal_station==3 && g_cfg.tidal);
    REQUIRE(save("tidal","1","0").empty() && g_tidal_station==3 && g_engine.station_off(3));
    g_engine.stop();
    std::vector<fm::Station> crowded(fm::RadioEngine::kMaxLibraryStations,{L"Library","plex:x",true});
    crowded[0]={L"Local Music",""};
    g_engine.start(&logf,std::move(crowded),{},false,35,0);
    g_has_local=true; g_spotify_station=-1; g_apple_station=-1; g_tidal_station=-1;
    REQUIRE(!can_add_nonlocal_source());
    REQUIRE(save("spotify","0","1").empty() && g_cfg.spotify);
    REQUIRE(g_spotify_station==fm::RadioEngine::kMaxLibraryStations && !can_add_nonlocal_source());
    REQUIRE(save("apple_music","0","1").empty() && g_cfg.apple_music);
    REQUIRE(g_apple_station==fm::RadioEngine::kMaxLibraryStations+1 && !can_add_nonlocal_source());
    REQUIRE(save("apple_music_player","auto","window").empty() && g_cfg.apple_music_player=="window");
    REQUIRE(save("apple_music_launch","1","0").empty() && !g_cfg.apple_music_launch);
    REQUIRE(save("apple_music","1","0").empty() && g_engine.station_off(g_apple_station));
    REQUIRE(save("spotify","1","0").empty() && g_engine.visible_count()==fm::RadioEngine::kMaxLibraryStations);
    g_tidal_station=-1; // the crowded engine replaced the earlier one
    // TIDAL has a slot of its own too, so a full library still leaves room for it.
    REQUIRE(save("tidal","0","1").empty() && g_cfg.tidal && g_tidal_station==fm::RadioEngine::kMaxLibraryStations+2);
    fm::SpotifySelection selection;
    selection.preferences("app",false);
    auto a=selection.select(1);
    REQUIRE(fm::SpotifySelection::player(a)=="app" && !fm::SpotifySelection::launch(a));
    selection.preferences("browser",true);
    REQUIRE(selection.select(1)==a); // the existing session and its launch decision stay put
    selection.select(0);
    auto b=selection.select(1);
    REQUIRE(b!=a && fm::SpotifySelection::player(b)=="browser" && fm::SpotifySelection::launch(b));
    selection.apple_preferences("window",false);
    auto c=selection.select(2);
    REQUIRE(fm::SpotifySelection::target(c)==2 && fm::SpotifySelection::player(c)=="window" && !fm::SpotifySelection::launch(c));
    std::cout << "PASS: Spotify, Apple Music and TIDAL toggles, stable slots, fallback, capacity, installed-app gating, and next-selection preferences (offline).\n";
    return 0;
}
