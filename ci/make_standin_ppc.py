#!/usr/bin/env python3
"""Write a stand-in ppc/ folder so CI can build the runtime without the game.

The real ppc/ is generated from the user's default.xex and is never committed. For CI, this writes a
tiny substitute with the same shape: ppc_config.h, ppc_recomp_shared.h declaring the same system
imports the real game uses (read from docs/imports.md), one dummy function written the way
XenonRecomp writes functions (weak alias to an __imp__ implementation), and an empty function table.
The resulting executable builds and links on every platform, but it only prints an error when run.

Usage: python -I ci/make_standin_ppc.py docs/imports.md ppc
"""
import os
import re
import sys


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    imports = sorted(set(re.findall(r"`([A-Za-z_][A-Za-z0-9_]*)`", open(sys.argv[1]).read())))
    imports = [n for n in imports if not n.endswith(".md") and n not in ("default", "xboxkrnl", "xam")]
    out = sys.argv[2]
    # Game functions runtime/kernel/probes.cpp wraps; the stand-in must define them too.
    probes = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "runtime", "kernel", "probes.cpp")
    PROBED = ["sub_" + a for a in re.findall(r"^\s*X\(([0-9A-F]{8})\)", open(probes).read(), re.M)]
    os.makedirs(out, exist_ok=True)
    # XenonRecomp copies ppc_context.h next to its output; CMake also finds it in XenonUtils.

    with open(os.path.join(out, "ppc_config.h"), "w") as f:
        f.write("""#pragma once
#ifndef PPC_CONFIG_H_INCLUDED
#define PPC_CONFIG_H_INCLUDED
// CI stand-in: same layout as the real game's, no game code.
#define PPC_IMAGE_BASE 0x82000000ull
#define PPC_IMAGE_SIZE 0x10D0000ull
#define PPC_CODE_BASE 0x82110000ull
#define PPC_CODE_SIZE 0xA25C64ull
#endif
""")

    with open(os.path.join(out, "ppc_recomp_shared.h"), "w") as f:
        f.write('#pragma once\n\n#include "ppc_config.h"\n#include "ppc_context.h"\n\n')
        f.write("PPC_EXTERN_FUNC(sub_82110000);\n")
        for name in PROBED:
            f.write(f"PPC_EXTERN_FUNC({name});\n")
        for n in imports:
            f.write(f"PPC_EXTERN_FUNC(__imp__{n});\n")

    with open(os.path.join(out, "ppc_recomp.0.cpp"), "w") as f:
        f.write("""#include "ppc_recomp_shared.h"

// CI stand-in for a recompiled function, in the form XenonRecomp emits.
__attribute__((alias("__imp__sub_82110000"))) PPC_WEAK_FUNC(sub_82110000);
PPC_FUNC_IMPL(__imp__sub_82110000) {
	PPC_FUNC_PROLOGUE();
	// Uses the C library functions the real game code needs (runtime/compat.cpp fills gaps on Windows).
	ctx.f1.f64 = double(roundevenf(float(ctx.f1.f64)));
	ctx.r3.u64 = 0;
}
""")

        # Functions runtime/kernel/probes.cpp wraps must exist too.
        for name in PROBED:
            f.write(f"""
__attribute__((alias("__imp__{name}"))) PPC_WEAK_FUNC({name});
PPC_FUNC_IMPL(__imp__{name}) {{
	PPC_FUNC_PROLOGUE();
}}
""")

    with open(os.path.join(out, "ppc_func_mapping.cpp"), "w") as f:
        f.write("""#include "ppc_recomp_shared.h"

PPCFuncMapping PPCFuncMappings[] = {
	{ 0x82110000, sub_82110000 },
	{ 0, nullptr }
};
""")
    print(f"stand-in ppc/ written to {out} ({len(imports)} imports declared)")


if __name__ == "__main__":
    main()
