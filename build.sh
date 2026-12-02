#!/bin/bash
# Build the beacon firmware with ESP8266_RTOS_SDK v3.4 (ESP-IDF for ESP8266), installed in ~/esp (see README.md).
# The SDK's CMake scripts break on paths with spaces ("Tv Ad"), so the sources are copied to ~/esp/tvad-beacon first.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK=~/esp/tvad-beacon
export IDF_PATH=~/esp/ESP8266_RTOS_SDK
export PATH=~/esp/xtensa-lx106-elf/bin:~/esp/venv/bin:$PATH
mkdir -p "$WORK"
rsync -a --delete --exclude build --exclude dist "$HERE/" "$WORK/src/"
cd "$WORK/src"
rm -f sdkconfig  # always rebuilt from sdkconfig.defaults
python "$IDF_PATH/tools/idf.py" -B "$WORK/build" "${@:-build}"
# The three images, and tvad_beacon-full.bin: all three merged from 0x0 (gaps 0xFF). That one file is what
# Dashboard -> Beacons -> Firmware takes; the backend appends each beacon's identity block at 0x100000.
mkdir -p "$HERE/dist"
cp "$WORK/build/bootloader/bootloader.bin" "$WORK/build/partition_table/partition-table.bin" "$WORK/build/tvad_beacon.bin" "$HERE/dist/"
python - "$HERE/dist" <<'PY'
import sys, os
d = sys.argv[1]
parts = [(0x0, 'bootloader.bin'), (0x8000, 'partition-table.bin'), (0x10000, 'tvad_beacon.bin')]
out = bytearray()
for off, name in parts:
    data = open(os.path.join(d, name), 'rb').read()
    out += b'\xff' * (off - len(out)) + data
assert len(out) <= 0x100000, 'firmware runs into the beacon config block'
open(os.path.join(d, 'tvad_beacon-full.bin'), 'wb').write(out)
PY
ls -l "$HERE/dist"
