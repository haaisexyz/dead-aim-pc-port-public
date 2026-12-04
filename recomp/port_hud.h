#pragma once
#include <stdint.h>

enum { HUD_VISIBLE = 1, HUD_RELOADING = 2 };

typedef struct {
    uint16_t loaded, reserve;
    uint8_t weapon, condition, health, flags;
} PortHud;

#ifdef __cplusplus
extern "C" {
#endif
extern int g_port_hud;
PortHud mod_hud_frame(void);
void imgui_draw_hud(const PortHud* hud, int width, int height);
#ifdef __cplusplus
}
#endif
