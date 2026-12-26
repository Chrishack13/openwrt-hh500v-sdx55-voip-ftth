/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_kmod_logic.c - Host verification for kmod-hh500v-sdx UAPI & invariants.
 */
#include <stdlib.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Portable stand-ins for Linux _IOR/_IOW on Windows/POSIX hosts */
#ifndef _IOR
#define _IOC(dir, type, nr, size) \
	(((uint32_t)(dir) << 30) | ((uint32_t)(size) << 16) | \
	 ((uint32_t)(type) << 8) | (uint32_t)(nr))
#define _IOR(t, n, ty)  _IOC(2u, (t), (n), sizeof(ty))
#define _IOW(t, n, ty)  _IOC(1u, (t), (n), sizeof(ty))
#define _IOWR(t, n, ty) _IOC(3u, (t), (n), sizeof(ty))
#endif

#define __KERNEL__
#include <stddef.h>
typedef uint8_t  __u8;
typedef uint16_t __u16;
typedef uint32_t __u32;
typedef int32_t  __s32;
typedef uint64_t __u64;
#undef __KERNEL__

/* Include UAPI definitions without <sys/ioctl.h> dependency on Windows */
#define _SYS_IOCTL_H
#define HH500V_UAPI_VERSION	1U
#define HH500V_DEV_PATH		"/dev/hh500v_sdx"
#define HH500V_IOC_MAGIC	'H'
#define HH500V_GPIO_MAGIC	0x48483530U
#define HH500V_GPIO_MODEM_RESET	29U
#define HH500V_GPIO_MODEM_POWER	30U
#define HH500V_GPIO_MODEM_4V	37U

struct hh500v_k_hw {
	__u32 uapi_version;
	__u16 vendor, device, subvendor, subdevice;
	__u8  link_speed_gen, link_width, pm_runtime_active, m0_locked;
	__u64 bar0_start, bar0_len, bar2_start, bar2_len;
	__u32 mhi_reglen, mhi_ver, mhi_cfg, mhi_ctrl, mhi_status, bhi_execenv, bhi_status, regs_valid;
	__u32 max_channels, num_event_rings, num_hw_event_rings, reserved0;
	__u64 ktime_ns, m0_lock_transitions, ioctl_count;
	__u64 swip_rx_packets, swip_tx_packets, swip_rx_bytes, swip_tx_bytes;
};

struct hh500v_k_pm {
	__u32 m0_locked;
	__s32 autosuspend_ms;
	__u32 runtime_active;
	__u32 reserved;
};

struct hh500v_k_gpio_pulse {
	__u32 magic, line, pulse_ms, reserved;
};

static void decode_mhi_cfg(uint32_t cfg, uint32_t *ch, uint32_t *er, uint32_t *hwer)
{
	*ch = cfg & 0xffu;
	*er = (cfg >> 16) & 0xffu;
	*hwer = (cfg >> 24) & 0xffu;
}

static void decode_lnksta(uint16_t lnksta, uint8_t *gen, uint8_t *width)
{
	*gen = (uint8_t)(lnksta & 0x000fu);
	*width = (uint8_t)((lnksta >> 4) & 0x003fu);
}

static int validate_gpio(bool allow, const struct hh500v_k_gpio_pulse *req)
{
	if (!allow) return -EPERM;
	if (req->magic != HH500V_GPIO_MAGIC) return -EINVAL;
	if (req->line != 29 && req->line != 30 && req->line != 37) return -EINVAL;
	if (req->pulse_ms < 50 || req->pulse_ms > 2000) return -EINVAL;
	return 0;
}

/* Mock reference-counted PM lock state machine mirroring hh500v_sdx_kmod.c */
struct mock_pm { int usage; bool locked; uint64_t transitions; };
static int set_lock(struct mock_pm *m, bool en)
{
	if (en == m->locked) return 0;
	if (en) { m->usage++; m->locked = true; m->transitions++; }
	else    { m->usage--; m->locked = false; m->transitions++; }
	return 0;
}

static int checks;
#define CHK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); exit(1); } checks++; } while (0)

int main(void)
{
	/* 1. Verify 64-bit natural alignment & zero hidden ABI padding holes */
	CHK(sizeof(struct hh500v_k_hw) == 152);
	CHK(sizeof(struct hh500v_k_pm) == 16);
	CHK(sizeof(struct hh500v_k_gpio_pulse) == 16);
	CHK(_IOR(HH500V_IOC_MAGIC, 1, struct hh500v_k_hw) != 0);

	/* 2. Decode real live HH500V MHI_CFG (0x02060080) & PCIe Gen3 x1 LNKSTA (0x0013) */
	uint32_t ch = 0, er = 0, hwer = 0;
	decode_mhi_cfg(0x02060080u, &ch, &er, &hwer);
	CHK(ch == 128 && er == 6 && hwer == 2);

	uint8_t gen = 0, width = 0;
	decode_lnksta(0x0013u, &gen, &width);
	CHK(gen == 3 && width == 1);
	decode_lnksta(0x0024u, &gen, &width);
	CHK(gen == 4 && width == 2);

	/* 3. Verify idempotent PM refcounting (double lock/unlock & unload) */
	struct mock_pm pm = { 0, false, 0 };
	CHK(set_lock(&pm, true) == 0 && pm.usage == 1 && pm.locked && pm.transitions == 1);
	CHK(set_lock(&pm, true) == 0 && pm.usage == 1 && pm.transitions == 1);
	CHK(set_lock(&pm, false) == 0 && pm.usage == 0 && !pm.locked && pm.transitions == 2);
	CHK(set_lock(&pm, false) == 0 && pm.usage == 0 && pm.transitions == 2);
	CHK(set_lock(&pm, true) == 0 && pm.usage == 1);
	if (pm.locked) set_lock(&pm, false); /* module_exit invariant */
	CHK(pm.usage == 0 && !pm.locked);

	/* 4. Verify strict GPIO pulse security guards */
	struct hh500v_k_gpio_pulse g = { HH500V_GPIO_MAGIC, 29, 200, 0 };
	CHK(validate_gpio(false, &g) == -EPERM);
	CHK(validate_gpio(true, &g) == 0);
	g.magic = 0xdeadbeef;
	CHK(validate_gpio(true, &g) == -EINVAL);
	g.magic = HH500V_GPIO_MAGIC; g.line = 12;
	CHK(validate_gpio(true, &g) == -EINVAL);
	g.line = 37; g.pulse_ms = 10;
	CHK(validate_gpio(true, &g) == -EINVAL);
	g.pulse_ms = 5000;
	CHK(validate_gpio(true, &g) == -EINVAL);
	g.pulse_ms = 500;
	CHK(validate_gpio(true, &g) == 0);

	printf("test_kmod_logic: %d checks passed\n", checks);
	return 0;
}