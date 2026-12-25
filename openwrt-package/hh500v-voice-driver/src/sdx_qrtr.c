/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx_qrtr.c - which QMI services does the modem offer?
 *
 * The kernel's QRTR name service knows every service announced by every node.
 * We ask it through a "new lookup" control packet; it answers with one
 * NEW_SERVER packet per service, then an all-zero NEW_SERVER, and keeps
 * sending NEW_SERVER / DEL_SERVER while the socket stays open.
 *
 * Wire behaviour follows linux-msm/qrtr src/lookup.c and the kernel's
 * net/qrtr/ns.c.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <endian.h>
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <linux/qrtr.h>

#include "sdx.h"

#define DIAG_SERVICE	4097
#define MAX_SERVICES	256	/* far more than one modem announces */

static int64_t clock_ms(clockid_t id)
{
	struct timespec ts;

	clock_gettime(id, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Opens a socket and asks the local name service for every server. */
static int lookup_open(void)
{
	struct sockaddr_qrtr sq;
	struct qrtr_ctrl_pkt pkt;
	socklen_t sl = sizeof(sq);
	int fd, err;

	fd = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -errno;

	/* An unbound socket already knows the local node number. */
	if (getsockname(fd, (struct sockaddr *)&sq, &sl) < 0)
		goto fail;
	sq.sq_port = QRTR_PORT_CTRL;

	/* service 0 and instance 0 mean "everything" */
	memset(&pkt, 0, sizeof(pkt));
	pkt.cmd = htole32(QRTR_TYPE_NEW_LOOKUP);
	if (sendto(fd, &pkt, sizeof(pkt), 0, (struct sockaddr *)&sq, sizeof(sq)) < 0)
		goto fail;
	return fd;

fail:
	err = errno;
	close(fd);
	return -err;
}

/*
 * Reads one datagram without blocking. 1 = a control packet from the name
 * service, 0 = something to ignore, -errno otherwise (-EAGAIN when drained).
 */
static int recv_ctrl(int fd, struct qrtr_ctrl_pkt *pkt)
{
	struct sockaddr_qrtr from;
	socklen_t sl = sizeof(from);
	ssize_t n;

	n = recvfrom(fd, pkt, sizeof(*pkt), MSG_DONTWAIT,
		     (struct sockaddr *)&from, &sl);
	if (n < 0)
		return -errno;
	/* Any process can send us a datagram; only the control port is trusted. */
	if (sl < sizeof(from) || from.sq_port != QRTR_PORT_CTRL)
		return 0;
	return (size_t)n >= sizeof(*pkt);
}

static int is_end_of_list(const struct qrtr_ctrl_pkt *pkt)
{
	return !pkt->server.service && !pkt->server.instance &&
	       !pkt->server.node && !pkt->server.port;
}

static struct sdx_service parse_server(const struct qrtr_ctrl_pkt *pkt)
{
	struct sdx_service s = {
		.service = le32toh(pkt->server.service),
		.node = le32toh(pkt->server.node),
		.port = le32toh(pkt->server.port),
	};
	uint32_t raw = le32toh(pkt->server.instance);

	/* The field packs version (low byte) and instance; DIAG does not. */
	if (s.service == DIAG_SERVICE) {
		s.instance = raw;
	} else {
		s.version = raw & 0xff;
		s.instance = raw >> 8;
	}
	return s;
}

static int already_seen(const struct sdx_service *list, size_t n,
			const struct sdx_service *s)
{
	for (size_t i = 0; i < n; i++)
		if (!memcmp(&list[i], s, sizeof(*s)))
			return 1;
	return 0;
}

int sdx_qrtr_lookup(struct sdx_service *out, size_t max, int timeout_ms)
{
	struct sdx_service seen[MAX_SERVICES];
	int64_t deadline = clock_ms(CLOCK_MONOTONIC) + timeout_ms;
	size_t count = 0;
	int fd, rc = -ETIMEDOUT;

	fd = lookup_open();
	if (fd < 0)
		return fd;

	for (;;) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		struct qrtr_ctrl_pkt pkt;
		struct sdx_service s;
		int64_t left = deadline - clock_ms(CLOCK_MONOTONIC);
		int pr, got;

		if (left <= 0)
			break;
		pr = poll(&pfd, 1, (int)left);
		if (pr < 0 && errno != EINTR) {
			rc = -errno;
			break;
		}
		if (pr <= 0)
			continue;

		got = recv_ctrl(fd, &pkt);
		if (got < 0 && got != -EAGAIN && got != -EINTR) {
			rc = got;
			break;
		}
		if (got != 1 || le32toh(pkt.cmd) != QRTR_TYPE_NEW_SERVER)
			continue;
		if (is_end_of_list(&pkt)) {
			rc = 0;
			break;
		}
		s = parse_server(&pkt);
		if (count < MAX_SERVICES && !already_seen(seen, count, &s))
			seen[count++] = s;
	}
	close(fd);

	/* A partial list is still useful if the end marker never came. */
	if (rc < 0 && !(rc == -ETIMEDOUT && count))
		return rc;
	if (max && count)
		memcpy(out, seen, (count < max ? count : max) * sizeof(*out));
	return (int)count;
}

/* Names as listed in linux-msm/qrtr src/lookup.c (common_names[]). */
const char *sdx_service_name(uint32_t service)
{
	static const struct {
		uint32_t id;
		const char *name;
	} names[] = {
		{ 0, "Control service" },
		{ 1, "Wireless Data Service" },
		{ 2, "Device Management Service" },
		{ 3, "Network Access Service" },
		{ 4, "Quality Of Service service" },
		{ 5, "Wireless Messaging Service" },
		{ 6, "Position Determination Service" },
		{ 7, "Authentication service" },
		{ 8, "AT service" },
		{ 9, "Voice service" },
		{ 10, "Card Application Toolkit service (v2)" },
		{ 11, "User Identity Module service" },
		{ 12, "Phonebook Management service" },
		{ 13, "QCHAT service" },
		{ 14, "Remote file system service" },
		{ 15, "Test service" },
		{ 16, "Location service (~ PDS v2)" },
		{ 17, "Specific absorption rate service" },
		{ 18, "IMS settings service" },
		{ 19, "Analog to digital converter driver service" },
		{ 20, "Core sound driver service" },
		{ 21, "Modem embedded file system service" },
		{ 22, "Time service" },
		{ 23, "Thermal sensors service" },
		{ 24, "Thermal mitigation device service" },
		{ 25, "Service access proxy service" },
		{ 26, "Wireless data administrative service" },
		{ 27, "TSYNC control service" },
		{ 28, "Remote file system access service" },
		{ 29, "Circuit switched videotelephony service" },
		{ 30, "Qualcomm mobile access point service" },
		{ 31, "IMS presence service" },
		{ 32, "IMS videotelephony service" },
		{ 33, "IMS application service" },
		{ 34, "Coexistence service" },
		{ 36, "Persistent device configuration service" },
		{ 38, "Simultaneous transmit service" },
		{ 39, "Bearer independent transport service" },
		{ 40, "IMS RTP service" },
		{ 41, "RF radiated performance enhancement service" },
		{ 42, "Data system determination service" },
		{ 43, "Subsystem control service" },
		{ 47, "Data Port Mapper service" },
		{ 48, "QMI DFS service" },
		{ 49, "IPA control service" },
		{ 50, "UIMRMT service" },
		{ 51, "CoreSight remote tracing service" },
		{ 52, "Dynamic Heap Memory Sharing" },
		{ 55, "QMI-SLIM service" },
		{ 56, "LOWI (Location) service" },
		{ 57, "WLPS service" },
		{ 64, "Service registry locator service" },
		{ 66, "Service registry notification service" },
		{ 69, "ATH10k WLAN firmware service" },
		{ 70, "LTE service" },
		{ 71, "UIMHTTP service" },
		{ 75, "QDMA service" },
		{ 76, "SSGCCS service" },
		{ 77, "IMS QMI Priv service" },
		{ 224, "Card Application Toolkit service (v1)" },
		{ 225, "Remote Management Service" },
		{ 226, "Open Mobile Alliance device management service" },
		{ 231, "Vendor-specific service" },
		{ 235, "Modem service" },
		{ 256, "Sensor Manager service" },
		{ 271, "Sensor Registry service" },
		{ 312, "QBT1000 Ultrasonic Fingerprint Sensor service" },
		{ 400, "Snapdragon Sensor Core service" },
		{ 769, "SLIMbus control service" },
		{ 770, "IMS data service" },
		{ 771, "Peripheral Access Control Manager service" },
		{ 4096, "TFTP" },
		{ DIAG_SERVICE, "DIAG service" },
	};

	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		if (names[i].id == service)
			return names[i].name;
	return "unknown";
}

int sdx_qrtr_watch_open(void)
{
	/* The name service keeps a lookup alive for as long as the socket. */
	return lookup_open();
}

int sdx_qrtr_watch_readable(int fd, sdx_event_cb cb, void *user)
{
	int events = 0;

	for (;;) {
		struct qrtr_ctrl_pkt pkt;
		struct sdx_event ev;
		uint32_t cmd;
		int got = recv_ctrl(fd, &pkt);

		if (got == -EAGAIN)
			return events;
		if (got == -EINTR)
			continue;
		if (got < 0)
			return got;
		if (!got)
			continue;
		cmd = le32toh(pkt.cmd);
		if (cmd != QRTR_TYPE_NEW_SERVER && cmd != QRTR_TYPE_DEL_SERVER)
			continue;
		if (is_end_of_list(&pkt))
			continue;

		ev = (struct sdx_event){
			.ts_ms = clock_ms(CLOCK_REALTIME),
			.source = SDX_SRC_QRTR,
			.msg_id = (uint16_t)cmd,
			.data = (const uint8_t *)&pkt,
			.len = sizeof(pkt),
		};
		if (cb)
			cb(&ev, user);
		events++;
	}
}
