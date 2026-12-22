#!/usr/bin/env python3

# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Check a PE32+ UEFI application against the PE/COFF specification.

  check-efi-image.py [--machine x86_64|aarch64|riscv64] [--elf INPUT.elf]
                     [--no-base-relocations] IMAGE

Without --machine the machine is the one the image's COFF header names, which
must be one of the three; with it, the image must name that machine.

The image is checked on its own: the headers, the section table, the entry
point, the sizes, and the base relocation table.  With --elf the image is also
checked against the position-independent ELF file it was made from: the
image's own shift of the addresses is taken from the two entry points, every
loaded section is in its place, and the R_*_RELATIVE relocations of the ELF
file are exactly the places of the base relocations, each holding the addend
plus the shift.  With --no-base-relocations the image must have no base
relocation table and the ELF file's bytes must be in the image unchanged.

The checks are written from the specification and from the ELF and ABI
documents, and share no code with the converter.  The exit status is 0 when
everything holds; otherwise the first failure is printed.
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

# The values the image is checked against.
#
# Values referenced: Microsoft PE/COFF specification (the MS-DOS header's
# e_lfanew, the COFF file header, the PE32+ optional header, the data
# directories, the section table, the section flags, the base relocation block
# format and IMAGE_REL_BASED_ABSOLUTE and IMAGE_REL_BASED_DIR64,
# IMAGE_SUBSYSTEM_EFI_APPLICATION); [GABI], [X64], [AAELF64] and [RVPSABI] for
# the ELF header, the section header and the relative relocation numbers.
MACHINES = {
    "x86_64": {"pe": 0x8664, "elf": 62, "relative": 8},
    "aarch64": {"pe": 0xAA64, "elf": 183, "relative": 1027},
    "riscv64": {"pe": 0x5064, "elf": 243, "relative": 3},
}
OPTIONAL_MAGIC_PE32PLUS = 0x20B
OPTIONAL_HEADER_BYTES = 0xF0
SUBSYSTEM_EFI_APPLICATION = 10
DIRECTORY_BASERELOC = 5
DIRECTORY_COUNT = 16
SECTION_CODE = 0x00000020
SECTION_INITIALIZED_DATA = 0x00000040
SECTION_EXECUTE = 0x20000000
SECTION_READ = 0x40000000
SECTION_WRITE = 0x80000000
SECTION_DISCARDABLE = 0x02000000
REL_BASED_ABSOLUTE = 0
REL_BASED_DIR64 = 10
GIGABYTE = 1 << 30
SHT_NOBITS = 8
SHT_RELA = 4
SHF_ALLOC = 0x2
SHF_TLS = 0x400
PAGE = 0x1000


class Failure(Exception):
    """One check that did not hold."""


def require(condition: bool, message: str) -> None:
    if not condition:
        raise Failure(message)


def align_up(value: int, alignment: int) -> int:
    return (value + alignment - 1) // alignment * alignment


class Section:
    """One entry of the PE section table."""

    def __init__(self, data: bytes, offset: int) -> None:
        (self.name, self.virtual_size, self.virtual_address, self.raw_size,
         self.raw_offset, relocs, lines, nrelocs, nlines,
         self.characteristics) = struct.unpack_from("<8sIIIIIIHHI", data, offset)
        self.name = self.name.rstrip(b"\0").decode("ascii")
        require(relocs == 0 and lines == 0 and nrelocs == 0 and nlines == 0,
                f"section {self.name}: has relocation or line number data")


class Image:
    """The parts of a PE32+ image that the checks use."""

    def __init__(self, data: bytes, machine: str | None) -> None:
        self.data = data
        self.machine = machine
        self.parse()

    def parse(self) -> None:
        data = self.data
        require(len(data) >= 0x40, "file is shorter than the MS-DOS header")
        require(data[:2] == b"MZ", "no MZ signature")
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        require(pe >= 0x40 and pe % 8 == 0, "e_lfanew is not an aligned offset past the MS-DOS header")
        require(pe + 24 <= len(data), "the PE header is outside the file")
        require(data[pe:pe + 4] == b"PE\0\0", "no PE signature")
        (machine, count, stamp, symbols, symbol_count, optional_size,
         characteristics) = struct.unpack_from("<HHIIIHH", data, pe + 4)
        if self.machine is None:
            names = [name for name, values in MACHINES.items() if values["pe"] == machine]
            require(len(names) == 1, f"Machine is 0x{machine:x}, not one of {', '.join(sorted(MACHINES))}")
            self.machine = names[0]
        require(machine == MACHINES[self.machine]["pe"],
                f"Machine is 0x{machine:x}, not that of {self.machine}")
        require(optional_size == OPTIONAL_HEADER_BYTES, f"SizeOfOptionalHeader is 0x{optional_size:x}")
        require(characteristics & 0x0002, "EXECUTABLE_IMAGE is not set")
        require(not characteristics & 0x0001, "RELOCS_STRIPPED is set")
        require(not characteristics & 0x2000, "the file is marked as a DLL")
        require(stamp == 0 and symbols == 0 and symbol_count == 0, "timestamp or symbol table present")
        self.section_count = count
        optional = pe + 24
        require(optional + optional_size <= len(data), "the optional header is outside the file")
        (magic, _major, _minor, self.size_of_code, self.size_of_initialized,
         self.size_of_uninitialized, self.entry, self.base_of_code) = struct.unpack_from(
            "<HBBIIIII", data, optional)
        require(magic == OPTIONAL_MAGIC_PE32PLUS, "not PE32+")
        (self.image_base, self.section_alignment, self.file_alignment) = struct.unpack_from(
            "<QII", data, optional + 24)
        (self.size_of_image, self.size_of_headers, _checksum, self.subsystem,
         self.dll_characteristics) = struct.unpack_from("<IIIHH", data, optional + 56)
        (_reserve, _commit, _hreserve, _hcommit, _loader, directories) = struct.unpack_from(
            "<QQQQII", data, optional + 72)
        require(directories == DIRECTORY_COUNT, f"NumberOfRvaAndSizes is {directories}")
        self.directories = [struct.unpack_from("<II", data, optional + 112 + 8 * index)
                            for index in range(DIRECTORY_COUNT)]
        table = optional + optional_size
        require(table + count * 40 <= len(data), "the section table is outside the file")
        self.sections = [Section(data, table + 40 * index) for index in range(count)]
        self.table_end = table + count * 40

    def check(self, no_base_relocations: bool) -> None:
        require(self.subsystem == SUBSYSTEM_EFI_APPLICATION, f"Subsystem is {self.subsystem}")
        require(self.image_base == 0, "ImageBase is not 0")
        require(self.section_alignment >= PAGE and self.section_alignment & (self.section_alignment - 1) == 0,
                "SectionAlignment is not a power of two of at least a page")
        require(self.file_alignment >= 512 and self.file_alignment & (self.file_alignment - 1) == 0
                and self.file_alignment <= self.section_alignment,
                "FileAlignment is not a power of two from 512 to SectionAlignment")
        require(self.section_alignment == PAGE and self.file_alignment == PAGE,
                "alignment is not a page for both (the converter's form)")
        require(self.size_of_headers % self.file_alignment == 0 and self.size_of_headers >= self.table_end,
                "SizeOfHeaders is not aligned or does not hold the section table")
        require(len(self.data) % self.file_alignment == 0, "the file is not a whole number of file alignments")
        self.check_sections()
        self.check_sizes()
        self.check_entry()
        self.check_reloc_directory(no_base_relocations)
        if no_base_relocations:
            require(self.dll_characteristics == 0, "DllCharacteristics is not 0 for a self-relocating image")
        else:
            require(self.dll_characteristics & 0x0040, "DYNAMIC_BASE is not set")

    def check_sections(self) -> None:
        expected = align_up(self.size_of_headers, self.section_alignment)
        end_of_file = self.size_of_headers
        require(len(self.sections) >= 1, "no sections")
        for index, section in enumerate(self.sections):
            name = section.name
            require(section.virtual_address == expected,
                    f"section {name}: address 0x{section.virtual_address:x} is not 0x{expected:x}"
                    " (sections must be in ascending order and adjacent)")
            require(section.virtual_size > 0, f"section {name}: empty")
            require(section.raw_size % self.file_alignment == 0, f"section {name}: raw size is not aligned")
            require(section.raw_size <= align_up(section.virtual_size, self.file_alignment),
                    f"section {name}: more bytes in the file than in memory")
            if section.raw_size == 0:
                require(section.raw_offset == 0, f"section {name}: raw offset without raw data")
            else:
                require(section.raw_offset == section.virtual_address,
                        f"section {name}: raw offset is not the address")
                require(section.raw_offset >= self.size_of_headers, f"section {name}: raw data overlaps the headers")
                require(section.raw_offset + section.raw_size <= len(self.data),
                        f"section {name}: raw data is outside the file")
                end_of_file = max(end_of_file, section.raw_offset + section.raw_size)
            flags = section.characteristics
            require(flags & SECTION_READ, f"section {name}: not readable")
            require(not (flags & SECTION_WRITE and flags & SECTION_EXECUTE),
                    f"section {name}: both writable and executable")
            if flags & SECTION_EXECUTE:
                require(flags & SECTION_CODE, f"section {name}: executable without CODE")
            expected = section.virtual_address + align_up(section.virtual_size, self.section_alignment)
        require(self.size_of_image == expected,
                f"SizeOfImage is 0x{self.size_of_image:x}, not 0x{expected:x}")
        require(self.size_of_image <= GIGABYTE, "image is larger than 1 GiB")
        require(len(self.data) == end_of_file,
                f"file is 0x{len(self.data):x} bytes, the last raw data ends at 0x{end_of_file:x}")
        require(all(byte == 0 for byte in self.data[self.table_end:self.size_of_headers]),
                "the header page has bytes after the section table")
        for index, section in enumerate(self.sections):
            for other in self.sections[index + 1:]:
                require(section.name != other.name, f"section {section.name}: name used twice")

    def check_sizes(self) -> None:
        code = sum(s.raw_size for s in self.sections if s.characteristics & SECTION_CODE)
        initialized = sum(s.raw_size for s in self.sections if s.characteristics & SECTION_INITIALIZED_DATA)
        # Only the writable data has zero-filled memory past its raw data; the
        # read-only data may be longer in memory only to reach the next section.
        uninitialized = sum(max(s.virtual_size - s.raw_size, 0)
                            for s in self.sections
                            if s.characteristics & SECTION_INITIALIZED_DATA
                            and s.characteristics & SECTION_WRITE)
        require(self.size_of_code == code, f"SizeOfCode is 0x{self.size_of_code:x}, not 0x{code:x}")
        require(self.size_of_initialized == initialized,
                f"SizeOfInitializedData is 0x{self.size_of_initialized:x}, not 0x{initialized:x}")
        require(self.size_of_uninitialized == uninitialized,
                f"SizeOfUninitializedData is 0x{self.size_of_uninitialized:x}, not 0x{uninitialized:x}")
        first_code = next((s for s in self.sections if s.characteristics & SECTION_CODE), None)
        require(first_code is not None, "no section of code")
        require(self.base_of_code == first_code.virtual_address, "BaseOfCode is not the first code section")

    def check_entry(self) -> None:
        for section in self.sections:
            if section.characteristics & SECTION_EXECUTE:
                if section.virtual_address <= self.entry < section.virtual_address + section.virtual_size:
                    return
        raise Failure(f"entry point 0x{self.entry:x} is not in an executable section")

    def section_at(self, rva: int) -> Section | None:
        for section in self.sections:
            if section.virtual_address <= rva < section.virtual_address + section.virtual_size:
                return section
        return None

    def check_reloc_directory(self, no_base_relocations: bool) -> None:
        for index, (rva, size) in enumerate(self.directories):
            if index == DIRECTORY_BASERELOC:
                continue
            require(rva == 0 and size == 0, f"data directory {index} is not empty")
        rva, size = self.directories[DIRECTORY_BASERELOC]
        reloc = [s for s in self.sections if s.name == ".reloc"]
        if no_base_relocations:
            require(rva == 0 and size == 0 and not reloc, "the image has base relocations")
            return
        if rva == 0 and size == 0:
            require(not reloc, ".reloc exists but the data directory is empty")
            return
        require(len(reloc) == 1, "no .reloc section for the base relocation directory")
        section = reloc[0]
        require(section is self.sections[-1], ".reloc is not the last section")
        require(section.virtual_address == rva and section.virtual_size == size,
                "the base relocation directory is not the .reloc section")
        require(section.characteristics == SECTION_INITIALIZED_DATA | SECTION_READ | SECTION_DISCARDABLE,
                ".reloc characteristics")
        require(section.raw_size == align_up(size, self.file_alignment) and section.raw_offset == rva,
                ".reloc raw data")

    def base_relocations(self) -> list[int]:
        """The places of the DIR64 entries of the base relocation table, in order."""
        rva, size = self.directories[DIRECTORY_BASERELOC]
        places: list[int] = []
        if size == 0:
            return places
        data = self.data[rva:rva + size]
        require(len(data) == size, "the base relocation table is outside the file")
        position = 0
        previous_page = -1
        while position < size:
            require(position + 8 <= size, "a block header is cut off")
            page, block_size = struct.unpack_from("<II", data, position)
            require(page % PAGE == 0, f"block page 0x{page:x} is not aligned")
            require(page > previous_page, f"block page 0x{page:x} is not above the one before")
            require(block_size >= 8 and block_size % 4 == 0, f"block size {block_size} is not a multiple of 4")
            require(position + block_size <= size, "a block is cut off")
            require(page < self.size_of_image, "block page is outside the image")
            previous_page = page
            last_offset = -1
            for entry_position in range(position + 8, position + block_size, 2):
                (entry,) = struct.unpack_from("<H", data, entry_position)
                kind, offset = entry >> 12, entry & 0xFFF
                if kind == REL_BASED_ABSOLUTE:
                    require(offset == 0 and entry_position == position + block_size - 2,
                            "an ABSOLUTE entry that is not the last padding")
                    continue
                require(kind == REL_BASED_DIR64, f"relocation type {kind} is not DIR64")
                require(offset > last_offset, "entries of a block are not in ascending order")
                last_offset = offset
                places.append(page + offset)
            position += block_size
        for place in places:
            section = self.section_at(place)
            require(section is not None and section.name != ".reloc"
                    and place + 8 <= section.virtual_address + section.raw_size,
                    f"relocation place 0x{place:x} is not in the bytes of a section")
        return places


class Elf:
    """The parts of a 64-bit little-endian ELF file that the checks use."""

    def __init__(self, data: bytes, machine: str) -> None:
        self.data = data
        require(data[:4] == b"\x7fELF" and data[4] == 2 and data[5] == 1, "the ELF file is not ELF64 little-endian")
        elf_type, elf_machine = struct.unpack_from("<HH", data, 16)
        require(elf_type == 3, "the ELF file is not ET_DYN")
        require(elf_machine == MACHINES[machine]["elf"], "the ELF machine does not match")
        self.entry = struct.unpack_from("<Q", data, 24)[0]
        shoff = struct.unpack_from("<Q", data, 40)[0]
        shentsize, shnum = struct.unpack_from("<HH", data, 58)
        self.sections = []
        for index in range(shnum):
            (_name, kind, flags, addr, offset, size, _link, _info, _align,
             entsize) = struct.unpack_from("<IIQQQQIIQQ", data, shoff + index * shentsize)
            self.sections.append((kind, flags, addr, offset, size, entsize))

    def loaded(self) -> list[tuple[int, int, int, int, int, int]]:
        return [s for s in self.sections if s[1] & SHF_ALLOC and s[4] != 0]

    def relatives(self, relative_type: int) -> list[tuple[int, int]]:
        found = []
        for kind, flags, _addr, offset, size, entsize in self.sections:
            if kind != SHT_RELA or not flags & SHF_ALLOC:
                continue
            require(entsize == 24, "a relocation section has an entry size other than 24")
            for position in range(offset, offset + size, 24):
                place, info, addend = struct.unpack_from("<QQq", self.data, position)
                if info & 0xFFFFFFFF == 0:
                    continue
                require(info & 0xFFFFFFFF == relative_type,
                        f"relocation type {info & 0xFFFFFFFF} at 0x{place:x} is not the relative type")
                found.append((place, addend))
        return found


def check_against_elf(image: Image, elf: Elf, machine: str, no_base_relocations: bool) -> None:
    shift = image.entry - elf.entry
    require(shift % PAGE == 0, "the shift of the addresses is not a whole number of pages")
    if no_base_relocations:
        require(shift == 0, "the shift of the addresses is not 0 for a self-relocating image")
    relatives = elf.relatives(MACHINES[machine]["relative"])
    place_bytes = set()
    for place, _addend in relatives:
        place_bytes.update(range(place, place + 8))
    require(len(place_bytes) == 8 * len(relatives), "two relocations of the ELF file overlap")

    # Every loaded section is in its place; the bytes of the relocated places are checked next.
    for kind, _flags, addr, offset, size, _entsize in elf.loaded():
        for index in range(size):
            if addr + index in place_bytes and not no_base_relocations:
                continue
            rva = addr + index + shift
            section = image.section_at(rva)
            require(section is not None, f"loaded address 0x{addr + index:x} has no section in the image")
            if kind == SHT_NOBITS:
                expected = 0
            else:
                expected = elf.data[offset + index]
            if rva < section.virtual_address + section.raw_size:
                actual = image.data[rva]
            else:
                actual = 0
            require(actual == expected, f"the byte at RVA 0x{rva:x} differs from the ELF file")

    # Nothing else of the image holds a byte but zero.
    covered = set()
    for _kind, _flags, addr, _offset, size, _entsize in elf.loaded():
        covered.update(range(addr + shift, addr + shift + size))
    shifted_places = {byte + shift for byte in place_bytes}
    for section in image.sections:
        if section.name == ".reloc":
            continue
        for rva in range(section.virtual_address, section.virtual_address + section.raw_size):
            if rva not in covered and rva not in shifted_places:
                require(image.data[rva] == 0, f"the byte at RVA 0x{rva:x} is not zero and is in no ELF section")

    places = image.base_relocations()
    if no_base_relocations:
        require(not places, "the image has base relocations")
        return
    expected_places = sorted(place + shift for place, _addend in relatives)
    require(places == expected_places,
            "the places of the base relocations are not the ELF file's relative relocations")
    require(len(set(places)) == len(places), "a place is relocated twice")
    for place, addend in relatives:
        (value,) = struct.unpack_from("<Q", image.data, place + shift)
        require(value == (addend + shift) & 0xFFFFFFFFFFFFFFFF,
                f"the value at RVA 0x{place + shift:x} is 0x{value:x}, not 0x{addend + shift:x}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--machine", choices=sorted(MACHINES))
    parser.add_argument("--elf", type=Path)
    parser.add_argument("--no-base-relocations", action="store_true")
    parser.add_argument("image", type=Path)
    args = parser.parse_args()
    try:
        image = Image(args.image.read_bytes(), args.machine)
        image.check(args.no_base_relocations)
        if args.elf is not None:
            check_against_elf(image, Elf(args.elf.read_bytes(), image.machine), image.machine,
                              args.no_base_relocations)
        else:
            image.base_relocations()
    except Failure as failure:
        print(f"check-efi-image: {args.image}: {failure}", file=sys.stderr)
        return 1
    print(f"check-efi-image: PASS ({args.image})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
