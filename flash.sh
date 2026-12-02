#!/bin/bash
# Flash a beacon with the file from Dashboard -> Beacons -> Flash file (firmware + that beacon's identity, from 0x0).
#   ./flash.sh ~/Downloads/B-0001-fw1.0.0.bin [/dev/cu.usbserial-120]
# Delete the downloaded file afterwards: it holds the beacon's secret.
set -e
FILE="$1"
PORT="${2:-$(ls /dev/cu.usbserial-* /dev/cu.wchusbserial* 2>/dev/null | head -1)}"
[ -f "$FILE" ] || { echo "usage: $0 <flash-file.bin> [port]"; exit 1; }
[ -n "$PORT" ] || { echo "No USB serial port found: plug the beacon into this computer"; exit 1; }
~/esp/venv/bin/python ~/esp/ESP8266_RTOS_SDK/components/esptool_py/esptool/esptool.py --chip esp8266 -p "$PORT" -b 460800 \
  write_flash --flash_mode keep --flash_size 4MB 0x0 "$FILE"
echo "Flashed $(basename "$FILE") on $PORT. Unplug it and plug it into the TV."
