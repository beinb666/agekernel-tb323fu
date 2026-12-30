#!/usr/bin/env python3
"""Convert a freestanding AArch64 ELF64 ET_REL image into XOX4.1."""

from __future__ import annotations

import argparse
import json
import struct
import tempfile
from pathlib import Path
from types import SimpleNamespace
from typing import Any

import xox4_tool


ELF_HEADER = struct.Struct("<16sHHIQQQIHHHHHH")
SECTION_HEADER = struct.Struct("<IIQQQQIIQQ")
SYMBOL = struct.Struct("<IBBHQQ")
RELA = struct.Struct("<QQq")

ET_REL = 1
EM_AARCH64 = 183
SHT_SYMTAB = 2
SHT_RELA = 4
SHT_NOBITS = 8
SHT_DYNSYM = 11
SHF_WRITE = 1
SHF_ALLOC = 2
SHF_EXECINSTR = 4
SHN_UNDEF = 0
SHN_ABS = 0xFFF1

R_AARCH64_NONE = 0
R_AARCH64_ABS64 = 257
R_AARCH64_PREL32 = 261
R_AARCH64_ADR_PREL_PG_HI21 = 275
R_AARCH64_ADD_ABS_LO12_NC = 277
R_AARCH64_LDST8_ABS_LO12_NC = 278
R_AARCH64_JUMP26 = 282
R_AARCH64_CALL26 = 283
R_AARCH64_LDST16_ABS_LO12_NC = 284
R_AARCH64_LDST32_ABS_LO12_NC = 285
R_AARCH64_LDST64_ABS_LO12_NC = 286
R_AARCH64_LDST128_ABS_LO12_NC = 299

RELOCATION_NAMES = {
    R_AARCH64_ABS64: "abs64",
    R_AARCH64_PREL32: "prel32",
    R_AARCH64_CALL26: "call26",
    R_AARCH64_JUMP26: "jump26",
    R_AARCH64_ADR_PREL_PG_HI21: "adr_prel_pg_hi21",
    R_AARCH64_ADD_ABS_LO12_NC: "add_abs_lo12_nc",
    R_AARCH64_LDST8_ABS_LO12_NC: "ldst8_abs_lo12_nc",
    R_AARCH64_LDST16_ABS_LO12_NC: "ldst16_abs_lo12_nc",
    R_AARCH64_LDST32_ABS_LO12_NC: "ldst32_abs_lo12_nc",
    R_AARCH64_LDST64_ABS_LO12_NC: "ldst64_abs_lo12_nc",
    R_AARCH64_LDST128_ABS_LO12_NC: "ldst128_abs_lo12_nc",
}


def checked_region(blob: bytes, offset: int, size: int, label: str) -> bytes:
    if offset < 0 or size < 0 or offset > len(blob) or size > len(blob) - offset:
        raise ValueError(f"{label} is outside the ELF file")
    return blob[offset:offset + size]


def c_string(table: bytes, offset: int, label: str) -> str:
    if offset < 0 or offset >= len(table):
        raise ValueError(f"{label} string offset is outside its table")
    end = table.find(b"\0", offset)
    if end < 0:
        raise ValueError(f"{label} is not NUL terminated")
    return table[offset:end].decode("ascii", errors="replace")


def align_size(value: int, alignment: int) -> int:
    if alignment <= 0 or alignment & (alignment - 1):
        raise ValueError(f"unsupported ELF section alignment {alignment}")
    return (value + alignment - 1) & ~(alignment - 1)


class ElfImage:
    def __init__(self, path: Path):
        self.path = path
        self.blob = path.read_bytes()
        if len(self.blob) < ELF_HEADER.size:
            raise ValueError("ELF file is smaller than its header")
        fields = ELF_HEADER.unpack_from(self.blob)
        ident = fields[0]
        self.elf_type = fields[1]
        machine = fields[2]
        self.entry = fields[4]
        section_offset = fields[6]
        elf_header_size = fields[8]
        section_entry_size = fields[11]
        section_count = fields[12]
        string_section = fields[13]
        if ident[:4] != b"\x7fELF" or ident[4] != 2 or ident[5] != 1:
            raise ValueError("input must be little-endian ELF64")
        if machine != EM_AARCH64 or self.elf_type != ET_REL:
            raise ValueError("input must be AArch64 ELF64 ET_REL")
        if elf_header_size != ELF_HEADER.size or section_entry_size != SECTION_HEADER.size:
            raise ValueError("unsupported ELF header layout")
        if not section_count or string_section >= section_count:
            raise ValueError("ELF section table is missing")
        table = checked_region(
            self.blob, section_offset, section_count * section_entry_size,
            "section table")
        self.sections: list[dict[str, Any]] = []
        for index in range(section_count):
            values = SECTION_HEADER.unpack_from(table, index * section_entry_size)
            self.sections.append({
                "index": index, "name_offset": values[0], "type": values[1],
                "flags": values[2], "address": values[3], "offset": values[4],
                "size": values[5], "link": values[6], "info": values[7],
                "alignment": values[8] or 1, "entry_size": values[9],
            })
        string_header = self.sections[string_section]
        string_table = checked_region(self.blob, string_header["offset"],
                                      string_header["size"], "section names")
        for section in self.sections:
            section["name"] = c_string(string_table, section["name_offset"],
                                       "section name")
            if section["type"] != SHT_NOBITS:
                checked_region(self.blob, section["offset"], section["size"],
                               f"section {section['name']}")

def classify(section: dict[str, Any]) -> str:
    if section["flags"] & SHF_EXECINSTR:
        return "text"
    if section["flags"] & SHF_WRITE:
        return "data"
    return "rodata"


def merge_sections(elf: ElfImage) -> tuple[dict[str, bytearray], int, dict[int, tuple[str, int]]]:
    outputs = {"text": bytearray(), "rodata": bytearray(), "data": bytearray()}
    mapping: dict[int, tuple[str, int]] = {}
    allocated = [section for section in elf.sections
                 if section["flags"] & SHF_ALLOC and section["size"]]
    for kind in ("text", "rodata", "data"):
        for section in allocated:
            if section["type"] == SHT_NOBITS or classify(section) != kind:
                continue
            offset = align_size(len(outputs[kind]), section["alignment"])
            outputs[kind].extend(b"\0" * (offset - len(outputs[kind])))
            content = checked_region(elf.blob, section["offset"], section["size"],
                                     f"section {section['name']}")
            outputs[kind].extend(content)
            mapping[section["index"]] = (kind, offset)
    bss_size = 0
    for section in allocated:
        if section["type"] != SHT_NOBITS:
            continue
        if classify(section) != "data":
            raise ValueError(f"NOBITS section {section['name']} is not writable")
        absolute = align_size(len(outputs["data"]) + bss_size,
                              section["alignment"])
        bss_size = absolute - len(outputs["data"])
        mapping[section["index"]] = ("data", absolute)
        bss_size += section["size"]
    if not outputs["text"]:
        raise ValueError("ELF has no allocated executable section")
    return outputs, bss_size, mapping


def load_symbols(elf: ElfImage, section: dict[str, Any]) -> list[dict[str, Any]]:
    if section["type"] not in {SHT_SYMTAB, SHT_DYNSYM} or section["entry_size"] != SYMBOL.size:
        raise ValueError("relocation section does not link a valid ELF64 symbol table")
    if section["link"] >= len(elf.sections):
        raise ValueError("symbol string table index is invalid")
    strings_header = elf.sections[section["link"]]
    strings = checked_region(elf.blob, strings_header["offset"],
                             strings_header["size"], "symbol strings")
    content = checked_region(elf.blob, section["offset"], section["size"],
                             f"symbol table {section['name']}")
    if len(content) % SYMBOL.size:
        raise ValueError("symbol table size is not integral")
    result = []
    for offset in range(0, len(content), SYMBOL.size):
        values = SYMBOL.unpack_from(content, offset)
        result.append({"name": c_string(strings, values[0], "symbol name"),
                       "info": values[1], "other": values[2],
                       "section": values[3], "value": values[4],
                       "size": values[5]})
    return result


def section_local_offset(_elf: ElfImage, _section: dict[str, Any], value: int) -> int:
    return value


def convert_relocations(elf: ElfImage, mapping: dict[int, tuple[str, int]]) -> list[dict[str, Any]]:
    output: list[dict[str, Any]] = []
    symbol_cache: dict[int, list[dict[str, Any]]] = {}
    for relocation_section in elf.sections:
        if relocation_section["type"] != SHT_RELA:
            continue
        if relocation_section["entry_size"] != RELA.size:
            raise ValueError(f"{relocation_section['name']} is not ELF64 RELA")
        if relocation_section["link"] >= len(elf.sections):
            raise ValueError("relocation symbol table index is invalid")
        symbols = symbol_cache.setdefault(
            relocation_section["link"],
            load_symbols(elf, elf.sections[relocation_section["link"]]))
        content = checked_region(elf.blob, relocation_section["offset"],
                                 relocation_section["size"],
                                 relocation_section["name"])
        if len(content) % RELA.size:
            raise ValueError("relocation table size is not integral")
        for record_offset in range(0, len(content), RELA.size):
            relocation_offset, info, addend = RELA.unpack_from(content, record_offset)
            relocation_type = info & 0xFFFFFFFF
            symbol_index = info >> 32
            if relocation_type == R_AARCH64_NONE:
                continue
            if relocation_section["info"] in mapping:
                target_section = elf.sections[relocation_section["info"]]
            else:
                raise ValueError(f"{relocation_section['name']} has no allocated target")
            target_kind, target_base = mapping[target_section["index"]]
            target_local = section_local_offset(elf, target_section,
                                                relocation_offset)
            target_offset = target_base + target_local

            if symbol_index >= len(symbols):
                raise ValueError("relocation symbol index is invalid")
            symbol = symbols[symbol_index]
            if symbol["section"] == SHN_UNDEF:
                name = symbol["name"] or f"#{symbol_index}"
                raise ValueError(f"unresolved ELF symbol is not supported: {name}")
            if symbol["section"] == SHN_ABS or symbol["section"] >= len(elf.sections):
                raise ValueError(f"absolute/special symbol is not supported: {symbol['name']}")
            symbol_section = elf.sections[symbol["section"]]
            if symbol_section["index"] not in mapping:
                raise ValueError(f"symbol is outside allocated XOX sections: {symbol['name']}")
            symbol_kind, symbol_base = mapping[symbol_section["index"]]
            symbol_offset = symbol_base + section_local_offset(
                elf, symbol_section, symbol["value"])
            normalized_type = RELOCATION_NAMES.get(relocation_type)
            if normalized_type is None:
                raise ValueError(
                    f"unsupported AArch64 relocation {relocation_type} "
                    f"in {relocation_section['name']}")
            output.append({"target_section": target_kind,
                           "type": normalized_type,
                           "offset": target_offset,
                           "symbol_kind": "section",
                           "symbol_index": symbol_kind,
                           "addend": symbol_offset + addend})
    return output


def find_entry(elf: ElfImage, mapping: dict[int, tuple[str, int]], name: str) -> int:
    matches = []
    for section in elf.sections:
        if section["type"] not in {SHT_SYMTAB, SHT_DYNSYM}:
            continue
        for symbol in load_symbols(elf, section):
            if symbol["name"] == name and symbol["section"] not in {SHN_UNDEF, SHN_ABS}:
                matches.append(symbol)
    if not matches:
        raise ValueError(f"entry symbol not found: {name}")
    symbol = matches[0]
    if symbol["section"] not in mapping:
        raise ValueError("entry symbol is outside allocated sections")
    kind, base = mapping[symbol["section"]]
    section = elf.sections[symbol["section"]]
    offset = base + section_local_offset(elf, section, symbol["value"])
    if kind != "text" or offset % 4:
        raise ValueError("entry symbol must be 4-byte aligned executable code")
    return offset


def convert(args: argparse.Namespace) -> dict[str, int | str]:
    elf = ElfImage(args.elf)
    sections, bss_size, mapping = merge_sections(elf)
    relocations = convert_relocations(elf, mapping)
    entry_offset = find_entry(elf, mapping, args.entry_symbol)
    with tempfile.TemporaryDirectory() as temporary:
        directory = Path(temporary)
        text_path = directory / "text.bin"
        rodata_path = directory / "rodata.bin"
        data_path = directory / "data.bin"
        relocation_path = directory / "relocations.json"
        text_path.write_bytes(sections["text"])
        rodata_path.write_bytes(sections["rodata"])
        data_path.write_bytes(sections["data"])
        relocation_path.write_text(json.dumps(relocations, indent=2),
                                   encoding="utf-8")
        pack_args = SimpleNamespace(
            text=text_path,
            rodata=rodata_path if sections["rodata"] else None,
            data=data_path if sections["data"] else None,
            bss_size=bss_size,
            entry_offset=entry_offset,
            manifest=args.manifest,
            patches=args.patches,
            imports=args.imports,
            relocations=relocation_path if relocations else None,
            image_flags=args.image_flags,
            signature=args.signature,
            signature_size=args.signature_size,
            signed_data_output=args.signed_data_output,
            output=args.output,
        )
        return xox4_tool.pack_image(pack_args)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--entry-symbol", default="age_xox_entry")
    parser.add_argument("--patches", type=Path)
    parser.add_argument("--imports", type=Path)
    parser.add_argument("--image-flags", type=int, default=0)
    signature = parser.add_mutually_exclusive_group(required=False)
    signature.add_argument("--signature", type=Path)
    signature.add_argument("--signature-size", type=int)
    parser.add_argument("--signed-data-output", type=Path)
    parser.add_argument("-o", "--output", type=Path, required=True)
    args = parser.parse_args()
    try:
        result = convert(args)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    xox4_tool.print_result(args.output, result)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
