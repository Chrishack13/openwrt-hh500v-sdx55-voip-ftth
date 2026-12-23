include $(TOPDIR)/rules.mk

PKG_NAME:=hh500v-voice-driver
PKG_VERSION:=1.0.0
PKG_RELEASE:=1

include $(INCLUDE_DIR)/package.mk

define Package/hh500v-voice-driver
  SECTION:=net
  CATEGORY:=Network
  SUBMENU:=Telephony
  TITLE:=TCL LINKHUB HH500V SDX55 SLIC/SIP Voice Bridge
  DEPENDS:=+kmod-mhi-net +kmod-qrtr-mhi +kmod-usb-serial-option +kmod-nf-nathelper-sip +qmi-utils
endef

define Package/hh500v-voice-driver/description
  Userspace daemon and OpenWrt integration for bridging the TCL LINKHUB HH500V
  SDX55 internal SLIC/SIP telephony engine (via MHI IP_SW0 / mhi_swip0 + AT)
  to a dedicated FTTH VoIP VLAN (e.g., Vodafone Greece VLAN 837).
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) \
		-Wall -Wextra -O2 \
		-o $(PKG_BUILD_DIR)/hh500v_voipd \
		$(PKG_BUILD_DIR)/hh500v_voipd.c
endef

define Package/hh500v-voice-driver/install
	$(INSTALL_DIR) $(1)/usr/sbin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/hh500v_voipd $(1)/usr/sbin/hh500v_voipd
	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/hh500v-voip.init $(1)/etc/init.d/hh500v-voip
	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_CONF) ./files/hh500v-voip.config $(1)/etc/config/hh500v_voip
endef

$(eval $(call BuildPackage,hh500v-voice-driver))