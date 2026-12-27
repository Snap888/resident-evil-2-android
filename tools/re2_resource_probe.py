#!/usr/bin/env python3
"""Inspect RE2's PE image for RE Engine texture/resource metadata references.

This tool does not modify the executable. It is intended for repeatable static
analysis of a user-supplied re2.exe; do not ship the proprietary game binary.
"""
from __future__ import annotations

import argparse
import hashlib
import re
import struct
from dataclasses import dataclass
from pathlib import Path


@dataclass(frozen=True)
class Section:
    name: str
    virtual_address: int
    virtual_size: int
    raw_offset: int
    raw_size: int


class PEImage:
    def __init__(self, data: bytes):
        self.data = data
        if data[:2] != b"MZ":
            raise ValueError("Not an MZ/PE file")
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        if data[pe:pe + 4] != b"PE\0\0":
            raise ValueError("Missing PE signature")
        section_count = struct.unpack_from("<H", data, pe + 6)[0]
        optional_size = struct.unpack_from("<H", data, pe + 20)[0]
        optional = pe + 24
        magic = struct.unpack_from("<H", data, optional)[0]
        if magic != 0x20B:
            raise ValueError("Expected PE32+ (64-bit)")
        self.image_base = struct.unpack_from("<Q", data, optional + 24)[0]
        self.entry_rva = struct.unpack_from("<I", data, optional + 16)[0]
        self.image_size = struct.unpack_from("<I", data, optional + 56)[0]
        table = optional + optional_size
        sections = []
        for index in range(section_count):
            pos = table + index * 40
            name = data[pos:pos + 8].split(b"\0", 1)[0].decode("ascii", "replace")
            virtual_size, virtual_address, raw_size, raw_offset = struct.unpack_from(
                "<IIII", data, pos + 8
            )
            sections.append(Section(name, virtual_address, virtual_size, raw_offset, raw_size))
        self.sections = sections

    def section(self, name: str) -> Section:
        for section in self.sections:
            if section.name == name:
                return section
        raise ValueError(f"Missing section {name}")

    def file_offset_to_va(self, offset: int) -> int:
        for section in self.sections:
            if section.raw_offset <= offset < section.raw_offset + section.raw_size:
                return self.image_base + section.virtual_address + offset - section.raw_offset
        raise ValueError(f"File offset 0x{offset:x} is not in a section")

    def pdata_function(self, va: int) -> tuple[int, int] | None:
        pdata = self.section(".pdata")
        blob = self.data[pdata.raw_offset:pdata.raw_offset + pdata.raw_size]
        target_rva = va - self.image_base
        for pos in range(0, len(blob) - 11, 12):
            begin, end, _unwind = struct.unpack_from("<III", blob, pos)
            if begin <= target_rva < end:
                return self.image_base + begin, self.image_base + end
        return None

    def data_rel32_xrefs(self, target_vas: set[int]) -> dict[int, list[int]]:
        """Index aligned signed relative references in writable .data in one pass.

        This is a metadata-discovery aid, not proof that a referenced record is a
        callable method pointer. Each displacement is relative to its own field+4.
        """
        data = self.section(".data")
        blob = self.data[data.raw_offset:data.raw_offset + data.raw_size]
        wanted = {target: [] for target in target_vas}
        for pos in range(0, len(blob) - 3, 4):
            displacement = struct.unpack_from("<i", blob, pos)[0]
            if displacement == 0:
                continue
            field_va = self.image_base + data.virtual_address + pos
            refs = wanted.get(field_va + 4 + displacement)
            if refs is not None:
                refs.append(field_va)
        return wanted

    def data_words(self, field_va: int, count: int = 4) -> list[int]:
        """Read a small sequence of little-endian metadata words at a .data VA."""
        section = self.section(".data")
        rva = field_va - self.image_base
        if not (section.virtual_address <= rva
                and rva + count * 4 <= section.virtual_address + section.raw_size):
            return []
        offset = section.raw_offset + rva - section.virtual_address
        return list(struct.unpack_from("<" + "I" * count, self.data, offset))

    def lea_xrefs(self, target_va: int) -> list[int]:
        text = self.section(".text")
        code = self.data[text.raw_offset:text.raw_offset + text.raw_size]
        refs = []
        # REX.W + LEA r64,[RIP+disp32], seven-byte instruction.
        for match in re.finditer(rb"[\x48-\x4f]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]", code):
            pos = match.start()
            if pos + 7 > len(code):
                continue
            displacement = struct.unpack_from("<i", code, pos + 3)[0]
            instruction_va = self.image_base + text.virtual_address + pos
            if instruction_va + 7 + displacement == target_va:
                refs.append(instruction_va)
        return refs


KEYS = (
    b"via.render.TextureResource",
    b"getStreamingHandle",
    b"isStreaming",
    b"via.storage",
    b"CompressionService",
    b"beginCompress",
    b"rawTbl",
    b"algorithm",
    b"beginDecompress",
    b"compressedTbl",
    b"endCompress",
    b"endDecompress",
    b"isValidTicket",
    b"RangeDecompression",
    b"via.ResourceManager",
    b"InitializeResourceManager",
    b"SetupResourceManager",
)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path, help="path to the user's re2.exe")
    args = parser.parse_args()
    data = args.exe.read_bytes()
    pe = PEImage(data)
    print(f"file={args.exe}")
    print(f"size={len(data)} sha256={hashlib.sha256(data).hexdigest()}")
    print(f"image_base=0x{pe.image_base:x} image_size=0x{pe.image_size:x} entry=0x{pe.image_base + pe.entry_rva:x}")
    for section in pe.sections:
        print(
            f"section={section.name} rva=0x{section.virtual_address:x} "
            f"virtual=0x{section.virtual_size:x} raw=0x{section.raw_offset:x}+0x{section.raw_size:x}"
        )
    occurrences = []
    data_targets = set()
    data_section = pe.section(".data")
    for key in KEYS:
        for match in re.finditer(re.escape(key), data):
            offset = match.start()
            target = pe.file_offset_to_va(offset)
            occurrences.append((key, offset, target))
            target_rva = target - pe.image_base
            if data_section.virtual_address <= target_rva < data_section.virtual_address + data_section.virtual_size:
                data_targets.add(target)
    data_ref_index = pe.data_rel32_xrefs(data_targets)
    # A second pass resolves metadata records that point to the name-reference
    # fields themselves (parent/container records). Ignore zero displacements:
    # field+4 is not a meaningful self/next-field reference.
    data_reference_fields = {
        field for fields in data_ref_index.values() for field in fields
    }
    data_parent_index = pe.data_rel32_xrefs(data_reference_fields)

    for key in KEYS:
        matches = [(offset, target) for found_key, offset, target in occurrences if found_key == key]
        if not matches:
            print(f"\n{key.decode()}: not found")
            continue
        for offset, target in matches:
            print(f"\n{key.decode()}: file=0x{offset:x} va=0x{target:x}")
            refs = pe.lea_xrefs(target)
            if not refs:
                print("  lea_xrefs=none")
            for ref in refs:
                bounds = pe.pdata_function(ref)
                suffix = f" function=[0x{bounds[0]:x},0x{bounds[1]:x})" if bounds else ""
                print(f"  lea=0x{ref:x}{suffix}")
            data_refs = data_ref_index.get(target, [])
            if not data_refs:
                print("  data_rel32_xrefs=none")
            for ref in data_refs:
                words = pe.data_words(ref)
                suffix = " ".join(f"{word:08x}" for word in words)
                print(f"  data_rel32=0x{ref:x} (field+4-relative) record_words=[{suffix}]")
                parents = data_parent_index.get(ref, [])
                if not parents:
                    print("    data_parent_xrefs=none")
                for parent in parents:
                    parent_words = pe.data_words(parent)
                    parent_suffix = " ".join(f"{word:08x}" for word in parent_words)
                    print(f"    data_parent=0x{parent:x} record_words=[{parent_suffix}]")



if __name__ == "__main__":
    main()
