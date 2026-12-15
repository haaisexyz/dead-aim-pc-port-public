#pragma once
#include "journal.h"
#include <time.h>
#include <string.h>
namespace logbook {
struct Goal { const char *name,*description; unsigned first,last,target; };
static const Goal goals[]={
 {"First Blood","Defeat a distinct enemy",0,1024,1},
 {"Survivor","Defeat distinct enemies",0,1024,25},
 {"Exterminator","Defeat distinct enemies",0,1024,100},
 {"Footing","Take control in a playable room",1024,1280,1},
 {"Wayfinder","Explore different rooms",1024,1280,5},
 {"On Patrol","Explore different rooms",1024,1280,10},
 {"Deep Search","Explore different rooms",1024,1280,15},
 {"Explorer","Explore different rooms",1024,1280,20},
 {"Cartographer","Explore different rooms",1024,1280,30},
 {"Beyond the Deck","Enter stage 2",1088,1152,1},
 {"Further Below","Enter stage 3",1152,1216,1},
 {"Last Crossing","Enter stage 4",1216,1280,1},
 {"Sidearm","Equip the handgun",1280,1281,1},
 {"Close Quarters","Equip the shotgun",1281,1282,1},
 {"Quick Draw","Equip handgun variant 2",1282,1283,1},
 {"Quiet Passage","Equip handgun variant 3",1283,1284,1},
 {"Heavy Hitter","Equip the Magnum",1284,1285,1},
 {"Demolition","Equip the grenade launcher",1285,1286,1},
 {"Rapid Response","Equip the assault rifle",1286,1287,1},
 {"Particle Physics","Equip the particle weapon",1287,1288,1},
 {"Versatile","Equip different weapons",1280,1288,4},
 {"Another Perspective","Control Fongling",J_FONG,J_FONG+1,1},
 {"Fashion Statement","Play in an alternate costume",J_STYLE,J_STYLE+1,1},
 {"On the Edge","Stay in control with at most 10% life",J_DANGER,J_DANGER+1,1},
 {"Bearings","Open the detailed map",J_MAP,J_MAP+1,1},
 {"Paper Trail","Open the file reader",J_FILE,J_FILE+1,1},
 {"Welcome Aboard","Start a new campaign and take control",J_NEW,J_NEW+1,1},
 {"Back in Action","Load a campaign and take control",J_LOAD,J_LOAD+1,1},
 {"Safe and Sound","Complete a save",J_SAVE,J_SAVE+1,1},
 {"Mission Complete","Reach the campaign results",J_FINISH,J_FINISH+1,1},
 {"Against the Clock","Finish in under two hours",J_FAST,J_FAST+1,1},
 {"First Aid","Use a healing item",J_HEAL,J_HEAL+1,1},
 {"Stockpiler","Fill all six ammo box slots",J_STOCK,J_STOCK+1,1},
 {"No Time to Rest","Finish without saving",J_NOSAVE,J_NOSAVE+1,1},
 {"Survival Expert","Finish without using healing items",J_NOHEAL,J_NOHEAL+1,1},
 {"Old School","Finish entirely in classic mode",J_CLASSIC,J_CLASSIC+1,1},
 {"Modern Survivor","Finish entirely with the shoulder camera",J_SHOULDER,J_SHOULDER+1,1},
 {"Dead Aim","Unlock all other achievements",0,0,37}
};
enum { N=sizeof(goals)/sizeof(*goals) };
struct State {
 uint32_t magic,options,bits[64],reserved[2];
 int64_t date[64];
 uint32_t sum;
 // Preserve the on-disk layout. Earlier previews used date[29] for Dead Aim.
 bool migrate(){
    if(reserved[0]>=3)return false;
    unsigned old_meta=reserved[0]==2?33:reserved[0]?31:29;
    date[N-1]=date[old_meta];date[old_meta]=0;reserved[0]=3;
    return true;
 }
 bool seen(unsigned n) const {return bits[n/32]&(1u<<(n%32));}
 unsigned count(unsigned a,unsigned b) const {
    unsigned value=0;
    for(;a<b;++a) value+=seen(a);
    return value;
 }
 unsigned progress(unsigned i) const {
    if(i==N-1){unsigned n=0;for(unsigned k=0;k<N-1;k++) n+=date[k]!=0;return n;}
    auto &g=goals[i]; unsigned n=count(g.first,g.last);
    return n>g.target?g.target:n;
 }
 uint32_t checksum() const {
    uint32_t h=2166136261u;
    for(auto p=(const unsigned char*)this;p<(const unsigned char*)&sum;p++) h=(h^*p)*16777619u;
    return h;
 }
 bool valid() const {return magic==0x31414452 && sum==checksum();}
 uint64_t record(unsigned id,int64_t now){
    if(id>=J_END || seen(id) || now<=0) return 0;
    bits[id/32]|=1u<<(id%32);
    uint64_t awards=0;
    for(unsigned i=0;i<N;i++) if(!date[i] && progress(i)==goals[i].target){
       date[i]=now;awards|=1ull<<i;
    }
    return awards;
 }
};
static_assert(N<=64,"expand notification mask");
}
