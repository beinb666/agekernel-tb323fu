#!/usr/bin/env python3
"""Audit ABL/XBL memory maps against the AGE boot layout."""

from __future__ import annotations

import argparse
import struct
from dataclasses import dataclass
from pathlib import Path


FDT_MAGIC = 0xD00DFEED
FDT_BEGIN_NODE = 1
FDT_END_NODE = 2
FDT_PROP = 3
FDT_NOP = 4
FDT_END = 9


@dataclass(frozen=True)
class MemoryRegion:
    label: str
    start: int
    size: int

    @property
    def end(self) -> int:
        return self.start + self.size


@dataclass(frozen=True)
class AblImage:
    entry: int
    load_start: int
    load_size: int


@dataclass(frozen=True)
class RuntimeLayout:
    memory: list[MemoryRegion]
    reserved: list[MemoryRegion]
    initrd: MemoryRegion | None


def read_be32(blob: bytes, offset: int) -> int:
    return struct.unpack_from(">I", blob, offset)[0]


def parse_abl_elf(blob: bytes) -> AblImage:
    if len(blob) < 52 or blob[:7] != b"\x7fELF\x01\x01\x01":
        raise ValueError("ABL is not a little-endian ELF32 image")
    entry, program_offset = struct.unpack_from("<II", blob, 24)
    program_size, program_count = struct.unpack_from("<HH", blob, 42)
    if program_size < 32 or program_offset + program_size * program_count > len(blob):
        raise ValueError("ABL program header table is truncated")

    loads: list[tuple[int, int]] = []
    for index in range(program_count):
        offset = program_offset + index * program_size
        kind, file_offset, _, physical, file_size, memory_size = struct.unpack_from(
            "<IIIIII", blob, offset
        )
        if kind != 1:
            continue
        if file_size > memory_size or file_offset + file_size > len(blob):
            raise ValueError("ABL LOAD segment is malformed")
        loads.append((physical, memory_size))
    if len(loads) != 1:
        raise ValueError(f"expected one ABL LOAD segment, found {len(loads)}")
    return AblImage(entry=entry, load_start=loads[0][0], load_size=loads[0][1])


def parse_fdt_properties(blob: bytes, base: int) -> dict[str, dict[str, bytes]]:
    if base + 40 > len(blob) or read_be32(blob, base) != FDT_MAGIC:
        raise ValueError("invalid FDT header")
    total_size = read_be32(blob, base + 4)
    structure_offset = read_be32(blob, base + 8)
    strings_offset = read_be32(blob, base + 12)
    strings_size = read_be32(blob, base + 32)
    structure_size = read_be32(blob, base + 36)
    if (
        total_size < 40
        or base + total_size > len(blob)
        or structure_offset + structure_size > total_size
        or strings_offset + strings_size > total_size
    ):
        raise ValueError("FDT blocks are outside the blob")

    strings = blob[base + strings_offset : base + strings_offset + strings_size]
    cursor = base + structure_offset
    structure_end = cursor + structure_size
    stack: list[str] = []
    properties: dict[str, dict[str, bytes]] = {}

    while cursor + 4 <= structure_end:
        token = read_be32(blob, cursor)
        cursor += 4
        if token == FDT_BEGIN_NODE:
            terminator = blob.find(b"\0", cursor, structure_end)
            if terminator < 0:
                raise ValueError("unterminated FDT node name")
            stack.append(blob[cursor:terminator].decode("ascii", "replace"))
            cursor = (terminator + 4) & ~3
        elif token == FDT_END_NODE:
            if not stack:
                raise ValueError("unbalanced FDT nodes")
            stack.pop()
        elif token == FDT_PROP:
            if cursor + 8 > structure_end:
                raise ValueError("truncated FDT property")
            length, name_offset = struct.unpack_from(">II", blob, cursor)
            cursor += 8
            if cursor + length > structure_end or name_offset >= len(strings):
                raise ValueError("invalid FDT property bounds")
            name_end = strings.find(b"\0", name_offset)
            if name_end < 0:
                raise ValueError("unterminated FDT property name")
            path = "/".join(stack)
            name = strings[name_offset:name_end].decode("ascii", "replace")
            properties.setdefault(path, {})[name] = blob[cursor : cursor + length]
            cursor = (cursor + length + 3) & ~3
        elif token == FDT_NOP:
            continue
        elif token == FDT_END:
            if stack:
                raise ValueError("unbalanced FDT at end token")
            return properties
        else:
            raise ValueError(f"unknown FDT token {token}")
    raise ValueError("FDT end token is missing")


def memory_regions_from_xbl_config(blob: bytes) -> list[MemoryRegion]:
    magic = struct.pack(">I", FDT_MAGIC)
    offset = 0
    candidates: list[list[MemoryRegion]] = []
    while True:
        offset = blob.find(magic, offset)
        if offset < 0:
            break
        try:
            properties = parse_fdt_properties(blob, offset)
        except ValueError:
            offset += 4
            continue
        regions: list[MemoryRegion] = []
        for path, values in properties.items():
            if not path.startswith("/soc/memorymap/memory@"):
                continue
            raw_reg = values.get("reg", b"")
            raw_label = values.get("mem-label", b"")
            if len(raw_reg) != 16 or not raw_label:
                continue
            address_hi, address_lo, size_hi, size_lo = struct.unpack(">IIII", raw_reg)
            regions.append(
                MemoryRegion(
                    label=raw_label.rstrip(b"\0").decode("ascii", "replace"),
                    start=(address_hi << 32) | address_lo,
                    size=(size_hi << 32) | size_lo,
                )
            )
        if regions:
            candidates.append(regions)
        offset += 4
    if len(candidates) != 1:
        raise ValueError(
            f"expected one XBL memory-map DTB, found {len(candidates)}"
        )
    return candidates[0]


def cells_from_property(raw: bytes) -> list[int]:
    if len(raw) % 4:
        raise ValueError("FDT cell property is not 32-bit aligned")
    return [read_be32(raw, offset) for offset in range(0, len(raw), 4)]


def integer_from_cells(cells: list[int]) -> int:
    value = 0
    for cell in cells:
        value = (value << 32) | cell
    return value


def regions_from_reg(
    raw: bytes,
    *,
    address_cells: int,
    size_cells: int,
    label: str,
) -> list[MemoryRegion]:
    stride = address_cells + size_cells
    cells = cells_from_property(raw)
    if address_cells <= 0 or size_cells <= 0 or len(cells) % stride:
        raise ValueError(f"invalid reg property for {label}")
    regions: list[MemoryRegion] = []
    for offset in range(0, len(cells), stride):
        start = integer_from_cells(cells[offset : offset + address_cells])
        size = integer_from_cells(
            cells[offset + address_cells : offset + stride]
        )
        if size:
            regions.append(MemoryRegion(label=label, start=start, size=size))
    return regions


def runtime_layout_from_dtb(blob: bytes) -> RuntimeLayout:
    properties = parse_fdt_properties(blob, 0)
    root = properties.get("", {})
    address_cells = read_be32(root.get("#address-cells", b"\0\0\0\2"), 0)
    size_cells = read_be32(root.get("#size-cells", b"\0\0\0\2"), 0)

    memory: list[MemoryRegion] = []
    reserved: list[MemoryRegion] = []
    for path, values in properties.items():
        raw_reg = values.get("reg")
        if not raw_reg:
            continue
        device_type = values.get("device_type", b"").rstrip(b"\0")
        if path == "/memory" or device_type == b"memory":
            memory.extend(
                regions_from_reg(
                    raw_reg,
                    address_cells=address_cells,
                    size_cells=size_cells,
                    label=path,
                )
            )
        elif path.startswith("/reserved-memory/"):
            reserved.extend(
                regions_from_reg(
                    raw_reg,
                    address_cells=address_cells,
                    size_cells=size_cells,
                    label=path.removeprefix("/reserved-memory/"),
                )
            )
    if not memory:
        raise ValueError("runtime DTB does not describe system RAM")

    chosen = properties.get("/chosen", {})
    raw_start = chosen.get("linux,initrd-start")
    raw_end = chosen.get("linux,initrd-end")
    initrd = None
    if raw_start is not None or raw_end is not None:
        if raw_start is None or raw_end is None:
            raise ValueError("runtime DTB has an incomplete initrd range")
        start = integer_from_cells(cells_from_property(raw_start))
        end = integer_from_cells(cells_from_property(raw_end))
        if end <= start:
            raise ValueError("runtime DTB has an invalid initrd range")
        initrd = MemoryRegion("initrd", start, end - start)
    return RuntimeLayout(memory=memory, reserved=reserved, initrd=initrd)


def ranges_overlap(first_start: int, first_size: int, second_start: int, second_size: int) -> bool:
    return first_start < second_start + second_size and second_start < first_start + first_size


def validate_layout(
    maps: list[list[MemoryRegion]],
    *,
    kernel_start: int,
    kernel_size: int,
    age_start: int,
    age_size: int,
    module_heap_start: int = 0,
    module_heap_size: int = 0,
) -> list[str]:
    errors: list[str] = []
    if kernel_size <= 0 or age_size <= 0:
        return ["kernel and Arrogance sizes must be positive"]
    if bool(module_heap_start) != bool(module_heap_size):
        return ["module heap start and size must be specified together"]
    kernel_end = kernel_start + kernel_size
    #
    # The image keeps the kernel at the head of the ABL Kernel region and puts AGE in
    # the tail of that same region -- memory the loaded image already covers.  The
    # module heap has to live elsewhere: the resident MMU gives the stage and the
    # heap one L2 table each, so they may not share a 1 GiB L1 slot.
    if age_start < kernel_start or age_start + age_size > kernel_end:
        return [
            f"Arrogance 0x{age_start:x}+0x{age_size:x} leaves the Kernel region "
            f"0x{kernel_start:x}+0x{kernel_size:x}"
        ]
    if module_heap_size:
        if ranges_overlap(age_start, age_size,
                          module_heap_start, module_heap_size):
            return ["module heap overlaps the Arrogance stage"]
        if ranges_overlap(kernel_start, kernel_size,
                          module_heap_start, module_heap_size):
            return ["module heap overlaps the Kernel region"]
        if (module_heap_start >> 30) == (age_start >> 30):
            return ["Arrogance and module heap share one MMU L1 slot"]

    for index, regions in enumerate(maps):
        slot = chr(ord("A") + index)
        kernels = [region for region in regions if region.label == "Kernel"]
        pvm = [region for region in regions if region.label == "PvmFw"]
        pil = [region for region in regions if region.label == "PIL_Reserved"]
        if len(kernels) != 1 or len(pvm) != 1 or len(pil) != 1:
            errors.append(f"slot {slot}: required Kernel/PvmFw/PIL regions missing")
            continue
        if kernels[0].start != kernel_start or kernels[0].size != kernel_size:
            errors.append(
                f"slot {slot}: Kernel is 0x{kernels[0].start:x}+0x{kernels[0].size:x}"
            )
        # AGE sits inside the Kernel window by construction, so that single
        # overlap is expected; every other region is still a hard conflict.
        for region in regions:
            if region.label == "Kernel":
                continue
            if ranges_overlap(age_start, age_size, region.start, region.size):
                errors.append(f"slot {slot}: Arrogance overlaps {region.label}")
            if module_heap_size and ranges_overlap(
                module_heap_start, module_heap_size,
                region.start, region.size
            ):
                errors.append(
                    f"slot {slot}: Arrogance module heap overlaps {region.label}"
                )
    return errors


def region_is_contained(region: MemoryRegion, containers: list[MemoryRegion]) -> bool:
    return any(
        region.start >= container.start and region.end <= container.end
        for container in containers
    )


def validate_runtime_layout(
    layout: RuntimeLayout,
    *,
    kernel_start: int,
    kernel_size: int,
    age_start: int,
    age_size: int,
    module_heap_start: int,
    module_heap_size: int,
) -> list[str]:
    errors: list[str] = []
    regions = [
        MemoryRegion("Kernel", kernel_start, kernel_size),
        MemoryRegion("Arrogance", age_start, age_size),
        MemoryRegion("ModuleHeap", module_heap_start, module_heap_size),
    ]
    if any(region.size <= 0 for region in regions):
        return ["kernel, Arrogance, and module heap sizes must be positive"]
    for region in regions:
        if not region_is_contained(region, layout.memory):
            errors.append(f"{region.label} is outside a single system RAM bank")
    if ranges_overlap(age_start, age_size, module_heap_start, module_heap_size):
        errors.append("module heap overlaps the Arrogance stage")
    kernel_end = kernel_start + kernel_size
    if ranges_overlap(kernel_start, kernel_size, module_heap_start, module_heap_size):
        errors.append("module heap overlaps the Kernel region")
    if age_start < kernel_start or age_start + age_size > kernel_end:
        errors.append("Arrogance leaves the Kernel region")
    # The resident MMU keeps a separate L2 table per 1 GiB L1 slot.
    if (module_heap_start >> 30) == (age_start >> 30):
        errors.append("Arrogance and module heap share one MMU L1 slot")
    if (age_start & ((2 * 1024 * 1024) - 1)) or (
        module_heap_start & ((2 * 1024 * 1024) - 1)
    ):
        errors.append("Arrogance and module heap must be 2 MiB aligned")
    if (age_start >> 30) != ((age_start + age_size - 1) >> 30):
        errors.append("Arrogance crosses a 1 GiB translation-table boundary")
    if (module_heap_start >> 30) != (
        (module_heap_start + module_heap_size - 1) >> 30
    ):
        errors.append("module heap crosses a 1 GiB translation-table boundary")

    protected = list(layout.reserved)
    if layout.initrd is not None:
        protected.append(layout.initrd)
    for target in regions[1:]:
        for occupied in protected:
            if ranges_overlap(
                target.start, target.size, occupied.start, occupied.size
            ):
                errors.append(f"{target.label} overlaps {occupied.label}")
    return errors


def parse_int(value: str) -> int:
    return int(value, 0)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--abl", type=Path, action="append")
    parser.add_argument("--xbl-config", type=Path, action="append")
    parser.add_argument("--runtime-dtb", type=Path)
    parser.add_argument("--kernel-start", type=parse_int, required=True)
    parser.add_argument("--kernel-size", type=parse_int, required=True)
    parser.add_argument("--age-start", type=parse_int, required=True)
    parser.add_argument("--age-size", type=parse_int, required=True)
    parser.add_argument("--module-heap-start", type=parse_int, default=0)
    parser.add_argument("--module-heap-size", type=parse_int, default=0)
    args = parser.parse_args()

    try:
        if args.runtime_dtb:
            if args.abl or args.xbl_config:
                raise ValueError(
                    "--runtime-dtb cannot be combined with ABL/XBL inputs"
                )
            runtime_layout = runtime_layout_from_dtb(args.runtime_dtb.read_bytes())
            errors = validate_runtime_layout(
                runtime_layout,
                kernel_start=args.kernel_start,
                kernel_size=args.kernel_size,
                age_start=args.age_start,
                age_size=args.age_size,
                module_heap_start=args.module_heap_start,
                module_heap_size=args.module_heap_size,
            )
            abl_images: list[AblImage] = []
        else:
            if not args.abl or not args.xbl_config:
                raise ValueError(
                    "provide --runtime-dtb or both --abl and --xbl-config"
                )
            abl_images = [parse_abl_elf(path.read_bytes()) for path in args.abl]
            maps = [
                memory_regions_from_xbl_config(path.read_bytes())
                for path in args.xbl_config
            ]
            errors = validate_layout(
                maps,
                kernel_start=args.kernel_start,
                kernel_size=args.kernel_size,
                age_start=args.age_start,
                age_size=args.age_size,
                module_heap_start=args.module_heap_start,
                module_heap_size=args.module_heap_size,
            )
    except (OSError, ValueError) as exc:
        parser.error(str(exc))

    for path, image in zip(args.abl or [], abl_images, strict=True):
        print(
            f"ABL {path}: entry=0x{image.entry:x}, "
            f"LOAD=0x{image.load_start:x}+0x{image.load_size:x}"
        )
    if errors:
        for error in errors:
            print(f"ERROR: {error}")
        return 1
    summary = (
        f"OK: Kernel 0x{args.kernel_start:x}+0x{args.kernel_size:x}, "
        f"Arrogance 0x{args.age_start:x}+0x{args.age_size:x}"
    )
    if args.module_heap_size:
        summary += (
            f", ModuleHeap 0x{args.module_heap_start:x}+"
            f"0x{args.module_heap_size:x}"
        )
    print(summary)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
