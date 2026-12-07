/* SPDX-License-Identifier: MIT */

#include <stdint.h>

#include "lwip/arch.h"
#include "xtime_l.h"

/* lwIP NO_SYS timer clock in milliseconds, backed by the A53 global timer. */
u32_t sys_now(void)
{
    XTime ticks;
    uint64_t frequency;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    XTime_GetTime(&ticks);

    return (u32_t)(((ticks / frequency) * 1000U) +
                   (((ticks % frequency) * 1000U) / frequency));
}
