"""Read the Nucleo's serial stream and check the telematics frames.

Usage:  python decode_serial.py COM5            (10 s capture)
        python decode_serial.py COM5 20         (20 s capture)
        python decode_serial.py --file dump.bin (offline check)
Needs:  pip install pyserial   (only for live capture)
"""
import sys, time, collections

def crc16(b):
    c = 0xFFFF
    for x in b:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c

def read_live(port, secs):
    import serial
    s = serial.Serial(port, 115200, timeout=0.2)
    s.reset_input_buffer()
    buf = bytearray(); t0 = time.time()
    while time.time() - t0 < secs:
        buf += s.read(512)
    s.close()
    return bytes(buf)

def parse(buf):
    frames, bad, i = [], 0, 0
    while i < len(buf):
        if buf[i] != 0xA5:
            i += 1; continue
        if i + 9 > len(buf): break
        ln = buf[i + 3]
        if ln > 8 or i + 9 + ln > len(buf):
            bad += 1; i += 1; continue
        f = buf[i:i + 9 + ln]
        if f[-1] != 0x5A or crc16(f[1:6 + ln]) != (f[6 + ln] << 8 | f[7 + ln]):
            bad += 1; i += 1; continue
        frames.append(((f[1] << 8) | f[2], f[4], f[5], bytes(f[6:6 + ln])))
        i += len(f)
    return frames, bad

def main():
    a = sys.argv[1:]
    if not a: print(__doc__); return
    if a[0] == "--file": data = open(a[1], "rb").read(); secs = None
    else:
        secs = float(a[1]) if len(a) > 1 else 10
        print(f"Reading {a[0]} for {secs:.0f} s ..."); data = read_live(a[0], secs)
    frames, bad = parse(data)
    print(f"bytes={len(data)} good_frames={len(frames)} bad_frames={bad}")
    if not frames:
        print("NO VALID FRAMES. Check: right COM port, 115200 baud, board powered/flashed."); return
    ids = collections.Counter(f[0] for f in frames)
    for i, n in sorted(ids.items()):
        seq = [f[1] for f in frames if f[0] == i]
        gaps = sum(1 for x, y in zip(seq, seq[1:]) if (y - x) & 255 != 1)
        print(f"  0x{i:03X}: {n:4d} frames, seq gaps={gaps}")
    hb = next((f[3] for f in frames if f[0] == 0x100), None)
    us = next((f[3] for f in frames if f[0] == 0x1F0), None)
    if hb: print(f"heartbeat: version={hb[0]}.{hb[1]} slot={hb[7]} health=0x{hb[6]:02X}")
    if us: print(f"update status: state={us[0]} (3=COMMITTED,2=PENDING) slot={us[3]}")
    groups, cur = [], []
    for f in frames:
        if f[0] != 0x1A2: continue
        if f[2] == 0x04 and cur: groups.append(cur); cur = []
        cur.append(f)
    if cur: groups.pop() if len(cur) < 4 and False else groups.append(cur)
    print("0x1A2 frames per command:", [len(g) for g in groups])
    f1 = next((f[3] for f in frames if f[0] == 0x1A2 and f[2] == 0x14), None)
    if f1: print(f"command: target_rpm={int.from_bytes(f1[0:2],'little')} accel={int.from_bytes(f1[2:4],'little')}")
    cs = [f for f in frames if f[0] == 0x1B0]
    print(f"0x1B0 rate ~ {len(cs)/secs:.1f}/s (v1: 5/s, v5: 50/s)" if secs else f"0x1B0 frames: {len(cs)}")
    if bad == 0: print("RESULT: all frames valid (CRC/SOF/EOF OK)")
    else: print("RESULT: some bad frames - baud/cable issue or partial first frame")
main()
