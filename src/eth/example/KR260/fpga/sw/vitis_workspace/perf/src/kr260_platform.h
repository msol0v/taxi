/* SPDX-License-Identifier: MIT */
#ifndef KR260_PLATFORM_H
#define KR260_PLATFORM_H
#include <stdint.h>
#define KR260_DIAG_BASE 0xA0010000U
#define KR260_DIAG_CONTROL 0x00U
#define KR260_DIAG_STATUS 0x08U
#define KR260_DIAG_ID 0xA1000000U
#define KR260_DIAG_LOOPBACK 1U
#define KR260_DIAG_FIFO_RESET 2U
#define KR260_LINK_OK 1U
/* Apply only the PS/PL settings needed by this bitstream, via resident ATF. */
int kr260_platform_init(void);
#endif
