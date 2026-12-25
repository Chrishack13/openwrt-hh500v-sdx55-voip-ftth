/* SPDX-License-Identifier: GPL-2.0-only */
/* Tests for sdx_qmi_proto.c. No I/O, so they run on any computer. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdx.h"

static int tests;

static void check_round_trip(const struct qmi_msg *m, size_t header)
{
	uint8_t frame[64];
	struct qmi_msg d;
	int n = qmi_encode(m, frame, sizeof(frame));

	assert(n == (int)(header + m->tlv_len));
	assert(qmi_decode(frame, (size_t)n, &d) == n);
	assert(d.service == m->service && d.client == m->client);
	assert(d.type == m->type && d.txn == m->txn && d.msg_id == m->msg_id);
	assert(d.tlv_len == m->tlv_len);
	assert(!d.tlv_len || !memcmp(d.tlv, m->tlv, d.tlv_len));
}

static void test_round_trips(void)
{
	static const uint8_t tlv[] = { 0x10, 0x01, 0x00, 0x01 };
	static const enum qmi_type types[] = {
		QMI_REQUEST, QMI_RESPONSE, QMI_INDICATION
	};

	for (int i = 0; i < 3; i++) {
		struct qmi_msg ctl = {
			.service = QMI_SVC_CTL, .type = types[i], .txn = 0xfe,
			.msg_id = 0x0022, .tlv = tlv, .tlv_len = sizeof(tlv),
		};
		struct qmi_msg voice = {
			.service = QMI_SVC_VOICE, .client = 7, .type = types[i],
			.txn = 0xbeef, .msg_id = 0x002f,
			.tlv = tlv, .tlv_len = sizeof(tlv),
		};

		check_round_trip(&ctl, 12);
		check_round_trip(&voice, 13);
		voice.tlv = NULL;
		voice.tlv_len = 0;
		check_round_trip(&voice, 13);
	}
	tests++;
}

/* Hand written frames: they pin the byte layout, not just self consistency. */

/* CTL "get client id" request for the voice service. */
static const uint8_t ctl_frame[] = {
	0x01, 0x0f, 0x00, 0x00, 0x00, 0x00,	/* QMUX */
	0x00, 0x01,				/* flags, txn */
	0x22, 0x00, 0x04, 0x00,			/* id, TLV length */
	0x01, 0x01, 0x00, 0x09,			/* TLV: service */
};

/* Voice response with a success result, as the modem sends it. */
static const uint8_t voice_frame[] = {
	0x01, 0x13, 0x00, 0x80, 0x09, 0x03,
	0x02, 0x34, 0x12,
	0x2f, 0x00, 0x07, 0x00,
	0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static void test_vectors(void)
{
	static const uint8_t service = QMI_SVC_VOICE;
	static const uint8_t result[4] = { 0 };
	uint8_t tlv[16], frame[64];
	size_t len = 0;
	struct qmi_msg d;

	assert(qmi_tlv_put(tlv, sizeof(tlv), &len, 0x01, &service, 1) == 0);
	struct qmi_msg req = {
		.service = QMI_SVC_CTL, .type = QMI_REQUEST, .txn = 1,
		.msg_id = 0x0022, .tlv = tlv, .tlv_len = len,
	};
	assert(qmi_encode(&req, frame, sizeof(frame)) == (int)sizeof(ctl_frame));
	assert(!memcmp(frame, ctl_frame, sizeof(ctl_frame)));

	len = 0;
	assert(qmi_tlv_put(tlv, sizeof(tlv), &len, 0x02, result, 4) == 0);
	struct qmi_msg resp = {
		.service = QMI_SVC_VOICE, .client = 3, .type = QMI_RESPONSE,
		.txn = 0x1234, .msg_id = 0x002f, .tlv = tlv, .tlv_len = len,
	};
	assert(qmi_encode(&resp, frame, sizeof(frame)) == (int)sizeof(voice_frame));
	assert(!memcmp(frame, voice_frame, sizeof(voice_frame)));

	assert(qmi_decode(voice_frame, sizeof(voice_frame), &d) ==
	       (int)sizeof(voice_frame));
	assert(d.type == QMI_RESPONSE && d.txn == 0x1234 && d.client == 3);
	assert(qmi_result(&d) == 0);
	tests++;
}

/* Every shorter prefix must ask for more bytes, without reading past it. */
static void check_truncation(const uint8_t *frame, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		/* An exact sized copy, so that sanitizers can see an overread. */
		uint8_t *part = malloc(i ? i : 1);
		struct qmi_msg d;

		assert(part);
		memcpy(part, frame, i);
		assert(qmi_decode(part, i, &d) == 0);
		free(part);
	}
}

static void test_truncation(void)
{
	check_truncation(ctl_frame, sizeof(ctl_frame));
	check_truncation(voice_frame, sizeof(voice_frame));
	tests++;
}

static void expect_bad(const uint8_t *frame, size_t len, size_t offset,
		       uint8_t value)
{
	uint8_t copy[64];
	struct qmi_msg d;

	assert(len <= sizeof(copy));
	memcpy(copy, frame, len);
	copy[offset] = value;
	assert(qmi_decode(copy, len, &d) == -EBADMSG);
}

static void test_bad_frames(void)
{
	static const uint8_t huge[] = { 0x01, 0xff, 0xff };
	/* A valid CTL sized length, too short for a voice message. */
	static const uint8_t short_voice[] = {
		0x01, 0x0b, 0x00, 0x80, 0x09, 0x01, 0x02, 0x01, 0x00,
		0x2f, 0x00, 0x00,
	};
	struct qmi_msg d;
	size_t v = sizeof(voice_frame), c = sizeof(ctl_frame);

	expect_bad(voice_frame, v, 0, 0x02);	/* wrong marker */
	expect_bad(voice_frame, v, 1, 0x0a);	/* shorter than a header */
	expect_bad(voice_frame, v, 1, 0x12);	/* disagrees with TLV length */
	expect_bad(voice_frame, v, 11, 0x06);	/* TLV length too small */
	expect_bad(voice_frame, v, 11, 0x08);	/* TLV length too big */
	expect_bad(voice_frame, v, 12, 0xff);
	expect_bad(voice_frame, v, 3, 0x40);	/* unknown QMUX flags */
	expect_bad(voice_frame, v, 6, 0x01);	/* CTL response flag on voice */
	expect_bad(ctl_frame, c, 6, 0x04);	/* voice indication flag on CTL */
	assert(qmi_decode(huge, sizeof(huge), &d) == -EBADMSG);
	assert(qmi_decode(short_voice, sizeof(short_voice), &d) == -EBADMSG);
	tests++;
}

static void test_encode_limits(void)
{
	static uint8_t big[QMI_MAX_MSG];
	static uint8_t out[2 * QMI_MAX_MSG];
	struct qmi_msg m = {
		.service = QMI_SVC_VOICE, .client = 1, .msg_id = 0x001e,
		.tlv = big, .tlv_len = 4,
	};

	for (size_t sz = 0; sz < 17; sz++)
		assert(qmi_encode(&m, out, sz) == -EMSGSIZE);
	assert(qmi_encode(&m, out, 17) == 17);

	m.tlv_len = QMI_MAX_MSG - 13;
	assert(qmi_encode(&m, out, sizeof(out)) == QMI_MAX_MSG);
	m.tlv_len++;
	assert(qmi_encode(&m, out, sizeof(out)) == -EMSGSIZE);
	m.tlv_len = (size_t)-1;
	assert(qmi_encode(&m, out, sizeof(out)) == -EMSGSIZE);

	m.tlv_len = 1;
	m.tlv = NULL;
	assert(qmi_encode(&m, out, sizeof(out)) == -EINVAL);
	m.tlv_len = 0;
	m.service = QMI_SVC_CTL;
	m.txn = 0x100;
	assert(qmi_encode(&m, out, sizeof(out)) == -EINVAL);
	tests++;
}

static void test_tlv(void)
{
	static const uint8_t ab[] = { 0xaa, 0xbb };
	uint8_t buf[8];
	const uint8_t *val;
	uint16_t len;
	size_t pos = 0;

	assert(qmi_tlv_put(buf, sizeof(buf), &pos, 0x10, ab, 2) == 0);
	assert(pos == 5);
	assert(qmi_tlv_put(buf, sizeof(buf), &pos, 0x11, ab, 1) == -EMSGSIZE);
	assert(pos == 5);
	assert(qmi_tlv_put(buf, sizeof(buf), &pos, 0x11, NULL, 0) == 0);
	assert(pos == 8);
	pos = 9;
	assert(qmi_tlv_put(buf, sizeof(buf), &pos, 0x11, NULL, 0) == -EMSGSIZE);

	assert(qmi_tlv_get(buf, 8, 0x10, &val, &len) == 0);
	assert(len == 2 && val[0] == 0xaa && val[1] == 0xbb);
	assert(qmi_tlv_get(buf, 8, 0x11, &val, &len) == 0 && len == 0);
	assert(qmi_tlv_get(buf, 8, 0x12, &val, &len) == -ENOENT);
	assert(qmi_tlv_get(buf, 0, 0x10, &val, &len) == -ENOENT);

	/* Cut inside a header or a value, even after the wanted TLV. */
	for (size_t cut = 1; cut < 8; cut++) {
		int expected = cut == 5 ? 0 : -EBADMSG;

		assert(qmi_tlv_get(buf, cut, 0x10, &val, &len) == expected);
	}
	buf[1] = 0xff;
	buf[2] = 0xff;
	assert(qmi_tlv_get(buf, 8, 0x10, &val, &len) == -EBADMSG);
	tests++;
}

static void test_result(void)
{
	uint8_t tlv[] = { 0x02, 0x04, 0x00, 0x01, 0x00, 0x47, 0x00 };
	struct qmi_msg m = { .tlv = tlv, .tlv_len = sizeof(tlv) };

	assert(qmi_result(&m) == 0x47);
	tlv[5] = 0;			/* failure without a code */
	assert(qmi_result(&m) == -EBADMSG);
	tlv[0] = 0x03;
	assert(qmi_result(&m) == -ENOENT);
	tlv[0] = 0x02;
	tlv[1] = 0x03;			/* wrong size, then a stray byte */
	assert(qmi_result(&m) == -EBADMSG);
	m.tlv_len = 6;
	assert(qmi_result(&m) == -EBADMSG);
	tests++;
}

/* xorshift32: the same sequence on every computer, so failures repeat. */
static uint32_t next_random(uint32_t *s)
{
	*s ^= *s << 13;
	*s ^= *s >> 17;
	*s ^= *s << 5;
	return *s;
}

static void test_fuzz(void)
{
	uint32_t seed = 0x5d55cafe;

	for (int round = 0; round < 200000; round++) {
		size_t len = next_random(&seed) % 48;
		uint8_t *buf = malloc(len ? len : 1);
		struct qmi_msg d;
		int n;

		assert(buf);
		/* Half pure noise, half a real frame with a few bytes damaged. */
		if (round % 2) {
			for (size_t i = 0; i < len; i++)
				buf[i] = (uint8_t)next_random(&seed);
			if (len)
				buf[0] = 0x01;
			if (len > 2) {
				buf[1] = (uint8_t)(next_random(&seed) % 64);
				buf[2] = 0;
			}
		} else {
			if (len > sizeof(voice_frame))
				len = sizeof(voice_frame);
			memcpy(buf, voice_frame, len);
			for (int i = 0; i < 2 && len; i++)
				buf[next_random(&seed) % len] =
					(uint8_t)next_random(&seed);
		}

		n = qmi_decode(buf, len, &d);
		assert(n == 0 || n == -EBADMSG || (n > 0 && (size_t)n <= len));
		if (n > 0) {
			const uint8_t *val;
			uint16_t vlen;

			assert(d.tlv >= buf && d.tlv + d.tlv_len <= buf + n);
			if (!qmi_tlv_get(d.tlv, d.tlv_len, 0x02, &val, &vlen))
				assert(val + vlen <= d.tlv + d.tlv_len);
			qmi_result(&d);
		}
		free(buf);
	}
	tests++;
}

int main(void)
{
	test_round_trips();
	test_vectors();
	test_truncation();
	test_bad_frames();
	test_encode_limits();
	test_tlv();
	test_result();
	test_fuzz();
	printf("test_qmi_proto: %d groups passed\n", tests);
	return 0;
}
