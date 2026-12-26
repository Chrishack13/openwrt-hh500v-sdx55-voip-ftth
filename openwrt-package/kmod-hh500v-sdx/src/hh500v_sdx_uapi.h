/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/*
 * hh500v_sdx_uapi.h - Shared kernel/userspace ioctl ABI for /dev/hh500v_sdx
 *
 * Compatible with Linux 6.18+ kernel space and C11 userspace (hh500v-sdx).
 */
#ifndef _HH500V_SDX_UAPI_H
#define _HH500V_SDX_UAPI_H

#ifdef __KERNEL__
#include <linux/ioctl.h>
#include <linux/types.h>
#else
#include <stdint.h>
#include <sys/ioctl.h>
typedef uint8_t  __u8;
typedef uint16_t __u16;
typedef uint32_t __u32;
typedef int32_t  __s32;
typedef uint64_t __u64;
#endif

#define HH500V_UAPI_VERSION	1U
#define HH500V_DEV_PATH		"/dev/hh500v_sdx"
#define HH500V_IOC_MAGIC	'H'
#define HH500V_GPIO_MAGIC	0x48483530U	/* "HH50" */

/* Known IPQ8072A TLMM modem control lines on TCL LINKHUB HH500V */
#define HH500V_GPIO_MODEM_RESET	29U
#define HH500V_GPIO_MODEM_POWER	30U
#define HH500V_GPIO_MODEM_4V	37U

struct hh500v_k_hw {
	__u32 uapi_version;
	__u16 vendor;
	__u16 device;
	__u16 subvendor;
	__u16 subdevice;
	__u8  link_speed_gen;	/* PCIe Gen 1..5 */
	__u8  link_width;	/* Lanes x1..x16 */
	__u8  pm_runtime_active;
	__u8  m0_locked;

	__u64 bar0_start;
	__u64 bar0_len;
	__u64 bar2_start;
	__u64 bar2_len;

	__u32 mhi_reglen;
	__u32 mhi_ver;
	__u32 mhi_cfg;
	__u32 mhi_ctrl;
	__u32 mhi_status;
	__u32 bhi_execenv;
	__u32 bhi_status;
	__u32 regs_valid;

	__u32 max_channels;
	__u32 num_event_rings;
	__u32 num_hw_event_rings;
	__u32 reserved0;

	__u64 ktime_ns;
	__u64 m0_lock_transitions;
	__u64 ioctl_count;

	__u64 swip_rx_packets;
	__u64 swip_tx_packets;
	__u64 swip_rx_bytes;
	__u64 swip_tx_bytes;
};

struct hh500v_k_pm {
	__u32 m0_locked;	/* 0 = autosuspend (M3 allowed), 1 = pinned M0/D0 */
	__s32 autosuspend_ms;	/* read-back current PCIe autosuspend delay */
	__u32 runtime_active;	/* 1 if PCIe device currently in D0/active */
	__u32 reserved;
};

struct hh500v_k_gpio_pulse {
	__u32 magic;		/* must equal HH500V_GPIO_MAGIC */
	__u32 line;		/* 29 (reset), 30 (power), or 37 (4V rail) */
	__u32 pulse_ms;		/* clamped 50..2000 ms */
	__u32 reserved;
};

#define HH500V_IOC_GET_HW	_IOR(HH500V_IOC_MAGIC, 1, struct hh500v_k_hw)
#define HH500V_IOC_GET_PM	_IOR(HH500V_IOC_MAGIC, 2, struct hh500v_k_pm)
#define HH500V_IOC_SET_PM	_IOWR(HH500V_IOC_MAGIC, 3, struct hh500v_k_pm)
#define HH500V_IOC_GPIO_PULSE	_IOW(HH500V_IOC_MAGIC, 4, struct hh500v_k_gpio_pulse)

#endif /* _HH500V_SDX_UAPI_H */