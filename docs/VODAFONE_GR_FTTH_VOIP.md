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