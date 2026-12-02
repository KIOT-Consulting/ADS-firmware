"""Ask a beacon who it is over USB serial, the same way the TV does:  python check.py /dev/cu.usbserial-10 [sign]

DTR and RTS stay off (on these boards RTS resets the chip). With "sign" it also asks for a signature on a random
nonce and prints it, so it can be checked against the server's secret.
"""
import json, os, sys, time
import serial

port = sys.argv[1]
p = serial.Serial()
p.port, p.baudrate, p.timeout = port, 115200, 0.3
p.dtr = False
p.rts = False
p.open()
time.sleep(0.3)  # opening the port can still pulse reset on macOS: let it boot
p.reset_input_buffer()


def ask(req):
    p.write((json.dumps(req) + "\n").encode())
    end = time.time() + 3
    buf = b""
    while time.time() < end:
        buf += p.read(256)
        for line in buf.split(b"\n"):
            line = line.strip()
            if line.startswith(b"{"):
                try:
                    msg = json.loads(line)
                except ValueError:
                    continue
                if msg.get("op") in (req["op"] if req["op"] != "sign" else "sig", "error"):
                    return msg
    return None


info = ask({"op": "info"})
print(json.dumps(info))
if not info:
    sys.exit("No answer from the beacon")
if len(sys.argv) > 2 and sys.argv[2] == "sign":
    print(json.dumps(ask({"op": "sign", "nonce": os.urandom(16).hex(), "ts": int(time.time()), "screen": "TEST-0000"})))
