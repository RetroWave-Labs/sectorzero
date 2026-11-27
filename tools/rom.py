"""Finalize the PCI ROM size and checksum, and the optional PnP checksum."""

import pathlib
import struct
import sys

path = pathlib.Path(sys.argv[1])
rom = bytearray(path.read_bytes())
rom.extend(bytes((1 << (len(rom) - 1).bit_length()) - len(rom)))
rom[2] = len(rom) // 512
pcir = struct.unpack_from("<H", rom, 0x18)[0]
assert rom[pcir : pcir + 4] == b"PCIR"
struct.pack_into("<H", rom, pcir + 16, rom[2])
pnp = struct.unpack_from("<H", rom, 0x1A)[0]
if pnp:
    assert rom[pnp : pnp + 4] == b"$PnP"
    rom[pnp + 9] = -sum(rom[pnp : pnp + 32]) & 255
rom[-1] = -sum(rom) & 255
assert len(rom) == rom[2] * 512 and sum(rom) % 256 == 0
path.write_bytes(rom)
