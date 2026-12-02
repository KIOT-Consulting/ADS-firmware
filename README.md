# Beacon: USB presence beacon (ESP8266)

A small ESP8266 board plugged into a TV's USB port. It proves the TV is where it should be: every 5 minutes the
TV app gets a one-time challenge from the backend, the beacon signs it with its secret, and the backend checks
the signature. Nothing is shown on screen: the TV hides the signed 6-digit code in every screenshot as an invisible
watermark (like SynthID), the server reads it back from the pixels, and the dashboard marks the screenshot
**verified** when it carries a code this beacon signed for that screen (see `Backend/packages/shared/src/watermark.ts`).

The backend is the source of truth: it creates each beacon (code `B-0001`, ref, 256-bit secret), stores the
firmware, and builds the one file that is flashed. The firmware itself holds no identity or secret.

## Hardware
- ESP8266EX board with a CH340 USB-serial chip (`1a86:7523`), 4 MB flash. Tested: NodeMCU-style board, MAC f4:cf:a2:e0:25:38.
- No Wi-Fi is used: the beacon talks only to the TV over USB, and the TV relays to the backend.

## Protocol (USB serial, 115200 8N1, one JSON object per line)
```
TV -> {"op":"info"}
   <- {"op":"info","beaconId":"B-0001","ref":"R7K2QXDM","fw":"1.0.0","mac":"…","ctr":12,"screen":"HYD-0005","provisioned":true}
TV -> {"op":"sign","nonce":"<32 hex from the server>","ts":1764170000,"screen":"HYD-0005"}
   <- {"op":"sig","beaconId":"B-0001","ref":"…","nonce":"…","ts":…,"screen":"HYD-0005","ctr":13,"sig":"<64 hex>","code":"482913"}
errors: {"op":"error","code":"not_provisioned|bad_request|bad_json|unknown_op|too_long"}
```
`sig = HMAC-SHA256(secret, "tvad-beacon-v1|beaconId|ref|nonce|ts|screen|ctr")`, `code = first 4 bytes of sig mod 1 000 000`.
`ctr` is kept in NVS and only grows; the backend refuses a counter that goes backwards (replay or cloned board).
DTR/RTS must stay off (on these boards they reset the chip). Lines that are not JSON (ROM boot text) are ignored.

## Flash layout (`partitions.csv`)
| Offset | What |
|---|---|
| 0x0 | bootloader |
| 0x8000 | partition table |
| 0x9000 | NVS (counter, last screen) |
| 0x10000 | app |
| 0x100000 | `beacon` block: `"TVADBCN1"`, u16 length, JSON `{beaconId, ref, secret}`, u32 CRC32 (written by the backend) |

## Build (ESP8266_RTOS_SDK v3.4 = ESP-IDF for the ESP8266; no Arduino)
One-time setup in `~/esp` (about 0.4 GB):
```
git clone --depth 1 --branch v3.4 --recurse-submodules --shallow-submodules https://github.com/espressif/ESP8266_RTOS_SDK.git
#   (the CoAP DTLS submodule no longer downloads; it is not needed: skip it with
#    git -c submodule."components/coap/libcoap".update=none submodule update --init --depth 1)
curl -LO https://dl.espressif.com/dl/xtensa-lx106-elf-gcc8_4_0-esp-2020r3-macos.tar.gz && tar xzf xtensa-*.tar.gz
python3.11 -m venv venv && venv/bin/pip install -r ESP8266_RTOS_SDK/requirements.txt
```
Then `./build.sh`. It copies the sources to `~/esp/tvad-beacon` (the SDK breaks on the space in "Tv Ad") and writes
`dist/tvad_beacon-full.bin`: bootloader + partition table + app merged from 0x0. Bump `FW_VERSION` in `main/main.c`.

## Deploy a beacon
1. Dashboard → **Beacons** → **Firmware**: upload `dist/tvad_beacon-full.bin` with its version (once per build).
2. **Add beacon**, then **Flash file** to download `B-0001-fw1.0.0.bin` (firmware + identity + secret).
3. Connect the board to the Mac and run `./flash.sh ~/Downloads/B-0001-fw1.0.0.bin`. Delete the file afterwards.
4. Plug the board into the TV. The first time, the TV asks "Allow access to the USB device?": tick "always" and OK.
   Within a minute the dashboard shows the beacon on that screen (the TV shows nothing; press OK on the remote for its status).

Lost or stolen: **Revoke**. To reuse a board: **New secret**, then download a new flash file and flash it.

## Known limits
- Anyone holding the board can read the secret from flash (ESP8266 has no flash encryption). Revoke lost boards.
- The TV app needs USB host support; check each TV model (`PHASE0-TV-TEST.md`).
