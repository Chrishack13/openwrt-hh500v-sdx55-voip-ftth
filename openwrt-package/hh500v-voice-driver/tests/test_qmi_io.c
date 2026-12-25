/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Tests for sdx_qmi.c. A socketpair stands in for /dev/wwan0qmi0 and a child
 * process for the modem. The child reports every request it receives through a
 * pipe, so the test can check what was really sent. Linux only.
 */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sdx.h"

#define CID 5

static int tests;

/* ---- fake modem -------------------------------------------------------- */

struct seen {
	uint8_t service, client;
	uint16_t msg_id;
	uint8_t first_value;	/* last byte of the request, to check TLVs */
};

static const uint8_t ok_tlv[] = { 0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00 };
static const uint8_t err_tlv[] = { 0x02, 0x04, 0x00, 0x01, 0x00, 0x47, 0x00 };

static void send_all(int fd, const uint8_t *p, size_t len)
{
	while (len) {
		ssize_t n = write(fd, p, len);

		assert(n > 0);
		p += n;
		len -= (size_t)n;
	}
}

static size_t frame(uint8_t *out, uint8_t service, uint8_t client,
		    enum qmi_type type, uint16_t txn, uint16_t msg_id,
		    const uint8_t *tlv, size_t tlv_len)
{
	struct qmi_msg m = {
		.service = service, .client = client, .type = type, .txn = txn,
		.msg_id = msg_id, .tlv = tlv, .tlv_len = tlv_len,
	};
	int n = qmi_encode(&m, out, QMI_MAX_MSG);

	assert(n > 0);
	return (size_t)n;
}

static void answer(int fd, const struct qmi_msg *req, int slow_alloc)
{
	uint8_t out[4 * 64], tlv[64];
	size_t n = 0, len = sizeof(ok_tlv);

	memcpy(tlv, ok_tlv, sizeof(ok_tlv));

	if (req->service == QMI_SVC_CTL) {
		uint8_t pair[2] = { QMI_SVC_VOICE, CID };

		if (req->msg_id == 0x0022) {
			assert(!qmi_tlv_put(tlv, sizeof(tlv), &len, 0x01, pair, 2));
			if (slow_alloc)	/* past the client's 2 s timeout */
				usleep(2300 * 1000);
		}
		n = frame(out, QMI_SVC_CTL, 0, QMI_RESPONSE, req->txn,
			  req->msg_id, tlv, len);
		send_all(fd, out, n);
		return;
	}

	switch (req->msg_id) {
	case 0x001e: {
		/* Bitmap with bits 0x03 and 0x1E set. */
		static const uint8_t list[] = { 4, 0, 0x08, 0, 0, 0x40 };
		static const uint8_t garbage[] = { 0xde, 0xad };

		assert(!qmi_tlv_put(tlv, sizeof(tlv), &len, 0x10, list,
				    sizeof(list)));
		send_all(fd, garbage, sizeof(garbage));
		/* Noise: an indication for us, one for somebody else ... */
		n = frame(out, QMI_SVC_VOICE, CID, QMI_INDICATION, 1, 0x002e,
			  NULL, 0);
		n += frame(out + n, QMI_SVC_VOICE, CID + 1, QMI_INDICATION, 2,
			   0x0032, NULL, 0);
		/* ... and a stale response with another transaction id. */
		n += frame(out + n, QMI_SVC_VOICE, CID, QMI_RESPONSE,
			   (uint16_t)(req->txn + 100), req->msg_id, ok_tlv,
			   sizeof(ok_tlv));
		send_all(fd, out, n);
		/* The real response, dribbled in one byte at a time. */
		n = frame(out, QMI_SVC_VOICE, CID, QMI_RESPONSE, req->txn,
			  req->msg_id, tlv, len);
		for (size_t i = 0; i < n; i++) {
			send_all(fd, out + i, 1);
			usleep(1000);
		}
		return;
	}
	case 0x0003:
		/* A broadcast indication and the response in one write. */
		n = frame(out, QMI_SVC_VOICE, 0xff, QMI_INDICATION, 3, 0x002e,
			  NULL, 0);
		n += frame(out + n, QMI_SVC_VOICE, CID, QMI_RESPONSE, req->txn,
			   req->msg_id, ok_tlv, sizeof(ok_tlv));
		break;
	case 0x0041:
		n = frame(out, QMI_SVC_VOICE, CID, QMI_RESPONSE, req->txn,
			  req->msg_id, err_tlv, sizeof(err_tlv));
		break;
	default:
		return;		/* 0x002F: never answered */
	}
	send_all(fd, out, n);
}

static void modem(int fd, int report, int slow_alloc)
{
	static uint8_t buf[2 * QMI_MAX_MSG];
	size_t have = 0;

	for (;;) {
		ssize_t r = read(fd, buf + have, sizeof(buf) - have);
		struct qmi_msg m;
		int n;

		if (r <= 0)
			_exit(0);
		have += (size_t)r;
		while ((n = qmi_decode(buf, have, &m)) > 0) {
			struct seen s = {
				.service = m.service, .client = m.client,
				.msg_id = m.msg_id,
				.first_value = m.tlv_len ? m.tlv[m.tlv_len - 1] : 0,
			};

			assert(write(report, &s, sizeof(s)) == sizeof(s));
			answer(fd, &m, slow_alloc);
			have -= (size_t)n;
			memmove(buf, buf + n, have);
		}
		assert(n == 0);
	}
}

struct rig {
	struct sdx_qmi *q;
	int report;
	pid_t child;
};

static void rig_start(struct rig *r, int slow_alloc)
{
	int sv[2], pipefd[2];

	assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
	assert(!pipe(pipefd));
	r->child = fork();
	assert(r->child >= 0);
	if (!r->child) {
		close(sv[0]);
		close(pipefd[0]);
		modem(sv[1], pipefd[1], slow_alloc);
	}
	close(sv[1]);
	close(pipefd[1]);
	r->report = pipefd[0];
	assert(!sdx_qmi_open_fd(&r->q, sv[0]));
}

static void expect_seen(struct rig *r, uint8_t service, uint16_t msg_id,
			uint8_t client)
{
	struct seen s;

	assert(read(r->report, &s, sizeof(s)) == sizeof(s));
	assert(s.service == service && s.msg_id == msg_id && s.client == client);
}

/* Closes the client and checks that the modem received nothing else. */
static void rig_finish(struct rig *r, int expect_release)
{
	struct seen s;
	int status;

	sdx_qmi_close(r->q);
	if (expect_release) {
		assert(read(r->report, &s, sizeof(s)) == sizeof(s));
		assert(s.service == QMI_SVC_CTL && s.msg_id == 0x0023);
		assert(s.first_value == CID);
	}
	assert(read(r->report, &s, sizeof(s)) == 0);
	close(r->report);
	assert(waitpid(r->child, &status, 0) == r->child);
	assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/* ---- tests ------------------------------------------------------------- */

static int indications;

static void on_event(const struct sdx_event *ev, void *user)
{
	assert(ev->source == SDX_SRC_QMI && ev->service == QMI_SVC_VOICE);
	assert(ev->msg_id == 0x002e && ev->ts_ms > 0);
	/* A request from inside the callback is refused, not nested. */
	assert(sdx_qmi_request(user, QMI_SVC_VOICE, 0x002f, NULL, 0, NULL, 0,
			       NULL, 100) == -EBUSY);
	indications++;
}

static void test_session(void)
{
	struct rig r;
	uint8_t resp[64];
	uint16_t ids[4];
	int err;

	rig_start(&r, 0);
	sdx_qmi_set_callback(r.q, on_event, r.q);
	assert(sdx_qmi_attach(r.q, QMI_SVC_VOICE) == 0);
	expect_seen(&r, QMI_SVC_CTL, 0x0022, 0);
	assert(sdx_qmi_attach(r.q, QMI_SVC_VOICE) == 0);	/* no second id */

	/* Garbage, foreign and stale frames, then a split response. */
	assert(sdx_voice_supported(r.q, ids, 4) == 2);
	assert(ids[0] == 0x0003 && ids[1] == 0x001e);
	assert(indications == 1);
	expect_seen(&r, QMI_SVC_VOICE, 0x001e, CID);

	assert(sdx_voice_register(r.q) == 0);
	assert(indications == 2);
	expect_seen(&r, QMI_SVC_VOICE, 0x0003, CID);

	assert(sdx_qmi_request(r.q, QMI_SVC_VOICE, 0x0041, NULL, 0, resp,
			       sizeof(resp), &err, 1000) == -EREMOTEIO);
	assert(err == 0x47);
	expect_seen(&r, QMI_SVC_VOICE, 0x0041, CID);

	assert(sdx_qmi_request(r.q, QMI_SVC_VOICE, 0x002f, NULL, 0, resp,
			       sizeof(resp), &err, 200) == -ETIMEDOUT);
	expect_seen(&r, QMI_SVC_VOICE, 0x002f, CID);

	/* The connection still works after a timeout. */
	assert(sdx_voice_register(r.q) == 0);
	expect_seen(&r, QMI_SVC_VOICE, 0x0003, CID);

	rig_finish(&r, 1);	/* close must release the id */
	tests++;
}

static void test_detach(void)
{
	struct rig r;

	rig_start(&r, 0);
	assert(sdx_qmi_attach(r.q, QMI_SVC_VOICE) == 0);
	expect_seen(&r, QMI_SVC_CTL, 0x0022, 0);
	assert(sdx_qmi_detach(r.q, QMI_SVC_VOICE) == 0);
	expect_seen(&r, QMI_SVC_CTL, 0x0023, 0);
	rig_finish(&r, 0);	/* nothing left to release */
	tests++;
}

static void test_late_client_id(void)
{
	struct rig r;

	rig_start(&r, 1);
	assert(sdx_qmi_attach(r.q, QMI_SVC_VOICE) == -ETIMEDOUT);
	expect_seen(&r, QMI_SVC_CTL, 0x0022, 0);
	rig_finish(&r, 1);	/* the id that came too late is still released */
	tests++;
}

static void test_forbidden(void)
{
	static const uint16_t voice_ids[] = {
		0x0020, 0x0021, 0x0022, 0x0028, 0x0029, 0x002a, 0x0031, 0x0033,
		0x0040, 0x0000, 0xffff,
	};
	struct sdx_qmi *q;
	uint8_t byte;
	int sv[2];

	assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
	assert(!sdx_qmi_open_fd(&q, sv[0]));

	for (size_t i = 0; i < sizeof(voice_ids) / sizeof(voice_ids[0]); i++)
		assert(sdx_qmi_request(q, QMI_SVC_VOICE, voice_ids[i], NULL, 0,
				       NULL, 0, NULL, 100) == -EPERM);
	for (int service = 0; service < 256; service++) {
		if (service == QMI_SVC_VOICE)
			continue;
		assert(sdx_qmi_request(q, (uint8_t)service, 0x0022, NULL, 0,
				       NULL, 0, NULL, 100) == -EPERM);
		assert(sdx_qmi_attach(q, (uint8_t)service) == -EPERM);
	}
	/* Allowed id, but no client id yet. */
	assert(sdx_qmi_request(q, QMI_SVC_VOICE, 0x002f, NULL, 0, NULL, 0,
			       NULL, 100) == -ENOTCONN);

	assert(recv(sv[1], &byte, 1, MSG_DONTWAIT) == -1);
	assert(errno == EAGAIN || errno == EWOULDBLOCK);
	sdx_qmi_close(q);
	assert(recv(sv[1], &byte, 1, 0) == 0);	/* close wrote nothing either */
	close(sv[1]);
	tests++;
}

static void test_dead_port(void)
{
	struct sdx_qmi *q;
	int sv[2];

	assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
	assert(!sdx_qmi_open_fd(&q, sv[0]));
	close(sv[1]);
	assert(sdx_qmi_attach(q, QMI_SVC_VOICE) < 0);
	assert(sdx_qmi_on_readable(q) == -ECONNRESET);
	sdx_qmi_close(q);
	tests++;
}

int main(void)
{
	signal(SIGPIPE, SIG_IGN);
	alarm(30);	/* a hang is a failure */

	test_session();
	test_detach();
	test_late_client_id();
	test_forbidden();
	test_dead_port();
	printf("test_qmi_io: %d groups passed\n", tests);
	return 0;
}
