#pragma once
#include <stdint.h>

// The EE thread owns this state. Only a witnessed new game or a matching
// sidecar may establish complete challenge history.
enum { RUN_KNOWN=1, RUN_CLASSIC=2, RUN_SHOULDER=4 };
typedef struct {
    uint32_t flags, saves, heals;
} CampaignRun;
static inline void campaign_mode(CampaignRun *run,int classic,int shoulder){
    if(!classic)run->flags&=~RUN_CLASSIC;
    if(!shoulder || classic)run->flags&=~RUN_SHOULDER;
}
static inline void campaign_begin(CampaignRun *run,int classic,int shoulder){
    run->flags=RUN_KNOWN|RUN_CLASSIC|RUN_SHOULDER;
    run->saves=run->heals=0;
    campaign_mode(run,classic,shoulder);
}
#ifdef __cplusplus
extern "C" {
#endif
int campaign_store(const char *root,unsigned slot,const CampaignRun *run);
int campaign_restore(const char *root,unsigned slot,CampaignRun *run);
void journal_history(const CampaignRun *run);
#ifdef __cplusplus
}
#endif
