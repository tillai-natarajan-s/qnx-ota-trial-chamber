#!/usr/bin/env python3
"""ota_send.py - send an image to the STM32 OTA receiver (USART2 / ST-LINK VCP).

  python ota_send.py COM15 --info
  python ota_send.py COM15 --slot 1 --version 3.0 --image v3_slotB.bin
  python ota_send.py COM15 --slot 1 --version 3.0 --image v3_slotB.bin --reset
  python ota_send.py COM15 --accept
  python ota_send.py COM15 --rollback
Needs: python -m pip install pyserial
"""
import argparse, struct, sys, time, zlib

SOF = 0xC3
T_BEGIN, T_DATA, T_END, T_ABORT, T_INFO, T_ACCEPT, T_ROLLBACK = 1, 2, 3, 4, 5, 6, 7
STATUS = {0: "OK", 1: "BAD_STATE", 2: "BAD_ARGS", 3: "FLASH_ERR",
          4: "CRC_MISMATCH", 5: "OFFSET", 6: "BAD_IMAGE"}
STATE = {0: "EMPTY", 1: "NEW", 2: "PENDING", 3: "VALID", 4: "INVALID"}
CHUNK = 128


def crc16(data, crc=0xFFFF):
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def frame(t, payload=b""):
    body = bytes([t]) + struct.pack("<H", len(payload)) + payload
    return bytes([SOF]) + body + struct.pack(">H", crc16(body))


def read_reply(ser, want, timeout):
    """Return payload of reply type want|0x80, skipping telemetry frames."""
    end = time.time() + timeout
    buf = bytearray()
    while time.time() < end:
        buf += ser.read(ser.in_waiting or 1)
        while True:
            i = buf.find(bytes([SOF]))
            if i < 0:
                buf.clear(); break
            del buf[:i]
            if len(buf) < 4:
                break
            n = buf[2] | (buf[3] << 8)
            if n > 140:
                del buf[:1]; continue
            if len(buf) < 6 + n:
                break
            body = bytes(buf[1:4 + n])
            crc = (buf[4 + n] << 8) | buf[5 + n]
            if crc16(body) == crc and body[0] == (want | 0x80):
                return bytes(buf[4:4 + n])
            del buf[:1]
    return None


def xfer(ser, t, payload=b"", timeout=2.0, retries=3):
    for _ in range(retries):
        ser.reset_input_buffer()
        ser.write(frame(t, payload))
        r = read_reply(ser, t, timeout)
        if r is not None:
            return r
    raise SystemExit("no reply from board (type %d)" % t)


def check(r, what):
    if r[0] != 0:
        raise SystemExit("%s failed: %s" % (what, STATUS.get(r[0], r[0])))


def info(ser):
    r = xfer(ser, T_INFO)
    check(r, "INFO")
    run, act, sa, sb, tr, var = r[1:7]
    print("running slot %s | active %s | A=%s B=%s | trials %d | variant v%d" % (
        "AB"[run], "AB"[act], STATE.get(sa, sa), STATE.get(sb, sb), tr, var))


def send(ser, slot, ver, image, reset):
    data = open(image, "rb").read()
    data += b"\xff" * (-len(data) % 4)
    maj, mnr = (int(x) for x in ver.split("."))
    crc = zlib.crc32(data) & 0xFFFFFFFF
    print("image %s: %d bytes, crc32 %08X -> slot %s" % (image, len(data), crc, "AB"[slot]))
    r = xfer(ser, T_BEGIN, struct.pack("<BBBBII", slot, maj, mnr, 0, len(data), crc), timeout=5.0)
    check(r, "BEGIN")
    off = 0
    while off < len(data):
        chunk = data[off:off + CHUNK]
        r = xfer(ser, T_DATA, struct.pack("<I", off) + chunk, timeout=1.0, retries=5)
        if r[0] == 5:                       # reply lost earlier: resync to device offset
            off = struct.unpack("<I", r[1:5])[0]
            continue
        check(r, "DATA @%d" % off)
        off = struct.unpack("<I", r[1:5])[0]
        print("\r%3d%%" % (100 * off // len(data)), end="", flush=True)
    print()
    r = xfer(ser, T_END, bytes([1 if reset else 0]), timeout=3.0)
    check(r, "END")
    print("image verified and marked NEW" + (" - board resetting into trial boot" if reset else ""))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port")
    ap.add_argument("--info", action="store_true")
    ap.add_argument("--slot", type=int, choices=(0, 1), default=1)
    ap.add_argument("--version", default="0.0")
    ap.add_argument("--image")
    ap.add_argument("--reset", action="store_true")
    ap.add_argument("--accept", action="store_true")
    ap.add_argument("--rollback", action="store_true")
    ap.add_argument("--abort", action="store_true")
    a = ap.parse_args()
    import serial
    ser = serial.Serial(a.port, 115200, timeout=0.05)
    if a.info:
        info(ser)
    elif a.accept:
        check(xfer(ser, T_ACCEPT), "ACCEPT"); print("ACCEPT ok - image committed")
    elif a.rollback:
        check(xfer(ser, T_ROLLBACK), "ROLLBACK"); print("ROLLBACK ok - board resetting")
    elif a.abort:
        check(xfer(ser, T_ABORT), "ABORT")
    elif a.image:
        send(ser, a.slot, a.version, a.image, a.reset)
    else:
        ap.error("give --info, --image, --accept, --rollback or --abort")


if __name__ == "__main__":
    main()
