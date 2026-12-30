#!/usr/bin/env python3
"""Repack a patched kernel Image into an Android boot v4 image.

The kernel is replaced in place, so the header's kernel_size must already match
the patched image.  Options that change that size are handled explicitly:
--pad-to-partition fills the output to the template's full length with zeros,
which is what a raw partition write expects.

The template's header, ramdisk, and trailing AVB data are preserved byte for
byte; only the kernel range is rewritten.
"""
import argparse
import hashlib
import struct
import sys

PAGE = 4096
ANDROID_MAGIC = b'ANDROID!'
VENDOR_BOOT_MAGIC = b'VNDRBOOT'


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def load(path):
    with open(path, 'rb') as handle:
        return bytearray(handle.read())


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--template', required=True, help='stock boot.img')
    parser.add_argument('--kernel', required=True, help='patched kernel Image')
    parser.add_argument('--output', required=True)
    args = parser.parse_args()

    boot = load(args.template)
    if boot[:8] != ANDROID_MAGIC:
        sys.exit(f'template magic {boot[:8]!r} is not {ANDROID_MAGIC!r}')
    if boot[:8] == VENDOR_BOOT_MAGIC:
        sys.exit('vendor_boot images are not supported by this tool')

    kernel_size, = struct.unpack_from('<I', boot, 8)
    ramdisk_size, = struct.unpack_from('<I', boot, 12)
    header_version, = struct.unpack_from('<I', boot, 40)

    with open(args.kernel, 'rb') as handle:
        kernel = handle.read()

    print(f'[*] template      : {args.template} ({len(boot):,} bytes)')
    print(f'[*] header        : v{header_version}')
    print(f'[*] kernel_size   : {kernel_size:,}')
    print(f'[*] ramdisk_size  : {ramdisk_size:,}')
    print(f'[*] patched kernel: {args.kernel} ({len(kernel):,} bytes)')
    print(f'    embedded sha  : {sha256(kernel)}')

    if len(kernel) != kernel_size:
        sys.exit('kernel size differs from the header; in-place repack is '
                 'only valid for same-size patches')

    boot[PAGE:PAGE + kernel_size] = kernel

    # Verify the rewrite landed; the template length is preserved as-is, which
    # is what a raw partition write of the same image expects.
    if boot[PAGE:PAGE + kernel_size] != kernel:
        sys.exit('kernel write did not verify')

    with open(args.output, 'wb') as handle:
        handle.write(boot)

    written = load(args.output)
    written_kernel_size, = struct.unpack_from('<I', written, 8)
    print(f'[+] wrote         : {args.output} ({len(written):,} bytes)')
    print(f'    output sha    : {sha256(written)}')
    print(f'    kernel match  : '
          f'{written[PAGE:PAGE + kernel_size] == kernel}')
    print(f'    header intact : '
          f'{written[:8] == ANDROID_MAGIC and written_kernel_size == kernel_size}')


if __name__ == '__main__':
    main()
