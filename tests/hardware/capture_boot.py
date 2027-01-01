#!/usr/bin/env python3
"""Capture the ESP32-C3 UART0 boot log after a CH343 hardware reset (read-only)."""
import argparse, sys, time
import serial

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--port", default="COM5")
    p.add_argument("--baud", type=int, default=115200)
    p.add_argument("--seconds", type=float, default=8.0)
    p.add_argument("--output", default="")
    a = p.parse_args()
    ser = serial.Serial()
    ser.port = a.port; ser.baudrate = a.baud; ser.timeout = 0.1
    ser.dtr = False; ser.rts = False
    ser.open()
    try:
        ser.dtr = False; ser.rts = False; time.sleep(0.2)
        ser.reset_input_buffer()
        ser.rts = True; time.sleep(0.12)
        ser.reset_input_buffer()
        ser.rts = False
        end = time.monotonic() + a.seconds
        buf = bytearray()
        while time.monotonic() < end:
            chunk = ser.read(4096)
            if chunk:
                buf.extend(chunk)
        text = buf.decode("utf-8", errors="replace")
        sys.stdout.write(text)
        if a.output:
            with open(a.output, "w", encoding="utf-8") as f:
                f.write(text)
        print(f"\n[CAPTURE] bytes={len(buf)}")
    finally:
        ser.dtr = False; ser.rts = False; ser.close()
if __name__ == "__main__":
    main()
