# Hardware & Firmware Reverse-Engineering Report — TCL LINKHUB HH500V (SDX55 RJ11 FXS)

This document details the full empirical reverse-engineering path that transformed the TCL LINKHUB HH500V's "unsupported" RJ11 `Phone` port into a live, reboot-persistent OpenWrt Linux 6.18 FXS voice endpoint.

---

## 1. Platform Inventory

- **Device:** TCL LINKHUB HH500V (Vodafone GigaCube 5G)
- **Host SoC:** Qualcomm IPQ8072A (4× ARM Cortex-A53 @ 2.2 GHz, `aarch64_cortex-a53`)
- **OpenWrt Target:** `qualcommax/ipq807x`, OpenWrt SNAPSHOT `r39497-c943fbc8b7`, Linux `6.18.68`
- **Dual-Boot NAND Layout:**
  - `mtd20` (`rootfs_1`) — Active OpenWrt rootfs/overlay
  - `mtd18` (`rootfs`) — Untouched stock TCL/Vodafone QSDK firmware (`HH500V_VDFGR_V2.0.0B20`, QSDK `spf11.2 CS`, Linux `4.4.60`)
- **Internal 5G Baseband:** Qualcomm SDX55 (`SDX55.LE.1.2.r1-00018-NBOOT.CP`, TCL revision `MDMVDFE1C2019`)
  - **PCIe Endpoint (`0000:01:00.0`):** Vendor `0x17cb`, Device `0x0306`, Subvendor `0x17cb`, Subdevice `0x010c`
  - **USB Endpoint (`3-1`, High-Speed 480 Mbps):** Vendor `0x305a` (GosunCn/TCL), Product `0x1421` (`QCOM SDXPRAIRIE-MTP`)

---

## 2. Step 1 — Proving Where the SLIC IC Lives (Stock NAND `mtd18` Extraction)

Instead of guessing whether the IPQ8072A had PCM/TDM pins connected to an FXS SLIC (as on the Arcadyan AW1000), we attached the inactive stock NAND partition (`mtd18`) read-only via UBI (`ubiattach -m 18`), dumped `ubi1_0` (FIT kernel, 6.2 MB) and `ubi1_1` (SquashFS v4 rootfs, 29.2 MB), and detached `ubi1` cleanly.

### Findings from Stock Kernel & Device Tree
- Extracted and decompressed `stock_vmlinux.bin` (9.26 MB, Linux `4.4.60`) and all 24 embedded FIT DTBs.
- Matched HH500V's board DTB (`AP-HK10-C2`, `machid=8010008`):
  - **Zero** `pcm`, `tdm`, `slic`, `si3217x`, `le9641`, or `zarlink` nodes anywhere in the DTB.
  - **Zero** SLIC/FXS `.ko` modules under `/lib/modules/4.4.60/`.
- **Conclusion #1:** The IPQ8072A host CPU has **no direct electrical path** to the RJ11 FXS SLIC IC. The SLIC is wired exclusively to the **Qualcomm SDX55 baseband SoC**.

### Findings from Stock RootFS Lua/C Telephony Stack
Dissecting the stock rootfs revealed the exact inter-processor VoIP architecture:
- `usr/lib/lua/atcmd.so`: Opens `/dev/ttyUSB1` directly (`echo -e "%s\r\n" > /dev/ttyUSB1`).
- `usr/share/telephony/model/voice.lua` & `reference-ril.lua`:
  - Controls the SDX55 SLIC/SIP stack entirely over AT commands on `/dev/ttyUSB1`:
    - `AT+ZVOICETYPE=<volte_en>,<voip_en>`
    - `AT+ZCIDMODE=<mode>`
    - `AT+ZSIPSRV=<proxy>,<domain>,<port>,<outbound>,<ob_port>,<transtype>`
    - `AT+ZSIPACC=<op>,<user>,<pwd>` (`0`=del, `1`=add, `2`=modify) & `AT+ZSIPACC?`
    - `AT+ZSIPRULE=<pre>,<suf>`
  - Notably, in Vodafone Greece's stock `voice.lua` (lines 348–384), the VoIP initialization block was commented out—and `mbimcli --query-device-caps` reports `Voice class: 'no-voice'`—creating the illusion that VoIP was stripped from the modem firmware. Live testing later proved the SDX55's internal VoIP/PJSIP stack is **100% active**.
- `usr/share/netmgr/apps/modem.include`:
  ```sh
  # modem nat
  ifconfig rmnet_mhi_sw0 up
  ip route add 192.168.3.50 dev rmnet_mhi_sw0
  iptables -I FORWARD -i rmnet_mhi_sw0 -j zone_wan_dest_ACCEPT
  ```
- `stock_vmlinux.bin` strings confirmed `rmnet_mhi_sw0` maps to MHI software IP channel **`IP_SW0` (channels 46/47)**, which mainline Linux `mhi_net` exposes as **`mhi_swip0`**.

---

## 3. Step 2 — Unlocking MHI `IP_SW0` via a 1-Byte ELF Patch

### The Upstream Linux Mismatch
In Linux `6.18` (`drivers/bus/mhi/host/pci_generic.c`), the HH500V's PCI ID (`17cb:0306`, subsystem `17cb:010c`) is matched first by `mhi_foxconn_sdx55_info` (`"foxconn-sdx55"`), which defines only:
- `QCDM` (4/5), `MBIM` (12/13), `DUN` (32/33), `IP_HW0` (100/101)

It **omits**:
- `QMI` (14/15 -> `/dev/wwan0qmi0`)
- `IPCR` (20/21 -> `qcom_mhi_qrtr`)
- **`IP_SW0` (46/47 -> `mhi_swip0`)** — the exact data plane carrying IPv4 SIP & RTP to the SDX55!

Meanwhile, right below it in the exact same `mhi_pci_generic.ko` driver, Linux mainline already ships `mhi_qcom_sdx55_info` (`"qcom-sdx55m"`) matched by wildcard `PCI_DEVICE(0x17cb, 0x0306)`, with identical BAR/DMA/MRU/wake settings and all 14 MHI channels including `IP_SW0`, `IPCR`, and `QMI`!

### The 1-Byte Binary Patch Math (`aarch64`)
Inspecting `/lib/modules/6.18.68/mhi_pci_generic.ko` (40,624 bytes, MD5 `dec6a207f89b7db2f913231ae66230c6`):

```text
Offset 0x840 (struct pci_device_id, 32 bytes LE64):
  cb 17 00 00   vendor    = 0x000017cb (PCI_VENDOR_ID_QCOM)
  06 03 00 00   device    = 0x00000306 (SDX55)
  cb 17 00 00   subvendor = 0x000017cb
  0c 01 00 00   subdevice = 0x0000010c  <-- patch byte 0x84c: 0x0c -> 0xff (0x01ff)
  00 00 00 00   class     = 0
  00 00 00 00   class_mask= 0
  00 00 00 00 00 00 00 00  driver_data (R_AARCH64_ABS64 -> mhi_foxconn_sdx55_info)
```

Changing byte `0x84c` from `0x0c` to `0xff` causes `pci_match_id()` to miss the `foxconn-sdx55` entry and fall straight through to `qcom-sdx55m` (resulting MD5 `2a8c20b49009f99fe2594e4318349eeb`).

### Live Result on Boot
```text
[   11.194898] mhi-pci-generic 0000:01:00.0: MHI PCI device found: qcom-sdx55m
[   11.205026] mhi mhi0: Requested to power ON
[   11.210695] mhi mhi0: Power on setup success
[   11.450533] wwan wwan0: port wwan0qcdm0 attached
[   11.450734] wwan wwan0: port wwan0mbim0 attached
[   11.454506] wwan wwan0: port wwan0qmi0 attached
```
And `mhi_swip0` immediately answers ICMP ping from the SDX55 Linux OS:
```text
PING 192.168.3.50 (192.168.3.50): 56 data bytes
64 bytes from 192.168.3.50: seq=0 ttl=64 time=4.060 ms
64 bytes from 192.168.3.50: seq=1 ttl=64 time=3.627 ms
```

---

## 4. Step 3 — USB `305a:1421` Interface Map & Traps Discovered

The SDX55's USB gadget (`305a:1421`) exposes 5 interfaces:

| USB Interface | Class/Sub/Proto | Function | Correct Handling |
| :--- | :---: | :--- | :--- |
| `3-1:1.0` | `ff/ff/30` | Qualcomm DIAG / QCDM | **Unbind `option`** |
| **`3-1:1.1`** | **`ff/00/00`** | **AT Command Port (`/dev/ttyUSB1`)** | **Bind `option`** |
| **`3-1:1.2`** | **`ff/00/00`** | **Modem/AT Port (`/dev/ttyUSB2`)** | **Bind `option`** |
| `3-1:1.3` | `ff/ff/ff` | RmNet / QMI | **DO NOT bind `qmi_wwan` while MHI is active!** |
| `3-1:1.4` | `ff/42/01` | ADB | **Unbind `option`** |

### Hardware/Firmware Traps Encountered & Solved
1. **Trap 1 — `qmi_wwan` on `3-1:1.3` while PCIe MHI is active:** Registering `qmi_wwan` on USB `1.3` while PCIe MHI is attached triggers a host crash/hang. Never bind `qmi_wwan`; MHI already exposes `/dev/wwan0qmi0`.
2. **Trap 2 — `qmicli --dms-set-operating-mode=reset` while MHI is active:** Triggers an unhandled PCIe link-down on the IPQ8072A root complex, wedging the router until power-cycled.
   - **Safe Isolated Modem Reset Sequence:** Detach `mhi_pci_generic` -> remove PCI `0000:01:00.0` -> pulse `gpio29` (`modem_reset`: `0 -> 2s -> 1`) -> pulse `gpio30` (`modem_power`: `0 -> 2s -> 1`). Resets only the SDX55 cleanly while OpenWrt stays online!
3. **Trap 3 — `ModemManager` & `sms_tool` desync:** `ModemManager` blasts probes into newly created `/dev/ttyUSB*` ports on boot, and `sms_tool` can desynchronize on multi-line TCL AT responses (`AT+ZLOCKCELL?`). Disabling `ModemManager` and sending raw `\r`-terminated AT frames via `socat -T 2 - /dev/ttyUSB1,raw,echo=0` proved 100% deterministic.

---

## 5. Step 4 — Uncovering the SDX55 Embedded PJSIP Engine & Routing Quirk

Once `mhi_swip0` (`192.168.3.1/24`) and `/dev/ttyUSB1` were active simultaneously, sending:
```text
AT+ZVOICETYPE=0,1
AT+ZCIDMODE=0
AT+ZSIPSRV=192.168.3.1,192.168.3.1,5060,192.168.3.1,5060,0
AT+ZSIPACC=2,hh500v_fxs,hh500v_fxs_local
```
immediately produced a live **PJSIP `REGISTER`** packet arriving over `mhi_swip0`:

```sip
REGISTER sip:192.168.3.1:5060 SIP/2.0
Via: SIP/2.0/UDP 192.168.3.50:5060;rport;branch=z9hG4bKPj0d35ec86-df55-4c79-b954-492a7d1ca2b4
Max-Forwards: 70
From: <sip:hh500v_fxs@192.168.3.1>;tag=852c1502-fd1a-4b9d-bc0c-725a66255eaa
To: <sip:hh500v_fxs@192.168.3.1>
Call-ID: 7dce488f-9542-41a0-afa0-572196cffc2d
CSeq: 26177 REGISTER
Contact: <sip:hh500v_fxs@192.168.3.50:5060;ob>
Expires: 300
Allow: PRACK, INVITE, ACK, BYE, CANCEL, UPDATE, INFO, SUBSCRIBE, NOTIFY, REFER, MESSAGE, OPTIONS
Content-Length:  0
```

### The Crucial Routing Discovery
Testing `AT+ZSIPSRV` with an external IP (`62.38.86.50`) while logging every packet on `mhi_swip0` via `nft` (`MHI_IN` / `MHI_FWD`) revealed **zero packets emitted** toward `62.38.86.50`, whereas `192.168.3.1` immediately received SIP frames.

**Why:** Inside the SDX55's own Linux routing table, `IP_SW0` (`192.168.3.50/24`) has an on-link subnet route for `192.168.3.0/24` only—its default route belongs to the cellular WWAN interface (which is down when no SIM is used).

### The Clean Solution: Local Asterisk 23.2.2 PJSIP B2BUA
Running **Asterisk 23.2.2** on OpenWrt bound to `0.0.0.0:5060` (which serves `192.168.3.1:5060` on `mhi_swip0` and `wan.837:5060` on the FTTH VoIP VLAN) solves four problems at once:
1. Terminates the SDX55's on-link PJSIP client (`192.168.3.50 <-> 192.168.3.1`) reliably without fighting the SDX55's routing table.
2. Resolves Vodafone Greece's DNS SRV records (`_sip._udp.ngn.hol.net`) via VLAN 837 private DNS.
3. Cleanly handles SIP/RTP codec transcoding (`alaw`/`ulaw`/`g722`/`gsm`), RFC4733 DTMF, and NAT traversal without flaky kernel SIP ALGs.
4. Provides offline hardware verification (`*43` Echo Test, `*44` Audio Test, `hh500v-voip-ctl ring`) and future extensibility (IP phones, mobile SIP extensions, voicemail, call blocking).