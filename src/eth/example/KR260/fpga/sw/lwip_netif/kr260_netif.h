/* SPDX-License-Identifier: MIT */
#ifndef KR260_NETIF_H
#define KR260_NETIF_H

#include "lwip/err.h"
#include "lwip/netif.h"

/* Регистрация: netif_add(..., kr260_netif_init, ethernet_input). */
err_t kr260_netif_init(struct netif *netif);

/* Вызывать из одного NO_SYS-цикла: RX, завершения TX, линк и восстановление.
 * После отправки pbuf можно освободить, но нельзя менять данные до завершения TX. */
err_t kr260_netif_poll(struct netif *netif);
void kr260_netif_dump(void);

#endif
