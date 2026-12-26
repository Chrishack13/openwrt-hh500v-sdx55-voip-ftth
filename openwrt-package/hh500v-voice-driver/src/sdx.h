/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx.h - shared interface of the hh500v-sdx driver (Qualcomm SDX55, TCL HH500V)
 *
 * Three independent transports reach the modem:
 *   QMI   /dev/wwan0qmi0   request/response + indications (voice service)
 *   QRTR  AF_QIPCRTR       service discovery over the MHI IPCR channel
 *   AT    /dev/ttyUSB1     the vendor's Z* telephony settings
 *
 * Files named *_proto.c are pure: no I/O, no Linux headers, so their tests run
 * on any computer. The other files do the I/O and are Linux only.
 *
 * Conventions: functions return 0 (or a count) on success and -errno on error.
 * Nothing here writes to modem NV, EFS or firmware.
 */
#ifndef HH500V_SDX_H
#define HH500V_SDX_H

#include <stddef.h>
#include <stdint.h>

enum sdx_source { SDX_SRC_QMI = 1, SDX_SRC_QRTR, SDX_SRC_AT, SDX_SRC_SIP };

struct sdx_event {
	int64_t ts_ms;		/* CLOCK_REALTIME, milliseconds */
	enum sdx_source source;
	uint8_t service;	/* QMI service id, 0 for the others */
	uint16_t msg_id;	/* QMI message id, or QRTR control command */
	const uint8_t *data;	/* QMI: TLV area. AT, SIP: one text line. Valid only in the callback */
	size_t len;
};

typedef void (*sdx_event_cb)(const struct sdx_event *ev, void *user);

/* ---- QMI wire format: sdx_qmi_proto.c (pure) --------------------------- */

#define QMI_SVC_CTL	0x00
#define QMI_SVC_VOICE	0x09
#define QMI_MAX_MSG	4096

enum qmi_type { QMI_REQUEST = 0, QMI_RESPONSE = 1, QMI_INDICATION = 2 };

struct qmi_msg {
	uint8_t service;
	uint8_t client;
	enum qmi_type type;	/* normalised: CTL and other services encode it differently */
	uint16_t txn;		/* CTL carries 8 bits, the others 16 */
	uint16_t msg_id;
	const uint8_t *tlv;
	size_t tlv_len;
};

/* Builds a QMUX frame. Returns the frame length, or -EMSGSIZE / -EINVAL. */
int qmi_encode(const struct qmi_msg *m, uint8_t *out, size_t out_sz);
/*
 * Parses the first frame in buf. Returns the bytes consumed, 0 if more bytes are
 * needed, -EBADMSG if malformed. m->tlv points into buf.
 */
int qmi_decode(const uint8_t *buf, size_t len, struct qmi_msg *m);
/* Appends one TLV at *pos and advances it. 0, or -EMSGSIZE. */
int qmi_tlv_put(uint8_t *buf, size_t buf_sz, size_t *pos, uint8_t type,
		const void *val, uint16_t len);
/* Finds a TLV. 0, -ENOENT if absent, -EBADMSG if the area is malformed. */
int qmi_tlv_get(const uint8_t *tlv, size_t tlv_len, uint8_t type,
		const uint8_t **val, uint16_t *len);
/* Reads TLV 0x02. 0 on success, else the positive QMI error code, or -EBADMSG / -ENOENT. */
int qmi_result(const struct qmi_msg *m);

/* ---- QMI client: sdx_qmi.c ---------------------------------------------- */

struct sdx_qmi;

int sdx_qmi_open(struct sdx_qmi **q, const char *dev);
/* Takes ownership of an open descriptor. Used by tests with a socketpair. */
int sdx_qmi_open_fd(struct sdx_qmi **q, int fd);
int sdx_qmi_fd(const struct sdx_qmi *q);
void sdx_qmi_set_callback(struct sdx_qmi *q, sdx_event_cb cb, void *user);
/* Allocates / releases a client id through CTL. Close releases what is left. */
int sdx_qmi_attach(struct sdx_qmi *q, uint8_t service);
int sdx_qmi_detach(struct sdx_qmi *q, uint8_t service);
/*
 * Sends a request and waits for its response; indications that arrive meanwhile go
 * to the callback. Only message ids on the read-only allow list are accepted;
 * anything else returns -EPERM before a byte is written.
 * Returns the number of TLV bytes stored in resp, -EREMOTEIO on a QMI error (code in
 * *qmi_err), -ETIMEDOUT, ...
 */
int sdx_qmi_request(struct sdx_qmi *q, uint8_t service, uint16_t msg_id,
		    const uint8_t *tlv, size_t tlv_len,
		    uint8_t *resp, size_t resp_sz, int *qmi_err, int timeout_ms);
/* Reads what is available without blocking and dispatches it. */
int sdx_qmi_on_readable(struct sdx_qmi *q);
void sdx_qmi_close(struct sdx_qmi *q);

/* Voice helpers. */
int sdx_voice_supported(struct sdx_qmi *q, uint16_t *ids, size_t max);	/* returns count */
/* Turns on every documented voice indication that INDICATION_REGISTER offers. */
int sdx_voice_register(struct sdx_qmi *q);
/* Short name of a voice message id, or "unknown". */
const char *sdx_voice_msg_name(uint16_t msg_id);

/* ---- QRTR: sdx_qrtr.c --------------------------------------------------- */

struct sdx_service {
	uint32_t service, version, instance, node, port;
};

/* One lookup. Returns the number of services found (stores at most max). */
int sdx_qrtr_lookup(struct sdx_service *out, size_t max, int timeout_ms);
const char *sdx_service_name(uint32_t service);
/* A socket that keeps receiving NEW_SERVER / DEL_SERVER. Returns the fd or -errno. */
int sdx_qrtr_watch_open(void);
int sdx_qrtr_watch_readable(int fd, sdx_event_cb cb, void *user);

/* ---- AT rules: sdx_at_proto.c (pure) ------------------------------------ */

/*
 * Validates a read of one known setting and writes "AT+<name>?\r".
 * Names: ZVOICETYPE ZSIPSRV ZSIPACC. Returns the length, or -EPERM.
 */
int at_build_get(const char *name, char *out, size_t out_sz);
/*
 * Validates "name=values" and writes the command. Names: ZVOICETYPE ZCIDMODE ZSIPSRV
 * ZSIPACC ZSIPRULE. -EPERM for any other name, -EINVAL for bad values (wrong count,
 * out of range, control characters, quotes, semicolons).
 */
int at_build_set(const char *name, const char *values, char *out, size_t out_sz);
/* 1 = final OK, -1 = final ERROR / +CME ERROR, 0 = not finished. */
int at_final_result(const char *buf);
/*
 * Copies text with secrets masked: the password in ZSIPACC, and every run of 7 or more
 * digits except its last two. Always terminates out.
 */
void sdx_mask(const char *in, char *out, size_t out_sz);

/* ---- AT port: sdx_at.c -------------------------------------------------- */

struct sdx_at;

int sdx_at_open(struct sdx_at **a, const char *dev);	/* takes flock(LOCK_EX|LOCK_NB) */
int sdx_at_fd(const struct sdx_at *a);
int sdx_at_get(struct sdx_at *a, const char *name, char *resp, size_t resp_sz, int timeout_ms);
/* The modem answers ERROR until it has settled after boot, hence the retries. */
int sdx_at_set(struct sdx_at *a, const char *name, const char *values,
	       int tries, int retry_ms);
/* Unsolicited lines. */
int sdx_at_on_readable(struct sdx_at *a, sdx_event_cb cb, void *user);
void sdx_at_close(struct sdx_at *a);

/* ---- SIP observer: sdx_sip.c -------------------------------------------- */

/*
 * The modem's own SIP client talks to Asterisk over a network interface. Watching
 * it shows when the modem turns the handset into a call. Receive only.
 */
int sdx_sip_open(const char *ifname);	/* returns the fd or -errno */
/* One event per SIP message; the line is what sdx_sip_describe() wrote. */
int sdx_sip_on_readable(int fd, sdx_event_cb cb, void *user);
/*
 * Pure, in sdx_sip_proto.c. Takes an IPv4 packet and writes for example
 * "modem -> router INVITE" or "router -> modem 200 (INVITE)". Never copies numbers,
 * addresses, names or bodies. Returns the length, or 0 if it is not SIP on UDP 5060.
 */
int sdx_sip_describe(const uint8_t *ip, size_t len, int from_modem,
		     char *out, size_t out_sz);

/* Pure post-CANCEL SLIC ring-recovery state machine (sdx_sip_proto.c). */
enum sdx_slic_action {
	SDX_SLIC_NONE = 0,
	SDX_SLIC_MARK_BUSY,	/* CANCEL seen: pause incoming dials */
	SDX_SLIC_START_RECOVER,	/* 487 (INVITE) seen: schedule ZVOICETYPE bounce */
	SDX_SLIC_ABORT_BUSY,	/* glare: 200 (INVITE) or outgoing call cancelled bounce */
};

struct sdx_slic_watch {
	int incoming_ringing;
	int cancel_seen;
	int recover_pending;
};

enum sdx_slic_action sdx_slic_watch_feed(struct sdx_slic_watch *w,
					 const char *sip_line);

/* ---- Config (UCI): config.c, parser in config_proto.c (pure) ----------- */

/*
 * Settings live in UCI `hh500v_voice` on the router's persistent overlay, the
 * single source of truth. The daemon re-applies them on every boot and on modem
 * re-enumeration, so persistence never depends on the modem remembering them.
 */
#define SDX_CFG_MAX_ITEMS 32

struct sdx_setting {
	char name[24];		/* AT setting name on the allow list, e.g. "ZVOICETYPE" */
	char value[128];	/* desired payload for at_build_set(name, value, ...) */
};

struct sdx_config {
	int enabled;			/* master on/off; 0 = apply nothing */
	int reapply_on_reconnect;	/* re-assert when the modem re-enumerates */
	int recover_on_cancel;		/* opt-in: bounce ZVOICETYPE on CANCEL->487 (default 0) */
	int apply_tries;		/* passed to sdx_at_set (modem is slow after boot) */
	int apply_retry_ms;
	struct sdx_setting items[SDX_CFG_MAX_ITEMS];
	size_t n_items;
};

/*
 * Pure: parses the output of `uci -q show hh500v_voice` into c. Unknown options are
 * ignored; only allow-listed setting names are stored. 0, or -errno. Runs on PC.
 */
int sdx_config_parse(const char *uci_export, struct sdx_config *c);
/* Runs `uci` and fills c via sdx_config_parse. 0, or -errno. */
int sdx_config_load(struct sdx_config *c);

/* ---- Apply engine: apply.c --------------------------------------------- */

struct sdx_apply_result { int applied, failed, skipped; };

/*
 * Applies every item in c through AT (and QMI where relevant), reading each value
 * back to confirm. The read-only allow list still gates every write; a disallowed
 * name is counted as skipped, never written. Returns 0 (or -errno if no channel
 * opened) and fills res when non-NULL.
 */
int sdx_apply_all(const struct sdx_config *c, struct sdx_at *at, struct sdx_qmi *q,
		  struct sdx_apply_result *res);

/* ---- Daemon: daemon.c -------------------------------------------------- */

struct sdx_daemon_opts {
	const char *qmi_dev;	/* NULL skips the source */
	const char *at_dev;
	const char *sip_if;	/* NULL skips post-CANCEL SLIC recovery */
	int watch_reconnect;	/* re-apply when the modem re-enumerates */
	int oneshot;		/* apply once from UCI and exit (boot / `reload`) */
};
/* Loads UCI, applies, then (unless oneshot) waits and re-applies on reconnect. */
int sdx_daemon_run(const struct sdx_daemon_opts *o);

/* ---- Monitor: monitor.c ------------------------------------------------- */

struct sdx_monitor_opts {
	const char *qmi_dev;	/* NULL skips a source */
	const char *at_dev[2];
	const char *sip_if;
	int qrtr;
	int seconds;		/* 0 = until SIGINT / SIGTERM */
	int json;
};

/* A source that cannot be opened is reported and skipped. 0, or -errno if none opened. */
int sdx_monitor(const struct sdx_monitor_opts *o);

/* ---- Layer 0: PCIe / MHI hardware telemetry (sdx_mhi_proto.c, sdx_mhi.c) - */

#define SDX_MHI_MAX_CHANS	32
#define SDX_MHI_MAX_EVENTS	16
#define SDX_MHI_MAX_IRQS	16

struct sdx_mhi_chan {
	char name[24];
	int id;
	unsigned int state;
	unsigned int brstmode;
	unsigned int type;	/* 1 = UL, 2 = DL */
	unsigned int event_ring;
	uint64_t base, len, rp, wp, db;
};

struct sdx_mhi_event {
	int index;
	unsigned int intmod_count, intmod_time;
	uint64_t base, len, rp, wp, db;
};

struct sdx_mhi_hw {
	uint16_t vendor, device, subvendor, subdevice;
	char link_speed[32], link_width[16];
	char max_link_speed[32], max_link_width[16];
	char power_state[16];
	uint64_t bar0_start, bar0_end, bar2_start, bar2_end;
	int irqs[SDX_MHI_MAX_IRQS], n_irqs;

	char pm_state[24], mhi_state[24], ee_name[32];
	uint64_t m0_count, m2_count, m3_count;
	int dev_wake, pending_pkts;

	int regs_valid;
	uint32_t mhi_reglen, mhi_ver, mhi_cfg, mhi_ctrl, mhi_status;
	uint32_t bhi_execenv, bhi_status;
	uint32_t oem_pk_hash[16];
	int has_oem_pk_hash;
	int via_kmod;
	uint64_t swip_rx_pkts, swip_tx_pkts, swip_rx_bytes, swip_tx_bytes;

	unsigned int max_channels, num_event_rings, num_hw_event_rings;

	struct sdx_mhi_chan chans[SDX_MHI_MAX_CHANS];
	size_t n_chans;
	struct sdx_mhi_event events[SDX_MHI_MAX_EVENTS];
	size_t n_events;
};

void sdx_mhi_decode_cfg(uint32_t mhi_cfg, unsigned int *max_ch,
			unsigned int *n_er, unsigned int *n_hw_er);
int sdx_mhi_parse_states(const char *text, struct sdx_mhi_hw *hw);
int sdx_mhi_parse_regdump(const char *text, struct sdx_mhi_hw *hw);
int sdx_mhi_parse_channels(const char *text, struct sdx_mhi_chan *out, size_t max);
int sdx_mhi_parse_events(const char *text, struct sdx_mhi_event *out, size_t max);
int sdx_mhi_parse_oem_hash(const char *text, uint32_t out[16]);
int sdx_mhi_read_hw(const char *pci_addr, const char *mhi_name, struct sdx_mhi_hw *hw);

/* ---- Layer 1: Raw QMI-over-QRTR (sdx_qrtr_qmi_proto.c, sdx_qrtr_qmi.c) -- */

#define QRTR_QMI_HDR_LEN	7

struct qrtr_qmi_msg {
	uint8_t flags;		/* 0x00=REQ, 0x02=RESP, 0x04=IND */
	uint16_t txn;
	uint16_t msg_id;
	const uint8_t *tlv;
	size_t tlv_len;
};

int qrtr_qmi_encode(uint8_t flags, uint16_t txn, uint16_t msg_id,
		    const uint8_t *tlv, size_t tlv_len,
		    uint8_t *out, size_t out_sz);
int qrtr_qmi_decode(const uint8_t *buf, size_t len, struct qrtr_qmi_msg *m);
int qrtr_qmi_result(const struct qrtr_qmi_msg *m);
int qrtr_qmi_parse_supported(const uint8_t *tlv, size_t tlv_len,
			     uint16_t *ids, size_t max);

int sdx_qrtr_qmi_open(void);
int sdx_qrtr_qmi_find(uint32_t want_node, uint32_t want_svc,
		      uint32_t *out_node, uint32_t *out_port, int timeout_ms);
int sdx_qrtr_qmi_req(int fd, uint32_t node, uint32_t port, uint16_t msg_id,
		     const uint8_t *tlv, size_t tlv_len,
		     uint8_t *resp, size_t resp_sz, int timeout_ms);
int sdx_qrtr_qmi_req_ind(int fd, uint32_t node, uint32_t port, uint16_t msg_id,
			 const uint8_t *tlv, size_t tlv_len,
			 uint8_t *resp, size_t resp_sz,
			 uint8_t *ind, size_t ind_sz, size_t *ind_len,
			 int timeout_ms);

/* ---- Layer 2: Passive RF telemetry, thermal & jamming detector ----------- */

#define SDX_RF_MAX_CHAINS	4
#define SDX_RF_MAX_CELLS	24
#define SDX_RF_MAX_INTER_FREQS	8
#define SDX_THERMAL_MAX_SENSORS	40

struct sdx_rf_signal {
	int has_lte;
	int lte_rssi_dbm, lte_rsrq_db, lte_rsrp_dbm, lte_snr_x10_db;
	int has_nr5g;
	int nr5g_rsrp_dbm, nr5g_snr_x10_db, nr5g_rsrq_db;
};

struct sdx_rf_band {
	int valid;
	uint8_t radio_if;
	uint16_t raw_band_class;
	uint32_t channel;
	int band_num, dl_mhz_x10, bw_mhz;
};

struct sdx_rf_rx_chain {
	int present, tuned;
	int rx_pwr_x10_dbm, ecio_x10_db, rsrp_x10_dbm;
	int phase_x100_deg, phase_valid;
};

struct sdx_rf_tx_rx {
	struct sdx_rf_rx_chain rx[SDX_RF_MAX_CHAINS];
	int tx_present, tx_in_traffic, tx_pwr_x10_dbm;
};

struct sdx_rf_cell {
	uint32_t earfcn;
	int band_num;
	uint16_t pci;
	int rsrq_x10_db, rsrp_x10_dbm, rssi_x10_dbm, srxlev;
	int is_serving, is_inter_freq;
};

struct sdx_rf_cells {
	int valid, ue_in_idle;
	char plmn[12];
	uint16_t tac;
	uint32_t global_cell_id;
	uint32_t serving_earfcn;
	uint16_t serving_pci;
	int n_intra, n_inter, n_inter_freqs;
	uint32_t inter_earfcns[SDX_RF_MAX_INTER_FREQS];
	struct sdx_rf_cell cells[SDX_RF_MAX_CELLS];
	size_t n_cells;
};

struct sdx_rf_snapshot {
	int64_t ts_ms;
	struct sdx_rf_signal sig;
	struct sdx_rf_band band;
	struct sdx_rf_tx_rx lte_trx;
	struct sdx_rf_tx_rx nr5g_trx;
	struct sdx_rf_cells cells;
};

struct sdx_thermal_sensor {
	char name[32];
	int valid;
	int temp_x10_c;
};

struct sdx_thermal_snapshot {
	int64_t ts_ms;
	struct sdx_thermal_sensor sensors[SDX_THERMAL_MAX_SENSORS];
	size_t n_sensors, n_valid;
	int max_temp_x10_c;
	char hottest_name[32];
};

enum sdx_jam_level {
	SDX_JAM_CALIBRATING = 0,
	SDX_JAM_NORMAL,
	SDX_JAM_ELEVATED,
	SDX_JAM_INTERFERENCE,
	SDX_JAM_SUSPECTED,
};

struct sdx_jam_detector {
	unsigned int samples;
	double ewma_div_db, ewma_div_var;
	double ewma_snr_db, ewma_rsrq_db;
	double ewma_imbal_db, ewma_neighbors;
	double cusum_div;
	uint16_t last_pci;
	unsigned int pci_changes;
};

struct sdx_jam_report {
	enum sdx_jam_level level;
	int score;
	double div_db, div_delta_db, div_zscore;
	double snr_drop_db, rsrq_drop_db, mimo_imbal_db;
	int rx_saturated, neighbor_drop;
	char reason[128];
};

int sdx_rf_earfcn_to_band(uint32_t earfcn, int *band_out, int *dl_mhz_x10_out);
void sdx_rf_decode_plmn(const uint8_t plmn[3], char out[12]);
int sdx_rf_decode_signal(const uint8_t *tlv, size_t tlv_len, struct sdx_rf_signal *out);
int sdx_rf_decode_band(const uint8_t *tlv, size_t tlv_len, struct sdx_rf_band *out);
int sdx_rf_decode_tx_rx(const uint8_t *tlv, size_t tlv_len, struct sdx_rf_tx_rx *out);
int sdx_rf_decode_cells(const uint8_t *tlv, size_t tlv_len, struct sdx_rf_cells *out);
int sdx_ts_decode_sensor_list(const uint8_t *tlv, size_t tlv_len,
			      char names[][32], size_t max);
int sdx_ts_decode_temp_ind(const uint8_t *tlv, size_t tlv_len, int *temp_x10_c);

void sdx_jam_init(struct sdx_jam_detector *d);
void sdx_jam_update(struct sdx_jam_detector *d, const struct sdx_rf_snapshot *snap,
		    struct sdx_jam_report *out);
const char *sdx_jam_level_name(enum sdx_jam_level lvl);

int sdx_rf_read(struct sdx_rf_snapshot *out, int timeout_ms);
int sdx_thermal_read(struct sdx_thermal_snapshot *out, int timeout_ms);

/* ---- Layer 3: Deep SDX55 Core Sound (APSS Node 2) & DMS probe ----------- */

struct sdx_dms_info {
	int ok;
	char manufacturer[32];
	char model[32];
	char revision[96];
	int op_mode;
};

struct sdx_csd_info {
	int ok;
	uint32_t node, port, version_raw;
};

int sdx_dms_query(struct sdx_dms_info *out, int timeout_ms);
int sdx_csd_query(struct sdx_csd_info *out, int timeout_ms);

/* ---- Layer 0b: PCIe PM M0-Lock & IPQ8072A Board Telemetry (sdx_board.c) -- */

#define SDX_BOARD_MAX_THERM	16
#define SDX_BOARD_MAX_LEDS	16

struct sdx_pm_info {
	int via_kmod;
	int m0_locked;
	int runtime_active;
	int autosuspend_ms;
	char control[16];
	char runtime_status[24];
	uint64_t m0_count, m2_count, m3_count;
};

struct sdx_board_led {
	char name[32];
	int brightness, max_brightness;
	char trigger[32];
};

struct sdx_board_gpio {
	int num;
	char label[24];
	char dir[8];
	char level[8];
	int valid;
};

struct sdx_board_snapshot {
	int64_t ts_ms;
	char model[64];
	char kernel[64];
	int cpu_cur_khz, cpu_min_khz, cpu_max_khz;
	char cpu_gov[24];
	int wan_speed_mbps, wan_carrier;
	int lan_speed_mbps, lan_carrier;
	struct sdx_pm_info pm;
	struct sdx_thermal_sensor therm[SDX_BOARD_MAX_THERM];
	size_t n_therm;
	int max_therm_x10_c;
	struct sdx_board_led leds[SDX_BOARD_MAX_LEDS];
	size_t n_leds;
	struct sdx_board_gpio modem_gpios[3];
};

int sdx_pm_read(struct sdx_pm_info *out);
int sdx_pm_set(int lock_m0, struct sdx_pm_info *out);
int sdx_board_read(struct sdx_board_snapshot *out);
int sdx_cmd_pm(int json, const char *mode);
int sdx_cmd_board(int json);
#endif