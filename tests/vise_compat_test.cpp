// Offline checks for VISE 0.9: its pause handler is recognised, its broken pause row is not used, and the HUD's
// fonts reach its scripts folder at the right size. Argument: the radio's data folder (package/plugins/...).
#include <vise.h>
#include "../src/menu_vise_route.hpp"
#include "../src/menu_vise_pause.hpp"
#include "../src/hud_font.hpp"
#include <cmath>
#include <cstdio>

#define REQUIRE(x) do { if(!(x)){std::fprintf(stderr,"Failed at %d: %s\n",__LINE__,#x);return 1;} } while(0)

__declspec(noinline) int handler(void* a,void* b){
    volatile char room[256]{};              // a real frame, so the function has unwind data as VISE's does
    room[0]=char(reinterpret_cast<uintptr_t>(a));
    std::snprintf(const_cast<char*>(room),sizeof room,"%p%p",a,b);
    return room[1];
}

int route(){
    namespace ui=fm::pause_row::vise_route;
    const auto self=GetModuleHandleW(nullptr);
    auto* page=static_cast<unsigned char*>(VirtualAlloc(nullptr,0x2000,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE));
    REQUIRE(page);
    // The game's entry with VISE 0.9's five byte jump, and the stub it goes to.
    constexpr unsigned char game[16]={0x56,0x57,0x53,0x48,0x83,0xec,0x30,0x48,0x89,0xcf,0x48,0x89,0xd6,0x8b,0x49,0x1c};
    const auto build=[&](uintptr_t to){
        std::memcpy(page,game,sizeof game);
        page[0]=0xe9;
        const int32_t d=0x1000-5;
        std::memcpy(page+1,&d,4);
        constexpr unsigned char jump[]={0xff,0x25,0,0,0,0};
        std::memcpy(page+0x1000,jump,6);
        std::memcpy(page+0x1006,&to,8);
    };
    const auto fn=reinterpret_cast<uintptr_t>(&handler);
    build(fn);
    REQUIRE(ui::near_callback(self,page)==fn);
    REQUIRE(ui::near_callback(nullptr,page)==0);
    REQUIRE(ui::near_callback(GetModuleHandleW(L"kernel32.dll"),page)==0);   // another module's function
    REQUIRE(ui::resolve(page)==0);                                          // no vise_core.dll here
    build(fn+1);
    REQUIRE(ui::near_callback(self,page)==0);                               // not a function's start
    build(reinterpret_cast<uintptr_t>(page));
    REQUIRE(ui::near_callback(self,page)==0);                               // not in a module
    for(size_t i=5;i<16;++i){
        build(fn);
        page[i]^=1;
        REQUIRE(ui::near_callback(self,page)==0);                           // not this game function
    }
    build(fn);
    page[0x1001]=0x15;
    REQUIRE(ui::near_callback(self,page)==0);                               // not a jump
    build(fn);
    const int32_t far_away=0x7fffff00;
    std::memcpy(page+1,&far_away,4);
    (void)ui::near_callback(self,page);                                     // must not read unmapped memory
    std::memcpy(page,game,sizeof game);
    REQUIRE(ui::near_callback(self,page)==0);                               // the untouched game
    VirtualFree(page,0,MEM_RELEASE);
    std::puts("PASS VISE 0.9 pause handler recognised, everything else refused");
    return 0;
}

int rows(){
    using fm::pause_row::api15::PausePage;
    vise_host_api_v1 host{};
    host.abi_major=1;
    for(const unsigned minor:{5u,6u,7u,8u,9u}){ host.abi_minor=minor; REQUIRE(PausePage::passes_press(&host)); }
    for(const unsigned minor:{10u,11u,20u}){ host.abi_minor=minor; REQUIRE(!PausePage::passes_press(&host)); }
    REQUIRE(!PausePage::passes_press(nullptr));
    std::puts("PASS VISE's own row up to 0.8, the radio's row from 0.9");
    return 0;
}

int fonts(const std::filesystem::path& data){
    namespace hf=fm::hud_font;
    namespace fs=std::filesystem;
    const auto theme=data/"radio-menu-theme";
    REQUIRE(std::fabs(hf::file_ratio(theme/"body.ttf")-1.2666f)<.001f);
    REQUIRE(std::fabs(hf::file_ratio(theme/"heading.ttf")-1.3086f)<.001f);
    const auto scripts=fs::temp_directory_path()/("gta6cr-hud-"+std::to_string(GetCurrentProcessId()));
    auto r=hf::prepare(theme,scripts);
    const auto out=scripts/hf::kDir;
    size_t pictures=0;
    for(const auto& e:fs::directory_iterator(theme/"prompts"))pictures+=e.path().extension()==".png";
    REQUIRE(r.body>1.2f && r.heading>1.3f && pictures>0 && size_t(r.pictures)==pictures);
    REQUIRE(fs::file_size(out/"body.ttf")==fs::file_size(theme/"body.ttf"));
    REQUIRE(hf::prepare(theme,scripts).pictures==r.pictures);               // again, over the same files
    // A replaced font, and a broken one (its spare is used).
    const auto mine=scripts/"user"/"radio-menu-theme";
    fs::create_directories(mine);
    fs::create_directories(scripts/"user"/"fonts");
    fs::copy_file(theme/"heading.ttf",mine/"body.ttf");
    fs::copy_file(data/"fonts"/"BarlowCondensed-Bold.ttf",scripts/"user"/"fonts"/"BarlowCondensed-Bold.ttf");
    std::ofstream(mine/"heading.ttf",std::ios::binary)<<"not a font at all, only text";
    r=hf::prepare(mine,scripts);
    REQUIRE(std::fabs(r.body-1.3086f)<.001f && std::fabs(r.heading-1.2f)<.001f);
    REQUIRE(fs::file_size(out/"body.ttf")==fs::file_size(theme/"heading.ttf"));
    r=hf::prepare(scripts/"nowhere"/"radio-menu-theme",scripts);
    REQUIRE(r.body==0 && r.heading==0 && r.pictures==0);
    REQUIRE(hf::prepare({},scripts).body==0 && hf::prepare(theme,{}).body==0);
    // Cut short at every length: never read past the end.
    std::ifstream f(theme/"body.ttf",std::ios::binary);
    std::vector<unsigned char> whole{std::istreambuf_iterator<char>(f),std::istreambuf_iterator<char>()};
    for(size_t n=0;n<2000;++n)(void)hf::line_ratio({whole.begin(),whole.begin()+n});
    std::error_code ec;
    fs::remove_all(scripts,ec);
    std::puts("PASS HUD fonts and button pictures copied for VISE, sizes converted");
    return 0;
}

int wmain(int n,wchar_t** a){
    if(n<2){std::fputs("usage: gta6cr_vise_compat <radio data folder>\n",stderr);return 2;}
    return route() || rows() || fonts(a[1]);
}
