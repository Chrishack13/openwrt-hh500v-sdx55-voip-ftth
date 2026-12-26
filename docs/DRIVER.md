# HH500V SDX55 voice driver (`hh500v-sdx`)

## What it is

`hh500v-sdx` is a small **userspace daemon** for the TCL LINKHUB HH500V (SDX55
modem). It keeps a chosen set of the modem's AT **voice settings** applied.

- It is driven by the UCI config `/etc/config/hh500v_voice`.
- It applies the configured settings **on boot** and **re-applies them when the
  modem reconnects** (its voice service re-appears over QRTR).
- It uses only libc — no extra runtime dependencies.
- **It never writes firmware** and never persists anything into the modem's own
  storage. It only issues the allow-listed AT settings; persistence lives in UCI
  on the router (see *Persistence* below).

## Configuration: `/etc/config/hh500v_voice`

The daemon reads this file on boot and whenever it is reloaded, then applies
each `setting` to the modem through the AT allow list.

### The `main` section

```
config hh500v_voice 'main'
	option enabled '0'
	option reapply_on_reconnect '1'
	option apply_tries '20'
	option apply_retry_ms '500'
```

| Option                 | Meaning                                                                 |
| ---------------------- | ----------------------------------------------------------------------- |
| `enabled`              | `1` to run the daemon's apply logic, `0` to leave the modem untouched. Default `0`, so installing the package changes nothing until you turn it on. |
| `reapply_on_reconnect` | `1` to re-apply the settings whenever the modem's voice service returns (e.g. after a modem reset). |
| `apply_tries`          | How many times to attempt applying a setting before giving up.          |
| `apply_retry_ms`       | Delay in milliseconds between attempts.                                 |
| `recover_on_cancel`    | Optional experimental `0`/`1` toggle (default `0` = OFF). Keep `0` for normal operation. |

### Repeated `setting` sections

Add one `setting` section per vendor AT value you want kept applied. Only the
allowed names are accepted; anything else is rejected by the AT allow list.

```
config setting
	option name 'ZVOICETYPE'
	option value '1'

config setting
	option name 'ZCIDMODE'
	option value '1'
```

| Option  | Meaning                                                                   |
| ------- | ------------------------------------------------------------------------- |
| `name`  | The AT setting name. Allowed: `ZVOICETYPE`, `ZCIDMODE`, `ZSIPSRV`, `ZSIPACC`, `ZSIPRULE`. |
| `value` | The value(s) to set for that name.                                        |

After editing the config, apply it with:

```
/etc/init.d/hh500v-voice reload
```

## CLI subcommands

`hh500v-sdx` is also a command-line tool. All commands only read, except
`at set`, which is limited to the allow-listed settings.

```
usage: hh500v-sdx [options] command
  status              voice service, active calls, AT settings, QRTR
  services            QRTR services of the modem
  messages            QMI voice messages the modem supports
  monitor [seconds]   time line of modem events (0 = until Ctrl+C)
  at get NAME         ZVOICETYPE ZSIPSRV ZSIPACC
  at set NAME VALUES  ZVOICETYPE ZCIDMODE ZSIPSRV ZSIPACC ZSIPRULE
  apply               apply the saved UCI settings once, then exit
  daemon              apply on boot and re-apply when the modem returns
  hw                  PCIe BAR0 MMIO, MHI rings, channels & power states
  probe               raw AF_QIPCRTR scan of Node 2 (APSS) & Node 3 (MPSS)
  rf                  passive 4G/5G RF, MIMO RX chains & neighbor cells
  rf-watch [seconds]  live RF stream + passive jamming detector (0=forever)
  thermal             live temperatures of SDX55 internal silicon sensors
  pm [status|m0|auto] PCIe M0/D0 low-latency lock vs M3 autosuspend
  board               complete IPQ8072A + SDX55 motherboard hardware snapshot
  help
```

| Command            | What it does                                                                 |
| ------------------ | ---------------------------------------------------------------------------- |
| `status`           | Shows voice service reachability, active calls, AT settings, and QRTR state. |
| `services`         | Lists the QRTR services exposed by the modem.                                |
| `messages`         | Lists the QMI voice messages the modem supports.                             |
| `monitor [seconds]`| Prints a timeline of modem events; `0` runs until Ctrl+C.                    |
| `at get NAME`      | Reads an AT setting (`ZVOICETYPE`, `ZSIPSRV`, `ZSIPACC`).                     |
| `at set NAME VALUES` | Writes an allow-listed AT setting (`ZVOICETYPE`, `ZCIDMODE`, `ZSIPSRV`, `ZSIPACC`, `ZSIPRULE`). |
| `apply`            | Applies the saved UCI settings once, then exits.                             |
| `daemon`           | Runs persistently: applies on boot and re-applies when the modem returns.    |
| `hw`               | Inspects PCIe `0000:01:00.0` BAR0/BAR2 MMIO, MHI v1.0 registers, DMA channels, event rings, and M0/M2/M3 counters. |
| `probe`            | Probes Node 2 APSS (`QMI_CSD` `0x0020`) and Node 3 MPSS QMI services directly over raw `AF_QIPCRTR`. |
| `rf`               | Strictly passive (receiver-only) LTE/5G RF telemetry: RSSI/RSRP/RSRQ/SINR, per-antenna `RX0`–`RX3` MIMO chains, and neighbor cells (works with no SIM). |
| `rf-watch [s]`     | 1 Hz passive RF stream + EWMA/Z-Score/CUSUM passive jamming/interference detector (supports `--json` NDJSON). |
| `thermal`          | Reads all 29 internal SDX55 silicon/PA/XO thermal sensors via `QMI_TS` (`svc 23`). |
| `pm [status\|m0\|auto]` | Reads or pins PCIe `0000:01:00.0` in `M0/D0` (`~1.9 ms` RTT) vs `auto` M3 sleep (`~45.8 ms` wakeup). Uses `/dev/hh500v_sdx` ioctl when `kmod-hh500v-sdx` is loaded, or sysfs fallback. |
| `board`            | Single-shot IPQ8072A + SDX55 motherboard inventory (CPU freq, 12 SoC thermals, WAN/LAN PHY speeds, 9 AW9523B LEDs, modem GPIOs 29/30/37, PCIe PM). |
| `help`             | Prints usage.                                                                |

### Options

| Option        | Default              | Meaning                                  |
| ------------- | -------------------- | ---------------------------------------- |
| `--json`      | off                  | JSON output (for `monitor`, one object per line). |
| `--qmi DEV`   | `/dev/wwan0qmi0`     | QMI device node.                         |
| `--at DEV`    | `/dev/ttyUSB1`       | AT command port.                         |
| `--sip-if IF` | `mhi_swip0`          | SIP interface to watch.                  |

## Install

Build the package with the OpenWrt SDK for your target:

```
make package/hh500v-voice-driver/compile
```

Then install the resulting `.ipk` on the router:

```
opkg install hh500v-voice-driver_*.ipk
```

Enable and start the service:

```
/etc/init.d/hh500v-voice enable
/etc/init.d/hh500v-voice start
```

Configure it either by editing `/etc/config/hh500v_voice` (then
`/etc/init.d/hh500v-voice reload`) or through the LuCI web page provided by the
companion package `luci-app-hh500v-voice`.

## What the modem exposes

For the details of what the HH500V modem does and does not expose — in
particular, that the **dial tone on off-hook is not controllable** — see
[`FXS_FINDINGS.md`](FXS_FINDINGS.md), [`ARCHITECTURE_BAREMETAL.md`](ARCHITECTURE_BAREMETAL.md), and [`RING_BUG_INVESTIGATION.md`](RING_BUG_INVESTIGATION.md).

## Persistence

Settings live in UCI on the router's overlay (`/etc/config/hh500v_voice`) and
are preserved across firmware upgrades because the file is listed in the
package's `conffiles`, so it is kept in the sysupgrade backup. The daemon
**re-applies** these settings to the modem on boot and on reconnect; it never
persists anything to the modem itself.

---

## Σύνοψη (Greek summary)

Το `hh500v-sdx` είναι ένας userspace daemon για το TCL LINKHUB HH500V (modem
SDX55) που διατηρεί εφαρμοσμένες επιλεγμένες ρυθμίσεις φωνής (AT settings) του
modem. Οδηγείται από το UCI config `/etc/config/hh500v_voice`: τις εφαρμόζει
στην εκκίνηση και ξανά κάθε φορά που επανέρχεται το modem. Δεν γράφει ποτέ
firmware — η μονιμότητα βρίσκεται στο UCI (overlay του router) και διατηρείται
στο backup του sysupgrade μέσω των `conffiles`.

Στο section `main` ρυθμίζετε `enabled`, `reapply_on_reconnect`, `apply_tries`,
`apply_retry_ms`. Προσθέτετε ένα `setting` ανά τιμή AT που θέλετε να κρατηθεί,
με επιτρεπόμενα ονόματα: `ZVOICETYPE`, `ZCIDMODE`, `ZSIPSRV`, `ZSIPACC`,
`ZSIPRULE`.

Το εργαλείο γραμμής εντολών προσφέρει: `status`, `services`, `messages`,
`monitor`, `at get`/`at set`, `apply`, `daemon`, `help`.

Εγκατάσταση: χτίζετε το πακέτο με το OpenWrt SDK
(`make package/hh500v-voice-driver/compile`), εγκαθιστάτε το `.ipk`, και
ενεργοποιείτε με `/etc/init.d/hh500v-voice enable && start`. Η ρύθμιση γίνεται
μέσω UCI ή της σελίδας LuCI (`luci-app-hh500v-voice`). Για το τι εκθέτει το
modem (ιδίως ότι ο τόνος κλήσης στο σήκωμα του ακουστικού δεν ελέγχεται) δείτε
το [`FXS_FINDINGS.md`](FXS_FINDINGS.md), [`ARCHITECTURE_BAREMETAL.md`](ARCHITECTURE_BAREMETAL.md), and [`RING_BUG_INVESTIGATION.md`](RING_BUG_INVESTIGATION.md).
