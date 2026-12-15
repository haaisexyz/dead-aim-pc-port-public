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
static const char* group(unsigned i){return i<3?"Combat":i<12?"Exploration":i<21||i==32?"Equipment":"Story";}
static void badge(ImDrawList* d,ImVec2 p,float r,unsigned id,bool on){
 ImU32 c=on?IM_COL32(242,180,97,255):IM_COL32(128,135,146,255);
 d->AddNgon(p,r,c,4+id%5,1.6f);
 for(int i=0;i<6;i++) if((id+1)&(1<<i)){
    float a=i*1.04719755f;
    d->AddCircleFilled(ImVec2(p.x+r*.48f*cosf(a),p.y+r*.48f*sinf(a)),r*.13f,c);
 }
}
static void panel(){
 consume();
 unsigned total=state.progress(N-1)+(state.date[N-1]!=0);
 ImGui::Text("ACHIEVEMENTS   %u / %d    %.1f%%",total,N,100.f*total/float(N));
 ImGui::ProgressBar(float(total)/float(N),ImVec2(-1,4),"");
 if(InterlockedCompareExchange(&failed,0,0))ImGui::TextUnformatted("Progress could not be saved.");
 bool toast=!(state.options&1),sound=!(state.options&2);
 if(ImGui::Checkbox("Notifications",&toast)){state.options^=1;head=tail;start=0;save();}
 ImGui::SameLine();
 if(ImGui::Checkbox("Sound",&sound)){state.options^=2;save();}
 bool timer=(state.options&4)!=0;
 if(ImGui::Checkbox("Campaign timer",&timer)){state.options^=4;save();}
 bool graph=(state.options&8)!=0;
 if(ImGui::Checkbox("Frame time graph",&graph)){state.options^=8;save();}
 if(InterlockedCompareExchange(&blocked,0,0))ImGui::TextWrapped("Unlocks paused until restart (developer mode or cheats).");
 static int filter;
 ImGui::SetNextItemWidth(-1);
 ImGui::Combo("##filter",&filter,"All\0Locked\0Unlocked\0Combat\0Exploration\0Equipment\0Story\0Statistics\0");
 if(filter==7){
    auto format_time=[](const char *name,unsigned s){
        ImGui::Text("%s   %02u:%02u:%02u",name,s/3600,(s/60)%60,s%60);
    };
    uint64_t run=InterlockedCompareExchange64(&campaign,0,0);
    if(run){
        ImGui::TextUnformatted("Current campaign");
        format_time("Game time",(unsigned)run);
        ImGui::Text("Enemies defeated   %u",(unsigned)(run>>32)&0x7fffffffu);
        AcquireSRWLockShared(&history_lock);
        CampaignRun history=displayed_run;
        ReleaseSRWLockShared(&history_lock);
        if(history.flags&RUN_KNOWN)
            ImGui::Text("Saves   %u\nHealing items used   %u",history.saves,history.heals);
        else ImGui::TextWrapped("Incomplete history. Run challenges are unavailable.");
        ImGui::Separator();
    }
    if(state.reserved[1])format_time("Best finish",state.reserved[1]);
    ImGui::Text("Lifetime\nDistinct enemies   %u\nRooms visited   %u\nWeapons equipped   %u",state.count(0,1024),state.count(1024,1280),state.count(1280,1288));return;
 }
 for(unsigned i=0;i<N;i++){
    bool on=state.date[i]!=0,secret=!on&&(i==11||i==19||i==21);
    if((filter==1&&on)||(filter==2&&!on)||(filter>=3&&filter!= (i<3?3:i<12?4:i<21||i==32?5:6))) continue;
    ImGui::Separator();
    float r=ImGui::GetFontSize();auto p=ImGui::GetCursorScreenPos();
    badge(ImGui::GetWindowDrawList(),ImVec2(p.x+r,p.y+r),r*.88f,i,on);
    ImGui::Indent(2.4f*r);
    ImGui::TextWrapped("%s  /  %s",group(i),secret?"Secret":goals[i].name);
    if(!secret) ImGui::TextWrapped("%s",goals[i].description);
    char label[48]="Locked";
    if(on){time_t t=state.date[i];struct tm tm={};if(!localtime_s(&tm,&t))strftime(label,sizeof label,"%Y-%m-%d %H:%M",&tm);}
    else if(goals[i].target>1) snprintf(label,sizeof label,"%u / %u",state.progress(i),goals[i].target);
    ImGui::ProgressBar(float(state.progress(i))/goals[i].target,ImVec2(-1,0),label);
    ImGui::Unindent(2.4f*r);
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
 if(head<tail && start && GetTickCount()-start>=4000){head++;start=0;}
 if(head==tail && !run && !graph)return;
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
 if(head<tail){
 unsigned id=queue[head];
 if(!start){start=GetTickCount();if(!(state.options&2))ui_som(1);}
 float t=(GetTickCount()-start)*.001f;
 float a=fminf(1,fminf(t,4-t)*4);a=a*a*(3-2*a);
 float x=w-450*s*a,y=20*s;
 d->AddRectFilled({x,y},{x+438*s,y+90*s},IM_COL32(18,20,24,244),5*s);
 d->AddRectFilled({x,y},{x+3*s,y+90*s},IM_COL32(195,49,43,255));
 badge(d,{x+38*s,y+45*s},24*s,id,true);
 const char* lines[]={group(id),goals[id].name,goals[id].description};
 for(int j=0;j<3;j++)d->AddText(ImGui::GetFont(),(j==1?20:15)*s,{x+78*s,y+(10+24*j)*s},j==0?IM_COL32(242,180,97,255):IM_COL32_WHITE,lines[j]);
 }
 ImGui::Render();ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
}
