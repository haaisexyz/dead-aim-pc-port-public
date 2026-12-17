#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void journal_campaign(unsigned seconds,unsigned kills);
void journal_block(void);
void journal_best(unsigned seconds);
void journal_event(unsigned id);
void journal_init(const char *root);
void journal_finish(void);
void journal_open(void);
int journal_back(void);
void journal_close(void);
void journal_frame(int w,int h,int hidden);
unsigned present_intervals(float *ms,unsigned capacity);
#ifdef __cplusplus
}
#endif
enum { J_ROOM=1024, J_WEAPON=1280, J_FONG=1288, J_STYLE, J_DANGER, J_MAP, J_FILE, J_NEW, J_LOAD, J_SAVE, J_FINISH, J_FAST, J_HEAL, J_STOCK, J_NOSAVE, J_NOHEAL, J_CLASSIC, J_SHOULDER, J_END };
