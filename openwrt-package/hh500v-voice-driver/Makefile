include $(TOPDIR)/rules.mk

PKG_NAME:=hh500v-voice-driver
PKG_VERSION:=1
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only
PKG_MAINTAINER:=Christos

include $(INCLUDE_DIR)/package.mk

define Package/hh500v-voice-driver
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=HH500V SDX55 voice settings driver
  DEPENDS:=
endef

define Package/hh500v-voice-driver/description
  Userspace daemon (hh500v-sdx) that keeps a set of modem AT voice settings
  applied on the TCL LINKHUB HH500V (SDX55). It is driven by the UCI config
  hh500v_voice, re-applying the settings on boot and when the modem's voice
  service re-appears. It never writes firmware. Uses only libc.
endef

# The source is not a buildroot-style checkout, so copy this package's ./src
# into PKG_BUILD_DIR and compile the explicit file list by hand. Only the files
# below are compiled: hh500v_voipd.c and tests/ are deliberately excluded.
HH500V_SRCS:= \
	apply.c config.c config_proto.c daemon.c main.c monitor.c \
	sdx_at.c sdx_at_proto.c sdx_board.c sdx_cli_ext.c sdx_mhi.c sdx_mhi_proto.c \
	sdx_qmi.c sdx_qmi_proto.c sdx_qrtr.c sdx_qrtr_qmi.c sdx_qrtr_qmi_proto.c \
	sdx_rf.c sdx_rf_proto.c sdx_sip.c sdx_sip_proto.c

HH500V_CFLAGS:=-O2 -std=c11 -D_GNU_SOURCE -Wall -Wextra

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) $(CURDIR)/src $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CFLAGS) $(HH500V_CFLAGS) $(TARGET_LDFLAGS) \
		-o $(PKG_BUILD_DIR)/hh500v-sdx \
		$(addprefix $(PKG_BUILD_DIR)/src/,$(HH500V_SRCS)) -lm
endef

define Package/hh500v-voice-driver/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/hh500v-sdx $(1)/usr/bin/hh500v-sdx
	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/hh500v-voice.init $(1)/etc/init.d/hh500v-voice
	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_CONF) ./files/hh500v_voice.config $(1)/etc/config/hh500v_voice
endef

define Package/hh500v-voice-driver/conffiles
/etc/config/hh500v_voice
endef

$(eval $(call BuildPackage,hh500v-voice-driver))
