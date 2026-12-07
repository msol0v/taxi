/* SPDX-License-Identifier: MIT */
#ifndef KR260_NETIF_H
#define KR260_NETIF_H

#include "lwip/err.h"
#include "lwip/netif.h"

/* Add with netif_add(..., kr260_netif_init, ethernet_input). */
err_t kr260_netif_init(struct netif *netif);

/* Service RX, the TX queue, link state and recovery from the NO_SYS loop. */
err_t kr260_netif_poll(struct netif *netif);
void kr260_netif_dump(void);

#endif
