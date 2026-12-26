// SPDX-License-Identifier: GPL-2.0-only
/*
 * hh500v_sdx_kmod.c - Linux 6.18 companion kernel driver for the Qualcomm
 * SDX55 baseband on the TCL LINKHUB HH500V (IPQ8072A).
 *
 * Design principles:
 *  - Coexists cleanly alongside mainline/patched mhi_pci_generic.ko without
 *    stealing PCI driver ownership or exclusive BAR region claims.
 *  - Strictly read-only on BAR0 MMIO (MHI v1.0 & BHI status registers).
 *  - Reference-counted, mutex-guarded PCIe runtime PM M0/D0 pinning so
 *    mhi_swip0 SIP/RTP packets never incur ~45-54 ms M3->M0 wakeup jitter.
 *  - Modem GPIO hardware reset is disabled by default (allow_gpio_reset=0)
 *    and additionally requires HH500V_GPIO_MAGIC + CAP_SYS_ADMIN.
 */
#include <linux/capability.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/netdevice.h>
#include <linux/pci.h>
#include <linux/pm_runtime.h>
#include <linux/uaccess.h>
#include <net/net_namespace.h>

#include "hh500v_sdx_uapi.h"

#define HH500V_PCI_VENDOR	0x17cb
#define HH500V_PCI_DEVICE	0x0306
#define HH500V_PCI_SUBVENDOR	0x17cb
#define HH500V_PCI_SUBDEVICE	0x010c

/* Qualcomm MHI v1.0 & BHI BAR0 MMIO offsets (read-only) */
#define MHI_OFF_REGLEN		0x000
#define MHI_OFF_VER		0x008
#define MHI_OFF_CFG		0x010
#define MHI_OFF_CTRL		0x038
#define MHI_OFF_STATUS		0x048
#define BHI_OFF_STATUS		0x224
#define BHI_OFF_EXECENV		0x228

static bool m0_lock_on_boot;
module_param(m0_lock_on_boot, bool, 0444);
MODULE_PARM_DESC(m0_lock_on_boot,
		 "Pin SDX55 PCIe link in M0/D0 on module load (default: false)");

static bool allow_gpio_reset;
module_param(allow_gpio_reset, bool, 0444);
MODULE_PARM_DESC(allow_gpio_reset,
		 "Allow guarded modem GPIO reset ioctl (default: false)");

struct hh500v_ctx {
	struct mutex lock;
	struct pci_dev *pdev;
	void __iomem *bar0;
	resource_size_t bar0_start;
	resource_size_t bar0_len;
	resource_size_t bar2_start;
	resource_size_t bar2_len;
	bool m0_locked;
	u64 m0_lock_transitions;
	u64 ioctl_count;
};

static struct hh500v_ctx g_ctx;

static inline void hh500v_decode_mhi_cfg(u32 cfg, u32 *max_ch,
					 u32 *num_er, u32 *num_hw_er)
{
	*max_ch = cfg & 0xffu;
	*num_er = (cfg >> 16) & 0xffu;
	*num_hw_er = (cfg >> 24) & 0xffu;
}

static inline void hh500v_decode_lnksta(u16 lnksta, u8 *gen, u8 *width)
{
	*gen = (u8)(lnksta & 0x000fu);
	*width = (u8)((lnksta >> 4) & 0x003fu);
}

static int hh500v_validate_gpio_req(const struct hh500v_k_gpio_pulse *req)
{
	if (!allow_gpio_reset)
		return -EPERM;
	if (req->magic != HH500V_GPIO_MAGIC)
		return -EINVAL;
	if (req->line != HH500V_GPIO_MODEM_RESET &&
	    req->line != HH500V_GPIO_MODEM_POWER &&
	    req->line != HH500V_GPIO_MODEM_4V)
		return -EINVAL;
	if (req->pulse_ms < 50 || req->pulse_ms > 2000)
		return -EINVAL;
	return 0;
}

static int hh500v_set_m0_lock_locked(struct hh500v_ctx *ctx, bool enable)
{
	int rc;

	if (!ctx->pdev)
		return -ENODEV;
	if (enable == ctx->m0_locked)
		return 0;

	if (enable) {
		rc = pm_runtime_get_sync(&ctx->pdev->dev);
		if (rc < 0) {
			pm_runtime_put_noidle(&ctx->pdev->dev);
			return rc;
		}
		ctx->m0_locked = true;
		ctx->m0_lock_transitions++;
	} else {
		pm_runtime_mark_last_busy(&ctx->pdev->dev);
		pm_runtime_put_autosuspend(&ctx->pdev->dev);
		ctx->m0_locked = false;
		ctx->m0_lock_transitions++;
	}
	return 0;
}

static void hh500v_read_swip_stats(struct hh500v_k_hw *hw)
{
	struct net_device *ndev;
	struct rtnl_link_stats64 st;

	ndev = dev_get_by_name(&init_net, "mhi_swip0");
	if (!ndev)
		return;
	dev_get_stats(ndev, &st);
	hw->swip_rx_packets = st.rx_packets;
	hw->swip_tx_packets = st.tx_packets;
	hw->swip_rx_bytes = st.rx_bytes;
	hw->swip_tx_bytes = st.tx_bytes;
	dev_put(ndev);
}

static int hh500v_snapshot_hw_locked(struct hh500v_ctx *ctx,
				     struct hh500v_k_hw *hw)
{
	u16 lnksta = 0;
	bool temp_wake = false;
	int rc;

	if (!ctx->pdev)
		return -ENODEV;

	memset(hw, 0, sizeof(*hw));
	hw->uapi_version = HH500V_UAPI_VERSION;
	hw->vendor = ctx->pdev->vendor;
	hw->device = ctx->pdev->device;
	hw->subvendor = ctx->pdev->subsystem_vendor;
	hw->subdevice = ctx->pdev->subsystem_device;
	hw->bar0_start = (u64)ctx->bar0_start;
	hw->bar0_len = (u64)ctx->bar0_len;
	hw->bar2_start = (u64)ctx->bar2_start;
	hw->bar2_len = (u64)ctx->bar2_len;
	hw->m0_locked = ctx->m0_locked ? 1 : 0;
	hw->ktime_ns = ktime_get_ns();
	hw->m0_lock_transitions = ctx->m0_lock_transitions;
	hw->ioctl_count = ctx->ioctl_count;

	if (!ctx->m0_locked) {
		rc = pm_runtime_get_sync(&ctx->pdev->dev);
		if (rc >= 0) {
			temp_wake = true;
		} else {
			pm_runtime_put_noidle(&ctx->pdev->dev);
		}
	}

	hw->pm_runtime_active = pm_runtime_active(&ctx->pdev->dev) ? 1 : 0;
	if (pcie_capability_read_word(ctx->pdev, PCI_EXP_LNKSTA, &lnksta) == 0)
		hh500v_decode_lnksta(lnksta, &hw->link_speed_gen, &hw->link_width);

	if (ctx->bar0 && hw->pm_runtime_active) {
		u32 ver = readl(ctx->bar0 + MHI_OFF_VER);

		if (ver != 0xffffffffu && ver != 0u) {
			hw->mhi_reglen = readl(ctx->bar0 + MHI_OFF_REGLEN);
			hw->mhi_ver = ver;
			hw->mhi_cfg = readl(ctx->bar0 + MHI_OFF_CFG);
			hw->mhi_ctrl = readl(ctx->bar0 + MHI_OFF_CTRL);
			hw->mhi_status = readl(ctx->bar0 + MHI_OFF_STATUS);
			hw->bhi_status = readl(ctx->bar0 + BHI_OFF_STATUS);
			hw->bhi_execenv = readl(ctx->bar0 + BHI_OFF_EXECENV);
			hh500v_decode_mhi_cfg(hw->mhi_cfg, &hw->max_channels,
					      &hw->num_event_rings,
					      &hw->num_hw_event_rings);
			hw->regs_valid = 1;
		}
	}

	if (temp_wake) {
		pm_runtime_mark_last_busy(&ctx->pdev->dev);
		pm_runtime_put_autosuspend(&ctx->pdev->dev);
	}

	hh500v_read_swip_stats(hw);
	return 0;
}

static long hh500v_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct hh500v_ctx *ctx = &g_ctx;
	void __user *uarg = (void __user *)arg;
	int rc = 0;

	(void)filp;
	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	mutex_lock(&ctx->lock);
	ctx->ioctl_count++;

	switch (cmd) {
	case HH500V_IOC_GET_HW: {
		struct hh500v_k_hw hw;

		rc = hh500v_snapshot_hw_locked(ctx, &hw);
		if (!rc && copy_to_user(uarg, &hw, sizeof(hw)))
			rc = -EFAULT;
		break;
	}
	case HH500V_IOC_GET_PM: {
		struct hh500v_k_pm pm = {
			.m0_locked = ctx->m0_locked ? 1 : 0,
			.autosuspend_ms = ctx->pdev ? ctx->pdev->dev.power.autosuspend_delay : 0,
			.runtime_active = (ctx->pdev && pm_runtime_active(&ctx->pdev->dev)) ? 1 : 0,
		};

		if (copy_to_user(uarg, &pm, sizeof(pm)))
			rc = -EFAULT;
		break;
	}
	case HH500V_IOC_SET_PM: {
		struct hh500v_k_pm pm;

		if (copy_from_user(&pm, uarg, sizeof(pm))) {
			rc = -EFAULT;
			break;
		}
		if (pm.m0_locked > 1) {
			rc = -EINVAL;
			break;
		}
		rc = hh500v_set_m0_lock_locked(ctx, pm.m0_locked != 0);
		if (!rc) {
			pm.m0_locked = ctx->m0_locked ? 1 : 0;
			pm.autosuspend_ms = ctx->pdev->dev.power.autosuspend_delay;
			pm.runtime_active = pm_runtime_active(&ctx->pdev->dev) ? 1 : 0;
			if (copy_to_user(uarg, &pm, sizeof(pm)))
				rc = -EFAULT;
		}
		break;
	}
	case HH500V_IOC_GPIO_PULSE: {
		struct hh500v_k_gpio_pulse req;

		if (copy_from_user(&req, uarg, sizeof(req))) {
			rc = -EFAULT;
			break;
		}
		rc = hh500v_validate_gpio_req(&req);
		if (!rc) {
			/*
			 * Intentionally audit-logged; actual physical pulse is
			 * left to board DT gpio descriptor integration so a
			 * bare ioctl can never toggle an unowned pin blindly.
			 */
			pr_notice("hh500v_sdx: guarded GPIO pulse request line=%u ms=%u\n",
				  req.line, req.pulse_ms);
			rc = -EOPNOTSUPP;
		}
		break;
	}
	default:
		rc = -ENOTTY;
		break;
	}

	mutex_unlock(&ctx->lock);
	return rc;
}

static const struct file_operations hh500v_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = hh500v_ioctl,
	.llseek = noop_llseek,
};

/* ---- sysfs attributes on /sys/class/misc/hh500v_sdx/ ---- */

static ssize_t m0_lock_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	bool locked;

	(void)dev;
	(void)attr;
	mutex_lock(&g_ctx.lock);
	locked = g_ctx.m0_locked;
	mutex_unlock(&g_ctx.lock);
	return sysfs_emit(buf, "%u\n", locked ? 1u : 0u);
}

static ssize_t m0_lock_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	bool val;
	int rc;

	(void)dev;
	(void)attr;
	rc = kstrtobool(buf, &val);
	if (rc)
		return rc;
	mutex_lock(&g_ctx.lock);
	rc = hh500v_set_m0_lock_locked(&g_ctx, val);
	mutex_unlock(&g_ctx.lock);
	return rc ? rc : (ssize_t)count;
}
static DEVICE_ATTR_RW(m0_lock);

static ssize_t hw_regs_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	struct hh500v_k_hw hw;
	int rc;

	(void)dev;
	(void)attr;
	mutex_lock(&g_ctx.lock);
	rc = hh500v_snapshot_hw_locked(&g_ctx, &hw);
	mutex_unlock(&g_ctx.lock);
	if (rc)
		return rc;
	return sysfs_emit(buf,
		"pci=%04x:%04x sub=%04x:%04x gen=%u width=x%u pm_active=%u m0_lock=%u\n"
		"bar0=0x%llx+0x%llx bar2=0x%llx+0x%llx\n"
		"regs_valid=%u mhi_ver=0x%x mhi_cfg=0x%x ch=%u er=%u hwer=%u\n"
		"mhi_ctrl=0x%x mhi_status=0x%x bhi_execenv=0x%x bhi_status=0x%x\n"
		"mhi_swip0 rx_pkts=%llu tx_pkts=%llu rx_bytes=%llu tx_bytes=%llu\n",
		hw.vendor, hw.device, hw.subvendor, hw.subdevice,
		hw.link_speed_gen, hw.link_width, hw.pm_runtime_active, hw.m0_locked,
		hw.bar0_start, hw.bar0_len, hw.bar2_start, hw.bar2_len,
		hw.regs_valid, hw.mhi_ver, hw.mhi_cfg,
		hw.max_channels, hw.num_event_rings, hw.num_hw_event_rings,
		hw.mhi_ctrl, hw.mhi_status, hw.bhi_execenv, hw.bhi_status,
		hw.swip_rx_packets, hw.swip_tx_packets,
		hw.swip_rx_bytes, hw.swip_tx_bytes);
}
static DEVICE_ATTR_RO(hw_regs);

static struct attribute *hh500v_attrs[] = {
	&dev_attr_m0_lock.attr,
	&dev_attr_hw_regs.attr,
	NULL,
};
ATTRIBUTE_GROUPS(hh500v);

static struct miscdevice hh500v_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "hh500v_sdx",
	.fops = &hh500v_fops,
	.mode = 0600,
	.groups = hh500v_groups,
};

static int __init hh500v_sdx_init(void)
{
	struct pci_dev *pdev;
	int rc;

	mutex_init(&g_ctx.lock);
	pdev = pci_get_subsys(HH500V_PCI_VENDOR, HH500V_PCI_DEVICE,
			      HH500V_PCI_SUBVENDOR, HH500V_PCI_SUBDEVICE, NULL);
	if (!pdev) {
		pr_err("hh500v_sdx: SDX55 PCIe device %04x:%04x (%04x:%04x) not found\n",
		       HH500V_PCI_VENDOR, HH500V_PCI_DEVICE,
		       HH500V_PCI_SUBVENDOR, HH500V_PCI_SUBDEVICE);
		return -ENODEV;
	}

	g_ctx.pdev = pdev;
	g_ctx.bar0_start = pci_resource_start(pdev, 0);
	g_ctx.bar0_len = pci_resource_len(pdev, 0);
	g_ctx.bar2_start = pci_resource_start(pdev, 2);
	g_ctx.bar2_len = pci_resource_len(pdev, 2);

	if (g_ctx.bar0_start && g_ctx.bar0_len >= 0x300) {
		g_ctx.bar0 = ioremap(g_ctx.bar0_start,
				     min_t(resource_size_t, g_ctx.bar0_len, 0x1000));
		if (!g_ctx.bar0)
			pr_warn("hh500v_sdx: BAR0 ioremap failed; MMIO snapshot disabled\n");
	}

	rc = misc_register(&hh500v_misc);
	if (rc) {
		if (g_ctx.bar0)
			iounmap(g_ctx.bar0);
		pci_dev_put(pdev);
		g_ctx.pdev = NULL;
		return rc;
	}

	if (m0_lock_on_boot) {
		mutex_lock(&g_ctx.lock);
		hh500v_set_m0_lock_locked(&g_ctx, true);
		mutex_unlock(&g_ctx.lock);
	}

	pr_info("hh500v_sdx: attached to SDX55 %s (BAR0=0x%llx, m0_lock=%u)\n",
		pci_name(pdev), (unsigned long long)g_ctx.bar0_start,
		g_ctx.m0_locked ? 1u : 0u);
	return 0;
}

static void __exit hh500v_sdx_exit(void)
{
	misc_deregister(&hh500v_misc);
	mutex_lock(&g_ctx.lock);
	if (g_ctx.m0_locked)
		hh500v_set_m0_lock_locked(&g_ctx, false);
	if (g_ctx.bar0) {
		iounmap(g_ctx.bar0);
		g_ctx.bar0 = NULL;
	}
	if (g_ctx.pdev) {
		pci_dev_put(g_ctx.pdev);
		g_ctx.pdev = NULL;
	}
	mutex_unlock(&g_ctx.lock);
	pr_info("hh500v_sdx: unloaded cleanly\n");
}

module_init(hh500v_sdx_init);
module_exit(hh500v_sdx_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Christos");
MODULE_DESCRIPTION("TCL LINKHUB HH500V SDX55 PCIe/MHI BAR0 & M0-Lock Companion Driver");
MODULE_VERSION("1.0");