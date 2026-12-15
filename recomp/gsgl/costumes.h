#pragma once
#include <stdint.h>

extern unsigned rda_costumes;
static inline unsigned costume_selection(void)
{
    return __atomic_load_n(&rda_costumes, __ATOMIC_RELAXED);
}
int costume_apply(uint32_t *rgba, unsigned w, unsigned h, unsigned selection);
