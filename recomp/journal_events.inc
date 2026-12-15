#include "journal.h"
#include "campaign.h"
extern int g_classico,g_shoulder_aim;
extern char g_mc_dir[512];
static CampaignRun run_history;
static int journal_disabled,load_slot=-1,save_slot=-1,previous_card_mode=-1;
static int journal_allowed(void);
static unsigned campaign_active;
static void journal_card(uint32_t o){
    if(!ok_end(o) || !ok_end(o+0x97c) || rd32(o+0x798)!=0x2f7628)return;
    int mode=(int)rd32(o+0x97c),slot=(int)rd32(o+0x930);
    if(mode==previous_card_mode)return;
    previous_card_mode=mode;
    if(mode==0x11)load_slot=(slot>=0 && slot<7)?slot:-1;
    if(mode==8)save_slot=-1;
    if(mode>=9 && mode<=11 && slot>=0 && slot<7)save_slot=slot;
    if(mode!=12 || save_slot<0 || !campaign_active)return;
    int saved=save_slot; save_slot=-1;
    if(!journal_allowed())run_history.flags=0;
    if(run_history.saves<UINT32_MAX)run_history.saves++;
    campaign_mode(&run_history,g_classico,g_shoulder_aim);
    journal_history(&run_history);
    if(!campaign_store(g_mc_dir,saved,&run_history)){
#ifndef JOURNAL_TEST
        fprintf(stderr,"[campaign] history unavailable for slot %d\n",saved+1);
#endif
    }
    if(!journal_disabled)journal_event(J_SAVE);
}
static unsigned last_clock=UINT32_MAX,last_kills;
static void journal_title(int state){
    if(state==17 || state==20){
        load_slot=save_slot=previous_card_mode=-1;
        if(!campaign_active && last_clock==UINT32_MAX)return;
        run_history=(CampaignRun){0};
        journal_history(&run_history);
        campaign_active=0;last_clock=UINT32_MAX;
        journal_campaign(UINT32_MAX,0);
    }
}
static int journal_allowed(void)
{
    if(!journal_disabled && (dev_ativo() || mod_cheats() || rd32(0x2DE148))){
        journal_disabled=1;run_history.flags=0;
        journal_history(&run_history);
        journal_block();
    }
    return !journal_disabled;
}
void journal_death(uint32_t actor)
{
    if (!ok_end(actor) || !ok_end(actor+0x2300) || !journal_allowed() || rd32(actor+0x15e0)) return;
    unsigned flag=rd32(actor+0x34);
    if (flag>0 && flag<1024 && guest_float(actor+0x2300)<=0) journal_event(flag);
}
static void journal_heal(unsigned inventory,unsigned caller,float delta){
    // 0x237CC4 calls damage with a negative value only after consuming
    // an item in [101,103]. Scripted healing has a different return PC.
    if(caller==0x237d38 && delta<0 && (inventory==0x2de048 || inventory==0x2de0bc)
       && inventory==rd32(0x2de16c) && journal_allowed()){
        if(run_history.heals<UINT32_MAX)run_history.heals++;
        journal_history(&run_history);
        journal_event(J_HEAL);
    }
}
static void journal_player(int control)
{
    extern unsigned rda_costumes;
    int eligible=journal_allowed();
    if (!control) {
        if(!eligible)return;
        if (mv_nativo()) journal_event(J_MAP);
        if (fv_nativo()) journal_event(J_FILE);
        return;
    }
    unsigned inv=rd32(0x2de16c),st=rd32(0x2d0568),room=rd32(0x2d056c);
    if ((inv!=0x2de048 && inv!=0x2de0bc) || room>=(unsigned)dev_salas_no_estagio(st)) return;
    unsigned w=rd32(inv+20),fong=inv==0x2de0bc;
    float life=guest_float(inv+8), damage=guest_float(inv+12);
    if (!(life>damage && damage>=0) || w>=8) return;
    // 0x21CBCC advances the clock; 0x2270A8 / CC count deaths. These
    // are the source words copied by 0x22A1B8 into the results block.
    unsigned seconds=rd32(0x2a4054),kills=rd32(0x2a4044);
    if(!campaign_active && last_clock==UINT32_MAX){
        run_history=(CampaignRun){0};
        if(g_titulo_estado==27 && eligible)
            campaign_begin(&run_history,g_classico,g_shoulder_aim);
        else if(g_titulo_estado==24 && load_slot>=0 && eligible)
            campaign_restore(g_mc_dir,load_slot,&run_history);
        load_slot=-1;
        journal_history(&run_history);
    }
    campaign_mode(&run_history,g_classico,g_shoulder_aim);
    if(seconds<=359999 && kills<65536 && (last_clock!=seconds || last_kills!=kills)){
        campaign_active=1;last_clock=seconds;last_kills=kills;
        journal_campaign(seconds,kills);
#ifndef JOURNAL_TEST
        static int trace=-1;
        if(trace<0)trace=getenv("RDA_JOURNAL_TRACE")!=NULL;
        if(trace)fprintf(stderr,"[campaign] seconds=%u kills=%u extra=%u,%u,%u,%u\n",seconds,kills,rd32(0x2a4048),rd32(0x2a404c),rd32(0x2a4050),rd32(0x2a4058));
#endif
    }
    if(!eligible)return;
    int full=1;
    for(unsigned slot=0;slot<6;slot++){
        unsigned type=rd32(inv+36+8*slot),quantity=rd32(inv+40+8*slot);
        if(type<0xa0 || type>0xa5 || !quantity || quantity>0x7fffffff){full=0;break;}
    }
    if(full)journal_event(J_STOCK);
    if(g_titulo_estado==24) journal_event(J_LOAD);
    if(g_titulo_estado==27) journal_event(J_NEW);
    journal_event(J_ROOM+(st-1)*64+room);
    if (rd32(inv+16)&(1u<<w)) journal_event(J_WEAPON+w);
    if (fong) journal_event(J_FONG);
    if (__atomic_load_n(&rda_costumes,__ATOMIC_RELAXED)&(1u<<fong)) journal_event(J_STYLE);
    if (damage>=life*0.9f) journal_event(J_DANGER);
}


// gs4_result::vfunc_4 draws only from phase 3. Cross-check the time
// copied by vfunc_6 against the script result before recording anything.
static void journal_results(uint32_t obj){
    if(!campaign_active || !journal_allowed() || !ok_end(obj) || !ok_end(obj+2128)
       || rd32(obj+0x798)!=0x2f7ec8 || rd32(obj+44)<3)return;
    unsigned seconds=rd32(obj+2124);
    if(!seconds || seconds>359999 || seconds!=rd32(0x2de164))return;
    journal_event(J_FINISH);
    campaign_mode(&run_history,g_classico,g_shoulder_aim);
    if(run_history.flags&RUN_KNOWN){
        if(seconds<7200)journal_event(J_FAST);
        if(!run_history.heals)journal_event(J_NOHEAL);
        if(!run_history.saves)journal_event(J_NOSAVE);
        if(run_history.flags&RUN_CLASSIC)journal_event(J_CLASSIC);
        if(run_history.flags&RUN_SHOULDER)journal_event(J_SHOULDER);
        journal_best(seconds);
    }
    journal_campaign(seconds,rd32(obj+2108));
    campaign_active=0;
}
