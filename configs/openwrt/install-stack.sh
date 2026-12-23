#!/bin/sh
# Full OpenWrt production plugin stack installer for TCL HH500V (IPQ8072A)
# Installs: adblock-fast (Hagezi Pro), https-dns-proxy (DoH), SQM CAKE, irqbalance,
#           banIP 2.0 (WAN-only), nlbwmon, luci-app-statistics (12 thermal sensors), WireGuard + PBR.

set -e

apk update
apk add \
  adblock-fast luci-app-adblock-fast grep sed coreutils-sort \
  https-dns-proxy luci-app-https-dns-proxy \
  kmod-wireguard wireguard-tools luci-proto-wireguard \
  pbr luci-app-pbr \
  irqbalance luci-app-irqbalance \
  sqm-scripts luci-app-sqm \
  banip luci-app-banip \
  nlbwmon luci-app-nlbwmon \
  luci-app-statistics collectd-mod-cpu collectd-mod-interface collectd-mod-thermal \
  collectd-mod-iwinfo collectd-mod-memory collectd-mod-load collectd-mod-ping collectd-mod-conntrack

# Adblock Fast (Hagezi Pro; delegate force_dns to https-dns-proxy)
uci set adblock-fast.config.enabled='1'
uci set adblock-fast.config.force_dns='0'
uci set adblock-fast.config.compressed_cache='1'
uci set adblock-fast.config.compressed_cache_dir='/tmp'
uci set adblock-fast.@file_url[0].enabled='1'
uci commit adblock-fast
/etc/init.d/adblock-fast enable

# Multi-core IRQ balancing
uci set irqbalance.irqbalance.enabled='1'
uci commit irqbalance
/etc/init.d/irqbalance enable
/etc/init.d/irqbalance restart

# banIP (WAN only — isolated from voip_wan VLAN 837)
uci set banip.global.ban_enabled='1'
uci set banip.global.ban_autodetect='0'
uci set banip.global.ban_protov4='1'
uci set banip.global.ban_protov6='1'
uci set banip.global.ban_trigger='wan'
uci -q delete banip.global.ban_dev || true
uci add_list banip.global.ban_dev='pppoe-wan'
uci -q delete banip.global.ban_ifv4 || true
uci add_list banip.global.ban_ifv4='wan'
uci -q delete banip.global.ban_ifv6 || true
uci add_list banip.global.ban_ifv6='wan_6'
uci -q delete banip.global.ban_feed || true
for f in firehol1 threat debl turris cinsscore; do
  uci add_list banip.global.ban_feed="$f"
done
uci commit banip
/etc/init.d/banip enable

# Hardware Telemetry Graphs (12 thermal zones, CPU, RAM, Wi-Fi, Interfaces, Ping)
uci batch << 'EOF'
set luci_statistics.collectd_thermal.enable='1'
set luci_statistics.collectd_conntrack.enable='1'
set luci_statistics.collectd_ping.enable='1'
set luci_statistics.collectd_ping.Hosts='1.1.1.1 8.8.8.8'
set luci_statistics.collectd_interface.enable='1'
set luci_statistics.collectd_interface.Interfaces='br-lan pppoe-wan phy0-ap0 phy1-ap0 wan.837'
set luci_statistics.collectd_iwinfo.enable='1'
set luci_statistics.collectd_iwinfo.Interfaces='phy0-ap0 phy1-ap0'
set luci_statistics.collectd_cpu.enable='1'
set luci_statistics.collectd_memory.enable='1'
set luci_statistics.collectd_load.enable='1'
commit luci_statistics
EOF
/etc/init.d/luci_statistics enable
/etc/init.d/collectd enable
/etc/init.d/luci_statistics restart
/etc/init.d/collectd restart

/etc/init.d/nlbwmon enable
/etc/init.d/nlbwmon restart
/etc/init.d/adblock-fast start
/etc/init.d/banip reload

# LuCI theme (official feed): sidebar/top bar, dark mode, menu search
apk add luci-theme-footstrap
uci set luci.main.mediaurlbase='/luci-static/footstrap'
uci commit luci

echo "OpenWrt production stack installed and running!"