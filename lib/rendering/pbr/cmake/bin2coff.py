# Copyright (c) 2026, Gaffer[X] contributors
# SPDX-License-Identifier: Apache-2.0

"""Writes a binary file into a Windows x64 object file, as "objcopy --input-target=binary" does on Linux.

Usage: bin2coff.py <input> <output> <symbol prefix>

The object defines <symbol prefix>_start and <symbol prefix>_end.
"""

import struct
import sys

source, destination, prefix = sys.argv[1:]

with open(source, "rb") as f:
    data = f.read()

fileHeaderSize, sectionHeaderSize = 20, 40
dataOffset = fileHeaderSize + sectionHeaderSize
symbolsOffset = dataOffset + len(data)

initializedData, align16, readable = 0x40, 0x500000, 0x40000000
externalSymbol = 2

names = [(prefix + suffix).encode() + b"\0" for suffix in ("_start", "_end")]
nameOffsets = [4, 4 + len(names[0])]  # The string table starts with its own size

with open(destination, "wb") as f:
    f.write(struct.pack("<HHIIIHH", 0x8664, 1, 0, symbolsOffset, len(names), 0, 0))
    f.write(struct.pack("<8sIIIIIIHHI", b".rdata", 0, 0, len(data), dataOffset, 0, 0, 0, 0,
                        initializedData | align16 | readable))
    f.write(data)
    for nameOffset, value in zip(nameOffsets, (0, len(data))):
        f.write(struct.pack("<IIIhHBB", 0, nameOffset, value, 1, 0, externalSymbol, 0))
    f.write(struct.pack("<I", 4 + sum(len(name) for name in names)))
    f.writelines(names)
