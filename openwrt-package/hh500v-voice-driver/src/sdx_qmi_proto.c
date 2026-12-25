/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx_qmi_proto.c - QMI over QMUX: building and parsing frames. Pure, no I/O.
 *
 * A frame on the wire, all numbers little-endian:
 *
 *   QMUX header   0x01 | length (2) | flags | service | client
 *   SDU header    flags | transaction (1 for CTL, 2 for the others)
 *   message       message id (2) | TLV length (2) | TLVs
 *   TLV           type | length (2) | value
 *
 * The QMUX length counts everything after the 0x01 marker. Numbers are read
 * byte by byte, never through struct casts, so the host's byte order and
 * alignment rules do not matter.
 */
#include <errno.h>
#include <string.h>

#include "sdx.h"

#define QMUX_MARKER	0x01
#define QMUX_FROM_HOST	0x00
#define QMUX_FROM_MODEM	0x80
#define QMUX_HDR	6
#define TLV_HDR		3
#define TLV_RESULT	0x02

static uint16_t get_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static void put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xff);
	p[1] = (uint8_t)(v >> 8);
}

/* Bytes before the TLVs. CTL has a one byte transaction id, hence one less. */
static size_t header_len(uint8_t service)
{
	size_t sdu = service == QMI_SVC_CTL ? 2 : 3;

	return QMUX_HDR + sdu + 4;
}

/* CTL and the other services use different bits for response and indication. */
static uint8_t sdu_flags(uint8_t service, enum qmi_type type)
{
	int ctl = service == QMI_SVC_CTL;

	switch (type) {
	case QMI_RESPONSE:
		return ctl ? 0x01 : 0x02;
	case QMI_INDICATION:
		return ctl ? 0x02 : 0x04;
	default:
		return 0x00;
	}
}

int qmi_encode(const struct qmi_msg *m, uint8_t *out, size_t out_sz)
{
	size_t hdr, total;
	uint8_t *p;

	if (m->type != QMI_REQUEST && m->type != QMI_RESPONSE &&
	    m->type != QMI_INDICATION)
		return -EINVAL;
	if (m->service == QMI_SVC_CTL && m->txn > 0xff)
		return -EINVAL;
	if (m->tlv_len && !m->tlv)
		return -EINVAL;

	hdr = header_len(m->service);
	if (m->tlv_len > QMI_MAX_MSG - hdr)
		return -EMSGSIZE;
	total = hdr + m->tlv_len;
	if (total > out_sz)
		return -EMSGSIZE;

	out[0] = QMUX_MARKER;
	put_le16(out + 1, (uint16_t)(total - 1));
	out[3] = m->type == QMI_REQUEST ? QMUX_FROM_HOST : QMUX_FROM_MODEM;
	out[4] = m->service;
	out[5] = m->client;

	p = out + QMUX_HDR;
	*p++ = sdu_flags(m->service, m->type);
	*p++ = (uint8_t)(m->txn & 0xff);
	if (m->service != QMI_SVC_CTL)
		*p++ = (uint8_t)(m->txn >> 8);
	put_le16(p, m->msg_id);
	put_le16(p + 2, (uint16_t)m->tlv_len);
	if (m->tlv_len)
		memcpy(p + 4, m->tlv, m->tlv_len);

	return (int)total;
}

int qmi_decode(const uint8_t *buf, size_t len, struct qmi_msg *m)
{
	size_t total, hdr;
	const uint8_t *p;
	uint8_t service, flags;

	if (len == 0)
		return 0;
	if (buf[0] != QMUX_MARKER)
		return -EBADMSG;
	if (len < 3)
		return 0;

	/* Refuse impossible lengths at once, or we would wait for them forever. */
	total = (size_t)get_le16(buf + 1) + 1;
	if (total < header_len(QMI_SVC_CTL) || total > QMI_MAX_MSG)
		return -EBADMSG;
	if (len < total)
		return 0;

	if (buf[3] != QMUX_FROM_HOST && buf[3] != QMUX_FROM_MODEM)
		return -EBADMSG;
	service = buf[4];
	hdr = header_len(service);
	if (total < hdr)
		return -EBADMSG;

	p = buf + QMUX_HDR;
	flags = *p++;
	if (flags == sdu_flags(service, QMI_REQUEST))
		m->type = QMI_REQUEST;
	else if (flags == sdu_flags(service, QMI_RESPONSE))
		m->type = QMI_RESPONSE;
	else if (flags == sdu_flags(service, QMI_INDICATION))
		m->type = QMI_INDICATION;
	else
		return -EBADMSG;

	m->service = service;
	m->client = buf[5];
	if (service == QMI_SVC_CTL) {
		m->txn = *p++;
	} else {
		m->txn = get_le16(p);
		p += 2;
	}
	m->msg_id = get_le16(p);
	m->tlv_len = get_le16(p + 2);
	if (m->tlv_len != total - hdr)
		return -EBADMSG;
	m->tlv = p + 4;

	return (int)total;
}

int qmi_tlv_put(uint8_t *buf, size_t buf_sz, size_t *pos, uint8_t type,
		const void *val, uint16_t len)
{
	uint8_t *p;

	if (*pos > buf_sz || buf_sz - *pos < (size_t)TLV_HDR + len)
		return -EMSGSIZE;

	p = buf + *pos;
	p[0] = type;
	put_le16(p + 1, len);
	if (len)
		memcpy(p + TLV_HDR, val, len);
	*pos += (size_t)TLV_HDR + len;

	return 0;
}

int qmi_tlv_get(const uint8_t *tlv, size_t tlv_len, uint8_t type,
		const uint8_t **val, uint16_t *len)
{
	size_t pos = 0;
	int found = 0;

	/* Walk the whole area, so that a damaged tail is never silently accepted. */
	while (pos < tlv_len) {
		uint16_t n;

		if (tlv_len - pos < TLV_HDR)
			return -EBADMSG;
		n = get_le16(tlv + pos + 1);
		if (tlv_len - pos - TLV_HDR < n)
			return -EBADMSG;
		if (!found && tlv[pos] == type) {
			*val = tlv + pos + TLV_HDR;
			*len = n;
			found = 1;
		}
		pos += (size_t)TLV_HDR + n;
	}

	return found ? 0 : -ENOENT;
}

int qmi_result(const struct qmi_msg *m)
{
	const uint8_t *val;
	uint16_t len, status, code;
	int ret;

	ret = qmi_tlv_get(m->tlv, m->tlv_len, TLV_RESULT, &val, &len);
	if (ret)
		return ret;
	if (len != 4)
		return -EBADMSG;

	/* Two words: status (0 = success) and error code. */
	status = get_le16(val);
	code = get_le16(val + 2);
	if (status == 0)
		return 0;

	/* A failure without an error code must not look like success. */
	return code ? code : -EBADMSG;
}
