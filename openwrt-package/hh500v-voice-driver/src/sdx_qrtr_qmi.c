/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx_qrtr_qmi.c - bare-metal QMI-over-AF_QIPCRTR client (zero external libs).
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <linux/qrtr.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "sdx.h"

static int64_t mono_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int sdx_qrtr_qmi_open(void)
{
	int fd = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);

	return fd < 0 ? -errno : fd;
}

int sdx_qrtr_qmi_find(uint32_t want_node, uint32_t want_svc,
		      uint32_t *out_node, uint32_t *out_port, int timeout_ms)
{
	struct sdx_service list[256];
	int n = sdx_qrtr_lookup(list, 256, timeout_ms > 0 ? timeout_ms : 800);

	if (n < 0)
		return n;
	for (int i = 0; i < n; i++) {
		if (list[i].service == want_svc &&
		    (want_node == 0 || list[i].node == want_node)) {
			if (out_node)
				*out_node = list[i].node;
			if (out_port)
				*out_port = list[i].port;
			return 0;
		}
	}
	return -ENOENT;
}

int sdx_qrtr_qmi_req_ind(int fd, uint32_t node, uint32_t port, uint16_t msg_id,
			 const uint8_t *tlv, size_t tlv_len,
			 uint8_t *resp, size_t resp_sz,
			 uint8_t *ind, size_t ind_sz, size_t *ind_len,
			 int timeout_ms)
{
	static uint16_t next_txn = 1;
	uint16_t txn = next_txn++;
	uint8_t req[512];
	struct sockaddr_qrtr dst;
	int rlen, got_resp = -ETIMEDOUT;
	int64_t end;

	if (!txn)
		txn = next_txn++;
	if (ind_len)
		*ind_len = 0;
	rlen = qrtr_qmi_encode(0x00, txn, msg_id, tlv, tlv_len, req, sizeof(req));
	if (rlen < 0)
		return rlen;

	memset(&dst, 0, sizeof(dst));
	dst.sq_family = AF_QIPCRTR;
	dst.sq_node = node;
	dst.sq_port = port;
	if (sendto(fd, req, (size_t)rlen, 0, (struct sockaddr *)&dst, sizeof(dst)) < 0)
		return -errno;

	end = mono_ms() + (timeout_ms > 0 ? timeout_ms : 500);
	while (mono_ms() < end) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		int64_t left = end - mono_ms();
		uint8_t buf[4096];
		struct sockaddr_qrtr from;
		socklen_t fl = sizeof(from);
		struct qrtr_qmi_msg m;
		ssize_t n;

		if (left <= 0)
			break;
		if (poll(&pfd, 1, (int)left) <= 0)
			break;
		n = recvfrom(fd, buf, sizeof(buf), MSG_DONTWAIT,
			     (struct sockaddr *)&from, &fl);
		if (n < QRTR_QMI_HDR_LEN)
			continue;
		if (from.sq_node != node || from.sq_port != port)
			continue;
		if (qrtr_qmi_decode(buf, (size_t)n, &m) < 0)
			continue;
		if (m.flags == 0x02 && m.txn == txn && m.msg_id == msg_id) {
			if (resp && resp_sz) {
				size_t cp = (size_t)n < resp_sz ? (size_t)n : resp_sz;

				memcpy(resp, buf, cp);
				got_resp = (int)cp;
			} else {
				got_resp = (int)n;
			}
			if (!ind || (ind_len && *ind_len > 0))
				break;
		} else if (m.flags == 0x04 && ind && ind_sz && ind_len && *ind_len == 0) {
			size_t cp = (size_t)n < ind_sz ? (size_t)n : ind_sz;

			memcpy(ind, buf, cp);
			*ind_len = cp;
			if (got_resp > 0)
				break;
		}
	}
	return got_resp;
}

int sdx_qrtr_qmi_req(int fd, uint32_t node, uint32_t port, uint16_t msg_id,
		     const uint8_t *tlv, size_t tlv_len,
		     uint8_t *resp, size_t resp_sz, int timeout_ms)
{
	return sdx_qrtr_qmi_req_ind(fd, node, port, msg_id, tlv, tlv_len,
				    resp, resp_sz, NULL, 0, NULL, timeout_ms);
}