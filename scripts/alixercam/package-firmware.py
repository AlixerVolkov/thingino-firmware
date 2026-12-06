#!/usr/bin/env python3
"""Extract the native SquashFS OTA image for the exact CAM-S2 flash layout."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import zlib
import lzma

LAYOUT = {"boot": (0x0, 0x50000), "env": (0x50000, 0x10000),
          "backup": (0x60000, 0x10000), "kernel": (0x70000, 0x190000),
          "rootfs": (0x200000, 0x590000), "data": (0x790000, 0x870000)}
BOARD = "sonoff_s2_t23n_sc2336_atbm6012bx"

def sha(data):
    return hashlib.sha256(data).hexdigest()

def require(condition, message):
    if not condition:
        raise ValueError(message)

def extract(data):
    require(len(data) == 0x1000000, "Expected exactly 16 MiB")
    parts = {k: data[o:o+n] for k, (o, n) in LAYOUT.items()}
    k = parts['kernel']
    magic, hcrc, stamp, size, load, entry, dcrc, os, arch, typ, comp = struct.unpack_from('>7I4B', k)
    require(magic == 0x27051956 and (os, arch, typ, comp) == (5, 5, 2, 3), 'Unexpected kernel format')
    require(0 < size <= len(k)-64, 'Kernel exceeds partition')
    require(zlib.crc32(k[:4]+b'\0'*4+k[8:64]) == hcrc, 'Kernel header CRC mismatch')
    require(zlib.crc32(k[64:64+size]) == dcrc, 'Kernel payload CRC mismatch')
    raw_kernel = lzma.decompress(k[64:64+size], format=lzma.FORMAT_ALONE)
    r = parts['rootfs']
    require(r[:4] == b'hsqs', 'Missing SquashFS magic at expected offset')
    major, minor = struct.unpack_from('<HH', r, 28)
    require((major, minor) == (4, 0), 'Unexpected SquashFS version')
    used = struct.unpack_from('<Q', r, 40)[0]
    aligned = (used+4095)//4096*4096
    require(96 <= used <= aligned <= len(r), 'RootFS exceeds partition')
    require(all(x == 255 for x in r[aligned:]), 'Unexpected data after aligned SquashFS')
    rootfs = r[:aligned]
    manifest = {'board': BOARD, 'full_image_sha256': sha(data),
                'rootfs_image_sha256': sha(rootfs), 'rootfs_image_bytes': len(rootfs),
                'squashfs_bytes_used': used, 'kernel_uncompressed_sha256': sha(raw_kernel),
                'partitions': {name: {'offset': o, 'size': n, 'sha256': sha(parts[name])}
                               for name, (o, n) in LAYOUT.items()}}
    return rootfs, manifest

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('firmware', type=Path)
    p.add_argument('output', type=Path)
    args = p.parse_args()
    rootfs, manifest = extract(args.firmware.read_bytes())
    args.output.mkdir(parents=True, exist_ok=True)
    (args.output / 'alixercam-rootfs.squashfs').write_bytes(rootfs)
    (args.output / 'firmware-manifest.json').write_text(json.dumps(manifest, indent=2)+'\n')
    print(json.dumps(manifest, indent=2))

if __name__ == '__main__':
    main()
