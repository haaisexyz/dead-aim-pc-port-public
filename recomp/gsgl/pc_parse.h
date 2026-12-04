/* pc_parse.h — a parte usada pelo hdpack.c (cabeçalhos DDS/PNG), do recvx-enhanced-port (MIT,
   (c) 2026 aikatore and contributors; ver LICENSE_recvx-enhanced-port.txt). Port do Dead Aim por haaisexyz. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
static inline int pc_range_ok(uint64_t off, uint64_t len, uint64_t size) { return off <= size && len <= size - off; }
#define PC_HD_MAX_DIM 8192u
#define PC_HD_MAX_BYTES (384ull << 20)
typedef struct PcDds { uint32_t w, h, mips, off, dxgi, block, bgra; } PcDds;
int pc_dds_parse(const uint8_t* d, size_t avail, uint64_t n, PcDds* x);
uint64_t pc_dds_level(const PcDds* x, uint32_t k);
int pc_png_size(const uint8_t* d, size_t n, uint32_t* w, uint32_t* h);
FILE* pc_fopen(const char* utf8_path, const char* mode);
