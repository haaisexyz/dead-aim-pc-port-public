// Diagnostics consume the coordinates used by the input thread, including
// scripted pointer events. No second GetCursorPos on the rendering thread.
enum DebugScreen { DBG_TITLE, DBG_CARD, DBG_SLOTS, DBG_OPTIONS, DBG_INVENTORY, DBG_VIEW };
static void debug_areas(DebugScreen screen,float ix,float iy,float iw,float ih){
#ifndef MENU_TESTE
    static const bool enabled=getenv("RDA_POINTER_DEBUG")!=nullptr;
    if(!enabled || !dev_ativo())return;
    uint64_t sample=__atomic_load_n(&pointer_debug_sample,__ATOMIC_ACQUIRE);
    float xy[2];memcpy(xy,&sample,sizeof sample);
    float x=xy[0],y=xy[1],k=screen==DBG_TITLE?titulo_k(iw,ih):1.f;
    float origin=screen==DBG_TITLE && g_titulo_estado==20?0.f:320.f;
    x=origin+(x-origin)/k;
    auto p=[&](float a,float b){return ImVec2(ix+(origin+(a-origin)*k)*iw/640,iy+b*ih/480);};
    ImDrawList* d=ImGui::GetForegroundDrawList();
    int hit=-1,selected=-1;
    auto mark=[&](MenuBox b,int id){
        bool over=menu_contains(b,x,y);
        if(over)hit=id;
        d->AddRect(p(b.x0,b.y0),p(b.x1,b.y1),
            over?IM_COL32(40,255,135,255):IM_COL32(230,236,250,190),0,0,over?2.f:1.f);
    };
    auto answer=[&](float cy,int yes,int no){
        mark(menu_answer(1,cy),yes);mark(menu_answer(0,cy),no);
    };
    switch(screen){
    case DBG_TITLE:
        selected=title_extra?title_extra:g_titulo_cursor;
        for(int i=0;i<(g_titulo_estado==20?TITLE_QUIT+1:g_titulo_estado==22?3:0);i++){
            TitleRect r=title_rect(g_titulo_estado,i);
            mark({r.x-r.hw,r.y-r.hh,r.x+r.hw,r.y+r.hh},i);
        }
        break;
    case DBG_CARD:
        if(g_cartao_fase==3){selected=g_cartao_sim;answer(CARTAO_BOTAO_Y,1,0);}
        break;
    case DBG_SLOTS:
        if(carga_nativa() && g_carga_modo!=12){
            if(g_carga_prompt){selected=16+g_carga_sim;answer(CARGA_BOTAO_Y,17,16);}
            else{
                selected=g_carga_cursor;
                for(int i=0;i<7;i++)mark({CARGA_X0,CARGA_Y0+i*CARGA_DY,CARGA_X1,CARGA_Y0+(i+1)*CARGA_DY},i);
            }
        }
        break;
    case DBG_OPTIONS:
        if(g_opt_tela==6){selected=g_opt_perg;answer(OPT_PERG_BOTAO_Y,0,1);}
        else if(g_opt_tela){
            selected=g_opt_sub_foco;
            if(g_opt_tela==1 || g_opt_tela==2){mark(option_arrow(-1),-1);mark(option_arrow(1),1);}
            mark({OPT_VOLTA_X-OPT_VOLTA_W,OPT_VOLTA_Y-OPT_VOLTA_H,OPT_VOLTA_X+OPT_VOLTA_W,OPT_VOLTA_Y+OPT_VOLTA_H},2);
        }else{
            selected=g_opt_atual;
            for(int i=0;i<g_opt_n && i<16;i++){
                int id=g_opt_ids[i];
                mark(opt_row(opt_linha_y(i,id)),id);
            }
        }
        break;
    case DBG_INVENTORY:
        selected=g_inv_foco?g_inv_col<<8:g_inv_menu;
        for(int i=0;i<=INV_MAIN_MENU;i++)mark(inventory_row(i),i);
        if(!g_inv_pagina)for(int c=0;c<3;c++)for(int r=0;r<3;r++)mark(inventory_cell(c,r),((c+1)<<8)|r);
        break;
    case DBG_VIEW:
        selected=g_vista_mouse;
        mark(viewer_back,VISTA_VOLTA);
        for(int i=VISTA_ESQ;i<=(mv_visivel()?VISTA_BAIXO:VISTA_DIR);i++)
            mark(viewer_arrow(mv_visivel(),i),i);
        hit=vista_em(x,y,mv_visivel());
        break;
    }
    char label[120];snprintf(label,sizeof label,"x %.2f  y %.2f   hit %d   selected %d",x,y,hit,selected);
    d->AddRectFilled({4,4},{12+ImGui::CalcTextSize(label).x,10+ImGui::GetFontSize()},IM_COL32(0,0,0,220));
    d->AddText({8,7},IM_COL32_WHITE,label);
#endif
}
