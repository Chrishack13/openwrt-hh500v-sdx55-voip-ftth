/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx_cli_ext.c - bare-metal hardware, QRTR probe, passive RF/jamming, and
 *                 29-sensor thermal CLI commands (human-readable & --json).
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "sdx.h"

void sdx_json_string(FILE *f, const char *s);

static volatile sig_atomic_t watch_stop;

static void on_watch_sig(int sig)
{
	(void)sig;
	watch_stop = 1;
}

static const char *op_mode_name(int mode)
{
	switch (mode) {
	case 0: return "online";
	case 1: return "low_power";
	case 2: return "factory_test";
	case 3: return "offline";
	case 4: return "resetting";
	case 5: return "shutting_down";
	case 6: return "persistent_lpm";
	default: return "unknown";
	}
}

static const char *rat_name(uint8_t rif)
{
	switch (rif) {
	case 0x04: return "GSM";
	case 0x05: return "UMTS";
	case 0x08: return "LTE";
	case 0x0c: return "NR5G";
	default:   return "OTHER";
	}
}

/* ---- hh500v-sdx hw [--json] ---------------------------------------------- */

int sdx_cmd_hw(int json)
{
	struct sdx_mhi_hw hw;
	int rc = sdx_mhi_read_hw("0000:01:00.0", "mhi0", &hw);

	if (rc < 0) {
		fprintf(stderr, "hh500v-sdx: hw: %s\n", strerror(-rc));
		return EXIT_FAILURE;
	}
	if (json) {
		printf("{\"source\":\"%s\",\"pci\":{\"vendor\":\"0x%04x\",\"device\":\"0x%04x\","
		       "\"subvendor\":\"0x%04x\",\"subdevice\":\"0x%04x\","
		       "\"link_speed\":", hw.via_kmod ? "kernel-kmod" : "sysfs-debugfs", hw.vendor, hw.device, hw.subvendor, hw.subdevice);
		sdx_json_string(stdout, hw.link_speed);
		printf(",\"link_width\":");
		sdx_json_string(stdout, hw.link_width);
		printf(",\"power_state\":");
		sdx_json_string(stdout, hw.power_state);
		printf(",\"bar0\":[\"0x%" PRIx64 "\",\"0x%" PRIx64 "\"],"
		       "\"bar2\":[\"0x%" PRIx64 "\",\"0x%" PRIx64 "\"],\"msi_irqs\":[",
		       hw.bar0_start, hw.bar0_end, hw.bar2_start, hw.bar2_end);
		for (int i = 0; i < hw.n_irqs; i++)
			printf("%s%d", i ? "," : "", hw.irqs[i]);
		printf("]},\"mhi\":{\"pm_state\":");
		sdx_json_string(stdout, hw.pm_state);
		printf(",\"mhi_state\":");
		sdx_json_string(stdout, hw.mhi_state);
		printf(",\"ee\":");
		sdx_json_string(stdout, hw.ee_name);
		printf(",\"m0\":%" PRIu64 ",\"m2\":%" PRIu64 ",\"m3\":%" PRIu64
		       ",\"dev_wake\":%d,\"pending\":%d,\"regs_valid\":%s",
		       hw.m0_count, hw.m2_count, hw.m3_count, hw.dev_wake,
		       hw.pending_pkts, hw.regs_valid ? "true" : "false");
		if (hw.regs_valid) {
			printf(",\"regs\":{\"mhi_reglen\":\"0x%x\",\"mhi_ver\":\"0x%x\","
			       "\"mhi_cfg\":\"0x%x\",\"max_channels\":%u,"
			       "\"event_rings\":%u,\"hw_event_rings\":%u,"
			       "\"mhi_ctrl\":\"0x%x\",\"mhi_status\":\"0x%x\","
			       "\"bhi_execenv\":\"0x%x\",\"bhi_status\":\"0x%x\"}",
			       hw.mhi_reglen, hw.mhi_ver, hw.mhi_cfg,
			       hw.max_channels, hw.num_event_rings, hw.num_hw_event_rings,
			       hw.mhi_ctrl, hw.mhi_status, hw.bhi_execenv, hw.bhi_status);
		}
		printf(",\"secure_boot_fused\":%s", hw.has_oem_pk_hash ? "true" : "false");
		if (hw.has_oem_pk_hash) {
			printf(",\"oem_pk_hash_head\":\"%08x%08x%08x%08x\"",
			       hw.oem_pk_hash[0], hw.oem_pk_hash[1],
			       hw.oem_pk_hash[2], hw.oem_pk_hash[3]);
		}
		printf(",\"channels\":[");
		for (size_t i = 0; i < hw.n_chans; i++) {
			const struct sdx_mhi_chan *c = &hw.chans[i];

			printf("%s{\"name\":", i ? "," : "");
			sdx_json_string(stdout, c->name);
			printf(",\"id\":%d,\"dir\":\"%s\",\"state\":\"0x%x\","
			       "\"er\":%u,\"base\":\"0x%" PRIx64 "\",\"len\":\"0x%" PRIx64 "\","
			       "\"rp\":\"0x%" PRIx64 "\",\"wp\":\"0x%" PRIx64 "\",\"db\":\"0x%" PRIx64 "\"}",
			       c->id, c->type == 1 ? "UL" : (c->type == 2 ? "DL" : "?"),
			       c->state, c->event_ring, c->base, c->len, c->rp, c->wp, c->db);
		}
		printf("],\"events\":[");
		for (size_t i = 0; i < hw.n_events; i++) {
			const struct sdx_mhi_event *e = &hw.events[i];

			printf("%s{\"index\":%d,\"intmod_ms\":%u,\"base\":\"0x%" PRIx64 "\","
			       "\"len\":\"0x%" PRIx64 "\",\"rp\":\"0x%" PRIx64 "\",\"wp\":\"0x%" PRIx64 "\"}",
			       i ? "," : "", e->index, e->intmod_time, e->base, e->len, e->rp, e->wp);
		}
		puts("]}}");
		return EXIT_SUCCESS;
	}

	printf("PCIe 0000:01:00.0: %04x:%04x (sub %04x:%04x)  link: %s x%s (max %s x%s)  pm: %s\n",
	       hw.vendor, hw.device, hw.subvendor, hw.subdevice,
	       hw.link_speed, hw.link_width, hw.max_link_speed, hw.max_link_width,
	       hw.power_state);
	printf("  BAR0 MMIO: 0x%" PRIx64 "-0x%" PRIx64 "  BAR2: 0x%" PRIx64 "-0x%" PRIx64 "  MSI IRQs (%d):",
	       hw.bar0_start, hw.bar0_end, hw.bar2_start, hw.bar2_end, hw.n_irqs);
	for (int i = 0; i < hw.n_irqs; i++)
		printf(" %d", hw.irqs[i]);
	printf("\n");
	printf("MHI state: %s (PM=%s, EE=%s)  transitions: M0=%" PRIu64 " M2=%" PRIu64 " M3=%" PRIu64 "\n",
	       hw.mhi_state, hw.pm_state, hw.ee_name, hw.m0_count, hw.m2_count, hw.m3_count);
	if (hw.regs_valid) {
		printf("  BAR0 regs: MHI_VER=0x%x MHI_REGLEN=0x%x MHI_CFG=0x%x (%u ch, %u ER, %u HW-ER)\n",
		       hw.mhi_ver, hw.mhi_reglen, hw.mhi_cfg,
		       hw.max_channels, hw.num_event_rings, hw.num_hw_event_rings);
		printf("             MHI_CTRL=0x%x MHI_STATUS=0x%x BHI_EXECENV=0x%x BHI_STATUS=0x%x\n",
		       hw.mhi_ctrl, hw.mhi_status, hw.bhi_execenv, hw.bhi_status);
	}
	if (hw.has_oem_pk_hash) {
		printf("  Secure Boot OEM_PK_HASH (fused): %08x %08x %08x %08x ...\n",
		       hw.oem_pk_hash[0], hw.oem_pk_hash[1],
		       hw.oem_pk_hash[2], hw.oem_pk_hash[3]);
	}
	printf("MHI DMA Channels (%zu):\n", hw.n_chans);
	for (size_t i = 0; i < hw.n_chans; i++) {
		const struct sdx_mhi_chan *c = &hw.chans[i];

		printf("  %-8s ch=%-3d %-2s state=0x%x er=%u base=0x%-8" PRIx64 " len=0x%-4" PRIx64 " rp=0x%-8" PRIx64 " wp=0x%-8" PRIx64 "\n",
		       c->name, c->id, c->type == 1 ? "UL" : (c->type == 2 ? "DL" : "??"),
		       c->state, c->event_ring, c->base, c->len, c->rp, c->wp);
	}
	printf("MHI Event Rings (%zu):\n", hw.n_events);
	for (size_t i = 0; i < hw.n_events; i++) {
		const struct sdx_mhi_event *e = &hw.events[i];

		printf("  ER[%d] intmod=%ums base=0x%-8" PRIx64 " len=0x%-4" PRIx64 " rp=0x%-8" PRIx64 " wp=0x%-8" PRIx64 "\n",
		       e->index, e->intmod_time, e->base, e->len, e->rp, e->wp);
	}
	return EXIT_SUCCESS;
}

/* ---- hh500v-sdx probe [--json] ------------------------------------------- */

int sdx_cmd_probe(int json)
{
	struct sdx_service list[256];
	struct sdx_dms_info dms;
	struct sdx_csd_info csd;
	int n, fd;

	sdx_dms_query(&dms, 600);
	sdx_csd_query(&csd, 600);
	n = sdx_qrtr_lookup(list, 256, 1000);
	if (n < 0) {
		fprintf(stderr, "hh500v-sdx: probe: %s\n", strerror(-n));
		return EXIT_FAILURE;
	}
	fd = sdx_qrtr_qmi_open();
	if (fd < 0) {
		fprintf(stderr, "hh500v-sdx: qrtr socket: %s\n", strerror(-fd));
		return EXIT_FAILURE;
	}

	if (json) {
		int first = 1;

		printf("{\"dms\":{\"ok\":%s,\"manufacturer\":", dms.ok ? "true" : "false");
		sdx_json_string(stdout, dms.manufacturer);
		printf(",\"model\":");
		sdx_json_string(stdout, dms.model);
		printf(",\"revision\":");
		sdx_json_string(stdout, dms.revision);
		printf(",\"op_mode\":\"%s\"},\"apss_csd\":{\"ok\":%s,\"node\":%u,\"port\":%u,"
		       "\"version\":\"0x%08x\"},\"services\":[",
		       op_mode_name(dms.op_mode), csd.ok ? "true" : "false",
		       csd.node, csd.port, csd.version_raw);
		for (int i = 0; i < n; i++) {
			uint8_t resp[2048];
			struct qrtr_qmi_msg m;
			int r, qerr = -1, nmsgs = 0;

			int probed = 1, reach = 0;

			if (list[i].service == 4097 || list[i].service == 4096 || list[i].node == 7)
				continue;
			/* Never blast generic 0x001E to Node 2 APSS private/non-QMI ports. */
			if (list[i].node == 2) {
				probed = (list[i].service == 20);
				reach = (list[i].service == 20 && csd.ok);
				qerr = reach ? 0 : -1;
			} else {
				r = sdx_qrtr_qmi_req(fd, list[i].node, list[i].port, 0x001e,
						     NULL, 0, resp, sizeof(resp), 250);
				if (r > 0 && qrtr_qmi_decode(resp, (size_t)r, &m) > 0) {
					reach = 1;
					qerr = qrtr_qmi_result(&m);
					if (qerr == 0)
						nmsgs = qrtr_qmi_parse_supported(m.tlv, m.tlv_len, NULL, 0);
				}
			}
			printf("%s{\"node\":%u,\"service\":%u,\"version\":%u,\"port\":%u,\"name\":",
			       first ? "" : ",", list[i].node, list[i].service,
			       list[i].version, list[i].port);
			sdx_json_string(stdout, sdx_service_name(list[i].service));
			printf(",\"probed\":%s,\"reachable\":%s,\"qmi_err\":%d,\"supported_msgs\":%d}",
			       probed ? "true" : "false", reach ? "true" : "false", qerr, nmsgs);
			first = 0;
		}
		puts("]}");
		close(fd);
		return EXIT_SUCCESS;
	}

	printf("DMS (Node 3 MPSS): %s %s  rev=\"%s\"  mode=%s\n",
	       dms.ok ? dms.manufacturer : "?", dms.ok ? dms.model : "?",
	       dms.ok ? dms.revision : "?", op_mode_name(dms.op_mode));
	if (csd.ok) {
		printf("CSD (Node %u APSS Core Sound Driver, port %u): REACHABLE  version=0x%08x (v%u.%u)\n",
		       csd.node, csd.port, csd.version_raw,
		       (csd.version_raw >> 24) & 0xffu, (csd.version_raw >> 16) & 0xffu);
	} else {
		printf("CSD (Node 2 APSS Core Sound Driver): unreachable\n");
	}
	printf("QRTR Live QMI Bus Probe (skipping DIAG/TFTP/WLAN):\n");
	for (int i = 0; i < n; i++) {
		uint8_t resp[2048];
		struct qrtr_qmi_msg m;
		int r, qerr = -1, nmsgs = 0;

		if (list[i].service == 4097 || list[i].service == 4096 || list[i].node == 7)
			continue;
		printf("  node=%u svc=%-4u v%-2u port=%-5u %-38s ",
		       list[i].node, list[i].service, list[i].version,
		       list[i].port, sdx_service_name(list[i].service));
		if (list[i].node == 2) {
			if (list[i].service == 20 && csd.ok)
				printf("OK (CSD v%u.%u via 0x0020)\n",
				       (csd.version_raw >> 24) & 0xffu,
				       (csd.version_raw >> 16) & 0xffu);
			else if (list[i].service == 20)
				printf("NS-registered (CSD 0x0020 no-reply)\n");
			else
				printf("NS-registered (APSS passive)\n");
			continue;
		}
		r = sdx_qrtr_qmi_req(fd, list[i].node, list[i].port, 0x001e,
				     NULL, 0, resp, sizeof(resp), 250);
		if (r > 0 && qrtr_qmi_decode(resp, (size_t)r, &m) > 0) {
			qerr = qrtr_qmi_result(&m);
			if (qerr == 0)
				nmsgs = qrtr_qmi_parse_supported(m.tlv, m.tlv_len, NULL, 0);
		}
		if (r < 0)
			printf("no-reply\n");
		else if (qerr == 0)
			printf("OK (%d msgs)\n", nmsgs);
		else
			printf("alive (0x001e err=%d)\n", qerr);
	}
	close(fd);
	return EXIT_SUCCESS;
}

/* ---- hh500v-sdx rf [--json] ---------------------------------------------- */

static void print_rf_json(const struct sdx_rf_snapshot *rf,
			  const struct sdx_jam_report *jam)
{
	printf("{\"ts_ms\":%" PRId64 ",\"lte\":", rf->ts_ms);
	if (rf->sig.has_lte) {
		printf("{\"rssi_dbm\":%d,\"rsrp_dbm\":%d,\"rsrq_db\":%d,\"snr_db\":%.1f}",
		       rf->sig.lte_rssi_dbm, rf->sig.lte_rsrp_dbm,
		       rf->sig.lte_rsrq_db, rf->sig.lte_snr_x10_db / 10.0);
	} else {
		printf("null");
	}
	printf(",\"nr5g\":");
	if (rf->sig.has_nr5g) {
		printf("{\"rsrp_dbm\":%d,\"rsrq_db\":%d,\"snr_db\":%.1f}",
		       rf->sig.nr5g_rsrp_dbm, rf->sig.nr5g_rsrq_db,
		       rf->sig.nr5g_snr_x10_db / 10.0);
	} else {
		printf("null");
	}
	printf(",\"band\":");
	if (rf->band.valid) {
		printf("{\"rat\":\"%s\",\"band\":%d,\"channel\":%u,\"dl_mhz\":%.1f,\"bw_mhz\":%d}",
		       rat_name(rf->band.radio_if), rf->band.band_num, rf->band.channel,
		       rf->band.dl_mhz_x10 / 10.0, rf->band.bw_mhz);
	} else {
		printf("null");
	}
	printf(",\"rx_chains\":[");
	int first = 1;
	for (int i = 0; i < SDX_RF_MAX_CHAINS; i++) {
		const struct sdx_rf_rx_chain *c = &rf->lte_trx.rx[i];

		if (!c->present)
			continue;
		printf("%s{\"chain\":%d,\"tuned\":%s,\"rx_pwr_dbm\":%.1f,"
		       "\"rsrp_dbm\":%.1f,\"ecio_db\":%.1f}",
		       first ? "" : ",", i, c->tuned ? "true" : "false",
		       c->rx_pwr_x10_dbm / 10.0, c->rsrp_x10_dbm / 10.0,
		       c->ecio_x10_db / 10.0);
		first = 0;
	}
	printf("],\"tx_in_traffic\":%s,\"cells\":",
	       rf->lte_trx.tx_in_traffic ? "true" : "false");
	if (rf->cells.valid) {
		printf("{\"plmn\":");
		sdx_json_string(stdout, rf->cells.plmn);
		printf(",\"idle\":%s,\"tac\":%u,\"serving_pci\":%u,\"serving_earfcn\":%u,"
		       "\"n_intra\":%d,\"n_inter\":%d,\"list\":[",
		       rf->cells.ue_in_idle ? "true" : "false",
		       rf->cells.tac, rf->cells.serving_pci, rf->cells.serving_earfcn,
		       rf->cells.n_intra, rf->cells.n_inter);
		for (size_t i = 0; i < rf->cells.n_cells; i++) {
			const struct sdx_rf_cell *c = &rf->cells.cells[i];

			printf("%s{\"pci\":%u,\"band\":%d,\"earfcn\":%u,\"serving\":%s,"
			       "\"inter\":%s,\"rsrp_dbm\":%.1f,\"rsrq_db\":%.1f,\"rssi_dbm\":%.1f}",
			       i ? "," : "", c->pci, c->band_num, c->earfcn,
			       c->is_serving ? "true" : "false",
			       c->is_inter_freq ? "true" : "false",
			       c->rsrp_x10_dbm / 10.0, c->rsrq_x10_db / 10.0,
			       c->rssi_x10_dbm / 10.0);
		}
		printf("]}");
	} else {
		printf("null");
	}
	if (jam) {
		printf(",\"passive_jamming\":{\"level\":\"%s\",\"score\":%d,"
		       "\"div_db\":%.1f,\"div_delta_db\":%.1f,\"zscore\":%.2f,"
		       "\"snr_drop_db\":%.1f,\"mimo_imbal_db\":%.1f,"
		       "\"rx_saturated\":%s,\"neighbor_drop\":%s,\"reason\":",
		       sdx_jam_level_name(jam->level), jam->score,
		       jam->div_db, jam->div_delta_db, jam->div_zscore,
		       jam->snr_drop_db, jam->mimo_imbal_db,
		       jam->rx_saturated ? "true" : "false",
		       jam->neighbor_drop ? "true" : "false");
		sdx_json_string(stdout, jam->reason);
		printf("}");
	}
	puts("}");
}

int sdx_cmd_rf(int json)
{
	struct sdx_rf_snapshot rf;
	int rc = sdx_rf_read(&rf, 700);

	if (rc < 0) {
		fprintf(stderr, "hh500v-sdx: rf: %s\n", strerror(-rc));
		return EXIT_FAILURE;
	}
	if (json) {
		print_rf_json(&rf, NULL);
		return EXIT_SUCCESS;
	}

	printf("SDX55 Passive RF Telemetry (Receiver-Only over AF_QIPCRTR):\n");
	if (rf.band.valid) {
		printf("  Band:   %s Band %d  EARFCN=%u (%.1f MHz DL)  BW=%d MHz\n",
		       rat_name(rf.band.radio_if), rf.band.band_num, rf.band.channel,
		       rf.band.dl_mhz_x10 / 10.0, rf.band.bw_mhz);
	}
	if (rf.sig.has_lte) {
		printf("  LTE:    RSSI=%d dBm  RSRP=%d dBm  RSRQ=%d dB  SINR=%+.1f dB  (RSSI-RSRP=%+d dB)\n",
		       rf.sig.lte_rssi_dbm, rf.sig.lte_rsrp_dbm, rf.sig.lte_rsrq_db,
		       rf.sig.lte_snr_x10_db / 10.0,
		       rf.sig.lte_rssi_dbm - rf.sig.lte_rsrp_dbm);
	}
	if (rf.sig.has_nr5g) {
		printf("  5G NR:  RSRP=%d dBm  RSRQ=%d dB  SINR=%+.1f dB\n",
		       rf.sig.nr5g_rsrp_dbm, rf.sig.nr5g_rsrq_db,
		       rf.sig.nr5g_snr_x10_db / 10.0);
	}
	for (int i = 0; i < SDX_RF_MAX_CHAINS; i++) {
		const struct sdx_rf_rx_chain *c = &rf.lte_trx.rx[i];

		if (!c->present)
			continue;
		printf("  RX[%d]:  %s  RxPwr=%.1f dBm  RSRP=%.1f dBm  Ec/Io=%.1f dB\n",
		       i, c->tuned ? "TUNED" : "OFF  ",
		       c->rx_pwr_x10_dbm / 10.0, c->rsrp_x10_dbm / 10.0,
		       c->ecio_x10_db / 10.0);
	}
	printf("  TX:     %s\n", rf.lte_trx.tx_in_traffic ? "ACTIVE" : "IDLE (passive receiver)");
	if (rf.cells.valid) {
		printf("  Cells:  PLMN=%s  TAC=%u  Serving PCI=%u  (intra=%d, inter=%d, freqs=%d)\n",
		       rf.cells.plmn, rf.cells.tac, rf.cells.serving_pci,
		       rf.cells.n_intra, rf.cells.n_inter, rf.cells.n_inter_freqs);
		for (size_t i = 0; i < rf.cells.n_cells; i++) {
			const struct sdx_rf_cell *c = &rf.cells.cells[i];

			printf("    %s B%-2d EARFCN=%-5u PCI=%-3u RSRP=%6.1f dBm  RSRQ=%5.1f dB  RSSI=%6.1f dBm\n",
			       c->is_serving ? "*" : (c->is_inter_freq ? "I" : "N"),
			       c->band_num, c->earfcn, c->pci,
			       c->rsrp_x10_dbm / 10.0, c->rsrq_x10_db / 10.0,
			       c->rssi_x10_dbm / 10.0);
		}
	}
	return EXIT_SUCCESS;
}

/* ---- hh500v-sdx rf-watch [seconds] [--json] ------------------------------ */

int sdx_cmd_rf_watch(int json, const char *sec_str)
{
	struct sdx_jam_detector det;
	struct sigaction sa = { .sa_handler = on_watch_sig };
	long seconds = 0;
	int64_t end_ms = 0;

	if (sec_str) {
		char *end = NULL;

		seconds = strtol(sec_str, &end, 10);
		if (!*sec_str || *end || seconds < 0 || seconds > 86400) {
			fprintf(stderr, "hh500v-sdx: bad seconds: %s\n", sec_str);
			return 2;
		}
	}
	watch_stop = 0;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sdx_jam_init(&det);

	if (seconds > 0) {
		struct timespec ts;

		clock_gettime(CLOCK_MONOTONIC, &ts);
		end_ms = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000 + seconds * 1000;
	}

	if (!json) {
		printf("TIME      BAND  RSSI   RSRP   RSRQ  SINR   RX0    RX1    DIV   SCORE  STATE\n");
		fflush(stdout);
	}

	while (!watch_stop) {
		struct sdx_rf_snapshot rf;
		struct sdx_jam_report jam;
		struct timespec now_mono, sleep_ts = { .tv_sec = 1, .tv_nsec = 0 };

		if (sdx_rf_read(&rf, 700) == 0) {
			sdx_jam_update(&det, &rf, &jam);
			if (json) {
				print_rf_json(&rf, &jam);
				fflush(stdout);
			} else {
				time_t t = (time_t)(rf.ts_ms / 1000);
				struct tm tm;
				char tbuf[16];

				localtime_r(&t, &tm);
				strftime(tbuf, sizeof(tbuf), "%H:%M:%S", &tm);
				printf("%s  B%-3d %4d  %5d  %4d  %+5.1f  %5.1f  %5.1f  %+5.1f  %3d/100 %s%s%s\n",
				       tbuf, rf.band.band_num,
				       rf.sig.lte_rssi_dbm, rf.sig.lte_rsrp_dbm,
				       rf.sig.lte_rsrq_db, rf.sig.lte_snr_x10_db / 10.0,
				       rf.lte_trx.rx[0].tuned ? rf.lte_trx.rx[0].rx_pwr_x10_dbm / 10.0 : -99.9,
				       rf.lte_trx.rx[1].tuned ? rf.lte_trx.rx[1].rx_pwr_x10_dbm / 10.0 : -99.9,
				       jam.div_db, jam.score, sdx_jam_level_name(jam.level),
				       jam.level >= SDX_JAM_ELEVATED ? " | " : "",
				       jam.level >= SDX_JAM_ELEVATED ? jam.reason : "");
				fflush(stdout);
			}
		}
		if (end_ms > 0) {
			clock_gettime(CLOCK_MONOTONIC, &now_mono);
			int64_t cur = (int64_t)now_mono.tv_sec * 1000 + now_mono.tv_nsec / 1000000;

			if (cur >= end_ms)
				break;
		}
		nanosleep(&sleep_ts, NULL);
	}
	return EXIT_SUCCESS;
}

/* ---- hh500v-sdx thermal [--json] ----------------------------------------- */

int sdx_cmd_thermal(int json)
{
	struct sdx_thermal_snapshot th;
	int rc = sdx_thermal_read(&th, 800);

	if (rc < 0) {
		fprintf(stderr, "hh500v-sdx: thermal: %s\n", strerror(-rc));
		return EXIT_FAILURE;
	}
	if (json) {
		printf("{\"ts_ms\":%" PRId64 ",\"total\":%zu,\"active\":%zu,"
		       "\"max_temp_c\":%.1f,\"hottest\":",
		       th.ts_ms, th.n_sensors, th.n_valid,
		       th.n_valid ? th.max_temp_x10_c / 10.0 : 0.0);
		sdx_json_string(stdout, th.hottest_name);
		printf(",\"sensors\":[");
		for (size_t i = 0; i < th.n_sensors; i++) {
			printf("%s{\"name\":", i ? "," : "");
			sdx_json_string(stdout, th.sensors[i].name);
			printf(",\"valid\":%s,\"temp_c\":%.1f}",
			       th.sensors[i].valid ? "true" : "false",
			       th.sensors[i].temp_x10_c / 10.0);
		}
		puts("]}");
		return EXIT_SUCCESS;
	}

	printf("SDX55 Internal Thermal Sensors (%zu active / %zu total, peak %.1f C @ %s):\n",
	       th.n_valid, th.n_sensors,
	       th.n_valid ? th.max_temp_x10_c / 10.0 : 0.0,
	       th.hottest_name[0] ? th.hottest_name : "n/a");
	for (size_t i = 0; i < th.n_sensors; i++) {
		if (!th.sensors[i].valid)
			continue;
		printf("  %-22s %5.1f C\n", th.sensors[i].name,
		       th.sensors[i].temp_x10_c / 10.0);
	}
	return EXIT_SUCCESS;
}