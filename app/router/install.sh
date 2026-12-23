#!/bin/sh
# Runs ON THE ROUTER, interactively (it asks for the app password). Safe to run again.
set -e
cd "$(dirname "$0")"

WG_IF=wg_home
WG_NET=10.77.0
WG_PORT=51820

echo "== 1. Packages"
apk update
apk add rpcd-mod-ucode uhttpd-mod-ubus libustream-mbedtls px5g-mbedtls kmod-wireguard wireguard-tools qrencode

echo "== 2. Configuration backup -> /root/myhome-backup.tar.gz"
[ -f /root/myhome-backup.tar.gz ] || sysupgrade -b /root/myhome-backup.tar.gz

echo "== 3. Files"
mkdir -p /usr/share/rpcd/ucode /usr/share/rpcd/acl.d /usr/libexec /www/myhome /etc/myhome
chmod 700 /etc/myhome
cp myhome.uc /usr/share/rpcd/ucode/myhome.uc
cp acl.json /usr/share/rpcd/acl.d/myhome.json
cp collect.sh /usr/libexec/myhome-collect
cp myhome.init /etc/init.d/myhome
cp speedtest.sh /usr/libexec/myhome-speedtest
chmod 755 /usr/libexec/myhome-collect /usr/libexec/myhome-speedtest /etc/init.d/myhome
cp ../web/index.html ../web/app.js ../web/style.css /www/myhome/
for f in /usr/libexec/myhome-speedtest /usr/share/rpcd/ucode/myhome.uc /usr/share/rpcd/acl.d/myhome.json /usr/libexec/myhome-collect /etc/init.d/myhome /www/myhome/ /etc/myhome/ /etc/uhttpd.crt /etc/uhttpd.key; do
	grep -qxF "$f" /etc/sysupgrade.conf 2>/dev/null || echo "$f" >> /etc/sysupgrade.conf
done

echo "== 4. App user"
if [ "$(uci -q get rpcd.myhome.username)" != myhome ] || [ "$1" = "--new-password" ]; then
	while :; do
		printf 'Choose a password for the app (10+ characters): '; read -r -s p1; echo
		printf 'Repeat it: '; read -r -s p2; echo
		[ "$p1" = "$p2" ] && [ ${#p1} -ge 10 ] && break
		echo 'Passwords differ or are too short, try again.'
	done
	hash=$(uhttpd -m "$p1")
	unset p1 p2
	uci -q delete rpcd.myhome || true
	uci set rpcd.myhome=login
	uci set rpcd.myhome.username=myhome
	uci set rpcd.myhome.password="$hash"
	uci add_list rpcd.myhome.read=myhome
	uci add_list rpcd.myhome.write=myhome
	uci commit rpcd
fi

echo "== 5. HTTPS"
uci -q get uhttpd.main.listen_https >/dev/null || {
	uci add_list uhttpd.main.listen_https='0.0.0.0:443'
	uci add_list uhttpd.main.listen_https='[::]:443'
}
uci set uhttpd.main.redirect_https='0'
uci commit uhttpd

echo "== 6. Telemetry and blocking service"
grep -q myhome-collect /etc/crontabs/root 2>/dev/null || echo '* * * * * /usr/libexec/myhome-collect' >> /etc/crontabs/root
/etc/init.d/cron enable
/etc/init.d/cron restart
/etc/init.d/myhome enable
/etc/init.d/myhome start

echo "== 7. Remote access (WireGuard)"
umask 077
if ! uci -q get network.$WG_IF >/dev/null; then
	server_key=$(wg genkey)
	phone_key=$(wg genkey)
	psk=$(wg genpsk)
	server_pub=$(echo "$server_key" | wg pubkey)
	phone_pub=$(echo "$phone_key" | wg pubkey)

	uci set network.$WG_IF=interface
	uci set network.$WG_IF.proto=wireguard
	uci set network.$WG_IF.private_key="$server_key"
	uci set network.$WG_IF.listen_port="$WG_PORT"
	uci add_list network.$WG_IF.addresses="$WG_NET.1/24"

	uci set network.myhome_phone=wireguard_$WG_IF
	uci set network.myhome_phone.description=phone
	uci set network.myhome_phone.public_key="$phone_pub"
	uci set network.myhome_phone.preshared_key="$psk"
	uci add_list network.myhome_phone.allowed_ips="$WG_NET.2/32"

	# The tunnel is treated like the home network
	lan_zone=$(uci show firewall | sed -n "s/^\(firewall\.[^=]*\)\.name='lan'$/\1/p" | head -n 1)
	uci add_list "$lan_zone.network=$WG_IF"

	uci set firewall.myhome_wg=rule
	uci set firewall.myhome_wg.name='Allow-MyHome-WireGuard'
	uci set firewall.myhome_wg.src=wan
	uci set firewall.myhome_wg.proto=udp
	uci set firewall.myhome_wg.dest_port="$WG_PORT"
	uci set firewall.myhome_wg.target=ACCEPT

	wan_ip=$(ubus call network.interface.wan status | jsonfilter -e '@["ipv4-address"][0].address')
	cat > /root/myhome-phone.conf <<CONF
[Interface]
PrivateKey = $phone_key
Address = $WG_NET.2/32

[Peer]
PublicKey = $server_pub
PresharedKey = $psk
Endpoint = $wan_ip:$WG_PORT
AllowedIPs = $WG_NET.1/32, 192.168.1.0/24
PersistentKeepalive = 25
CONF
	uci commit network
	uci commit firewall
fi

/etc/init.d/rpcd restart
/etc/init.d/uhttpd restart
/etc/init.d/network reload
/etc/init.d/firewall reload
sleep 3

echo
echo "================ DONE ================"
if [ -f /root/myhome-phone.conf ]; then
	echo "Scan this in the WireGuard app on your phone (+ -> Scan from QR code)."
	echo "It contains your private key: do not share or screenshot it."
	qrencode -t ansiutf8 < /root/myhome-phone.conf
fi
echo "Router certificate fingerprint (the app shows it on first connect, they must match):"
openssl x509 -inform der -in /etc/uhttpd.crt -noout -fingerprint -sha256 2>/dev/null \
	|| sha256sum /etc/uhttpd.crt | cut -c1-64 | tr a-f A-F | sed 's/../&:/g; s/:$//'
