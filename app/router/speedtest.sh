#!/bin/sh
# Line speed test, run on demand (app button) or hourly from cron if enabled.
# About 8 s per direction. Speed is read from the WAN byte counters.
# At 300/150 Mbps one run moves roughly 0.5 GB.
RESULT=/tmp/myhome-speed.json
HISTORY=/tmp/myhome-speed-history
LOCK=/tmp/myhome-speed.lock
UP_FILE=/tmp/myhome-speed.up
STATS=/sys/class/net/pppoe-wan/statistics
SECONDS_MEASURED=8

# one run at a time; a lock older than 3 minutes is left over from a crash
[ -d $LOCK ] && [ -n "$(find $LOCK -maxdepth 0 -mmin +3 2>/dev/null)" ] && rmdir $LOCK
mkdir $LOCK 2>/dev/null || exit 0

PIDS=
cleanup() {
	rm -f $LOCK/go $UP_FILE
	[ -n "$PIDS" ] && kill $PIDS 2>/dev/null
	rmdir $LOCK 2>/dev/null
}
trap cleanup EXIT
trap 'exit 1' INT TERM

echo "{\"state\":\"running\",\"time\":$(date +%s)}" > $RESULT

mbps() { # $1 = rx_bytes or tx_bytes
	sleep 3 # let TCP ramp up first
	a=$(cat $STATS/$1)
	sleep $SECONDS_MEASURED
	b=$(cat $STATS/$1)
	awk -v a="$a" -v b="$b" -v s=$SECONDS_MEASURED 'BEGIN { printf "%.1f", (b - a) * 8 / s / 1000000 }'
}

ping_ms=$(ping -c 3 -W 2 1.1.1.1 2>/dev/null | sed -n 's#.*= [0-9.]*/\([0-9.]*\)/.*#\1#p')

for url in https://proof.ovh.net/files/10Gb.dat https://fsn1-speed.hetzner.com/10GB.bin; do
	for i in 1 2; do
		uclient-fetch -q -T 10 -O /dev/null "$url" 2>/dev/null &
		PIDS="$PIDS $!"
	done
done
down=$(mbps rx_bytes)
kill $PIDS 2>/dev/null
PIDS=
sleep 1

dd if=/dev/zero of=$UP_FILE bs=1M count=5 2>/dev/null
touch $LOCK/go
for i in 1 2 3 4; do
	(while [ -f $LOCK/go ]; do
		uclient-fetch -q -T 10 -O /dev/null --post-file=$UP_FILE https://speed.cloudflare.com/__up 2>/dev/null || sleep 1
	done) &
done
up=$(mbps tx_bytes)
rm -f $LOCK/go
wait

now=$(date +%s)
echo "{\"state\":\"done\",\"time\":$now,\"down\":$down,\"up\":$up,\"ping\":${ping_ms:-null}}" > $RESULT
echo "$now $down $up ${ping_ms:--1}" >> $HISTORY
tail -n 48 $HISTORY > $HISTORY.tmp && mv $HISTORY.tmp $HISTORY
logger -t myhome "speed test: down $down Mbps, up $up Mbps"
