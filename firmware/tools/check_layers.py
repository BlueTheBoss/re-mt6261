#!/usr/bin/env python3
"""Enforce the firmware layer boundaries (Phase A).

Layer rules, lowest to highest:

    boot/     reset, linker scripts, image packaging      -> may include nothing upward
    hal/      SoC registers + device drivers              -> hal/ only
    services/ services on top of drivers (log, renderer)  -> hal/ + services/
    apps/     UI modules on top of services               -> hal/ + services/ + apps/
    main.c    composition root                            -> anything (temporary)

One documented exception exists: every layer may include "services/log.h"
because logging is a cross-cutting leaf that drivers need. It is the only
services header a HAL file is allowed to reach for.

Run from the firmware directory:  python3 tools/check_layers.py .
"""

import re
import sys
from pathlib import Path

LAYERS = ("boot", "hal", "services", "apps")
ALLOWED = {
    "boot": set(),
    "hal": {"hal"},
    "services": {"hal", "services"},
    "apps": {"hal", "services", "apps"},
}
ROOT = "root"
CROSS_CUTTING = "services/log.h"

INCLUDE_RE = re.compile(r'^\s*#\s*include\s+"([^"]+)"', re.MULTILINE)


def layer_of(path: Path) -> str:
    parts = path.parts
    if len(parts) > 1 and parts[0] in LAYERS:
        return parts[0]
    return ROOT


def classify(inc: str):
    """Return the layer a quoted include belongs to, or None if unknown."""
    parts = Path(inc).parts
    if len(parts) > 1 and parts[0] in LAYERS:
        return parts[0]
    return None


def main() -> int:
    root = Path(sys.argv[1] if len(sys.argv) > 1 else ".")
    files = [p for p in sorted(root.rglob("*.[chS]")) if "build" not in p.parts]
    if not files:
        print(f"check_layers: no sources under {root}", file=sys.stderr)
        return 1

    violations = []
    checked = 0
    for path in files:
        rel = path.relative_to(root)
        layer = layer_of(rel)
        if layer == ROOT:
            continue  # composition root is allowed to know every layer
        checked += 1
        text = path.read_text(errors="replace")
        for inc in INCLUDE_RE.findall(text):
            if inc.startswith("../") or inc.startswith("/"):
                violations.append(f"{rel}: relative/absolute include not allowed: {inc}")
                continue
            target = classify(inc)
            if target is None:
                continue  # plain/system header, e.g. <stdint.h>
            if inc == CROSS_CUTTING:
                continue
            if target in ALLOWED[layer]:
                continue
            violations.append(f"{rel}: {layer}/ must not include {inc}")

    if violations:
        print("check_layers: layer boundary violations:", file=sys.stderr)
        for v in violations:
            print(f"  {v}", file=sys.stderr)
        return 1

    print(f"layers OK ({checked} files, {len(files) - checked} root)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
