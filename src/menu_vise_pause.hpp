#pragma once

#include <vise.h>
#include <cstddef>
#include <cstdint>
#include <cstring>

// Keep the release plugin's minimum host at ABI 1.1. VISE appends new
// operations to its public table; do not require them just to load the ASI.
namespace fm::pause_row::api15 {
#if VISE_ABI_MINOR >= 5
using Command = vise_pause_command_v1;
#else
// ABI 1.5 additions to vise.h, not present in the stable 1.1 build SDK.
struct Command {
    uint32_t size, kind;
    uint64_t event_rva;
    void *router, *event;
};
#endif
// The ABI 1.5 entry (48 bytes). ABI 1.9 added icon fields after it, and VISE 0.9 still takes this
// prefix size, while older hosts want at least 48: so it's always sent in this form.
struct Entry {
    uint32_t size, flags;
    vise_str_view_t label;
    int32_t (VISE_CALL *on_select)(void*, vise_handle_t);
    int32_t (VISE_CALL *on_command)(void*, vise_handle_t, const Command*);
    void* user;
};
struct Operations {
    vise_status_t (VISE_CALL *add)(void*, const Entry*, vise_handle_t*);
    vise_status_t (VISE_CALL *remove)(void*, vise_handle_t);
    vise_status_t (VISE_CALL *set_active)(void*, vise_handle_t, int32_t);
    vise_status_t (VISE_CALL *restore)(void*, vise_handle_t);
};
inline constexpr size_t offset = 184; // ABI 1.5, Windows x64, after unregister_key
static_assert(sizeof(Operations)==32 && sizeof(Command)==32 && sizeof(Entry)==48);
static_assert(offsetof(Entry,user)==40 && offsetof(Command,event)==24);
#if VISE_ABI_MINOR >= 5
static_assert(offsetof(vise_host_api_v1,register_pause_entry)==offset);
static_assert(offsetof(vise_pause_entry_desc_v1,user)==offsetof(Entry,user) &&
              offsetof(vise_pause_entry_desc_v1,on_command)==offsetof(Entry,on_command));
static_assert(offsetof(vise_host_api_v1,return_to_pause_entry)==offset+24);
#endif

// User storage lives for the full lifetime of the plugin. VISE drains
// callbacks before plugin shutdown. Never retain a borrowed UI event.
class PausePage {
    void* ctx{};
    Operations ops{};
    vise_handle_t row{};
    void (*request)(){};
    bool (*route)(void*){};
    bool owns=false;
    bool pending=false;

    bool matches(vise_handle_t h) const {
        return row.id && row.id==h.id && row.generation==h.generation;
    }
    static int32_t VISE_CALL select(void* user, vise_handle_t h) {
        auto& self=*static_cast<PausePage*>(user);
        if(!self.matches(h))return 0;
        // VISE selects a sidebar row only with no page open. Rebuilding
        // the pause list can clear ownership without sending a final Back.
        self.owns=false;
        // The VISE row is a copy of Settings. Ask for radio tabs, then
        // pass this press through once so the game launches its own app.
        // Acquire input only when the app actually constructs those tabs.
        self.request();
        return 0;
    }
    static int32_t VISE_CALL command(void* user, vise_handle_t h, const Command* c) {
        auto& self=*static_cast<PausePage*>(user);
        if(!self.matches(h) || !self.owns || !c || c->size<sizeof(Command) || !c->event)
            return 0;
        // Even UNKNOWN carries a real game command (Back, reset, tabs...).
        return self.route(c->event) ? 1 : 0;
    }
public:
    bool supported(const vise_host_api_v1* host) {
        if(!host || host->size<offset+sizeof(Operations) || host->abi_major!=1 ||
           host->abi_minor<5 || !host->query_capability)return false;
        int32_t present=0;
        if(host->query_capability(host->ctx,{"pause_menu",10},&present)!=VISE_OK || !present)
            return false;
        Operations table{};
        std::memcpy(&table,reinterpret_cast<const unsigned char*>(host)+offset,sizeof(table));
        if(!table.add || !table.remove || !table.set_active || !table.restore)return false;
        ctx=host->ctx;
        ops=table;
        return true;
    }
    // VISE 0.9 (ABI 1.10) no longer passes the press on our row to the game. 0.9.0 never tells us about it and opens
    // the normal Settings; 0.9.1 tells us, then swallows it, so nothing opens. The radio adds its own row there, as
    // it does on 0.4.
    static bool passes_press(const vise_host_api_v1* host) {
        return host && host->abi_major==1 && host->abi_minor<10;
    }
    // VISE 0.5.0 can crash while loading the initial UI if a pause entry
    // already exists. Prepare during plugin init; register once on a script tick.
    bool defer(void (*open)(),bool (*input)(void*)) {
        if(pending || row.id || !ops.add || !open || !input)return false;
        request=open;
        route=input;
        pending=true;
        return true;
    }
    enum class Result { idle, added, failed };
    Result register_on_tick(bool exit_row=false) {
        if(!pending)return Result::idle;
        pending=false;
        static constexpr char label[]="Custom Radio Settings";
        static constexpr char exit_label[]="Exit Game";
        const vise_str_view_t text = exit_row ? vise_str_view_t{exit_label,sizeof(exit_label)-1}
                                              : vise_str_view_t{label,sizeof(label)-1};
        const Entry entry{sizeof(Entry),0,text,select,command,this};
        vise_handle_t handle{};
        if(ops.add(ctx,&entry,&handle)!=VISE_OK || !handle.id)return Result::failed;
        row=handle;
        return Result::added;
    }
    bool activate() {
        if(!row.id)return false;
        if(!owns)owns=ops.set_active(ctx,row,1)==VISE_OK;
        return owns;
    }
    bool finish() {
        if(!owns)return true;
        owns=false;
        if(ops.restore(ctx,row)==VISE_OK)return true;
        ops.set_active(ctx,row,0);
        return false;
    }
    void stop() {
        if(row.id){
            if(owns)ops.set_active(ctx,row,0);
            ops.remove(ctx,row);
        }
        *this={};
    }
};
} // namespace fm::pause_row::api15
