#include "logbook.h"
#include "campaign.h"
static CampaignRun displayed_run;
static SRWLOCK history_lock=SRWLOCK_INIT;
extern "C" void journal_history(const CampaignRun *run){
    AcquireSRWLockExclusive(&history_lock);
    displayed_run=*run;
    ReleaseSRWLockExclusive(&history_lock);
}
namespace logbook {
static State state={0x31414452},snapshot;
static char file[512],bak[520],tmp[520];
static LONG64 campaign;
static LONG best_pending,blocked;
static LONG pending[64], dirty, stopping, failed;
static HANDLE wake,thread;
static SRWLOCK guard=SRWLOCK_INIT;
static unsigned queue[N],head,tail;
static DWORD start;
static bool read_state(const char* path,State &s){
 FILE* f=fopen(path,"rb");if(!f)return false;
 bool ok=fread(&s,sizeof s,1,f)==1 && fgetc(f)==EOF && s.valid();
 fclose(f);return ok;
}
static DWORD WINAPI writer(void*){
 for(;;){
    WaitForSingleObject(wake,INFINITE);
    LONG done=InterlockedCompareExchange(&stopping,0,0);
    AcquireSRWLockShared(&guard);State copy=snapshot;ReleaseSRWLockShared(&guard);
    if(copy.magic){
        copy.sum=copy.checksum();
        HANDLE f=CreateFileA(tmp,GENERIC_WRITE,0,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
        DWORD n=0;bool ok=false;
        if(f!=INVALID_HANDLE_VALUE){
            ok=WriteFile(f,&copy,sizeof copy,&n,NULL)&&n==sizeof copy&&FlushFileBuffers(f);
            CloseHandle(f);
        }
        State old;
        if(ok && read_state(file,old)) ok=CopyFileA(file,bak,FALSE);
        if(ok) ok=MoveFileExA(tmp,file,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);
        if(ok && !read_state(bak,old)) ok=CopyFileA(file,bak,FALSE);
        if(!ok) fprintf(stderr,"[journal] save failed %lu\n",GetLastError());
        InterlockedExchange(&failed,!ok);
    }
    if(done)return 0;
 }
}
static void save(){
 AcquireSRWLockExclusive(&guard);snapshot=state;ReleaseSRWLockExclusive(&guard);
 if(thread) SetEvent(wake);else InterlockedExchange(&failed,1);
}
static void consume(){
 if(!InterlockedCompareExchange(&dirty,0,0))return;
 InterlockedExchange(&dirty,0);
 unsigned best=(unsigned)InterlockedExchange(&best_pending,0);
 bool changed=best && (!state.reserved[1] || best<state.reserved[1]);
 if(changed)state.reserved[1]=best;
 for(unsigned k=0;k<64;k++){
    unsigned mask=InterlockedExchange(pending+k,0);
    while(mask){
        unsigned id=k*32+__builtin_ctz(mask);mask&=mask-1;
        if(state.seen(id))continue;
        uint64_t awards=state.record(id,time(NULL));
        changed|=state.seen(id);
        if(!(state.options&1))while(awards){queue[tail++]=__builtin_ctzll(awards);awards&=awards-1;}
    }
 }
 if(changed)save();
}
static int category_id(unsigned i){
 unsigned slot=goals[i].slot;
 return slot<3?3:slot<12?4:slot<21||slot==32?5:6;
}
static bool hidden_goal(unsigned i){return goals[i].slot==11||goals[i].slot==19;}
static const char* group(unsigned i){
 static const char* labels[]={"Combat","Exploration","Equipment","Story"};
 return labels[category_id(i)-3];
}
static void badge(ImDrawList* d,ImVec2 p,float r,unsigned id,bool on){
 ImU32 c=on?cor(F1_ACENTO):cor(APAGADO);
 d->AddNgon(p,r,c,4+id%5,1.6f);
 for(int i=0;i<6;i++) if((id+1)&(1<<i)){
    float a=i*1.04719755f;
    d->AddCircleFilled(ImVec2(p.x+r*.48f*cosf(a),p.y+r*.48f*sinf(a)),r*.13f,c);
 }
}
}
extern "C" void journal_campaign(unsigned seconds,unsigned kills){
    uint64_t data=seconds==UINT32_MAX?0:((1ull<<63)|((uint64_t)kills<<32)|seconds);
    InterlockedExchange64(&logbook::campaign,(LONG64)data);
}
extern "C" void journal_block(){InterlockedExchange(&logbook::blocked,1);}
extern "C" void journal_best(unsigned seconds){
    using namespace logbook;
    if(!seconds || seconds>359999)return;
    LONG old=InterlockedCompareExchange(&best_pending,0,0);
    while(!old || seconds<(unsigned)old){
        LONG prev=InterlockedCompareExchange(&best_pending,seconds,old);
        if(prev==old){InterlockedExchange(&dirty,1);break;}
        old=prev;
    }
}
extern "C" void journal_event(unsigned id){
 using namespace logbook;
 static unsigned seen[64]; // single producer on the EE thread
 if(id>=J_END)return;
 unsigned bit=1u<<(id%32),k=id/32;
 if(seen[k]&bit)return;
 seen[k]|=bit;
 InterlockedOr(pending+k,bit);InterlockedExchange(&dirty,1);
}
extern "C" void journal_init(const char* root){
 using namespace logbook;
 snprintf(file,sizeof file,"%s/saves",root);CreateDirectoryA(file,NULL);
 strcat(file,"/achievements.dat");snprintf(tmp,sizeof tmp,"%s.tmp",file);snprintf(bak,sizeof bak,"%s.bak",file);
 State s;
 bool recovered=false;
 if(read_state(file,s))state=s;
 else if(read_state(tmp,s)||read_state(bak,s)){state=s;recovered=true;}
 if(state.migrate() && state.sum)recovered=true;
 wake=CreateEventA(NULL,FALSE,FALSE,NULL);
 if(wake)thread=CreateThread(NULL,0,writer,NULL,0,NULL);
 if(!thread)failed=1;else if(recovered)save();
}
extern "C" void journal_finish(){
 using namespace logbook;
 consume();
 if(thread){InterlockedExchange(&stopping,1);SetEvent(wake);WaitForSingleObject(thread,INFINITE);CloseHandle(thread);}
 if(wake)CloseHandle(wake);
}
extern "C" void journal_frame(int w,int h,int hidden){
 using namespace logbook;
 consume();
 static DWORD paused;
 const uint64_t run=(state.options&4)?InterlockedCompareExchange64(&campaign,0,0):0;
 bool graph=(state.options&8)!=0;
 if(head==tail){paused=0;if(!run && !graph)return;}
 if(hidden||w<320||h<240){
    if(start && !paused)paused=GetTickCount();
    return;
 }
 if(paused){
    if(start)start+=GetTickCount()-paused;
    paused=0;
 }
 // During a fade, defer the toast rather than keeping a black photograph.
 static DWORD retry;
 bool ready=true;
 if(head<tail && !start && wglGetCurrentContext()){
    DWORD now=GetTickCount();
    if(retry && DWORD(now-retry)<150)ready=false;
    else{
        glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
        glPixelStorei(GL_PACK_ALIGNMENT,1);
        glPixelStorei(GL_PACK_ROW_LENGTH,0);
        glPixelStorei(GL_PACK_SKIP_PIXELS,0);
        glPixelStorei(GL_PACK_SKIP_ROWS,0);
        unsigned char sample[16*16*3]={};
        glReadPixels(w/2-8,h/2-8,16,16,GL_RGB,GL_UNSIGNED_BYTE,sample);
        glPopClientAttrib();
        int sum=0;for(auto value:sample)sum+=value;
        ready=sum>sizeof(sample)*12;
        retry=ready?0:now;
    }
 }
 if(head<tail && start && GetTickCount()-start>=4000){head++;start=0;}
 if((!ready||head==tail) && !run && !graph)return;
 ImGui_ImplOpenGL2_NewFrame();auto &io=ImGui::GetIO();io.DisplaySize=ImVec2(w,h);io.DeltaTime=1.f/60;
 ImGui::NewFrame();auto d=ImGui::GetForegroundDrawList();
 float s=fminf(w/460.f,h/600.f);
 if(run){
    unsigned clock=(unsigned)run;
    char label[32];snprintf(label,sizeof label,"%02u:%02u:%02u",clock/3600,(clock/60)%60,clock%60);
    d->AddRectFilled({12*s,h-48*s},{145*s,h-12*s},IM_COL32(12,15,20,200),4*s);
    d->AddText(ImGui::GetFont(),22*s,{23*s,h-43*s},IM_COL32_WHITE,label);
 }
 if(graph){
    float ms[96];
    unsigned n=present_intervals(ms,96);
    if(n){
       float y=h-20*s,peak=0;
       d->AddRectFilled({w-226*s,h-98*s},{w-12*s,h-12*s},IM_COL32(12,15,20,215),4*s);
       for(unsigned i=0;i<n;i++){
           peak=fmaxf(peak,ms[i]);
           float x=w-(24+2*i)*s;
           d->AddLine({x,y},{x,y-s*fminf(ms[i],50.f)},ms[i]>33.33f?IM_COL32(255,110,85,255):IM_COL32(137,215,186,255),1.6f*s);
       }
       char label[64];
       snprintf(label,sizeof label,"%.1f ms   Max %.1f",ms[0],peak);
       d->AddText(ImGui::GetFont(),15*s,{w-216*s,h-92*s},IM_COL32_WHITE,label);
    }
 }
 if(ready && head<tail){
 unsigned id=queue[head];
 // Freeze a square from gameplay when this notification first appears.
 static GLuint photo;
 if(!start){
    start=GetTickCount();
    if(!(state.options&2))ui_som(3);
    if(wglGetCurrentContext()){
        GLint previous;glGetIntegerv(GL_TEXTURE_BINDING_2D,&previous);
        if(!photo)glGenTextures(1,&photo);
        glBindTexture(GL_TEXTURE_2D,photo);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        int side=(w<h?w:h)/3;
        glCopyTexImage2D(GL_TEXTURE_2D,0,GL_RGB,(w-side)/2,(h-side)/2,side,side,0);
        glBindTexture(GL_TEXTURE_2D,previous);
    }
 }
 float t=(GetTickCount()-start)*.001f;
 float a=fminf(1,fminf(t,4-t)*4);a=a*a*(3-2*a);
 const float u=fminf(w/610.f,fmaxf(.82f,h/1080.f));
 const float x=w+2*u-334*u*a,y=26*u;
 const ImU32 dark=IM_COL32(7,6,6,238);
 d->AddRectFilledMultiColor({x,y},{x+312*u,y+66*u},dark,IM_COL32(5,4,4,196),IM_COL32(5,4,4,218),dark);
 if(photo)d->AddImage((ImTextureID)photo,{x+4*u,y+4*u},{x+62*u,y+62*u},{0,1},{1,0},IM_COL32(255,239,218,255));
 d->AddRect({x+4*u,y+4*u},{x+62*u,y+62*u},IM_COL32(208,194,163,148));
 d->AddLine({x+74*u,y+29*u},{x+111*u,y+29*u},cor(ACENTO_VIVO),2*u);
 d->AddText(ImGui::GetFont(),15*u,{x+74*u,y+8*u},IM_COL32(198,188,174,255),"ACHIEVEMENT UNLOCKED");
 d->AddText(ImGui::GetFont(),22*u,{x+74*u,y+33*u},IM_COL32(244,239,229,255),goals[id].name);

 }
 ImGui::Render();ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
}
