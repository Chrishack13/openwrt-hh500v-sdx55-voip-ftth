/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx_mhi_proto.c - pure parsers for PCIe/MHI BAR0 MMIO registers and debugfs.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdx.h"

void sdx_mhi_decode_cfg(uint32_t mhi_cfg, unsigned int *max_ch,
			unsigned int *n_er, unsigned int *n_hw_er)
{
	if (max_ch)
		*max_ch = mhi_cfg & 0xffu;
	if (n_er)
		*n_er = (mhi_cfg >> 16) & 0xffu;
	if (n_hw_er)
		*n_hw_er = (mhi_cfg >> 24) & 0xffu;
}

static void copy_token(const char *p, char *out, size_t out_sz)
{
	size_t i = 0;

	if (!out || !out_sz)
		return;
	while (*p == ' ' || *p == '\t')
		p++;
	while (p[i] && p[i] != '\n' && p[i] != '\r' && i + 1 < out_sz) {
		if (p[i] == ' ' && p[i + 1] == ' ')
			break;
		out[i] = p[i];
		i++;
	}
	while (i > 0 && (out[i - 1] == ' ' || out[i - 1] == '\t'))
		i--;
	out[i] = '\0';
}

static void copy_word(const char *p, char *out, size_t out_sz)
{
	size_t i = 0;

	if (!out || !out_sz)
		return;
	while (*p == ' ' || *p == '\t')
		p++;
	while (p[i] && !isspace((unsigned char)p[i]) && i + 1 < out_sz) {
		out[i] = p[i];
		i++;
	}
	out[i] = '\0';
}

static int parse_u64_after(const char *s, const char *key, uint64_t *val)
{
	const char *p = strstr(s, key);
	char *end = NULL;
	unsigned long long v;

	if (!p)
		return 0;
	p += strlen(key);
	while (*p == ' ' || *p == '\t')
		p++;
	/* Linux MHI debugfs has a known "0x0x..." double-prefix typo on db: */
	if (!strncmp(p, "0x0x", 4) || !strncmp(p, "0X0X", 4))
		p += 2;
	v = strtoull(p, &end, 0);
	if (end == p)
		return 0;
	*val = (uint64_t)v;
	return 1;
}

int sdx_mhi_parse_states(const char *text, struct sdx_mhi_hw *hw)
{
	const char *p;
	uint64_t v;
	int matched = 0;

	if (!text || !hw)
		return 0;
	if ((p = strstr(text, "PM state:")) != NULL) {
		copy_word(p + 9, hw->pm_state, sizeof(hw->pm_state));
		matched++;
	}
	if ((p = strstr(text, "MHI state:")) != NULL) {
		copy_word(p + 10, hw->mhi_state, sizeof(hw->mhi_state));
		matched++;
	}
	if ((p = strstr(text, "EE:")) != NULL) {
		const char *w = strstr(p + 3, " wake:");

		if (w && w > p + 3) {
			size_t len = (size_t)(w - (p + 3));
			const char *s = p + 3;

			while (len && *s == ' ') { s++; len--; }
			if (len >= sizeof(hw->ee_name))
				len = sizeof(hw->ee_name) - 1;
			memcpy(hw->ee_name, s, len);
			hw->ee_name[len] = '\0';
		} else {
			copy_token(p + 3, hw->ee_name, sizeof(hw->ee_name));
		}
		matched++;
	}
	if (parse_u64_after(text, "M0:", &v)) { hw->m0_count = v; matched++; }
	if (parse_u64_after(text, "M2:", &v)) { hw->m2_count = v; matched++; }
	if (parse_u64_after(text, "M3:", &v)) { hw->m3_count = v; matched++; }
	if (parse_u64_after(text, "device wake:", &v)) { hw->dev_wake = (int)v; matched++; }
	if (parse_u64_after(text, "pending packets:", &v)) { hw->pending_pkts = (int)v; matched++; }
	return matched;
}

int sdx_mhi_parse_regdump(const char *text, struct sdx_mhi_hw *hw)
{
	uint64_t v;
	int matched = 0;

	if (!text || !hw)
		return 0;
	if (parse_u64_after(text, "MHI_REGLEN:", &v)) { hw->mhi_reglen = (uint32_t)v; matched++; }
	if (parse_u64_after(text, "MHI_VER:", &v))    { hw->mhi_ver = (uint32_t)v; matched++; }
	if (parse_u64_after(text, "MHI_CFG:", &v))    {
		hw->mhi_cfg = (uint32_t)v;
		sdx_mhi_decode_cfg(hw->mhi_cfg, &hw->max_channels,
				   &hw->num_event_rings, &hw->num_hw_event_rings);
		matched++;
	}
	if (parse_u64_after(text, "MHI_CTRL:", &v))   { hw->mhi_ctrl = (uint32_t)v; matched++; }
	if (parse_u64_after(text, "MHI_STATUS:", &v)) { hw->mhi_status = (uint32_t)v; matched++; }
	if (parse_u64_after(text, "BHI_EXECENV:", &v)){ hw->bhi_execenv = (uint32_t)v; matched++; }
	if (parse_u64_after(text, "BHI_STATUS:", &v)) { hw->bhi_status = (uint32_t)v; matched++; }
	if (matched >= 4)
		hw->regs_valid = 1;
	return matched;
}

int sdx_mhi_parse_channels(const char *text, struct sdx_mhi_chan *out, size_t max)
{
	size_t n = 0;
	const char *p = text;

	if (!text || !out || !max)
		return 0;
	while (*p && n < max) {
		const char *eol = strchr(p, '\n');
		size_t llen = eol ? (size_t)(eol - p) : strlen(p);
		char line[320];

		if (llen >= sizeof(line))
			llen = sizeof(line) - 1;
		memcpy(line, p, llen);
		line[llen] = '\0';

		const char *lp = strchr(line, '(');
		const char *rp = lp ? strchr(lp, ')') : NULL;
		if (lp && rp && lp > line && strstr(rp, "state:")) {
			struct sdx_mhi_chan c;
			uint64_t v;
			size_t nlen = (size_t)(lp - line);

			memset(&c, 0, sizeof(c));
			while (nlen && isspace((unsigned char)line[nlen - 1]))
				nlen--;
			if (nlen >= sizeof(c.name))
				nlen = sizeof(c.name) - 1;
			memcpy(c.name, line, nlen);
			c.name[nlen] = '\0';
			c.id = (int)strtol(lp + 1, NULL, 10);
			if (parse_u64_after(rp, "state:", &v)) c.state = (unsigned int)v;
			if (parse_u64_after(rp, "brstmode:", &v)) c.brstmode = (unsigned int)v;
			if (parse_u64_after(rp, "type:", &v)) c.type = (unsigned int)v;
			if (parse_u64_after(rp, "event ring:", &v)) c.event_ring = (unsigned int)v;
			if (parse_u64_after(rp, "base:", &v)) c.base = v;
			if (parse_u64_after(rp, "len:", &v)) c.len = v;
			if (parse_u64_after(rp, " rp:", &v)) c.rp = v;
			if (parse_u64_after(rp, " wp:", &v)) c.wp = v;
			if (parse_u64_after(rp, " db:", &v)) c.db = v;
			out[n++] = c;
		}
		if (!eol)
			break;
		p = eol + 1;
	}
	return (int)n;
}

int sdx_mhi_parse_events(const char *text, struct sdx_mhi_event *out, size_t max)
{
	size_t n = 0;
	const char *p = text;

	if (!text || !out || !max)
		return 0;
	while (*p && n < max) {
		const char *eol = strchr(p, '\n');
		size_t llen = eol ? (size_t)(eol - p) : strlen(p);
		char line[320];

		if (llen >= sizeof(line))
			llen = sizeof(line) - 1;
		memcpy(line, p, llen);
		line[llen] = '\0';

		if (strstr(line, "Index:") && strstr(line, "base:")) {
			struct sdx_mhi_event e;
			uint64_t v;

			memset(&e, 0, sizeof(e));
			if (parse_u64_after(line, "Index:", &v)) e.index = (int)v;
			if (parse_u64_after(line, "intmod count:", &v)) e.intmod_count = (unsigned int)v;
			if (parse_u64_after(line, "time:", &v)) e.intmod_time = (unsigned int)v;
			if (parse_u64_after(line, "base:", &v)) e.base = v;
			if (parse_u64_after(line, "len:", &v)) e.len = v;
			if (parse_u64_after(line, " rp:", &v)) e.rp = v;
			if (parse_u64_after(line, " wp:", &v)) e.wp = v;
			if (parse_u64_after(line, " db:", &v)) e.db = v;
			out[n++] = e;
		}
		if (!eol)
			break;
		p = eol + 1;
	}
	return (int)n;
}

int sdx_mhi_parse_oem_hash(const char *text, uint32_t out[16])
{
	int count = 0;
	int all_ff = 1;

	if (!text || !out)
		return 0;
	memset(out, 0, 16 * sizeof(uint32_t));
	for (int i = 0; i < 16; i++) {
		char key[32];
		uint64_t v;

		snprintf(key, sizeof(key), "OEMPKHASH[%d]:", i);
		if (parse_u64_after(text, key, &v)) {
			out[i] = (uint32_t)v;
			if (out[i] != 0xffffffffu)
				all_ff = 0;
			count++;
		}
	}
	return (count == 16 && !all_ff) ? 1 : 0;
}