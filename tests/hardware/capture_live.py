#!/usr/bin/env python3
"""Passively capture ESP32-C3 UART0 without toggling DTR/RTS or resetting the board."""
import argparse, sys, time
import serial

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--port", default="COM5")
    p.add_argument("--baud", type=int, default=115200)
    p.add_argument("--seconds", type=float, default=180.0)
    p.add_argument("--output", required=True)
    a = p.parse_args()
    ser = serial.Serial()
    ser.port = a.port; ser.baudrate = a.baud; ser.timeout = 0.2
    ser.dtr = False; ser.rts = False
    ser.open()
    try:
        end = time.monotonic() + a.seconds
        total = 0
        with open(a.output, 'w', encoding='utf-8', buffering=1) as f:
            while time.monotonic() < end:
                chunk = ser.read(4096)
                if chunk:
                    total += len(chunk)
                    text = chunk.decode('utf-8', errors='replace')
                    f.write(text)
                    sys.stdout.write(text); sys.stdout.flush()
        print(f'\n[CAPTURE] bytes={total}')
    finally:
        ser.dtr = False; ser.rts = False; ser.close()

if __name__ == '__main__':
    main()
