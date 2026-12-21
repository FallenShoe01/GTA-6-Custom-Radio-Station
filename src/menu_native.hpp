#pragma once
#include "menu_ui.hpp"
#include <array>
#include <cstdint>

namespace fm::menu {
struct NativeRow {
    enum Kind : unsigned { toggle, slider, action, choice };
    std::string id,tab,section,label,help;
    Kind kind;
    int current, maximum;
    bool enabled;
    uint32_t token;
    enum Flag : unsigned { reset=1, exact=2, child=4, focus=8, recording=16, typing=32, reset_all=64, pad_capture=256,
                          top=512 };   // the first page of a tab that is a list: Back leaves Settings
    unsigned flags=0;
    // The event index stays nonnegative. Native meters display minimum+index.
    int minimum=0, step=1;
};

// Tick-owned model. Native items retain an index for the entire session.
// Never insert, remove or reorder items in response to a value change.
class NativePane {
public:
    void open(const Actions&);
    void close();
    void tab(unsigned);
    bool open_exit_confirmation(); // From the pause sidebar or the Advanced tab.
    bool apply(unsigned row,int value,uint32_t token);
    // Native Accept, Back, Restore default and Restore all, respectively.
    bool command(unsigned event,unsigned row,uint32_t token);
    bool input(std::string text,bool erase=false,bool recorded=false);
    bool update(uint64_t now);
    bool active() const {return menu.visible();}
    std::string recording() const {return menu.capturing()?menu.capture_kind():"";}
    bool typing() const {return page==Page::value && menu.editing() && !menu.capturing() && menu.spec && menu.spec->kind!="pad" && menu.spec->kind!="key";}
    const auto& items() const {return rows;}
    void seed(); // Layout only, without loading a profile or opening any files.
private:
    Menu menu;
    using Entries=std::vector<std::pair<std::string,std::string>>;
    struct Library {
        Entries items;
        int index=0;
        LocalMove move;
        void cancel(){move={};}
        void load(Entries entries);
    } files,links,stations;
    std::vector<NativeRow> rows;
    std::array<std::vector<const Field*>,std::size(stock::tabs)> pages;   // one for each tab
    enum class Page { root, library, item, remove, value, world, exit_confirm };
    Page page=Page::root;
    bool youtube=false;
    bool station_list=false;   // the Stations page
    bool source_list=false;    // the Your sources page (Music sources tab)
    std::vector<SourceRow> source_items;
    void source_rows();
    std::vector<int> station_kinds;                    // each line's StationRow::kind
    std::map<std::string,std::string> station_info;    // Actions::stations_info, read with the list
    void station_rows();
    std::vector<int> station_volumes;                  // each line's StationRow::volume
    int station_start=0;    // the first row shown, when the list is too long for one go
    int member_start=0;     // the same on a group's page
    std::vector<std::pair<std::string,std::string>> station_groups;   // the Group row's choices (folder, name)
    std::vector<std::pair<std::string,std::string>> tap_targets;      // "Double-tap Right goes to" choices (hash, name)
    bool from_advanced=false;   // a group's page, opened from the Advanced tab: Back goes there
    void load_stations();       // the Stations list and what the Advanced tab's Groups show
    bool group_line(int line) const;   // a group: its stations' lines follow it
    bool tab_top() const {return station_list && page==Page::library;}   // the Stations tab itself
    Library& lib_now(){return station_list?stations:youtube?links:files;}
    std::string return_id,focus_id;
    unsigned roots=0;
    void navigate(Page,std::string focus={});
    void back();
    void restore(const Field*,std::string);
    void context_rows();
    void load_library();
    void library_event(const std::string&,int value=1);
    void draft_rows();
    void binding_rows(const Field&);
    void mark_input();
    void draft_event(const std::string&,int);
    void action(std::string,std::string,std::string,std::string,bool=true);
    uint32_t edit_token=1;
    uint64_t status_due=0;
    std::string status,feedback;
    int current_tab=-1;
    int picker=0;
    bool fine=false,review=false;
    void layout();
    void refresh();
    void cancel();
    void select_edit(const Field&);
    void add(int,const std::string&,const std::string&,std::string,std::string,
             NativeRow::Kind,int,int,bool);
};
} // namespace fm::menu
