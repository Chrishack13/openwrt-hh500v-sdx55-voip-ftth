#!/bin/sh
# patch-mhi-ko.sh — Zero-dependency OpenWrt/BusyBox 1-byte ELF patcher for mhi_pci_generic.ko
# Routes PCI 17cb:0306 sub 17cb:010c from foxconn-sdx55 to mainline qcom-sdx55m (exposes mhi_swip0).
#
# Usage: sh patch-mhi-ko.sh /root/mhi_pci_generic.ko.orig /lib/modules/$(uname -r)/mhi_pci_generic.ko

set -e

SRC="$1"
DST="$2"

if [ -z "$SRC" ] || [ -z "$DST" ] || [ ! -f "$SRC" ]; then
  echo "Usage: $0 <orig_mhi_pci_generic.ko> <output_mhi_pci_generic.ko>" >&2
  exit 2
fi

# Locate 16-byte LE64 pattern: cb170000 06030000 cb170000 0c010000
HEX=$(hexdump -ve '1/1 "%02x"' "$SRC")
PAT="cb17000006030000cb1700000c010000"

PREFIX="${HEX%%$PAT*}"
if [ "$PREFIX" = "$HEX" ]; then
  echo "ERROR: PCI_DEVICE_SUB(17cb:0306/17cb:010c) not found in $SRC" >&2
  exit 1
fi

OFF=$(( ${#PREFIX} / 2 ))
PATCH_OFF=$(( OFF + 12 ))

echo "Found PCI_DEVICE_SUB(17cb:0306/17cb:010c) at byte offset $OFF (patching byte $PATCH_OFF: 0x0c -> 0xff)"
cp "$SRC" "$DST"
printf '\377' | dd of="$DST" bs=1 seek="$PATCH_OFF" count=1 conv=notrunc 2>/dev/null

echo "Original MD5: $(md5sum "$SRC" | awk '{print $1}')"
echo "Patched  MD5: $(md5sum "$DST" | awk '{print $1}')"