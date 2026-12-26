/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Unit tests for sdx_mhi_proto.c and sdx_qrtr_qmi_proto.c (pure, host PC).
 */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "sdx.h"

static int checks;
#define CHECK(x) do { assert(x); checks++; } while (0)

static void test_mhi_cfg_and_regdump(void)
{
	struct sdx_mhi_hw hw;
	unsigned int ch = 0, er = 0, hwer = 0;

	/* Real HH500V SDX55 MHI_CFG = 0x02060080 -> 128 ch, 6 ER, 2 HW-ER */
	sdx_mhi_decode_cfg(0x02060080u, &ch, &er, &hwer);
	CHECK(ch == 128);
	CHECK(er == 6);
	CHECK(hwer == 2);

	memset(&hw, 0, sizeof(hw));
	const char *states =
		"PM state: M3 Device: Active MHI state: M3 EE: MISSION MODE wake: false\n"
		"M0: 1923 M2: 0 M3: 1922 device wake: 0 pending packets: 3\n";
	CHECK(sdx_mhi_parse_states(states, &hw) >= 7);
	CHECK(!strcmp(hw.pm_state, "M3"));
	CHECK(!strcmp(hw.mhi_state, "M3"));
	CHECK(!strcmp(hw.ee_name, "MISSION MODE"));
	CHECK(hw.m0_count == 1923);
	CHECK(hw.m2_count == 0);
	CHECK(hw.m3_count == 1922);
	CHECK(hw.dev_wake == 0);
	CHECK(hw.pending_pkts == 3);

	const char *regdump =
		"Host PM state: M0 Device state: M0 EE: MISSION MODE\n"
		"MHI_REGLEN: 0x100\n"
		"MHI_VER: 0x1000000\n"
		"MHI_CFG: 0x2060080\n"
		"MHI_CTRL: 0x200\n"
		"MHI_STATUS: 0x201\n"
		"BHI_EXECENV: 0x2\n"
		"BHI_STATUS: 0x65dc9e0b\n";
	CHECK(sdx_mhi_parse_regdump(regdump, &hw) == 7);
	CHECK(hw.regs_valid == 1);
	CHECK(hw.mhi_reglen == 0x100u);
	CHECK(hw.mhi_ver == 0x1000000u);
	CHECK(hw.max_channels == 128);
	CHECK(hw.num_event_rings == 6);
	CHECK(hw.num_hw_event_rings == 2);
	CHECK(hw.mhi_ctrl == 0x200u);
	CHECK(hw.mhi_status == 0x201u);
	CHECK(hw.bhi_execenv == 0x2u);
	CHECK(hw.bhi_status == 0x65dc9e0bu);
}

static void test_mhi_channels_events_hash(void)
{
	struct sdx_mhi_chan chs[8];
	struct sdx_mhi_event evs[8];
	uint32_t hash[16];

	const char *ch_txt =
		"IPCR(20) state: 0x3 brstmode: 0x0 pollcfg: 0x0 type: 0x1 event ring: 0 base: 0x42b01000 len: 0x80 rp: 0x42b01000 wp: 0x42b01040 local rp: 0x0 local wp: 0x0 db: 0x0x0000000042b01040\n"
		"IP_SW0(46) state: 0x3 brstmode: 0x0 pollcfg: 0x0 type: 0x1 event ring: 2 base: 0x45825000 len: 0x400 rp: 0x45825000 wp: 0x458251e0 local rp: 0x0 local wp: 0x0 db: 0x0x00000000458251e0\n";
	CHECK(sdx_mhi_parse_channels(ch_txt, chs, 8) == 2);
	CHECK(!strcmp(chs[0].name, "IPCR"));
	CHECK(chs[0].id == 20);
	CHECK(chs[0].state == 3);
	CHECK(chs[0].type == 1);
	CHECK(chs[0].base == 0x42b01000ULL);
	CHECK(chs[0].db == 0x42b01040ULL);
	CHECK(!strcmp(chs[1].name, "IP_SW0"));
	CHECK(chs[1].id == 46);
	CHECK(chs[1].event_ring == 2);
	CHECK(chs[1].len == 0x400ULL);

	const char *ev_txt =
		"Index: 0 intmod count: 0 time: 0 base: 0x4388b000 len: 0x400 rp: 0x4388b3c0 wp: 0x4388b3b0 local rp: 0x0 db: 0x0x000000004388b3a0\n"
		"Index: 5 intmod count: 0 time: 1 base: 0x453e0000 len: 0x8000 rp: 0x453e0000 wp: 0x453e7ff0 local rp: 0x0 db: 0x0x00000000453e7ff0\n";
	CHECK(sdx_mhi_parse_events(ev_txt, evs, 8) == 2);
	CHECK(evs[0].index == 0 && evs[0].base == 0x4388b000ULL && evs[0].db == 0x4388b3a0ULL);
	CHECK(evs[1].index == 5 && evs[1].intmod_time == 1 && evs[1].len == 0x8000ULL);

	/* M3 sleep returns all 0xffffffff -> must be rejected as invalid! */
	const char *bad_hash =
		"OEMPKHASH[0]: 0xffffffff\nOEMPKHASH[1]: 0xffffffff\nOEMPKHASH[2]: 0xffffffff\nOEMPKHASH[3]: 0xffffffff\n"
		"OEMPKHASH[4]: 0xffffffff\nOEMPKHASH[5]: 0xffffffff\nOEMPKHASH[6]: 0xffffffff\nOEMPKHASH[7]: 0xffffffff\n"
		"OEMPKHASH[8]: 0xffffffff\nOEMPKHASH[9]: 0xffffffff\nOEMPKHASH[10]: 0xffffffff\nOEMPKHASH[11]: 0xffffffff\n"
		"OEMPKHASH[12]: 0xffffffff\nOEMPKHASH[13]: 0xffffffff\nOEMPKHASH[14]: 0xffffffff\nOEMPKHASH[15]: 0xffffffff\n";
	CHECK(sdx_mhi_parse_oem_hash(bad_hash, hash) == 0);

	const char *good_hash =
		"OEMPKHASH[0]: 0xd2e1bd44\nOEMPKHASH[1]: 0xe0ad63c6\nOEMPKHASH[2]: 0x0f00f1f1\nOEMPKHASH[3]: 0x9f7f7c44\n"
		"OEMPKHASH[4]: 0x834188bb\nOEMPKHASH[5]: 0xa47df77c\nOEMPKHASH[6]: 0x96d952f9\nOEMPKHASH[7]: 0xf3593fa1\n"
		"OEMPKHASH[8]: 0xe2dc2c25\nOEMPKHASH[9]: 0x178d1670\nOEMPKHASH[10]: 0xeee6fc01\nOEMPKHASH[11]: 0x90aeaad5\n"
		"OEMPKHASH[12]: 0xaed33cd0\nOEMPKHASH[13]: 0x01f209c6\nOEMPKHASH[14]: 0x8b584a01\nOEMPKHASH[15]: 0x93566a42\n";
	CHECK(sdx_mhi_parse_oem_hash(good_hash, hash) == 1);
	CHECK(hash[0] == 0xd2e1bd44u && hash[15] == 0x93566a42u);
}

static void test_qrtr_qmi_codec(void)
{
	uint8_t buf[64];
	uint8_t tlvs[] = {
		0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,	/* RESULT = OK */
		0x10, 0x04, 0x00, 0x02, 0x00, 0x09, 0x80	/* bitmask: bits 0, 3, 15 */
	};
	struct qrtr_qmi_msg m;
	uint16_t ids[16];

	int n = qrtr_qmi_encode(0x02, 0x1234, 0x001e, tlvs, sizeof(tlvs), buf, sizeof(buf));
	CHECK(n == (int)(7 + sizeof(tlvs)));
	CHECK(qrtr_qmi_decode(buf, (size_t)n, &m) == n);
	CHECK(m.flags == 0x02 && m.txn == 0x1234 && m.msg_id == 0x001e);
	CHECK(qrtr_qmi_result(&m) == 0);
	CHECK(qrtr_qmi_parse_supported(m.tlv, m.tlv_len, ids, 16) == 3);
	CHECK(ids[0] == 0 && ids[1] == 3 && ids[2] == 15);

	/* Truncated & invalid flags must fail cleanly. */
	CHECK(qrtr_qmi_decode(buf, 6, &m) < 0);
	CHECK(qrtr_qmi_decode(buf, (size_t)n - 1, &m) < 0);
	buf[0] = 0x77;
	CHECK(qrtr_qmi_decode(buf, (size_t)n, &m) < 0);
}

int main(void)
{
	test_mhi_cfg_and_regdump();
	test_mhi_channels_events_hash();
	test_qrtr_qmi_codec();
	printf("test_mhi_proto: %d checks passed\n", checks);
	return 0;
}