# AlixerCam Ciao — CAM-S2
Scope frozen: native Thingino Ciao and Prudynt, MQTT Home Assistant discovery with TLS/PEM, and MQTT JPEG Preview. Continuous video remains RTSP/Frigate. No new features.

## Build artifacts
- Full 16 MiB BIN: recovery image, not the normal low-memory OTA.
- alixercam-rootfs.squashfs: native RootFS image.
- SHA256SUMS, firmware-manifest.json and commit.txt: integrity, layout and provenance.
- RootFS-only compatibility is not guaranteed by a successful build: compare the target's kernel and modules before installing.

## Native OTA (validated procedure)
Only for sonoff_s2_t23n_sc2336_atbm6012bx with the exact 16 MiB layout in the manifest.
1. Verify IMAGE_ID, /proc/mtd, original kernel, kernel/module ABI and artifact SHA-256.
2. Save an external private recovery backup of /dev/mtdblock6 (16 MiB); verify hash. It contains credentials. On Windows use cmd.exe binary redirection, not Windows PowerShell text redirection.
3. Transfer only the RootFS with scp -O to /tmp/alixercam-rootfs.squashfs; verify SHA-256 on camera.
4. Use original sysupgrade -x -B /tmp/alixercam-rootfs.squashfs. Do not interrupt power. The native backup option is not a substitute for the external copy.
5. Verify version, unchanged kernel hash, rootfs partition hash, MQTT, Preview and Frigate.
If a local overlay override exists, inspect it before updating: it may shadow new firmware files. Do not erase configuration or force a full flash to remove overrides.
Do not install an image if checks fail. Recovery may require physical access.

## Current baseline
Official Ciao 7d4a2a1 (2026-11-05); installed test build 75a4678 plus CGI/daemon overlays and stream2.jpeg_channel=1.
Preview is periodic JPEG over MQTT, not continuous video. Keep the second JPEG encoder disabled unless separately validated.
