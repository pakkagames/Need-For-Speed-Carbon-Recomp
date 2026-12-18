#!/usr/bin/env python3
"""Find the register save/restore helper addresses that XenonRecomp needs.

default.xex is compressed and encrypted, so first turn it into a plain PE image
(the "basefile"), for example with xextool:  xextool -b private/default.pe private/default.xex
Then run:  python scripts/find_addresses.py private/default.pe

Prints TOML lines to paste into config/nfsc.toml.
"""
import struct
import sys

PATTERNS = {
    "restgprlr_14_address": "e9c1ff68",
    "savegprlr_14_address": "f9c1ff68",
    "restfpr_14_address":   "c9ccff70",
    "savefpr_14_address":   "d9ccff70",
    "restvmx_14_address":   "3960fee07dcb60ce",
    "savevmx_14_address":   "3960fee07dcb61ce",
    "restvmx_64_address":   "3960fc00100b60cb",
    "savevmx_64_address":   "3960fc00100b61cb",
}


def sections(pe):
    if pe[:2] != b"MZ":
        sys.exit("Not a PE image. Convert default.xex to a basefile first (see the top of this script).")
    off = struct.unpack_from("<I", pe, 0x3C)[0]
    if pe[off:off + 4] != b"PE\0\0":
        sys.exit("PE signature not found.")
    nsec = struct.unpack_from("<H", pe, off + 6)[0]
    optsize = struct.unpack_from("<H", pe, off + 20)[0]
    opt = off + 24
    image_base = struct.unpack_from("<I", pe, opt + 28)[0]
    sec = opt + optsize
    out = []
    for i in range(nsec):
        s = sec + i * 40
        vsize, vaddr, rsize, raddr = struct.unpack_from("<IIII", pe, s + 8)
        flags = struct.unpack_from("<I", pe, s + 36)[0]
        out.append((vaddr, max(vsize, rsize), raddr, rsize, flags))
    return image_base, out


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    pe = open(sys.argv[1], "rb").read()
    base, secs = sections(pe)
    code = [s for s in secs if s[4] & 0x20] or secs  # IMAGE_SCN_CNT_CODE
    for name, hexpat in PATTERNS.items():
        pat = bytes.fromhex(hexpat)
        hits = []
        for vaddr, _, raddr, rsize, _ in code:
            # Xbox 360 basefiles are usually stored with raw offsets equal to virtual addresses.
            for start in {raddr, vaddr}:
                blob = pe[start:start + rsize]
                i = blob.find(pat)
                while i != -1:
                    if i % 4 == 0:
                        hits.append(base + vaddr + i)
                    i = blob.find(pat, i + 4)
        hits = sorted(set(hits))
        if not hits:
            print(f"# {name}: not found")
        else:
            extra = f"   # {len(hits)} matches, check by hand" if len(hits) > 1 else ""
            print(f"{name} = 0x{hits[0]:08X}{extra}")


if __name__ == "__main__":
    main()
