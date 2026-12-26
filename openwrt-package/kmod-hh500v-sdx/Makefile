include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=kmod-hh500v-sdx
PKG_VERSION:=1.0
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only
PKG_MAINTAINER:=Christos

include $(INCLUDE_DIR)/package.mk

define KernelPackage/hh500v-sdx
  SUBMENU:=Other modules
  TITLE:=HH500V SDX55 PCIe/MHI BAR0, PM M0-Lock & Board Companion Driver
  DEPENDS:=@TARGET_qualcommax_ipq807x +kmod-mhi-bus +kmod-mhi-pci-generic
  FILES:=$(PKG_BUILD_DIR)/hh500v_sdx.ko
  AUTOLOAD:=$(call AutoProbe,hh500v_sdx)
endef

define KernelPackage/hh500v-sdx/description
  Kernel-space companion driver for the Qualcomm SDX55 baseband on the
  TCL LINKHUB HH500V (IPQ8072A, Linux 6.18+). Provides /dev/hh500v_sdx
  ioctl and sysfs interfaces for direct PCIe BAR0 MHI register snapshots,
  reference-counted PCIe M0/D0 runtime PM pinning (eliminating M3 wakeup
  jitter on mhi_swip0 SIP/RTP), kernel netdev telemetry, and opt-in
  hardware-guarded modem GPIO reset control.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(KERNEL_MAKE) M="$(PKG_BUILD_DIR)" modules
endef

$(eval $(call KernelPackage,hh500v-sdx))