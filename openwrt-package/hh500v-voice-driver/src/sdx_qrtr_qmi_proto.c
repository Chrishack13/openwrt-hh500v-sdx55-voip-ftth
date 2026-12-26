/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx_qrtr_qmi_proto.c - pure 7-byte QMI SDU codec for raw AF_QIPCRTR sockets.
 */
#include <errno.h>
#include <string.h>

#include "sdx.h"

static uint16_t get_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static void put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)(v >> 8);
}

int qrtr_qmi_encode(uint8_t flags, uint16_t txn, uint16_t msg_id,
		    const uint8_t *tlv, size_t tlv_len,
		    uint8_t *out, size_t out_sz)
{
	if (!out || tlv_len > 0xffffu || (tlv_len && !tlv))
		return -EINVAL;
	if (QRTR_QMI_HDR_LEN + tlv_len > out_sz)
		return -EMSGSIZE;
	out[0] = flags;
	put_le16(out + 1, txn);
	put_le16(out + 3, msg_id);
	put_le16(out + 5, (uint16_t)tlv_len);
	if (tlv_len)
		memcpy(out + QRTR_QMI_HDR_LEN, tlv, tlv_len);
	return (int)(QRTR_QMI_HDR_LEN + tlv_len);
}

int qrtr_qmi_decode(const uint8_t *buf, size_t len, struct qrtr_qmi_msg *m)
{
	size_t tlv_len;

	if (!buf || !m)
		return -EINVAL;
	if (len < QRTR_QMI_HDR_LEN)
		return -EBADMSG;
	if (buf[0] != 0x00 && buf[0] != 0x02 && buf[0] != 0x04)
		return -EBADMSG;
	tlv_len = get_le16(buf + 5);
	if (QRTR_QMI_HDR_LEN + tlv_len > len)
		return -EBADMSG;
	m->flags = buf[0];
	m->txn = get_le16(buf + 1);
	m->msg_id = get_le16(buf + 3);
	m->tlv = buf + QRTR_QMI_HDR_LEN;
	m->tlv_len = tlv_len;
	return (int)(QRTR_QMI_HDR_LEN + tlv_len);
}

int qrtr_qmi_result(const struct qrtr_qmi_msg *m)
{
	const uint8_t *v;
	uint16_t len;
	int rc;

	if (!m)
		return -EINVAL;
	rc = qmi_tlv_get(m->tlv, m->tlv_len, 0x02, &v, &len);
	if (rc)
		return rc;
	if (len != 4)
		return -EBADMSG;
	if (get_le16(v) == 0)
		return 0;
	{
		uint16_t code = get_le16(v + 2);
		return code ? (int)code : -EBADMSG;
	}
}

int qrtr_qmi_parse_supported(const uint8_t *tlv, size_t tlv_len,
			     uint16_t *ids, size_t max)
{
	const uint8_t *v;
	uint16_t len, blen;
	size_t count = 0;

	if (!tlv)
		return -EINVAL;
	if (qmi_tlv_get(tlv, tlv_len, 0x10, &v, &len) != 0)
		return 0;
	if (len < 2)
		return -EBADMSG;
	blen = get_le16(v);
	if ((size_t)2 + blen > len)
		return -EBADMSG;
	for (uint16_t i = 0; i < blen; i++) {
		for (int b = 0; b < 8; b++) {
			if (v[2 + i] & (1u << b)) {
				if (ids && count < max)
					ids[count] = (uint16_t)(i * 8 + b);
				count++;
			}
		}
	}
	return (int)count;
}