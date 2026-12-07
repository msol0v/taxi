/* SPDX-License-Identifier: MIT */
#include <stdint.h>
#include <string.h>
#include "xil_cache.h"
#include "xil_io.h"
#include "xil_printf.h"
#include "sleep.h"
#include "lwip/etharp.h"
#include "lwip/pbuf.h"
#include "lwip/sys.h"
#include "netif/ethernet.h"
#include "kr260_netif.h"
#include "kr260_platform.h"

#define DMA_BASE       0xA0000000U
#define TX_CR          0x00U
#define TX_SR          0x04U
#define TX_ADDR        0x18U
#define TX_LEN         0x28U
#define RX_CR          0x30U
#define RX_SR          0x34U
#define RX_ADDR        0x48U
#define RX_LEN         0x58U
#define RUN            1U
#define RESET          4U
#define HALTED         1U
#define IDLE           2U
#define SG             8U
#define ERROR_MASK     0x70U
#define IOC            0x1000U
#define IRQ_MASK       0x7000U
// Стандартный MTU 1500:
// #define BUFFER_SIZE    1600U
// Jumbo frame, MTU 9000: размер буфера DMA кратен 64 байтам.
#define BUFFER_SIZE    9216U
#define TX_QUEUE_SIZE  8U
#define TIMEOUT_MS     1000U

#if ETH_PAD_SIZE != 0
#error "This netif requires ETH_PAD_SIZE=0"
#endif

/* Буферы выровнены по строке кеша, чтобы сброс кеша RX не затронул соседние данные.
 * Адреса DDR для процессора и DMA здесь совпадают. */
static uint8_t rx_buffer[BUFFER_SIZE] __attribute__((aligned(64)));
static uint8_t tx_buffer[TX_QUEUE_SIZE][BUFFER_SIZE] __attribute__((aligned(64)));
static uint16_t tx_length[TX_QUEUE_SIZE];
static unsigned tx_head, tx_tail, tx_count;
static int tx_active, healthy;
static uint32_t tx_started, last_link_poll;
static uint32_t tx_packets, rx_packets, errors;
static struct netif *owner;

/* Выводит регистры DMA и счётчики пакетов в консоль */
void kr260_netif_dump(void)
{
    xil_printf("DMA TX CR/SR=%08x/%08x SA=%08x:%08x LEN=%u\r\n",
        Xil_In32(DMA_BASE + TX_CR), Xil_In32(DMA_BASE + TX_SR), Xil_In32(DMA_BASE + TX_ADDR+4), Xil_In32(DMA_BASE + TX_ADDR), Xil_In32(DMA_BASE + TX_LEN));
    xil_printf("DMA RX CR/SR=%08x/%08x DA=%08x:%08x LEN=%u\r\n",
        Xil_In32(DMA_BASE + RX_CR), Xil_In32(DMA_BASE + RX_SR), Xil_In32(DMA_BASE + RX_ADDR+4), Xil_In32(DMA_BASE + RX_ADDR), Xil_In32(DMA_BASE + RX_LEN));
    xil_printf("PL=%08x TX=%u RX=%u errors=%u queued=%u\r\n",
        Xil_In32(KR260_DIAG_BASE + KR260_DIAG_STATUS), tx_packets, rx_packets, errors, tx_count);
}

/* Сбрасывает оба канала DMA и проверяет их состояние. */
static int reset_dma(void)
{
    uint32_t started = sys_now();
    /* Сброс через TX_CR сбрасывает сразу оба канала: TX и RX. */
    Xil_Out32(DMA_BASE + TX_CR, RESET);
    while ((Xil_In32(DMA_BASE + TX_CR) | Xil_In32(DMA_BASE + RX_CR)) & RESET) {
        if ((uint32_t)(sys_now() - started) >= TIMEOUT_MS) return 0;
    }
    /* После сброса ждём HALTED и проверяем, что DMA работает без SG.
     * Нули во всех регистрах могут означать проблему доступа к DMA. */
    if ((Xil_In32(DMA_BASE + TX_SR) & (HALTED | SG)) != HALTED ||
        (Xil_In32(DMA_BASE + RX_SR) & (HALTED | SG)) != HALTED) return 0;
    Xil_Out32(DMA_BASE + TX_SR, IRQ_MASK);
    Xil_Out32(DMA_BASE + RX_SR, IRQ_MASK);
    return 1;
}

/* Отдаём буфер DMA для приёма следующего кадра. */
static int arm_rx(void)
{
    Xil_DCacheInvalidateRange((INTPTR)rx_buffer, sizeof(rx_buffer));
    Xil_Out32(DMA_BASE + RX_SR, IRQ_MASK);
    Xil_Out32(DMA_BASE + RX_ADDR, (uint32_t)(UINTPTR)rx_buffer);
    Xil_Out32(DMA_BASE + RX_ADDR + 4U, (uint32_t)((uint64_t)(UINTPTR)rx_buffer >> 32));
    Xil_Out32(DMA_BASE + RX_CR, RUN);
    /* Запись длины запускает приём. */
    Xil_Out32(DMA_BASE + RX_LEN, sizeof(rx_buffer));
    return (Xil_In32(DMA_BASE + RX_CR) & RUN) && !(Xil_In32(DMA_BASE + RX_SR) & (HALTED | ERROR_MASK));
}

/* Запускает TX и подготавливает RX к приёму пакета. */
static int start_channels(void)
{
    Xil_Out32(DMA_BASE + TX_CR, RUN);
    return (Xil_In32(DMA_BASE + TX_CR) & RUN) && !(Xil_In32(DMA_BASE + TX_SR) & (HALTED | ERROR_MASK)) && arm_rx();
}

/* Отправляет следующий пакет из очереди через DMA. */
static void tx_start(void)
{
    if (!healthy || tx_active || !tx_count) return;
    /* Перед запуском DMA записываем данные из кеша в DDR. */
    Xil_DCacheFlushRange((INTPTR)tx_buffer[tx_head], tx_length[tx_head]);
    Xil_Out32(DMA_BASE + TX_SR, IRQ_MASK);
    Xil_Out32(DMA_BASE + TX_ADDR, (uint32_t)(UINTPTR)tx_buffer[tx_head]);
    /* Старшие 32 бита адреса находятся в следующем регистре. */
    Xil_Out32(DMA_BASE + TX_ADDR + 4U, (uint32_t)((uint64_t)(UINTPTR)tx_buffer[tx_head] >> 32));
    Xil_Out32(DMA_BASE + TX_LEN, tx_length[tx_head]);
    tx_started = sys_now();
    tx_active = 1;
}

/* Копирует пакет lwIP в очередь на отправку. */
static err_t linkoutput(struct netif *netif, struct pbuf *p)
{
    if (!healthy || !netif_is_link_up(netif)) return ERR_IF;
    // Стандартный MTU 1500:
    // if (!p || p->tot_len < 14 || p->tot_len > 1518) return ERR_BUF;
    // Jumbo frame, MTU 9000: 14 байт Ethernet + 9000 байт IP.
    if (!p || p->tot_len < 14 || p->tot_len > 9014) return ERR_BUF;
    if (tx_count == TX_QUEUE_SIZE) return ERR_MEM;
    /* pbuf может быть цепочкой, собираем весь кадр в один буфер. */
    if (pbuf_copy_partial(p, tx_buffer[tx_tail], p->tot_len, 0) != p->tot_len)
        return ERR_BUF;
    tx_length[tx_tail] = p->tot_len;
    tx_tail = (tx_tail + 1U) % TX_QUEUE_SIZE;
    tx_count++;
    tx_start();
    /* Пакет уже скопирован в очередь, lwIP может освободить свой pbuf. */
    return ERR_OK;
}

/* После ошибки сбрасывает DMA и заново запускает оба канала. */
static err_t recover(struct netif *netif, const char *reason)
{
    xil_printf("DMA recovery: %s\r\n", reason);
    errors++;
    kr260_netif_dump();
    healthy = 0;
    netif_set_link_down(netif);
    /* Сначала сбрасываем DMA, затем убираем остатки кадров из FIFO.
     * До завершения сброса DMA не блокируем поток сбросом FIFO. */
    if (!reset_dma()) {
        xil_printf("ERROR: DMA reset failed; reload bitstream/application\r\n");
        return ERR_IF;
    }
    Xil_Out32(KR260_DIAG_BASE + KR260_DIAG_CONTROL, KR260_DIAG_FIFO_RESET);
    usleep(10);
    tx_head = tx_tail = tx_count = 0;
    tx_active = 0;
    Xil_Out32(KR260_DIAG_BASE + KR260_DIAG_CONTROL, 0);
    usleep(10);
    healthy = start_channels();
    if (!healthy) xil_printf("ERROR: DMA restart failed\r\n");
    last_link_poll = sys_now() - 100U;
    return ERR_IF;
}

/* Проверяет DMA внутренней петлёй при запуске. */
static int selftest(void)
{
    /* При старте проверяем путь DDR -> DMA TX -> DMA RX -> DDR.
     * Петля включена в FPGA в обход MAC, в SFP эти пакеты не уходят. */
    static const unsigned lengths[] = {60, 65, 1514};
    unsigned k, i;
    for (k = 0; k < sizeof(lengths)/sizeof(lengths[0]); k++) {
        unsigned len = lengths[k];
        uint32_t started;
        for (i = 0; i < len; i++) tx_buffer[0][i] = (uint8_t)(i * 37U + k);
        memset(rx_buffer, 0, sizeof(rx_buffer));
        Xil_DCacheFlushRange((INTPTR)rx_buffer, sizeof(rx_buffer));
        if (!arm_rx()) return 0;
        Xil_Out32(DMA_BASE + TX_CR, RUN);
        Xil_Out32(DMA_BASE + TX_SR, IRQ_MASK);
        Xil_DCacheFlushRange((INTPTR)tx_buffer[0], len);
        Xil_Out32(DMA_BASE + TX_ADDR, (uint32_t)(UINTPTR)tx_buffer[0]);
        Xil_Out32(DMA_BASE + TX_ADDR + 4U, (uint32_t)((uint64_t)(UINTPTR)tx_buffer[0] >> 32));
        Xil_Out32(DMA_BASE + TX_LEN, len);
        started = sys_now();
        while (!(Xil_In32(DMA_BASE + TX_SR) & IOC) || !(Xil_In32(DMA_BASE + RX_SR) & IOC)) {
            if ((Xil_In32(DMA_BASE + TX_SR) | Xil_In32(DMA_BASE + RX_SR)) & ERROR_MASK) return 0;
            if ((uint32_t)(sys_now() - started) >= TIMEOUT_MS) return 0;
        }
        Xil_DCacheInvalidateRange((INTPTR)rx_buffer, sizeof(rx_buffer));
        if (Xil_In32(DMA_BASE + RX_LEN) != len || memcmp(rx_buffer, tx_buffer[0], len)) return 0;
    }
    xil_printf("DMA loopback PASS: 60, 65, 1514 bytes\r\n");
    return 1;
}

/* Настраивает DMA, проверяет передачу и регистрирует интерфейс lwIP. */
err_t kr260_netif_init(struct netif *netif)
{
    uint32_t value;
    if (!netif || owner) return ERR_ARG;
    value = Xil_In32(KR260_DIAG_BASE + KR260_DIAG_STATUS);
    if ((value & 0xFF000000U) != KR260_DIAG_ID) {
        xil_printf("ERROR: wrong bitstream or PS/PL bus width: PL=%08x (expected A1xxxxxx)\r\n", value);
        return ERR_IF;
    }
    Xil_Out32(KR260_DIAG_BASE + KR260_DIAG_CONTROL, KR260_DIAG_FIFO_RESET);
    if (!reset_dma()) {
        xil_printf("ERROR: DMA reset/readback failed\r\n");
        kr260_netif_dump();
        return ERR_IF;
    }
    /* Проверяем запись и чтение адресных регистров.
     * Длину пока не записываем, чтобы не запустить передачу. */
    Xil_Out32(DMA_BASE + TX_ADDR, (uint32_t)(UINTPTR)tx_buffer[0]);
    Xil_Out32(DMA_BASE + TX_ADDR + 4U, (uint32_t)((uint64_t)(UINTPTR)tx_buffer[0] >> 32));
    Xil_Out32(DMA_BASE + RX_ADDR, (uint32_t)(UINTPTR)rx_buffer);
    Xil_Out32(DMA_BASE + RX_ADDR + 4U, (uint32_t)((uint64_t)(UINTPTR)rx_buffer >> 32));
    if (Xil_In32(DMA_BASE + TX_ADDR) != (uint32_t)(UINTPTR)tx_buffer[0] ||
        Xil_In32(DMA_BASE + RX_ADDR) != (uint32_t)(UINTPTR)rx_buffer) {
        xil_printf("ERROR: DMA address register readback failed\r\n");
        return ERR_IF;
    }
    Xil_Out32(KR260_DIAG_BASE + KR260_DIAG_CONTROL, KR260_DIAG_LOOPBACK);
    usleep(10);
    if (!selftest()) {
        xil_printf("ERROR: DMA loopback failed (DDR/AXI path, before SFP)\r\n");
        kr260_netif_dump();
        (void)reset_dma();
        Xil_Out32(KR260_DIAG_BASE + KR260_DIAG_CONTROL, KR260_DIAG_FIFO_RESET);
        return ERR_IF;
    }
    if (!reset_dma()) return ERR_IF;
    Xil_Out32(KR260_DIAG_BASE + KR260_DIAG_CONTROL, KR260_DIAG_FIFO_RESET);
    usleep(10);
    Xil_Out32(KR260_DIAG_BASE + KR260_DIAG_CONTROL, 0);
    usleep(10);
    if (!start_channels()) return ERR_IF;

    netif->name[0] = 's'; netif->name[1] = 'f';
    netif->output = etharp_output;
    netif->linkoutput = linkoutput;
    // Стандартный MTU 1500:
    // netif->mtu = 1500;
    // Jumbo frame:
    netif->mtu = 9000;
    netif->hwaddr_len = ETH_HWADDR_LEN;
    const uint8_t mac[6] = {0x02,0x26,0x00,0x10,0x00,0x01};
    memcpy(netif->hwaddr, mac, sizeof(mac));
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP;
    owner = netif;
    healthy = 1;
    last_link_poll = sys_now() - 100U;
    xil_printf("DMA ready; waiting for SFP 10G link. PL=%08x\r\n", Xil_In32(KR260_DIAG_BASE + KR260_DIAG_STATUS));
    return ERR_OK;
}

/* Обрабатывает TX, RX и изменение состояния SFP. */
err_t kr260_netif_poll(struct netif *netif)
{
    uint32_t tx, rx, now;
    /* За один вызов обрабатываем не больше восьми кадров, чтобы вернуться в main. */
    unsigned budget = 8;
    if (!healthy || netif != owner) return ERR_IF;
    tx = Xil_In32(DMA_BASE + TX_SR); rx = Xil_In32(DMA_BASE + RX_SR);
    if ((tx | rx) & (ERROR_MASK | HALTED)) return recover(netif, "channel error/halted");
    now = sys_now();
    if (tx_active) {
        if (tx & IOC) {
            Xil_Out32(DMA_BASE + TX_SR, IRQ_MASK);
            tx_active = 0;
            tx_head = (tx_head + 1U) % TX_QUEUE_SIZE;
            tx_count--;
            tx_packets++;
        } else if ((uint32_t)(now - tx_started) >= TIMEOUT_MS) {
            return recover(netif, "MM2S timeout");
        }
    }
    if ((uint32_t)(now - last_link_poll) >= 100U) {
        uint32_t state = Xil_In32(KR260_DIAG_BASE + KR260_DIAG_STATUS);
        /* Линк поднят, модуль вставлен, нет LOS, TX fault и активных сбросов. */
        int up = (state & 0x3FU) == KR260_LINK_OK;
        last_link_poll = now;
        if (up && !netif_is_link_up(netif)) {
            xil_printf("SFP link UP: 10GBASE-R; ping 192.168.100.1\r\n");
            netif_set_link_up(netif); /* lwIP поставит объявление ARP в очередь TX. */
        } else if (!up && netif_is_link_up(netif)) {
            xil_printf("SFP link DOWN: PL=%08x\r\n", state);
            netif_set_link_down(netif);
        }
    }
    tx_start();
    while (budget--) {
        rx = Xil_In32(DMA_BASE + RX_SR);
        if (rx & (ERROR_MASK | HALTED)) return recover(netif, "RX error");
        if (!(rx & IOC)) break;
        uint32_t length = Xil_In32(DMA_BASE + RX_LEN);
        struct pbuf *p = NULL;
        /* DMA записал данные в DDR, старую копию в кеше больше не используем. */
        Xil_DCacheInvalidateRange((INTPTR)rx_buffer, sizeof(rx_buffer));
        // Стандартный MTU 1500:
        // if (length >= 14U && length <= 1518U) {
        // Jumbo frame, MTU 9000: кадр без VLAN и FCS.
        if (length >= 14U && length <= 9014U) {
            p = pbuf_alloc(PBUF_RAW, (u16_t)length, PBUF_POOL);
            if (p && pbuf_take(p, rx_buffer, (u16_t)length) != ERR_OK) {
                pbuf_free(p); p = NULL;
            }
        }
        /* Пакет уже скопирован в pbuf. Снова включаем приём до вызова lwIP,
         * так как обработка пакета может сразу вызвать отправку ответа. */
        if (!arm_rx()) {
            if (p) pbuf_free(p);
            return recover(netif, "RX rearm failed");
        }
        if (p) {
            rx_packets++;
            if (netif->input(p, netif) != ERR_OK) pbuf_free(p);
        }
    }
    return ERR_OK;
}
