# TCL LINKHUB HH500V (Vodafone GigaCube 5G) — Complete Motherboard Hardware Map

> **Ελληνική Σύνοψη:** Πλήρης χαρτογράφηση υλικού (hardware inventory) της μητρικής πλακέτας του **TCL LINKHUB HH500V** (`tcl,linkhub-hh500v` / `qcom,ipq8074`), συλλεγμένη απευθείας από το ζωντανό OpenWrt Linux `6.18.68` (`r39497-c943fbc8b7`), το Device Tree, `pinctrl`/`gpio`, `iomem`, `mdio`, `i2c`, `spmi`, `mtd/ubi`, `pci`, `usb`, και τους **41 αισθητήρες θερμοκρασίας** (12 IPQ8072A + 29 SDX55).

---

## 1. Dual-SoC Board Architecture & Physical Boundary

```mermaid
flowchart TB
    subgraph HOST["Host SoC: Qualcomm IPQ8072A (4x Cortex-A53 @ 2.208 GHz, 1 GB DDR4)"]
        CPU["ARMv8-A Cortex-A53<br/>1.017–2.208 GHz (schedutil)<br/>AES / PMULL / SHA1 / SHA2 / CRC32"]
        TLMM["TLMM gpiochip0 (base 512, 70 GPIOs)<br/>gpio29=modem_reset, gpio30=modem_pwr, gpio37=4V_en"]
        SPMI["Qualcomm PMIC SPMI gpiochip1 (base 582, 12 GPIOs)<br/>17 Voltage Regulators (s1..s5, l1..l13)"]
        I2C["QUP I2C0 @ 0x078b6000 -> Awinic AW9523B (0x5b)<br/>gpiochip2 (base 594, 16 GPIOs -> 9 Front LEDs)"]
        SPI["QUP SPI0 @ 0x078b5000 (spi0.0)"]
        NAND["QPIC NAND @ 0x079b0000 (512 MB, mtd0..mtd22)<br/>Dual-boot: mtd18 (Stock TCL) / mtd20 (OpenWrt UBI)"]
        PPE["PPE @ 0x3a000000 + EDMA @ 0x3ab00000<br/>MDIO @ 0x00090000"]
        WCSS["ath11k Wi-Fi 6 AX3600 @ 0x0c000000<br/>phy0: 5 GHz (4x4 HE80, 23 dBm)<br/>phy1: 2.4 GHz (4x4 HE20/40, 20 dBm)"]
        PCIE_RC["PCIe Gen3 RC @ 0x20000000 (0000:00:00.0 17cb:1002)"]
        XHCI["xHCI USB 2.0/3.0 @ 0x08a00000 & 0x08c00000"]
    end

    subgraph NET["Physical Ethernet PHYs"]
        PHY_WAN["QCA8081 (MDIO 1:10, ID 0x004dd101)<br/>2.5 GbE WAN Port"]
        PHY_LAN["QCA8075 (MDIO 1:03, ID 0x004dd0b1)<br/>1 GbE LAN Port"]
    end

    subgraph MODEM["Baseband SoC: Qualcomm SDX55 (MDMVDFE1C2019, Secure Boot Fused)"]
        MHI["PCIe 0000:01:00.0 (17cb:0306 sub 17cb:010c)<br/>Gen3 x1 8.0 GT/s, BAR0 0x20300000, 8 MSI IRQs (65..72)"]
        USB_M["USB 3-1 (305a:1421, 480 Mbps)<br/>If#0 DIAG | If#1 AT | If#2 Modem | If#3 RmNet | If#4 ADB (locked)"]
        APSS["Node 2: Cortex-A7 Linux APSS<br/>QMI_CSD (svc 20 v2.0), Embedded PJSIP (192.168.3.50)"]
        MPSS["Node 3: Hexagon DSP MPSS<br/>NAS (3), DMS (2), Voice (9), TS (23, 29 sensors), GNSS (16), Coex (34), PDC (36)"]
        SLIC["FXS SLIC IC (SPI + PCM wired ONLY to SDX55)"]
    end

    PPE --> PHY_WAN
    PPE --> PHY_LAN
    PCIE_RC <-->|"PCIe MHI v1.0 (IP_SW0 / IPCR / QMI / IP_HW0)"| MHI
    XHCI <-->|"USB 2.0 High-Speed"| USB_M
    TLMM -.->|"gpio29 / gpio30 / gpio37"| MODEM
    APSS <-->|"Internal SPI + PCM (NO trace to IPQ8072A)"| SLIC
    SLIC <-->|"Tip/Ring 48V / 70Vrms"| RJ11["RJ11 Phone Port"]
```

**Critical Hardware Fact (Verified from Live Device Tree & Stock `mtd18`):**
`/sys/firmware/devicetree/base/soc@0/` on the IPQ8072A contains **zero** `pcm`, `i2s`, `tdm`, `audio`, `lpass`, `slic`, or `codec` nodes. The FXS SLIC's SPI and PCM traces connect exclusively to the Qualcomm SDX55. All host-side control flows across PCIe MHI (`mhi_swip0`, `AF_QIPCRTR`, `/dev/wwan0qmi0`), USB `3-1:1.1` (`/dev/ttyUSB1`), and the three IPQ8072A modem power/reset GPIOs (`29`, `30`, `37`).

---

## 2. Physical Memory Map (`/proc/iomem`, IPQ8072A)

| Physical Range | Size | Peripheral / Subsystem |
| :--- | :--- | :--- |
| `0x00058000–0x00084fff` | — | USB / PCIe / Ethernet SerDes PHYs (`58000`, `59000`, `78000`, `79000`, `84000`) & PCIe PARF (`0x00080000`) |
| `0x00090000–0x00090063` | 100 B | MDIO Bus Controller (`QCA8075` @ `1:03`, `QCA8081` @ `1:10`) |
| `0x000a4000–0x000a5fff` | 8 KB | IPQ8072A QFPROM eFuses (`a4000.efuse`) |
| `0x004a8000–0x004a9fff` | 8 KB | TSENS Thermal Sensor Controller (12 SoC thermal zones) |
| `0x01000000–0x012fffff` | 3 MB | TLMM Pin Controller (`1000000.pinctrl`, 70 GPIOs) |
| `0x01800000–0x0187ffff` | 512 KB | GCC Global Clock Controller |
| `0x01905000–0x01924fff` | 128 KB | TCSR Hardware Spinlocks (`hwlock`) |
| `0x0200a000–0x039fffff` | — | Qualcomm SPMI Arbiter (PMIC communication, regulators & `gpiochip1`) |
| `0x07884000–0x078aefff` | — | BLSP BAM DMA Controller |
| `0x078b1000` / `0x078b3000` | 512 B ×2 | `msm_serial` UART0 / UART1 (serial console) |
| `0x078b5000–0x078b55ff` | 1.5 KB | QUP SPI0 (`spi0.0`) |
| `0x078b6000–0x078b65ff` | 1.5 KB | QUP I2C0 (`i2c-0` → Awinic `AW9523B` @ `0x5b`) |
| `0x079b0000–0x079bffff` | 64 KB | QPIC NAND Flash Controller (512 MB NAND) |
| `0x07a00000` / `0x07a20000` | 64 KB ×2 | Ethernet UNIPHY / PCS (`7a00000`, `7a20000`) |
| `0x08a00000` / `0x08c00000` | — | Dual xHCI USB 2.0/3.0 Host Controllers (`usb1..usb4`, SDX55 on `usb3`) |
| `0x0b017000–0x0b01bfff` | — | Watchdog (`0b017000`) & Power Controller (`0b018000`) |
| `0x0c000000–0x0dffffff` | 32 MB | WCSS Wi-Fi 6 Subsystem (`ath11k` Q6V5 + 2.4/5 GHz radios) |
| `0x20000000–0x20100fff` | — | PCIe Gen3 Root Complex DBI / ELBI / ATU / Config Space |
| `0x20300000–0x20300fff` | 4 KB | **SDX55 PCIe BAR0 MMIO** (`MHI_REGLEN`, `MHI_VER`, `MHI_CFG`, `BHI`) |
| `0x20301000–0x20301fff` | 4 KB | **SDX55 PCIe BAR2 MMIO** |
| `0x3a000000–0x3abaffff` | 11.7 MB | PPE Packet Processing Engine + EDMA Ethernet DMA |
| `0x40000000–0x7fffffff` | 1 GB | System DDR4 RAM (Reserved regions for QSEE/WCSS/NSS + ~885 MB Linux usable) |

---

## 3. Complete GPIO Map (3 Controllers, 98 GPIOs)

### 3.1 `gpiochip0` — IPQ8072A TLMM (`1000000.pinctrl`, Linux base `512`, 70 pins)

| Pin(s) | Live State & Mux | Hardware Function |
| :--- | :--- | :--- |
| `gpio0..17` | `func1` (8 mA / 2 mA) | QPIC NAND data/control lines & boot strapping (`gpio2` `out high func0`) |
| `gpio20` | `out low func0` | Board control output (low) |
| `gpio22..24` | `func2` | UART / BLSP serial console TX/RX |
| **`gpio29`** | **`out high func0 8mA pull-up`** | **SDX55 `modem_reset`** (active-low pulse resets SDX55 baseband) |
| **`gpio30`** | **`out high func0 8mA pull-up`** | **SDX55 `modem_power`** (power-on key / enable) |
| **`gpio37`** | **`out high func0 8mA pull-up`** | **SDX55 `4V` power rail enable** (full baseband cold power-cycle) |
| `gpio38..39` | `func3 8mA` | QUP I2C0 (`SDA` / `SCL` → `AW9523B` LED expander @ `0x5b`) |
| `gpio40..43` | `func2 8mA` | QUP SPI0 (`MOSI`/`MISO`/`CS`/`CLK`) |
| `gpio44, 46` | `out high func0` | Board/PHY reset release outputs (`QCA8075` / `QCA8081`) |
| `gpio48..49` | `func1 8mA` | MDIO (`MDC` / `MDIO` bus @ `0x00090000`) |
| `gpio58` | `out high func0` | PCIe `PERST#` deasserted (high = SDX55 out of reset) |
| `gpio59, 68..69` | `func1 8mA pull-up` | PCIe / WCSS / clock request signaling |
| Remaining (`18..19, 21, 25..28, 31..36, 45, 47, 50..57, 60..67`) | `in func0` | Unassigned / strap / button inputs |

### 3.2 `gpiochip1` — Qualcomm SPMI PMIC (`200f000.spmi:pmic@0:gpio@c000`, base `582`, 12 pins)
- Outputs driven high (`vin-0`, push-pull): `gpio3`, `gpio7`, `gpio9`, `gpio11` (board power-domain enables).
- Inputs low: `gpio2`, `gpio4`, `gpio5`, `gpio6`, `gpio8`, `gpio10` (`gpio1`, `gpio12` unconfigured).

### 3.3 `gpiochip2` — Awinic AW9523B I2C GPIO Expander (`i2c/0-005b`, base `594`, 16 pins, Active-Low)

| Expander Pin | Linux LED (`/sys/class/leds/`) | Default State & Trigger |
| :--- | :--- | :--- |
| `gpio-0` | `green:4g` | `0/1` (`none`) |
| `gpio-1` | `blue:4g` | `0/1` (`none`) |
| `gpio-3` | `blue:wlan` | `0/1` (`netdev`) |
| `gpio-5` | `blue:power` | `1/1` (`none`) |
| `gpio-6` | `red:power` | `1/1` (`default-on`) |
| `gpio-8` | `red:5g` | `0/1` (`none`) |
| `gpio-9` | `green:5g` | `0/1` (`none`) |
| `gpio-10` | `blue:5g` | `0/1` (`none`) |
| `gpio-11` | `red:4g` | `0/1` (`none`) |

*(All 9 LEDs are controllable live via sysfs and the MyHome v2.0 LED panel, including 1-tap Night Mode!)*

---

## 4. PMIC Power Rails (17 Regulators)

| Rail | State | Measured Voltage | Typical Domain |
| :--- | :--- | :--- | :--- |
| `s1`, `s2` | enabled | `0.784 V` | Core / Logic buck rails |
| `vdd_s3` | enabled | `0.704 V` | CPU / NSS core voltage (CPR scaled) |
| `vdd_s4` | enabled | `0.848 V` | SoC / DDR / WCSS logic |
| `s5` | enabled | `0.936 V` | High-speed SerDes / PLL |
| `l1`, `l3`, `l8` | enabled | `1.200 V` | DDR / PCIe / PHY 1.2V analog |
| `l2`, `l4` | enabled | `0.848 V` / `0.920 V` | Low-voltage analog PHYs |
| `l5`, `l6` | enabled | `1.800 V` | 1.8V I/O & NAND/SPI/I2C |
| `l13` | enabled | `3.096 V` | 3.1V USB / peripheral rail |
| `l7`, `l9`, `l11`, `l12` | disabled | `—` (`l11` `2.944 V` off) | Unused / power-gated rails |

---

## 5. 512 MB NAND Flash & Dual-Boot Partition Map (`mtd0..mtd22`)

| MTD | Size | Name | Role |
| :--- | :--- | :--- | :--- |
| `mtd0`–`mtd1` | 1 MB ×2 | `0:SBL1`, `0:MIBIB` | Primary bootloader & partition table |
| `mtd2`–`mtd3` | 512 KB ×2 | `0:BOOTCONFIG`, `0:BOOTCONFIG1` | Dual-slot A/B boot selector |
| `mtd4`–`mtd13` | 512 KB–3 MB | `QSEE`, `DEVCFG`, `APDP`, `RPM`, `CDT` (A/B) | TrustZone, device config, board DDR tables |
| `mtd14`–`mtd16` | 512 KB–1 MB | `0:APPSBLENV`, `0:APPSBL`, `0:APPSBL_1` | U-Boot environment & dual U-Boot images |
| `mtd17` | 640 KB | `0:ART` | Factory Wi-Fi 6 RF calibration data (**never erase**) |
| **`mtd18`** | **101 MB** | **`rootfs`** | **Inactive Slot 0 — Original untouched stock TCL/Vodafone firmware (`HH500V_VDFGR_V2.0.0B20`)** |
| `mtd19`, `mtd21` | 9 MB ×2 | `0:WIFIFW`, `0:WIFIFW_1` | Qualcomm `ath11k` Wi-Fi Q6 firmware slots |
| **`mtd20`** | **101 MB** | **`rootfs_1`** | **Active Slot 1 — OpenWrt SNAPSHOT `r39497` (`ubi0_0` kernel, `ubi0_1` squashfs, `ubi0_2` 71.3 MB overlay)** |
| `mtd22` | 512 KB | `0:ETHPHYFW` | Ethernet PHY firmware |

---

## 6. Interrupt Topology & Thermal Inventory (41 Sensors)

- **Multi-Core IRQ Distribution (`irqbalance`):**
  - EDMA TX/RX Ethernet queues (`IRQ 23, 25, 27, 31, 32, 34, 35, 37`) spread cleanly across **CPU0, CPU1, CPU2, CPU3**.
  - Wi-Fi 6 `ath11k` WBM/REO/PPDU rings (`IRQ 59–63, 74, 78, 80, 83, 86, 89–92`) balanced across all 4 cores.
  - **SDX55 PCIe MSI Vectors (`IRQ 65..72` via `GICv2m-PCI-MSI-0000:01:00.0`):** `IRQ 65` = `bhi`, `IRQ 66..72` = `mhi` event rings `ER[0..5]`.
  - **PCIe Runtime PM Observation:** By default `/sys/bus/pci/devices/0000:01:00.0/power/control = auto` (`autosuspend_delay_ms = 2000`), cycling SDX55 into `M3/D3hot` every 2s idle (`~45–54 ms` wakeup RTT vs `~1.9 ms` when pinned in `M0/D0` via `hh500v-sdx pm m0` or `kmod-hh500v-sdx`).
- **41 Hardware Thermal Sensors:**
  - **12 IPQ8072A TSENS zones** (`thermal_zone0..11`): `nss-top`, `nss0`, `nss1`, `wcss-phya0/1`, `wcss-phyb0/1`, `cpu0..3`, `cluster` (typical idle `63–66 °C`).
  - **29 SDX55 `QMI_TS` baseband sensors** (`16` populated active channels: `pa_1`, `sys_therm1/2`, `xo_therm`, `modem_tsens/1`, `qfe_wtr_pa0..4`, typical idle `54–59 °C`).