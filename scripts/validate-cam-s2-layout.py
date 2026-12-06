#!/usr/bin/env python3
"""Fail closed unless the candidate matches the measured CAM-S2 flash layout."""
import pathlib
import struct
import sys

board = "sonoff_s2_t23n_sc2336_atbm6012bx"
expected = "mtdparts=jz_sfc:320k(boot),64k(env),64k(backup),1600k(kernel),5696k(rootfs),8640k(data),16384k@0(all)"
directory = pathlib.Path(sys.argv[1])
report = (directory / (board + ".md")).read_text()
if not all(prefix + expected in report.splitlines() for prefix in ("- Generated: ", "- In U-Boot: ")):
    raise SystemExit("Generated partition layout differs from installed CAM-S2: no OTA approval")
image = (directory / ("thingino-" + board + ".bin")).read_bytes()
assert len(image) == 16 * 1024 * 1024, "Incorrect flash size"
for name, offset, maximum in [
    ("u-boot-with-tpl-lzma.bin", 0x000000, 320 * 1024),
    ("u-boot-env.bin", 0x050000, 64 * 1024),
    ("uImage", 0x070000, 1600 * 1024),
    ("rootfs.squashfs", 0x200000, 5696 * 1024),
    ("data.jffs2", 0x790000, 8640 * 1024),
]:
    data = (directory / name).read_bytes()
    assert 0 < len(data) <= maximum, f"{name}: partition overflow"
    assert image[offset:offset+len(data)] == data, f"{name}: content mismatch"
    print(f"PASS {name}: {len(data)} bytes at {offset:#x}")
assert expected.encode() + b"\0" in image[0x050000:0x060000], "Embedded boot environment MTD layout differs"
root = (directory / "rootfs.squashfs").read_bytes()
assert root[:4] == b"hsqs", "Incorrect SquashFS signature"
assert 96 <= struct.unpack_from("<Q", root, 40)[0] <= len(root), "Invalid SquashFS bytes_used"
print("PASS: candidate matches measured CAM-S2 layout; runtime validation remains required")
