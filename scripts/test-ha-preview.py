#!/usr/bin/env python3
"""Exercise the actual preview loop with isolated simulated camera/MQTT calls."""
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[1]
src = (root / "package/thingino-ha/files/ha-daemon").read_text()
a = src.index("\trun_camera_snapshot() {")
b = src.index("\n\trun_camera_snapshot &", a)
worker = src[a:b].strip()
for old, new in [
    ("while true; do", "for iteration in 1 2; do"),
    ("/proc/meminfo", '"$TEST_DIR/meminfo"'),
    ("/tmp/ha_snap.XXXXXX", '"$TEST_DIR/ha_snap.XXXXXX"'),
]:
    assert worker.count(old) == 1, old
    worker = worker.replace(old, new)

setup = r'''set -eu
D=$(mktemp -d)
trap 'rm -rf "$D"' EXIT
export TEST_DIR="$D" HA_CAMERA_ID=test CAMERA_INTERVAL=30
mkdir "$D/bin"
export PATH="$D/bin:$PATH"
cat > "$D/bin/prudyntctl" <<'EOF'
#!/bin/sh
echo capture >> "$TEST_DIR/calls"
case "$TEST_MODE" in
  fail) exit 1 ;;
  timeout) sleep 9 ;;
  invalid) printf 'not-jpeg' ;;
  large) printf '\377\330'; head -c 600000 /dev/zero ;;
  *) printf '\377\330\377\331' ;;
esac
EOF
cat > "$D/bin/mock_pub" <<'EOF'
#!/bin/sh
echo publish >> "$TEST_DIR/calls"
[ "$TEST_MODE" != publishfail ]
EOF
chmod +x "$D/bin/"*
ha_mpub_cmd() { printf mock_pub; }
_sq() { printf "'%s'" "$1"; }
sleep() { printf 'sleep %s\n' "$1" >> "$TEST_DIR/calls"; }
logger() { printf '%s\n' "$*" >> "$TEST_DIR/log"; }
'''
checks = r'''
for mode in success lowmem invalid large fail publishfail timeout; do
 export TEST_MODE=$mode
 : > "$D/calls"; : > "$D/log"
 if [ "$mode" = lowmem ]; then echo 'MemAvailable: 1000 kB' > "$D/meminfo"; else echo 'MemAvailable: 16000 kB' > "$D/meminfo"; fi
 run_camera_snapshot
 test -z "$(find "$D" -maxdepth 1 -name 'ha_snap.*' -print)"
 case "$mode" in
 success) test "$(grep -c '^publish$' "$D/calls")" = 2 ;;
 lowmem) ! grep -q '^capture$' "$D/calls"; grep -q 'sleep 300' "$D/calls" ;;
 publishfail) test "$(grep -c '^publish$' "$D/calls")" = 2; grep -q 'sleep 300' "$D/calls" ;;
 *) ! grep -q '^publish$' "$D/calls"; grep -q 'sleep 300' "$D/calls" ;;
 esac
 printf 'PASS %s\n' "$mode"
done
'''
subprocess.run(["sh", "-c", setup + "\n" + worker + "\n" + checks], check=True, timeout=60)
