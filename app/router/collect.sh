#!/bin/sh
# Runs every minute from cron. Keeps 24 h of samples in RAM (/tmp), no flash wear.
F=/tmp/myhome-history
S=/sys/class/net/pppoe-wan/statistics
ping_ms=$(ping -c 1 -W 2 1.1.1.1 2>/dev/null | sed -n 's/.*time=\([0-9.]*\).*/\1/p')
temp=$(cat /sys/class/thermal/thermal_zone*/temp 2>/dev/null | sort -n | tail -n 1)
[ "${temp:-0}" -gt 1000 ] && temp=$((temp / 1000))
mem=$(awk '/MemAvailable/ {print $2}' /proc/meminfo)
echo "$(date +%s) $(cat $S/rx_bytes 2>/dev/null || echo 0) $(cat $S/tx_bytes 2>/dev/null || echo 0) ${ping_ms:--1} ${temp:-0} ${mem:-0}" >> $F
tail -n 1440 $F > $F.tmp && mv $F.tmp $F
