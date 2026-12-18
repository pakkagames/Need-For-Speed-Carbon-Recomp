#!/usr/bin/env python3
"""List the Xbox 360 system functions the recompiled game imports, grouped by area, as Markdown.

Usage (after a recompile):  python -I scripts/list_imports.py ppc/ppc_recomp_shared.h > docs/imports.md
"""
import collections
import re
import sys

GROUPS = [
    ("Threads, sync and timing", r"^(Ke|Ki|Ex(Create|Terminate)Thread|NtWaitFor|NtCreate(Event|Semaphore|Mutant|Timer)|NtSet(Event|Timer)|NtClear|NtRelease|NtPulse|NtCancelTimer|NtResumeThread|NtSuspendThread|NtYield|NtDelay|NtQueryPerformance|RtlEnterCritical|RtlLeaveCritical|RtlInitializeCritical|RtlTryEnter|KfAcquire|KfRelease|KfLower|KfRaise|ObReference|ObDereference|ObLookup|NtDuplicate|NtClose|NtSignal)"),
    ("Memory", r"^(Mm|NtAllocate|NtFree|NtQueryVirtual|NtProtect|ExAllocate|ExFree|RtlFill|RtlCompare|RtlMove|RtlZero|XexGetProcedure|XexGetModule|XexCheck|XexLoad|XexUnload)"),
    ("Files and I/O", r"^(Nt(Create|Open|Read|Write|Query|Set)(File|Directory|Volume|Information|FullAttributes|Ea)|NtDeviceIoControl|NtFlush|NtQueryDirectoryFile|Io|Fsc|ObCreateSymbolicLink|ObDeleteSymbolicLink|Stfs)"),
    ("Graphics (Xenos GPU)", r"^Vd"),
    ("Audio", r"^(XAudio|XMA)"),
    ("Input", r"^(XamInput|XInput)"),
    ("Profiles, saves and content", r"^(XamUser|XamContent|XamProfile|XamShowSigninUI|XamShow|XamReadTile|XamGetPrivilege|XamUserCheck)"),
    ("Xbox Live and networking", r"^(Xam(Session|Party|Voice|Friends|Online)|XNet|Net|NetDll|XamLive|XLive)"),
    ("System settings, messages and notifications", r"^(Xam|XGet|XMsg|XNotify|XCustom)"),
    ("Runtime library and strings", r"^(Rtl|_|sprintf|vsprintf|_snprintf|strn|wcs)"),
    ("Kernel misc and debugging", r"^(Hal|Ex|Xe|Dbg|KeBugCheck|Kd|Nt|Ob|Xex)"),
]


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    names = sorted(set(re.findall(r"__imp__([A-Za-z0-9_]+)", open(sys.argv[1]).read())))
    buckets = collections.OrderedDict((g, []) for g, _ in GROUPS)
    buckets["Uncategorized"] = []
    for n in names:
        for g, pat in GROUPS:
            if re.search(pat, n):
                buckets[g].append(n)
                break
        else:
            buckets["Uncategorized"].append(n)

    out = [
        "# System imports the game calls",
        "",
        f"`default.xex` (USA) imports **{len(names)}** functions from the Xbox 360 kernel (`xboxkrnl.exe`) and the "
        "system library (`xam.xex`). The recompiled code calls each one as `__imp__<name>`, and each needs a Windows "
        "implementation in the runtime. For now every one is a stub that logs its name the first time it's called "
        "(see `runtime/`).",
        "",
        "Regenerate after a recompile with `python -I scripts/list_imports.py ppc/ppc_recomp_shared.h > docs/imports.md`.",
        "",
        "| Area | Count |",
        "|---|---|",
    ]
    out += [f"| {g} | {len(l)} |" for g, l in buckets.items() if l]
    out.append("")
    for g, l in buckets.items():
        if l:
            out += [f"## {g} ({len(l)})", "", ", ".join(f"`{n}`" for n in l), ""]
    print("\n".join(out))


if __name__ == "__main__":
    main()
