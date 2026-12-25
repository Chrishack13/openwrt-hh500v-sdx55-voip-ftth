/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx_qmi.c - QMI client for the SDX55 voice service, over /dev/wwan0qmi0.
 *
 * A QMI service is used through a "client id" that the control service (CTL)
 * hands out. The modem has a limited number of them and remembers them after we
 * exit, so every id we get must be given back.
 *
 * Only messages that read state or subscribe to notifications can be sent: see
 * request_allowed().
 *
 * CTL SYNC (0x0027) is deliberately never sent: it releases the client ids of
 * every program using the modem, not only ours.
 *
 * Message and TLV sources:
 *   [libqmi] github.com/linux-mobile-broadband/libqmi
 *            data/qmi-service-ctl.json, qmi-service-voice.json, qmi-common.json
 *   [gobi]   same project (chromium.googlesource.com mirror),
 *            gobi-api/.../GobiConnectionMgmtAPIEnums.h, enum eQMIMessageVoice
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "sdx.h"

#define CTL_GET_CLIENT_ID	0x0022	/* [libqmi] "Allocate CID" */
#define CTL_RELEASE_CLIENT_ID	0x0023	/* [libqmi] "Release CID" */

#define VOICE_INDICATION_REGISTER	0x0003	/* [libqmi] */
#define VOICE_GET_SUPPORTED_MESSAGES	0x001E	/* [libqmi] */
#define VOICE_GET_CALL_INFO		0x0024	/* [gobi] */
#define VOICE_GET_ALL_CALL_INFO		0x002F	/* [libqmi] */
#define VOICE_GET_CONFIG		0x0041	/* [libqmi] */

#define BROADCAST_CLIENT	0xff
#define INTERNAL_TIMEOUT_MS	2000	/* attach and the voice helpers */
#define CLOSE_TIMEOUT_MS	1000
#define READS_PER_CALL		16	/* a chatty modem must not trap us */

struct sdx_qmi {
	int fd;
	sdx_event_cb cb;
	void *user;
	int in_callback;

	uint8_t client[256];		/* client id per service, 0 = none */
	uint8_t ctl_txn;
	uint16_t txn;
	uint8_t lost_alloc_txn;		/* GET_CLIENT_ID that timed out, 0 = none */

	/* The one request we are waiting on. */
	struct {
		int active, done;
		uint8_t service, client;
		uint16_t txn, msg_id;
		uint8_t tlv[QMI_MAX_MSG];
		size_t tlv_len;
	} wait;

	/* After parsing, less than one frame stays, so there is always room. */
	uint8_t rx[2 * QMI_MAX_MSG];
	size_t rx_len;
};

static int64_t clock_ms(clockid_t clock)
{
	struct timespec ts;

	clock_gettime(clock, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Waits until the descriptor is ready or the monotonic deadline passes. */
static int wait_fd(int fd, short events, int64_t deadline)
{
	for (;;) {
		struct pollfd p = { .fd = fd, .events = events };
		int64_t left = deadline - clock_ms(CLOCK_MONOTONIC);
		int n;

		if (left <= 0)
			return -ETIMEDOUT;
		n = poll(&p, 1, (int)left);
		if (n > 0)
			return 0;
		if (n < 0 && errno != EINTR)
			return -errno;
	}
}

static int send_frame(struct sdx_qmi *q, const struct qmi_msg *m, int64_t deadline)
{
	uint8_t frame[QMI_MAX_MSG];
	size_t done = 0;
	int len = qmi_encode(m, frame, sizeof(frame));

	if (len < 0)
		return len;
	while (done < (size_t)len) {
		ssize_t n = write(q->fd, frame + done, (size_t)len - done);

		if (n >= 0) {
			done += (size_t)n;
		} else if (errno == EAGAIN || errno == EWOULDBLOCK) {
			int ret = wait_fd(q->fd, POLLOUT, deadline);

			if (ret)
				return ret;
		} else if (errno != EINTR) {
			return -errno;
		}
	}
	return 0;
}

/* Reads the {service, client id} pair of a successful GET_CLIENT_ID response. */
static int parse_client_id(const uint8_t *tlv, size_t tlv_len,
			   uint8_t *service, uint8_t *client)
{
	const uint8_t *val;
	uint16_t len;

	if (qmi_tlv_get(tlv, tlv_len, 0x01, &val, &len) || len < 2)
		return -EBADMSG;
	if (val[1] == 0 || val[1] == BROADCAST_CLIENT)
		return -EBADMSG;
	*service = val[0];
	*client = val[1];
	return 0;
}

static void dispatch(struct sdx_qmi *q, const struct qmi_msg *m)
{
	if (m->type == QMI_RESPONSE) {
		uint8_t service, client;

		if (q->wait.active && !q->wait.done &&
		    m->service == q->wait.service &&
		    m->client == q->wait.client &&
		    m->txn == q->wait.txn && m->msg_id == q->wait.msg_id) {
			memcpy(q->wait.tlv, m->tlv, m->tlv_len);
			q->wait.tlv_len = m->tlv_len;
			q->wait.done = 1;
			return;
		}
		/*
		 * Late responses are dropped, with one exception: a client id
		 * that arrives after we gave up is still ours to give back.
		 */
		if (q->lost_alloc_txn && m->service == QMI_SVC_CTL &&
		    m->msg_id == CTL_GET_CLIENT_ID &&
		    m->txn == q->lost_alloc_txn && qmi_result(m) == 0 &&
		    !parse_client_id(m->tlv, m->tlv_len, &service, &client)) {
			if (!q->client[service])
				q->client[service] = client;
			q->lost_alloc_txn = 0;
		}
		return;
	}

	/* Other programs on this port have their own client ids: skip theirs. */
	if (m->type != QMI_INDICATION || m->service == QMI_SVC_CTL ||
	    !q->client[m->service] || !q->cb)
		return;
	if (m->client != q->client[m->service] && m->client != BROADCAST_CLIENT)
		return;

	struct sdx_event ev = {
		.ts_ms = clock_ms(CLOCK_REALTIME),
		.source = SDX_SRC_QMI,
		.service = m->service,
		.msg_id = m->msg_id,
		.data = m->tlv,
		.len = m->tlv_len,
	};

	q->in_callback = 1;
	q->cb(&ev, q->user);
	q->in_callback = 0;
}

/* Handles every complete frame in the buffer and keeps the unfinished rest. */
static void parse_rx(struct sdx_qmi *q)
{
	size_t off = 0;

	while (off < q->rx_len) {
		struct qmi_msg m;
		int n = qmi_decode(q->rx + off, q->rx_len - off, &m);

		if (n == 0)
			break;
		if (n < 0) {
			off++;	/* garbage: look for the next frame marker */
			continue;
		}
		dispatch(q, &m);
		off += (size_t)n;
	}
	q->rx_len -= off;
	memmove(q->rx, q->rx + off, q->rx_len);
}

int sdx_qmi_on_readable(struct sdx_qmi *q)
{
	/* The callback's data points into rx, which a nested read would move. */
	if (q->in_callback)
		return -EBUSY;

	for (int i = 0; i < READS_PER_CALL; i++) {
		ssize_t n = read(q->fd, q->rx + q->rx_len,
				 sizeof(q->rx) - q->rx_len);

		if (n > 0) {
			q->rx_len += (size_t)n;
			parse_rx(q);
		} else if (n == 0) {
			return -ECONNRESET;
		} else if (errno == EAGAIN || errno == EWOULDBLOCK) {
			break;
		} else if (errno != EINTR) {
			return -errno;
		}
	}
	return 0;
}

/*
 * Sends one request and waits for the matching response, whose TLVs end up in
 * q->wait.tlv. No allow list here: callers must be trusted.
 */
static int transact(struct sdx_qmi *q, uint8_t service, uint8_t client,
		    uint16_t msg_id, const uint8_t *tlv, size_t tlv_len,
		    int timeout_ms)
{
	int64_t deadline = clock_ms(CLOCK_MONOTONIC) + timeout_ms;
	struct qmi_msg m = {
		.service = service,
		.client = client,
		.type = QMI_REQUEST,
		.msg_id = msg_id,
		.tlv = tlv,
		.tlv_len = tlv_len,
	};
	int ret;

	if (q->in_callback)
		return -EBUSY;

	/* Transaction id 0 is not used. */
	if (service == QMI_SVC_CTL) {
		if (++q->ctl_txn == 0)
			q->ctl_txn = 1;
		m.txn = q->ctl_txn;
	} else {
		if (++q->txn == 0)
			q->txn = 1;
		m.txn = q->txn;
	}

	q->wait.service = service;
	q->wait.client = client;
	q->wait.txn = m.txn;
	q->wait.msg_id = msg_id;
	q->wait.done = 0;
	q->wait.active = 1;

	ret = send_frame(q, &m, deadline);
	while (!ret && !q->wait.done) {
		ret = wait_fd(q->fd, POLLIN, deadline);
		if (!ret)
			ret = sdx_qmi_on_readable(q);
	}
	/* The answer counts even if the port failed right after delivering it. */
	if (q->wait.done)
		ret = 0;
	q->wait.active = 0;

	/* Drop a half received frame, so a bad length cannot stall us for good. */
	if (ret == -ETIMEDOUT)
		q->rx_len = 0;

	return ret;
}

/* Turns the response now in q->wait into 0, -EREMOTEIO or -EBADMSG. */
static int check_result(const struct sdx_qmi *q, int *qmi_err)
{
	struct qmi_msg m = { .tlv = q->wait.tlv, .tlv_len = q->wait.tlv_len };
	int code = qmi_result(&m);

	if (code > 0) {
		if (qmi_err)
			*qmi_err = code;
		return -EREMOTEIO;
	}
	return code ? -EBADMSG : 0;
}

int sdx_qmi_open_fd(struct sdx_qmi **q, int fd)
{
	int flags = fcntl(fd, F_GETFL);

	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
		return -errno;

	struct sdx_qmi *n = calloc(1, sizeof(*n));

	if (!n)
		return -ENOMEM;
	n->fd = fd;
	/*
	 * Programs sharing the port can see each other's CTL responses, so do
	 * not start counting from the same number as everybody else.
	 */
	n->ctl_txn = (uint8_t)getpid();
	*q = n;
	return 0;
}

int sdx_qmi_open(struct sdx_qmi **q, const char *dev)
{
	int fd = open(dev, O_RDWR | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);

	if (fd < 0)
		return -errno;

	int ret = sdx_qmi_open_fd(q, fd);

	if (ret)
		close(fd);
	return ret;
}

int sdx_qmi_fd(const struct sdx_qmi *q)
{
	return q->fd;
}

void sdx_qmi_set_callback(struct sdx_qmi *q, sdx_event_cb cb, void *user)
{
	q->cb = cb;
	q->user = user;
}

int sdx_qmi_attach(struct sdx_qmi *q, uint8_t service)
{
	uint8_t tlv[4], got_service, client;
	size_t len = 0;
	int ret;

	if (service != QMI_SVC_VOICE)
		return -EPERM;
	if (q->client[service])
		return 0;

	ret = qmi_tlv_put(tlv, sizeof(tlv), &len, 0x01, &service, 1);
	if (ret)
		return ret;
	ret = transact(q, QMI_SVC_CTL, 0, CTL_GET_CLIENT_ID, tlv, len,
		       INTERNAL_TIMEOUT_MS);
	if (ret == -ETIMEDOUT)
		q->lost_alloc_txn = q->ctl_txn;
	if (ret)
		return ret;
	ret = check_result(q, NULL);
	if (ret)
		return ret;
	ret = parse_client_id(q->wait.tlv, q->wait.tlv_len, &got_service, &client);
	if (ret)
		return ret;
	if (got_service != service)
		return -EBADMSG;

	q->client[service] = client;
	return 0;
}

static int release_client(struct sdx_qmi *q, uint8_t service, int timeout_ms)
{
	uint8_t val[2] = { service, q->client[service] };
	uint8_t tlv[5];
	size_t len = 0;
	int ret;

	ret = qmi_tlv_put(tlv, sizeof(tlv), &len, 0x01, val, sizeof(val));
	if (ret)
		return ret;
	ret = transact(q, QMI_SVC_CTL, 0, CTL_RELEASE_CLIENT_ID, tlv, len,
		       timeout_ms);
	/* No answer: keep the id, so that close can try once more. */
	if (ret)
		return ret;

	/* Even a refusal means the id is not ours any more. */
	q->client[service] = 0;
	return check_result(q, NULL);
}

int sdx_qmi_detach(struct sdx_qmi *q, uint8_t service)
{
	if (service == QMI_SVC_CTL || !q->client[service])
		return 0;
	return release_client(q, service, INTERNAL_TIMEOUT_MS);
}

void sdx_qmi_close(struct sdx_qmi *q)
{
	if (!q)
		return;
	q->cb = NULL;

	/* Give a late client id a last chance to arrive, so it can be released. */
	int64_t deadline = clock_ms(CLOCK_MONOTONIC) + CLOSE_TIMEOUT_MS;

	while (q->lost_alloc_txn &&
	       !wait_fd(q->fd, POLLIN, deadline) && !sdx_qmi_on_readable(q))
		;

	for (int s = 1; s < 256; s++)
		if (q->client[s])
			release_client(q, (uint8_t)s, CLOSE_TIMEOUT_MS);

	close(q->fd);
	free(q);
}

/*
 * The allow list. Everything not named here is refused, which covers dialling,
 * answering, hanging up, DTMF, SET_CONFIG and every other service.
 */
static int request_allowed(uint8_t service, uint16_t msg_id)
{
	if (service != QMI_SVC_VOICE)
		return 0;

	switch (msg_id) {
	case VOICE_INDICATION_REGISTER:
	case VOICE_GET_SUPPORTED_MESSAGES:
	case VOICE_GET_CALL_INFO:
	case VOICE_GET_ALL_CALL_INFO:
	case VOICE_GET_CONFIG:
		return 1;
	default:
		return 0;
	}
}

int sdx_qmi_request(struct sdx_qmi *q, uint8_t service, uint16_t msg_id,
		    const uint8_t *tlv, size_t tlv_len,
		    uint8_t *resp, size_t resp_sz, int *qmi_err, int timeout_ms)
{
	int ret;

	if (qmi_err)
		*qmi_err = 0;
	if (!request_allowed(service, msg_id))
		return -EPERM;
	if (!q->client[service])
		return -ENOTCONN;

	ret = transact(q, service, q->client[service], msg_id, tlv, tlv_len,
		       timeout_ms);
	if (ret)
		return ret;
	ret = check_result(q, qmi_err);
	if (ret)
		return ret;
	if (!resp)
		return 0;
	if (q->wait.tlv_len > resp_sz)
		return -EMSGSIZE;
	memcpy(resp, q->wait.tlv, q->wait.tlv_len);
	return (int)q->wait.tlv_len;
}

int sdx_voice_supported(struct sdx_qmi *q, uint16_t *ids, size_t max)
{
	uint8_t resp[QMI_MAX_MSG];
	const uint8_t *val;
	uint16_t len;
	size_t bytes, count = 0;
	int ret;

	ret = sdx_qmi_request(q, QMI_SVC_VOICE, VOICE_GET_SUPPORTED_MESSAGES,
			      NULL, 0, resp, sizeof(resp), NULL,
			      INTERNAL_TIMEOUT_MS);
	if (ret < 0)
		return ret;

	/*
	 * TLV 0x10: a two byte count, then a bitmap in which bit b of byte i
	 * stands for message id i * 8 + b [libqmi, qmicli-helpers.c].
	 */
	if (qmi_tlv_get(resp, (size_t)ret, 0x10, &val, &len) || len < 2)
		return -EBADMSG;
	bytes = (size_t)(val[0] | (val[1] << 8));
	if (bytes > (size_t)len - 2)
		return -EBADMSG;

	for (size_t i = 0; i < bytes; i++) {
		for (int b = 0; b < 8; b++) {
			if (!(val[2 + i] & (1 << b)))
				continue;
			if (count < max)
				ids[count] = (uint16_t)(i * 8 + (size_t)b);
			count++;
		}
	}
	return (int)count;
}

int sdx_voice_register(struct sdx_qmi *q)
{
	/*
	 * INDICATION_REGISTER TLVs, one boolean each [libqmi]: 0x10 DTMF,
	 * 0x11 voice privacy, 0x12 supplementary service notification, 0x13 call
	 * notification, 0x14 handover, 0x15 speech codec, 0x16 USSD, 0x18 call
	 * modification, 0x19 UUS, 0x1A advice of charge, 0x1B conference,
	 * 0x1C extended burst international, 0x1D missed page. 0x17 is reserved.
	 */
	static const uint8_t events[] = {
		0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16,
		0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d,
	};
	static const uint8_t on = 1;
	uint8_t tlv[sizeof(events) * 4];	/* 3 bytes of header + 1 of value */
	size_t len = 0;
	int ret;

	for (size_t i = 0; i < sizeof(events); i++) {
		ret = qmi_tlv_put(tlv, sizeof(tlv), &len, events[i], &on, 1);
		if (ret)
			return ret;
	}
	ret = sdx_qmi_request(q, QMI_SVC_VOICE, VOICE_INDICATION_REGISTER,
			      tlv, len, NULL, 0, NULL, INTERNAL_TIMEOUT_MS);
	return ret < 0 ? ret : 0;
}

const char *sdx_voice_msg_name(uint16_t msg_id)
{
	/* Naming a message does not allow sending it: see request_allowed(). */
	static const struct {
		uint16_t id;
		const char *name;
	} names[] = {
		/* [libqmi] */
		{ 0x0003, "indication register" },
		{ 0x001e, "get supported messages" },
		{ 0x0020, "dial call" },
		{ 0x0021, "end call" },
		{ 0x0022, "answer call" },
		{ 0x0028, "burst DTMF" },
		{ 0x0029, "start continuous DTMF" },
		{ 0x002a, "stop continuous DTMF" },
		{ 0x002e, "all call status" },
		{ 0x002f, "get all call info" },
		{ 0x0031, "manage calls" },
		{ 0x0032, "supplementary service notification" },
		{ 0x0033, "set supplementary service" },
		{ 0x0034, "get call waiting" },
		{ 0x003a, "originate USSD" },
		{ 0x003b, "answer USSD" },
		{ 0x003c, "cancel USSD" },
		{ 0x003d, "release USSD" },
		{ 0x003e, "USSD" },
		{ 0x0041, "get config" },
		{ 0x0043, "originate USSD no wait" },
		/* [gobi] */
		{ 0x0024, "get call info" },
		{ 0x0025, "OTASP status" },
		{ 0x0026, "info record" },
		{ 0x0027, "send flash" },
		{ 0x002b, "DTMF event" },
		{ 0x002c, "set privacy preference" },
		{ 0x002d, "privacy change" },
		{ 0x0035, "get call barring" },
		{ 0x0036, "get CLIP" },
		{ 0x0037, "get CLIR" },
		{ 0x0038, "get call forwarding" },
		{ 0x0039, "set call barring password" },
		{ 0x003f, "UUS info" },
		{ 0x0040, "set config" },
		{ 0x0042, "supplementary service request" },
		{ 0x0044, "bind subscription" },
		{ 0x0045, "ALS set line switching" },
		{ 0x0046, "ALS select line" },
		{ 0x0047, "AOC reset ACM" },
		{ 0x0048, "AOC set ACM maximum" },
		{ 0x0049, "AOC get call meter info" },
		{ 0x004a, "AOC low funds" },
		{ 0x004b, "get COLP" },
		{ 0x004c, "get COLR" },
		{ 0x004d, "get CNAP" },
		{ 0x004e, "manage IP calls" },
		{ 0x004f, "ALS get line switching" },
		{ 0x0050, "ALS get selected line" },
		{ 0x0051, "call modified" },
		{ 0x0052, "call modify accept" },
		{ 0x0053, "speech codec info" },
		{ 0x0054, "handover" },
	};

	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		if (names[i].id == msg_id)
			return names[i].name;
	return "unknown";
}
