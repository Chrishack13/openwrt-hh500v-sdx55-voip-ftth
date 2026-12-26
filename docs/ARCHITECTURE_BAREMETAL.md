# Bare-Metal Host-to-Baseband Driver Architecture — Qualcomm SDX55 on TCL HH500V

> **Ελληνική Σύνοψη:** Πλήρης, μηδενικών εξαρτήσεων (zero-library C11) αρχιτεκτονική host driver για τον επεξεργαστή βάσης **Qualcomm SDX55** πάνω στο OpenWrt (IPQ8072A, Linux 6.18.68). Παρέχει άμεση πρόσβαση σε 4 hardware στρώματα: (0) PCIe BAR0 MMIO & MHI v1.0 DMA rings/channels, (1) raw 7-byte QMI-over-`AF_QIPCRTR` σε Node 2 (APSS) & Node 3 (MPSS), (2) παθητική τηλεμετρία 4G/5G RF + 2×2/4×4 MIMO RX chains + 29 αισθητήρες θερμοκρασίας πυριτίου + αλγόριθμο παθητικής ανίχνευσης παρεμβολών/jamming (receiver-only, λειτουργεί και χωρίς κάρτα SIM), και (3) έλεγχο φωνής/SLIC/SIP (`QMI_CSD` APSS + `QMI_VOICE` MPSS + `mhi_swip0` passive SIP + allow-listed AT).

---

## 1. Hardware Topology & Security Boundary

```text
+-------------------------------------------------------------------------+
| Host SoC: Qualcomm IPQ8072A (4x ARM Cortex-A53 @ 2.2 GHz, OpenWrt 6.18) |
|   /usr/bin/hh500v-sdx (static C11, musl libc + libm only, ~152 KB)      |
|                                                                         |
|   Layer 0: PCIe BAR0/BAR2 MMIO + MHI v1.0 Inspector (sdx_mhi*.c)        |
|   Layer 1: Raw AF_QIPCRTR 7-byte QMI SDU Engine     (sdx_qrtr_qmi*.c)   |
|   Layer 2: Passive RF/MIMO + Thermal + Jamming Det  (sdx_rf*.c)         |
|   Layer 3: Voice / APSS CSD / SIP / AT Control      (sdx_qmi/sip/at.c)  |
+-------+-------------------------+------------------------+--------------+
        | PCIe Gen3 x1 (8.0 GT/s) | MHI IP_SW0 (ch 46/47)  | USB 2.0 (3-1)
        | BAR0 0x20300000 (4 KB)  | 192.168.3.1 <-> .3.50  | ttyUSB1/2 AT
        | 8 MSI IRQs (65..72)     |                        |
+-------v-------------------------v------------------------v--------------+
| Baseband SoC: Qualcomm SDX55 (MDMVDFE1C2019, Secure Boot Fused)         |
|   - Node 2 (APSS Cortex-A7 Linux): QMI_CSD (svc 20 v2.0), PJSIP + SLIC  |
|   - Node 3 (MPSS Hexagon DSP):     NAS (3), DMS (2), Voice (9),         |
|                                    Thermal (23, 29 sensors), PDC (36),  |
|                                    Coex (34), SAR (17), GNSS (16), ...  |
+------------------------------------+------------------------------------+
                                     | Analog FXS SLIC (Tip/Ring 48V/70V)
                              [ RJ11 Phone Port ]
```

### Cryptographic Root-of-Trust Boundary (Honest Silicon Reality)
Reading `/sys/bus/mhi/devices/mhi0/oem_pk_hash` while MHI is in `M0` returns the hardware-fused QFPROM **OEM Public Key Hash** (`0xd2e1bd44 e0ad63c6 ...`). Qualcomm Primary/Secondary Bootloaders (PBL/XBL) enforce cryptographic signature verification on all firmware images executing inside the SDX55 silicon, and production `DIAG` (`/dev/wwan0qcdm0`) and `ADB` (`3-1:1.4`) are locked.

Therefore, **full bare-metal host ownership** is achieved cleanly and safely from the IPQ8072A host CPU across every exposed hardware transport without modifying modem flash, NV, or EFS.

---

## 2. Layer 0 — PCIe Gen3 & MHI v1.0 Hardware Plane (`hh500v-sdx hw`)

| Hardware Parameter | Live Measured Value (`0000:01:00.0`) |
|---|---|
| PCIe Vendor / Device | `0x17cb:0x0306` (Subsys `0x17cb:0x010c`) |
| Link Negotiated | `8.0 GT/s` PCIe Gen3 x1 (cap: `16.0 GT/s` x2) |
| BAR0 MMIO / BAR2 MMIO | `0x20300000–0x20300fff` / `0x20301000–0x20301fff` |
| MSI Interrupts | 8 vectors (`IRQ 65..72`) |
| `MHI_VER` / `MHI_REGLEN` | `0x1000000` (v1.0) / `0x100` |
| `MHI_CFG` (`0x02060080`) | `128` max channels, `6` Event Rings, `2` HW Event Rings |
| `BHI_EXECENV` | `0x2` (`MISSION MODE`) |
| Active MHI Channels | `DIAG` (4/5), `MBIM` (12/13), `QMI` (14/15), `IPCR` (20/21), `IP_SW0` (46/47), `IP_HW0` (100/101) |

Note on Power Management (**Live Measured Benchmark**): By default `/sys/bus/pci/devices/0000:01:00.0/power/control=auto` (`autosuspend_delay_ms=2000`) drops SDX55 into PCIe `D3hot` / MHI `M3` after 2s idle. Measured live ICMP RTT to `192.168.3.50` after 3s idle: **`45.818 ms`** first packet (`16.596 ms` avg) in `auto` vs **`2.053 ms`** first packet (**`1.917 ms` avg**, **22.3× first-packet latency reduction**) when pinned in `M0/D0` via `hh500v-sdx pm m0` or the companion kernel module `kmod-hh500v-sdx` (`/dev/hh500v_sdx`).

---

## 3. Layer 1 — Zero-Dependency Raw QMI-over-`AF_QIPCRTR` (`hh500v-sdx probe`)

Unlike legacy `/dev/wwan0qmi0` (which wraps QMI messages inside a 6-byte QMUX header and requires CTL client-ID allocation), Linux `AF_QIPCRTR` (`SOCK_DGRAM`) delivers raw QMI SDUs directly to any remote `(node, port)` discovered from the kernel QRTR name service:

```text
Offset  Size  Field
0       1     flags   (0x00 = Request, 0x02 = Response, 0x04 = Indication)
1       2     txn     (uint16 little-endian transaction ID)
3       2     msg_id  (uint16 little-endian QMI message ID)
5       2     tlv_len (uint16 little-endian payload length)
7..     N     TLVs    (each: type[1] | len[2 LE] | value[len])
```

This eliminates `libqmi`, `libqrtr`, GLib, and `ModemManager`, cutting binary footprint to `159,096 bytes` static musl and enabling direct <1 ms RPCs to **both** SDX55 cores:
- **Node 2 (SDX55 APSS Linux):** `QMI_CSD` (`service 20`, port `16633` — Core Sound Driver `v2.0`, responds `err=0` to `0x0020`), `service 49` (IPA), `service 53`, `service 1024`, `service 5001`.
- **Node 2 APSS Safeguard (Live-Verified):** Generic `0x001E` (`GET_SUPPORTED_MSGS`) probes must **not** be sent to arbitrary Node 2 APSS private ports (`svc 49`, `53`, `1024`, `5001`), as non-standard replies trigger `qcom_mhi_qrtr: invalid ipcrouter packet`. `hh500v-sdx probe` therefore queries Node 2 **exclusively** via the documented read-only `QMI_CSD` `0x0020` version RPC and lists all other Node 2 services passively from the QRTR Name Service table.
- **Node 3 (SDX55 MPSS Hexagon DSP):** `DMS (2)`, `NAS (3)`, `Voice (9, 52 msgs)`, `GNSS (16, 141 msgs)`, `SAR (17)`, `EFS (21)`, `Thermal Sensors (23, 29 sensors)`, `Thermal Mitigation (24)`, `Coex (34, 28 msgs)`, `PDC (36, 19 msgs)`, `IMS QMI Priv (77)`.

---

## 4. Layer 2 — Passive RF Telemetry, Thermal & Jamming Detection (`hh500v-sdx rf`, `rf-watch`, `thermal`)

**Strictly Passive / Receiver-Only:** Operates purely on received cellular downlink measurements (verified `TX in_traffic = false`, **works even with zero SIM card inserted** via emergency/limited camping). Never transmits RF or modifies radio transmission parameters.

### Live Raw QMI Messages Decoded
1. **`QMI_NAS_GET_SIGNAL_INFO` (`0x004F`):** LTE (`TLV 0x14`: RSSI, RSRQ, RSRP, SNR) + 5G NR (`TLV 0x17/0x18`).
2. **`QMI_NAS_GET_RF_BAND_INFO` (`0x0031`):** RAT, EARFCN/NR-ARFCN, Bandwidth (MHz), plus exact **3GPP TS 36.101 EARFCN → Band & DL Center Frequency (MHz)** calculation.
3. **`QMI_NAS_GET_TX_RX_INFO` (`0x005A`):** Per-antenna diversity chains **`RX0`..`RX3`** (`tuned`, `rx_pwr` in 0.1 dBm, `ecio` in 0.1 dB, `rsrp` in 0.1 dBm) + `TX` state.
4. **`QMI_NAS_GET_CELL_LOCATION_INFO` (`0x0043`):** Serving cell (3GPP BCD PLMN, TAC, Global Cell ID, EARFCN, PCI) + intra-frequency (`TLV 0x13`) & inter-frequency (`TLV 0x14`) neighbor cells across multiple bands.
5. **`QMI_TS` (`svc 23`, `0x0020` + `0x0021 → 0x0022`):** Discovers all 29 internal baseband/PA/XO thermal sensors and decodes IEEE-754 Celsius indications (`pa_1`, `sys_therm1/2`, `xo_therm`, `modem_tsens/1`, filtering unpopulated `-40/-273 °C` channels).

### Passive RF Jamming-Detection Mathematical Model (`sdx_rf_proto.c`)
For each 1 Hz RF snapshot $x_t$, the detector tracks an EWMA nominal baseline (frozen during anomalies to prevent baseline poisoning) across four orthogonal physical-layer observables:

1. **Wideband-to-Reference Divergence:** $D_t = \text{RSSI}_t - \text{RSRP}_t$, $\Delta D_t = D_t - \hat{\mu}_D$, $z_t = \Delta D_t / \max(\hat{\sigma}_D, 1.0)$, plus one-sided **CUSUM** accumulator $S_t = \text{clamp}_{[0,40]}(S_{t-1} + \Delta D_t - 3.0)$. Broadband barrage/swept jamming raises wideband `RSSI` sharply while reference-symbol `RSRP` drops or holds.
2. **Quality Collapse:** $\Delta\text{SINR}_t = \hat{\mu}_{\text{SINR}} - \text{SINR}_t$ and $\Delta\text{RSRQ}_t = \hat{\mu}_{\text{RSRQ}} - \text{RSRQ}_t$.
3. **MIMO Spatial Imbalance & LNA Saturation:** $|\text{RX0}_t - \text{RX1}_t|$ excess over baseline and RxAGC compression ($\text{RX}_i > -45\text{ dBm}$).
4. **Neighbor-Cell Wipeout:** Sudden drop from $\ge 1.5$ tracked neighbors to $0$.

The composite anomaly score ($0..100$) classifies the spectrum into `CALIBRATING` → `NORMAL` ($<20$) → `ELEVATED` ($20..44$) → `INTERFERENCE` ($45..69$) → `JAMMING_SUSPECTED` ($\ge 70$), with streaming NDJSON output (`hh500v-sdx --json rf-watch 60`) for direct thesis plotting and MyHome integration.

---

## 5. CLI Quick Reference

```sh
hh500v-sdx hw                  # PCIe BAR0 MMIO, MHI rings, channels & M0/M3 counters
hh500v-sdx --json hw           # Machine-readable hardware inventory
hh500v-sdx probe               # Raw AF_QIPCRTR scan of Node 2 (APSS CSD) & Node 3 (MPSS)
hh500v-sdx rf                  # Live passive 4G/5G RF, MIMO RX0/RX1 & neighbor cells
hh500v-sdx rf-watch 30         # 30s live RF + EWMA/Z-score/CUSUM passive jamming detector
hh500v-sdx --json rf-watch 60  # 60s NDJSON stream for thesis graphs / logging
hh500v-sdx thermal             # Live °C readings of active SDX55 internal silicon sensors
hh500v-sdx status              # Voice QMI + AT + QRTR summary
```

---

## 6. Automated Verification & Fuzzing

All pure protocol parsers and statistical detectors compile cleanly under strict `-std=c11 -Wall -Wextra -Werror` with zero external libraries:

| Suite | Scope | Result |
|---|---|---|
| `test_sip_proto` | SIP parser + 20,000-iteration fuzzing | **479 checks passed** |
| `test_at_proto` | AT allow-list + parser validation | **197 checks passed** |
| `test_qmi_proto` | QMUX/QMI voice TLV codec | **8 groups passed** |
| `test_config_proto` | UCI `hh500v_voice` parser (`recover_on_cancel` default `0`) | **31 checks passed** |
| `test_mhi_proto` | PCIe/MHI BAR0 bitfields + debugfs + 7-byte QRTR QMI codec | **49 checks passed** |
| `test_rf_proto` | Live-captured `NAS`/`TS` TLVs, 3GPP EARFCN/PLMN, jamming scenarios + 20,000-iteration TLV fuzzing | **61 checks passed** |
| `test_kmod_logic` | `kmod-hh500v-sdx` ioctl ABI alignment, BAR0/LNKSTA decode, PM refcount balance & GPIO magic guard | **20 checks passed** |

**Target Binary:** `aarch64-linux-musl` static ELF (`159,096 bytes`, musl `libc`/`libm` only, zero `libqmi`/`libqrtr`/`GLib`).