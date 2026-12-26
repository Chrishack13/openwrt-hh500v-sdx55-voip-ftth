/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Unit & fuzz tests for sdx_rf_proto.c (NAS/Thermal TLV decoders + passive jamming detector).
 */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "sdx.h"

static int checks;
#define CHECK(x) do { assert(x); checks++; } while (0)

static void test_earfcn_and_plmn(void)
{
	int band = 0, mhz_x10 = 0;
	char plmn[12];

	/* Real Greek LTE bands observed on HH500V SDX55 */
	CHECK(sdx_rf_earfcn_to_band(1451, &band, &mhz_x10) == 1);
	CHECK(band == 3 && mhz_x10 == 18301);	/* 1830.1 MHz */
	CHECK(sdx_rf_earfcn_to_band(9360, &band, &mhz_x10) == 1);
	CHECK(band == 28 && mhz_x10 == 7730);	/* 773.0 MHz */
	CHECK(sdx_rf_earfcn_to_band(2850, &band, &mhz_x10) == 1);
	CHECK(band == 7 && mhz_x10 == 26300);	/* 2630.0 MHz */
	CHECK(sdx_rf_earfcn_to_band(100, &band, &mhz_x10) == 1);
	CHECK(band == 1 && mhz_x10 == 21200);	/* 2120.0 MHz */
	CHECK(sdx_rf_earfcn_to_band(6300, &band, &mhz_x10) == 1);
	CHECK(band == 20 && mhz_x10 == 8060);	/* 806.0 MHz */
	CHECK(sdx_rf_earfcn_to_band(999999, &band, &mhz_x10) == 0);
	CHECK(band == 0 && mhz_x10 == 0);

	/* 3GPP BCD PLMN: 02 f2 50 -> 202-05 (Vodafone GR) */
	const uint8_t vdf[3] = { 0x02, 0xf2, 0x50 };
	sdx_rf_decode_plmn(vdf, plmn);
	CHECK(!strcmp(plmn, "202-05"));

	/* 3-digit MNC: 13 00 14 -> 310-410 */
	const uint8_t att[3] = { 0x13, 0x00, 0x14 };
	sdx_rf_decode_plmn(att, plmn);
	CHECK(!strcmp(plmn, "310-410"));
}

static void test_live_captured_nas_tlvs(void)
{
	/* Exact TLV payload captured live from HH500V SDX55 NAS 0x004F */
	const uint8_t sig_tlv[] = {
		0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x14, 0x06, 0x00, 0xcb, 0xf3, 0xa8, 0xff, 0x42, 0x00,
		0x17, 0x04, 0x00, 0x00, 0x80, 0x00, 0x80,
		0x18, 0x02, 0x00, 0x00, 0x80
	};
	struct sdx_rf_signal sig;

	CHECK(sdx_rf_decode_signal(sig_tlv, sizeof(sig_tlv), &sig) == 0);
	CHECK(sig.has_lte == 1 && sig.has_nr5g == 0);
	CHECK(sig.lte_rssi_dbm == -53);
	CHECK(sig.lte_rsrq_db == -13);
	CHECK(sig.lte_rsrp_dbm == -88);
	CHECK(sig.lte_snr_x10_db == 66);

	/* Exact TLV payload captured live from HH500V SDX55 NAS 0x0031 */
	const uint8_t band_tlv[] = {
		0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x01, 0x06, 0x00, 0x01, 0x08, 0x91, 0x00, 0xab, 0x05,
		0x11, 0x08, 0x00, 0x01, 0x08, 0x91, 0x00, 0xab, 0x05, 0x00, 0x00,
		0x12, 0x06, 0x00, 0x01, 0x08, 0x05, 0x00, 0x00, 0x00
	};
	struct sdx_rf_band band;

	CHECK(sdx_rf_decode_band(band_tlv, sizeof(band_tlv), &band) == 0);
	CHECK(band.valid == 1 && band.radio_if == 0x08);
	CHECK(band.channel == 1451 && band.band_num == 3 && band.dl_mhz_x10 == 18301);
	CHECK(band.bw_mhz == 20);

	/* Exact TLV payload captured live from HH500V SDX55 NAS 0x005A (LTE RX0/RX1/TX) */
	const uint8_t trx_tlv[] = {
		0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x10, 0x15, 0x00,
		0x01, 0xea, 0xfd, 0xff, 0xff, 0x6b, 0xff, 0xff, 0xff,
		0x00, 0x00, 0x00, 0x80, 0x8d, 0xfc, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00,
		0x11, 0x15, 0x00,
		0x01, 0xd6, 0xfd, 0xff, 0xff, 0x62, 0xff, 0xff, 0xff,
		0x00, 0x00, 0x00, 0x80, 0x70, 0xfc, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00,
		0x12, 0x05, 0x00, 0x00, 0x00, 0x80, 0xff, 0xff
	};
	struct sdx_rf_tx_rx trx;

	CHECK(sdx_rf_decode_tx_rx(trx_tlv, sizeof(trx_tlv), &trx) == 0);
	CHECK(trx.rx[0].present && trx.rx[0].tuned);
	CHECK(trx.rx[0].rx_pwr_x10_dbm == -534);
	CHECK(trx.rx[0].ecio_x10_db == -149);
	CHECK(trx.rx[0].rsrp_x10_dbm == -883);
	CHECK(trx.rx[1].present && trx.rx[1].tuned);
	CHECK(trx.rx[1].rx_pwr_x10_dbm == -554);
	CHECK(trx.rx[1].rsrp_x10_dbm == -912);
	CHECK(trx.tx_present && !trx.tx_in_traffic);

	/* Live captured intra-freq TLV 0x13 (39 bytes) */
	const uint8_t cell_tlv[] = {
		0x13, 39, 0x00,
		0x01, 0x02, 0xf2, 0x50, 0x06, 0x0c, 0x05, 0xe7, 0x15, 0x00,
		0xab, 0x05, 0xb9, 0x00, 0x06, 0x0e, 0x0a, 0x3c, 0x02,
		/* cell 0: PCI 185, RSRQ -13.1, RSRP -88.0, RSSI -54.9, srxlev 40 */
		0xb9, 0x00, 0x7d, 0xff, 0x90, 0xfc, 0xdb, 0xfd, 0x28, 0x00,
		/* cell 1: PCI 408, RSRQ -19.6, RSRP -100.7, RSSI -69.0, srxlev 27 */
		0x98, 0x01, 0x3c, 0xff, 0x11, 0xfc, 0x4e, 0xfd, 0x1b, 0x00
	};
	struct sdx_rf_cells cells;

	CHECK(sdx_rf_decode_cells(cell_tlv, sizeof(cell_tlv), &cells) == 0);
	CHECK(cells.valid && cells.ue_in_idle);
	CHECK(!strcmp(cells.plmn, "202-05"));
	CHECK(cells.tac == 3078 && cells.global_cell_id == 1435397u);
	CHECK(cells.serving_earfcn == 1451 && cells.serving_pci == 185);
	CHECK(cells.n_intra == 2 && cells.n_cells == 2);
	CHECK(cells.cells[0].is_serving && cells.cells[0].pci == 185 && cells.cells[0].rsrp_x10_dbm == -880);
	CHECK(!cells.cells[1].is_serving && cells.cells[1].pci == 408 && cells.cells[1].rsrp_x10_dbm == -1007);
}

static void test_thermal_decoders(void)
{
	const uint8_t list_tlv[] = {
		0x10, 14, 0x00, 0x02,
		0x04, 'p', 'a', '_', '1',
		0x07, 'x', 'o', '_', 't', 'h', 'e', 'r'
	};
	char names[4][32];
	int n = sdx_ts_decode_sensor_list(list_tlv, sizeof(list_tlv), names, 4);

	CHECK(n == 2);
	CHECK(!strcmp(names[0], "pa_1"));
	CHECK(!strcmp(names[1], "xo_ther"));

	/* IEEE-754 float 58.0f = 0x42680000 LE -> 00 00 68 42 */
	const uint8_t temp_tlv[] = { 0x10, 0x04, 0x00, 0x00, 0x00, 0x68, 0x42 };
	int t = 0;

	CHECK(sdx_ts_decode_temp_ind(temp_tlv, sizeof(temp_tlv), &t) == 0);
	CHECK(t == 580);
}

static struct sdx_rf_snapshot make_rf(int rssi, int rsrp, int rsrq, int snr_x10,
				      int rx0_x10, int rx1_x10, int n_neighbors)
{
	struct sdx_rf_snapshot s;

	memset(&s, 0, sizeof(s));
	s.sig.has_lte = 1;
	s.sig.lte_rssi_dbm = rssi;
	s.sig.lte_rsrp_dbm = rsrp;
	s.sig.lte_rsrq_db = rsrq;
	s.sig.lte_snr_x10_db = snr_x10;
	s.lte_trx.rx[0].present = s.lte_trx.rx[0].tuned = 1;
	s.lte_trx.rx[0].rx_pwr_x10_dbm = rx0_x10;
	s.lte_trx.rx[1].present = s.lte_trx.rx[1].tuned = 1;
	s.lte_trx.rx[1].rx_pwr_x10_dbm = rx1_x10;
	s.cells.valid = 1;
	s.cells.serving_pci = 185;
	s.cells.n_intra = 1 + n_neighbors;
	return s;
}

static void test_passive_jamming_detector(void)
{
	struct sdx_jam_detector d;
	struct sdx_jam_report r;

	sdx_jam_init(&d);

	/* 1. Warmup (3 nominal samples) */
	for (int i = 0; i < 3; i++) {
		struct sdx_rf_snapshot s = make_rf(-54, -88, -13, 65, -540, -560, 2);
		sdx_jam_update(&d, &s, &r);
		CHECK(r.level == SDX_JAM_CALIBRATING);
	}

	/* 2. Normal steady-state operation (small +/- 1-2 dB fading -> must stay NORMAL) */
	for (int i = 0; i < 6; i++) {
		struct sdx_rf_snapshot s = make_rf(-53 - (i % 2), -88, -13, 62 + (i % 4), -535, -558, 2);
		sdx_jam_update(&d, &s, &r);
		CHECK(r.level == SDX_JAM_NORMAL && r.score < 20);
	}

	/* 3. Simulated broadband barrage interference:
	 *    Wideband RSSI spikes from -54 to -38 dBm (+16 dB!), RX saturated,
	 *    RSRP holds/drops to -92 dBm, SINR collapses from +6.5 to -6.0 dB,
	 *    RSRQ drops to -20 dB, neighbors vanish! */
	struct sdx_rf_snapshot jam = make_rf(-38, -92, -20, -60, -380, -490, 0);
	sdx_jam_update(&d, &jam, &r);
	CHECK(r.level == SDX_JAM_SUSPECTED);
	CHECK(r.score >= 70);
	CHECK(r.rx_saturated == 1);
	CHECK(r.neighbor_drop == 1);
	CHECK(r.div_delta_db > 15.0);
}

static void test_fuzz_rf_tlvs(void)
{
	uint8_t buf[256];
	uint32_t seed = 0x12345678u;

	for (int i = 0; i < 20000; i++) {
		size_t len = (seed >> 16) % sizeof(buf);
		struct sdx_rf_signal sig;
		struct sdx_rf_band band;
		struct sdx_rf_tx_rx trx;
		struct sdx_rf_cells cells;
		int temp;

		for (size_t j = 0; j < len; j++) {
			seed = seed * 1103515245u + 12345u;
			buf[j] = (uint8_t)(seed >> 16);
		}
		(void)sdx_rf_decode_signal(buf, len, &sig);
		(void)sdx_rf_decode_band(buf, len, &band);
		(void)sdx_rf_decode_tx_rx(buf, len, &trx);
		(void)sdx_rf_decode_cells(buf, len, &cells);
		(void)sdx_ts_decode_temp_ind(buf, len, &temp);
	}
	checks++;
}

int main(void)
{
	test_earfcn_and_plmn();
	test_live_captured_nas_tlvs();
	test_thermal_decoders();
	test_passive_jamming_detector();
	test_fuzz_rf_tlvs();
	printf("test_rf_proto: %d checks passed\n", checks);
	return 0;
}