/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx_board.c - PCIe M0/D0 runtime-PM control (via /dev/hh500v_sdx kernel
 *               module ioctl or sysfs fallback) and live IPQ8072A motherboard
 *               hardware snapshot (`hh500v-sdx pm`, `hh500v-sdx board`).
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "sdx.h"
#include "hh500v_sdx_uapi.h"

void sdx_json_string(FILE *f, const char *s);

#define PCI_PM_DIR "/sys/bus/pci/devices/0000:01:00.0/power"

static int64_t real_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int read_txt(const char *path, char *buf, size_t sz)
{
	int fd;
	size_t n = 0;

	if (!buf || sz < 2)
		return -EINVAL;
	buf[0] = '\0';
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	while (n + 1 < sz) {
		ssize_t r = read(fd, buf + n, sz - 1 - n);

		if (r <= 0)
			break;
		n += (size_t)r;
	}
	close(fd);
	buf[n] = '\0';
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '))
		buf[--n] = '\0';
	return (int)n;
}

static int write_txt(const char *path, const char *val)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	ssize_t n;

	if (fd < 0)
		return -errno;
	n = write(fd, val, strlen(val));
	close(fd);
	return n < 0 ? -errno : 0;
}

static int read_int_file(const char *path, int def)
{
	char b[64];

	if (read_txt(path, b, sizeof(b)) <= 0)
		return def;
	return atoi(b);
}

int sdx_pm_read(struct sdx_pm_info *out)
{
	char buf[2048];
	int fd;

	if (!out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));

	/* Prefer kernel companion driver /dev/hh500v_sdx if loaded */
	fd = open(HH500V_DEV_PATH, O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		struct hh500v_k_pm kpm;

		memset(&kpm, 0, sizeof(kpm));
		if (ioctl(fd, HH500V_IOC_GET_PM, &kpm) == 0) {
			out->via_kmod = 1;
			out->m0_locked = kpm.m0_locked ? 1 : 0;
			out->runtime_active = kpm.runtime_active ? 1 : 0;
			out->autosuspend_ms = kpm.autosuspend_ms;
		}
		close(fd);
	}

	read_txt(PCI_PM_DIR "/control", out->control, sizeof(out->control));
	read_txt(PCI_PM_DIR "/runtime_status", out->runtime_status, sizeof(out->runtime_status));
	if (!out->via_kmod) {
		out->m0_locked = (strcmp(out->control, "on") == 0);
		out->runtime_active = (strcmp(out->runtime_status, "active") == 0);
		out->autosuspend_ms = read_int_file(PCI_PM_DIR "/autosuspend_delay_ms", -1);
	}
	if (read_txt("/sys/kernel/debug/mhi/mhi0/states", buf, sizeof(buf)) > 0) {
		struct sdx_mhi_hw tmp;

		memset(&tmp, 0, sizeof(tmp));
		if (sdx_mhi_parse_states(buf, &tmp) >= 0) {
			out->m0_count = tmp.m0_count;
			out->m2_count = tmp.m2_count;
			out->m3_count = tmp.m3_count;
		}
	}
	return 0;
}

int sdx_pm_set(int lock_m0, struct sdx_pm_info *out)
{
	int fd, rc = -ENOENT;

	fd = open(HH500V_DEV_PATH, O_RDWR | O_CLOEXEC);
	if (fd >= 0) {
		struct hh500v_k_pm kpm = { .m0_locked = lock_m0 ? 1u : 0u };

		rc = ioctl(fd, HH500V_IOC_SET_PM, &kpm) == 0 ? 0 : -errno;
		close(fd);
	} else {
		rc = write_txt(PCI_PM_DIR "/control", lock_m0 ? "on\n" : "auto\n");
	}
	if (rc == 0 && out)
		sdx_pm_read(out);
	return rc;
}

static void parse_modem_gpios(struct sdx_board_gpio out[3])
{
	static const struct { int num; const char *lbl; } defs[3] = {
		{ 29, "modem_reset" }, { 30, "modem_power" }, { 37, "modem_4v_en" },
	};
	char buf[8192];

	for (int i = 0; i < 3; i++) {
		memset(&out[i], 0, sizeof(out[i]));
		out[i].num = defs[i].num;
		snprintf(out[i].label, sizeof(out[i].label), "%s", defs[i].lbl);
	}
	if (read_txt("/sys/kernel/debug/gpio", buf, sizeof(buf)) <= 0)
		return;
	for (int i = 0; i < 3; i++) {
		char needle[24];
		const char *p;

		snprintf(needle, sizeof(needle), " gpio%d ", defs[i].num);
		p = strstr(buf, needle);
		if (!p)
			continue;
		p = strchr(p, ':');
		if (!p)
			continue;
		if (sscanf(p + 1, " %7s %7s", out[i].dir, out[i].level) == 2)
			out[i].valid = 1;
	}
}

static int cmp_led(const void *a, const void *b)
{
	return strcmp(((const struct sdx_board_led *)a)->name,
		      ((const struct sdx_board_led *)b)->name);
}

int sdx_board_read(struct sdx_board_snapshot *out)
{
	struct utsname u;
	DIR *d;

	if (!out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));
	out->ts_ms = real_ms();

	read_txt("/proc/device-tree/model", out->model, sizeof(out->model));
	if (!out->model[0])
		snprintf(out->model, sizeof(out->model), "TCL LINKHUB HH500V");
	if (uname(&u) == 0)
		snprintf(out->kernel, sizeof(out->kernel), "%s %s", u.release, u.machine);

	out->cpu_cur_khz = read_int_file("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", 0);
	out->cpu_min_khz = read_int_file("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_min_freq", 0);
	out->cpu_max_khz = read_int_file("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq", 0);
	read_txt("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor",
		 out->cpu_gov, sizeof(out->cpu_gov));

	out->wan_carrier = read_int_file("/sys/class/net/wan/carrier", 0);
	out->wan_speed_mbps = read_int_file("/sys/class/net/wan/speed", 0);
	out->lan_carrier = read_int_file("/sys/class/net/lan/carrier", 0);
	out->lan_speed_mbps = read_int_file("/sys/class/net/lan/speed", 0);

	sdx_pm_read(&out->pm);
	parse_modem_gpios(out->modem_gpios);

	/* 12 IPQ8072A thermal zones */
	d = opendir("/sys/class/thermal");
	if (d) {
		struct dirent *de;

		while ((de = readdir(d)) != NULL && out->n_therm < SDX_BOARD_MAX_THERM) {
			char p[128], type[32];
			int raw;

			if (strncmp(de->d_name, "thermal_zone", 12) != 0)
				continue;
			snprintf(p, sizeof(p), "/sys/class/thermal/%s/temp", de->d_name);
			raw = read_int_file(p, -999999);
			if (raw < 0 || raw > 150000)
				continue;
			snprintf(p, sizeof(p), "/sys/class/thermal/%s/type", de->d_name);
			read_txt(p, type, sizeof(type));
			struct sdx_thermal_sensor *ts = &out->therm[out->n_therm++];

			snprintf(ts->name, sizeof(ts->name), "%s", type[0] ? type : de->d_name);
			ts->temp_x10_c = raw > 1000 ? raw / 100 : raw * 10;
			ts->valid = 1;
			if (ts->temp_x10_c > out->max_therm_x10_c)
				out->max_therm_x10_c = ts->temp_x10_c;
		}
		closedir(d);
	}

	/* 9 AW9523B front-panel LEDs */
	d = opendir("/sys/class/leds");
	if (d) {
		struct dirent *de;

		while ((de = readdir(d)) != NULL && out->n_leds < SDX_BOARD_MAX_LEDS) {
			char p[160], trig[256], *lb, *rb;

			if (de->d_name[0] == '.')
				continue;
			struct sdx_board_led *l = &out->leds[out->n_leds++];

			memset(l, 0, sizeof(*l));
			snprintf(l->name, sizeof(l->name), "%s", de->d_name);
			snprintf(p, sizeof(p), "/sys/class/leds/%s/brightness", de->d_name);
			l->brightness = read_int_file(p, 0);
			snprintf(p, sizeof(p), "/sys/class/leds/%s/max_brightness", de->d_name);
			l->max_brightness = read_int_file(p, 1);
			snprintf(p, sizeof(p), "/sys/class/leds/%s/trigger", de->d_name);
			if (read_txt(p, trig, sizeof(trig)) > 0) {
				lb = strchr(trig, '[');
				rb = lb ? strchr(lb + 1, ']') : NULL;
				if (lb && rb && rb > lb + 1) {
					size_t len = (size_t)(rb - lb - 1);

					if (len >= sizeof(l->trigger))
						len = sizeof(l->trigger) - 1;
					memcpy(l->trigger, lb + 1, len);
					l->trigger[len] = '\0';
				}
			}
		}
		closedir(d);
		if (out->n_leds > 1)
			qsort(out->leds, out->n_leds, sizeof(out->leds[0]), cmp_led);
	}
	return 0;
}

int sdx_cmd_pm(int json, const char *mode)
{
	struct sdx_pm_info pm;
	int rc;

	if (!mode || !strcmp(mode, "status")) {
		rc = sdx_pm_read(&pm);
	} else if (!strcmp(mode, "m0") || !strcmp(mode, "on")) {
		rc = sdx_pm_set(1, &pm);
	} else if (!strcmp(mode, "auto") || !strcmp(mode, "m3")) {
		rc = sdx_pm_set(0, &pm);
	} else {
		fprintf(stderr, "hh500v-sdx: pm: expected status | m0 | auto\n");
		return 2;
	}
	if (rc < 0) {
		fprintf(stderr, "hh500v-sdx: pm: %s\n", strerror(-rc));
		return EXIT_FAILURE;
	}
	if (json) {
		printf("{\"source\":\"%s\",\"m0_locked\":%s,\"runtime_active\":%s,"
		       "\"control\":",
		       pm.via_kmod ? "kernel-kmod" : "sysfs",
		       pm.m0_locked ? "true" : "false",
		       pm.runtime_active ? "true" : "false");
		sdx_json_string(stdout, pm.control);
		printf(",\"runtime_status\":");
		sdx_json_string(stdout, pm.runtime_status);
		printf(",\"autosuspend_ms\":%d,\"m0\":%" PRIu64 ",\"m2\":%" PRIu64 ",\"m3\":%" PRIu64 "}\n",
		       pm.autosuspend_ms, pm.m0_count, pm.m2_count, pm.m3_count);
		return EXIT_SUCCESS;
	}
	printf("SDX55 PCIe Runtime PM (%s):\n", pm.via_kmod ? "kmod /dev/hh500v_sdx" : "sysfs");
	printf("  M0 Low-Latency Lock: %s (control=%s, runtime=%s, autosuspend=%d ms)\n",
	       pm.m0_locked ? "LOCKED (M0/D0)" : "AUTO (M3 sleep enabled)",
	       pm.control[0] ? pm.control : "?",
	       pm.runtime_status[0] ? pm.runtime_status : "?",
	       pm.autosuspend_ms);
	printf("  MHI Transitions:     M0=%" PRIu64 "  M2=%" PRIu64 "  M3=%" PRIu64 "\n",
	       pm.m0_count, pm.m2_count, pm.m3_count);
	return EXIT_SUCCESS;
}

int sdx_cmd_board(int json)
{
	struct sdx_board_snapshot b;

	if (sdx_board_read(&b) < 0)
		return EXIT_FAILURE;
	if (json) {
		printf("{\"ts_ms\":%" PRId64 ",\"model\":", b.ts_ms);
		sdx_json_string(stdout, b.model);
		printf(",\"kernel\":");
		sdx_json_string(stdout, b.kernel);
		printf(",\"cpu\":{\"cur_mhz\":%.1f,\"min_mhz\":%.1f,\"max_mhz\":%.1f,\"governor\":",
		       b.cpu_cur_khz / 1000.0, b.cpu_min_khz / 1000.0, b.cpu_max_khz / 1000.0);
		sdx_json_string(stdout, b.cpu_gov);
		printf("},\"eth\":{\"wan\":{\"carrier\":%s,\"speed_mbps\":%d},"
		       "\"lan\":{\"carrier\":%s,\"speed_mbps\":%d}},"
		       "\"pm\":{\"source\":\"%s\",\"m0_locked\":%s,\"runtime_active\":%s,"
		       "\"autosuspend_ms\":%d,\"m0\":%" PRIu64 ",\"m3\":%" PRIu64 "},"
		       "\"max_temp_c\":%.1f,\"thermals\":[",
		       b.wan_carrier ? "true" : "false", b.wan_speed_mbps,
		       b.lan_carrier ? "true" : "false", b.lan_speed_mbps,
		       b.pm.via_kmod ? "kernel-kmod" : "sysfs",
		       b.pm.m0_locked ? "true" : "false",
		       b.pm.runtime_active ? "true" : "false",
		       b.pm.autosuspend_ms, b.pm.m0_count, b.pm.m3_count,
		       b.max_therm_x10_c / 10.0);
		for (size_t i = 0; i < b.n_therm; i++) {
			printf("%s{\"name\":", i ? "," : "");
			sdx_json_string(stdout, b.therm[i].name);
			printf(",\"temp_c\":%.1f}", b.therm[i].temp_x10_c / 10.0);
		}
		printf("],\"leds\":[");
		for (size_t i = 0; i < b.n_leds; i++) {
			printf("%s{\"name\":", i ? "," : "");
			sdx_json_string(stdout, b.leds[i].name);
			printf(",\"brightness\":%d,\"max\":%d,\"trigger\":",
			       b.leds[i].brightness, b.leds[i].max_brightness);
			sdx_json_string(stdout, b.leds[i].trigger);
			printf("}");
		}
		printf("],\"modem_gpios\":[");
		for (int i = 0; i < 3; i++) {
			printf("%s{\"gpio\":%d,\"label\":\"%s\",\"valid\":%s,\"dir\":\"%s\",\"level\":\"%s\"}",
			       i ? "," : "", b.modem_gpios[i].num, b.modem_gpios[i].label,
			       b.modem_gpios[i].valid ? "true" : "false",
			       b.modem_gpios[i].dir, b.modem_gpios[i].level);
		}
		puts("]}");
		return EXIT_SUCCESS;
	}

	printf("Board: %s  (Linux %s)\n", b.model, b.kernel);
	printf("  CPU:   %.0f MHz (%.0f–%.0f MHz, gov=%s)  Peak SoC Temp: %.1f C (%zu zones)\n",
	       b.cpu_cur_khz / 1000.0, b.cpu_min_khz / 1000.0, b.cpu_max_khz / 1000.0,
	       b.cpu_gov, b.max_therm_x10_c / 10.0, b.n_therm);
	printf("  ETH:   WAN=%s (%d Mbps)  LAN=%s (%d Mbps)\n",
	       b.wan_carrier ? "UP" : "DOWN", b.wan_speed_mbps,
	       b.lan_carrier ? "UP" : "DOWN", b.lan_speed_mbps);
	printf("  SDX55: PM=%s (%s, autosuspend=%dms, M0=%" PRIu64 "/M3=%" PRIu64 ") via %s\n",
	       b.pm.m0_locked ? "M0-LOCKED" : "AUTO", b.pm.runtime_status,
	       b.pm.autosuspend_ms, b.pm.m0_count, b.pm.m3_count,
	       b.pm.via_kmod ? "kmod" : "sysfs");
	printf("  GPIOs: ");
	for (int i = 0; i < 3; i++)
		printf("%s(gpio%d)=%s/%s  ", b.modem_gpios[i].label, b.modem_gpios[i].num,
		       b.modem_gpios[i].valid ? b.modem_gpios[i].dir : "?",
		       b.modem_gpios[i].valid ? b.modem_gpios[i].level : "?");
	printf("\n  LEDs (%zu): ", b.n_leds);
	for (size_t i = 0; i < b.n_leds; i++)
		printf("%s=%d ", b.leds[i].name, b.leds[i].brightness);
	printf("\n");
	return EXIT_SUCCESS;
}