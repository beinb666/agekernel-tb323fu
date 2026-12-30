#!/usr/bin/env python3
"""Replace the kernel in an Android boot image v4 without AVB signing."""

from __future__ import annotations

import argparse
import hashlib
import os
import struct
import tempfile
from dataclasses import dataclass
from pathlib import Path


BOOT_MAGIC = b"ANDROID!"
BOOT_PAGE_SIZE = 4096
BOOT_HEADER_V4_SIZE = 1584
KERNEL_SIZE_OFFSET = 8
RAMDISK_SIZE_OFFSET = 12
HEADER_SIZE_OFFSET = 20
HEADER_VERSION_OFFSET = 40
SIGNATURE_SIZE_OFFSET = 1580


def align_up(value: int, alignment: int = BOOT_PAGE_SIZE) -> int:
    if value < 0 or alignment <= 0 or alignment & (alignment - 1):
        raise ValueError("invalid alignment request")
    return (value + alignment - 1) & ~(alignment - 1)


@dataclass(frozen=True)
class BootV4Image:
    header_page: bytes
    kernel: bytes
    ramdisk: bytes
    signature_size: int
    partition_size: int


def parse_boot_v4(blob: bytes) -> BootV4Image:
    if len(blob) < BOOT_PAGE_SIZE:
        raise ValueError("template is smaller than the boot header page")
    if blob[: len(BOOT_MAGIC)] != BOOT_MAGIC:
        raise ValueError("template does not contain Android boot magic")

    kernel_size = struct.unpack_from("<I", blob, KERNEL_SIZE_OFFSET)[0]
    ramdisk_size = struct.unpack_from("<I", blob, RAMDISK_SIZE_OFFSET)[0]
    header_size = struct.unpack_from("<I", blob, HEADER_SIZE_OFFSET)[0]
    header_version = struct.unpack_from("<I", blob, HEADER_VERSION_OFFSET)[0]
    signature_size = struct.unpack_from("<I", blob, SIGNATURE_SIZE_OFFSET)[0]
    if header_version != 4:
        raise ValueError(f"expected boot header v4, found v{header_version}")
    if header_size != BOOT_HEADER_V4_SIZE:
        raise ValueError(
            f"unexpected boot v4 header size {header_size}, "
            f"expected {BOOT_HEADER_V4_SIZE}"
        )
    if kernel_size == 0:
        raise ValueError("template kernel is empty")

    kernel_offset = BOOT_PAGE_SIZE
    kernel_end = kernel_offset + kernel_size
    ramdisk_offset = align_up(kernel_end)
    ramdisk_end = ramdisk_offset + ramdisk_size
    signature_offset = align_up(ramdisk_end)
    signature_end = signature_offset + signature_size
    if kernel_end > len(blob):
        raise ValueError("template kernel extends beyond the image")
    if ramdisk_end > len(blob):
        raise ValueError("template ramdisk extends beyond the image")
    if signature_end > len(blob):
        raise ValueError("template boot signature extends beyond the image")

    return BootV4Image(
        header_page=blob[:BOOT_PAGE_SIZE],
        kernel=blob[kernel_offset:kernel_end],
        ramdisk=blob[ramdisk_offset:ramdisk_end],
        signature_size=signature_size,
        partition_size=len(blob),
    )


def repack_unsigned(template: bytes, kernel: bytes) -> bytes:
    image = parse_boot_v4(template)
    if not kernel:
        raise ValueError("replacement kernel is empty")
    if len(kernel) > 0xFFFFFFFF:
        raise ValueError("replacement kernel does not fit the boot v4 size field")

    header = bytearray(image.header_page)
    struct.pack_into("<I", header, KERNEL_SIZE_OFFSET, len(kernel))
    struct.pack_into("<I", header, SIGNATURE_SIZE_OFFSET, 0)

    output = bytearray(header)
    output.extend(kernel)
    output.extend(bytes(align_up(len(output)) - len(output)))
    output.extend(image.ramdisk)
    output.extend(bytes(align_up(len(output)) - len(output)))
    if len(output) > image.partition_size:
        raise ValueError(
            f"unsigned boot image is {len(output)} bytes, exceeding the "
            f"{image.partition_size}-byte template capacity"
        )
    return bytes(output)


def atomic_write(path: Path, content: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary_name: str | None = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="wb", dir=path.parent, prefix=f".{path.name}.", delete=False
        ) as temporary:
            temporary_name = temporary.name
            temporary.write(content)
            temporary.flush()
            os.fsync(temporary.fileno())
        os.replace(temporary_name, path)
        temporary_name = None
    finally:
        if temporary_name is not None:
            try:
                os.unlink(temporary_name)
            except FileNotFoundError:
                pass


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--template", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument(
        "--pad-to-template-size",
        action="store_true",
        help="pad the unsigned image to the template partition size",
    )
    args = parser.parse_args()

    try:
        output_path = args.output.resolve()
        if output_path == args.template.resolve():
            raise ValueError("output path must not replace the boot template")
        if output_path == args.kernel.resolve():
            raise ValueError("output path must not replace the kernel input")
        template = args.template.read_bytes()
        kernel = args.kernel.read_bytes()
        template_image = parse_boot_v4(template)
        output = repack_unsigned(template, kernel)
        if args.pad_to_template_size:
            output += bytes(len(template) - len(output))
        atomic_write(args.output, output)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))

    print(f"OK: {args.output} ({len(output)} bytes)")
    print(f"  kernel: {len(kernel)} bytes")
    print(f"  ramdisk: {len(template_image.ramdisk)} bytes")
    print("  boot signature: removed")
    print("  AVB footer: removed")
    print(f"  sha256: {hashlib.sha256(output).hexdigest()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
