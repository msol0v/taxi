/* SPDX-License-Identifier: MIT */
/* Runs the actual netif and actual lwIP, replacing only the DMA/MMIO and cache.
 * This verifies software behavior; it does not emulate physical PS/PL timing. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "lwip/init.h"
#include "lwip/ip4_addr.h"
#include "lwip/pbuf.h"
#include "netif/ethernet.h"
#include "../kr260_netif.c"

static uint32_t regs[32], gpio, ticks, link = 1;
static int zero_reads, hold_tx;
static unsigned reset_count;
static uint8_t captured[1600];
static unsigned captured_len, captured_count;
uint32_t sys_now(void) { return ticks++; }
void usleep(unsigned usec) { ticks += (usec + 999U) / 1000U; }
static uint8_t *buffer_at(unsigned reg)
{
    return (uint8_t *)(uintptr_t)((uint64_t)regs[reg/4] | ((uint64_t)regs[reg/4+1] << 32));
}
static void finish_tx(void)
{
    unsigned len = regs[TX_LEN/4];
    assert(len && len <= sizeof(captured));
    if (gpio & KR260_DIAG_LOOPBACK) {
        assert(regs[RX_CR/4] & RUN);
        assert(regs[RX_LEN/4] >= len);
        memcpy(buffer_at(RX_ADDR), buffer_at(TX_ADDR), len);
        regs[RX_LEN/4] = len;
        regs[RX_SR/4] = IOC | IDLE;
    } else {
        memcpy(captured, buffer_at(TX_ADDR), len);
        captured_len = len;
        captured_count++;
    }
    regs[TX_SR/4] = IOC | IDLE;
}
uint32_t Xil_In32(UINTPTR a)
{
    if (a == KR260_DIAG_BASE + KR260_DIAG_STATUS)
        return KR260_DIAG_ID | (link ? 1U : 0U) | 0x40U;
    if (a == KR260_DIAG_BASE) return gpio;
    assert(a >= DMA_BASE && a < DMA_BASE + sizeof(regs));
    return zero_reads ? 0 : regs[(a-DMA_BASE)/4];
}
void Xil_Out32(UINTPTR a, uint32_t v)
{
    if (a == KR260_DIAG_BASE) { gpio = v; return; }
    assert(a >= DMA_BASE && a < DMA_BASE + sizeof(regs));
    unsigned r = a-DMA_BASE;
    if ((r == TX_CR || r == RX_CR) && (v & RESET)) {
        memset(regs, 0, sizeof(regs));
        regs[TX_SR/4] = regs[RX_SR/4] = HALTED;
        reset_count++;
        return;
    }
    if (r == TX_SR || r == RX_SR) { regs[r/4] &= ~(v & IRQ_MASK); return; }
    regs[r/4] = v;
    if (r == TX_CR || r == RX_CR) regs[(r+4)/4] &= ~HALTED;
    if (r == RX_LEN) regs[RX_SR/4] = 0;
    if (r == TX_LEN) {
        regs[TX_SR/4] = 0;
        if (!hold_tx) finish_tx();
    }
}
static void receive(const uint8_t *data, unsigned n, struct netif *nf)
{
    assert(regs[RX_CR/4] == RUN);
    assert(!(regs[RX_SR/4] & IOC));
    memcpy(buffer_at(RX_ADDR), data, n);
    regs[RX_LEN/4] = n;
    regs[RX_SR/4] = IOC | IDLE;
    assert(kr260_netif_poll(nf) == ERR_OK);
    assert(kr260_netif_poll(nf) == ERR_OK);
}
static uint16_t checksum(const uint8_t *p, unsigned len)
{
    unsigned sum=0;
    while (len>1) { sum += ((unsigned)p[0]<<8)|p[1]; p+=2; len-=2; }
    if (len) sum+=(unsigned)p[0]<<8;
    while (sum>>16) sum=(sum&65535)+(sum>>16);
    return (uint16_t)~sum;
}
static void set_checksum(uint8_t *p, unsigned n, unsigned offset)
{
    p[offset]=p[offset+1]=0;
    unsigned c=checksum(p,n); p[offset]=c>>8; p[offset+1]=c;
}
int main(void)
{
    struct netif nf = {0};
    ip4_addr_t ip, mask, gw;
    lwip_init();
    IP4_ADDR(&ip,192,168,100,1); IP4_ADDR(&mask,255,255,255,0); IP4_ADDR(&gw,0,0,0,0);
    zero_reads=1;
    assert(kr260_netif_init(&nf) == ERR_IF);
    zero_reads=0;
    assert(netif_add(&nf,&ip,&mask,&gw,NULL,kr260_netif_init,ethernet_input));
    assert(!(gpio & KR260_DIAG_LOOPBACK));
    netif_set_up(&nf);
    kr260_netif_poll(&nf); kr260_netif_poll(&nf);
    assert(netif_is_link_up(&nf));
    /* Real broadcast ARP request from 192.168.100.200. */
    uint8_t arp[42] = {
        255,255,255,255,255,255, 2,0,0,0,0,2, 8,6,
        0,1,8,0,6,4,0,1, 2,0,0,0,0,2,192,168,100,200,
        0,0,0,0,0,0,192,168,100,1
    };
    unsigned before=captured_count;
    receive(arp,sizeof(arp),&nf);
    assert(captured_count==before+1 && captured_len==42);
    assert(captured[20]==0 && captured[21]==2);
    assert(!memcmp(captured,arp+6,6));
    assert(!memcmp(captured+6,nf.hwaddr,6));
    /* Real IPv4 ICMP echo request with valid software checksums. */
    uint8_t ping[14+20+8+17] = {0};
    memcpy(ping,nf.hwaddr,6); memcpy(ping+6,arp+6,6); ping[12]=8;
    uint8_t *h=ping+14; h[0]=0x45; h[3]=45; h[4]=0x12; h[5]=0x34; h[8]=64; h[9]=1;
    memcpy(h+12,arp+28,4); memcpy(h+16,arp+38,4);
    h[20]=8; h[24]=0x12; h[25]=0x34; h[27]=1;
    for(unsigned i=28;i<45;i++) h[i]=(uint8_t)i;
    set_checksum(h,20,10); set_checksum(h+20,25,2);
    before=captured_count; receive(ping,sizeof(ping),&nf);
    assert(captured_count==before+1 && captured_len==sizeof(ping));
    assert(captured[34]==0); /* Echo reply. */
    assert(checksum(captured+14,20)==0 && checksum(captured+34,25)==0);
    assert(!memcmp(captured+26,h+16,4) && !memcmp(captured+30,h+12,4));
    assert(!memcmp(captured+38,h+24,21));
    /* Corrupt ICMP checksum must not produce a response. */
    ping[42]^=1; before=captured_count; receive(ping,sizeof(ping),&nf);
    assert(captured_count==before);
    /* Queue is bounded and stores copies independently of lwIP pbuf lifetime. */
    hold_tx=1;
    struct pbuf *p=pbuf_alloc(PBUF_RAW,sizeof(arp),PBUF_RAM);
    assert(p && pbuf_take(p,arp,sizeof(arp))==ERR_OK);
    for(unsigned i=0;i<TX_QUEUE_SIZE;i++) assert(nf.linkoutput(&nf,p)==ERR_OK);
    assert(nf.linkoutput(&nf,p)==ERR_MEM);
    pbuf_free(p);
    for(unsigned i=0;i<TX_QUEUE_SIZE;i++) { finish_tx(); kr260_netif_poll(&nf); }
    assert(tx_count==0 && !tx_active);
    /* A TX timeout must restart RX too; old driver left it halted forever. */
    p=pbuf_alloc(PBUF_RAW,sizeof(arp),PBUF_RAM); pbuf_take(p,arp,sizeof(arp));
    assert(nf.linkoutput(&nf,p)==ERR_OK); pbuf_free(p);
    before=reset_count; ticks += TIMEOUT_MS+1;
    assert(kr260_netif_poll(&nf)==ERR_IF && reset_count==before+1);
    assert(regs[RX_CR/4]==RUN && regs[RX_LEN/4]==BUFFER_SIZE);
    assert(!tx_active && !tx_count && healthy);
    hold_tx=0; kr260_netif_poll(&nf); kr260_netif_poll(&nf);
    before=captured_count; receive(arp,sizeof(arp),&nf); assert(captured_count==before+1);
    /* RX error uses the same full recovery. */
    regs[RX_SR/4] |= 0x20;
    assert(kr260_netif_poll(&nf)==ERR_IF && healthy);
    link=0; ticks+=101; kr260_netif_poll(&nf); assert(!netif_is_link_up(&nf));
    puts("PASS: real lwIP ARP/ICMP/checksums, DMA loopback, zero-read rejection, TX queue, timeout/RX recovery, link state");
    return 0;
}
