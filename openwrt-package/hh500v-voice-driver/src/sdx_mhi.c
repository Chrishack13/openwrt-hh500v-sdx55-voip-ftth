/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx_mhi.c - strictly read-only PCIe BAR0/BAR2 and MHI hardware inspector.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/ioctl.h>
#include "sdx.h"
#include "hh500v_sdx_uapi.h"

static int read_file_str(const char *path, char *buf, size_t buf_sz)
{
	int fd;
	size_t total = 0;

	if (!buf || buf_sz < 2)
		return -EINVAL;
	buf[0] = '\0';
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	while (total + 1 < buf_sz) {
		ssize_t n = read(fd, buf + total, buf_sz - 1 - total);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			int e = errno;

			close(fd);
			return -e;
		}
		if (n == 0)
			break;
		total += (size_t)n;
	}
	close(fd);
	buf[total] = '\0';
	return (int)total;
}

static void trim_nl(char *s)
{
	size_t n = strlen(s);

	while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' '))
		s[--n] = '\0';
}

static int read_u16_hex(const char *path, uint16_t *out)
{
	char buf[32];

	if (read_file_str(path, buf, sizeof(buf)) <= 0)
		return -1;
	*out = (uint16_t)strtoul(buf, NULL, 0);
	return 0;
}

static void read_str_field(const char *dir, const char *name, char *out, size_t out_sz)
{
	char path[256];

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	if (read_file_str(path, out, out_sz) > 0)
		trim_nl(out);
}

static int cmp_int(const void *a, const void *b)
{
	int ia = *(const int *)a, ib = *(const int *)b;
	return (ia > ib) - (ia < ib);
}

int sdx_mhi_read_hw(const char *pci_addr, const char *mhi_name, struct sdx_mhi_hw *hw)
{
	char pci_dir[128], dbg_dir[128], mhi_dir[128], path[256];
	char buf[8192];
	DIR *d;

	if (!hw)
		return -EINVAL;
	if (!pci_addr || !*pci_addr)
		pci_addr = "0000:01:00.0";
	if (!mhi_name || !*mhi_name)
		mhi_name = "mhi0";

	memset(hw, 0, sizeof(*hw));
	snprintf(pci_dir, sizeof(pci_dir), "/sys/bus/pci/devices/%s", pci_addr);
	snprintf(mhi_dir, sizeof(mhi_dir), "/sys/bus/mhi/devices/%s", mhi_name);
	snprintf(dbg_dir, sizeof(dbg_dir), "/sys/kernel/debug/mhi/%s", mhi_name);

	snprintf(path, sizeof(path), "%s/vendor", pci_dir);
	if (read_u16_hex(path, &hw->vendor) < 0)
		return -ENODEV;
	snprintf(path, sizeof(path), "%s/device", pci_dir);
	read_u16_hex(path, &hw->device);
	snprintf(path, sizeof(path), "%s/subsystem_vendor", pci_dir);
	read_u16_hex(path, &hw->subvendor);
	snprintf(path, sizeof(path), "%s/subsystem_device", pci_dir);
	read_u16_hex(path, &hw->subdevice);

	read_str_field(pci_dir, "current_link_speed", hw->link_speed, sizeof(hw->link_speed));
	read_str_field(pci_dir, "current_link_width", hw->link_width, sizeof(hw->link_width));
	read_str_field(pci_dir, "max_link_speed", hw->max_link_speed, sizeof(hw->max_link_speed));
	read_str_field(pci_dir, "max_link_width", hw->max_link_width, sizeof(hw->max_link_width));
	read_str_field(pci_dir, "power_state", hw->power_state, sizeof(hw->power_state));

	/* Parse BAR0 (line 0) and BAR2 (line 2) from PCIe resource file. */
	snprintf(path, sizeof(path), "%s/resource", pci_dir);
	if (read_file_str(path, buf, sizeof(buf)) > 0) {
		char *p = buf;

		for (int idx = 0; idx <= 2 && p && *p; idx++) {
			unsigned long long st = 0, en = 0, fl = 0;

			if (sscanf(p, "%llx %llx %llx", &st, &en, &fl) == 3) {
				if (idx == 0) { hw->bar0_start = st; hw->bar0_end = en; }
				if (idx == 2) { hw->bar2_start = st; hw->bar2_end = en; }
			}
			p = strchr(p, '\n');
			if (p)
				p++;
		}
	}

	/* Collect MSI IRQs. */
	snprintf(path, sizeof(path), "%s/msi_irqs", pci_dir);
	d = opendir(path);
	if (d) {
		struct dirent *de;

		while ((de = readdir(d)) != NULL && hw->n_irqs < SDX_MHI_MAX_IRQS) {
			if (de->d_name[0] >= '0' && de->d_name[0] <= '9')
				hw->irqs[hw->n_irqs++] = atoi(de->d_name);
		}
		closedir(d);
		if (hw->n_irqs > 1)
			qsort(hw->irqs, (size_t)hw->n_irqs, sizeof(hw->irqs[0]), cmp_int);
	}

	/* Read MHI states, channels, events. */
	snprintf(path, sizeof(path), "%s/states", dbg_dir);
	if (read_file_str(path, buf, sizeof(buf)) > 0)
		sdx_mhi_parse_states(buf, hw);

	snprintf(path, sizeof(path), "%s/channels", dbg_dir);
	if (read_file_str(path, buf, sizeof(buf)) > 0)
		hw->n_chans = (size_t)sdx_mhi_parse_channels(buf, hw->chans, SDX_MHI_MAX_CHANS);

	snprintf(path, sizeof(path), "%s/events", dbg_dir);
	if (read_file_str(path, buf, sizeof(buf)) > 0)
		hw->n_events = (size_t)sdx_mhi_parse_events(buf, hw->events, SDX_MHI_MAX_EVENTS);

	/* Prefer kernel companion driver /dev/hh500v_sdx for direct BAR0 MMIO */
	{
		int kfd = open(HH500V_DEV_PATH, O_RDONLY | O_CLOEXEC);

		if (kfd >= 0) {
			struct hh500v_k_hw khw;

			memset(&khw, 0, sizeof(khw));
			if (ioctl(kfd, HH500V_IOC_GET_HW, &khw) == 0 &&
			    khw.uapi_version == HH500V_UAPI_VERSION && khw.regs_valid) {
				hw->via_kmod = 1;
				hw->regs_valid = 1;
				hw->mhi_reglen = khw.mhi_reglen;
				hw->mhi_ver = khw.mhi_ver;
				hw->mhi_cfg = khw.mhi_cfg;
				hw->mhi_ctrl = khw.mhi_ctrl;
				hw->mhi_status = khw.mhi_status;
				hw->bhi_execenv = khw.bhi_execenv;
				hw->bhi_status = khw.bhi_status;
				hw->max_channels = khw.max_channels;
				hw->num_event_rings = khw.num_event_rings;
				hw->num_hw_event_rings = khw.num_hw_event_rings;
				hw->swip_rx_pkts = khw.swip_rx_packets;
				hw->swip_tx_pkts = khw.swip_tx_packets;
				hw->swip_rx_bytes = khw.swip_rx_bytes;
				hw->swip_tx_bytes = khw.swip_tx_bytes;
			}
			close(kfd);
		}
	}

	/* Read live BAR0 MMIO regdump & OEM PK hash. If MHI is in M3/D3hot, gently wake
	 * with a 1-packet read-only QMI DMS query so BAR0 reads succeed without I/O error. */
	if (!hw->regs_valid) {
		snprintf(path, sizeof(path), "%s/regdump", dbg_dir);
		if (read_file_str(path, buf, sizeof(buf)) <= 0) {
			struct sdx_dms_info dms;

			sdx_dms_query(&dms, 400);
			if (read_file_str(path, buf, sizeof(buf)) > 0)
				sdx_mhi_parse_regdump(buf, hw);
		} else {
			sdx_mhi_parse_regdump(buf, hw);
		}
	}

	snprintf(path, sizeof(path), "%s/oem_pk_hash", mhi_dir);
	if (read_file_str(path, buf, sizeof(buf)) > 0)
		hw->has_oem_pk_hash = sdx_mhi_parse_oem_hash(buf, hw->oem_pk_hash);

	return 0;
}