#!/bin/bash
# Set up an ESP32-C3 / ESP8685 beacon with the two files from Dashboard -> Beacons -> Flash file:
#   1. flash the firmware + identity file at 0x0,
#   2. burn the key file into a free eFuse key block, purpose HMAC_UP (read- and write-protected: nothing can read
#      it back, the chip's HMAC unit signs with it). Burning CANNOT be undone; espefuse asks you to type BURN.
#
#   Beacon/c3/provision.sh ~/Downloads/B-0002-fw2.0.0.bin ~/Downloads/B-0002-hmac-key.bin [/dev/cu.usbserial-10]
#   Beacon/c3/provision.sh ~/Downloads/B-0002-fw2.0.1.bin            (reflash only: the key is already in the chip)
#
# Boards whose BOOT pin is not wired to the USB chip: hold BOOT while the script connects.
# Delete the key file afterwards.
set -e
IMAGE="$1"; KEY="$2"; PORT="$3"
if [ -n "$KEY" ] && [ ! -f "$KEY" ] && [ -z "$PORT" ]; then PORT="$KEY"; KEY=""; fi
PORT="${PORT:-$(ls /dev/cu.usbserial-* /dev/cu.wchusbserial* 2>/dev/null | head -1)}"
[ -f "$IMAGE" ] || { echo "usage: $0 <flash-file.bin> [key-file.bin] [port]"; exit 1; }
[ -n "$PORT" ] || { echo "No USB serial port found: plug the beacon into this computer"; exit 1; }
[ -z "$KEY" ] || [ "$(wc -c < "$KEY" | tr -d ' ')" = 32 ] || { echo "$KEY is not a 32-byte key file"; exit 1; }

export IDF_TOOLS_PATH=~/esp/idf-tools
. ~/esp/esp-idf-v5.3/export.sh > /dev/null
HERE="$(cd "$(dirname "$0")" && pwd)"

echo "== Flashing $(basename "$IMAGE") on $PORT (hold BOOT if it does not connect)"
esptool.py --chip esp32c3 -p "$PORT" -b 460800 --after no_reset write_flash --flash_mode keep --flash_size 4MB 0x0 "$IMAGE"

if [ -n "$KEY" ]; then
  # A free key block: purpose USER and still all zeros. Refuse if an HMAC_UP key is already burned.
  BLOCK=$(espefuse.py --chip esp32c3 -p "$PORT" --before no_reset summary --format json 2>/dev/null | python -c '
import json, sys
text = sys.stdin.read(); e = json.loads(text[text.index("{"):])
for n in range(6):
    if e[f"KEY_PURPOSE_{n}"]["value"] == "HMAC_UP": print("HAS_KEY"); sys.exit()
for n in range(6):
    if e[f"KEY_PURPOSE_{n}"]["value"] == "USER" and not any(e[f"BLOCK_KEY{n}"]["value"].replace("00", "").replace(" ", "")):
        print(f"BLOCK_KEY{n}"); sys.exit()
print("FULL")')
  case "$BLOCK" in
    HAS_KEY) echo "This chip already has an HMAC key burned. Use the beacon it was made for, or another board."; exit 1 ;;
    FULL|"") echo "No free eFuse key block on this chip."; exit 1 ;;
  esac
  echo "== Burning the key into $BLOCK (purpose HMAC_UP). This is permanent."
  espefuse.py --chip esp32c3 -p "$PORT" --before no_reset burn_key "$BLOCK" "$KEY" HMAC_UP
fi

esptool.py --chip esp32c3 -p "$PORT" --before no_reset --after hard_reset read_mac > /dev/null
sleep 1.5
python "$HERE/check.py" "$PORT"
echo "Done. Delete the key file, unplug the beacon and plug it into the TV."
