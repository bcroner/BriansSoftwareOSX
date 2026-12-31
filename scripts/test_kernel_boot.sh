#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Boots build/bosx-kernel.iso in QEMU, types commands over the serial port, checks the replies.
set -euo pipefail
cd "$(dirname "$0")/.."
VERSION="$(sed -n 's/^#define BOSX_VERSION "\(.*\)"/\1/p' frameworks/Foundation/include/BSVersion.hpp)"
LOG=build/qemu_serial.log
IN=build/qemu_serial.in
rm -f "$LOG" "$IN"; : > "$LOG"; mkfifo "$IN"

qemu-system-x86_64 -cdrom build/bosx-kernel.iso -display none -no-reboot -serial stdio -monitor none < "$IN" > "$LOG" 2>&1 &
QEMU=$!
exec 3> "$IN"
trap 'kill "$QEMU" 2>/dev/null || true; rm -f "$IN"' EXIT

expect() {
  for _ in $(seq 1 300); do
    if grep -qF -- "$1" "$LOG"; then echo "ok: $1"; return 0; fi
    kill -0 "$QEMU" 2>/dev/null || break
    sleep 0.2
  done
  echo "MISSING: $1" >&2; echo "--- serial log ---" >&2; cat "$LOG" >&2; exit 1
}

expect "BriansSoftwareOSX Kernel v${VERSION}"
expect "Interrupts: OK"
expect "Timer: OK"
expect "Mach IPC self-test: PASS"
expect "Kernel ready."
printf 'mxx\177\177em\r' >&3
expect "bosx-kernel> m"
printf 'bogus\r' >&3
expect "Unknown command: bogus"
printf 'halt\r' >&3
expect "Halted."
if grep -qE 'PANIC|FAIL' "$LOG"; then cat "$LOG" >&2; exit 1; fi
echo "Kernel boot test passed."
