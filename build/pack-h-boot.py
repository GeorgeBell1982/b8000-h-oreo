#!/usr/bin/env python3
"""Pack an Oreo boot image using this tablet's verified stock header."""

import argparse
import hashlib
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def read_header(image):
    if image[:8] != b"ANDROID!" or len(image) < 2048:
        raise ValueError("missing legacy Android boot header")
    return struct.unpack_from("<10I", image, 8)


def boot_id(image, header):
    kernel_size, _, ramdisk_size, _, second_size, _, _, page, _, _ = header
    digest = hashlib.sha1()
    offset = page
    for size in (kernel_size, ramdisk_size, second_size):
        if offset + size > len(image):
            raise ValueError("truncated boot image")
        digest.update(image[offset:offset + size])
        digest.update(struct.pack("<I", size))
        offset += (size + page - 1) // page * page
    return digest.digest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("packer", "stock_boot", "kernel", "ramdisk", "output"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()

    stock = args.stock_boot.read_bytes()
    stock_header = read_header(stock)
    if stock[48:64].rstrip(b"\0") != b"14":
        raise ValueError("stock boot board field does not match the verified tablet")
    if boot_id(stock, stock_header) != stock[576:596]:
        raise ValueError("stock boot ID does not match its kernel and ramdisk")

    with tempfile.TemporaryDirectory(prefix="b8000-boot-") as tmp:
        packed = Path(tmp) / "boot.img"
        subprocess.run(
            [sys.executable, args.packer, args.kernel, args.ramdisk, packed],
            check=True,
        )
        image = bytearray(packed.read_bytes())

    header = read_header(image)
    field_indexes = (1, 3, 4, 5, 6, 7, 8, 9)
    if any(header[i] != stock_header[i] for i in field_indexes):
        raise ValueError("packed boot header differs from the verified stock layout")
    if len(image) > len(stock):
        raise ValueError("packed image exceeds the stock boot partition")
    image[48:576] = stock[48:576]
    image[608:1632] = stock[608:1632]
    image[576:608] = boot_id(image, header) + bytes(12)
    with args.output.open("xb") as output:
        output.write(image)


if __name__ == "__main__":
    main()
