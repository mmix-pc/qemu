#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the MMIX firmware block probe against a read-only raw backend."""

import subprocess
import sys
import tempfile
from pathlib import Path


def main(qemu, firmware):
    with tempfile.NamedTemporaryFile(dir=Path(firmware).parent) as disk:
        disk.write(b"".join(bytes([i]) * 512 for i in range(8)))
        disk.flush()
        result = subprocess.run(
            [qemu, "-M", "virt", "-bios", firmware, "-display", "none",
             "-serial", "stdio", "-monitor", "none", "-no-reboot",
             "-drive", f"if=none,id=disk,file={disk.name},format=raw,readonly=on",
             "-device", "virtio-blk-device,drive=disk,bootindex=1"],
            check=True, capture_output=True, timeout=30,
        )
        if b"block probe passed\n" not in result.stdout:
            sys.exit(f"block probe did not pass: {result.stdout!r}")


if __name__ == "__main__":
    main(*sys.argv[1:])
