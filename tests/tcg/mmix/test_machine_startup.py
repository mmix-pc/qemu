#!/usr/bin/env python3
#
# SPDX-License-Identifier: GPL-2.0-or-later

import hashlib
import pathlib
import shutil
import struct
import subprocess
import sys

import pytest

from cases.common import ADDI, JMP, R0, R32, elf64_image, insn, jump
from lib.execution import (
    delayed_firmware_disk,
    run_firmware_entry_state_test,
    run_firmware_handoff_test,
    run_firmware_no_kernel_test,
    run_firmware_reset_and_snapshot_test,
    run_no_image_mttcg_test,
    run_paused_machine,
)
from lib.mmix_asm import R239, SETL, halt, wyde


MMO_PREAMBLE = bytes((0x98, 0x09, 0x01, 0x01))
FLASH_SIZE = 64 * 1024 * 1024
FIRMWARE_DATA = pathlib.Path(__file__).parent / "data" / "firmware"
MMIX_VIRT_FIRMWARE = pathlib.Path(__file__).parents[3] / "pc-bios" / \
    "mmix-virt.bin"


def _pflash_drive(path, unit):
    readonly = ",readonly=on" if unit == 0 else ""
    return (
        "-drive",
        f"if=pflash,unit={unit},format=raw,file={path}{readonly}",
    )


def _firmware_files(workdir, name):
    files = {}

    for role in ("bios", "pflash0", "pflash1", "kernel", "initrd"):
        path = workdir / f"firmware-preflight-{name}-{role}.bin"
        contents = f"{name}-{role}".encode("ascii")
        if role == "bios":
            contents += bytes(-len(contents) % 4)
        path.write_bytes(contents)
        if role in ("pflash0", "pflash1"):
            with path.open("r+b") as stream:
                stream.truncate(FLASH_SIZE)
        files[role] = path
    return files


def _file_states(files):
    states = {}

    for role, path in files.items():
        stat = path.stat()
        with path.open("rb") as stream:
            first = stream.read(64)
            stream.seek(max(0, stat.st_size - 64))
            last = stream.read(64)
        states[role] = (stat.st_size, stat.st_mtime_ns, first, last)
    return states


def _firmware_args(files, *, bios=False, bios_none=False, pflash0=False,
                   pflash1=False, payloads=False):
    args = []

    if bios:
        args.extend(("-bios", str(files["bios"])))
    elif bios_none:
        args.extend(("-bios", "none"))
    if pflash0:
        args.extend(_pflash_drive(files["pflash0"], 0))
    if pflash1:
        args.extend(_pflash_drive(files["pflash1"], 1))
    if payloads:
        args.extend((
            "-kernel", str(files["kernel"]),
            "-initrd", str(files["initrd"]),
            "-append", "opaque firmware command line",
        ))
    return tuple(args)


def _machine_pflash_configuration(files, *, bios_none=False, pflash1=False):
    properties = ["virt", "pflash0=code"]
    args = [
        "-drive", f"if=none,id=code,format=raw,readonly=on,"
                  f"file={files['pflash0']}",
    ]

    if bios_none:
        args.extend(("-bios", "none"))
    if pflash1:
        properties.append("pflash1=vars")
        args.extend((
            "-drive", f"if=none,id=vars,format=raw,file={files['pflash1']}",
        ))
    return ",".join(properties), tuple(args)


def _run_preflight_failure(qemu, args):
    return subprocess.run(
        [qemu, "-machine", "virt", "-display", "none", "-monitor", "none",
         "-serial", "none", *args],
        capture_output=True,
        text=True,
        check=False,
        timeout=10,
    )


def test_no_image_mttcg_startup(qemu):
    run_no_image_mttcg_test(qemu)


@pytest.mark.parametrize("profile", ("platform", "hosted"))
def test_no_image_rejects_elf_startup(qemu, profile):
    result = subprocess.run(
        [qemu, "-machine", f"virt,elf-startup={profile}",
         "-display", "none", "-monitor", "none", "-serial", "none"],
        capture_output=True,
        text=True,
        check=False,
        timeout=10,
    )

    assert result.returncode != 0
    assert ("elf-startup applies only to a directly loaded ELF -kernel image"
            in result.stderr)


@pytest.mark.boot_integration
@pytest.mark.parametrize("cpu_count", (1, 64))
def test_firmware_cpu_entry_state(qemu, workdir, cpu_count):
    bios = workdir / f"firmware-entry-{cpu_count}.bin"
    bios.write_bytes(halt())

    run_firmware_entry_state_test(qemu, bios, cpu_count)


def test_firmware_executes_from_negative_flash_alias(qemu, workdir):
    bios = workdir / "firmware-negative-alias.bin"
    bios.write_bytes(halt())

    result = subprocess.run(
        [qemu, "-machine", "virt", "-bios", bios, "-semihosting",
         "-display", "none", "-monitor", "none", "-serial", "none"],
        capture_output=True,
        check=False,
        timeout=10,
    )

    assert result.returncode == 0, result.stderr.decode(
        "utf-8", errors="replace"
    )


@pytest.mark.boot_integration
def test_firmware_reset_and_snapshot_state(qemu, workdir):
    firmware = b"".join((
        insn(ADDI, R32, R0, 0x40),
        jump(JMP, 0),
    ))

    run_firmware_reset_and_snapshot_test(qemu, workdir, firmware)


def test_firmware_fixture_is_reproducible():
    subprocess.run(
        [sys.executable, FIRMWARE_DATA / "build-fixtures.py", "--check"],
        check=True,
        timeout=10,
    )


def _run_in_tree_firmware(qemu, *args, cpu_count=64):
    return subprocess.run(
        [qemu, "-machine", "virt", "-smp", str(cpu_count), "-bios",
         MMIX_VIRT_FIRMWARE, "-display", "none", "-monitor", "none",
         "-serial", "stdio", "-no-reboot", *args],
        capture_output=True,
        check=False,
        timeout=10,
    )


def _installed_qemu(qemu, workdir, name, *, install_firmware):
    root = workdir / name
    executable = root / "bin" / "qemu-system-mmix"
    data = root / "share" / "qemu"
    firmware = data / "mmix-virt.bin"

    executable.parent.mkdir(parents=True, exist_ok=True)
    data.mkdir(parents=True, exist_ok=True)
    shutil.copy2(qemu, executable)
    if install_firmware:
        shutil.copy2(MMIX_VIRT_FIRMWARE, firmware)
    elif firmware.exists():
        firmware.unlink()
    return executable


def test_in_tree_firmware_discovers_platform_without_kernel(qemu):
    result = _run_in_tree_firmware(qemu)

    assert result.returncode == 0
    assert b"no eligible boot disk" in result.stdout


def test_latest_machine_selects_in_tree_default_firmware(qemu):
    result = subprocess.run(
        [qemu, "-machine", "virt", "-display", "none", "-monitor", "none",
         "-serial", "stdio", "-no-reboot"],
        capture_output=True,
        check=False,
        timeout=10,
    )

    assert result.returncode == 0
    assert b"no eligible boot disk" in result.stdout


def test_installed_machine_selects_installed_default_firmware(qemu, workdir):
    installed_qemu = _installed_qemu(
        qemu, workdir, "installed-default", install_firmware=True
    )
    result = subprocess.run(
        [installed_qemu, "-machine", "virt", "-display", "none",
         "-monitor", "none", "-serial", "stdio", "-no-reboot"],
        capture_output=True,
        check=False,
        timeout=10,
    )

    assert result.returncode == 0
    assert b"no eligible boot disk" in result.stdout


@pytest.mark.boot_integration
@pytest.mark.parametrize("cpu_count", (1, 2))
def test_installed_default_firmware_enters_next_stage(
    qemu, workdir, cpu_count
):
    installed_qemu = _installed_qemu(
        qemu, workdir, f"installed-handoff-{cpu_count}", install_firmware=True
    )
    physical_address = 0x00200000
    virtual_address = physical_address | (1 << 63)
    loaded_kernel = (FIRMWARE_DATA / "mmix-virt-kernel.bin").read_bytes()
    kernel = workdir / f"installed-default-firmware-{cpu_count}.elf"

    kernel.write_bytes(elf64_image(
        physical_address,
        loaded_kernel,
        entry=virtual_address,
        virtual_address=virtual_address,
    ))
    run_firmware_handoff_test(
        installed_qemu,
        workdir,
        None,
        kernel,
        cpu_count=cpu_count,
        memory="512M",
        command_line="console=ttyS0 installed default firmware",
        loaded_kernel=loaded_kernel,
        production=True,
    )


def test_installed_machine_reports_missing_default_firmware(qemu, workdir):
    installed_qemu = _installed_qemu(
        qemu, workdir, "installed-missing", install_firmware=False
    )
    result = subprocess.run(
        [installed_qemu, "-machine", "virt", "-display", "none",
         "-monitor", "none", "-serial", "none"],
        capture_output=True,
        text=True,
        check=False,
        timeout=10,
    )

    assert result.returncode != 0
    assert "could not find MMIX firmware image 'mmix-virt.bin'" in \
        result.stderr


@pytest.mark.parametrize(
    "name,fw_cfg_name,contents,diagnostic",
    (
        ("empty-kernel", "opt/mmix/kernel", b"",
         b"MMIX firmware: invalid kernel size\n"),
        ("truncated-elf", "opt/mmix/kernel", b"\x7fELF",
         b"MMIX firmware: truncated MMIX ELF header\n"),
        ("unterminated-command-line", "opt/mmix/cmdline", b"bad",
         b"MMIX firmware: unterminated command line\n"),
    ),
)
def test_in_tree_firmware_rejects_invalid_optional_input(
    qemu, workdir, name, fw_cfg_name, contents, diagnostic
):
    path = workdir / f"firmware-{name}.bin"

    path.write_bytes(contents)
    result = _run_in_tree_firmware(
        qemu, "-fw_cfg", f"name={fw_cfg_name},file={path}"
    )

    assert result.returncode == 0
    assert result.stdout.endswith(diagnostic)


def test_in_tree_firmware_rejects_kernel_overlapping_shared_state(
    qemu, workdir
):
    physical_address = 0x8000
    kernel = workdir / "firmware-shared-overlap.elf"

    kernel.write_bytes(elf64_image(
        physical_address,
        insn(JMP, 0, 0, 0),
        entry=physical_address | (1 << 63),
        virtual_address=physical_address | (1 << 63),
    ))
    result = _run_in_tree_firmware(qemu, "-kernel", kernel)

    assert result.returncode == 0
    assert result.stdout.endswith(
        b"MMIX firmware: firmware shared state has no valid RAM range\n"
    )


@pytest.mark.parametrize("delay_ms", [100, 1500])
def test_firmware_delayed_disk_read(qemu, workdir, delay_ms):
    # A zero sector reaches MBR validation only after a successful read.
    disk = workdir / "firmware-delayed.raw"
    disk.write_bytes(bytes(512 * 128))
    result = _run_in_tree_firmware(
        qemu, *delayed_firmware_disk(disk, delay_ms), cpu_count=4,
    )
    assert result.returncode == 0, result.stderr
    assert b"missing or invalid protective MBR" in result.stdout


def test_firmware_disk_does_not_fall_back(qemu, workdir):
    disk = workdir / "firmware-invalid-gpt.raw"
    disk.write_bytes(bytes(512 * 128))
    drive = ("-drive", f"if=none,id=d,file={disk},format=raw,readonly=on",
             "-device", "virtio-blk-device,drive=d")
    result = _run_in_tree_firmware(qemu, *drive)
    assert b"boot disk /soc/" in result.stdout
    assert b"invalid protective MBR" in result.stdout
    result = _run_in_tree_firmware(
        qemu, *drive, "-fw_cfg", f"name=opt/mmix/kernel,file={disk}",
    )
    assert b"invalid MMIX ELF magic" in result.stdout
    assert b"boot disk" not in result.stdout


@pytest.fixture
def firmware_disk(workdir):
    tools = ("sfdisk", "mkfs.fat", "mmd", "mcopy")
    if not all(shutil.which(tool) for tool in tools):
        pytest.skip("building the boot disk requires util-linux, dosfstools and mtools")
    disk = workdir / "firmware-boot.raw"
    core = workdir / "disk-core.elf"
    loaded = (FIRMWARE_DATA / "mmix-virt-kernel.bin").read_bytes()
    entry = 0x8000000000200000
    core.write_bytes(elf64_image(0x200000, loaded, entry=entry,
                                 virtual_address=entry))
    with disk.open("wb") as stream:
        stream.truncate(66 * 1024 * 1024)
    subprocess.run(["sfdisk", disk], input=b"label: gpt\nstart=2048,size=131072,type=U\n",
                   capture_output=True, check=True)
    subprocess.run(["mkfs.fat", "-F", "32", "--offset=2048", disk, "65536"],
                   capture_output=True, check=True)
    image = f"{disk}@@1048576"
    subprocess.run(["mmd", "-i", image, "::MMIX", "::MMIX/GRUB"], check=True)
    subprocess.run(["mcopy", "-i", image, core, "::MMIX/GRUB/CORE.ELF"],
                   check=True)
    return disk, loaded


@pytest.mark.boot_integration
@pytest.mark.parametrize("delay_ms", [0, 100])
def test_firmware_disk_handoff(qemu, workdir, firmware_disk, delay_ms):
    disk, loaded = firmware_disk
    run_firmware_handoff_test(qemu, workdir, MMIX_VIRT_FIRMWARE, None,
                              cpu_count=2, memory="128M", disk=disk,
                              loaded_kernel=loaded, production=True,
                              reboot=True, disk_delay_ms=delay_ms)


@pytest.mark.boot_integration
def test_firmware_disk_overlay(qemu, workdir, firmware_disk):
    disk, loaded = firmware_disk
    base_hash = hashlib.sha256(disk.read_bytes()).digest()
    modified = workdir / "updated.raw"
    overlay = workdir / "updated.qcow2"
    core = workdir / "updated.elf"
    qemu_img = qemu.with_name("qemu-img")
    subprocess.run([qemu_img, "create", "-q", "-f", "qcow2", "-b",
                    disk.resolve(), "-F", "raw", overlay], check=True)
    run_firmware_handoff_test(qemu, workdir, MMIX_VIRT_FIRMWARE, None,
                              cpu_count=2, memory="128M", disk=overlay,
                              disk_format="qcow2", loaded_kernel=loaded,
                              production=True)
    # Change the SETL immediate that prints the first byte of the marker.
    opcode = wyde(SETL, R239, ord("M"))
    assert loaded.count(opcode) == 2  # the first two letters of MMIX
    updated = loaded.replace(opcode, wyde(SETL, R239, ord("X")), 1)
    entry = 0x8000000000200000
    core.write_bytes(elf64_image(0x200000, updated, entry=entry,
                                 virtual_address=entry))
    shutil.copyfile(disk, modified)
    subprocess.run(["mcopy", "-o", "-i", f"{modified}@@1048576",
                    core, "::MMIX/GRUB/CORE.ELF"], check=True)
    subprocess.run([qemu_img, "convert", "-f", "raw",
                    "-O", "qcow2", "-B", disk.resolve(), "-F", "raw",
                    modified, overlay], check=True)
    run_firmware_handoff_test(qemu, workdir, MMIX_VIRT_FIRMWARE, None,
                              cpu_count=2, memory="128M", disk=overlay,
                              disk_format="qcow2", loaded_kernel=updated,
                              marker=b"XMIX firmware handoff\n", production=True)
    assert hashlib.sha256(disk.read_bytes()).digest() == base_hash


@pytest.mark.boot_integration
@pytest.mark.parametrize(
    "cpu_count,memory,initrd,command_line",
    (
        (1, "128M", False, None),
        (2, "512M", True, None),
        (2, "8G", True, "console=ttyS0 firmware fixture"),
    ),
)
def test_firmware_loads_and_enters_next_stage(
    qemu, workdir, cpu_count, memory, initrd, command_line
):
    run_firmware_handoff_test(
        qemu,
        workdir,
        FIRMWARE_DATA / "mmix-virt-fw.bin",
        FIRMWARE_DATA / "mmix-virt-kernel.bin",
        cpu_count=cpu_count,
        memory=memory,
        initrd=initrd,
        command_line=command_line,
    )


@pytest.mark.boot_integration
@pytest.mark.parametrize(
    "cpu_count,memory,initrd,command_line",
    (
        (1, "128M", False, None),
        (2, "512M", True, "console=ttyS0 firmware production"),
        (64, "512M", False, None),
    ),
)
def test_in_tree_firmware_loads_and_enters_next_stage(
    qemu, workdir, cpu_count, memory, initrd, command_line
):
    physical_address = 0x00200000
    virtual_address = physical_address | (1 << 63)
    loaded_kernel = (FIRMWARE_DATA / "mmix-virt-kernel.bin").read_bytes()
    kernel = workdir / f"in-tree-firmware-{cpu_count}.elf"

    kernel.write_bytes(elf64_image(
        physical_address,
        loaded_kernel,
        entry=virtual_address,
        virtual_address=virtual_address,
    ))
    run_firmware_handoff_test(
        qemu,
        workdir,
        MMIX_VIRT_FIRMWARE,
        kernel,
        cpu_count=cpu_count,
        memory=memory,
        initrd=initrd,
        command_line=command_line,
        loaded_kernel=loaded_kernel,
        production=True,
    )


@pytest.mark.boot_integration
def test_default_firmware_loads_and_enters_next_stage(qemu, workdir):
    physical_address = 0x00200000
    virtual_address = physical_address | (1 << 63)
    loaded_kernel = (FIRMWARE_DATA / "mmix-virt-kernel.bin").read_bytes()
    kernel = workdir / "default-firmware-kernel.elf"

    kernel.write_bytes(elf64_image(
        physical_address,
        loaded_kernel,
        entry=virtual_address,
        virtual_address=virtual_address,
    ))
    run_firmware_handoff_test(
        qemu,
        workdir,
        None,
        kernel,
        cpu_count=2,
        memory="512M",
        command_line="console=ttyS0 default firmware",
        loaded_kernel=loaded_kernel,
        production=True,
        snapshot=True,
    )


@pytest.mark.parametrize("cpu_count", (1, 2))
def test_firmware_without_kernel_retains_control(qemu, workdir, cpu_count):
    run_firmware_no_kernel_test(
        qemu, workdir, FIRMWARE_DATA / "mmix-virt-fw.bin", cpu_count
    )


@pytest.mark.parametrize(
    "name,options",
    (
        ("bios", {"bios": True}),
        ("bios-payloads", {"bios": True, "payloads": True}),
        ("legacy-pflash0", {"pflash0": True}),
        ("legacy-pflash-banks", {"pflash0": True, "pflash1": True}),
        ("default-pflash1", {"pflash1": True}),
    ),
)
def test_firmware_preflight_accepts_valid_inputs(qemu, workdir, name, options):
    files = _firmware_files(workdir, name)
    before = _file_states(files)

    run_paused_machine(qemu, qemu_args=_firmware_args(files, **options))

    assert _file_states(files) == before


@pytest.mark.parametrize(
    "name,options",
    (
        ("pflash0", {}),
        ("bios-none-pflash0", {"bios_none": True}),
        ("pflash0-pflash1", {"pflash1": True}),
    ),
)
def test_firmware_preflight_accepts_machine_pflash_properties(
    qemu, workdir, name, options
):
    files = _firmware_files(workdir, name)
    before = _file_states(files)
    machine, args = _machine_pflash_configuration(files, **options)

    run_paused_machine(qemu, machine=machine, qemu_args=args)

    assert _file_states(files) == before


def test_firmware_preflight_accepts_bios_with_machine_pflash1(qemu, workdir):
    files = _firmware_files(workdir, "bios-pflash1")
    before = _file_states(files)
    args = (
        "-drive", f"if=none,id=vars,format=raw,file={files['pflash1']}",
        "-bios", str(files["bios"]),
    )

    run_paused_machine(qemu, machine="virt,pflash1=vars", qemu_args=args)

    assert _file_states(files) == before


@pytest.mark.parametrize("profile", ("platform", "hosted"))
def test_firmware_preflight_rejects_elf_startup(
    qemu, workdir, profile
):
    files = _firmware_files(workdir, f"elf-startup-{profile}")
    result = subprocess.run(
        [qemu, "-machine", f"virt,elf-startup={profile}",
         "-display", "none", "-monitor", "none", "-serial", "none",
         "-bios", str(files["bios"])],
        capture_output=True,
        text=True,
        check=False,
        timeout=10,
    )

    assert result.returncode != 0
    assert ("elf-startup applies only to a directly loaded ELF -kernel image"
            in result.stderr)


@pytest.mark.parametrize(
    "name,options,diagnostic",
    (
        (
            "bios-pflash0",
            {"bios": True, "pflash0": True},
            "executable firmware cannot be supplied by both -bios and "
            "pflash0",
        ),
        (
            "bios-none-pflash1",
            {"bios_none": True, "pflash1": True},
            "pflash1 requires executable firmware from -bios or pflash0",
        ),
        (
            "bios-pflash0-pflash1",
            {"bios": True, "pflash0": True, "pflash1": True},
            "executable firmware cannot be supplied by both -bios and "
            "pflash0",
        ),
    ),
)
def test_firmware_preflight_rejects_conflicts(
    qemu, workdir, name, options, diagnostic
):
    files = _firmware_files(workdir, name)
    before = _file_states(files)

    result = _run_preflight_failure(qemu, _firmware_args(files, **options))

    assert result.returncode != 0
    assert diagnostic in result.stderr
    assert _file_states(files) == before


def test_firmware_preflight_rejects_mmo_payload(qemu, workdir):
    files = _firmware_files(workdir, "mmo-payload")
    files["kernel"].write_bytes(MMO_PREAMBLE)
    args = _firmware_args(files, bios=True, payloads=True)

    result = _run_preflight_failure(qemu, args)

    assert result.returncode != 0
    assert "firmware boot does not accept an MMO -kernel payload" in result.stderr


@pytest.mark.parametrize("role", ("kernel", "initrd"))
def test_firmware_preflight_rejects_unreadable_payload(
    qemu, workdir, role
):
    files = _firmware_files(workdir, f"missing-{role}")
    files[role].unlink()
    args = _firmware_args(files, bios=True, payloads=True)

    result = _run_preflight_failure(qemu, args)

    assert result.returncode != 0
    assert str(files[role]) in result.stderr


def test_firmware_preflight_rejects_command_line_overflow(qemu, workdir):
    files = _firmware_files(workdir, "long-command-line")
    args = (
        "-bios", str(files["bios"]),
        "-kernel", str(files["kernel"]),
        "-append", "x" * 4096,
    )

    result = _run_preflight_failure(qemu, args)

    assert result.returncode != 0
    assert "firmware command line is too long" in result.stderr


def test_firmware_preflight_rejects_fw_cfg_size_limit(qemu, workdir):
    files = _firmware_files(workdir, "oversized-initrd")
    with files["initrd"].open("r+b") as stream:
        stream.truncate(1 << 32)
    args = _firmware_args(files, bios=True, payloads=True)

    result = _run_preflight_failure(qemu, args)

    assert result.returncode != 0
    assert "fw_cfg files must be smaller" in result.stderr


def test_user_dtb_is_rejected(qemu, workdir):
    dtb = workdir / "unsupported.dtb"
    dtb.write_bytes(b"not a device tree")

    result = subprocess.run(
        [qemu, "-machine", "virt", "-display", "none", "-monitor", "none",
         "-serial", "none", "-dtb", str(dtb)],
        capture_output=True,
        text=True,
        check=False,
    )

    assert result.returncode != 0
    assert "MMIX virt does not accept a user-supplied DTB" in result.stderr


def test_canonical_dtb_dump_is_deterministic(qemu, workdir):
    blobs = []

    for index in range(2):
        dtb = workdir / f"canonical-{index}.dtb"
        subprocess.run(
            [qemu, "-machine", f"virt,dumpdtb={dtb}", "-display", "none",
             "-monitor", "none", "-serial", "none"],
            capture_output=True,
            text=True,
            check=True,
        )
        blobs.append(dtb.read_bytes())

    assert blobs[0] == blobs[1]
    assert struct.unpack(">I", blobs[0][:4])[0] == 0xD00DFEED
    assert struct.unpack(">I", blobs[0][4:8])[0] == len(blobs[0])
    assert len(blobs[0]) <= 2 * 1024 * 1024


@pytest.mark.boot_integration
def test_firmware_dtb_matches_other_boot_modes(qemu, workdir):
    bios = workdir / "firmware-fdt.bin"
    kernel = workdir / "direct-fdt.elf"
    bios.write_bytes(halt())
    kernel.write_bytes(elf64_image(
        0, halt(), entry=1 << 63, virtual_address=1 << 63
    ))
    blobs = []

    for name, machine, args in (
        ("erased", "virt", ("-bios", "none")),
        ("direct", "virt,elf-startup=platform",
         ("-bios", "none", "-kernel", str(kernel))),
        ("firmware", "virt", ("-bios", str(bios))),
    ):
        dtb = workdir / f"canonical-{name}.dtb"
        subprocess.run(
            [qemu, "-machine", f"{machine},dumpdtb={dtb}",
             "-display", "none",
             "-monitor", "none", "-serial", "none", *args],
            capture_output=True,
            text=True,
            check=True,
        )
        blobs.append(dtb.read_bytes())

    assert blobs[0] == blobs[1] == blobs[2]


def test_firmware_dtb_is_preplacement_description(qemu, workdir):
    bios = workdir / "firmware-preplacement-fdt.bin"
    kernel = workdir / "firmware-payload.bin"
    initrd = workdir / "firmware-initrd.bin"
    dtb = workdir / "firmware-preplacement.dtb"
    command_line = b"firmware keeps payload placement"

    bios.write_bytes(halt())
    kernel.write_bytes(b"opaque kernel payload")
    initrd.write_bytes(b"opaque initrd payload")
    subprocess.run(
        [qemu, "-machine", f"virt,dumpdtb={dtb}", "-display", "none",
         "-monitor", "none", "-serial", "none", "-bios", bios,
         "-kernel", kernel, "-initrd", initrd, "-append",
         command_line.decode("ascii")],
        capture_output=True,
        check=True,
    )

    blob = dtb.read_bytes()
    header = struct.unpack_from(">10I", blob)
    reservation_offset = header[4]
    first_reservation = struct.unpack_from(">QQ", blob, reservation_offset)

    assert command_line + b"\0" in blob
    assert b"linux,initrd-start\0" not in blob
    assert b"linux,initrd-end\0" not in blob
    assert first_reservation == (0, 0)
