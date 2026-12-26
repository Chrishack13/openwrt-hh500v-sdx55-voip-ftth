/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx_rf.c - bare-metal passive RF telemetry, 29-sensor thermal, DMS, and
 *            Node 2 APSS Core Sound Driver (QMI_CSD) queries over AF_QIPCRTR.
 *
 * Strictly read-only: never modifies modem state, never transmits RF, never rings.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "sdx.h"

#define QRTR_SVC_DMS	2
#define QRTR_SVC_NAS	3
#define QRTR_SVC_CSD	20
#define QRTR_SVC_TS	23

static int64_t real_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)(v >> 8);
}

static uint32_t get_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int sdx_rf_read(struct sdx_rf_snapshot *out, int timeout_ms)
{
	uint32_t node = 0, port = 0;
	uint8_t resp[4096];
	struct qrtr_qmi_msg m;
	int fd, rc, r;

	if (!out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));
	out->ts_ms = real_ms();

	rc = sdx_qrtr_qmi_find(3, QRTR_SVC_NAS, &node, &port, timeout_ms);
	if (rc < 0)
		return rc;
	fd = sdx_qrtr_qmi_open();
	if (fd < 0)
		return fd;

	/* 1. QMI_NAS_GET_SIGNAL_INFO (0x004F) */
	r = sdx_qrtr_qmi_req(fd, node, port, 0x004f, NULL, 0, resp, sizeof(resp), timeout_ms);
	if (r > 0 && qrtr_qmi_decode(resp, (size_t)r, &m) > 0 && qrtr_qmi_result(&m) == 0)
		sdx_rf_decode_signal(m.tlv, m.tlv_len, &out->sig);

	/* 2. QMI_NAS_GET_RF_BAND_INFO (0x0031) */
	r = sdx_qrtr_qmi_req(fd, node, port, 0x0031, NULL, 0, resp, sizeof(resp), timeout_ms);
	if (r > 0 && qrtr_qmi_decode(resp, (size_t)r, &m) > 0 && qrtr_qmi_result(&m) == 0)
		sdx_rf_decode_band(m.tlv, m.tlv_len, &out->band);

	/* 3. QMI_NAS_GET_TX_RX_INFO (0x005A) for LTE (radio_if=0x08) */
	{
		uint8_t tlv_lte[4] = { 0x01, 0x01, 0x00, 0x08 };

		r = sdx_qrtr_qmi_req(fd, node, port, 0x005a, tlv_lte, sizeof(tlv_lte),
				     resp, sizeof(resp), timeout_ms);
		if (r > 0 && qrtr_qmi_decode(resp, (size_t)r, &m) > 0 && qrtr_qmi_result(&m) == 0)
			sdx_rf_decode_tx_rx(m.tlv, m.tlv_len, &out->lte_trx);
	}

	/* 4. QMI_NAS_GET_TX_RX_INFO (0x005A) for 5G NR (radio_if=0x0c) */
	{
		uint8_t tlv_nr[4] = { 0x01, 0x01, 0x00, 0x0c };

		r = sdx_qrtr_qmi_req(fd, node, port, 0x005a, tlv_nr, sizeof(tlv_nr),
				     resp, sizeof(resp), timeout_ms);
		if (r > 0 && qrtr_qmi_decode(resp, (size_t)r, &m) > 0 && qrtr_qmi_result(&m) == 0)
			sdx_rf_decode_tx_rx(m.tlv, m.tlv_len, &out->nr5g_trx);
	}

	/* 5. QMI_NAS_GET_CELL_LOCATION_INFO (0x0043) */
	r = sdx_qrtr_qmi_req(fd, node, port, 0x0043, NULL, 0, resp, sizeof(resp), timeout_ms);
	if (r > 0 && qrtr_qmi_decode(resp, (size_t)r, &m) > 0 && qrtr_qmi_result(&m) == 0)
		sdx_rf_decode_cells(m.tlv, m.tlv_len, &out->cells);

	close(fd);
	return (out->sig.has_lte || out->sig.has_nr5g || out->band.valid || out->cells.valid)
	       ? 0 : -ENODATA;
}

int sdx_thermal_read(struct sdx_thermal_snapshot *out, int timeout_ms)
{
	uint32_t node = 0, port = 0;
	uint8_t resp[4096], ind[1024];
	char names[SDX_THERMAL_MAX_SENSORS][32];
	struct qrtr_qmi_msg m, mi;
	int fd, rc, r, nnames;

	if (!out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));
	out->ts_ms = real_ms();
	out->max_temp_x10_c = -9990;

	rc = sdx_qrtr_qmi_find(3, QRTR_SVC_TS, &node, &port, timeout_ms);
	if (rc < 0)
		return rc;
	fd = sdx_qrtr_qmi_open();
	if (fd < 0)
		return fd;

	r = sdx_qrtr_qmi_req(fd, node, port, 0x0020, NULL, 0, resp, sizeof(resp), timeout_ms);
	if (r <= 0 || qrtr_qmi_decode(resp, (size_t)r, &m) <= 0 || qrtr_qmi_result(&m) != 0) {
		close(fd);
		return -EIO;
	}
	nnames = sdx_ts_decode_sensor_list(m.tlv, m.tlv_len, names, SDX_THERMAL_MAX_SENSORS);
	if (nnames <= 0) {
		close(fd);
		return -ENODATA;
	}

	for (int i = 0; i < nnames && out->n_sensors < SDX_THERMAL_MAX_SENSORS; i++) {
		uint8_t req[64];
		size_t k = 0, sl = strlen(names[i]), ilen = 0;
		struct sdx_thermal_sensor *s = &out->sensors[out->n_sensors++];
		int temp_x10 = -9990;

		memset(s, 0, sizeof(*s));
		snprintf(s->name, sizeof(s->name), "%s", names[i]);

		req[k++] = 0x01;
		put_le16(req + k, (uint16_t)(1 + sl));
		k += 2;
		req[k++] = (uint8_t)sl;
		memcpy(req + k, names[i], sl);
		k += sl;
		req[k++] = 0x02;
		put_le16(req + k, 1);
		k += 2;
		req[k++] = 1;

		r = sdx_qrtr_qmi_req_ind(fd, node, port, 0x0021, req, k,
					 resp, sizeof(resp), ind, sizeof(ind), &ilen, 300);
		if (r > 0 && ilen > 0 &&
		    qrtr_qmi_decode(ind, ilen, &mi) > 0 && mi.msg_id == 0x0022 &&
		    sdx_ts_decode_temp_ind(mi.tlv, mi.tlv_len, &temp_x10) == 0) {
			s->temp_x10_c = temp_x10;
			/* Unpopulated/powered-down PA thermistors read -40.0 C or -273.0 C. */
			if (temp_x10 > -350 && temp_x10 < 1500) {
				s->valid = 1;
				out->n_valid++;
				if (temp_x10 > out->max_temp_x10_c) {
					out->max_temp_x10_c = temp_x10;
					snprintf(out->hottest_name, sizeof(out->hottest_name),
						 "%s", s->name);
				}
			}
		}
	}
	close(fd);
	return 0;
}

static void copy_tlv_str(const struct qrtr_qmi_msg *m, uint8_t tlv_id,
			 char *out, size_t out_sz)
{
	const uint8_t *v;
	uint16_t len;

	if (!out || !out_sz)
		return;
	if (qmi_tlv_get(m->tlv, m->tlv_len, tlv_id, &v, &len) == 0 && len > 0) {
		size_t cp = len < out_sz - 1 ? len : out_sz - 1;

		memcpy(out, v, cp);
		out[cp] = '\0';
		while (cp > 0 && (out[cp - 1] == ' ' || out[cp - 1] == '\r' || out[cp - 1] == '\n'))
			out[--cp] = '\0';
	}
}

int sdx_dms_query(struct sdx_dms_info *out, int timeout_ms)
{
	uint32_t node = 0, port = 0;
	uint8_t resp[1024];
	struct qrtr_qmi_msg m;
	int fd, rc, r;

	if (!out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));
	out->op_mode = -1;

	rc = sdx_qrtr_qmi_find(3, QRTR_SVC_DMS, &node, &port, timeout_ms);
	if (rc < 0)
		return rc;
	fd = sdx_qrtr_qmi_open();
	if (fd < 0)
		return fd;

	r = sdx_qrtr_qmi_req(fd, node, port, 0x0021, NULL, 0, resp, sizeof(resp), timeout_ms);
	if (r > 0 && qrtr_qmi_decode(resp, (size_t)r, &m) > 0 && qrtr_qmi_result(&m) == 0) {
		copy_tlv_str(&m, 0x01, out->manufacturer, sizeof(out->manufacturer));
		out->ok = 1;
	}
	r = sdx_qrtr_qmi_req(fd, node, port, 0x0022, NULL, 0, resp, sizeof(resp), timeout_ms);
	if (r > 0 && qrtr_qmi_decode(resp, (size_t)r, &m) > 0 && qrtr_qmi_result(&m) == 0)
		copy_tlv_str(&m, 0x01, out->model, sizeof(out->model));
	r = sdx_qrtr_qmi_req(fd, node, port, 0x0023, NULL, 0, resp, sizeof(resp), timeout_ms);
	if (r > 0 && qrtr_qmi_decode(resp, (size_t)r, &m) > 0 && qrtr_qmi_result(&m) == 0)
		copy_tlv_str(&m, 0x01, out->revision, sizeof(out->revision));
	r = sdx_qrtr_qmi_req(fd, node, port, 0x002d, NULL, 0, resp, sizeof(resp), timeout_ms);
	if (r > 0 && qrtr_qmi_decode(resp, (size_t)r, &m) > 0 && qrtr_qmi_result(&m) == 0) {
		const uint8_t *v;
		uint16_t len;

		if (qmi_tlv_get(m.tlv, m.tlv_len, 0x01, &v, &len) == 0 && len >= 1)
			out->op_mode = v[0];
		out->ok = 1;
	}
	close(fd);
	return out->ok ? 0 : -EIO;
}

int sdx_csd_query(struct sdx_csd_info *out, int timeout_ms)
{
	uint32_t node = 0, port = 0;
	uint8_t resp[512];
	struct qrtr_qmi_msg m;
	int fd, rc, r;

	if (!out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));

	rc = sdx_qrtr_qmi_find(2, QRTR_SVC_CSD, &node, &port, timeout_ms);
	if (rc < 0)
		return rc;
	fd = sdx_qrtr_qmi_open();
	if (fd < 0)
		return fd;

	/* QMI_CSD_QUERY_DRIVER_VERSION_REQ_V01 (0x0020) — strictly read-only. */
	r = sdx_qrtr_qmi_req(fd, node, port, 0x0020, NULL, 0, resp, sizeof(resp), timeout_ms);
	if (r > 0 && qrtr_qmi_decode(resp, (size_t)r, &m) > 0 && qrtr_qmi_result(&m) == 0) {
		const uint8_t *v;
		uint16_t len;

		out->ok = 1;
		out->node = node;
		out->port = port;
		if (qmi_tlv_get(m.tlv, m.tlv_len, 0x10, &v, &len) == 0 && len >= 4)
			out->version_raw = get_le32(v);
	}
	close(fd);
	return out->ok ? 0 : -EIO;
}