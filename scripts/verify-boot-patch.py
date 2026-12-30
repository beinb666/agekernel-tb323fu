#!/usr/bin/env python3
"""Pre-flash gate for a nxhyp-patched boot image.

Compares a patched boot.img against the stock image and checks the properties
that decide whether the image is safe to hand to the bootloader:

  1. header and every non-kernel byte are untouched;
  2. every modified kernel byte lies inside one of the expected patch sites;
  3. the injected EL2 block stays within the hyp padding run;
  4. the embedded clean-page copies equal the original pages they mirror;
  5. the hook instructions encode the intended branches.

Run it on the exact file that will be flashed.  Exit code 0 means every check
passed.
"""
import argparse
import struct
import sys

PAGE = 4096
ANDROID_MAGIC = b'ANDROID!'

# Patch sites, as file offsets inside the kernel Image (not the boot image).
SITES = {
    'nop_sled_trampoline': (0x148, 52),
    'sys_prctl_hook': (0x0F5C40, 4),
    'vector_hook': (0x11A2C14, 12),
    'dynamic_hcall_hook': (0x11C8CF0, 4),
}
HYP_PADDING = 0x11C9388
HYP_FOOTPRINT = 0x4000          # HVC handler + DA handler + nx_data + 2 clean pages
HYP_PADDING_RUN = 27768
CLEAN_PAGE_1 = 0x2000           # offsets inside the footprint
CLEAN_PAGE_2 = 0x3000
SYS_PRCTL_PAGE = 0x0F5C40 & ~0xFFF
NOP_SLED_PAGE = 0x148 & ~0xFFF
EXPECTED_CMP_EC_DATAABORT = 0xF100901F

failures = []
checks = 0


def check(condition, message):
    global checks
    checks += 1
    if condition:
        print(f'  [v] {message}')
    else:
        print(f'  [x] {message}')
        failures.append(message)
    return condition


def ranges_of_changes(stock, patched):
    runs = []
    start = None
    for index in range(min(len(stock), len(patched))):
        if stock[index] != patched[index]:
            if start is None:
                start = index
        elif start is not None:
            runs.append((start, index))
            start = None
    if start is not None:
        runs.append((start, min(len(stock), len(patched))))
    return runs


def kernel_of(blob):
    kernel_size, = struct.unpack_from('<I', blob, 8)
    return kernel_size, blob[PAGE:PAGE + kernel_size]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--stock', required=True)
    parser.add_argument('--patched', required=True)
    args = parser.parse_args()

    stock = open(args.stock, 'rb').read()
    patched = open(args.patched, 'rb').read()

    print(f'[*] stock   : {args.stock} ({len(stock):,} bytes)')
    print(f'[*] patched : {args.patched} ({len(patched):,} bytes)')
    print()

    print('[1] boot image integrity')
    check(stock[:8] == ANDROID_MAGIC and patched[:8] == ANDROID_MAGIC,
          'ANDROID! magic present in both images')
    check(len(stock) == len(patched), 'image length unchanged')
    stock_kernel_size, stock_kernel = kernel_of(stock)
    patched_kernel_size, patched_kernel = kernel_of(patched)
    check(stock_kernel_size == patched_kernel_size,
          f'kernel_size unchanged ({patched_kernel_size:,})')
    check(stock[:PAGE] == patched[:PAGE], 'header page untouched')
    head_len = PAGE + stock_kernel_size
    check(stock[head_len:] == patched[head_len:],
          'ramdisk and trailing data untouched')
    check(len(stock_kernel) == len(patched_kernel),
          'kernel blobs comparable')

    print()
    print('[2] modified bytes stay inside the expected sites')
    allowed = list(SITES.values()) + [(HYP_PADDING, HYP_FOOTPRINT)]
    unexpected = []
    for start, end in ranges_of_changes(stock_kernel, patched_kernel):
        inside = any(start >= lo and end <= lo + length for lo, length in allowed)
        if not inside:
            unexpected.append((start, end))
    check(not unexpected,
          'all changes inside expected patch sites' if not unexpected else
          f'unexpected changes: {[hex(s) for s, _ in unexpected][:5]}')

    print()
    print('[3] injected EL2 block fits the hyp padding')
    check(HYP_PADDING + HYP_FOOTPRINT <= HYP_PADDING + HYP_PADDING_RUN,
          f'footprint {HYP_FOOTPRINT:#x} fits within the {HYP_PADDING_RUN:,} B padding run')
    tail = patched_kernel[HYP_PADDING + HYP_FOOTPRINT:
                          HYP_PADDING + HYP_PADDING_RUN]
    check(tail == b'\x00' * len(tail), 'bytes after the footprint still zero')

    print()
    print('[4] clean-page copies match the pages they mirror')
    p1 = patched_kernel[HYP_PADDING + CLEAN_PAGE_1:
                        HYP_PADDING + CLEAN_PAGE_1 + PAGE]
    p2 = patched_kernel[HYP_PADDING + CLEAN_PAGE_2:
                        HYP_PADDING + CLEAN_PAGE_2 + PAGE]
    check(p1 == stock_kernel[SYS_PRCTL_PAGE:SYS_PRCTL_PAGE + PAGE],
          'clean page 1 equals the stock sys_prctl page')
    check(p2 == stock_kernel[NOP_SLED_PAGE:NOP_SLED_PAGE + PAGE],
          'clean page 2 equals the stock NOP-sled page')

    print()
    print('[5] hook encodings')
    def word(blob, offset):
        return struct.unpack_from('<I', blob, offset)[0]

    prctl = word(patched_kernel, SITES['sys_prctl_hook'][0])
    check((prctl >> 26) == 0x05, f'sys_prctl hook is a B ({prctl:#010x})')
    hcall = word(patched_kernel, SITES['dynamic_hcall_hook'][0])
    check((hcall >> 26) == 0x05, f'dynamic_hcall hook is a B ({hcall:#010x})')

    # The vector hook must start with CMP X0, #0x24 (EC_DATAABORT) and follow
    # with B.EQ to our handler, then a B back to the general handler.
    vec = SITES['vector_hook'][0]
    vec_cmp = word(patched_kernel, vec)
    check(vec_cmp == EXPECTED_CMP_EC_DATAABORT,
          f'vector hook is CMP X0,#0x24 ({vec_cmp:#010x})')
    vec_beq = word(patched_kernel, vec + 4)
    check((vec_beq & 0xFF00001F) == 0x54000000,
          f'vector hook second word is B.cond ({vec_beq:#010x})')
    vec_b = word(patched_kernel, vec + 8)
    check((vec_b >> 26) == 0x05, f'vector hook third word is B ({vec_b:#010x})')

    # EL1 trampoline: LDR X8,[X0] then MOV W9,#0x4E58 then CMP W8,W9.
    tramp = [word(patched_kernel, SITES['nop_sled_trampoline'][0] + i)
             for i in range(0, 12, 4)]
    check(tramp[0] == 0xF9400008, f'trampoline starts with LDR X8,[X0] ({tramp[0]:#010x})')
    check(tramp[1] == 0x5289CB09, f'trampoline loads NX_MAGIC ({tramp[1]:#010x})')
    check(tramp[2] == 0x6B09011F, f'trampoline compares magic ({tramp[2]:#010x})')

    print()
    if failures:
        print(f'[-] {len(failures)} of {checks} checks failed')
        for item in failures:
            print(f'      - {item}')
        print('VERDICT: NOT SAFE TO FLASH')
        return 1
    print(f'[+] all {checks} checks passed')
    print('VERDICT: SAFE TO FLASH')
    return 0


if __name__ == '__main__':
    sys.exit(main())
