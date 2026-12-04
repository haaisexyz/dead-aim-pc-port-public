// fsr_con.c — constantes do AMD FidelityFX FSR 1.0 calculadas no PC (ffx_a.h/ffx_fsr1.h em modo C;
// MIT, (c) 2021 Advanced Micro Devices, Inc.). Port nativo do Dead Aim por haaisexyz.
#include <stdint.h>
#include <math.h>
#include <string.h>
#define A_CPU 1
#include "terceiros/ffx_a.h"
#include "terceiros/ffx_fsr1.h"
void fsr_con_easu(uint32_t con[16], float iw, float ih, float ow, float oh) { FsrEasuCon(con, con + 4, con + 8, con + 12, iw, ih, iw, ih, ow, oh); }
void fsr_con_rcas(uint32_t con[16], float nitidez_stops) { memset(con, 0, 16 * 4); FsrRcasCon(con, nitidez_stops); }
