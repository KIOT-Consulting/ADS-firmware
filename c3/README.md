# Beacon on ESP32-C3 / ESP8685 (key in the chip)

Same job and the same USB protocol as the ESP8266 beacon (`../README.md`), with one difference: the beacon's secret
is **burned into an eFuse key block** (purpose `HMAC_UP`, read- and write-protected) instead of sitting in flash.
The chip's HMAC unit signs with it; nothing can read it back, not even our own firmware, so a board cannot be copied.
`info` also reports `"chip":"esp32c3"`, `"hwKey":true|false` and `"link":"usb"|"uart"`.

## Links (firmware 2.2.0: USB only)
The beacon talks over the chip's own USB port and is **powered by the TV through it** (VBUS, D+, D-, GND).
UART0 is off by default (`UART_LINK 0` in `main/main.c`): its pins are released, so a USB-to-TTL adapter left on
the board gets no data and is not fed through TX. Never power the board from a TTL adapter and the TV at the same
time (two 5 V sources). Build with `UART_LINK 1` to also answer on UART0 (as 2.1.0 did):
- **The chip's own USB port** (USB Serial/JTAG, `303a:1001`, D- = GPIO18, D+ = GPIO19): the TV talks to it directly,
  no USB chip on the board (TV app `beacon/EspUsbPort.kt`). The board's USB socket must be wired to GPIO18/19.
  Flashing over it needs no BOOT button (esptool resets the chip into download mode by itself).
- **UART0** through a CH340 USB-to-TTL chip (TV app `beacon/Ch340Port.kt`), only with `UART_LINK 1`.
  The ROM bootloader still listens on UART0, so flashing through a TTL adapter (hold BOOT) works either way.

Wiring to an Android TV/tablet: the TV only switches its USB-C port to host mode (and turns on VBUS) when it sees a
device: use a USB-C OTG adapter (or a USB-C socket with 5.1 kΩ from CC1 and CC2 to GND) and connect VBUS -> 5V,
D+ -> GPIO19, D- -> GPIO18, GND -> GND. Bare D+/D-/GND wires are never seen by the TV.
No console and no logs on either.

Tested board: ESP8685 (QFN28) rev v0.4, 4 MB flash in the package, CH340 USB-serial (`1a86:7523`) on UART0.
Its BOOT pin (GPIO9) is not wired to the CH340: **hold BOOT while a script connects** to flash or burn.

## Build (ESP-IDF v5.3.2; no Arduino)
One-time setup in `~/esp` (about 1.9 GB):
```
git clone --depth 1 --branch v5.3.2 --recurse-submodules --shallow-submodules https://github.com/espressif/esp-idf.git ~/esp/esp-idf-v5.3
cd ~/esp/esp-idf-v5.3 && IDF_TOOLS_PATH=~/esp/idf-tools ./install.sh esp32c3
```
Then `./build.sh` (copies the sources to `~/esp/tvad-beacon-c3`: ESP-IDF breaks on the space in "Tv Ad") and upload
`dist/tvad_beacon_c3-full.bin` in Dashboard → Beacons → Firmware. The backend reads the chip from the image header and
keeps one current firmware per chip. Bump `FW_VERSION` in `main/main.c`.

## Set up a beacon
1. Dashboard → Beacons → **Add beacon**, board **ESP32-C3**.
2. **Flash file** → download the flash file (firmware + identity, no secret) and the **key file** (32 bytes).
3. `./provision.sh ~/Downloads/B-0002-fw2.0.0.bin ~/Downloads/B-0002-hmac-key.bin` (hold BOOT). It flashes, finds a free
   key block, burns the key (espefuse asks you to type **BURN**: permanent), resets and asks the beacon for `info`.
   `python check.py <port> sign` asks it for a signature. Delete the key file.
4. Plug it into the TV. Its first accepted proof marks the key **in chip**; the server never hands the key out again,
   and "New secret" is refused (a burned key cannot change: revoke the beacon and add a new one).

Reflashing later (new firmware): `./provision.sh <new flash file>` without a key file.

## Production (later): full lockdown
Secure boot v2 + flash encryption (release mode) + JTAG/download-mode fuses off, in an `sdkconfig.release`.
Not enabled yet: this would make a test board run only our signed firmware, and mistakes could not be undone.
