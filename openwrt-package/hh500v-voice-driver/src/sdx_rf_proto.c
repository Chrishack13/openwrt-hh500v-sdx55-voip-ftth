/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx_rf_proto.c - pure Qualcomm QMI NAS / Thermal TLV decoders and passive
 *                  receiver-only RF interference / jamming detector.
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "sdx.h"

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static int16_t le16s(const uint8_t *p)
{
	return (int16_t)le16(p);
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int32_t le32s(const uint8_t *p)
{
	return (int32_t)le32(p);
}

/* 3GPP TS 36.101 E-UTRA DL EARFCN -> Band & DL center frequency (0.1 MHz). */
int sdx_rf_earfcn_to_band(uint32_t earfcn, int *band_out, int *dl_mhz_x10_out)
{
	static const struct {
		int band;
		uint32_t n_low, n_high;
		int f_dl_low_x10;
	} tbl[] = {
		{  1,     0,   599, 21100 },
		{  2,   600,  1199, 19300 },
		{  3,  1200,  1949, 18050 },
		{  4,  1950,  2399, 21100 },
		{  5,  2400,  2649,  8690 },
		{  7,  2750,  3449, 26200 },
		{  8,  3450,  3799,  9250 },
		{ 20,  6150,  6449,  7910 },
		{ 28,  9210,  9659,  7580 },
		{ 32,  9920, 10359, 14520 },
		{ 38, 37750, 38249, 25700 },
		{ 40, 38650, 39649, 23000 },
		{ 41, 39650, 41589, 24960 },
		{ 42, 41590, 43589, 34000 },
	};

	for (size_t i = 0; i < sizeof(tbl) / sizeof(tbl[0]); i++) {
		if (earfcn >= tbl[i].n_low && earfcn <= tbl[i].n_high) {
			if (band_out)
				*band_out = tbl[i].band;
			if (dl_mhz_x10_out)
				*dl_mhz_x10_out = tbl[i].f_dl_low_x10 +
						  (int)(earfcn - tbl[i].n_low);
			return 1;
		}
	}
	if (band_out)
		*band_out = 0;
	if (dl_mhz_x10_out)
		*dl_mhz_x10_out = 0;
	return 0;
}

void sdx_rf_decode_plmn(const uint8_t plmn[3], char out[12])
{
	unsigned int mcc1 = plmn[0] & 0x0fu;
	unsigned int mcc2 = (plmn[0] >> 4) & 0x0fu;
	unsigned int mcc3 = plmn[1] & 0x0fu;
	unsigned int mnc3 = (plmn[1] >> 4) & 0x0fu;
	unsigned int mnc1 = plmn[2] & 0x0fu;
	unsigned int mnc2 = (plmn[2] >> 4) & 0x0fu;

	if (mcc1 > 9 || mcc2 > 9 || mcc3 > 9 || mnc1 > 9 || mnc2 > 9 ||
	    (mnc3 > 9 && mnc3 != 0x0fu)) {
		snprintf(out, 12, "unknown");
		return;
	}
	if (mnc3 == 0x0fu)
		snprintf(out, 12, "%u%u%u-%u%u", mcc1, mcc2, mcc3, mnc1, mnc2);
	else
		snprintf(out, 12, "%u%u%u-%u%u%u", mcc1, mcc2, mcc3, mnc1, mnc2, mnc3);
}

int sdx_rf_decode_signal(const uint8_t *tlv, size_t tlv_len, struct sdx_rf_signal *out)
{
	const uint8_t *v;
	uint16_t len;

	if (!tlv || !out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));

	if (qmi_tlv_get(tlv, tlv_len, 0x14, &v, &len) == 0 && len >= 6) {
		out->has_lte = 1;
		out->lte_rssi_dbm = (int)(int8_t)v[0];
		out->lte_rsrq_db = (int)(int8_t)v[1];
		out->lte_rsrp_dbm = (int)le16s(v + 2);
		out->lte_snr_x10_db = (int)le16s(v + 4);
	}
	if (qmi_tlv_get(tlv, tlv_len, 0x17, &v, &len) == 0 && len >= 4) {
		int16_t rsrp = le16s(v);
		int16_t snr = le16s(v + 2);

		if (rsrp != -32768 || snr != -32768) {
			out->has_nr5g = 1;
			out->nr5g_rsrp_dbm = (int)rsrp;
			out->nr5g_snr_x10_db = (int)snr;
		}
	}
	if (qmi_tlv_get(tlv, tlv_len, 0x18, &v, &len) == 0 && len >= 2) {
		int16_t rsrq = le16s(v);

		if (rsrq != -32768) {
			out->has_nr5g = 1;
			out->nr5g_rsrq_db = (int)rsrq;
		}
	}
	return (out->has_lte || out->has_nr5g) ? 0 : -ENOENT;
}

static int bw_enum_to_mhz(uint32_t bw)
{
	switch (bw) {
	case 0: return 1;
	case 1: return 3;
	case 2: return 5;
	case 3: return 10;
	case 4: return 15;
	case 5: return 20;
	default: return 0;
	}
}

int sdx_rf_decode_band(const uint8_t *tlv, size_t tlv_len, struct sdx_rf_band *out)
{
	const uint8_t *v;
	uint16_t len;

	if (!tlv || !out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));

	if (qmi_tlv_get(tlv, tlv_len, 0x11, &v, &len) == 0 && len >= 8 && v[0] >= 1) {
		out->valid = 1;
		out->radio_if = v[1];
		out->raw_band_class = le16(v + 2);
		out->channel = le32(v + 4);
	} else if (qmi_tlv_get(tlv, tlv_len, 0x01, &v, &len) == 0 && len >= 6 && v[0] >= 1) {
		out->valid = 1;
		out->radio_if = v[1];
		out->raw_band_class = le16(v + 2);
		out->channel = le16(v + 4);
	}
	if (!out->valid)
		return -ENOENT;

	if (out->radio_if == 0x08)
		sdx_rf_earfcn_to_band(out->channel, &out->band_num, &out->dl_mhz_x10);
	if (qmi_tlv_get(tlv, tlv_len, 0x12, &v, &len) == 0 && len >= 6 && v[0] >= 1)
		out->bw_mhz = bw_enum_to_mhz(le32(v + 2));
	return 0;
}

static void decode_rx_tlv(const uint8_t *v, uint16_t len, struct sdx_rf_rx_chain *c)
{
	if (len < 17)
		return;
	c->present = 1;
	c->tuned = v[0] ? 1 : 0;
	c->rx_pwr_x10_dbm = (int)le32s(v + 1);
	c->ecio_x10_db = (int)le32s(v + 5);
	c->rsrp_x10_dbm = (int)le32s(v + 13);
	if (len >= 21) {
		uint32_t ph = le32(v + 17);

		if (ph != 0xffffffffu && ph != 0x80000000u) {
			c->phase_valid = 1;
			c->phase_x100_deg = (int)ph;
		}
	}
}

int sdx_rf_decode_tx_rx(const uint8_t *tlv, size_t tlv_len, struct sdx_rf_tx_rx *out)
{
	static const uint8_t rx_tlvs[SDX_RF_MAX_CHAINS] = { 0x10, 0x11, 0x13, 0x14 };
	const uint8_t *v;
	uint16_t len;
	int any = 0;

	if (!tlv || !out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));

	for (int i = 0; i < SDX_RF_MAX_CHAINS; i++) {
		if (qmi_tlv_get(tlv, tlv_len, rx_tlvs[i], &v, &len) == 0 && len >= 17) {
			decode_rx_tlv(v, len, &out->rx[i]);
			any = 1;
		}
	}
	if (qmi_tlv_get(tlv, tlv_len, 0x12, &v, &len) == 0 && len >= 5) {
		out->tx_present = 1;
		out->tx_in_traffic = v[0] ? 1 : 0;
		out->tx_pwr_x10_dbm = (int)le32s(v + 1);
		any = 1;
	}
	return any ? 0 : -ENOENT;
}

int sdx_rf_decode_cells(const uint8_t *tlv, size_t tlv_len, struct sdx_rf_cells *out)
{
	const uint8_t *v;
	uint16_t len;

	if (!tlv || !out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));

	if (qmi_tlv_get(tlv, tlv_len, 0x13, &v, &len) == 0 && len >= 19) {
		uint32_t earfcn = le16(v + 10);
		uint16_t srv_pci = le16(v + 12);
		uint8_t n_cells = v[18];
		const uint8_t *ext_v;
		uint16_t ext_len;

		if (qmi_tlv_get(tlv, tlv_len, 0x27, &ext_v, &ext_len) == 0 && ext_len >= 4) {
			uint32_t e32 = le32(ext_v);

			if (e32)
				earfcn = e32;
		}
		out->valid = 1;
		out->ue_in_idle = v[0] ? 1 : 0;
		sdx_rf_decode_plmn(v + 1, out->plmn);
		out->tac = le16(v + 4);
		out->global_cell_id = le32(v + 6);
		out->serving_earfcn = earfcn;
		out->serving_pci = srv_pci;

		size_t pos = 19;
		for (uint8_t i = 0; i < n_cells && pos + 10 <= len; i++, pos += 10) {
			if (out->n_cells >= SDX_RF_MAX_CELLS)
				break;
			struct sdx_rf_cell *c = &out->cells[out->n_cells++];

			memset(c, 0, sizeof(*c));
			c->earfcn = earfcn;
			sdx_rf_earfcn_to_band(earfcn, &c->band_num, NULL);
			c->pci = le16(v + pos);
			c->rsrq_x10_db = (int)le16s(v + pos + 2);
			c->rsrp_x10_dbm = (int)le16s(v + pos + 4);
			c->rssi_x10_dbm = (int)le16s(v + pos + 6);
			c->srxlev = (int)le16s(v + pos + 8);
			c->is_serving = (c->pci == srv_pci) ? 1 : 0;
			c->is_inter_freq = 0;
			out->n_intra++;
		}
	}

	if (qmi_tlv_get(tlv, tlv_len, 0x14, &v, &len) == 0 && len >= 2) {
		uint8_t n_freqs = v[1];
		size_t pos = 2;

		for (uint8_t f = 0; f < n_freqs && pos + 6 <= len; f++) {
			uint32_t earfcn = le16(v + pos);
			uint8_t n_cells = v[pos + 5];

			pos += 6;
			if (out->n_inter_freqs < SDX_RF_MAX_INTER_FREQS)
				out->inter_earfcns[out->n_inter_freqs++] = earfcn;
			for (uint8_t i = 0; i < n_cells && pos + 10 <= len; i++, pos += 10) {
				if (out->n_cells >= SDX_RF_MAX_CELLS)
					continue;
				struct sdx_rf_cell *c = &out->cells[out->n_cells++];

				memset(c, 0, sizeof(*c));
				c->earfcn = earfcn;
				sdx_rf_earfcn_to_band(earfcn, &c->band_num, NULL);
				c->pci = le16(v + pos);
				c->rsrq_x10_db = (int)le16s(v + pos + 2);
				c->rsrp_x10_dbm = (int)le16s(v + pos + 4);
				c->rssi_x10_dbm = (int)le16s(v + pos + 6);
				c->srxlev = (int)le16s(v + pos + 8);
				c->is_serving = 0;
				c->is_inter_freq = 1;
				out->n_inter++;
			}
		}
	}
	return out->valid ? 0 : -ENOENT;
}

int sdx_ts_decode_sensor_list(const uint8_t *tlv, size_t tlv_len,
			      char names[][32], size_t max)
{
	const uint8_t *v;
	uint16_t len;
	size_t count = 0, pos = 1;

	if (!tlv || !names || !max)
		return -EINVAL;
	if (qmi_tlv_get(tlv, tlv_len, 0x10, &v, &len) != 0 || len < 1)
		return -ENOENT;
	uint8_t n = v[0];
	for (uint8_t i = 0; i < n && pos < len && count < max; i++) {
		uint8_t sl = v[pos++];

		if (pos + sl > len)
			break;
		size_t cp = sl < 31 ? sl : 31;

		memcpy(names[count], v + pos, cp);
		names[count][cp] = '\0';
		count++;
		pos += sl;
	}
	return (int)count;
}

int sdx_ts_decode_temp_ind(const uint8_t *tlv, size_t tlv_len, int *temp_x10_c)
{
	const uint8_t *v;
	uint16_t len;
	float f;

	if (!tlv || !temp_x10_c)
		return -EINVAL;
	if (qmi_tlv_get(tlv, tlv_len, 0x10, &v, &len) != 0 || len != 4)
		return -ENOENT;
	memcpy(&f, v, 4);
	if (isnan(f) || isinf(f) || f < -300.0f || f > 300.0f)
		return -ERANGE;
	*temp_x10_c = (int)(f >= 0.0f ? (f * 10.0f + 0.5f) : (f * 10.0f - 0.5f));
	return 0;
}

void sdx_jam_init(struct sdx_jam_detector *d)
{
	if (d)
		memset(d, 0, sizeof(*d));
}

const char *sdx_jam_level_name(enum sdx_jam_level lvl)
{
	switch (lvl) {
	case SDX_JAM_CALIBRATING:  return "CALIBRATING";
	case SDX_JAM_NORMAL:       return "NORMAL";
	case SDX_JAM_ELEVATED:     return "ELEVATED";
	case SDX_JAM_INTERFERENCE: return "INTERFERENCE";
	case SDX_JAM_SUSPECTED:    return "JAMMING_SUSPECTED";
	default:                   return "UNKNOWN";
	}
}

void sdx_jam_update(struct sdx_jam_detector *d, const struct sdx_rf_snapshot *snap,
		    struct sdx_jam_report *out)
{
	double div_db = 0.0, snr_db = 0.0, rsrq_db = 0.0, imbal_db = 0.0;
	int have_mimo = 0, rx_sat = 0, nb_cnt = 0;

	if (!d || !snap || !out)
		return;
	memset(out, 0, sizeof(*out));

	if (!snap->sig.has_lte) {
		out->level = SDX_JAM_CALIBRATING;
		snprintf(out->reason, sizeof(out->reason), "no LTE signal sample");
		return;
	}

	div_db = (double)(snap->sig.lte_rssi_dbm - snap->sig.lte_rsrp_dbm);
	snr_db = (double)snap->sig.lte_snr_x10_db / 10.0;
	rsrq_db = (double)snap->sig.lte_rsrq_db;

	if (snap->lte_trx.rx[0].tuned && snap->lte_trx.rx[1].tuned) {
		double p0 = (double)snap->lte_trx.rx[0].rx_pwr_x10_dbm / 10.0;
		double p1 = (double)snap->lte_trx.rx[1].rx_pwr_x10_dbm / 10.0;

		imbal_db = fabs(p0 - p1);
		have_mimo = 1;
		if (p0 > -45.0 || p1 > -45.0)
			rx_sat = 1;
	}
	if (snap->sig.lte_rssi_dbm > -45)
		rx_sat = 1;

	if (snap->cells.valid) {
		nb_cnt = snap->cells.n_intra + snap->cells.n_inter;
		if (nb_cnt > 0)
			nb_cnt--;
	}

	out->div_db = div_db;
	out->mimo_imbal_db = imbal_db;
	out->rx_saturated = rx_sat;

	if (d->samples == 0) {
		d->ewma_div_db = div_db;
		d->ewma_div_var = 4.0;
		d->ewma_snr_db = snr_db;
		d->ewma_rsrq_db = rsrq_db;
		d->ewma_imbal_db = imbal_db;
		d->ewma_neighbors = (double)nb_cnt;
		if (snap->cells.valid)
			d->last_pci = snap->cells.serving_pci;
		d->samples = 1;
		out->level = SDX_JAM_CALIBRATING;
		snprintf(out->reason, sizeof(out->reason), "baseline warmup (1/3)");
		return;
	}

	double div_delta = div_db - d->ewma_div_db;
	double div_std = sqrt(d->ewma_div_var < 1.0 ? 1.0 : d->ewma_div_var);
	double div_z = div_delta / div_std;
	double snr_drop = d->ewma_snr_db - snr_db;
	double rsrq_drop = d->ewma_rsrq_db - rsrq_db;
	double imbal_delta = have_mimo ? (imbal_db - d->ewma_imbal_db) : 0.0;
	int nb_drop = (snap->cells.valid && d->ewma_neighbors >= 1.5 && nb_cnt == 0) ? 1 : 0;

	out->div_delta_db = div_delta;
	out->div_zscore = div_z;
	out->snr_drop_db = snr_drop;
	out->rsrq_drop_db = rsrq_drop;
	out->neighbor_drop = nb_drop;

	if (d->samples < 3) {
		double a = 0.35;

		d->ewma_div_db = (1.0 - a) * d->ewma_div_db + a * div_db;
		d->ewma_div_var = (1.0 - a) * d->ewma_div_var + a * (div_delta * div_delta);
		d->ewma_snr_db = (1.0 - a) * d->ewma_snr_db + a * snr_db;
		d->ewma_rsrq_db = (1.0 - a) * d->ewma_rsrq_db + a * rsrq_db;
		if (have_mimo)
			d->ewma_imbal_db = (1.0 - a) * d->ewma_imbal_db + a * imbal_db;
		if (snap->cells.valid)
			d->ewma_neighbors = (1.0 - a) * d->ewma_neighbors + a * (double)nb_cnt;
		d->samples++;
		out->level = SDX_JAM_CALIBRATING;
		snprintf(out->reason, sizeof(out->reason), "baseline warmup (%u/3)", d->samples);
		return;
	}

	d->cusum_div += (div_delta - 3.0);
	if (d->cusum_div < 0.0)
		d->cusum_div = 0.0;
	if (d->cusum_div > 40.0)
		d->cusum_div = 40.0;

	double score = 0.0;

	if (div_delta > 4.0)
		score += (div_delta - 4.0) * 4.0;
	if (div_z > 2.5)
		score += (div_z - 2.5) * 6.0;
	if (d->cusum_div > 6.0)
		score += (d->cusum_div - 6.0) * 1.5;
	if (snr_drop > 4.0)
		score += (snr_drop - 4.0) * 3.5;
	if (rsrq_drop > 3.0)
		score += (rsrq_drop - 3.0) * 4.0;
	if (imbal_delta > 6.0)
		score += (imbal_delta - 6.0) * 2.5;
	if (rx_sat && (snr_drop > 3.0 || div_delta > 4.0 || snr_db < 0.0))
		score += 20.0;
	if (nb_drop)
		score += 15.0;

	if (score < 0.0) score = 0.0;
	if (score > 100.0) score = 100.0;
	out->score = (int)(score + 0.5);

	if (out->score >= 70)
		out->level = SDX_JAM_SUSPECTED;
	else if (out->score >= 45)
		out->level = SDX_JAM_INTERFERENCE;
	else if (out->score >= 20)
		out->level = SDX_JAM_ELEVATED;
	else
		out->level = SDX_JAM_NORMAL;

	if (out->level == SDX_JAM_NORMAL) {
		snprintf(out->reason, sizeof(out->reason), "nominal passive RF baseline");
	} else {
		snprintf(out->reason, sizeof(out->reason),
			 "div=%+.1fdB(z=%.1f) snr_drop=%.1fdB rsrq_drop=%.1fdB%s%s",
			 div_delta, div_z, snr_drop, rsrq_drop,
			 rx_sat ? " RX_SAT" : "", nb_drop ? " NB_WIPEOUT" : "");
	}

	if (out->level == SDX_JAM_NORMAL) {
		double a = 0.10;

		d->ewma_div_db = (1.0 - a) * d->ewma_div_db + a * div_db;
		d->ewma_div_var = (1.0 - a) * d->ewma_div_var + a * (div_delta * div_delta);
		d->ewma_snr_db = (1.0 - a) * d->ewma_snr_db + a * snr_db;
		d->ewma_rsrq_db = (1.0 - a) * d->ewma_rsrq_db + a * rsrq_db;
		if (have_mimo)
			d->ewma_imbal_db = (1.0 - a) * d->ewma_imbal_db + a * imbal_db;
		if (snap->cells.valid)
			d->ewma_neighbors = (1.0 - a) * d->ewma_neighbors + a * (double)nb_cnt;
	}
	if (snap->cells.valid && d->last_pci && snap->cells.serving_pci != d->last_pci)
		d->pci_changes++;
	if (snap->cells.valid)
		d->last_pci = snap->cells.serving_pci;
	d->samples++;
}