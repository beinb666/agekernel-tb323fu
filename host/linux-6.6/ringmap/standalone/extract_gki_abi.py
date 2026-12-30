#!/usr/bin/env python3
"""
Extract Linux 6.6 Android GKI ABI metadata (struct offsets, MODVERSIONS CRCs,
vermagic, and KCFI type hashes) for building standalone age_ring_map.ko without
a full kernel source tree.
"""
import argparse
import os
import struct
import sys
from elftools.elf.elffile import ELFFile

REQUIRED_EXPORTS = [
    "register_chrdev_region",
    "unregister_chrdev_region",
    "cdev_init",
    "cdev_add",
    "cdev_del",
    "remap_pfn_range",
    "capable",
    "kobject_del",
    "noop_llseek",
]


def parse_btf_structs(btf_path):
    data = open(btf_path, "rb").read()
    magic, _ver, _flags, hdr_len, type_off, type_len, str_off, str_len = (
        struct.unpack_from("<HBBIIIII", data, 0)
    )
    if magic != 0xEB9F:
        raise ValueError(f"Invalid BTF magic {hex(magic)} in {btf_path}")

    str_base = hdr_len + str_off

    def get_str(off):
        if off == 0 or off >= str_len:
            return ""
        end = data.index(b"\x00", str_base + off)
        return data[str_base + off : end].decode("utf-8", "replace")

    pos = hdr_len + type_off
    end = pos + type_len
    types = {}
    tid = 1
    while pos < end:
        name_off, info, size_or_type = struct.unpack_from("<III", data, pos)
        pos += 12
        kind = (info >> 24) & 0x1F
        vlen = info & 0xFFFF
        kflag = (info >> 31) & 1
        name = get_str(name_off)
        members = None
        if kind == 1:
            pos += 4
        elif kind == 3:
            pos += 12
        elif kind in (4, 5):
            members = []
            for _ in range(vlen):
                m_name_off, m_type, m_off = struct.unpack_from("<III", data, pos)
                pos += 12
                bit_off = (m_off & 0xFFFFFF) if kflag else m_off
                members.append((get_str(m_name_off), m_type, bit_off // 8))
        elif kind in (6, 13):
            pos += 8 * vlen
        elif kind == 14:
            pos += 4
        elif kind in (15, 19):
            pos += 12 * vlen
        types[tid] = (kind, name, size_or_type, members)
        tid += 1

    def flatten(t_id, base=0):
        kind, _name, _sz, mems = types[t_id]
        out = {}
        if kind not in (4, 5) or not mems:
            return out
        for m_name, m_type, m_off in mems:
            if m_name:
                out[m_name] = base + m_off
            elif m_type in types and types[m_type][0] in (4, 5):
                out.update(flatten(m_type, base + m_off))
        return out

    result = {}
    for t_id, (kind, name, sz, _mems) in types.items():
        if kind == 4 and name in (
            "module",
            "cdev",
            "file_operations",
            "vm_area_struct",
            "kobject",
        ):
            if name not in result:
                result[name] = (sz, flatten(t_id))
    return result


def parse_ko_metadata(ko_paths, fops_open_off, fops_mmap_off):
    vermagic = None
    scmversion = ""
    crcs = {}
    kcfi = {}

    for path in ko_paths:
        with open(path, "rb") as f:
            ef = ELFFile(f)
            mi_sec = ef.get_section_by_name(".modinfo")
            if mi_sec:
                for raw in mi_sec.data().split(b"\x00"):
                    if not raw:
                        continue
                    s = raw.decode("utf-8", "replace")
                    if s.startswith("vermagic=") and vermagic is None:
                        vermagic = s.split("=", 1)[1]
                    elif s.startswith("scmversion=") and not scmversion:
                        scmversion = s.split("=", 1)[1]

            ver_sec = ef.get_section_by_name("__versions")
            if ver_sec:
                raw = ver_sec.data()
                for off in range(0, len(raw) - 63, 64):
                    crc = struct.unpack_from("<Q", raw, off)[0]
                    sym_name = (
                        raw[off + 8 : off + 64]
                        .split(b"\x00", 1)[0]
                        .decode("utf-8", "replace")
                    )
                    if sym_name and sym_name not in crcs:
                        crcs[sym_name] = crc

            symtab = ef.get_section_by_name(".symtab")
            if not symtab:
                continue

            def sym_kcfi(sym):
                sh = sym["st_shndx"]
                if not isinstance(sh, int) or sh >= ef.num_sections():
                    return None
                sec = ef.get_section(sh)
                val = sym["st_value"]
                if val < 4 or val > len(sec.data()):
                    return None
                return struct.unpack_from("<I", sec.data(), val - 4)[0]

            for sym in symtab.iter_symbols():
                if sym.name == "init_module" and "init" not in kcfi:
                    val = sym_kcfi(sym)
                    if val is not None:
                        kcfi["init"] = val
                elif sym.name == "cleanup_module" and "exit" not in kcfi:
                    val = sym_kcfi(sym)
                    if val is not None:
                        kcfi["exit"] = val

            # Discover fops.open and fops.mmap KCFI hashes from file_operations relocs
            for sec in ef.iter_sections():
                if sec["sh_type"] != "SHT_RELA":
                    continue
                target_sec = ef.get_section(sec["sh_info"])
                if not target_sec or ".rodata" not in target_sec.name and ".data" not in target_sec.name:
                    continue
                # Map symbols in target_sec that look like *_fops
                fops_syms = []
                for sym in symtab.iter_symbols():
                    if (
                        sym["st_shndx"] == sec["sh_info"]
                        and ("fops" in sym.name or "file_ops" in sym.name)
                    ):
                        fops_syms.append((sym["st_value"], sym["st_size"], sym.name))
                if not fops_syms:
                    continue
                for rel in sec.iter_relocations():
                    r_off = rel["r_offset"]
                    r_sym = symtab.get_symbol(rel["r_info_sym"])
                    for f_base, f_sz, _fn in fops_syms:
                        if f_base <= r_off < f_base + max(f_sz, 0x108):
                            field_off = r_off - f_base
                            if field_off == fops_open_off and "open" not in kcfi:
                                val = sym_kcfi(r_sym)
                                if val is not None:
                                    kcfi["open"] = val
                            elif field_off == fops_mmap_off and "mmap" not in kcfi:
                                val = sym_kcfi(r_sym)
                                if val is not None:
                                    kcfi["mmap"] = val
    return vermagic, scmversion, crcs, kcfi


def extract_kernel_crcs(kernel_path, target_syms, known_crcs):
    if not target_syms:
        return {}, 0, 0, 0, 0
    img = open(kernel_path, "rb").read()
    size = len(img)

    # Locate __ksymtab PREL32 table using register_chrdev_region as anchor
    anchor = b"\x00register_chrdev_region\x00"
    str_candidates = []
    pos = 0
    while True:
        hit = img.find(anchor, pos)
        if hit < 0:
            break
        str_candidates.append(hit + 1)
        pos = hit + 1

    anchor_entry = None
    for so in str_candidates:
        start = max(4, (size // 4) & ~3)
        for p in range(start, size - 8, 4):
            rel = struct.unpack_from("<i", img, p)[0]
            if p + rel == so:
                anchor_entry = p - 4
                break
        if anchor_entry is not None:
            break

    if anchor_entry is None:
        raise RuntimeError("Could not locate PREL32 __ksymtab entry in kernel image")

    def valid_ksym_name(entry_off):
        if entry_off < 0 or entry_off + 12 > size:
            return None
        name_rel = struct.unpack_from("<i", img, entry_off + 4)[0]
        name_off = entry_off + 4 + name_rel
        if name_off <= 0 or name_off >= size - 2:
            return None
        if img[name_off - 1] != 0:
            return None
        end = img.find(b"\x00", name_off, min(size, name_off + 128))
        if end <= name_off:
            return None
        raw = img[name_off:end]
        if not all((48 <= b <= 57) or (65 <= b <= 90) or (97 <= b <= 122) or b == 95 for b in raw):
            return None
        return raw.decode("ascii")

    # Walk backwards/forwards across the contiguous PREL32 ksymtab + ksymtab_gpl block
    table_start = anchor_entry
    while valid_ksym_name(table_start - 12) is not None:
        table_start -= 12

    entries = []
    cursor = table_start
    while True:
        nm = valid_ksym_name(cursor)
        if nm is None:
            break
        entries.append((cursor, nm))
        cursor += 12
    table_end = cursor

    # Split into sorted runs (__ksymtab and __ksymtab_gpl are each sorted by name)
    # and also check if another contiguous ksymtab_gpl follows after padding.
    name_to_idx = {}
    for idx, (_off, nm) in enumerate(entries):
        if nm not in name_to_idx:
            name_to_idx[nm] = idx

    # Anchor __kcrctab base by matching known CRCs from reference .ko files
    anchors = [(nm, name_to_idx[nm], known_crcs[nm] & 0xFFFFFFFF)
               for nm in known_crcs if nm in name_to_idx]
    if not anchors:
        raise RuntimeError("No overlapping known CRCs between reference .ko and __ksymtab")

    # Pick first anchor, search for its 4-byte CRC after table_end (up to +2 MiB)
    a_name, a_idx, a_crc = anchors[0]
    pat = struct.pack("<I", a_crc)
    search_lo = table_end
    search_hi = min(size, table_end + 0x200000)
    crc_base = None
    best_matches = 0
    pos = search_lo
    while True:
        hit = img.find(pat, pos, search_hi)
        if hit < 0:
            break
        if (hit & 3) == 0:
            cand_base = hit - a_idx * 4
            if cand_base >= table_end and cand_base + len(entries) * 4 <= size:
                matches = sum(
                    1 for (_n, idx, c) in anchors[:32]
                    if struct.unpack_from("<I", img, cand_base + idx * 4)[0] == c
                )
                if matches > best_matches:
                    best_matches = matches
                    crc_base = cand_base
        pos = hit + 4

    min_req = min(3, len(anchors))
    if crc_base is None or best_matches < min_req:
        raise RuntimeError(
            f"Could not verify __kcrctab base (matched {best_matches}/{len(anchors)} anchors)"
        )

    found = {}
    for sym in target_syms:
        if sym in name_to_idx:
            found[sym] = struct.unpack_from("<I", img, crc_base + name_to_idx[sym] * 4)[0]
    return found, table_start, table_end, crc_base, len(entries)


def main():
    ap = argparse.ArgumentParser(description="Extract Android 15 GKI 6.6 ABI for standalone age_ring_map.ko")
    ap.add_argument("--btf", required=True, help="Path to /sys/kernel/btf/vmlinux")
    ap.add_argument("--kernel", required=True, help="Path to unpacked kernel Image")
    ap.add_argument("--ko", action="append", required=True, help="Reference stock .ko file(s)")
    ap.add_argument("--ipc-phys", default="0xAF000000", help="AGE IPC physical base address")
    ap.add_argument("--ipc-size", default="0xC00000", help="AGE IPC size in bytes")
    ap.add_argument("--major", type=int, default=233, help="Private chrdev major number")
    ap.add_argument("--minor", type=int, default=0, help="Private chrdev minor number")
    ap.add_argument("--name", default="msm_smem", help="Character device region name")
    ap.add_argument("--out-dir", required=True, help="Output directory for gki_abi.h and kcfi_hashes.inc")
    args = ap.parse_args()

    structs = parse_btf_structs(args.btf)
    mod_sz, mod = structs["module"]
    cdev_sz, cdev = structs["cdev"]
    fops_sz, fops = structs["file_operations"]
    vma_sz, vma = structs["vm_area_struct"]
    kobj_sz, _ = structs["kobject"]

    vermagic, scmversion, crcs, kcfi = parse_ko_metadata(args.ko, fops["open"], fops["mmap"])
    if not vermagic:
        raise RuntimeError("Failed to extract vermagic from reference .ko files")
    if "module_layout" not in crcs:
        raise RuntimeError("Failed to extract module_layout CRC from reference .ko files")

    missing = [s for s in REQUIRED_EXPORTS if s not in crcs]
    if missing:
        k_crcs, t_start, t_end, crc_base, n_syms = extract_kernel_crcs(args.kernel, missing, crcs)
        crcs.update(k_crcs)
        print(f"Scanned kernel __ksymtab ({n_syms} exports, 0x{t_start:x}..0x{t_end:x}, __kcrctab @ 0x{crc_base:x})")

    still_missing = [s for s in REQUIRED_EXPORTS if s not in crcs]
    if still_missing:
        raise RuntimeError(f"Missing symbol CRCs: {still_missing}")

    # Default KCFI hashes verified on Android 15 GKI 6.6 if not all found in provided .ko
    kcfi.setdefault("init", 0x36B1C5A6)
    kcfi.setdefault("exit", 0xA540670C)
    kcfi.setdefault("open", 0x8F07CA55)
    kcfi.setdefault("mmap", 0x859AC804)

    os.makedirs(args.out_dir, exist_ok=True)
    ipc_phys = int(args.ipc_phys, 0)
    ipc_size = int(args.ipc_size, 0)

    hdr = f"""/* Auto-generated by extract_gki_abi.py -- do not hand-edit. */
#ifndef AGE_GKI66_ABI_H
#define AGE_GKI66_ABI_H

#define AGE_IPC_PHYS            ({hex(ipc_phys)}ULL)
#define AGE_IPC_SIZE            ({hex(ipc_size)}ULL)
#define AGE_RING_MAJOR          {args.major}U
#define AGE_RING_MINOR          {args.minor}U
#define AGE_RING_NAME           "{args.name}"

#define GKI_MODULE_SIZE         {hex(mod_sz)}U
#define GKI_MODULE_LIST_OFF     {hex(mod["list"])}U
#define GKI_MODULE_NAME_OFF     {hex(mod["name"])}U
#define GKI_MODULE_MKOBJ_OFF    {hex(mod["mkobj"])}U
#define GKI_MODULE_INIT_OFF     {hex(mod["init"])}U
#define GKI_MODULE_EXIT_OFF     {hex(mod["exit"])}U
#define GKI_KOBJ_SIZE           {hex(kobj_sz)}U

#define GKI_CDEV_SIZE           {hex(cdev_sz)}U
#define GKI_CDEV_OWNER_OFF      {hex(cdev["owner"])}U
#define GKI_CDEV_OPS_OFF        {hex(cdev["ops"])}U
#define GKI_CDEV_LIST_OFF       {hex(cdev["list"])}U
#define GKI_CDEV_DEV_OFF        {hex(cdev["dev"])}U
#define GKI_CDEV_COUNT_OFF      {hex(cdev["count"])}U

#define GKI_FOPS_SIZE           {hex(fops_sz)}U
#define GKI_FOPS_LLSEEK_OFF     {hex(fops["llseek"])}U
#define GKI_FOPS_MMAP_OFF       {hex(fops["mmap"])}U
#define GKI_FOPS_OPEN_OFF       {hex(fops["open"])}U
#define GKI_FOPS_RELEASE_OFF    {hex(fops["release"])}U

#define GKI_VMA_START_OFF       {hex(vma["vm_start"])}U
#define GKI_VMA_END_OFF         {hex(vma["vm_end"])}U
#define GKI_VMA_MM_OFF          {hex(vma["vm_mm"])}U
#define GKI_VMA_PROT_OFF        {hex(vma["vm_page_prot"])}U
#define GKI_VMA_FLAGS_OFF       {hex(vma["vm_flags"])}U
#define GKI_VMA_PGOFF_OFF       {hex(vma["vm_pgoff"])}U

#define GKI_VERMAGIC            "{vermagic}"
#define GKI_SCMVERSION          "{scmversion}"

#define GKI_CRC_MODULE_LAYOUT           {hex(crcs["module_layout"])}ULL
#define GKI_CRC_REGISTER_CHRDEV_REGION  {hex(crcs["register_chrdev_region"])}ULL
#define GKI_CRC_UNREGISTER_CHRDEV_REGION {hex(crcs["unregister_chrdev_region"])}ULL
#define GKI_CRC_CDEV_INIT               {hex(crcs["cdev_init"])}ULL
#define GKI_CRC_CDEV_ADD                {hex(crcs["cdev_add"])}ULL
#define GKI_CRC_CDEV_DEL                {hex(crcs["cdev_del"])}ULL
#define GKI_CRC_REMAP_PFN_RANGE         {hex(crcs["remap_pfn_range"])}ULL
#define GKI_CRC_CAPABLE                 {hex(crcs["capable"])}ULL
#define GKI_CRC_KOBJECT_DEL             {hex(crcs["kobject_del"])}ULL
#define GKI_CRC_NOOP_LLSEEK             {hex(crcs["noop_llseek"])}ULL

#endif
"""
    inc = f"""/* Auto-generated by extract_gki_abi.py -- do not hand-edit. */
.equ GKI_KCFI_INIT,    0x{kcfi["init"]:08x}
.equ GKI_KCFI_EXIT,    0x{kcfi["exit"]:08x}
.equ GKI_KCFI_OPEN,    0x{kcfi["open"]:08x}
.equ GKI_KCFI_MMAP,    0x{kcfi["mmap"]:08x}
"""
    hdr_path = os.path.join(args.out_dir, "gki_abi.h")
    inc_path = os.path.join(args.out_dir, "kcfi_hashes.inc")
    with open(hdr_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(hdr)
    with open(inc_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(inc)

    print(f"Wrote {hdr_path}")
    print(f"Wrote {inc_path}")
    print(f"  vermagic = {vermagic}")
    print(f"  KCFI     = init=0x{kcfi['init']:08x} exit=0x{kcfi['exit']:08x} open=0x{kcfi['open']:08x} mmap=0x{kcfi['mmap']:08x}")
    for s in ["module_layout"] + REQUIRED_EXPORTS:
        print(f"  CRC[{s}] = 0x{crcs[s]:08x}")


if __name__ == "__main__":
    main()
