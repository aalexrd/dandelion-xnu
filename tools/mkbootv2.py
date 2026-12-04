#!/usr/bin/env python3
"""Minimal self-contained Android boot image v1/v2 packer.

Compatible with the mkbootimg CLI options used by shim/build.sh and verified
against tools/unpack_bootv2.py and shim/check_image.py.
"""
import argparse
import hashlib
import os
import struct
import sys

BOOT_MAGIC = b"ANDROID!"
V1_HEADER_SIZE = 1648
V2_HEADER_SIZE = 1660


def parse_int(val: str) -> int:
    return int(val, 0)


def encode_os_version(version_str: str, patch_str: str | None) -> int:
    if not version_str and not patch_str:
        return 0
    ver_val = 0
    if version_str:
        if version_str.startswith(("0x", "0X")) and "." not in version_str:
            return int(version_str, 16)
        parts = [int(p) for p in version_str.split(".")]
        while len(parts) < 3:
            parts.append(0)
        if len(parts) > 3:
            raise ValueError(f"invalid os_version: {version_str}")
        a, b, c = parts
        if not (0 <= a < 128 and 0 <= b < 128 and 0 <= c < 128):
            raise ValueError(f"os_version components out of range: {version_str}")
        ver_val = ((a << 14) | (b << 7) | c) << 11

    patch_val = 0
    if patch_str:
        parts = patch_str.split("-")
        if len(parts) < 2:
            raise ValueError(f"invalid os_patch_level: {patch_str}")
        year, month = int(parts[0]), int(parts[1])
        if year < 2000 or not (1 <= month <= 12):
            raise ValueError(f"os_patch_level out of range: {patch_str}")
        patch_val = ((year - 2000) << 4) | month

    return ver_val | patch_val


def pad_to_page(data: bytes, pagesize: int) -> bytes:
    rem = len(data) % pagesize
    if rem == 0:
        return data
    return data + b"\0" * (pagesize - rem)


def read_opt(path: str | None) -> bytes:
    if not path:
        return b""
    with open(path, "rb") as f:
        return f.read()


def main() -> int:
    ap = argparse.ArgumentParser(description="Pack Android boot image v1/v2")
    ap.add_argument("--header_version", type=int, default=2, choices=(1, 2))
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--ramdisk", default=None)
    ap.add_argument("--second", default=None)
    ap.add_argument("--recovery_dtbo", default=None)
    ap.add_argument("--dtb", default=None)
    ap.add_argument("--base", type=parse_int, default=0)
    ap.add_argument("--kernel_offset", type=parse_int, default=0x8000)
    ap.add_argument("--ramdisk_offset", type=parse_int, default=0x1000000)
    ap.add_argument("--second_offset", type=parse_int, default=0)
    ap.add_argument("--tags_offset", type=parse_int, default=0x100)
    ap.add_argument("--dtb_offset", type=parse_int, default=0x1f00000)
    ap.add_argument("--pagesize", type=parse_int, default=2048)
    ap.add_argument("--os_version", default="")
    ap.add_argument("--os_patch_level", default=None)
    ap.add_argument("--cmdline", default="")
    ap.add_argument("--board", default="")
    ap.add_argument("-o", "--output", required=True)
    args = ap.parse_args()

    if args.pagesize not in (2048, 4096, 8192, 16384):
        raise SystemExit(f"unsupported pagesize: {args.pagesize}")
    if args.header_version < 2 and args.dtb:
        raise SystemExit("--dtb requires --header_version 2")

    kernel = read_opt(args.kernel)
    ramdisk = read_opt(args.ramdisk)
    second = read_opt(args.second)
    rec_dtbo = read_opt(args.recovery_dtbo)
    dtb = read_opt(args.dtb) if args.header_version >= 2 else b""

    kernel_addr = (args.base + args.kernel_offset) & 0xffffffff
    ramdisk_addr = (args.base + args.ramdisk_offset) & 0xffffffff
    second_addr = (args.base + args.second_offset) & 0xffffffff if args.second_offset or second else 0
    tags_addr = (args.base + args.tags_offset) & 0xffffffff
    dtb_addr = (args.base + args.dtb_offset) & 0xffffffffffffffff if args.header_version >= 2 else 0
    os_ver = encode_os_version(args.os_version, args.os_patch_level)

    name_bytes = args.board.encode("utf-8")[:15].ljust(16, b"\0")
    cmd_raw = args.cmdline.encode("utf-8")
    if len(cmd_raw) > 1535:
        raise SystemExit("cmdline exceeds 1535 bytes")
    cmdline = cmd_raw[:512].ljust(512, b"\0")
    extra_cmdline = cmd_raw[512:].ljust(1024, b"\0")

    sha = hashlib.sha1()
    for blob in (kernel, ramdisk, second):
        sha.update(blob)
        sha.update(struct.pack("<I", len(blob)))
    if rec_dtbo:
        sha.update(rec_dtbo)
        sha.update(struct.pack("<I", len(rec_dtbo)))
    if args.header_version >= 2 and dtb:
        sha.update(dtb)
        sha.update(struct.pack("<I", len(dtb)))
    img_id = sha.digest().ljust(32, b"\0")

    def aligned_len(b: bytes) -> int:
        return ((len(b) + args.pagesize - 1) // args.pagesize) * args.pagesize

    rec_dtbo_off = 0
    if rec_dtbo:
        rec_dtbo_off = (
            args.pagesize
            + aligned_len(kernel)
            + aligned_len(ramdisk)
            + aligned_len(second)
        )

    header_size = V2_HEADER_SIZE if args.header_version >= 2 else V1_HEADER_SIZE

    hdr = bytearray()
    hdr += BOOT_MAGIC
    hdr += struct.pack(
        "<10I",
        len(kernel),
        kernel_addr,
        len(ramdisk),
        ramdisk_addr,
        len(second),
        second_addr,
        tags_addr,
        args.pagesize,
        args.header_version,
        os_ver,
    )
    hdr += name_bytes
    hdr += cmdline
    hdr += img_id
    hdr += extra_cmdline
    hdr += struct.pack("<IQI", len(rec_dtbo), rec_dtbo_off, header_size)
    if args.header_version >= 2:
        hdr += struct.pack("<IQ", len(dtb), dtb_addr)

    assert len(hdr) == header_size

    out_dir = os.path.dirname(os.path.abspath(args.output))
    if out_dir:
        os.makedirs(out_dir, exist_ok=True)
    with open(args.output, "wb") as f:
        f.write(pad_to_page(bytes(hdr), args.pagesize))
        if kernel:
            f.write(pad_to_page(kernel, args.pagesize))
        if ramdisk:
            f.write(pad_to_page(ramdisk, args.pagesize))
        if second:
            f.write(pad_to_page(second, args.pagesize))
        if rec_dtbo:
            f.write(pad_to_page(rec_dtbo, args.pagesize))
        if args.header_version >= 2 and dtb:
            f.write(pad_to_page(dtb, args.pagesize))
    return 0


if __name__ == "__main__":
    sys.exit(main())
