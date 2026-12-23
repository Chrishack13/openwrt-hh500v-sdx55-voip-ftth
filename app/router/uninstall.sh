#!/bin/sh
# Removes the app and its remote access from the router.
/etc/init.d/myhome stop; /etc/init.d/myhome disable
rm -f /usr/share/rpcd/ucode/myhome.uc /usr/share/rpcd/acl.d/myhome.json /usr/libexec/myhome-collect /usr/libexec/myhome-speedtest /etc/init.d/myhome /root/myhome-phone.conf
rm -rf /www/myhome /etc/myhome
sed -i '/myhome/d' /etc/crontabs/root /etc/sysupgrade.conf
uci -q delete rpcd.myhome
uci -q delete network.myhome_phone
uci -q delete network.wg_home
uci -q delete firewall.myhome_wg
for z in $(uci show firewall | sed -n "s/^\(firewall\.[^=]*\)\.name='lan'$/\1/p"); do uci -q del_list "$z.network=wg_home"; done
uci commit
/etc/init.d/cron restart; /etc/init.d/rpcd restart; /etc/init.d/network reload; /etc/init.d/firewall reload
echo "MyHome removed."
