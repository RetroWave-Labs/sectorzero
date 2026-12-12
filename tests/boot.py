"""QEMU integration tests. All writable media are disposable images."""

import argparse
import json
import os
import re
import select
import shutil
import socket
import struct
import subprocess
import tempfile
import time
from functools import partial
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
BANNER = b"Sector Zero " + subprocess.check_output(["python3", ROOT / "tools/version.py"]).strip()
STARTUP = BANNER + b" starting"
MENU = b"\x1b[?7h"  # terminal wrapping restored after a complete menu update
SYSMODS = Path("/usr/lib/syslinux/modules/bios")
CONTROLLERS = {"ehci": "usb-ehci", "ohci": "pci-ohci", "uhci": "piix3-usb-uhci"}
CASES = [
    "local",
    "chs",
    "floppy",
    "floppy-none",
    "floppy-empty",
    "floppy-a",
    "floppy-b-swap",
    "floppy-b-native",
    "floppy-post-alias",
    "floppy-post-two-drives",
    "cd",
    "rom",
    "rom-hotkey-timeout",
    "rom-hotkey-serial",
    "rom-hotkey-menu32",
    "rom-hotkey-keyboard",
    "rom-hotkey-ebda",
    "rom-hotkey-ebda-trace",
    "rom-hotkey-ebda-unchanged-count",
    "pxe",
    "pxelinux",
    "lpxelinux-reboot",
    "serial-reboot",
    "serial-menu",
    "serial-append",
    "serial-invalid",
    *CONTROLLERS,
    "usb-transport",
    "hub-ohci",
    "hub-uhci",
    "usb-names",
    "usb-cd",
    "local-cd",
    "usb-empty-reader",
    "local-cd-invalid-catalog",
    "usb-cd-hard-emulation",
    "usb-cd-later-entry",
    "usb-cd-image-io",
    "usb-cd-floppy-1200",
    "usb-cd-floppy-1440",
    "usb-cd-floppy-2880",
    "local-cd-floppy-2880",
    "ram",
    "partition",
    "late",
    "late-ohci",
    "scan-progress",
    "ohci-queue-recovery",
    "bad",
    "bad-trace",
    "uhci-sector-error",
    "keyboard-ehci",
    "keyboard-ohci",
    "keyboard-uhci",
    "keyboard-bios",
    "syslinux-usb-keyboard",
    "syslinux-keyboard-trace",
    "syslinux-uhci-keyboard",
    "hid-actions",
    "hid-actions-i8042",
    "local-int16",
    "uhci-buffered-int16",
    "resident",
    "ohci-a20",
    "bios-usb",
    "bios-usb-second",
    "bios-usb-ambiguous",
    "disk-trace",
    "companion",
    "read-retry",
    "ehci-halt",
    "ehci-ring",
    "usb11-companion",
]


class Guest:
    def __init__(self, args, tmp, vga=False, ps2=False, reboot=False, serial_index=0):
        self.log = b""
        self.pending = b""
        self.qmp = str(tmp / "qmp")
        self.proc = subprocess.Popen(
            [
                "qemu-system-i386",
                "-machine",
                "pc" if ps2 else "pc,i8042=off",
                "-global",
                "isa-fdc.fallback=none",  # No implicitly configured empty A: in disk/USB tests.
                "-m",
                "128",
                "-accel",
                "tcg",
                "-vga",
                "std" if vga else "none",
                "-display",
                "none",
                *(["-serial", "null"] * serial_index),
                "-serial",
                "stdio",
                "-monitor",
                "none",
                "-qmp",
                f"unix:{self.qmp},server=on,wait=off",
                *([] if reboot else ["-no-reboot"]),
                *args,
            ],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )

    def wait(self, marker, seconds=15):
        end = time.monotonic() + seconds
        while marker not in self.pending:
            left = end - time.monotonic()
            if left <= 0 or not select.select([self.proc.stdout], [], [], left)[0]:
                raise AssertionError(f"waiting for {marker!r}\n{self.log[-2200:]!r}")
            chunk = os.read(self.proc.stdout.fileno(), 65536)
            if not chunk:
                raise AssertionError(f"guest exited\n{self.log[-2200:]!r}")
            self.pending += chunk
            self.log += chunk
        before, self.pending = self.pending.split(marker, 1)
        return before

    def send(self, keys):
        self.proc.stdin.write(keys)
        self.proc.stdin.flush()

    def press(self, keys):
        self.command("human-monitor-command", **{"command-line": f"sendkey {keys} 45"})
        time.sleep(0.10)  # release before the next key press

    def key_event(self, key, down):
        event = {"type": "key", "data": {"key": {"type": "qcode", "data": key}, "down": down}}
        self.command("input-send-event", events=[event])

    def command(self, command, **arguments):
        with socket.socket(socket.AF_UNIX) as conn:
            conn.connect(self.qmp)
            stream = conn.makefile("rwb", buffering=0)
            stream.readline()
            for req in (
                {"execute": "qmp_capabilities"},
                {"execute": command, "arguments": arguments},
            ):
                stream.write(json.dumps(req).encode() + b"\n")
                while True:
                    result = json.loads(stream.readline())
                    if "error" in result:
                        raise AssertionError(result)
                    if "return" in result:
                        break
            return result["return"]

    def close(self):
        self.proc.terminate()
        self.proc.wait(timeout=5)


def qtest_command(stream, line):
    stream.write((line + "\n").encode())
    reply = stream.readline().split()
    assert reply and reply[0] == b"OK", reply
    return int(reply[1], 0) if len(reply) == 2 else None


def run(*args):
    subprocess.run(
        list(map(str, args)), cwd=ROOT, check=True, stdout=subprocess.DEVNULL
    )


def entry(kind, tmp, cmdline=""):
    if kind == "usb11-companion":
        run("make", "-s", "build/sectorzero-usb11.lkrn")
        return ["-kernel", str(BUILD / "sectorzero-usb11.lkrn")]
    if kind == "debug":
        run("make", "-s", "build/sectorzero-trace.lkrn")
        return ["-kernel", str(BUILD / "sectorzero-trace.lkrn")]
    if kind == "chs":
        core = tmp / "noedd.bin"
        floppy = tmp / "noedd.img"
        run("nasm", "-f", "bin", ROOT / "tests/noedd.asm", "-o", core)
        run(
            "nasm",
            "-f",
            "bin",
            f'-DCORE_FILE="{core}"',
            ROOT / "boot/floppy.asm",
            "-o",
            floppy,
        )
        return ["-drive", f"file={floppy},format=raw,if=floppy", "-boot", "a"]
    if kind == "linux":
        return ["-kernel", str(BUILD / "sectorzero.lkrn")] + (["-append", cmdline] if cmdline else [])
    if kind == "floppy":
        return [
            "-drive",
            f"file={BUILD}/sectorzero.img,format=raw,if=floppy,readonly=on",
            "-boot",
            "a",
        ]
    if kind == "cd":
        return ["-cdrom", str(BUILD / "sectorzero.iso"), "-boot", "d"]
    if kind == "rom":
        return ["-option-rom", str(BUILD / "sectorzero.rom"), "-nic", "none"]
    if kind in ("rom-hotkey", "rom-hotkey-menu32"):
        rom = tmp / "e1000.rom"
        flags = []
        if kind == "rom-hotkey-menu32":
            run("make", "-s", "build/menu-trace/sectorzero.bin")
            flags = ["-DSECTORZERO_DEBUG", "-DROM_SLOT_BYTES=32768", '-DCORE_FILE="build/menu-trace/sectorzero.bin"']
        run("nasm", *flags, "-DROM_HOTKEY", "-DPCI_VENDOR=0x8086", "-DPCI_DEVICE=0x100e",
            "-f", "bin", ROOT / "boot/rom.asm", "-o", rom)
        run("python3", ROOT / "tools/rom.py", rom)
        return ["-netdev", "user,id=n,restrict=on", "-device", f"e1000,netdev=n,romfile={rom}"]
    if kind.startswith("rom-hotkey-ebda"):
        probe = tmp / "ebda.bin"
        disk = tmp / "ebda.img"
        flags = ["-DKEEP_MEMORY_COUNT"] if kind.endswith("unchanged-count") else []
        if kind.endswith("-trace"):
            flags.append("-DSECTORZERO_DEBUG")
        run("nasm", *flags, "-f", "bin", ROOT / "tests/rom-ebda.asm", "-o", probe)
        run("nasm", f'-DCORE_FILE="{probe}"', "-f", "bin", ROOT / "boot/floppy.asm", "-o", disk)
        return ["-drive", f"file={disk},format=raw,if=floppy,readonly=on", "-boot", "a", "-nic", "none"]
    if kind in ("pxelinux", "lpxelinux-reboot"):
        tftp = tmp / "tftp"
        tftp.mkdir(exist_ok=True)
        name = "pxelinux.0"
        modules = ["ldlinux.c32"]
        cfg = "DEFAULT sz\nLABEL sz\n LINUX sectorzero.lkrn\n"
        if kind == "lpxelinux-reboot":
            name = "lpxelinux.0"
            modules += ["menu.c32", "libcom32.c32", "libutil.c32"]
            # With no timeout, only keyboard navigation can launch Sector Zero.
            cfg = ("SERIAL 0 115200\nUI menu.c32\nTIMEOUT 0\nMENU TITLE Network boot\n"
                   "LABEL stay\n MENU DEFAULT\n MENU LABEL Stay in menu\n COM32 menu.c32\n"
                   "LABEL sz\n MENU LABEL Launch Sector Zero\n LINUX sectorzero.lkrn\n")
        if cmdline:
            cfg += f" APPEND {cmdline}\n"
        for path in (Path("/usr/lib/PXELINUX") / name, BUILD / "sectorzero.lkrn",
                     *(SYSMODS / module for module in modules)):
            shutil.copy(path, tftp)
        (tftp / "pxelinux.cfg").mkdir(exist_ok=True)
        (tftp / "pxelinux.cfg/default").write_text(cfg)
    else:
        tftp, name = BUILD, "sectorzero.pxe"
    return ["-boot", "n", "-nic", f"user,model=e1000,tftp={tftp},bootfile={name}"]


def syslinux_disk(tmp, kernel=None, prompt=False):
    image = tmp / "syslinux.img"
    with image.open("wb") as f:
        f.truncate(32 << 20)
    run("mformat", "-i", image, "::")
    run("syslinux", "--install", image)
    config = tmp / "syslinux.cfg"
    if kernel:
        label, file, filename = (
            "LINUX openwrt.bin\n APPEND console=ttyS0,115200n8",
            kernel,
            "openwrt.bin",
        )
    else:
        file = tmp / "next.bs"
        run("nasm", "-DOPTICAL", "-f", "bin", ROOT / "tests/record.asm", "-o", file)
        with file.open("r+b") as sector:
            sector.truncate(512)
        label, filename = "BOOT next.bs", "next.bs"
    settings = "PROMPT 1\nTIMEOUT 0\nDEFAULT manual" if prompt else "DEFAULT probe"
    config.write_text(f"SERIAL 0 115200\n{settings}\nLABEL probe\n {label}\n")
    for source, name in (
        (config, "syslinux.cfg"),
        (SYSMODS / "ldlinux.c32", "ldlinux.c32"),
        (file, filename),
    ):
        run("mcopy", "-o", "-i", image, source, "::" + name)
    return image


def partitioned(tmp, volume):
    disk = tmp / "partitioned.img"
    mbr = bytearray(512)
    code = Path("/usr/lib/syslinux/mbr/mbr.bin").read_bytes()
    mbr[: len(code)] = code
    count = volume.stat().st_size // 512
    mbr[446:462] = struct.pack(
        "<B3sB3sII", 0x80, b"\x20\x21\0", 6, b"\xfe\xff\xff", 2048, count
    )
    mbr[510:] = b"\x55\xaa"
    with disk.open("wb") as out, volume.open("rb") as src:
        out.write(mbr)
        out.seek(2048 * 512)
        shutil.copyfileobj(src, out)
        out.seek(2048 * 512 + 28)
        out.write(struct.pack("<I", 2048))
    return disk


def usb_args(controller, image, optical=False):
    args = ["-device", CONTROLLERS[controller] + ",id=hc"]
    args += [
        "-drive",
        f"if=none,id=medium,file={image},format=raw,readonly=on,media={'cdrom' if optical else 'disk'}",
    ]
    args += [
        "-device",
        "usb-bot,bus=hc.0,port=1,id=bot",
        "-device",
        ("scsi-cd" if optical else "scsi-hd") + ",bus=bot.0,drive=medium",
    ]
    return args


def isolinux_cd(tmp):
    directory = tmp / "iso"
    directory.mkdir(exist_ok=True)
    for path in (Path("/usr/lib/ISOLINUX/isolinux.bin"), SYSMODS / "ldlinux.c32"):
        shutil.copy(path, directory)
    run(
        "nasm",
        "-DOPTICAL",
        "-f",
        "bin",
        ROOT / "tests/record.asm",
        "-o",
        directory / "probe.bs",
    )
    with (directory / "probe.bs").open("r+b") as sector:
        sector.truncate(512)
    (directory / "isolinux.cfg").write_text(
        "SERIAL 0 115200\nDEFAULT probe\nLABEL probe\n BOOT probe.bs\n"
    )
    image = tmp / "payload.iso"
    run(
        "xorriso",
        "-as",
        "mkisofs",
        "-quiet",
        "-V",
        "SECTOR_ZERO_TEST",
        "-b",
        "isolinux.bin",
        "-no-emul-boot",
        "-boot-load-size",
        "4",
        "-boot-info-table",
        "-o",
        image,
        directory,
    )
    return image


def optical_error_fixture(iso, case, tmp):
    data = bytearray(iso.read_bytes())
    catalog_lba, = struct.unpack_from("<I", data, 17 * 2048 + 71)
    catalog = catalog_lba * 2048
    entry = catalog + 32
    if case == "local-cd-invalid-catalog":
        data[catalog + 28] ^= 1
        reason = "invalid El Torito catalog"
    elif case == "usb-cd-image-io":
        image_lba, = struct.unpack_from("<I", data, entry + 8)
        # Allow the first image sector to load, then fail both attempts at the next.
        struct.pack_into("<H", data, entry + 6, 8)
        iso.write_bytes(data)
        fault = tmp / "cd-read.conf"
        fault.write_text(f'[inject-error]\nevent = "read_aio"\nsector = "{(image_lba + 1) * 4}"\nerrno = "5"\n')
        message = f"Boot failed: cannot read boot image at CD LBA 0x{image_lba + 1:08x}"
        return f"blkdebug:{fault}:{iso}", message.encode()
    else:
        if case == "usb-cd-later-entry":
            section = entry + 32
            data[section:section+4] = bytes((0x91, 0, 1, 0))
            data[section+32:section+64] = data[entry:entry+32]
        data[entry + 1] = 4
        reason = "hard disk emulation unsupported"
    iso.write_bytes(data)
    if case == "usb-cd-later-entry":
        return iso, b"ISOLINUX PAYLOAD OK"
    return iso, f"Boot failed: {reason} at CD LBA 0x{catalog_lba:08x}".encode()


def floppy_cd(tmp, kib):
    media, spt = {1200: (1, 15), 1440: (2, 18), 2880: (3, 36)}[kib]
    directory = tmp / "floppy-cd"
    directory.mkdir(exist_ok=True)
    floppy = directory / "boot.img"
    run("nasm", f"-DFLOPPY_MEDIA={media}", f"-DFLOPPY_SPT={spt}", "-f", "bin",
        ROOT / "tests/record.asm", "-o", floppy)
    with floppy.open("r+b") as f:
        f.truncate(kib * 1024)
    image = tmp / "floppy-cd.iso"
    run("xorriso", "-as", "mkisofs", "-quiet", "-V", "SECTOR_ZERO_TEST", "-b", "boot.img",
        "-boot-load-size", "1", "-o", image, directory)
    return image


def choose_drive(guest, menu, target):
    choices = re.findall(rb"^ [ >] ((?:USB |BIOS|RAM ): [^\r\n]+)", menu, re.MULTILINE)
    for index, label in enumerate(choices, 1):
        if label.startswith(target):
            guest.send(str(index).encode())
            break
    else:
        raise AssertionError(f"{target!r} missing from {menu!r}")
    return guest.wait(MENU)


def select_drive(guest, menu, target):
    choose_drive(guest, menu, target)
    guest.send(b"\r")


def check_floppy_post(name, tmp, log_dir):
    run("make", "-s", "build/floppy-post.lkrn")
    image = tmp / "floppy-post.img"
    run("nasm", "-DCHS_TEST", "-f", "bin", ROOT / "tests/record.asm", "-o", image)
    with image.open("ab") as f:
        f.truncate(1440 * 1024)
    units = 2 if name == "floppy-post-two-drives" else 1
    args = ["-kernel", str(BUILD / "floppy-post.lkrn"), "-device", "pci-ohci,id=hc"]
    for unit in range(units):
        args += ["-drive", f"if=floppy,index={unit},id=fd{unit},file={image},format=raw,readonly=on"]
    args += ["-drive", f"if=none,id=medium,file={image},format=raw,readonly=on",
             "-device", "usb-storage,bus=hc.0,port=1,id=reader,drive=medium"]
    if units == 1:
        args += ["-drive", f"if=none,id=again,file={image},format=raw,readonly=on"]
    guest = Guest(args, tmp)
    try:
        def check_menu(menu, reader):
            assert menu.count(b"BIOS: Floppy A:") == 1, menu
            assert menu.count(b"USB : Floppy ") == int(reader), menu
            assert menu.count(b"BIOS: Floppy B:") == int(units == 2 or not reader), menu

        menu = guest.wait(MENU)
        check_menu(menu, True)
        guest.send(b"r")
        menu = guest.wait(MENU)
        check_menu(menu, True)
        stats = {r["device"]: r["stats"] for r in guest.command("query-blockstats") if "device" in r}
        assert all(stats[f"fd{unit}"]["rd_operations"] == 0 for unit in range(units))
        if units == 1:
            guest.command("device_del", id="reader")
            guest.send(b"r")
            check_menu(guest.wait(MENU), False)
            guest.command("device_add", driver="usb-storage", bus="hc.0", port="1", drive="again")
            guest.send(b"r")
            menu = guest.wait(MENU)
            check_menu(menu, True)
        select_drive(guest, menu, b"USB : Floppy ")
        guest.wait(b"PAYLOAD READ OK")
    finally:
        if log_dir:
            (log_dir / f"{name}.log").write_bytes(guest.log)
        guest.close()


def check_bios_floppy(name, tmp, log_dir):
    units = 2 if name.startswith("floppy-b-") else int(name != "floppy-none")
    native = name == "floppy-b-native"
    args = entry("linux", tmp)
    hd = tmp / "floppy-test-hd.img"
    with hd.open("wb") as f:
        f.seek(512)
        f.write(b"H")
        f.truncate(2 << 20)
    args += ["-drive", f"if=ide,file={hd},format=raw"]
    for unit in range(units):
        image = tmp / f"fd{unit}.img"
        run("nasm", "-f", "bin", f"-DUNIT={unit}", f"-DBOOT_DL={unit if native else 0}",
            f"-DDRIVES={units}", ROOT / "tests/floppy.asm", "-o", image)
        with image.open("ab") as f:
            f.truncate((1200 if unit else 1440) * 1024)
        if name == "floppy-empty":
            args += ["-drive", "if=none,id=fd0,readonly=on", "-device", "floppy,unit=0,drive=fd0,drive-type=144"]
        else:
            args += ["-drive", f"if=floppy,index={unit},id=fd{unit},file={image},format=raw,readonly=on"]

    guest = Guest(args, tmp)
    try:
        menu = guest.wait(MENU)
        guest.send(b"r")
        rescanned = guest.wait(MENU)
        for rows in (menu, rescanned):
            assert rows.count(b"BIOS: Floppy ") == units, rows
            assert (b"BIOS: Floppy A:" in rows) == (units > 0), rows
            assert (b"BIOS: Floppy B: [boot as A:]" in rows) == (units == 2), rows
        if units and name != "floppy-empty":
            stats = {r["device"]: r["stats"] for r in guest.command("query-blockstats") if "device" in r}
            for unit in range(units):
                assert stats[f"fd{unit}"]["rd_operations"] == 0, "floppy read before selection"
        if units == 0:
            return
        if units == 2:
            update = choose_drive(guest, rescanned, b"BIOS: Floppy B:")
            assert b"> BIOS: Floppy B: [boot as A:]  S toggle" in update, update
            if native:
                guest.send(b"pS")  # P must not offer partitions on a floppy
                assert b"> BIOS: Floppy B: [boot as B:]" in guest.wait(MENU)
        else:
            choose_drive(guest, rescanned, b"BIOS: Floppy A:")
        guest.send(b"\r")
        if name == "floppy-empty":
            guest.wait(b"Boot failed: could not read floppy boot sector.")
            guest.wait(MENU)
            guest.command("blockdev-change-medium", device="fd0", filename=str(tmp / "fd0.img"), format="raw",
                          **{"read-only-mode": "read-only"})
            guest.send(b"\r")
        letter = "B" if units == 2 else "A"
        guest.wait(f"FLOPPY {letter} AS {'B' if native else 'A'} OK".encode())
    finally:
        if log_dir:
            (log_dir / f"{name}.log").write_bytes(guest.log)
        guest.close()


def check_hub(controller, tmp, log_dir):
    image = partitioned(tmp, syslinux_disk(tmp, prompt=True))
    args = ["-device", CONTROLLERS[controller] + ",id=hc",
            "-device", "usb-hub,bus=hc.0,port=1,port-power=on,ports=4",
            "-device", "usb-hub,bus=hc.0,port=1.4,port-power=on,ports=4",
            "-drive", f"if=none,id=stick,file={image},format=raw,readonly=on",
            "-drive", f"if=none,id=again,file={image},format=raw,readonly=on",
            "-device", "usb-storage,id=removable,bus=hc.0,port=1.4.1,drive=stick",
            "-device", "usb-kbd,bus=hc.0,port=1.2,usb_version=1"]
    if controller == "uhci":
        # Two buffered keyboards below one root port must have distinct DMA queues.
        args += ["-device", "usb-kbd,bus=hc.0,port=1.4.2,usb_version=1"]
    guest = Guest(entry("linux", tmp) + args, tmp)
    try:
        menu = guest.wait(MENU)
        path = f"[{controller.upper()} port 1.4.1]".encode()
        assert path in menu, menu
        guest.command("device_del", id="removable")
        guest.press("r")
        assert path not in guest.wait(MENU)
        guest.command("device_add", driver="usb-storage", id="reinserted", bus="hc.0", port="1.4.3", drive="again")
        guest.press("r")
        menu = guest.wait(MENU)
        assert path not in menu and path.replace(b".1]", b".3]") in menu, menu
        select_drive(guest, menu, b"USB : ")
        guest.wait(b"boot:")
        for key in "probe":
            guest.press(key)
            guest.wait(key.encode())
        guest.press("ret")
        guest.wait(b"ISOLINUX PAYLOAD OK")
    finally:
        guest.close()
        if log_dir:
            (log_dir / f"hub-{controller}.log").write_bytes(guest.log)


def launch_from_network_menu(guest):
    guest.wait(b"Network boot", 35)
    guest.wait(b"Launch Sector Zero")
    guest.press("down")
    guest.press("ret")
    guest.wait(STARTUP)


def boot_usb_prompt(guest, menu):
    target = re.search(rb"^ [ >] (USB : [^\r\n]+ \[EHCI port 1\])\r?$", menu, re.MULTILINE)
    assert target, menu
    selected = b" > " + target[1]
    if selected not in menu:
        guest.press("down")
        assert selected in guest.wait(MENU)
    guest.press("ret")
    guest.wait(b"boot:")


def check_hid_actions(guest):
    # Input events describe physical transitions. QEMU injects no autorepeat.
    guest.key_event("down", True)
    guest.wait(MENU)
    guest.wait(MENU, 2)
    guest.key_event("down", False)
    for chord in ("delete", "ctrl-delete", "alt-delete"):
        guest.press(chord)
    guest.send(b"1")
    assert STARTUP not in guest.wait(MENU)
    guest.press("ctrl-alt-delete")
    guest.wait(STARTUP)
    menu = guest.wait(MENU)
    select_drive(guest, menu, b"USB : ")
    guest.wait(b"boot:")
    guest.key_event("v", True)
    guest.wait(b"v")
    start = time.monotonic()
    guest.wait(b"vvv", 3)
    assert time.monotonic() - start >= 0.35, "typematic started too soon"
    guest.key_event("shift", True)
    guest.wait(b"VV", 2)
    guest.key_event("v", False)
    guest.key_event("shift", False)
    guest.press("x")
    guest.wait(b"x")
    time.sleep(0.35)
    guest.press("k")
    assert guest.wait(b"k") == b"", "character repeated after release"
    guest.press("ctrl_r-alt_r-kp_decimal")
    guest.wait(STARTUP)
    assert b"USB : " in guest.wait(MENU)
    guest.key_event("down", True)
    guest.wait(MENU)
    guest.wait(MENU, 2)
    guest.command("device_del", id="typing_kbd")
    time.sleep(0.3)
    guest.send(b"1")
    guest.wait(b"> BIOS: Disk")
    guest.wait(MENU)
    time.sleep(0.35)
    guest.send(b"2")
    assert b"> USB : " in guest.wait(MENU), "repeat continued after unplug"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--case", choices=[*CASES, "openwrt"], action="append")
    parser.add_argument("--openwrt", type=Path)
    parser.add_argument("--openwrt-controller", choices=CONTROLLERS, default="ehci")
    parser.add_argument(
        "--log-dir", type=Path, help="save each guest's serial transcript"
    )
    args = parser.parse_args()
    if args.log_dir:
        args.log_dir.mkdir(parents=True, exist_ok=True)
    cases = args.case or CASES.copy()
    if "openwrt" in cases and not args.openwrt:
        parser.error("the openwrt case requires --openwrt PATH")
    if args.openwrt and "openwrt" not in cases:
        cases.append("openwrt")
    with tempfile.TemporaryDirectory(dir=BUILD) as work:
        tmp = Path(work)
        disk = tmp / "probe.img"
        run("nasm", "-f", "bin", ROOT / "tests/record.asm", "-o", disk)
        with disk.open("ab") as f:
            f.truncate(2 << 20)
        for name in cases:
            if name == "usb-transport":
                run("make", "-s", "build/usb-transport.lkrn")
                guest = Guest(["-kernel", str(BUILD / "usb-transport.lkrn"), "-device", "piix3-usb-uhci,id=hc",
                               "-device", "usb-kbd,bus=hc.0,port=1,usb_version=1",
                               "-device", "usb-kbd,bus=hc.0,port=2,usb_version=1"], tmp)
                try:
                    guest.wait(b"USB transport checks passed")
                finally:
                    guest.close()
                    if args.log_dir:
                        (args.log_dir / f"{name}.log").write_bytes(guest.log)
                print("PASS", name, flush=True)
                continue
            if name.startswith("floppy-"):
                if name.startswith("floppy-post-"):
                    check_floppy_post(name, tmp, args.log_dir)
                else:
                    check_bios_floppy(name, tmp, args.log_dir)
                print("PASS", name, flush=True)
                continue
            if name in ("hub-uhci", "hub-ohci"):
                check_hub(name[4:], tmp, args.log_dir)
                print("PASS", name, flush=True)
                continue
            media, target, success = [], None, b"PAYLOAD READ OK"
            cmdline = ""
            hid_actions = name in ("hid-actions", "hid-actions-i8042")
            network_reboot = name == "lpxelinux-reboot"
            uhci_keyboard = name == "syslinux-uhci-keyboard" or hid_actions or network_reboot
            syslinux_keyboard = uhci_keyboard or name in ("syslinux-usb-keyboard", "syslinux-keyboard-trace")
            start = (
                name if name in {"floppy", "cd", "rom", "pxe", "pxelinux", "lpxelinux-reboot"} else "linux"
            )
            if name.startswith("rom-hotkey-"):
                start = name if name.startswith("rom-hotkey-ebda") or name == "rom-hotkey-menu32" else "rom-hotkey"
            if name == "local" or start in ("rom-hotkey", "rom-hotkey-menu32"):
                media = ["-drive", f"file={disk},format=raw,if=ide"]
                target = b"BIOS: Disk"
            if name in ("bios-usb", "bios-usb-second", "bios-usb-ambiguous"):
                alias = tmp / "alias.img"
                drive = 0x81 if name == "bios-usb-second" else 0x80
                run("nasm", f"-DALIAS_DRIVE={drive}", "-f", "bin", ROOT / "tests/record.asm", "-o", alias)
                with alias.open("r+b") as f:
                    f.seek(440)
                    f.write(struct.pack("<I", 0x57414C58))
                    f.truncate(2 << 20)
                media = usb_args("ehci", alias)
                target = f"BIOS: Disk [0x{drive:02x}]".encode()
                if name == "bios-usb-second":
                    ide = tmp / "alias-ide.img"
                    shutil.copyfile(disk, ide)
                    with ide.open("r+b") as f:
                        # Same capacity and disk ID, but a different boot sector.
                        f.seek(440)
                        f.write(struct.pack("<I", 0x57414C58))
                        f.seek(512)
                        f.write(b"BIOS")
                    media += ["-drive", f"file={ide},format=raw,if=ide"]
                if name == "bios-usb-ambiguous":
                    media += ["-drive", f"file={alias},format=raw,if=none,id=clone,readonly=on",
                              "-device", "usb-storage,drive=clone,bus=hc.0,port=2"]
                    success = b"Boot failed: could not read disk sector 0."
            if name in ("serial-append", "serial-invalid"):
                if name == "serial-append":
                    start = "pxelinux"
                    cmdline = "console=tty0 console=ttyS0,38400 console=ttyS1,57600n8 quiet"
                else:
                    cmdline = "xconsole=ttyS1 console=ttyS4,9600 console=ttyS1,0 console=ttyS1,9600e7"
                media = ["-trace", f"enable=serial_update_parameters,file={tmp}/uart.trace"]
            if name == "serial-menu":
                second = tmp / "second.img"
                shutil.copyfile(disk, second)
                media = ["-drive", f"file={disk},format=raw,if=ide",
                         "-drive", f"file={second},format=raw,if=ide"]
            if name == "chs":
                legacy = tmp / "chs.img"
                run(
                    "nasm",
                    "-DCHS_TEST",
                    "-f",
                    "bin",
                    ROOT / "tests/record.asm",
                    "-o",
                    legacy,
                )
                with legacy.open("ab") as f:
                    f.truncate(2 << 20)
                start, target = "chs", b"BIOS: Fixture CF [0x80]"
                third = tmp / "third.img"
                shutil.copyfile(disk, third)
                media = ["-drive", f"file={legacy},format=raw,if=ide",
                         "-drive", f"file={disk},format=raw,if=ide",
                         "-drive", f"file={third},format=raw,if=ide"]
            if name in CONTROLLERS:
                media = usb_args(name, disk)
                target = b"USB : "
            if name == "usb-names":
                media = usb_args("ehci", disk)
                media[-1] += ",vendor=Kingston,product=DataTraveler 3.0"
                media += [
                    "-drive", f"if=none,id=second,file={disk},format=raw,readonly=on",
                    "-device", "usb-bot,bus=hc.0,port=2,id=bot2",
                    "-device", "scsi-hd,bus=bot2.0,drive=second,vendor= ,product= ",
                ]
            if name in ("ehci-halt", "ehci-ring"):
                media = usb_args("ehci", disk)
                media[1] += ",addr=08.0"
                media += ["-qtest", f"unix:{tmp}/qtest,server=on,wait=off", "-qtest-log", "/dev/null"]
            if name == "ehci-ring":
                target = b"USB : "
                media += ["-device", "usb-ehci,id=other,addr=09.0"]
            if name == "usb11-companion":
                start, target, success = name, b"USB : ", b"ISOLINUX PAYLOAD OK"
                media = usb_args("ehci", partitioned(tmp, syslinux_disk(tmp)))
                media[1] = "ich9-usb-ehci1,id=hc"
                media = [arg.replace("hc.0,port=1", "hc.0,port=4") for arg in media]
                media += [
                    "-device", "ich9-usb-uhci2,masterbus=hc.0,firstport=2,addr=09.0",
                    "-qtest", f"unix:{tmp}/qtest,server=on,wait=off", "-qtest-log", "/dev/null",
                ]
            if name == "uhci-sector-error":
                config = tmp / "sector-error.conf"
                config.write_text(
                    '[inject-error]\nevent = "read_aio"\nsector = "0"\nerrno = "5"\n'
                )
                media = usb_args("uhci", f"blkdebug:{config}:{disk}")
            if name == "ohci-queue-recovery":
                media = [
                    *usb_args("ohci", disk),
                    "-qtest", f"unix:{tmp}/qtest,server=on,wait=off",
                    "-qtest-log", "/dev/null",
                ]
                target = b"USB : "
            if name == "openwrt":
                start, target, success = "pxe", b"USB : ", b"Linux version"
                media = usb_args(
                    args.openwrt_controller,
                    partitioned(tmp, syslinux_disk(tmp, args.openwrt)),
                )
            if syslinux_keyboard:
                keyhc = "piix3-usb-uhci" if uhci_keyboard else "pci-ohci,num-ports=4"
                port = 2 if uhci_keyboard else 4
                media = usb_args("ehci", partitioned(tmp, syslinux_disk(tmp, prompt=True)))
                if network_reboot:
                    media[1] = "ich9-usb-ehci1,id=hc"
                    media += [
                        "-device", "ich9-usb-uhci1,masterbus=hc.0,firstport=0",
                        "-device", "usb-kbd,bus=hc.0,port=2,usb_version=1",
                        "-trace", f"file={tmp}/usb-reboot.trace",
                    ]
                elif name == "hid-actions-i8042":
                    media += ["-device", "usb-kbd,id=typing_kbd,bus=hc.0,port=2"]
                else:
                    media += [
                        "-device", f"{keyhc},id=keyhc",
                        "-device", f"usb-kbd,id=typing_kbd,bus=keyhc.0,port={port},usb_version=1",
                    ]
            if name in ("local-int16", "uhci-buffered-int16"):
                buffered = name == "uhci-buffered-int16"
                probe = tmp / "int16.img"
                flags = ["-DBUFFERED"] if buffered else []
                run("nasm", *flags, "-f", "bin", ROOT / "tests/int16.asm", "-o", probe)
                with probe.open("ab") as f:
                    f.truncate(2 << 20)
                media = [
                    "-drive", f"file={probe},format=raw,if=ide",
                    "-device", ("piix3-usb-uhci" if buffered else "pci-ohci") + ",id=keyhc",
                    "-device", "usb-kbd,id=probe_kbd,bus=keyhc.0,port=2,usb_version=1",
                ]
            if name == "ram":
                media = ["-initrd", str(syslinux_disk(tmp))]
                target, success = b"RAM : Disk", b"ISOLINUX PAYLOAD OK"
            if name == "partition":
                media = usb_args("ehci", partitioned(tmp, syslinux_disk(tmp)))
                target, success = b"USB : ", b"ISOLINUX PAYLOAD OK"
            if name == "scan-progress":
                media = ["-device", "pci-ohci"]
            if name in ("late", "late-ohci"):
                controller = CONTROLLERS["ohci" if name == "late-ohci" else "ehci"]
                media = [
                    "-device",
                    f"{controller},id=hc",
                    "-drive",
                    f"file={disk},if=none,id=late,format=raw,readonly=on",
                    "-drive",
                    f"file={disk},if=none,id=again,format=raw,readonly=on",
                ]
            if name == "late":
                ide = tmp / "late-ide.img"
                shutil.copyfile(disk, ide)
                media += ["-drive", f"file={ide},format=raw,if=ide",
                          "-device", "usb-kbd,bus=hc.0,port=3"]
            if name == "ohci-a20":
                floppy_dos = tmp / "a20.img"
                run("nasm", "-DA20_TEST", "-f", "bin", ROOT / "tests/record.asm", "-o", floppy_dos)
                with floppy_dos.open("ab") as f:
                    f.truncate(2 << 20)
                media, target = usb_args("ohci", floppy_dos), b"USB : "
            if name in ("resident", "disk-trace"):
                virtual = tmp / "resident.img"
                run(
                    "nasm",
                    "-DRESIDENT_TEST",
                    "-f",
                    "bin",
                    ROOT / "tests/record.asm",
                    "-o",
                    virtual,
                )
                with virtual.open("ab") as f:
                    f.truncate(2 << 20)
                existing = tmp / "existing.img"
                shutil.copy(disk, existing)
                with existing.open("r+b") as f:
                    f.seek(440)
                    f.write(struct.pack("<I", 0x1234ABCD))
                    f.seek(512)
                    f.write(b"BIOS")
                media = [
                    "-drive",
                    f"file={existing},format=raw,if=ide",
                    *usb_args("ehci", virtual),
                ]
                target = b"USB : "
            if name in ("bad", "bad-trace"):
                bad = tmp / "bad.img"
                bad.write_bytes(bytes(512 * 64))
                media = usb_args("ehci", bad)
            if name == "read-retry":
                image = tmp / "retry.img"
                run(
                    "nasm",
                    "-DRETRY_TEST",
                    "-f",
                    "bin",
                    ROOT / "tests/record.asm",
                    "-o",
                    image,
                )
                with image.open("r+b") as f:
                    f.truncate(2 << 20)
                    f.seek(37 * 512)
                    f.write(b"DATA")
                config = tmp / "blkdebug.conf"
                config.write_text(
                    '[inject-error]\nevent = "read_aio"\nsector = "37"\nerrno = "5"\nonce = "on"\nimmediately = "on"\n'
                )
                media, target = (
                    usb_args("ehci", f"blkdebug:{config}:{image}"),
                    b"USB : ",
                )
            if name.startswith("keyboard-") and name != "keyboard-bios":
                hc = name.split("-")[1]
                media = [*usb_args(hc, disk), "-device", "usb-kbd,bus=hc.0,port=2"]
            if name in ("companion", "keyboard-bios"):
                media = usb_args("ehci", disk)
                if name == "companion":
                    media[1] = "ich9-usb-ehci1,id=hc"
                    media += [
                        "-device",
                        "ich9-usb-uhci1,masterbus=hc.0,firstport=0",
                        "-device",
                        "usb-kbd,bus=hc.0,port=2,usb_version=1",
                    ]
                else:
                    media += ["-cpu", "pentium"]
            if name == "usb-empty-reader":
                iso = isolinux_cd(tmp)
                media = ["-device", "pci-ohci,id=hc", "-device", "usb-bot,bus=hc.0,id=bot",
                         "-drive", "if=none,id=tray,media=cdrom", "-device", "scsi-cd,bus=bot.0,drive=tray"]
                target, success = b"USB : CD-ROM SECTOR_ZERO_TEST [OHCI port 1]", b"ISOLINUX PAYLOAD OK"
            if name.startswith(("usb-cd", "local-cd")):
                if "-floppy-" in name:
                    iso = floppy_cd(tmp, int(name.rsplit("-", 1)[1]))
                else:
                    iso = isolinux_cd(tmp)
                    success = b"ISOLINUX PAYLOAD OK"
                if name in ("local-cd-invalid-catalog", "usb-cd-hard-emulation", "usb-cd-later-entry", "usb-cd-image-io"):
                    iso, success = optical_error_fixture(iso, name, tmp)
                if name.startswith("usb-cd"):
                    media, target = usb_args("ehci", iso, True), b"USB : CD-ROM SECTOR_ZERO_TEST [EHCI port 1]"
                else:
                    media, target = ["-cdrom", str(iso)], b"BIOS: CD-ROM SECTOR_ZERO_TEST [0xe0]"
                if "-floppy-" in name:
                    original = tmp / "original-floppy.img"
                    with original.open("wb") as f:
                        f.write(b"ORIG")
                        f.truncate(1440 * 1024)
                    media += ["-drive", f"file={original},format=raw,if=floppy,readonly=on"]
            if name in ("disk-trace", "bad-trace", "ohci-queue-recovery", "late-ohci", "uhci-sector-error",
                        "keyboard-ehci", "keyboard-bios", "syslinux-keyboard-trace", "syslinux-uhci-keyboard"):
                start = "debug"
            guest = Guest(
                entry(start, tmp, cmdline) + media,
                tmp,
                vga=(name.startswith("keyboard-") or syslinux_keyboard
                     or name in ("disk-trace", "scan-progress", "usb-names", "serial-menu", "rom-hotkey-keyboard")),
                ps2=name in ("ohci-a20", "keyboard-bios", "hid-actions-i8042", "rom-hotkey-keyboard"),
                reboot=hid_actions or network_reboot or name == "serial-reboot",
                serial_index=1 if name == "serial-append" else 0,
            )
            try:
                if start.startswith("rom-hotkey"):
                    prompt = b"Press 0 for boot menu: "
                    selected = b"Boot menu selected!"
                    guest.wait(prompt + b"2")
                    if name == "rom-hotkey-timeout":
                        began = time.monotonic()
                        assert guest.wait(b"\r\n", 6) == b"\b1\b0"
                        assert time.monotonic() - began >= 1.5
                        guest.wait(success, 8)
                        assert selected not in guest.log and STARTUP not in guest.log
                        print("PASS", name, flush=True)
                        continue
                    if name == "rom-hotkey-keyboard":
                        assert guest.wait(b"\b1") == b""
                        screen = tmp / "prompt.vga"
                        guest.command("pmemsave", val=0xb8000, size=80 * 25 * 2, filename=str(screen))
                        assert prompt + b"1 " in screen.read_bytes()[::2]
                        guest.press("0")
                    else:
                        guest.send(b"0")
                    assert guest.wait(selected + b"\r\n") == b"\b"
                    if start.startswith("rom-hotkey-ebda"):
                        output = guest.wait(b"POST EBDA OK")
                        if name == "rom-hotkey-ebda-trace":
                            assert re.search(rb"INT 19h: Guard map 8000  EBDA [0-9a-f]{4}>8fc0\r\n", output), output
                        print("PASS", name, flush=True)
                        continue
                    if name == "rom-hotkey-keyboard":
                        guest.command("pmemsave", val=0xb8000, size=80 * 25 * 2, filename=str(screen))
                        assert prompt + selected in screen.read_bytes()[::2]
                if network_reboot:
                    launch_from_network_menu(guest)
                    boot_usb_prompt(guest, guest.wait(MENU, 35))
                    for event in ("cpu_reset", "usb_ehci_opreg_write", "usb_uhci_mmio_writew"):
                        guest.command("trace-event-set-state", name=event, enable=True)
                    guest.press("ctrl-alt-delete")
                    launch_from_network_menu(guest)
                    # SeaBIOS can recover even if the loader leaves the ports active.
                    # Inspect writes before the CPU reset, excluding the new POST.
                    trace = (tmp / "usb-reboot.trace").read_text()
                    shutdown, reset, _ = trace.partition("cpu_reset ")
                    assert reset and re.search(r"\[CONFIGFLAG\] = 0x0+\b", shutdown), shutdown
                    assert re.search(r"usb_uhci_mmio_writew addr 0x0+, val 0x0*2\b", shutdown), shutdown
                    assert re.search(r"usb_uhci_mmio_writew addr 0x0*12, val 0x0+\b", shutdown), shutdown
                if name == "scan-progress":
                    for label in (b"Scanning devices ", b"Rescanning USB "):
                        guest.wait(label + b"|\b/\b-\b")
                        screen = tmp / "progress.vga"
                        guest.command("pmemsave", val=0xb8000, size=80 * 25 * 2, filename=str(screen))
                        chars = screen.read_bytes()[::2]
                        assert any(label + bytes([c]) in chars for c in b"|/-\\"), chars
                        guest.wait(b"\\\b")
                        guest.wait(b" \b\r\n")
                        if label.startswith(b"Scanning"):
                            guest.wait(MENU)
                            guest.send(b"r")
                menu = guest.wait(MENU, 35)
                if name == "usb-empty-reader":
                    assert menu.count(b"USB storage [OHCI port 1]: no medium") == 1, menu
                    assert b"USB : CD-ROM" not in menu
                    guest.command("blockdev-change-medium", device="tray", filename=str(iso), format="raw")
                    guest.send(b"r")
                    menu = guest.wait(MENU)
                    assert b"no medium" not in menu
                if name == "chs":
                    rows = (b" > BIOS: Fixture CF [0x80]\r\n"
                            b"   BIOS: Fixture IDE 81 [0x81]\r\n"
                            b"   BIOS: Disk [0x82]\r\n")
                    assert rows in menu, menu
                    guest.send(b"r")
                    menu = guest.wait(MENU)
                    assert rows in menu, menu
                if name == "serial-menu":
                    assert STARTUP + b"\r\n" in menu and b"\r\n" + BANNER + b"\r\n" in menu
                    assert b" > BIOS: Disk [0x80]\r\n   BIOS: Disk [0x81]" in menu
                    for key, drive, partition in [
                        (b"\x1b[A", 0x81, False), (b"p", 0x81, True),
                        (b"\x1bOB", 0x80, False), (b"\x1b[B", 0x81, False),
                        (b"\x1bOA", 0x80, False), (b"2", 0x81, False),
                    ]:
                        guest.send(key)
                        update = guest.wait(MENU)
                        row = f" > BIOS: Disk [0x{drive:02x}]".encode()
                        if partition:
                            row += b"  partition 1"
                        assert row in update and b"\x1b8" in update
                        assert b"\n" not in update and b"Sector Zero" not in update
                        screen = tmp / "menu.vga"
                        guest.command("pmemsave", val=0xb8000, size=80 * 25 * 2, filename=str(screen))
                        chars = screen.read_bytes()[::2]
                        lines = [chars[i:i + 80].rstrip() for i in range(0, len(chars), 80)]
                        assert [line for line in lines if b"> BIOS: Disk" in line] == [row]
                        assert lines.count(BANNER) == 1
                        assert sum(b"  partition" in line for line in lines) == int(partition)
                    guest.send(b"\r")
                    guest.wait(success)
                if name in ("serial-append", "serial-invalid"):
                    assert STARTUP in menu, menu
                    guest.send(b"r")
                    assert b"Rescanning USB" in guest.wait(MENU)
                    speed = 57600 if name == "serial-append" else 115200
                    settings = (tmp / "uart.trace").read_text().splitlines()[-1]
                    assert f"baudrate={speed} parity='N' data=8 stop=1" in settings, settings
                if name == "usb-names":
                    named = b"USB : Kingston DataTraveler 3.0 [EHCI port 1]"
                    unnamed = b"USB : Disk [EHCI port 2]"
                    usb_rows = b"   " + named + b"\r\n   " + unnamed + b"\r\n"
                    assert b" > BIOS: Disk [0x80]\r\n" in menu and usb_rows in menu
                    screen = tmp / "names.vga"
                    guest.command("pmemsave", val=0xb8000, size=80 * 25 * 2, filename=str(screen))
                    chars = screen.read_bytes()[::2]
                    lines = [chars[i:i + 80].rstrip() for i in range(0, len(chars), 80)]
                    assert b" > BIOS: Disk [0x80]" in lines
                    assert b"   " + named in lines and b"   " + unnamed in lines
                    guest.send(b"r")
                    menu = guest.wait(MENU)
                    assert usb_rows in menu
                    target = named
                if start == "debug":
                    assert b"Scanning devices " not in menu
                if name == "serial-reboot":
                    for key in (b"x", b"X"):
                        assert b" > " not in menu
                        guest.send(key)
                        guest.wait(b"Rebooting...")
                        guest.wait(STARTUP)
                        menu = guest.wait(MENU)
                elif hid_actions:
                    check_hid_actions(guest)
                elif syslinux_keyboard:
                    boot_usb_prompt(guest, menu)
                    if start == "debug":
                        # Tap at a steady cadence regardless of the guest's echo.
                        taps = "v" * 10 if uhci_keyboard else "aabbcc"
                        for char in taps:
                            guest.press(char)
                            time.sleep(0.4)
                        guest.wait(taps.encode(), 3)
                        screen = tmp / "keyboard.vga"
                        guest.command("pmemsave", val=0xb8000, size=12 * 160, filename=str(screen))
                        chars = screen.read_bytes()[::2]
                        controller = "UHCI" if uhci_keyboard else "OHCI"
                        down = "19" * 8 if uhci_keyboard else "0000040405050606"
                        read = " ".join(["2f76"] * 6) if uhci_keyboard else "1e61 1e61 3062 3062 2e63 2e63"
                        count = len(taps)
                        assert f"SZKBD {controller} P={port:02x} EP=81".encode() in chars, chars
                        assert f"RAW=0000000000000000 DOWN={down}".encode() in chars, chars
                        expected = rf"SZ16 PUT={count:04x} PEEK=[0-9a-f]{{4}} GET={count:04x} Q=00"
                        assert re.search(expected.encode(), chars), chars
                        assert f"READ={read}".encode() in chars, chars
                        events = " ".join(f"+{usage} -{usage}" for usage in
                                          (["19"] * 6 if uhci_keyboard else ["04", "04", "05", "05", "06", "06"]))
                        assert f"SZKEY RPT=0000 LAST=00 EVT={events}".encode() in chars, chars
                        guest.key_event("p", True)
                        guest.wait(b"ppp", 3)
                        guest.key_event("p", False)
                        guest.press("b")
                        guest.wait(b"b")
                        guest.command("pmemsave", val=0xb8000, size=12 * 160, filename=str(screen))
                        chars = screen.read_bytes()[::2]
                        assert re.search(rb"SZKEY RPT=(?!0000)[0-9a-f]{4} LAST=13 EVT=[^\r\n]*"
                                         rb"\+13 (?:\*13 )+-13 \+05", chars), chars
                        guest.press("ctrl-u")
                    if name == "syslinux-usb-keyboard":
                        guest.key_event("v", True)
                        guest.wait(b"vvv", 3)
                        guest.key_event("v", False)
                        guest.press("ctrl-u")
                    guest.press("shift-x")
                    guest.wait(b"X", 3)
                    guest.press("backspace")
                    for char in "probe":
                        guest.press(char)
                        guest.wait(char.encode(), 3)
                    guest.press("ret")
                    guest.wait(b"ISOLINUX PAYLOAD OK")
                if name in ("local-int16", "uhci-buffered-int16"):
                    if buffered:
                        guest.send(b"r")
                        menu = guest.wait(MENU)
                    select_drive(guest, menu, b"BIOS: Disk")
                    if buffered:
                        guest.wait(b"INT16 PAUSED")
                        for char in "vvkv":
                            guest.press(char)
                        # The emulated keyboard also buffers input. Unplug it before
                        # resuming so only reports already in guest RAM can be read.
                        guest.command("device_del", id="probe_kbd")
                        guest.send(b"g")
                        guest.wait(b"INT16 OK")
                if name == "local-int16":
                    for down, marker in [(True, b"INT16 CTRL"), (False, b"INT16 RELEASE")]:
                        guest.wait(marker)
                        guest.key_event("ctrl_r", down)
                    guest.wait(b"INT16 ARROW")
                    guest.press("down")
                    guest.wait(b"INT16 READ")
                    guest.press("k")
                    guest.wait(b"INT16 HOLD V")
                    guest.key_event("v", True)
                    guest.wait(b"INT16 V")
                    for minimum in (0.85, 0.40):
                        start = time.monotonic()
                        guest.wait(b"INT16 V", 3)
                        assert time.monotonic() - start >= minimum
                    guest.key_event("v", False)
                    guest.wait(b"INT16 OK")
                if name == "ohci-queue-recovery":
                    assert target in menu
                    location = re.search(rb"OHCI PCI ([0-9a-f]+) ID \w+ BAR0 ([0-9a-f]+)", menu)
                    bdf, bar = (int(x, 16) for x in location.groups())
                    # Hide the control list from the HC during the next port scan.
                    with socket.socket(socket.AF_UNIX) as qtest:
                        qtest.settimeout(5)
                        qtest.connect(str(tmp / "qtest"))
                        with qtest.makefile("rwb", buffering=0) as stream:
                            def command(line):
                                stream.write((line + "\n").encode())
                                reply = stream.readline().split()
                                assert reply and reply[0] == b"OK", reply
                                return int(reply[1], 0) if len(reply) == 2 else None

                            command(f"writel {bar + 0x20:#x} 0")
                            guest.send(b"r")
                            failed = guest.wait(MENU)
                            # Between scans the hardware is suspended, with DMA disabled.
                            assert command(f"readl {bar + 4:#x}") & 0xc0 == 0xc0
                            assert command(f"readl {bar + 0x18:#x}") == 0
                            command(f"outl 0xcf8 {0x80000004 | (bdf << 8):#x}")
                            assert command("inw 0xcfc") & 4 == 0
                    assert b"token 00000002 cc 0000000f" in failed
                    assert b"OHCI list 00000000 expected " in failed
                    assert b"OHCI frame start " in failed and b"OHCI idle, DMA off" in failed
                    assert target not in failed
                    guest.send(b"r")
                    menu = guest.wait(MENU)
                if name in ("late", "late-ohci"):
                    assert b"USB : " not in menu
                    if name == "late":
                        guest.send(b"p")
                        assert b"partition 1" in guest.wait(MENU)
                    else:
                        assert b"OHCI idle, DMA off" in menu
                    guest.command(
                        "device_add",
                        driver="usb-storage",
                        id="stick",
                        bus="hc.0",
                        drive="late",
                    )
                    if name == "late-ohci":
                        time.sleep(0.25)
                        guest.send(b"r")
                    menu = guest.wait(MENU)
                    assert b"USB : " in menu
                    if name == "late":
                        assert b"> BIOS: Disk [0x80]  partition 1" in menu
                    if name == "late-ohci":
                        assert b"OHCI port " in menu and b"USB storage last LBA " in menu
                    guest.command("device_del", id="stick")
                    time.sleep(0.25)
                    guest.send(b"r")
                    empty_menu = guest.wait(MENU)
                    assert b"USB : " not in empty_menu
                    if name == "late-ohci":
                        assert b"OHCI idle, DMA off" in empty_menu
                        # Attach on another port after the empty HC has already restarted.
                        guest.send(b"r")
                        guest.wait(b"OHCI watching root ports")
                        time.sleep(0.5)
                    else:
                        # Once the initial observation window expires, R still works.
                        time.sleep(3.5)
                    guest.command(
                        "device_add", driver="usb-storage", bus="hc.0", port="2", drive="again"
                    )
                    if name == "late":
                        time.sleep(0.4)
                        guest.send(b"p")
                        assert b"USB : " not in guest.wait(MENU)
                        guest.send(b"r")
                    menu = guest.wait(MENU)
                    if name == "late-ohci":
                        assert b"first 00000000 seen 00000002 change 00000002 stable 00000002" in menu
                        assert b"[OHCI port 2]" in menu
                    target = b"USB : "
                if name in ("bad", "bad-trace"):
                    select_drive(guest, menu, b"USB : ")
                    if name == "bad-trace":
                        guest.wait(b"Signature bytes at offset 510: 00000000")
                    guest.wait(b"Boot failed: disk sector 0 has no 55AA signature.")
                    guest.wait(MENU)
                if name == "uhci-sector-error":
                    select_drive(guest, menu, b"USB : ")
                    guest.wait(b"USB READ(10)")
                    guest.wait(b"Boot failed: could not read disk sector 0.")
                    guest.wait(MENU)
                if name == "ehci-ring":
                    # Both live controllers must have their own halted reclamation head.
                    with socket.socket(socket.AF_UNIX) as qtest:
                        qtest.settimeout(5)
                        qtest.connect(str(tmp / "qtest"))
                        with qtest.makefile("rwb", buffering=0) as stream:
                            command = partial(qtest_command, stream)
                            rings = []
                            for slot in (8, 9):
                                command(f"outl 0xcf8 {0x80000010 | (slot << 11):#x}")
                                cap = command("inl 0xcfc") & ~15
                                op = cap + (command(f"readl {cap:#x}") & 255)
                                assert command(f"readl {op + 4:#x}") & (1 << 15)
                                qh = command(f"readl {op + 0x18:#x}") & ~31
                                ring = []
                                while qh not in ring:
                                    assert qh and len(ring) < 4
                                    ring.append(qh)
                                    link = command(f"readl {qh:#x}")
                                    assert link & 31 == 2
                                    qh = link & ~31
                                assert len(ring) == 4 and qh == ring[0]
                                heads = [q for q in ring if command(f"readl {q+4:#x}") & 0x8000]
                                assert len(heads) == 1
                                head = heads[0]
                                assert command(f"readl {head+24:#x}") & 0x40
                                i = ring.index(head)
                                rings.append(ring[i:] + ring[:i])
                            assert set(rings[0]).isdisjoint(rings[1])
                            # Lose the bulk IN queue's next descriptor while idle. The first
                            # sector read must recover the endpoint and retry on the same disk.
                            bulk_in = rings[0][2]
                            assert command(f"readl {bulk_in+16:#x}") & ~31
                            command(f"writel {bulk_in+16:#x} 1")
                if name == "ehci-halt":
                    with socket.socket(socket.AF_UNIX) as qtest:
                        qtest.settimeout(5)
                        qtest.connect(str(tmp / "qtest"))
                        with qtest.makefile("rwb", buffering=0) as stream:
                            command = partial(qtest_command, stream)
                            command("outl 0xcf8 0x80004010")  # BAR0 at 00:08.0
                            cap = command("inl 0xcfc") & ~15
                            op = cap + (command(f"readl {cap:#x}") & 255)
                            cmd = command(f"readl {op:#x}")
                            assert (cmd >> 16) & 255 == 8
                            assert cmd & 1
                            command(f"writel {op:#x} {cmd & ~1:#x}")
                            select_drive(guest, menu, b"USB : ")
                            guest.wait(b"Boot failed: could not read disk sector 0.", 5)
                            command("outl 0xcf8 0x80004004")
                            assert command("inw 0xcfc") & 4 == 0
                    guest.wait(MENU)
                    guest.send(b"r")
                    menu = guest.wait(MENU)
                    assert b"[EHCI port " in menu
                    target = b"USB : "
                if name == "usb11-companion":
                    assert b"[UHCI port 2]" in menu and b"[EHCI port " not in menu
                    # The full-speed bus must keep sending frames while the user reads the menu.
                    with socket.socket(socket.AF_UNIX) as qtest:
                        qtest.settimeout(5)
                        qtest.connect(str(tmp / "qtest"))
                        with qtest.makefile("rwb", buffering=0) as stream:
                            command = partial(qtest_command, stream)
                            command("outl 0xcf8 0x80004820")  # UHCI BAR4 at 00:09.0
                            io = command("inl 0xcfc") & ~31
                            assert io and command(f"inw {io:#x}") & 1
                            first = command(f"inw {io + 6:#x}")
                            time.sleep(0.05)
                            assert command(f"inw {io + 6:#x}") != first
                    guest.send(b"r")
                    menu = guest.wait(MENU)
                    assert b"[UHCI port " in menu and b"[EHCI port " not in menu
                if name.startswith("keyboard-") or name == "companion":
                    assert b"USB : " in menu
                    guest.command(
                        "human-monitor-command", **{"command-line": "sendkey down"}
                    )
                    after = guest.wait(MENU)
                    assert b"> USB : " in after
                    if name == "keyboard-ehci":
                        assert b"Menu keyboard: USB HID" in after
                    if name == "keyboard-bios":
                        assert b"Menu keyboard: BIOS INT 16h" in after
                    guest.command(
                        "human-monitor-command", **{"command-line": "sendkey ret"}
                    )
                    guest.wait(success)
                if target:
                    if name == "bios-usb-ambiguous":
                        assert menu.count(b"USB : ") == 2
                    if name == "partition":
                        guest.send(b"2")
                        guest.wait(MENU)
                        for part in (1, 2, 3, 4, 0, 1):
                            guest.send(b"p")
                            row = guest.wait(MENU).split(b"Up/Down select")[0]
                            if part:
                                assert f"partition {part}".encode() in row
                            else:
                                assert b"partition" not in row
                            if part == 2:
                                guest.send(b"\x1b")
                                time.sleep(0.12)
                        guest.send(b"\r")
                    else:
                        select_drive(guest, menu, target)
                    if start == "debug" and target.startswith((b"USB", b"RAM")):
                        guest.wait(b"first INT 13h read")
                    guest.wait(success, 80)
                    if name == "disk-trace":
                        assert b"BIOS pre-USB DL=80 EDD MBR ID 1234abcd" in menu, menu
                        screen = tmp / "trace.vga"
                        guest.command("pmemsave", val=0xb8000, size=3 * 160, filename=str(screen))
                        chars = screen.read_bytes()[::2]
                        assert chars.startswith(b"SZ13 DONE")
                        assert b"LBA=0000000000000001 N=0001 DST=00007000" in chars[:80]
                        assert chars[80:].startswith(b"SZHC DONE")
                        assert chars[160:].startswith(b"SZERR ERROR")
                        assert b"LBA=0000000000100000" in chars[160:]
                    if name == "openwrt":
                        guest.wait(b"init: - preinit -", 60)
                if start != "debug":
                    for marker in (b"first INT 13h read", b"OHCI PCI ", b"USB storage last LBA",
                                   b"Menu keyboard:", b"USB READ(10)", b"Signature bytes at offset 510"):
                        assert marker not in guest.log, marker
                print("PASS", name, flush=True)
            finally:
                if args.log_dir:
                    (args.log_dir / f"{name}.log").write_bytes(guest.log)
                guest.close()


if __name__ == "__main__":
    main()
