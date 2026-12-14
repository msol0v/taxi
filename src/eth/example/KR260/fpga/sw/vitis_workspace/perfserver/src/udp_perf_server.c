/*
 * Copyright (C) 2017 - 2019 Xilinx, Inc.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without modification,
 * are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 * 3. The name of the author may not be used to endorse or promote products
 *    derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR IMPLIED
 * WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT
 * SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT
 * OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
 * IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY
 * OF SUCH DAMAGE.
 *
 */

/** Connection handle for a UDP Server session */

#include "udp_perf_server.h"

extern struct netif server_netif;
static struct udp_pcb *pcb;
/* Каждый UDP-поток iperf имеет свой исходный порт и счётчик пакетов. */
#define MAX_SESSIONS 4
struct udp_session {
	ip_addr_t peer;
	u16_t port;
	u8_t active;
	u8_t finished;
	u64_t last_seen;
	u64_t duration_ms;
	struct perf_stats stats;
};
static struct udp_session sessions[MAX_SESSIONS];
static u8_t next_client_id;
/* Report interval in ms */

void print_app_header(void)
{
	xil_printf("UDP server listening on port %d\r\n",
			UDP_CONN_PORT);
	xil_printf("On Host: Run $iperf -c %s -i %d -t 300 -u -b <bandwidth>\r\n",
			inet_ntoa(server_netif.ip_addr),
			INTERIM_REPORT_INTERVAL);

}

static void print_udp_conn_stats(const struct udp_session *session)
{
	xil_printf("[%3d] local %s port %d connected with ",
			session->stats.client_id, inet_ntoa(server_netif.ip_addr),
			UDP_CONN_PORT);
	xil_printf("%s port %d\r\n", inet_ntoa(session->peer),
			session->port);
	xil_printf("[ ID] Interval\t     Transfer     Bandwidth\t");
	xil_printf("    Lost/Total Datagrams\n\r");
}

static void stats_buffer(char* outString,
		double data, enum measure_t type)
{
	int conv = KCONV_UNIT;
	const char *format;
	double unit = 1024.0;

	if (type == SPEED)
		unit = 1000.0;

	while (data >= unit && conv <= KCONV_GIGA) {
		data /= unit;
		conv++;
	}

	/* Fit data in 4 places */
	if (data < 9.995) { /* 9.995 rounded to 10.0 */
		format = "%4.2f %c"; /* #.## */
	} else if (data < 99.95) { /* 99.95 rounded to 100 */
		format = "%4.1f %c"; /* ##.# */
	} else {
		format = "%4.0f %c"; /* #### */
	}
	sprintf(outString, format, data, kLabel[conv]);
}


/** The report function of a TCP server session */
static void udp_conn_report(struct perf_stats *server, u64_t diff,
		enum report_type report_type)
{
	u64_t total_len, cnt_datagrams, cnt_dropped_datagrams, total_packets;
	u32_t cnt_out_of_order_datagrams;
	double duration, bandwidth = 0;
	char data[16], perf[16], time[64], drop[64];

	if (report_type == INTER_REPORT) {
		total_len = server->i_report.total_bytes;
		cnt_datagrams = server->i_report.cnt_datagrams;
		cnt_dropped_datagrams = server->i_report.cnt_dropped_datagrams;
	} else {
		server->i_report.last_report_time = 0;
		total_len = server->total_bytes;
		cnt_datagrams = server->cnt_datagrams;
		cnt_dropped_datagrams = server->cnt_dropped_datagrams;
		cnt_out_of_order_datagrams = server->cnt_out_of_order_datagrams;
	}

	total_packets = cnt_datagrams + cnt_dropped_datagrams;
	/* Converting duration from milliseconds to secs,
	 * and bandwidth to bits/sec .
	 */
	duration = diff / 1000.0; /* secs */
	if (duration)
		bandwidth = (total_len / duration) * 8.0;

	stats_buffer(data, total_len, BYTES);
	stats_buffer(perf, bandwidth, SPEED);
	/* On 32-bit platforms, xil_printf is not able to print
	 * u64_t values, so converting these values in strings and
	 * displaying results
	 */
	sprintf(time, "%4.1f-%4.1f sec",
			(double)server->i_report.last_report_time,
			(double)(server->i_report.last_report_time + duration));
	sprintf(drop, "%4llu/%5llu (%.2g%%)", cnt_dropped_datagrams,
			total_packets,
			total_packets ? (100.0 * cnt_dropped_datagrams)/total_packets : 0.0);
	xil_printf("[%3d] %s  %sBytes  %sbits/sec  %s\n\r", server->client_id,
			time, data, perf, drop);

	if (report_type == INTER_REPORT) {
		server->i_report.last_report_time += duration;
	} else if ((report_type != INTER_REPORT) && cnt_out_of_order_datagrams) {
		xil_printf("[%3d] %s  %u datagrams received out-of-order\n\r",
				server->client_id, time,
				cnt_out_of_order_datagrams);
	}
}


static void reset_stats(struct perf_stats *server)
{
	server->client_id = ++next_client_id;
	/* Save start time */
	server->start_time = get_time_ms();
	server->end_time = 0; /* ms */
	server->total_bytes = 0;
	server->cnt_datagrams = 0;
	server->cnt_dropped_datagrams = 0;
	server->cnt_out_of_order_datagrams = 0;
	server->expected_datagram_id = 0;

	/* Initialize Interim report parameters */
	server->i_report.start_time = 0;
	server->i_report.total_bytes = 0;
	server->i_report.cnt_datagrams = 0;
	server->i_report.cnt_dropped_datagrams = 0;
	server->i_report.last_report_time = 0;
}

/* Поиск активного потока; новый поток получает отдельную запись. */
static struct udp_session *find_session(const ip_addr_t *addr, u16_t port,
                                       int create)
{
	struct udp_session *free_slot = NULL;
	u64_t now = get_time_ms();
	unsigned i;
	for (i = 0; i < MAX_SESSIONS; i++) {
		struct udp_session *s = &sessions[i];
		if (s->active && s->port == port && ip_addr_cmp(&s->peer, addr)) {
			s->last_seen = now;
			return s;
		}
		/* Если завершающий UDP-пакет потерян, слот можно занять вновь. */
		if (s->active && now - s->last_seen > 15000U) {
			s->active = 0;
			s->finished = 1;
			s->duration_ms = s->last_seen - s->stats.start_time;
		}
		if (!s->active && !s->finished && !free_slot) free_slot = s;
	}
	if (!create || !free_slot) return NULL;
	free_slot->peer = *addr;
	free_slot->port = port;
	free_slot->active = 1;
	free_slot->finished = 0;
	free_slot->last_seen = now;
	reset_stats(&free_slot->stats);
	return free_slot;
}

/* UART блокирует polling. Печатаем результаты только после паузы в трафике. */
int udp_perf_server_busy(void)
{
	u64_t now = get_time_ms();
	unsigned i;
	for (i = 0; i < MAX_SESSIONS; i++)
		if (sessions[i].stats.client_id &&
		    now - sessions[i].last_seen < 1000U) return 1;
	return 0;
}

void udp_perf_server_flush(void)
{
	unsigned i;
	if (udp_perf_server_busy()) return;
	for (i = 0; i < MAX_SESSIONS; i++) {
		struct udp_session *s = &sessions[i];
		if (!s->finished) continue;
		print_udp_conn_stats(s);
		udp_conn_report(&s->stats, s->duration_ms, UDP_DONE_SERVER);
		xil_printf("UDP test finished\r\n");
		s->finished = 0;
	}
}

/* Номера пакетов и потери считаем отдельно для каждого UDP-потока. */
static void udp_recv_perf_traffic(void *arg, struct udp_pcb *tpcb,
		struct pbuf *p, const ip_addr_t *addr, u16_t port)
{
	struct udp_session *session;
	struct perf_stats *server;
	u32_t drop_datagrams = 0;
	s32_t recv_id;
	(void)arg;
	if (p->tot_len < sizeof(recv_id) || pbuf_copy_partial(p, &recv_id,
			sizeof(recv_id), 0) != sizeof(recv_id)) {
		pbuf_free(p);
		return;
	}
	recv_id = (s32_t)ntohl((u32_t)recv_id);
	session = find_session(addr, port, recv_id >= 0);
	if (!session) { pbuf_free(p); return; }
	server = &session->stats;

	if (recv_id < 0) {
		session->duration_ms = get_time_ms() - server->start_time;
		/* Ответ должен уйти до освобождения исходного pbuf. */
		udp_sendto(tpcb, p, addr, port);
		session->active = 0;
		session->finished = 1;
		pbuf_free(p);
		return;
	}

	if (server->expected_datagram_id < recv_id) {
		drop_datagrams = recv_id - server->expected_datagram_id;
		server->cnt_dropped_datagrams += drop_datagrams;
		server->expected_datagram_id = recv_id + 1;
	} else if (server->expected_datagram_id > recv_id) {
		server->cnt_out_of_order_datagrams++;
	} else {
		server->expected_datagram_id++;
	}

	server->cnt_datagrams++;
	server->total_bytes += p->tot_len;
	pbuf_free(p);
}

void start_application(void)
{
	err_t err;

	/* Create Server PCB */
	pcb = udp_new();
	if (!pcb) {
		xil_printf("UDP server: Error creating PCB. Out of Memory\r\n");
		return;
	}

	err = udp_bind(pcb, IP_ADDR_ANY, UDP_CONN_PORT);
	if (err != ERR_OK) {
		xil_printf("UDP server: Unable to bind to port");
		xil_printf(" %d: err = %d\r\n", UDP_CONN_PORT, err);
		udp_remove(pcb);
		return;
	}

	/* specify callback to use for incoming connections */
	udp_recv(pcb, udp_recv_perf_traffic, NULL);

	return;
}
