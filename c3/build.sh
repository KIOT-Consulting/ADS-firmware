#!/bin/bash
# Build the ESP32-C3 / ESP8685 beacon firmware with ESP-IDF v5.3 (~/esp/esp-idf-v5.3, tools in ~/esp/idf-tools).
# ESP-IDF's CMake breaks on the space in "Tv Ad", so the sources are copied to ~/esp/tvad-beacon-c3 first.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK=~/esp/tvad-beacon-c3
export IDF_TOOLS_PATH=~/esp/idf-tools
. ~/esp/esp-idf-v5.3/export.sh > /dev/null
mkdir -p "$WORK"
rsync -a --delete --exclude build --exclude dist "$HERE/" "$WORK/src/"
cd "$WORK/src"
rm -f sdkconfig  # always rebuilt from sdkconfig.defaults
idf.py -B "$WORK/build" "${@:-build}"
# Same as the ESP8266 build: tvad_beacon_c3-full.bin = bootloader + partition table + app merged from 0x0 (gaps 0xFF).
# Dashboard -> Beacons -> Firmware takes that file; the backend adds each beacon's identity block at 0x100000.
mkdir -p "$HERE/dist"
cp "$WORK/build/bootloader/bootloader.bin" "$WORK/build/partition_table/partition-table.bin" "$WORK/build/tvad_beacon_c3.bin" "$HERE/dist/"
python - "$HERE/dist" <<'PY'
import sys, os
d = sys.argv[1]
parts = [(0x0, 'bootloader.bin'), (0x8000, 'partition-table.bin'), (0x10000, 'tvad_beacon_c3.bin')]
out = bytearray()
for off, name in parts:
    data = open(os.path.join(d, name), 'rb').read()
    out += b'\xff' * (off - len(out)) + data
assert len(out) <= 0x100000, 'firmware runs into the beacon identity block'
open(os.path.join(d, 'tvad_beacon_c3-full.bin'), 'wb').write(out)
PY
ls -l "$HERE/dist"
