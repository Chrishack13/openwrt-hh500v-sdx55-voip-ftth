# Vodafone Greece FTTH & VoIP Technical Reference (OpenWrt)

This guide documents all verified VLAN, PPPoE, IPv6, DHCP Option 121, private DNS, and SIP SBC parameters required to replace a Vodafone Greece **ZTE ZXHN H268Q V7.0** with an OpenWrt router behind the fiber ONT.

---

## 1. FTTH VLAN Profile Summary

| Profile | VLAN ID | 802.1p Priority | L3 Protocol | MTU | Notes |
| :--- | :---: | :---: | :--- | :---: | :--- |
| **Internet (`wan`)** | `835` | `0` | PPPoE Dual-Stack | `1492` | `guest@adsl.gr` / `guest` (standard Vodafone NGA); delivers public IPv4 + **IPv6 `/56` Prefix Delegation** |
| **VoIP (`voip_wan`)** | `837` | `5` | DHCP (IPv4 only) | `1500` | `defaultroute='0'`, `peerdns='0'`, `reqopts='121 249'`; clone ISP VoIP MAC (`base_mac + 1`) if desired |
| **IPTV** *(optional)* | `836` | `4` | DHCP (IPv4 only) | `1500` | Only needed for Vodafone TV STB |

---

## 2. VoIP VLAN 837 Routing & Private DNS Architecture

When `wan.837` comes up with `reqopts='121 249'` and `defaultroute='0'`, Vodafone's DHCP server (`10.120.28.74`) assigns an IP in `10.221.160.0/19` and **automatically pushes all 13 classless static routes** via gateway `10.221.160.1`:

```text
10.13.36.128/28   via 10.221.160.1 dev wan.837   # Primary SIP SBC subnet
10.14.35.128/28   via 10.221.160.1 dev wan.837   # Secondary SIP SBC subnet
10.16.36.128/28   via 10.221.160.1 dev wan.837   # Tertiary SIP SBC subnet
10.120.25.48/28   via 10.221.160.1 dev wan.837
10.120.28.64/27   via 10.221.160.1 dev wan.837   # DHCP / VoIP core
10.120.58.0/27    via 10.221.160.1 dev wan.837
10.120.60.0/23    via 10.221.160.1 dev wan.837
10.120.65.0/28    via 10.221.160.1 dev wan.837
62.38.82.0/24     via 10.221.160.1 dev wan.837
62.38.85.0/24     via 10.221.160.1 dev wan.837
62.38.86.0/24     via 10.221.160.1 dev wan.837   # Private VoIP DNS (62.38.86.50 / 62.38.86.40)
62.38.87.0/24     via 10.221.160.1 dev wan.837
62.38.88.0/24     via 10.221.160.1 dev wan.837
```

### Critical Pitfall: Public vs Private `ngn.hol.net` DNS & Rebind Protection

If you query `sbcplo3a.ngn.hol.net` against public Internet DNS (e.g., `1.1.1.1` / `8.8.8.8`), it resolves to a public wildcard IP (`99.83.x.x` / `166.117.x.x`), which **cannot** register your VoIP line.

Querying Vodafone's private VoIP DNS (`62.38.86.50` over `wan.837`) returns the real private SBC records:
```text
_sip._udp.ngn.hol.net  SRV  10 50 5060 sbcplo3a.ngn.hol.net  ->  10.13.36.134
_sip._udp.ngn.hol.net  SRV  20 50 5060 sbcmto3b.ngn.hol.net  ->  10.14.35.135
```

Because `10.13.36.134` is an RFC1918 private address, OpenWrt `dnsmasq`'s default `rebind_protection=1` will **silently drop the answer** unless you whitelist `ngn.hol.net` in `/etc/config/dhcp`:

```sh
uci add_list dhcp.@dnsmasq[0].server='/ngn.hol.net/62.38.86.50'
uci add_list dhcp.@dnsmasq[0].server='/ngn.hol.net/62.38.86.40'
uci add_list dhcp.@dnsmasq[0].rebind_domain='ngn.hol.net'
uci commit dhcp
/etc/init.d/dnsmasq restart
```

This configuration survives `https-dns-proxy` (DoH) and `adblock-fast` restarts untouched.

---

## 3. Obtaining Your SIP Password from Vodafone Greece (EETT Regulation)

The stock ZTE ZXHN H268Q V7.0 Web UI displays `AuthUserName = sip:<LANDLINE>@ngn.hol.net` (AES-encrypted in the web session) but never exposes the SIP password in the standard `admin` interface (it is provisioned via TR-069 and stored inside the AES-256-CBC Payload Type 4 `config.bin`).

Under **Greek EETT Terminal Equipment Freedom regulations**, Vodafone Greece is legally required to supply your VoIP/SIP credentials upon request:
1. Call **13830** (or open Vodafone support chat -> Fixed Technical Support / 2nd Level).
2. Request your **SIP Password** (and confirmation of SIP Username & Outbound Proxy) for using your own router on your FTTH landline.
3. Once received, activate the trunk on your HH500V in one command:
   ```sh
   hh500v-voip-ctl set-vodafone '<SIP_PASSWORD>' 'sbcplo3a.ngn.hol.net' '<YOUR_LANDLINE>'
   hh500v-voip-ctl status
   ```
## Known issue: FXS port stops ringing / stops registering

The SDX55's embedded FXS SIP stack can get into a bad state: it answers
incoming INVITEs with "100 Trying" and never progresses (no ring, no
answer), or drops its registration with Asterisk entirely (new calls then
fail immediately with "No route to endpoint"). We saw this happen after
rapid repeated test calls and after unplugging/replugging the RJ11 phone
cable.

Recovery confirmed working: `AT+CFUN=1,1` over the AT port resets the
SDX55 baseband (this unit carries no SIM and does no cellular data, so
the reset does not touch the FTTH internet connection), then
`/etc/init.d/hh500v-voip restart` re-registers the FXS endpoint.

`scripts/hh500v-voip-watchdog` (installed at
`/usr/libexec/hh500v-voip-watchdog`, cron every 3 min) detects a missing
`hh500v_fxs` SIP contact and restarts the voice bridge automatically, so a
dropped registration self-heals without a reboot. It does NOT run the
AT+CFUN reset (too intrusive for an unattended job) - if restarting the
voice bridge doesn't bring the registration back, the AT+CFUN reset above
still has to be done by hand.

### Root Cause & Permanent Fix (Dec 2026, verified on `mhi_swip0` packet capture)

1. **`From: "Anonymous" <sip:anonymous@anonymous.invalid>` crashes the SDX55 SIP daemon:**
   Capturing `mhi_swip0` UDP `:5060` proved that sending an `INVITE` with an anonymous/non-numeric `From:` URI (e.g. `channel originate PJSIP/hh500v_fxs` without CallerID, or a real withheld/private caller from Vodafone) makes the SDX55 answer `100 Trying` and then **immediately hang its internal SIP stack** (stops replying to `CANCEL`, `OPTIONS`, and `REGISTER` until reset).
   - **Fix in `pjsip.conf` (`[hh500v_fxs]`):** set `from_domain=192.168.3.1`, `100rel=no`, `timers=no`, and `allow=alaw,ulaw` (prevents `anonymous.invalid`/WAN IP `From:` headers and eliminates `PRACK`/`100rel` issues during outbound `183 Session Progress` early media).
   - **Fix in `extensions.conf`:** sanitize empty/anonymous incoming `CALLERID(num)` in `[hh500v-ring]` to `"Private" <0000000000>` with `CALLERID(pres)=allowed`, and route ring tests through `[hh500v-test]` (`"MyHome Test" <100>`, 10s max, single-call guard).
2. **Non-destructive SIP stack restart (`AT+ZVOICETYPE=0,0` → `0,1`):**
   Toggling `hh500v-sdx at set ZVOICETYPE 0,0` → `sleep 2` → `0,1` cleanly sends `REGISTER (Expires: 0)` and re-registers `hh500v_fxs` within ~4 seconds without touching PCIe/MHI or dropping internet. Used in `hh500v-voip-watchdog` and MyHome's Full VoIP Reset.
3. **AT port (`/dev/ttyUSB1`) stability (`sdx_at.c`):**
   Clearing `HUPCL` on open/close and adding a `150 ms` post-command settle + trailing byte drain in `sdx_at.c` prevents consecutive AT queries (`hh500v-sdx status`) from wedging the SDX55 USB AT daemon.

## Trunk stops registering: check DNS first

Vodafone's SBC name (`sbcplo3a.ngn.hol.net`) only resolves to its private
10.x address through Vodafone's own DNS servers (the dnsmasq rule
`server=/ngn.hol.net/<vodafone dns>`). If `ngn.hol.net` is ever added to
adblock-fast's `allowed_domain`, adblock-fast writes
`server=/ngn.hol.net/#` into its servers file, which sends the lookup to the
public resolver instead. The name then resolves to a public address, the
REGISTER leaves through the internet instead of VLAN 837 and Vodafone never
answers (Asterisk logs "No response received" until it gives up with
"Maximum retries reached"). Do not put `ngn.hol.net` in `allowed_domain`.
Check with: `nslookup sbcplo3a.ngn.hol.net 127.0.0.1` (expect 10.13.36.134).

## Modem set commands rejected after boot or reset

Right after a boot or `AT+CFUN=1,1` the modem answers plain `ERROR` to
`AT+ZCIDMODE`, `AT+ZSIPSRV`, `AT+ZSIPACC` and `AT+ZVOICETYPE` until its
voice stack is ready. `hh500v-voip-ctl init` now retries each of them
(up to 20 times, 3 s apart) until the modem answers OK. A reset can also
leave the USB device failing with `can't set config #1, error -71`;
unbinding and rebinding the xhci controller
(`echo xhci-hcd.2.auto > /sys/bus/platform/drivers/xhci-hcd/unbind`, then
`bind`) brings it back. Once a reset made the whole router reboot, so avoid
`AT+CFUN=1,1` unless nothing else works.
