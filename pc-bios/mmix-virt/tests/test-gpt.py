# SPDX-License-Identifier: GPL-2.0-or-later
"""Generate independent primary and backup GPT fixtures for the host runner."""

import struct
import subprocess
import sys
import uuid
import zlib


ESP = uuid.UUID("c12a7328-f81f-11d2-ba4b-00a0c93ec93b").bytes_le
GUID = bytes(range(16))
OTHER = bytes(range(1, 17))


def table(start, extra=None):
    entries = bytearray(16384)
    struct.pack_into("<16s16sQQ", entries, 256, ESP, GUID, start, start + 9)
    if extra:
        struct.pack_into("<16s16sQQ", entries, 0, *extra)
    return entries


def image(primary, backup=None):
    disk = bytearray(256 * 512)
    disk[510:512] = b"\x55\xaa"
    struct.pack_into("<B3xII", disk, 450, 0xee, 1, 255)
    for here, there, array, entries in (
        (1, 255, 2, primary),
        (255, 1, 223, primary if backup is None else backup),
    ):
        header = bytearray(struct.pack(
            "<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0,
            here, there, 34, 222, OTHER, array, 128, 128, zlib.crc32(entries),
        ))
        struct.pack_into("<I", header, 16, zlib.crc32(header))
        disk[here * 512:here * 512 + 92] = header
        disk[array * 512:array * 512 + len(entries)] = entries
    return disk


def check(disk, expected):
    actual = subprocess.run([sys.argv[1]], input=disk, stdout=subprocess.PIPE,
                            check=True).stdout.decode().strip()
    if actual != expected:
        raise AssertionError(f"expected {expected!r}; got {actual!r}")


def main():
    valid = table(48)
    result = f"3 48 10 {GUID.hex()} "
    check(image(valid), result + "OK")
    check(image(table(112)), f"3 112 10 {GUID.hex()} OK")
    for offset in (512 + 16, 1024 + 127):
        disk = image(valid)
        disk[offset] ^= 1
        check(disk, result + "using backup GPT")
        disk[255 * 512 + 16] ^= 1
        check(disk, "no valid GPT copy")
    disk = image(valid)
    disk[223 * 512 + 127] ^= 1
    check(disk, result + "invalid backup GPT")
    check(image(valid, table(80)), "conflicting GPT copies")
    check(image(table(48, (OTHER, OTHER, 47, 48))), "no valid GPT copy")
    check(image(table(222)), "no valid GPT copy")
    check(image(table(1)), "no valid GPT copy")
    check(image(table(48, (ESP, OTHER, 60, 70))), "multiple ESPs")
    check(image(bytes(16384)), "missing ESP")
    disk = image(valid)
    disk[466] = 0x83
    check(disk, "missing or invalid protective MBR")
    for offset, fmt, value in ((72, "<Q", 2**64 - 1), (72, "<Q", 48),
                               (80, "<I", 129), (84, "<I", 0)):
        disk = image(valid)
        for header in (512, 255 * 512):
            struct.pack_into(fmt, disk, header + offset, value)
            struct.pack_into("<I", disk, header + 16, 0)
            crc = zlib.crc32(disk[header:header + 92])
            struct.pack_into("<I", disk, header + 16, crc)
        check(disk, "no valid GPT copy")
    print("MMIX firmware GPT tests passed")


if __name__ == "__main__":
    main()
