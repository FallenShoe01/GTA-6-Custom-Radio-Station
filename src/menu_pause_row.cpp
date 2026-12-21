// Native pause entry and Settings host. Only game UI callbacks cross this bridge.
#include "menu_pause_row.hpp"
#include "menu_native.hpp"
#include "text_hook.hpp"
#include "wheel_probe.hpp"
#include <windows.h>
#include <MinHook.h>
#include <array>
#include <cstring>
#include <atomic>
#include <vector>
#include "menu_shared_pause.hpp"
#include "menu_vise_route.hpp"
#include "menu_vise_pause.hpp"

namespace fm::pause_row {
namespace {
struct Wire {
    const char *tab,*section,*label,*help;
    unsigned kind;
    int current,maximum;
    unsigned availability,token,flags; // 0 locked, 1 enabled, 2 hidden
    int minimum,step;
};
struct Event { unsigned kind,row; int value; unsigned token; };
static_assert(sizeof(Wire)==64 && sizeof(Event)==16);
extern "C" {
    bool cr_publish(const Wire*,size_t);
    bool cr_install(uintptr_t,bool,bool);
    void cr_request_settings();
    bool cr_exit_sidebar_supported();
    void cr_set_exit_sidebar(bool registered);
    bool cr_sidebar_can_select(bool exit_row);
    void cr_cancel_sidebar_return();
    bool cr_settings_input(void*);
    bool cr_uses_dictionary();
    bool cr_active();
    bool cr_shared_ui();
    bool cr_sidebar_failed();
    bool cr_poll(Event*);
    void cr_shutdown();
}
std::atomic<LogFn> report{};
std::array<void*,5> callbacks{};
unsigned count=0;
// A callback MinHook can't take, placed with a direct jump instead (issue #93). MinHook needs free memory within
// 1 GB of the game's code; on runners that fill that space (Larpcity 1.4) it refuses. These need memory anywhere.
struct DirectHook { uint8_t* target=nullptr; uint8_t saved[32]{}; size_t len=0; void* detour=nullptr; bool on=false; };
std::array<DirectHook,5> direct{};
void write_code(uint8_t* at,const uint8_t* bytes,size_t len){
    DWORD old=0,tmp=0;
    if(!VirtualProtect(at,len,PAGE_EXECUTE_READWRITE,&old))return;
    memcpy(at,bytes,len);
    FlushInstructionCache(GetCurrentProcess(),at,len);
    VirtualProtect(at,len,old,&tmp);
}
// jmp [rip+0] / abs64 (14 bytes, nothing clobbered), or mov rax,imm64 / jmp rax (12 bytes; rax is free at a
// function's first instruction) where the entry is shorter.
size_t put_jump(uint8_t* p,size_t room,uintptr_t to){
    if(room>=14){
        const uint8_t j[6]={0xFF,0x25,0,0,0,0};
        memcpy(p,j,6);memcpy(p+6,&to,8);
        return 14;
    }
    p[0]=0x48;p[1]=0xB8;memcpy(p+2,&to,8);p[10]=0xFF;p[11]=0xE0;
    return 12;
}
bool enable_direct(DirectHook& h){
    uint8_t patch[32];
    memset(patch,0x90,sizeof patch);
    put_jump(patch,h.len,reinterpret_cast<uintptr_t>(h.detour));
    write_code(h.target,patch,h.len);
    h.on=true;
    return true;
}
bool ready=false, shared=false, via_vise=false;
SharedPause companion;
api15::PausePage official, exit_page;
std::atomic<bool> exit_selected{false}, exit_prompt{false};
// VISE can remember a plugin row after focus moves to a stock destination.
// Ignore that callback so the same press continues to Map or Settings.
void request_sidebar_page(bool exit_row){
    exit_prompt=false;
    if(!cr_sidebar_can_select(exit_row))return;
    exit_selected=exit_row;
    cr_request_settings();
}
void request_radio_page(){ request_sidebar_page(false); }
void request_exit_page(){ request_sidebar_page(true); }
}
// Native UI commands can arrive after the key was released. Default to
// keyboard ownership in a draft instead of guessing from the held keys.
// Retain a click or controller press briefly for the native release event.
static std::atomic<ULONGLONG> navigation_until{}, submitted_until{};
extern "C" bool cr_pointer_down(){return (GetAsyncKeyState(VK_LBUTTON)&0x8000)!=0;}
void editor_controls(bool active,bool keyboard,bool pad,bool submitted){
    const auto now=GetTickCount64();
    if(!active || keyboard || submitted)navigation_until.store(0);
    else if(pad || cr_pointer_down())navigation_until.store(now+140);
    if(submitted)submitted_until.store(now+160);
}
extern "C" bool cr_editor_navigation(){
    return cr_pointer_down() || GetTickCount64()<navigation_until.load();
}
extern "C" bool cr_editor_released(){
    return GetTickCount64()<submitted_until.load() && !cr_editor_navigation();
}
extern "C" void cr_log(const char* text){
    if(auto fn=report.load())fn("native radio: %s",text);
}
extern "C" bool cr_vise_activate() {
    const bool exit=exit_selected.load();
    if((exit ? exit_page : official).activate()){
        exit_prompt=exit;
        return true;
    }
    cr_log("VISE pause page busy; keeping normal Settings");
    return false;
}
extern "C" bool cr_vise_return() {
    exit_prompt=false;
    if((exit_selected.load() ? exit_page : official).finish())return true;
    cr_log("VISE could not restore radio row focus");
    return false;
}
extern "C" uintptr_t cr_vise_route(const unsigned char* entry) noexcept {
    const auto route=vise_route::resolve(entry);
    if(!route)cr_log("unrecognized pause input handler; keeping the existing provider");
    via_vise=route!=0;
    return route;
}
// Only the prevalidated native Settings callbacks are registered.
// Defer activation until all of them and the sidebar are ready.
extern "C" uintptr_t cr_prepare(uintptr_t target,uintptr_t hook,const uint8_t* entry,size_t entry_len){
    if(count==callbacks.size()){cr_log("UI callback table full");return 0;}
    void* original=nullptr;
    void* ui=reinterpret_cast<void*>(target);
    const MH_STATUS status=MH_CreateHook(ui,reinterpret_cast<void*>(hook),&original);
    if(status==MH_OK){
        direct[count]={};
        callbacks[count++]=ui;
        return reinterpret_cast<uintptr_t>(original);
    }
    // The entry is the function's own first instructions, checked by the caller: whole instructions that don't
    // depend on where they run, so they can run from the copy and jump back.
    auto* code=reinterpret_cast<uint8_t*>(target);
    if(!entry || entry_len<12 || entry_len>sizeof(DirectHook::saved) || memcmp(code,entry,entry_len)!=0){
        if(auto log=report.load())log("native radio: hooking game+%llX failed (%s)",
            (unsigned long long)(target-reinterpret_cast<uintptr_t>(find_game_base())),MH_StatusToString(status));
        return 0;
    }
    auto* copy=static_cast<uint8_t*>(VirtualAlloc(nullptr,0x1000,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE));
    if(!copy)return 0;
    memcpy(copy,entry,entry_len);
    put_jump(copy+entry_len,14,target+entry_len);
    FlushInstructionCache(GetCurrentProcess(),copy,entry_len+14);
    DirectHook& h=direct[count];
    h={};
    h.target=code;h.len=entry_len;h.detour=reinterpret_cast<void*>(hook);
    memcpy(h.saved,code,entry_len);
    callbacks[count++]=ui;
    if(auto log=report.load())log("native radio: game+%llX hooked with a direct jump (%s)",
        (unsigned long long)(target-reinterpret_cast<uintptr_t>(find_game_base())),MH_StatusToString(status));
    return reinterpret_cast<uintptr_t>(copy);
}
bool publish(const menu::NativePane& model){
    if(shared){companion.refresh=true;return true;}
    std::vector<Wire> items;
    items.reserve(model.items().size());
    for(const auto& r:model.items())
        items.push_back({r.tab.c_str(),r.section.c_str(),r.label.c_str(),r.help.c_str(),
                         unsigned(r.kind),r.current,r.maximum,unsigned(r.enabled),r.token,r.flags,r.minimum,r.step});
    if(cr_publish(items.data(),items.size()))return true;
    cr_log("rejected inconsistent Settings model");
    return false;
}
void shutdown(){
    ready=false;
    shared=false;
    via_vise=false;
    exit_prompt=false;
    exit_selected=false;
    cr_set_exit_sidebar(false);
    exit_page.stop();
    official.stop();
    companion.stop();
    radio_menu_dictionary(false);
    cr_shutdown();
    for(unsigned i=0;i<count;++i){
        if(direct[i].target){
            if(direct[i].on)write_code(direct[i].target,direct[i].saved,direct[i].len);
            direct[i].on=false;
        }else MH_QueueDisableHook(callbacks[i]);
    }
    if(count)MH_ApplyQueued();
    while(count){
        --count;
        if(!direct[count].target)MH_RemoveHook(callbacks[count]);
        direct[count]={};   // the copy of the entry stays allocated: a game thread may still be running through it
    }
    report=nullptr;
}
void install(LogFn log,const menu::Actions& actions,const vise_host_api_v1* host){
    if(ready || shared)return;
    auto game=find_game_base();
    if(!game){log("native radio: game UI unavailable");return;}
    report=log;
    menu::NativePane model;
    model.open(actions);
    if(!publish(model))return;
    auto init=MH_Initialize();
    if(init!=MH_OK && init!=MH_ERROR_ALREADY_INITIALIZED){cr_log("UI initialization failed");return;}
    const bool can_share=radio_menu_dictionary(false);
    const bool has_api=official.supported(host);
    const bool use_api=has_api && api15::PausePage::passes_press(host);
    if(has_api && !use_api)log("native radio: VISE 0.9 or newer; using the radio's own pause row");
    const bool installed=cr_install(reinterpret_cast<uintptr_t>(game),can_share,use_api);
    const bool dictionary=cr_uses_dictionary();
    // Three Settings widgets, plus text if needed and routing only on old hosts.
    bool ok=installed && count==3u+unsigned(!dictionary)+unsigned(!use_api);
    if(!ok && count==0 && cr_shared_ui()){
        shutdown();
        shared=true;
        log("native radio: Settings already in use. Using the pause-only compatibility panel.");
        return;
    }
    for(unsigned i=0;ok && i<count;++i)
        ok=direct[i].target ? enable_direct(direct[i]) : MH_QueueEnableHook(callbacks[i])==MH_OK;
    if(!ok || MH_ApplyQueued()!=MH_OK){
        const bool use_panel=via_vise || use_api;
        cr_log("game UI check or registration failed; original Settings unchanged");
        shutdown();
        if(use_panel){
            shared=true;
            log("native radio: VISE sharing unavailable; using the pause-only compatibility panel.");
        }
        return;
    }
    if(dictionary){
        radio_menu_dictionary(true);
        log("native radio: preserving runner text lookup; using shared radio dictionary");
    }
    if(use_api){
        if(!official.defer(request_radio_page,cr_settings_input)){
            shutdown();
            shared=true;
            log("native radio: VISE pause setup failed; using the pause-only compatibility panel.");
            return;
        }
        if(actions.request_exit_game){
            if(cr_exit_sidebar_supported() && exit_page.supported(host))
                exit_page.defer(request_exit_page,cr_settings_input);
            else cr_log("Exit Game available in Advanced only (sidebar navigation unavailable)");
        }
        log("native radio: deferring VISE pause entry until first script tick");
    }
    ready=true;
    if(via_vise)log("native radio: sharing pause commands with VISE (verified UI handler)");
    log("native radio: registered Settings callbacks, %zu rows",model.items().size());
}
bool active(){return shared ? companion.open : ready && cr_active();}
bool service(menu::NativePane& model,const menu::Actions& actions,bool paused,bool focused){
    if(shared)return companion.tick(model,actions,paused && pause_hud_visible(),focused);
    if(!ready)return false;
    // A subsequent fresh pause must start on the game's normal selection.
    static bool was_paused=false;
    if(was_paused && !paused)cr_cancel_sidebar_return();
    was_paused=paused;
    // service() runs on the game's script tick. Legacy hosts have no pending row.
    const auto result=official.register_on_tick();
    if(result==api15::PausePage::Result::failed){
        cr_log("VISE pause registration failed on first tick; using the pause-only compatibility panel.");
        shutdown();
        shared=true;
        return false;
    }
    if(result==api15::PausePage::Result::added){
        cr_log("Custom Radio Settings registered via VISE pause_menu API on first script tick");
        const auto extra=exit_page.register_on_tick(true);
        cr_set_exit_sidebar(extra==api15::PausePage::Result::added);
        if(extra==api15::PausePage::Result::added) cr_log("Exit Game registered with confirmation and focus check");
        if(extra==api15::PausePage::Result::failed) cr_log("Exit Game available in Advanced only");
    }
    // The pause sidebar couldn't take the Custom Radio Settings row (a runner's own pause menu, issue #93): the
    // native page can't be reached, so the settings panel at the lower left (click or F7) stands in while it lasts.
    if(cr_sidebar_failed() && !cr_active()){
        static bool said=false;
        if(!said){said=true;cr_log("pause sidebar unusable; Custom Radio Settings panel at the lower left (F7)");}
        return companion.tick(model,actions,paused && pause_hud_visible(),focused);
    }
    if(companion.open)companion.tick(model,actions,false,focused);   // the sidebar works again: put the panel away
    bool refresh=false;
    Event e{};
    while(cr_poll(&e)){
        switch(e.kind){
        case 1: model.open(actions);break;
        case 2: {
            model.close();
            menu::NativePane idle;
            idle.open(actions);
            publish(idle);
            refresh=false;
            continue;
        }
        case 3: case 4:
            if(!model.apply(e.row,e.value,e.token))cr_log("ignored stale or unavailable radio edit");
            break;
        case 5:
            model.tab(e.row);
            if(exit_prompt.exchange(false) && !model.open_exit_confirmation())
                cr_log("Exit confirmation unavailable; use Advanced");
            break;
        case 6: case 7: case 8: case 9:
            model.command(e.kind,e.row,e.token);break;
        }
        refresh=true;
    }
    if(model.update(GetTickCount64()) || refresh)publish(model);
    return model.active() || active();
}
} // namespace fm::pause_row
