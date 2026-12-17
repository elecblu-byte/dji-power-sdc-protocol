#!/usr/bin/env python3
"""Convert DJI Power SDC captures (PulseView/sigrok .sr) to a pcap file for Wireshark.

Each DUML frame becomes one packet (link type DLT_USER0 = 147, timestamp = time within the capture).
Requires dji_sdc_decode.py in the same folder and numpy.

Usage:  python3 dji_sdc_sr2pcap.py capture.sr [out.pcap] [--tx 0] [--rx 3] [--userdlt 0]
"""
import argparse, os, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dji_sdc_decode import load_sr, uart, frames  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("sr")
    ap.add_argument("pcap", nargs="?")
    ap.add_argument("--tx", type=int, default=0)
    ap.add_argument("--rx", type=int, default=3)
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--userdlt", type=int, default=0, help="DLT_USER slot 0..15")
    a = ap.parse_args()
    out = a.pcap or os.path.splitext(a.sr)[0] + ".pcap"

    fs, data = load_sr(a.sr)
    pkts = []
    for ch in (a.tx, a.rx):
        for t, fr, ok in frames(uart(data, ch, fs, a.baud)):
            pkts.append((t / fs, fr))
    pkts.sort(key=lambda p: p[0])

    with open(out, "wb") as f:
        f.write(struct.pack("<IHHiIII", 0xA1B2C3D4, 2, 4, 0, 0, 65535, 147 + a.userdlt))
        for t, fr in pkts:
            sec = int(t)
            usec = int(round((t - sec) * 1e6))
            f.write(struct.pack("<IIII", sec, usec, len(fr), len(fr)))
            f.write(fr)
    print(f"{len(pkts)} packets -> {out}")


if __name__ == "__main__":
    main()
