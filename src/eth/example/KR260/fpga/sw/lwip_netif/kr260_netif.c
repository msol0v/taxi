/* SPDX-License-Identifier: MIT */
#include <stdint.h>
#include <string.h>
#include "xil_cache.h"
#include "xparameters.h"
#include "xil_io.h"
#include "xil_printf.h"
#include "sleep.h"
#include "lwip/etharp.h"
#include "lwip/pbuf.h"
#include "lwip/sys.h"
#include "netif/ethernet.h"
#include "kr260_netif.h"
#include "kr260_platform.h"

#define DMA_BASE       XPAR_AXIDMA_0_BASEADDR
#define TX             0x00U
#define RX             0x30U
#define CR             0x00U
#define SR             0x04U
#define CURRENT        0x08U
#define TAIL           0x10U
#define RUN            1U
#define RESET          4U
#define HALTED         1U
#define SG             8U
#define DMA_ERRORS     0x770U
#define COMPLETE       0x80000000U
#define BD_ERRORS      0x70000000U
#define SOF            0x08000000U
#define EOF_FRAME      0x04000000U
#define LENGTH_MASK    0x007FFFFFU
#define BUFFER_SIZE    9216U
#define FRAME_MAX      9014U
#define TX_COUNT       64U
#define RX_COUNT       16U
#define RX_BUFFERS     32U
#define TIMEOUT_MS     1000U

/* Эти настройки влияют на формат BD, порядок MMIO и допустимость pbuf-адресов. */
#if !XPAR_AXIDMA_0_INCLUDE_SG || !XPAR_AXIDMA_0_INCLUDE_MM2S_DRE || \
    !XPAR_AXIDMA_0_INCLUDE_S2MM_DRE || XPAR_AXIDMA_0_SG_INCLUDE_STSCNTRL_STRM || \
    XPAR_AXIDMA_0_ENABLE_MULTI_CHANNEL || XPAR_AXIDMA_0_c_addr_width != 40 || \
    XPAR_AXIDMA_0_c_sg_length_width != 23
#error "Update BSP: requires single-channel SG DMA, DRE, 40-bit addresses, 23-bit length"
#endif

#if ETH_PAD_SIZE != 0 || !LWIP_SUPPORT_CUSTOM_PBUF || !NO_SYS
#error "Requires ETH_PAD_SIZE=0, LWIP_SUPPORT_CUSTOM_PBUF=1 and NO_SYS=1"
#endif

/* Один BD занимает целую строку кеша. Метаданные CPU хранятся отдельно.
 * DDR отображена одинаково для CPU и DMA; нужны DRE обоих каналов. */
struct descriptor {
    uint32_t next, next_hi, buffer, buffer_hi, reserved[2], control, status;
    uint32_t app[5], padding[3];
} __attribute__((aligned(64)));
struct rx_buffer {
    struct pbuf_custom custom;
    unsigned busy;
    uint8_t data[BUFFER_SIZE] __attribute__((aligned(64)));
};
static struct descriptor tx_bd[TX_COUNT], rx_bd[RX_COUNT];
static struct pbuf *tx_packet[TX_COUNT];
static struct rx_buffer buffers[RX_BUFFERS];
static struct rx_buffer *rx_buffer[RX_COUNT];
static unsigned tx_head, tx_tail, tx_used, rx_head, rx_tail, rx_used;
static uint32_t tx_progress, last_link_poll, tx_packets, rx_packets, errors, input_drops;
static uint32_t diag_control_bits;
static struct netif *owner;
static int healthy;
_Static_assert(sizeof(struct descriptor) == 64, "BD must occupy 64 bytes");

/* В этой конфигурации адреса DMA 40-битные. Запись TAIL_MSB фиксирует
 * весь адрес и запускает SG: сначала младшее слово, затем старшее (PG021). */
static void address(unsigned reg, const void *p)
{
    uint64_t a = (UINTPTR)p;
    Xil_Out32(DMA_BASE + reg, (uint32_t)a);
    Xil_Out32(DMA_BASE + reg + 4, (uint32_t)(a >> 32));
}

static void prepare(struct descriptor *bd, void *payload, uint32_t control)
{
    uint64_t a = (UINTPTR)payload;
    bd->buffer = (uint32_t)a;
    bd->buffer_hi = (uint32_t)(a >> 32);
    bd->control = control;
    bd->status = 0;
    Xil_DCacheFlushRange((INTPTR)bd, sizeof(*bd));
}

static uint32_t status(struct descriptor *bd)
{
    Xil_DCacheInvalidateRange((INTPTR)bd, sizeof(*bd));
    return bd->status;
}

static void ring_init(struct descriptor *ring, unsigned count)
{
    unsigned i;
    memset(ring, 0, count * sizeof(*ring));
    for (i = 0; i < count; i++) {
        uint64_t next = (UINTPTR)&ring[(i + 1) % count];
        ring[i].next = (uint32_t)next;
        ring[i].next_hi = (uint32_t)(next >> 32);
    }
    Xil_DCacheFlushRange((INTPTR)ring, count * sizeof(*ring));
}

/* Страницы диагностического GPIO: 0 — состояние, 1..6 — счётчики PL. */
static uint32_t diag_read(unsigned page)
{
    Xil_Out32(KR260_DIAG_BASE + KR260_DIAG_CONTROL,
              diag_control_bits | (page << 2));
    return Xil_In32(KR260_DIAG_BASE + KR260_DIAG_STATUS);
}

void kr260_netif_dump(void)
{
    static uint32_t previous[7];
    static uint32_t previous_cpu, previous_drop;
    uint32_t value[7];
    unsigned i, pending = 0, free_buffers = 0;
    for (i = 0; i < 7; i++) value[i] = diag_read(i);
    Xil_Out32(KR260_DIAG_BASE + KR260_DIAG_CONTROL, diag_control_bits);
    for (i = 0; i < rx_used; i++)
        if (status(&rx_bd[(rx_head + i) % RX_COUNT]) & COMPLETE) pending++;
    for (i = 0; i < RX_BUFFERS; i++)
        if (!buffers[i].busy) free_buffers++;
    xil_printf("RX since report MAC=%u bad=%u FIFO=%u ovf=%u DMA=%u CPU=%u drop=%u stall=%u pend=%u free=%u SR=%08x\r\n",
        value[1] - previous[1], value[2] - previous[2],
        value[3] - previous[3], value[4] - previous[4],
        value[5] - previous[5], rx_packets - previous_cpu,
        input_drops - previous_drop, value[6] - previous[6], pending, free_buffers,
        Xil_In32(DMA_BASE + RX + SR));
    for (i = 0; i < 7; i++) previous[i] = value[i];
    previous_cpu = rx_packets;
    previous_drop = input_drops;
}

static int reset_dma(void)
{
    uint32_t started = sys_now();
    Xil_Out32(DMA_BASE + TX + CR, RESET);
    while ((Xil_In32(DMA_BASE + TX + CR) | Xil_In32(DMA_BASE + RX + CR)) & RESET)
        if ((uint32_t)(sys_now() - started) >= TIMEOUT_MS) return 0;
    return (Xil_In32(DMA_BASE + TX + SR) & (HALTED | SG)) == (HALTED | SG) &&
           (Xil_In32(DMA_BASE + RX + SR) & (HALTED | SG)) == (HALTED | SG);
}

/* Вызывается только после последнего pbuf_free, в том числе после TX echo.
 * Обслуживание колец выполняется в poll, а не внутри callback lwIP. */
static void rx_free(struct pbuf *p)
{
    ((struct rx_buffer *)p)->busy = 0;
}

static void rx_refill(void)
{
    struct descriptor *last = NULL;
    unsigned i;
    while (rx_used < RX_COUNT) {
        struct rx_buffer *b = NULL;
        for (i = 0; i < RX_BUFFERS; i++)
            if (!buffers[i].busy) { b = &buffers[i]; break; }
        if (!b) break; /* lwIP удерживает буферы: ждём, не перезаписываем их. */
        b->custom.custom_free_function = rx_free;
        if (!pbuf_alloced_custom(PBUF_RAW, BUFFER_SIZE, PBUF_REF,
                                &b->custom, b->data, sizeof(b->data))) break;
        b->busy = 1;
        rx_buffer[rx_tail] = b;
        Xil_DCacheInvalidateRange((INTPTR)b->data, sizeof(b->data));
        last = &rx_bd[rx_tail];
        prepare(last, b->data, BUFFER_SIZE);
        rx_tail = (rx_tail + 1) % RX_COUNT;
        rx_used++;
    }
    if (last) address(RX + TAIL, last);
}

/* Только завершённые BD можно повторно использовать или освобождать. */
static int tx_reap(void)
{
    while (tx_used) {
        uint32_t s = status(&tx_bd[tx_head]);
        if (s & BD_ERRORS) return 0;
        if (!(s & COMPLETE)) break;
        if (tx_packet[tx_head]) {
            pbuf_free(tx_packet[tx_head]);
            tx_packet[tx_head] = NULL;
            tx_packets++;
        }
        tx_head = (tx_head + 1) % TX_COUNT;
        tx_used--;
        tx_progress = sys_now();
    }
    return !tx_used || (uint32_t)(sys_now() - tx_progress) < TIMEOUT_MS;
}

static err_t linkoutput(struct netif *netif, struct pbuf *p)
{
    struct pbuf *q, *held;
    unsigned count = 0, bytes = 0, copy = 0, first, last = 0;
    if (!healthy || netif != owner || !netif_is_link_up(netif)) return ERR_IF;
    if (!p || p->tot_len < 14 || p->tot_len > FRAME_MAX) return ERR_BUF;
    if (!tx_reap()) return ERR_IF;
    for (q = p; q; q = q->next) {
        if (q->len) count++;
        bytes += q->len;
        /* Наш RX принадлежит драйверу, его можно удержать даже как PBUF_REF. */
        if (PBUF_NEEDS_COPY(q) && !((q->flags & PBUF_FLAG_IS_CUSTOM) &&
            ((struct pbuf_custom *)q)->custom_free_function == rx_free)) copy = 1;
    }
    if (bytes != p->tot_len || !count) return ERR_BUF;
    if ((copy ? 1U : count) > TX_COUNT - tx_used) return ERR_MEM;
    /* Внешний PBUF_REF может исчезнуть сразу после send: только он требует копии. */
    held = copy ? pbuf_clone(PBUF_RAW, PBUF_RAM, p) : p;
    if (!held) return ERR_MEM;
    if (!copy) pbuf_ref(held);
    first = tx_tail;
    for (q = held; q; q = q->next) {
        if (!q->len) continue;
        uint32_t control = q->len;
        if (tx_tail == first) control |= SOF;
        /* Нулевые хвостовые фрагменты допустимы. */
        if (q->tot_len == q->len) control |= EOF_FRAME;
        Xil_DCacheFlushRange((INTPTR)q->payload, q->len);
        prepare(&tx_bd[tx_tail], q->payload, control);
        last = tx_tail;
        tx_tail = (tx_tail + 1) % TX_COUNT;
        tx_used++;
    }
    tx_packet[last] = held;
    if (tx_used == (copy ? 1U : count)) tx_progress = sys_now();
    address(TX + TAIL, &tx_bd[last]);
    return ERR_OK;
}

/* После успешного сброса DMA больше не обращается к буферам. Пакеты,
 * уже переданные lwIP, остаются занятыми до их обычного pbuf_free. */
static int start_dma(void)
{
    unsigned i;
    if (!reset_dma()) return 0;
    for (i = 0; i < TX_COUNT; i++) {
        if (tx_packet[i]) pbuf_free(tx_packet[i]);
        tx_packet[i] = NULL;
    }
    for (i = 0; i < RX_COUNT; i++) {
        if (rx_buffer[i]) pbuf_free(&rx_buffer[i]->custom.pbuf);
        rx_buffer[i] = NULL;
    }
    tx_head = tx_tail = tx_used = rx_head = rx_tail = rx_used = 0;
    diag_control_bits = KR260_DIAG_FIFO_RESET;
    Xil_Out32(KR260_DIAG_BASE + KR260_DIAG_CONTROL, diag_control_bits);
    usleep(10);
    ring_init(tx_bd, TX_COUNT);
    ring_init(rx_bd, RX_COUNT);
    address(TX + CURRENT, tx_bd);
    address(RX + CURRENT, rx_bd);
    Xil_Out32(DMA_BASE + TX + CR, RUN);
    Xil_Out32(DMA_BASE + RX + CR, RUN);
    /* RS снимает Halted не мгновенно; TAIL подаём только после запуска. */
    uint32_t started = sys_now();
    while ((Xil_In32(DMA_BASE + TX + SR) | Xil_In32(DMA_BASE + RX + SR)) & HALTED)
        if ((uint32_t)(sys_now() - started) >= TIMEOUT_MS) return 0;
    rx_refill();
    diag_control_bits = 0;
    Xil_Out32(KR260_DIAG_BASE + KR260_DIAG_CONTROL, diag_control_bits);
    return 1;
}

/* Проверяем SG, цепочки pbuf и DRE через внутреннюю петлю PL до работы с SFP. */
static int selftest(struct netif *netif)
{
    static const unsigned lengths[] = {60, 65, 1514, FRAME_MAX};
    unsigned k, i;
    for (k = 0; k < sizeof(lengths) / sizeof(lengths[0]); k++) {
        struct pbuf *p = pbuf_alloc(PBUF_RAW, 31, PBUF_RAM);
        struct pbuf *q = pbuf_alloc(PBUF_RAW, lengths[k] - 31, PBUF_RAM);
        uint32_t started = sys_now(), s;
        if (!p || !q) {
            if (p) pbuf_free(p);
            if (q) pbuf_free(q);
            return 0;
        }
        for (i = 0; i < 31; i++) ((uint8_t *)p->payload)[i] = (uint8_t)i;
        for (i = 31; i < lengths[k]; i++) ((uint8_t *)q->payload)[i - 31] = (uint8_t)i;
        pbuf_cat(p, q);
        if (linkoutput(netif, p) != ERR_OK) { pbuf_free(p); return 0; }
        pbuf_free(p);
        do {
            s = status(&rx_bd[rx_head]);
            if (!tx_reap() || (s & BD_ERRORS) ||
                ((Xil_In32(DMA_BASE + TX + SR) | Xil_In32(DMA_BASE + RX + SR)) & DMA_ERRORS) ||
                (uint32_t)(sys_now() - started) >= TIMEOUT_MS) return 0;
        } while (!(s & COMPLETE) || tx_used);
        if ((s & (SOF | EOF_FRAME | LENGTH_MASK)) != (SOF | EOF_FRAME | lengths[k])) return 0;
        Xil_DCacheInvalidateRange((INTPTR)rx_buffer[rx_head]->data, BUFFER_SIZE);
        for (i = 0; i < lengths[k]; i++)
            if (rx_buffer[rx_head]->data[i] != (uint8_t)i) return 0;
        pbuf_free(&rx_buffer[rx_head]->custom.pbuf);
        rx_buffer[rx_head] = NULL;
        rx_head = (rx_head + 1) % RX_COUNT;
        rx_used--;
        rx_refill();
    }
    xil_printf("DMA SG loopback PASS: 60, 65, 1514, 9014 bytes\r\n");
    return 1;
}

static err_t recover(struct netif *netif)
{
    errors++;
    healthy = 0;
    kr260_netif_dump();
    netif_set_link_down(netif);
    healthy = start_dma();
    last_link_poll = sys_now() - 100U;
    return ERR_IF;
}

err_t kr260_netif_init(struct netif *netif)
{
    const uint8_t mac[6] = {0x02, 0x26, 0x00, 0x10, 0x00, 0x01};
    if (!netif || owner) return ERR_ARG;
    uint32_t pl_status = Xil_In32(KR260_DIAG_BASE + KR260_DIAG_STATUS);
    if ((pl_status & 0xFF000000U) != KR260_DIAG_ID) {
        xil_printf("ERROR: PL ID: read %08x at %08x, expected A2xxxxxx; check bitstream\r\n",
                   pl_status, KR260_DIAG_BASE + KR260_DIAG_STATUS);
        return ERR_IF;
    }
    if (!start_dma()) {
        xil_printf("ERROR: DMA SG reset failed; check bitstream and M_AXI_SG\r\n");
        return ERR_IF;
    }
    netif->name[0] = 's'; netif->name[1] = 'f';
    netif->output = etharp_output;
    netif->linkoutput = linkoutput;
    netif->mtu = 9000;
    netif->hwaddr_len = ETH_HWADDR_LEN;
    memcpy(netif->hwaddr, mac, sizeof(mac));
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP;
    owner = netif;
    healthy = 1;
    netif->flags |= NETIF_FLAG_LINK_UP;
    diag_control_bits = KR260_DIAG_LOOPBACK;
    Xil_Out32(KR260_DIAG_BASE + KR260_DIAG_CONTROL, diag_control_bits);
    usleep(10);
    int passed = selftest(netif);
    netif->flags &= (u8_t)~NETIF_FLAG_LINK_UP;
    healthy = 0;
    if (!passed) {
        xil_printf("ERROR: DMA SG loopback failed\r\n");
        kr260_netif_dump();
        /* При неудачном сбросе память остаётся закреплена за DMA. */
        (void)reset_dma();
        diag_control_bits = KR260_DIAG_FIFO_RESET;
        Xil_Out32(KR260_DIAG_BASE + KR260_DIAG_CONTROL, diag_control_bits);
        return ERR_IF;
    }
    if (!start_dma()) return ERR_IF;
    tx_packets = rx_packets = 0;
    healthy = 1;
    last_link_poll = sys_now() - 100U;
    return ERR_OK;
}

err_t kr260_netif_poll(struct netif *netif)
{
    unsigned budget = 8;
    uint32_t now = sys_now();
    if (!healthy || netif != owner) return ERR_IF;
    if ((Xil_In32(DMA_BASE + TX + SR) | Xil_In32(DMA_BASE + RX + SR)) & (DMA_ERRORS | HALTED))
        return recover(netif);
    if (!tx_reap()) return recover(netif);
    if ((uint32_t)(now - last_link_poll) >= 100U) {
        uint32_t s = Xil_In32(KR260_DIAG_BASE + KR260_DIAG_STATUS);
        last_link_poll = now;
        if ((s & 0x3FU) == KR260_LINK_OK) netif_set_link_up(netif);
        else netif_set_link_down(netif);
    }
    while (budget-- && rx_used) {
        uint32_t s = status(&rx_bd[rx_head]);
        unsigned length = s & LENGTH_MASK;
        struct rx_buffer *b;
        struct pbuf *p;
        if (s & BD_ERRORS) return recover(netif);
        if (!(s & COMPLETE)) break;
        b = rx_buffer[rx_head];
        rx_buffer[rx_head] = NULL;
        rx_head = (rx_head + 1) % RX_COUNT;
        rx_used--;
        p = &b->custom.pbuf;
        Xil_DCacheInvalidateRange((INTPTR)b->data, sizeof(b->data));
        /* Jumbo помещается в один RX BD. Повреждённые и многобуферные кадры отбрасываем. */
        if ((s & (SOF | EOF_FRAME)) != (SOF | EOF_FRAME) || length < 14 || length > FRAME_MAX) {
            pbuf_free(p);
            errors++;
        } else {
            p->len = p->tot_len = (u16_t)length;
            rx_refill();
            rx_packets++;
            if (netif->input(p, netif) != ERR_OK) {
                input_drops++;
                pbuf_free(p);
            }
        }
    }
    rx_refill();
    return ERR_OK;
}
