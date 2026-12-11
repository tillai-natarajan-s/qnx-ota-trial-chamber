#!/usr/bin/env python3
"""guard_send.py - act as the Pi: send a 0x7E0 GUARD_CMD to the STM32 (COM port of the Nucleo itself, or a USB-TTL adapter on USART1).

  python guard_send.py COM7 rollback 3 0      # ROLLBACK for the running image v3.0
  python guard_send.py COM7 accept 3 0        # ACCEPT   for the running image v3.0
Frame: A5 | 07 E0 | 03 | SEQ | 01 | cmd major minor | CRC16-CCITT-FALSE | 5A   (see src/common/proto.h)
"""
import sys, time

def crc16(b):
    c = 0xFFFF
    for x in b:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c

def guard_frame(cmd, major, minor, seq=0):
    body = bytes([0x07, 0xE0, 3, seq, 0x01, cmd, major, minor])
    return bytes([0xA5]) + body + crc16(body).to_bytes(2, "big") + bytes([0x5A])

if __name__ == "__main__":
    if len(sys.argv) != 5 or sys.argv[2] not in ("accept", "rollback"):
        print(__doc__); sys.exit(1)
    import serial
    cmd = 1 if sys.argv[2] == "accept" else 2
    f = guard_frame(cmd, int(sys.argv[3]), int(sys.argv[4]))
    print("sending", f.hex(" "))
    s = serial.Serial(sys.argv[1], 115200, timeout=0.2)
    s.write(f); s.flush(); time.sleep(0.3); s.close()
