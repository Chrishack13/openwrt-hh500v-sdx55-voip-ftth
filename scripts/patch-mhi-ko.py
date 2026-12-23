#!/usr/bin/env python3
"""
patch-mhi-ko.py — Reproducible 1-byte PCI match table patcher for OpenWrt mhi_pci_generic.ko

In upstream Linux (6.18+), drivers/bus/mhi/host/pci_generic.c matches the TCL LINKHUB HH500V
Qualcomm SDX55 modem (PCI 17cb:0306, subsystem 17cb:010c) to `foxconn-sdx55`, which omits
MHI channels IP_SW0 (46/47 -> mhi_swip0), IPCR (20/21 -> qrtr-mhi), and QMI (14/15).

Patching `subdevice` in that single struct pci_device_id entry from 0x010c -> 0x01ff makes
pci_match_id() fall through to mainline Linux's built-in `qcom-sdx55m` entry, which shares
identical BAR/DMA/MRU settings and exposes all 14 MHI channels required for RJ11 VoIP/SIP.

Usage:
    python3 patch-mhi-ko.py /path/to/mhi_pci_generic.ko /path/to/mhi_pci_generic_patched.ko
"""

import hashlib
import sys
from pathlib import Path

# 64-bit little-endian struct pci_device_id prefix:
#   vendor=0x17cb, device=0x0306, subvendor=0x17cb, subdevice=0x010c
PATTERN_ORIG = bytes.fromhex("cb17000006030000cb1700000c010000")
PATTERN_NEW  = bytes.fromhex("cb17000006030000cb170000ff010000")


def main() -> int:
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <input_mhi_pci_generic.ko> <output_patched.ko>", file=sys.stderr)
        return 2

    src = Path(sys.argv[1])
    dst = Path(sys.argv[2])
    data = bytearray(src.read_bytes())

    matches = []
    start = 0
    while True:
        idx = data.find(PATTERN_ORIG, start)
        if idx == -1:
            break
        matches.append(idx)
        start = idx + 1

    if len(matches) != 1:
        print(f"ERROR: Expected exactly 1 PCI_DEVICE_SUB(17cb:0306/17cb:010c) entry, found {len(matches)}.", file=sys.stderr)
        return 1

    off = matches[0]
    patch_byte_off = off + 12
    print(f"Found PCI_DEVICE_SUB(17cb:0306 / 17cb:010c) at offset 0x{off:x}")
    print(f"Patching byte 0x{patch_byte_off:x}: 0x{data[patch_byte_off]:02x} -> 0xff")

    orig_md5 = hashlib.md5(data).hexdigest()
    data[off : off + len(PATTERN_NEW)] = PATTERN_NEW
    new_md5 = hashlib.md5(data).hexdigest()

    dst.write_bytes(data)
    print(f"Original MD5: {orig_md5}")
    print(f"Patched  MD5: {new_md5}")
    print(f"Wrote {len(data)} bytes to {dst}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())