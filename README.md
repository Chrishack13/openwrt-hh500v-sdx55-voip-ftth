# TCL LINKHUB HH500V (GigaCube 5G) — OpenWrt Qualcomm SDX55 RJ11 VoIP Driver & FTTH Conversion

[![OpenWrt](https://img.shields.io/badge/OpenWrt-SNAPSHOT%20Linux%206.18-00B5E2?logo=openwrt&logoColor=white)](#)
[![SoC](https://img.shields.io/badge/SoC-Qualcomm%20IPQ8072A%204x2.2GHz-3253DC)](#)
[![Modem](https://img.shields.io/badge/Baseband-Qualcomm%20SDX55%20%28MHI%20IP__SW0%29-3253DC)](#)
[![VoIP](https://img.shields.io/badge/VoIP-Asterisk%2023.2.2%20PJSIP%20%2B%20RJ11%20FXS-F58220)](#)
[![License](https://img.shields.io/badge/License-GPL--2.0--or--later-green.svg)](LICENSE)

> **Full hardware reverse engineering, custom Linux 6.18 Qualcomm SDX55 MHI/AT/PJSIP voice bridge driver, and 1-for-1 Vodafone Greece FTTH (VLAN 835 + VoIP VLAN 837) router replacement on the TCL LINKHUB HH500V (Vodafone GigaCube 5G).**

---

## Table of Contents

1. [Project Motivation](#1-project-motivation)
2. [The Hardware Mystery (Why the RJ11 Phone Port Was "Dead" on OpenWrt)](#2-the-hardware-mystery-why-the-rj11-phone-port-was-dead-on-openwrt)
3. [System Architecture](#3-system-architecture)
4. [Reverse-Engineering Highlights](#4-reverse-engineering-highlights)
5. [Live Hardware Verification & Benchmarks](#5-live-hardware-verification--benchmarks)
6. [Vodafone Greece FTTH + VoIP Integration](#6-vodafone-greece-ftth--voip-integration)
7. [Production OpenWrt Stack (SQM CAKE, Adblock, DoH, banIP, Telemetry, On/Off VPN)](#7-production-openwrt-stack-sqm-cake-adblock-doh-banip-telemetry-onoff-vpn)
8. [Quick-Start Installation](#8-quick-start-installation)
9. [Repository Layout](#9-repository-layout)
10. [Deep-Dive Technical Docs](#10-deep-dive-technical-docs)

---

## 1. Project Motivation

Most Greek FTTH subscribers receive a locked-down ISP router (here, a **ZTE ZXHN H268Q V7.0** — dual-core, Wi-Fi 5 2×2) connected to an external fiber ONT. Replacing it 1-for-1 with a **TCL LINKHUB HH500V (Vodafone GigaCube 5G)** running **OpenWrt SNAPSHOT (Linux 6.18.68)** unlocks massive hardware headroom:

| Component | ZTE ZXHN H268Q V7.0 (ISP Stock) | TCL LINKHUB HH500V (OpenWrt 6.18) |
| :--- | :--- | :--- |
| **CPU** | Dual-core ISP SoC | **Qualcomm IPQ8072A** (4× ARM Cortex-A53 @ 2.2 GHz) |
| **RAM / Flash** | 256 MB / 128 MB | **1 GB RAM / 512 MB NAND** (dual-slot, ~71 MB overlay) |
| **Wi-Fi** | Wi-Fi 5 (`802.11ac` 2×2) | **Wi-Fi 6 (`802.11ax` AX3600 4×4 MU-MIMO, `ath11k`)** |
| **WAN / LAN** | 1 GbE WAN + 4× 1 GbE LAN | **2.5 GbE WAN (`QCA8081`)** + 1 GbE LAN (`QCA8075`) |
| **RJ11 FXS `Phone` Port** | Native ISP VoIP only | **Historically unsupported on OpenWrt — now 100% WORKING!** |
| **Bufferbloat / Privacy / VPN** | None | **SQM CAKE, 239k-domain Adblock, DoH, banIP, WireGuard** |

Because of physical space and power-outlet constraints, running two routers side-by-side (one solely for the analog landline) was not an option. The goal was unambiguous: **reverse-engineer the HH500V hardware and stock firmware from scratch and build a complete, reboot-persistent OpenWrt driver so the physical RJ11 `Phone` port works natively alongside FTTH.**

---

## 2. The Hardware Mystery (Why the RJ11 Phone Port Was "Dead" on OpenWrt)

On several IPQ807x routers (such as the Arcadyan AW1000), the FXS SLIC chip is wired directly to the IPQ8072A's PCM/TDM pins. **That is NOT the case on the TCL HH500V.**

By dumping and dissecting the untouched stock TCL/Vodafone firmware (`HH500V_VDFGR_V2.0.0B20`, QSDK `spf11.2`, Linux `4.4.60`) from the router's inactive dual-boot NAND partition (`mtd18` → `ubi1_0` FIT kernel + `ubi1_1` SquashFS rootfs), we proved five critical facts:

1. **Zero SLIC pins on `IPQ8072A`:** The stock Device Tree (`AP-HK10-C2`, `machid=8010008`) declares zero PCM/TDM/SLIC nodes, and the stock kernel ships zero SLIC `.ko` modules.
2. **The FXS SLIC is wired exclusively to the internal Qualcomm SDX55 5G modem** (`PCI 17cb:0306` sub `17cb:010c`, `USB 305a:1421`, firmware `MDMVDFE1C2019` / `SDX55.LE.1.2.r1-00018-NBOOT.CP`).
3. **Hidden embedded PJSIP stack inside the SDX55:** Even though Vodafone Greece's stock Web UI commented out VoIP initialization in `voice.lua` (and MBIM reports `Voice class: 'no-voice'`), the SDX55's internal Linux APPS processor runs a **live PJSIP SIP client bound directly to the physical RJ11 FXS SLIC**, controlled via TCL's custom AT commands (`AT+ZVOICETYPE`, `AT+ZCIDMODE`, `AT+ZSIPSRV`, `AT+ZSIPACC`, `AT+ZSIPRULE`) on USB `3-1:1.1` (`/dev/ttyUSB1`).
4. **Why upstream Linux `mhi_pci_generic` blocked the SIP/RTP path:** Mainline Linux matches PCI `17cb:0306` sub `17cb:010c` to `foxconn-sdx55`, which only exposes `QCDM`, `MBIM`, `DUN`, and `IP_HW0`—**omitting `IP_SW0` (channels 46/47 → `mhi_swip0`), `IPCR` (20/21 → `qrtr-mhi`), and `QMI` (14/15)**. Without `IP_SW0`, OpenWrt has no IP path to the SDX55's internal PJSIP stack (`192.168.3.50`).
5. **The SDX55 routing quirk (why Asterisk is the missing link):** Inside the SDX55 Linux OS, `IP_SW0` (`192.168.3.50/24`) has an on-link subnet route to `192.168.3.0/24` **but no default route over `mhi_swip0`** (its default route targets 5G WWAN). Pointing the SDX55 directly at an external ISP SIP server silently drops packets. Pointing the SDX55 at **`192.168.3.1:5060`** (on-link on `mhi_swip0`) and running **Asterisk 23.2.2 PJSIP** on OpenWrt as a local B2BUA bridges the physical RJ11 handset cleanly onto Vodafone Greece's isolated VoIP **VLAN 837**!

---

## 3. System Architecture

```mermaid
flowchart LR
    subgraph Analog["Physical Landline"]
        PHONE["Analog Handset<br/>(DECT / Corded)"]
    end

    subgraph SDX55["Qualcomm SDX55 Baseband (MDMVDFE1C2019)"]
        SLIC["FXS SLIC IC<br/>(Ring / Hook / DTMF / PCM)"]
        PJSIP_M["Embedded PJSIP Stack<br/>IP_SW0: 192.168.3.50:5060"]
        AT_ENG["AT Control Parser<br/>USB 305a:1421 If#1 (/dev/ttyUSB1)"]
        SLIC <--> PJSIP_M
        AT_ENG --> PJSIP_M
    end

    subgraph IPQ["Qualcomm IPQ8072A — OpenWrt Linux 6.18.68"]
        MHI["Patched mhi_pci_generic.ko<br/>qcom-sdx55m -> mhi_swip0<br/>192.168.3.1/24"]
        CTL["hh500v-voip-ctl<br/>(USB option If#1/#2 + AT init)"]
        AST["Asterisk 23.2.2 PJSIP<br/>0.0.0.0:5060<br/>hh500v_fxs <-> vodafone_trunk"]
        DNS["dnsmasq + adblock-fast (239k)<br/>DoH (1.1.1.1 / 8.8.8.8)<br/>/ngn.hol.net/ -> 62.38.86.50"]
        WAN835["wan.835 (PPPoE Dual-Stack)<br/>+ SQM CAKE 292/136 Mbps<br/>+ banIP"]
        WAN837["wan.837 (VoIP VLAN 837)<br/>802.1p Pri 5 + DHCP Opt 121<br/>13 ISP static routes"]
        WIFI["Wi-Fi 6 AX3600 (4x4)<br/>+ 1 GbE LAN"]

        CTL -->|"AT+ZVOICETYPE=0,1<br/>AT+ZSIPSRV / AT+ZSIPACC"| AT_ENG
        MHI <-->|"PCIe MHI Ch 46/47<br/>Raw IPv4 SIP + RTP"| PJSIP_M
        MHI <--> AST
        DNS -.->|"SRV _sip._udp.ngn.hol.net"| AST
        AST <-->|"SIP/RTP"| WAN837
        WIFI <--> WAN835
    end

    subgraph FTTH["Fiber ONT (2.5GbE WAN Port — 1000M Full)"]
        ONT["Optical Network Terminal"]
        ISP_NET["Vodafone GR Internet<br/>IPv4 + IPv6 /56 PD"]
        ISP_SBC["Vodafone VoIP Core SBC<br/>sbcplo3a.ngn.hol.net<br/>10.13.36.134:5060"]
        ONT <--> ISP_NET
        ONT <--> ISP_SBC
    end

    PHONE <-->|"RJ11 Phone Port"| SLIC
    WAN835 <--> ONT
    WAN837 <--> ONT
```

---

## 4. Reverse-Engineering Highlights

Full step-by-step analysis is documented in [`docs/REVERSE_ENGINEERING.md`](docs/REVERSE_ENGINEERING.md). Key breakthroughs:

- **1-Byte ELF PCI Table Patch (No Kernel Cross-Compile Needed!):**
  In OpenWrt's stock `mhi_pci_generic.ko` (`aarch64`, 40,624 bytes), the `struct pci_device_id` entry for `PCI_DEVICE_SUB(0x17cb, 0x0306, 0x17cb, 0x010c)` (`foxconn-sdx55`) sits at file offset `0x840`. Changing a single byte at `0x84c` (`0x0c -> 0xff`) causes `pci_match_id()` to skip `foxconn-sdx55` and fall through to mainline Linux's built-in `qcom-sdx55m` entry—unlocking `mhi0_IP_SW0` (`mhi_swip0`), `mhi0_IPCR` (`qrtr-mhi`), and `mhi0_QMI` (`/dev/wwan0qmi0`) natively! Both the [upstream Linux 6.18 source patch](kernel-patches/999-mhi-pci-generic-hh500v-voice.patch) and reproducible binary patchers ([Python](scripts/patch-mhi-ko.py) & [BusyBox shell](scripts/patch-mhi-ko.sh)) are included.
- **USB `305a:1421` Multi-Interface Discipline:**
  The SDX55 exposes 5 USB interfaces (`1.0` DIAG, `1.1` AT Serial, `1.2` Modem Serial, `1.3` RmNet/QMI, `1.4` ADB). Binding `qmi_wwan` to `1.3` simultaneously with PCIe MHI destabilizes the host, and leaving `option` bound to `1.0`/`1.3`/`1.4` stalls probes. Binding `option` **exclusively** to `3-1:1.1` and `3-1:1.2` (with `ModemManager` disabled) delivers reliable AT control.
- **Confirmed Live TCL/Qualcomm SDX55 AT Voice Command Set:**

| AT Command | Purpose | Verified Live Response |
| :--- | :--- | :--- |
| `AT+ZVOICETYPE=0,1` | Switch RJ11 SLIC from VoLTE (`1,0`) to VoIP (`0,1`) | `OK` (`+ZVOICETYPE: 0,1`) — persists in NVRAM |
| `AT+ZCIDMODE=0` | Caller ID signaling (`0` = FSK, `1` = DTMF) | `OK` (`+ZCIDMODE: 0`) |
| `AT+ZSIPSRV=<p>,<d>,<port>,<ob>,<obp>,<proto>` | Configure SIP proxy/domain/port/outbound/UDP(`0`) | `OK` |
| `AT+ZSIPACC=<op>,<user>,<pass>` | `0`=del, `1`=add, `2`=modify SIP account | `OK` |
| `AT+ZSIPACC?` | Query user, pass & registration flag (`0`/`1`) | `+ZSIPACC:hh500v_fxs  hh500v_fxs_local  1` |
| `AT+ZSIPRULE=<pre>,<suf>` | Dial prefix/suffix rules | `OK` (`+ZSIPRULE:,`) |
| `AT+ZSIPADDR=...` | Legacy MT7628 USB-VLAN IP setter | `ERROR` on SDX55 (`192.168.3.50` is fixed on `IP_SW0`) |

- **Clean SDX55-Only Hardware Reset Without Rebooting OpenWrt:**
  Recovered exact modem GPIO lines (`gpio29` = `modem_reset`, `gpio30` = `modem_power`, `gpio37` = 4V rail) from stock `modem_gpio_manage`, enabling isolated baseband resets without losing router SSH.

---

## 5. Live Hardware Verification & Benchmarks

### 5.1 End-to-End RJ11 FXS <-> SDX55 <-> MHI <-> Asterisk Proof (Cold-Boot Verified)

Captured automatically after a clean cold reboot with zero manual steps:

```text
=== 1. MHI Data Link (mhi_swip0 <-> SDX55 192.168.3.50) ===
5: mhi_swip0: <POINTOPOINT,NOARP,UP,LOWER_UP> mtu 16384 qdisc fq_codel state UP qlen 1000
    inet 192.168.3.1/24 brd 192.168.3.255 scope global mhi_swip0
SDX55 MHI Link: UP (192.168.3.50 reachable, RTT 2.1–8.8 ms, 0% loss)

=== 2. SDX55 AT Voice/SIP Status ===
ZVOICETYPE:   +ZVOICETYPE: 0,1  OK
ZSIPSRV:      +ZSIPSRV:192.168.3.1,192.168.3.1,5060,192.168.3.1,5060,0  OK
ZSIPACC:      +ZSIPACC:hh500v_fxs  hh500v_fxs_local  1  OK

=== 3. Asterisk 23.2.2 PJSIP Endpoint ===
 Endpoint:  hh500v_fxs                                           Not in use    0 of inf
      Contact:  hh500v_fxs/sip:hh500v_fxs@192.168.3.50:5060 a506c6fbb9 Avail    6.756 ms
```

**Physical Analog Handset Test (`*43` Echo Test):**
Plugging an analog handset into the HH500V RJ11 `Phone` port yields crisp dial tone, decodes DTMF `*43`, plays Asterisk's `"Hello World"` prompt (`gsm -> alaw` transcoded), and loops crystal-clear real-time two-way voice audio across `Handset <-> SLIC <-> SDX55 PJSIP <-> PCIe MHI IP_SW0 <-> OpenWrt Asterisk`!

### 5.2 Live Vodafone Greece Core SBC SIP Probe (VLAN 837)

```text
$ nslookup -type=SRV _sip._udp.ngn.hol.net 62.38.86.50
_sip._udp.ngn.hol.net  service = 10 50 5060 sbcplo3a.ngn.hol.net   -> 10.13.36.134
_sip._udp.ngn.hol.net  service = 20 50 5060 sbcmto3b.ngn.hol.net   -> 10.14.35.135

$ ip route get 10.13.36.134
10.13.36.134 via 10.221.160.1 dev wan.837 src 10.221.xxx.xxx

$ # Live SIP OPTIONS over wan.837 -> 10.13.36.134:5060
SIP/2.0 501 Not Implemented
To: <sip:ngn.hol.net>;tag=aprqngfrt-b58ios2000020
```

### 5.3 Live FTTH Speed & Wi-Fi 6 Performance

- **ONT <-> HH500V (2.5GbE WAN):** `1000 Mbps Full Duplex`
- **FTTH PPPoE Dual-Stack (`wan.835`):** Live public IPv4 + full **IPv6 `/56` Prefix Delegation**
- **Observed Wi-Fi Link Rates:**
  - Wi-Fi 5 client (2×2 80 MHz): **`866.7 MBit/s`** (`VHT-MCS 9`, `-52 dBm`) — saturates the entire 300 Mbps fiber line wirelessly!
  - Wi-Fi 6 client (2×2 80 MHz): **`1020.6 MBit/s`** (`HE-MCS 10`, `-44 dBm`)

![Vodafone FTTH Speedtest over HH500V Wi-Fi before SQM CAKE](docs/assets/speedtest-wifi5-baseline.png)

*Baseline Wi-Fi speedtest over HH500V (`307.48 Mbps Down / 143.32 Mbps Up / 7 ms idle ping`) — notice the `120 ms` download / `38 ms` upload loaded ping (bufferbloat) that motivated enabling **SQM CAKE (`292 / 136 Mbps`, overhead `44`, `dual-dsthost` / `dual-srchost`)**.*

---

## 6. Vodafone Greece FTTH + VoIP Integration

Detailed reference in [`docs/VODAFONE_GR_FTTH_VOIP.md`](docs/VODAFONE_GR_FTTH_VOIP.md):

| Service | VLAN | 802.1p Priority | Protocol | Key Details |
| :--- | :---: | :---: | :--- | :--- |
| **Internet (`wan`)** | `835` | `0` | PPPoE Dual-Stack | `guest@adsl.gr` / `guest`, MTU `1492`, IPv6 `/56` PD |
| **VoIP (`voip_wan`)** | `837` | `5` | DHCP (`defaultroute=0`, `peerdns=0`) | DHCP Option `121` auto-pushes 13 ISP VoIP routes; private DNS `62.38.86.50` / `62.38.86.40` |

**DNS Rebind Pitfall Solved:** OpenWrt's `dnsmasq` enables `rebind_protection=1` by default, silently dropping RFC1918 answers (`10.13.36.134`) for `sbcplo3a.ngn.hol.net`. Adding both UCI split-DNS (`/ngn.hol.net/62.38.86.50`) **and** `rebind_domain='ngn.hol.net'` allows Vodafone VoIP DNS to coexist cleanly with encrypted DoH (`https-dns-proxy`) and `adblock-fast`.

Once you request your SIP password from Vodafone Greece (`13830`, under the Greek EETT terminal-equipment freedom regulation), activate your landline with **one command**:

```sh
hh500v-voip-ctl set-vodafone '<SIP_PASSWORD>' 'sbcplo3a.ngn.hol.net' '<YOUR_LANDLINE_NUMBER>'
```

---

## 7. Production OpenWrt Stack (SQM CAKE, Adblock, DoH, banIP, Telemetry, On/Off VPN)

All services verified running concurrently with **46.5 MB free flash** and **571 MB free RAM** (see [`docs/OPENWRT_HARDENING_AND_PLUGINS.md`](docs/OPENWRT_HARDENING_AND_PLUGINS.md)):

- **Ad Blocking (`adblock-fast`):** Hagezi Pro list — **239,320 domains blocked** via `dnsmasq.servers` (verified `NXDOMAIN` on ad domains while keeping `ngn.hol.net` intact).
- **Encrypted DNS (`https-dns-proxy`):** Cloudflare & Google DNS-over-HTTPS with forced LAN port 53/853 interception.
- **Anti-Bufferbloat (`sqm-scripts` + `kmod-sched-cake`):** `piece_of_cake.qos` on `pppoe-wan` (`292 / 136 Mbps`, `overhead 44`, `nat dual-dsthost ingress` / `nat dual-srchost`).
- **Multi-Core IRQ Scaling (`irqbalance`):** Spreads Wi-Fi 6 + Ethernet + PPPoE interrupts across all 4 IPQ8072A cores.
- **Threat Firewall (`banIP 2.0`):** Automated `nftables` blocking on `pppoe-wan` (`wan` + `wan_6` only, isolated from `voip_wan`) using `firehol1`, `threat`, `debl`, `turris`, `cinsscore`.
- **Observability (`luci-app-statistics` + `nlbwmon`):** Live graphs for all **12 hardware thermal sensors** (4 CPU cores, NSS, Wi-Fi radios), CPU, RAM, Conntrack, Wi-Fi bitrates/SNR, Interface throughput, ICMP latency, plus per-client GB traffic accounting.
- **On/Off Free VPN Ready (`WireGuard` + `pbr`):** `kmod-wireguard`, `luci-proto-wireguard`, `pbr`, and pre-wired `vpn` firewall zone ready for 1-click LuCI import & Start/Stop of a free Proton VPN / Cloudflare WARP WireGuard `.conf`.

---

## 8. Quick-Start Installation

> **Warning:** Targets **TCL LINKHUB HH500V (`qualcommax/ipq807x`, OpenWrt SNAPSHOT Linux 6.18+)** using `apk`. Always back up `/lib/modules/$(uname -r)/mhi_pci_generic.ko` first and avoid blind `apk upgrade` on `kmod-mhi-pci-generic`.

1. **Install VoIP kernel modules & Asterisk 23 PJSIP:**
   ```sh
   apk update
   apk add kmod-mhi-net kmod-qrtr-mhi kmod-usb-serial-option socat qmi-utils \
     asterisk asterisk-pjsip asterisk-res-pjproject asterisk-res-rtp-asterisk \
     asterisk-res-sorcery asterisk-res-timing-pthread asterisk-res-clioriginate \
     asterisk-codec-alaw asterisk-codec-ulaw asterisk-codec-a-mu asterisk-codec-gsm \
     asterisk-codec-g722 asterisk-bridge-simple asterisk-bridge-native-rtp \
     asterisk-bridge-builtin-features asterisk-format-pcm asterisk-format-gsm \
     asterisk-sounds asterisk-app-verbose asterisk-func-channel
   ```
2. **Apply the MHI PCI driver patch (either rebuild kernel with `kernel-patches/999-mhi-pci-generic-hh500v-voice.patch` OR run the 1-byte ELF patcher directly on stock `mhi_pci_generic.ko`):**
   ```sh
   cp /lib/modules/$(uname -r)/mhi_pci_generic.ko /root/mhi_pci_generic.ko.orig
   sh scripts/patch-mhi-ko.sh /root/mhi_pci_generic.ko.orig /lib/modules/$(uname -r)/mhi_pci_generic.ko
   /etc/init.d/modemmanager disable
   ```
3. **Install the HH500V VoIP driver, Asterisk configs & FTTH/VLAN 837 stack:**
   - Copy [`scripts/hh500v-voip-ctl`](scripts/hh500v-voip-ctl) -> `/usr/sbin/hh500v-voip-ctl` (`chmod +x`)
   - Copy [`scripts/hh500v-voip.init`](scripts/hh500v-voip.init) -> `/etc/init.d/hh500v-voip` (`chmod +x && /etc/init.d/hh500v-voip enable`)
   - Copy [`configs/asterisk/*`](configs/asterisk/) -> `/etc/asterisk/` (`chown -R asterisk:asterisk /etc/asterisk`)
   - Enable Asterisk (`uci set asterisk.general.enabled='1' && uci commit asterisk && /etc/init.d/asterisk enable`)
   - Apply sanitized templates in [`configs/openwrt/`](configs/openwrt/) (or run [`configs/openwrt/install-stack.sh`](configs/openwrt/install-stack.sh) for SQM + Adblock + DoH + banIP + Telemetry + WireGuard)
4. **Reboot & test your physical RJ11 handset:**
   ```sh
   reboot
   # After reboot:
   hh500v-voip-ctl status
   # Plug analog phone into RJ11 Phone port -> dial *43 for live Echo Test!
   # Or ring the handset from SSH:
   hh500v-voip-ctl ring
   ```

---

## 9. Repository Layout

```text
.
├── README.md                                     # Project overview, architecture & verified results
├── LICENSE                                       # GPL-2.0-or-later
├── docs/
│   ├── ARCHITECTURE_BAREMETAL.md                 # Bare-metal Layers 0-3 SDX55 driver & passive jamming detector
│   ├── BOARD_HARDWARE_MAP.md                     # Complete IPQ8072A + SDX55 motherboard map (GPIOs, IOMEM, NAND, 41 thermals)
│   ├── DRIVER.md                                 # hh500v-sdx userspace driver & CLI reference
│   ├── FXS_FINDINGS.md                           # SDX55 FXS SLIC hardware capabilities & limits
│   ├── RING_BUG_INVESTIGATION.md                 # Forensic audit of Osio OSW-4710B 2nd-call ring behavior
│   ├── REVERSE_ENGINEERING.md                    # Complete NAND/DTB/MHI/USB/AT/PJSIP RE report
│   ├── VODAFONE_GR_FTTH_VOIP.md                  # Vodafone Greece FTTH VLAN 835/837 & SBC DNS guide
│   ├── OPENWRT_HARDENING_AND_PLUGINS.md          # SQM CAKE, Adblock, DoH, banIP, Telemetry, WireGuard
│   └── assets/
│       └── speedtest-wifi5-baseline.png          # Live Wi-Fi baseline speedtest (307/143 Mbps)
├── kernel-patches/
│   ├── 999-mhi-pci-generic-hh500v-voice.patch    # Linux 6.18 MHI profile for HH500V SDX55
│   └── 998-usb-serial-option-hh500v-305a.patch   # Linux 6.18 USB option driver patch (305a:1421)
├── scripts/
│   ├── patch-mhi-ko.py                           # Reproducible 1-byte ELF patcher (Python 3)
│   ├── patch-mhi-ko.sh                           # Zero-dependency BusyBox/OpenWrt shell patcher
│   ├── hh500v-voip-ctl                           # Live SDX55 AT + MHI + Asterisk control CLI
│   ├── hh500v-voip-diag                          # Passive redacted SIP history capture helper
│   ├── hh500v-voip-watchdog                      # Periodic VoIP/MHI health watchdog
│   └── hh500v-voip.init                          # OpenWrt init.d auto-boot service
├── configs/
│   ├── asterisk/                                 # Production Asterisk 23.2.2 PJSIP + dialplan configs
│   └── openwrt/                                  # Sanitized UCI templates & full-stack installer
└── openwrt-package/
    ├── hh500v-voice-driver/                      # Standalone OpenWrt C11 userspace bare-metal driver v2.1
    └── kmod-hh500v-sdx/                          # Linux 6.18 IPQ8072A companion kernel module (/dev/hh500v_sdx)
```

---

## 10. Deep-Dive Technical Docs

- **[Complete Motherboard Hardware Map (IPQ8072A + SDX55)](docs/BOARD_HARDWARE_MAP.md)** — Live-verified physical memory map, 98 GPIOs across 3 controllers (`TLMM`, `SPMI PMIC`, `AW9523B` LEDs), 17 PMIC voltage rails, 23 NAND MTD partitions, MDIO PHYs (`QCA8081` 2.5G / `QCA8075` 1G), IRQ distribution, and 41 thermal sensors.
- **[Bare-Metal SDX55 Host Driver Architecture (Layers 0–3)](docs/ARCHITECTURE_BAREMETAL.md)** — Zero-dependency static C11 (`~152 KB`) driver inspecting PCIe Gen3 BAR0/MHI v1.0 rings, raw 7-byte QMI-over-`AF_QIPCRTR` (Node 2 APSS `QMI_CSD v2.0` + Node 3 MPSS), passive 4G/5G RF + MIMO RX chains + 29-sensor silicon thermal telemetry (works with no SIM), and real-time EWMA/Z-Score/CUSUM passive jamming detection (`hh500v-sdx hw|probe|rf|rf-watch|thermal`).
- **[`hh500v-sdx` Driver & CLI Reference](docs/DRIVER.md)** — UCI configuration, CLI options (`--json`), and OpenWrt SDK packaging.
- **[2nd-Call Ring Investigation (`Osio OSW-4710B`)](docs/RING_BUG_INVESTIGATION.md)** — Forensic analysis of missed-call LCD/ring state and non-intrusive diagnostic workflow (`hh500v-voip-diag`).
- **[Hardware & Firmware Reverse Engineering Report](docs/REVERSE_ENGINEERING.md)** — NAND `mtd18` SquashFS/FIT extraction, `AP-HK10-C2` DTB analysis, `mhi_pci_generic.ko` ELF relocation math, USB `305a:1421` pitfalls, SDX55 PJSIP discovery, and GPIO reset control.
- **[Vodafone Greece FTTH & VoIP Technical Guide](docs/VODAFONE_GR_FTTH_VOIP.md)** — VLAN 835 PPPoE Dual-Stack, VLAN 837 Priority 5 DHCP Option 121 routes, private `ngn.hol.net` DNS & rebind protection fix, SBC SRV discovery, and EETT SIP credentials workflow.
- **[OpenWrt Hardening, SQM CAKE & Plugin Stack](docs/OPENWRT_HARDENING_AND_PLUGINS.md)** — Bufferbloat tuning, Hagezi Pro ad blocking, DoH coexistence with ISP VoIP DNS, WAN-only `banIP`, 12-sensor `collectd` telemetry, and free WireGuard On/Off VPN.

---

### Disclaimer & Privacy
All firmware analysis was performed on user-owned hardware. No proprietary TCL, Qualcomm, or Vodafone firmware binaries or private credentials are included in this repository. All IP addresses, MACs, phone numbers, SSIDs, and credentials in configuration templates are sanitized placeholders.