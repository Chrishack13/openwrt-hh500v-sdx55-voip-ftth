#!/bin/sh
# Configure isolated Vodafone Greece VoIP DNS (coexists cleanly with DoH + adblock-fast)
uci -q del_list dhcp.@dnsmasq[0].server='/ngn.hol.net/62.38.86.50'
uci -q del_list dhcp.@dnsmasq[0].server='/ngn.hol.net/62.38.86.40'
uci add_list dhcp.@dnsmasq[0].server='/ngn.hol.net/62.38.86.50'
uci add_list dhcp.@dnsmasq[0].server='/ngn.hol.net/62.38.86.40'
uci set dhcp.@dnsmasq[0].rebind_protection='1'
uci -q del_list dhcp.@dnsmasq[0].rebind_domain='ngn.hol.net'
uci add_list dhcp.@dnsmasq[0].rebind_domain='ngn.hol.net'
uci commit dhcp
/etc/init.d/dnsmasq restart