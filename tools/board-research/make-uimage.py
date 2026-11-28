#!/usr/bin/env python3
"""Create a U-Boot uImage from a zImage, reproducibly.

Header layout matches the active p6 image: ARM/Linux kernel, load=entry
0x80008000, compression none, name Linux-4.1.10. Timestamp defaults to 0 for
reproducibility; pass --timestamp to override.

Usage: make-uimage.py zImage uImage [--timestamp N]
"""
import argparse
import struct
import sys
import zlib


def crc32(data):
    return zlib.crc32(data) & 0xFFFFFFFF


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("zimage")
    ap.add_argument("uimage")
    ap.add_argument("--timestamp", type=int, default=0)
    ap.add_argument("--name", default="Linux-4.1.10")
    args = ap.parse_args()

    data = open(args.zimage, "rb").read()
    if not data:
        sys.exit("empty zImage")
    hdr = bytearray(64)
    struct.pack_into(">I", hdr, 0, 0x27051956)       # magic
    struct.pack_into(">I", hdr, 4, 0)                # hcrc placeholder
    struct.pack_into(">I", hdr, 8, args.timestamp)   # time
    struct.pack_into(">I", hdr, 12, len(data))       # data size
    struct.pack_into(">I", hdr, 16, 0x80008000)      # load
    struct.pack_into(">I", hdr, 20, 0x80008000)      # entry
    struct.pack_into(">I", hdr, 24, crc32(data))     # data CRC
    hdr[28] = 5                                      # OS: Linux
    hdr[29] = 2                                      # arch: ARM
    hdr[30] = 2                                      # type: kernel
    hdr[31] = 0                                      # compression: none
    name = args.name.encode("ascii")[:31]
    hdr[32:32 + len(name)] = name
    struct.pack_into(">I", hdr, 4, crc32(bytes(hdr)))  # header CRC
    open(args.uimage, "wb").write(bytes(hdr) + data)
    print("uImage %d bytes data=%d hcrc=%08x dcrc=%08x" %
          (64 + len(data), len(data), struct.unpack(">I", hdr[4:8])[0],
           struct.unpack(">I", hdr[24:28])[0]))


if __name__ == "__main__":
    main()
