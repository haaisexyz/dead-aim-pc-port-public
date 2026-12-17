#pragma once
#include "journal.h"
#include <time.h>
#include <string.h>
namespace logbook {
struct Goal { const char *name,*description; unsigned first,last,target,slot; // permanent index in the original save file
 };
static const Goal goals[]={
 {"Survivor","Defeat distinct enemies",0,1024,25, 1},
 {"Exterminator","Defeat distinct enemies",0,1024,100, 2},
 {"Cartographer","Explore different rooms",1024,1280,30, 8},
 {"Further Below","Enter stage 3",1152,1216,1, 10},
 {"Last Crossing","Enter stage 4",1216,1280,1, 11},
 {"Particle Physics","Equip the particle weapon",1287,1288,1, 19},
 {"Versatile","Equip different weapons",1280,1288,4, 20},
 {"Mission Complete","Reach the campaign results",J_FINISH,J_FINISH+1,1, 29},
 {"Against the Clock","Finish in under two hours",J_FAST,J_FAST+1,1, 30},
 {"Stockpiler","Fill all six ammo box slots",J_STOCK,J_STOCK+1,1, 32},
 {"No Time to Rest","Finish without saving",J_NOSAVE,J_NOSAVE+1,1, 33},
 {"Survival Expert","Finish without using healing items",J_NOHEAL,J_NOHEAL+1,1, 34},
 {"Old School","Finish entirely in classic mode",J_CLASSIC,J_CLASSIC+1,1, 35},
 {"Modern Survivor","Finish entirely with the shoulder camera",J_SHOULDER,J_SHOULDER+1,1, 36},
 {"Dead Aim","Unlock all other achievements",0,0,14, 37},
};
enum { N=sizeof(goals)/sizeof(*goals) };
struct State {
 uint32_t magic,options,bits[64],reserved[2];
 int64_t date[64];
 uint32_t sum;
 // Preserve the on-disk layout. Earlier previews used date[29] for Dead Aim.
 int64_t unlocked(unsigned i) const {return date[goals[i].slot];}
 bool migrate(){
    if(reserved[0]>=3)return false;
    unsigned old_meta=reserved[0]==2?33:reserved[0]?31:29;
    date[goals[N-1].slot]=date[old_meta];date[old_meta]=0;reserved[0]=3;
    return true;
 }
 bool seen(unsigned n) const {return bits[n/32]&(1u<<(n%32));}
 unsigned count(unsigned a,unsigned b) const {
    unsigned value=0;
    for(;a<b;++a) value+=seen(a);
    return value;
 }
 unsigned progress(unsigned i) const {
    if(i==N-1){unsigned n=0;for(unsigned k=0;k<N-1;k++) n+=unlocked(k)!=0;return n;}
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
    for(unsigned i=0;i<N;i++) if(!unlocked(i) && progress(i)==goals[i].target){
       date[goals[i].slot]=now;awards|=1ull<<i;
    }
    return awards;
 }
};
static_assert(N<=64,"expand notification mask");
}
