#!/usr/bin/env python3
"""Find functions that XenonRecomp cut off before the end of one of their jump tables, and print
`functions = [...]` entries for config/nfsc.toml that give them the right size.

Run after a recompile, from the repo root:
    python -I scripts/fix_switch_functions.py config/nfsc.toml config/nfsc_switch_tables.toml ppc/ppc_func_mapping.cpp

It reads the function starts from the generated mapping file and the jump tables from the switch table
file. For each table with a target past the end of its function, the function is extended up to the
first function start after its last target. Entries already in nfsc.toml are kept and merged.
Prints the new `functions` block to stdout.
"""
import bisect
import os
import re
import sys

# Functions not to resize, because XenonRecomp's analysis hangs on them at the larger size.
# 0x82B301F8: hand-written vector code in an .embsec section with four small jump tables spread over ~21 KB.
SKIP = {0x82B301F8}


def parse_switches(path):
    text = open(path).read()
    out = []
    for block in text.split("[[switch]]")[1:]:
        base = int(re.search(r"base\s*=\s*(0x[0-9A-Fa-f]+)", block).group(1), 16)
        labels = [int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]+", block.split("labels", 1)[1])]
        out.append((base, labels))
    return out


def parse_existing(path):
    text = open(path).read()
    m = re.search(r"^functions\s*=\s*\[(.*?)^\]", text, re.S | re.M)
    if not m:
        return {}
    return {int(a, 16): int(s, 16) for a, s in
            re.findall(r"address\s*=\s*(0x[0-9A-Fa-f]+)\s*,\s*size\s*=\s*(0x[0-9A-Fa-f]+)", m.group(1))}


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    toml_path, switch_path, mapping_path = sys.argv[1:]
    starts = sorted({int(a, 16) for a in re.findall(r"\{\s*(0x[0-9A-Fa-f]+),", open(mapping_path).read())})
    # Jump targets that the recompiler reported as outside their function, keyed by the function that holds
    # them. Read from the generated code, because overlapping functions make the start list ambiguous.
    reported = {}
    out_dir = os.path.dirname(mapping_path)
    for name in os.listdir(out_dir):
        if not name.startswith("ppc_recomp."):
            continue
        current = None
        for line in open(os.path.join(out_dir, name)):
            m = re.match(r"PPC_FUNC_IMPL\(__imp__sub_([0-9A-F]+)\)", line)
            if m:
                current = int(m.group(1), 16)
                continue
            m = re.search(r"// ERROR: 0x([0-9A-F]+)", line)
            if m and current is not None:
                reported.setdefault(current, set()).add(int(m.group(1), 16))
    existing = parse_existing(toml_path)
    fixes = dict(existing)
    below = []

    for base, labels in parse_switches(switch_path):
        i = bisect.bisect_right(starts, base) - 1
        if i < 0:
            continue
        fn = starts[i]
        # A function's end is the start of the next one, or its configured size if it has one.
        end = fn + fixes[fn] if fn in fixes else (starts[i + 1] if i + 1 < len(starts) else fn)
        if min(labels) < fn:
            below.append((base, fn, min(labels)))
        last = max(labels)
        if fn in SKIP or last < end:
            continue
        j = bisect.bisect_right(starts, last)
        new_end = starts[j] if j < len(starts) else last + 4
        fixes[fn] = max(fixes.get(fn, 0), new_end - fn)

    for fn, labels in reported.items():
        if fn in SKIP:
            continue
        last = max(labels)
        j = bisect.bisect_right(starts, last)
        new_end = starts[j] if j < len(starts) else last + 4
        if new_end - fn > fixes.get(fn, 0):
            fixes[fn] = new_end - fn

    # Merge entries that overlap, so no two configured functions claim the same code.
    merged = {}
    for a in sorted(fixes):
        end = a + fixes[a]
        if merged:
            last = max(merged)
            if a < last + merged[last]:
                merged[last] = max(last + merged[last], end) - last
                continue
        merged[a] = fixes[a]
    fixes = merged

    added = len(fixes) - len(existing)
    print(f"# {added} new function sizes, {len(fixes)} in total", file=sys.stderr)
    for base, fn, lo in below:
        print(f"# WARNING: switch at 0x{base:X} jumps to 0x{lo:X}, before its function start 0x{fn:X}", file=sys.stderr)
    print("functions = [")
    for a in sorted(fixes):
        print(f"    {{ address = 0x{a:08X}, size = 0x{fixes[a]:X} }},")
    print("]")


if __name__ == "__main__":
    main()
