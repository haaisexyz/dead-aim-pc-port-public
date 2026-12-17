namespace logbook {
// 1 opens directly from the title, 2 returns to the settings page.
static int screen;
static void records(int filter,float s);
static void settings(){
 consume();
 if(!g_buscando && !g_simples && ImGui::Button("View achievements and statistics",{-1,42*g_s}))screen=2;
 auto toggle=[](unsigned bit,const char* name,const char* help){
    int enabled=((state.options&bit)!=0)^(bit<=2);
    if(l_chave(name,help,&enabled)){
        state.options^=bit;
        if(bit==1){head=tail;start=0;}
        save();
    }
 };
 if(g_simples){
    static int category;
    ImGui::Combo("Show",&category,"All\0Locked\0Unlocked\0Combat\0Exploration\0Equipment\0Story\0Statistics\0");
    records(category,g_s);
 }
 grupo("UNLOCK ALERTS");
 if(tabela("##alerts")){
    toggle(1,"Notifications","Show a message when you unlock an achievement.");
    toggle(2,"Sound","Play a sound when an achievement appears.");
    ImGui::EndTable();
 }
 grupo("ON-SCREEN TRACKERS");
 if(tabela("##trackers")){
    toggle(4,"Campaign timer","Show elapsed game time during the current campaign.");
    toggle(8,"Frame time graph","Show how long each frame takes to render during play.");
    ImGui::EndTable();
 }
}
static void records(int filter,float s){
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
 unsigned shown=0;
 auto d=ImGui::GetWindowDrawList();
 const float em=ImGui::GetFontSize();
 for(unsigned i=0;i<N;i++){
    bool on=state.unlocked(i)!=0,secret=!on&&hidden_goal(i);
    if((filter==1&&on)||(filter==2&&!on)||(filter>=3&&filter!=category_id(i)))continue;
    shown++;
    auto p=ImGui::GetCursorScreenPos();
    float w=ImGui::GetContentRegionAvail().x;
    float inset=3.8f*em;
    float content=w-inset-12*s;
    const char* desc=secret?"Hidden until unlocked.":goals[i].description;
    const char* name=secret?"Secret achievement":goals[i].name;
    float h=ImGui::CalcTextSize(desc,NULL,false,content).y+ImGui::CalcTextSize(name,NULL,false,content).y+3.6f*em;
    ImGui::Dummy({w,h});
    if(!ImGui::IsItemVisible())continue;
    bool hover=ImGui::IsItemHovered();
    ImU32 accent=cor(on||hover?F1_ACENTO:F1_SECUNDARIO);
    d->AddRectFilled(p,{p.x+w,p.y+h},cor(hover?ImVec4(.14f,.08f,.08f,1):F1_PAINEL));
    d->AddRectFilled(p,{p.x+2*s,p.y+h},accent);
    ImVec2 center(p.x+inset*.5f,p.y+h*.5f);
    d->AddCircle(center,1.28f*em,cor(F1_BORDA),32);
    badge(d,center,.86f*em,i,on);
    float x=p.x+inset,y=p.y+.48f*em;
    char tag[64],status[64]="Locked";
    snprintf(tag,sizeof tag,"%02u   /   %s",i+1,group(i));
    if(on){
        time_t t=state.unlocked(i);struct tm tm={};
        strcpy(status,"Unlocked");
        if(!localtime_s(&tm,&t))strftime(status,sizeof status,"Unlocked  %Y-%m-%d %H:%M",&tm);
    }else if(!secret && goals[i].target>1)snprintf(status,sizeof status,"%u / %u",state.progress(i),goals[i].target);
    if(ImGui::CalcTextSize(tag).x+ImGui::CalcTextSize(status).x+16*s<content)d->AddText({x,y},accent,tag);
    d->AddText({x+content-ImGui::CalcTextSize(status).x,y},accent,status);
    y+=1.26f*em;
    d->AddText(ImGui::GetFont(),em,{x,y},cor(TEXTO),name,NULL,content);
    y+=ImGui::CalcTextSize(name,NULL,false,content).y+.18f*em;
    d->AddText(ImGui::GetFont(),em,{x,y},cor(F1_SECUNDARIO),desc,NULL,content);
    if(!secret && goals[i].target>1){
        float v=on?1.f:float(state.progress(i))/goals[i].target;
        d->AddRectFilled({x,p.y+h-9*s},{x+content,p.y+h-6*s},cor(F1_BORDA));
        d->AddRectFilled({x,p.y+h-9*s},{x+content*v,p.y+h-6*s},cor(F1_ACENTO));
    }
 }
 if(!shown)ImGui::TextWrapped(filter==2?"No achievements unlocked yet. Select All to see your objectives.":"No locked achievements left.");
}
// A stamped service tag, drawn in local coordinates and tilted as a unit.
static void service_tag(ImDrawList* d,ImFont* face,ImVec2 center,float s,int id,bool earned){
 int first=d->VtxBuffer.Size;
 auto pos=[&](float x,float y){return ImVec2(center.x+x*s,center.y+y*s);};
 auto metal=[&](float v){return cor(ImVec4(v,v*.99f,v*.94f,1));};
 for(int i=0;i<33;i++){
    float x=-84-i*3.7f,y=-i*4.4f+.023f*i*i;
    d->AddCircleFilled(pos(x,y),3*s,metal(.19f),10);
    d->AddCircleFilled(pos(x-.5f,y-1),1.4f*s,metal(.65f),8);
 }
 d->AddRectFilled(pos(-101,-47),pos(109,59),cor(ImVec4(0,0,0,.65f)),21*s);
 d->AddRectFilled(pos(-105,-53),pos(105,53),metal(.14f),20*s);
 d->AddRect(pos(-105,-53),pos(105,53),metal(.69f),20*s,0,2*s);
 for(int i=-48;i<=48;i++){
    float edge=99-fmaxf(0,fabsf(float(i))-36)*.64f;
    float v=.21f+.13f*(1-i/48.f)+.065f*sinf(i*83.f);
    d->AddLine(pos(-edge,i),pos(edge,i),metal(v),1.4f*s);
 }
 d->AddRect(pos(-99,-47),pos(99,47),metal(.55f),15*s,0,1.4f*s);
 d->AddCircleFilled(pos(-84,0),7*s,metal(.03f));
 d->AddCircle(pos(-84,0),7*s,metal(.73f));
 char num[16];snprintf(num,sizeof num,"%02d",id+1);
 for(int pass=1;pass>=0;pass--){
    auto ink=pass?metal(.65f):metal(.065f);
    d->AddText(face,58*s,pos(-64,-30+pass),ink,num);
    espacado(d,face,15*s,pos(9,-22+pass),ink,"DEAD AIM",1*s);
 }
 for(int i=0;i<24;i++)d->AddLine(pos(10+i*3,2),pos(10+i*3,21),metal(.09f),s*(1+(i*7%5<2)));
 if(earned)d->AddLine(pos(-60,31),pos(80,31),cor(ACENTO_VIVO),3*s);
 float a=-.18f;
 for(int i=first;i<d->VtxBuffer.Size;i++){
    auto& v=d->VtxBuffer[i].pos;
    float x=v.x-center.x,y=v.y-center.y;
    v={center.x+x*cosf(a)-y*sinf(a),center.y+x*sinf(a)+y*cosf(a)};
 }
}
static bool archive(ImVec2 D,float,float font){
 consume();
 static int filter=0,selected=0;
 const float s=fminf(D.x/1280.f,D.y/720.f);
 const float w=1120*s,x=(D.x-w)*.5f,y=(D.y-620*s)*.5f,end=x+w;
 auto d=ImGui::GetWindowDrawList();
 auto face=g_hud_font?g_hud_font:ImGui::GetFont();
 auto light=cor(TEXTO),muted=cor(TEXTO,.66f),rule=cor(TEXTO,.24f),red=cor(ACENTO_VIVO);
 auto black=cor(ImVec4(0,0,0,.83f));
 d->AddRectFilledMultiColor({0,0},D,black,0,black,black);
 // Fine horizontal wear in the shadows.
 for(int i=0;i<360;i++){
    float v=i*D.y/360;
    d->AddLine({0,v},{D.x,v},cor(TEXTO,.008f+.009f*(1+sinf(i*73.f))));
 }
 ImGui::PushFont(face,21*s*font/ImGui::GetStyle().FontScaleDpi);
 ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{0,0});
 auto right=[&](const char* text,float rx,float ty,float size,ImU32 color){
    d->AddText(face,size*s,{rx-face->CalcTextSizeA(size*s,FLT_MAX,0,text).x,ty},color,text);
 };
 espacado(d,face,43*s,{x,y},light,"ACHIEVEMENTS",5*s);
 char label[96];
 unsigned total=state.progress(N-1)+(state.unlocked(N-1)!=0);
 snprintf(label,sizeof label,"%u / %d    UNLOCKED      %.1f%%",total,N,100.f*total/N);
 right(label,end,y+14*s,20,light);
 d->AddLine({x,y+59*s},{end,y+59*s},rule);
 d->AddLine({x,y+59*s},{x+w*total/N,y+59*s},red,2*s);
 const char* names[]={"All","Locked","Unlocked","Combat","Exploration","Equipment","Story","Statistics"};
 int old=filter;
 auto key=[](ImGuiKey k){return ImGui::IsKeyPressed(k);};
 if(key(ImGuiKey_Q))filter=(filter+7)%8;
 if(key(ImGuiKey_E))filter=(filter+1)%8;
 for(int i=0;i<8;i++){
    float l=x+i*w/8,top=y+62*s;
    ImGui::SetCursorScreenPos({l,top});
    if(ImGui::InvisibleButton(names[i],{w/8,48*s},ImGuiButtonFlags_EnableNav))filter=i;
    bool active=i==filter;
    float tw=face->CalcTextSizeA(21*s,FLT_MAX,0,names[i]).x;
    if(active){
        auto glow=cor(ACENTO,.42f);
        d->AddRectFilledMultiColor({l,top},{l+w/8,top+48*s},0,0,glow,glow);
        d->AddLine({l,top+48*s},{l+w/8,top+48*s},red,2*s);
    }
    d->AddText(face,21*s,{l+(w/8-tw)/2,top+14*s},active||ImGui::IsItemHovered()?light:muted,names[i]);
 }
 if(old!=filter)ui_som(1);
 float top=y+139*s,bottom=y+555*s,split=x+565*s;
 if(InterlockedCompareExchange(&failed,0,0)||InterlockedCompareExchange(&blocked,0,0)){
    d->AddText(face,18*s,{x,top},light,failed?"Progress could not be saved.":"Unlocks paused until restart (cheats active).");
    top+=30*s;
 }
 int ids[N],count=0;
 for(int i=0;i<N;i++){
    bool on=state.unlocked(i)!=0;
    if(filter==0||(filter==1&&!on)||(filter==2&&on)||(filter>=3&&!strcmp(names[filter],group(i))))ids[count++]=i;
 }
 if(old!=filter||selected>=count)selected=0;
 ImGui::SetCursorScreenPos({x,top});
 ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize,5*s);
 if(ImGui::BeginChild("##records",{filter==7?w:split-x,bottom-top})){
    auto list=ImGui::GetWindowDrawList();
    if(old!=filter)ImGui::SetScrollY(0);
    if(filter==7){
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{10*s,14*s});
        records(filter,s);
        ImGui::PopStyleVar();
    }else if(!count)ImGui::TextWrapped(filter==2?"No achievements unlocked yet.":"All achievements unlocked.");
    else{
        int page=(key(ImGuiKey_PageDown)||key(ImGuiKey_GamepadR1))-(key(ImGuiKey_PageUp)||key(ImGuiKey_GamepadL1));
        if(page)selected=(int)fminf(count-1,fmaxf(0,selected+page*7));
        for(int j=0;j<count;j++){
            int i=ids[j];bool on=state.unlocked(i)!=0,secret=!on&&hidden_goal(i);
            auto p=ImGui::GetCursorScreenPos();
            float row=52*s,r=split-17*s;
            ImGui::PushID(i);
            bool click=ImGui::InvisibleButton("##entry",{r-p.x,row},ImGuiButtonFlags_EnableNav);
            ImGui::PopID();
            auto delta=ImGui::GetIO().MouseDelta;
            if(click||(ImGui::IsItemHovered()&&(delta.x||delta.y))||(!page&&ImGui::IsItemFocused()&&ImGui::GetIO().NavVisible))selected=j;
            if(page&&selected==j){ImGui::SetScrollHereY(.5f);ImGui::SetKeyboardFocusHere(-1);}
            bool active=j==selected;
            if(active){
                auto tint=cor(ImVec4(.65f,.63f,.57f,.28f));
                list->AddRectFilledMultiColor(p,{r,p.y+row},tint,0,0,tint);
                list->AddRectFilled(p,{p.x+3*s,p.y+row},red);
            }
            list->AddLine({p.x,p.y+row},{r,p.y+row},rule);
            snprintf(label,sizeof label,"%02d",i+1);
            list->AddText(face,18*s,{p.x+17*s,p.y+17*s},on?cor(F1_ACENTO):muted,label);
            list->AddText(face,23*s*font,{p.x+67*s,p.y+(row-23*s*font)/2},active||on?light:muted,secret?"???":goals[i].name);
            if(on)strcpy(label,"Complete");
            else if(!secret&&goals[i].target>1)snprintf(label,sizeof label,"%u / %u",state.progress(i),goals[i].target);
            else strcpy(label,"Locked");
            list->AddText(face,17*s,{r-15*s-face->CalcTextSizeA(17*s,FLT_MAX,0,label).x,p.y+17*s},on?light:muted,label);
        }
    }
 }
 ImGui::EndChild();ImGui::PopStyleVar();
 if(count){
    int i=ids[selected];bool on=state.unlocked(i)!=0,secret=!on&&hidden_goal(i);
    float l=split+62*s;
    d->PushClipRect({l,top},{end,bottom},true);
    service_tag(d,face,{(l+end)/2,top+104*s},s,i,on);
    float ty=top+207*s;
    espacado(d,face,18*s,{l,ty},cor(F1_ACENTO),group(i),2*s);
    right(on?"UNLOCKED":"LOCKED",end,ty,17,muted);
    d->AddLine({l,ty+28*s},{end,ty+28*s},rule);
    d->AddText(face,33*s,{l,ty+42*s},light,secret?"Secret achievement":goals[i].name);
    d->AddText(face,21*s*font,{l,ty+90*s},light,secret?"Hidden until unlocked.":goals[i].description,NULL,end-l);
    if(on){
        time_t t=state.unlocked(i);struct tm tm={};
        if(!localtime_s(&tm,&t)){strftime(label,sizeof label,"%Y-%m-%d    %H:%M",&tm);right(label,end,bottom-26*s,18,muted);}
    }else if(!secret&&goals[i].target>1){
        float v=float(state.progress(i))/goals[i].target;
        d->AddLine({l,bottom-12*s},{end,bottom-12*s},rule,3*s);
        d->AddLine({l,bottom-12*s},{l+v*(end-l),bottom-12*s},red,3*s);
    }
    d->PopClipRect();
 }
 d->AddLine({x,bottom+21*s},{end,bottom+21*s},rule);
 right("Q / E     Category          PgUp / PgDn     Scroll",end,bottom+37*s,18,muted);
 ImGui::SetCursorScreenPos({x,bottom+25*s});
 bool back=ImGui::InvisibleButton("##archive_back",{145*s,40*s},ImGuiButtonFlags_EnableNav)||ImGui::IsMouseClicked(ImGuiMouseButton_Right)||key(ImGuiKey_GamepadFaceRight);
 d->AddText(face,20*s,{x,bottom+36*s},ImGui::IsItemHovered()?cor(F1_ACENTO):light,"Esc     Back");
 ImGui::PopStyleVar();ImGui::PopFont();
 return back;
}
}
