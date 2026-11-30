#!/usr/bin/env python3
"""Measure a linked Sector Zero build and compare it with a saved report (bytes)."""

import argparse
import json
import os
import re
import subprocess
from pathlib import Path


def output(*args):
    return subprocess.check_output(args, text=True, env={**os.environ, "LC_ALL": "C"})


def sections(path):
    """GNU readelf -SW columns: index, name, type, address, offset, size, entry size, flags."""
    result = {}
    for line in output("readelf", "-SW", path).splitlines():
        match = re.match(r"\s*\[\s*(\d+)\]\s+(\.\S+)\s+(\w+)\s+\w+\s+\w+\s+(\w+)\s+\w+\s+(\S+)", line)
        if match:
            index, name, kind, size, flags = match.groups()
            if "A" in flags:
                result[index] = (name, int(size, 16), kind == "NOBITS")
    return result


def linked_sizes(elf, layout):
    image, ram = {}, {}
    filename = ""
    for line in output("readelf", "-sW", elf).splitlines():
        fields = line.split()
        if len(fields) >= 4 and fields[3] == "FILE":
            # LTO can emit a FILE record with an empty name.
            filename = fields[7] if len(fields) == 8 else ""
        if len(fields) != 8:
            continue
        _, _, size, kind, binding, _, index, name = fields
        if index not in layout or kind not in ("FUNC", "OBJECT") or not int(size, 0):
            continue
        if binding == "LOCAL" and filename:
            name = f"{filename}/{name}"
        group = ram if layout[index][2] else image
        group[name] = group.get(name, 0) + int(size, 0)
    return image, ram


def measure(args):
    build = args.build_dir
    elf = build / "sectorzero.elf"
    core = (build / "sectorzero.bin").read_bytes()
    layout = sections(elf)
    stored = {name: size for name, size, ram in layout.values() if not ram}
    reserved = {name: size for name, size, ram in layout.values() if ram}
    if not stored or core[12:16] != b"SZ86" or len(core) != int.from_bytes(core[16:20], "little"):
        raise ValueError(f"{build}: build the linked ELF and flat Sector Zero core first")
    stored["alignment gaps"] = len(core) - sum(stored.values())
    if stored["alignment gaps"] < 0:
        raise ValueError("the ELF sections exceed the flat core size; rebuild both files")
    totals = {"flat core": len(core)}
    for rom in args.rom or [p for p in (build / "sectorzero.rom", build / "sectorzero-hotkey.rom") if p.exists()]:
        data = rom.read_bytes()
        offset = data.find(core)
        if offset < 0 or data[:2] != b"\x55\xaa" or len(data) != 512 * data[2] or sum(data) % 256:
            raise ValueError(f"{rom}: expected a checksummed PCI ROM containing this flat core")
        totals[f"{rom.name} / slot"] = len(data)
        totals[f"{rom.name} / wrapper"] = offset
        totals[f"{rom.name} / free before checksum"] = len(data) - offset - len(core) - 1
    if args.packed_core:
        totals["packed core payload"] = args.packed_core.stat().st_size
    objects = {}
    inputs = list(build.glob("*.o"))
    if build.name in ("trace", "menu-trace") and (build.parent / "entry.o").exists():
        inputs.append(build.parent / "entry.o")
    for obj in inputs:
        amount = sum(size for _, size, ram in sections(obj).values() if not ram)
        if amount:
            objects[obj.name] = amount
    code_symbols, ram_symbols = linked_sizes(elf, layout)
    report = {
        "Images": totals,
        "Linked core sections": stored,
        "RAM-only sections": reserved,
        "Input objects before linking": objects,
        "Linked symbols in the image": code_symbols,
        "RAM-only symbols": ram_symbols,
    }
    if args.bios:
        inventory = json.loads(output(args.unibios, "inspect", "--json", args.bios))
        profile = inventory["profile"]
        if "free_bytes" in inventory["layout"]:
            totals[f"{profile} BIOS / free"] = inventory["layout"]["free_bytes"]
        report[f"{profile} BIOS / stored module records"] = {
            f"{m['key']} {m['name']}": m["record_bytes"] for m in inventory["modules"]
        }
    return report


def display(report, previous, top):
    for title, values in report.items():
        old = previous.get(title, {})
        print(f"\n{title} (bytes)")
        names = sorted(values, key=lambda n: (-values[n], n))
        if title in previous:
            # Optional artifacts omitted on this run have no comparable measurement.
            keys = values.keys() if title == "Images" else values.keys() | old.keys()
            names = sorted(keys,
                           key=lambda n: (-abs(values.get(n, 0) - old.get(n, 0)), -values.get(n, 0), n))
        if "symbols" in title:
            names = names[:top]
        for name in names:
            value = values.get(name, 0)
            delta = f"  {value - old.get(name, 0):+8d}" if title in previous else ""
            print(f"{value:9d}{delta}  {name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=Path("build"), help="directory with sectorzero.elf and .bin")
    parser.add_argument("--rom", type=Path, action="append", help="standalone ROM containing this core (repeatable)")
    parser.add_argument("--packed-core", type=Path, help="payload from the board's compressor, e.g. core.packed")
    parser.add_argument("--bios", type=Path, help="also inspect a complete board BIOS with UniBIOS")
    parser.add_argument("--unibios", default="unibios", help="path to the optional UniBIOS executable")
    parser.add_argument("--save", type=Path, help="save a JSON snapshot for later comparisons")
    parser.add_argument("--compare", type=Path, help="show changes against a JSON snapshot, largest changes first")
    parser.add_argument("--top", type=int, default=10, help="number of symbols per ranking (default: 10)")
    args = parser.parse_args()
    if args.top < 1:
        parser.error("--top must be positive")
    try:
        report = measure(args)
        previous = json.loads(args.compare.read_text()) if args.compare else {}
        display(report, previous, args.top)
        if args.save:
            args.save.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n")
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")


if __name__ == "__main__":
    main()
