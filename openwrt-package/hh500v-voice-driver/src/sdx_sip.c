/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx_sip.c - watches the SIP traffic between the modem and Asterisk
 *
 * A packet socket only gets copies, so the call path is not touched, and this
 * file never sends. Needs CAP_NET_RAW.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <arpa/inet.h>
#include <errno.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "sdx.h"

#define PACKETS_PER_CALL	64	/* voice traffic must not trap us */

int sdx_sip_open(const char *ifname)
{
	struct sockaddr_ll ll = {
		.sll_family = AF_PACKET,
		/* ETH_P_ALL is the only choice that also shows what we send. */
		.sll_protocol = htons(ETH_P_ALL),
		.sll_ifindex = (int)if_nametoindex(ifname),
	};
	int fd, err;

	if (!ll.sll_ifindex)
		return -errno;
	/* Protocol 0: receive nothing until bind() narrows it to one interface. */
	fd = socket(AF_PACKET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -errno;
	if (bind(fd, (struct sockaddr *)&ll, sizeof(ll)) < 0) {
		err = errno;
		close(fd);
		return -err;
	}
	return fd;
}

int sdx_sip_on_readable(int fd, sdx_event_cb cb, void *user)
{
	static uint8_t packet[65536];
	int events = 0;

	for (int i = 0; i < PACKETS_PER_CALL; i++) {
		struct sockaddr_ll from;
		socklen_t sl = sizeof(from);
		struct timespec ts;
		char line[64];
		ssize_t n;
		int len;

		n = recvfrom(fd, packet, sizeof(packet), MSG_DONTWAIT,
			     (struct sockaddr *)&from, &sl);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;
			return -errno;
		}
		if (from.sll_protocol != htons(ETH_P_IP))
			continue;
		len = sdx_sip_describe(packet, (size_t)n,
				       from.sll_pkttype != PACKET_OUTGOING,
				       line, sizeof(line));
		if (!len)
			continue;

		clock_gettime(CLOCK_REALTIME, &ts);
		struct sdx_event ev = {
			.ts_ms = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000,
			.source = SDX_SRC_SIP,
			.data = (const uint8_t *)line,
			.len = (size_t)len,
		};

		if (cb)
			cb(&ev, user);
		events++;
	}
	return events;
}
