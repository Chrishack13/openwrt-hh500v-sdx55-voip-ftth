# OpenWrt Production Hardening, SQM CAKE & Plugin Stack

Running OpenWrt on the **TCL LINKHUB HH500V (`IPQ8072A` 4× 2.2 GHz, 1 GB RAM, ~71 MB UBI overlay)** leaves ample headroom (~46.5 MB free flash, ~571 MB free RAM after installing Asterisk + all plugins below).

---

## 1. Anti-Bufferbloat: SQM QoS (`CAKE`)

Baseline Wi-Fi speedtests on the 300/150 Mbps Vodafone FTTH line measured:
- **Throughput:** `307.48 Mbps Down / 143.32 Mbps Up`
- **Idle Ping:** `7 ms`
- **Loaded Ping (Bufferbloat):** `120 ms` download / `38 ms` upload

Enabling **CAKE (`piece_of_cake.qos`)** on `pppoe-wan` (with `flow_offloading=0` so CAKE inspects all packets):
- **Download:** `310000` kbit
- **Upload:** `142000` kbit
- **Link Layer Adaptation:** `ethernet`, `overhead='44'` (Ethernet + 802.1Q VLAN 835 + PPPoE + GPON)
- **Per-Host Fairness:** `iqdisc_opts='nat dual-dsthost ingress'`, `eqdisc_opts='nat dual-srchost'`
- **Result (2026-12-23, over Wi-Fi 5):** ~285 Mbps down / ~139 Mbps up with average loaded ping mostly 7-28 ms. With SQM disabled: ~317 / 138-153 Mbps, but loaded download ping rose to 107-265 ms.

---

## 2. Network-Wide Ad Blocking + Encrypted DNS (Coexisting with VoIP)

- **`https-dns-proxy`** (Cloudflare `1.1.1.1` DoH on `127.0.0.1:5053` + Google `8.8.8.8` DoH on `127.0.0.1:5054`):
  - Enforces `force_dns='1'` on LAN ports `53` & `853` so smart TVs/IoT/mobile apps cannot bypass router DNS.
  - Preserves UCI split-DNS rules `/ngn.hol.net/62.38.86.50` & `62.38.86.40` so Vodafone VoIP resolves privately over `wan.837`.
- **`adblock-fast`** (`Hagezi - Pro` blocklist):
  - Blocks **239,320 ad, tracker & malware domains** cleanly via `dnsmasq.servers` with compressed cache in `/tmp`.
  - Sets `force_dns='0'` (delegated to `https-dns-proxy` to avoid duplicate nftables redirect rules).
  - Installs GNU `grep`, `sed`, and `coreutils-sort` for fast sorting with zero warnings.

---

## 3. Firewall Threat Protection (`banIP 2.0`)

- Bound **strictly** to `pppoe-wan` (`ban_ifv4='wan'`, `ban_ifv6='wan_6'`, `ban_autodetect='0'`) so Vodafone's private VoIP VLAN 837 (`voip_wan`) and MHI bridge (`mhi_swip0`) are never filtered.
- Active feeds: `firehol1`, `threat`, `debl`, `turris`, `cinsscore` (IPv4 + IPv6 enabled in `nftables`).

---

## 4. Multi-Core Scaling & Hardware Telemetry

- **`irqbalance`**: Enabled across all 4 Cortex-A53 cores to balance `ath11k` Wi-Fi 6, PPE Ethernet, and PPPoE interrupts.
- **`nlbwmon`**: Live per-client bandwidth usage database accessible at *Services -> Bandwidth Monitor*.
- **`luci-app-statistics` (`collectd`)**: Enabled for:
  - **All 12 HH500V hardware thermal sensors** (`cpu0..3-thermal`, `cluster-thermal`, `nss-top/0/1-thermal`, `wcss-phya0/1`, `wcss-phyb0/1`)
  - CPU, Memory, Load, Conntrack
  - Wi-Fi 6 radio SNR/bitrates (`phy0-ap0`, `phy1-ap0`)
  - Interface throughput (`br-lan`, `pppoe-wan`, `phy0-ap0`, `phy1-ap0`, `wan.837`)
  - Continuous ICMP ping graphs (`1.1.1.1`, `8.8.8.8`)

---

## 5. Free On/Off VPN (`WireGuard` + `pbr`)

Pre-installed `kmod-wireguard`, `wireguard-tools`, `luci-proto-wireguard`, `pbr`, `luci-app-pbr`, and a dedicated firewall zone **`vpn`** (`masq=1`, `mtu_fix=1`, `lan -> vpn` forwarding).

To enable a free unlimited On/Off VPN (e.g., **Proton VPN Free**):
1. Download a Router WireGuard `.conf` from your free Proton VPN account.
2. In LuCI -> **Network -> Interfaces -> Add new interface**: Protocol `WireGuard VPN` -> **Load configuration** -> drop in the `.conf`.
3. Under **Firewall Settings**, select the pre-configured **`vpn`** zone -> **Save & Apply**.
4. Toggle VPN anytime via **Start / Stop** on the interface, or route individual LAN devices via **Services -> Policy Routing (`pbr`)** without touching VoIP.

---

## 6. Important OpenWrt SNAPSHOT Maintenance Warning

Because this setup runs on an OpenWrt **SNAPSHOT** kernel (`6.18.68`) with a patched `/lib/modules/6.18.68/mhi_pci_generic.ko`:
1. **Never run blind `apk upgrade` on `kmod-mhi-pci-generic`** (or re-run `scripts/patch-mhi-ko.sh` immediately afterward).
2. Install any additional `kmod-*` packages shortly after flashing, before the upstream SNAPSHOT kernel hash advances.

---

## 7. Tuning Notes (2026-12-23)

- **UI:** `luci-theme-footstrap` from the official feed is the active LuCI theme. Revert with `uci set luci.main.mediaurlbase='/luci-static/bootstrap'; uci commit luci`.
- **2.4 GHz:** channel fixed to `11` (auto had picked `13`, which some clients cannot see).
- **Packet steering:** tested, no measurable gain at 300 Mbps, left at default.
- **LAN port behind a powerline adapter:** negotiates 100 Mbps because the adapter only advertises 10/100. This is a hardware limit, not a router setting.
- **banIP and port scans:** `ban_logterm` includes `Exit before auth from`, so a bare TCP probe of port 22 from a LAN host adds that host to the local blocklist.
