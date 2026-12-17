#!/usr/bin/env python3
"""Decode DJI Power SDC captures (PulseView/sigrok .sr) as UART 115200 8N1 -> DJI DUML v1.

Usage:  python3 dji_sdc_decode.py capture.sr [--tx 0] [--rx 3] [--baud 115200]
Requires: numpy
"""
import argparse, re, struct, zipfile
import numpy as np


def load_sr(path):
    z = zipfile.ZipFile(path)
    meta = z.read("metadata").decode()
    rate = re.search(r"samplerate=([\d.]+)\s*([kMG]?)Hz", meta)
    fs = float(rate.group(1)) * {"": 1, "k": 1e3, "M": 1e6, "G": 1e9}[rate.group(2)]
    names = sorted((n for n in z.namelist() if n.startswith("logic-")),
                   key=lambda n: [int(x) for x in re.findall(r"\d+", n)])
    data = np.frombuffer(b"".join(z.read(n) for n in names), dtype=np.uint8)
    return fs, data


def uart(data, ch, fs, baud):
    bit = fs / baud
    b = ((data >> ch) & 1).astype(np.int8)
    falls = np.nonzero(np.diff(b) == -1)[0] + 1
    out, nxt = [], 0
    for f in falls:
        if f < nxt or f + bit * 9.5 >= len(b) or b[int(f + bit * 0.5)]:
            continue
        v = sum(int(b[int(f + bit * (1.5 + k))]) << k for k in range(8))
        out.append((int(f), v, int(b[int(f + bit * 9.5)])))
        nxt = int(f + bit * 9.6)
    return out


def crc8(d, c=0x77):
    for x in d:
        c ^= x
        for _ in range(8):
            c = (c >> 1) ^ 0x8C if c & 1 else c >> 1
    return c


def crc16(d, c=0x3692):
    for x in d:
        c ^= x
        for _ in range(8):
            c = (c >> 1) ^ 0x8408 if c & 1 else c >> 1
    return c


def frames(byts):
    """Find DUML frames (0x55 ...) in the byte stream of one channel."""
    i = 0
    while i < len(byts) - 4:
        if byts[i][1] != 0x55:
            i += 1
            continue
        hdr = bytes(v for _, v, _ in byts[i:i + 4])
        n = hdr[1] | (hdr[2] & 3) << 8
        if len(hdr) < 4 or crc8(hdr[:3]) != hdr[3] or n < 13 or i + n > len(byts):
            i += 1
            continue
        fr = bytes(v for _, v, _ in byts[i:i + n])
        ok = crc16(fr[:-2]) == (fr[-2] | fr[-1] << 8)
        yield byts[i][0], fr, ok
        i += n if ok else 1


def describe(fr):
    src, dst = fr[4], fr[5]
    seq = fr[6] | fr[7] << 8
    attr, cset, cid, p = fr[8], fr[9], fr[10], fr[11:-2]
    kind = "response" if attr & 0x80 else "request"
    info = ""
    if cset == 0x5A and cid == 0x02 and attr & 0x80 and len(p) >= 21:
        u = lambda o: struct.unpack_from("<H", p, o)[0]
        info = (f"U_out={u(5)/100:.2f}V I_out={u(7)/100:.2f}A "
                f"U_in={u(9)/100:.2f}V I_in={u(11)/100:.2f}A "
                f"active={p[14]} P~{p[15]}W T={u(17)/10:.1f}°C "
                f"U_port={u(19)/100:.2f}V unknown={u(25)}")
    elif cset == 0x5A and cid == 0x03 and not attr & 0x80 and len(p) >= 10:
        info = (f"U_batt={struct.unpack_from('<H', p, 1)[0]/100:.2f}V "
                f"I_batt={struct.unpack_from('<h', p, 3)[0]/100:+.2f}A "
                f"enable={p[5]},{p[6]} ramp={p[8]}%")
    elif cset == 0x5A and cid == 0x70 and not attr & 0x80 and len(p) >= 5:
        info = (f"charger_enable={p[0]} U_batt={struct.unpack_from('<H', p, 1)[0]/100:.2f}V "
                f"I_batt={struct.unpack_from('<h', p, 3)[0]/100:+.2f}A")
    elif cset == 0x5A and cid == 0x70 and attr & 0x80 and len(p) >= 52:
        u = lambda o: struct.unpack_from("<H", p, o)[0]
        i = lambda o: struct.unpack_from("<h", p, o)[0]
        info = (f"U_out={u(5)/100:.2f}V I_out={i(9)/100:.2f}A U_in={u(15)/100:.2f}V "
                f"I_in={i(17)/100:.2f}A P={u(21)}W T={u(31)/10:.1f}°C Pmax={u(48)}W "
                f"U_12V={u(51)/100:.2f}V b50={p[50]} b53={p[53]}")
    elif cset == 0x5A and cid == 0x71 and len(p) >= 17:
        q = p[1:] if attr & 0x80 else p
        info = (f"mode={q[0]} b1={q[1]} P_a={struct.unpack_from('<H', q, 4)[0]}W "
                f"P_b={struct.unpack_from('<H', q, 8)[0]}W "
                f"U_a={struct.unpack_from('<H', q, 10)[0]/1000:.2f}V "
                f"U_b={struct.unpack_from('<H', q, 12)[0]/1000:.2f}V b14={q[14]} b16={q[16]}")
    return (f"src=0x{src:02x} dst=0x{dst:02x} seq={seq:5d} {kind:7s} "
            f"set=0x{cset:02x} id=0x{cid:02x} payload={p.hex()} {info}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("sr")
    ap.add_argument("--tx", type=int, default=0, help="logic channel carrying the station TX")
    ap.add_argument("--rx", type=int, default=3, help="logic channel carrying the accessory TX")
    ap.add_argument("--baud", type=int, default=115200)
    a = ap.parse_args()
    fs, data = load_sr(a.sr)
    rows = []
    for ch in (a.tx, a.rx):
        for t, fr, ok in frames(uart(data, ch, fs, a.baud)):
            rows.append((t / fs, ch, fr, ok))
    rows.sort(key=lambda r: r[0])
    for t, ch, fr, ok in rows:
        print(f"{t:9.4f}s D{ch} {'OK ' if ok else 'BAD'} {describe(fr)}")


if __name__ == "__main__":
    main()
