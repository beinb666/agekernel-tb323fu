#!/usr/bin/env python3
"""Create a sparse-size boot v4 template from a 4 KiB stock header seed.

Only header metadata is needed by repack_boot_v4.py.  The synthetic kernel is
one byte long; the template keeps the real partition capacity so
--pad-to-template-size produces a raw-writeable image without committing a
100 MiB firmware blob to the repository.
"""

from __future__ import annotations

import argparse
import struct
from pathlib import Path


PAGE_SIZE = 4096
KERNEL_SIZE_OFFSET = 8
RAMDISK_SIZE_OFFSET = 12
HEADER_SIZE_OFFSET = 20
HEADER_VERSION_OFFSET = 40
SIGNATURE_SIZE_OFFSET = 1580


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--header", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--partition-size", type=lambda x: int(x, 0), default=100663296)
    args = parser.parse_args()

    seed = args.header.read_bytes()
    if len(seed) != PAGE_SIZE:
        raise SystemExit(f"header seed must be exactly {PAGE_SIZE} bytes, got {len(seed)}")
    if seed[:8] != b"ANDROID!":
        raise SystemExit("header seed does not start with ANDROID!")
    if struct.unpack_from("<I", seed, HEADER_VERSION_OFFSET)[0] != 4:
        raise SystemExit("header seed is not a boot v4 header")
    if struct.unpack_from("<I", seed, HEADER_SIZE_OFFSET)[0] != 1584:
        raise SystemExit("header seed has an unexpected v4 header size")
    if args.partition_size < PAGE_SIZE + 1:
        raise SystemExit("partition size is too small")

    header = bytearray(seed)
    # A one-byte placeholder kernel satisfies parse_boot_v4() without carrying
    # vendor kernel bytes.  repack_boot_v4.py replaces it with the AGE bundle.
    struct.pack_into("<I", header, KERNEL_SIZE_OFFSET, 1)
    struct.pack_into("<I", header, RAMDISK_SIZE_OFFSET, 0)
    struct.pack_into("<I", header, SIGNATURE_SIZE_OFFSET, 0)

    template = bytearray(args.partition_size)
    template[:PAGE_SIZE] = header
    template[PAGE_SIZE] = 0
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(template)
    print(
        f"OK: {args.output} ({len(template)} bytes, synthetic template from "
        f"{args.header})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
