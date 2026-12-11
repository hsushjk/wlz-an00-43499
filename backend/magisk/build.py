#!/usr/bin/env python3
"""Build the zn_webui Magisk module zip from magisk/zn-webui/.

Usage:  python magisk/build.py [output.zip]
Default output: out/zn_webui-<version>.zip  (version read from module.prop)
"""
import os
import re
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "magisk" / "zn-webui"
OUT_DIR = ROOT / "out"


def module_version():
    prop = (SRC / "module.prop").read_text(encoding="utf-8")
    m = re.search(r"^version=(.+)$", prop, re.M)
    return m.group(1).strip() if m else "0"


def main():
    version = module_version()
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else OUT_DIR / f"zn_webui-{version}.zip"
    out.parent.mkdir(parents=True, exist_ok=True)

    required = [
        "module.prop", "service.sh", "exec.sh", "shim.js", "uninstall.sh",
        "META-INF/com/google/android/update-binary",
        "META-INF/com/google/android/updater-script",
    ]
    missing = [f for f in required if not (SRC / f).is_file()]
    if missing:
        print("missing files: " + ", ".join(missing), file=sys.stderr)
        return 1

    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for p in sorted(SRC.rglob("*")):
            if p.is_file():
                z.write(p, p.relative_to(SRC).as_posix())
    print(f"built {out} ({out.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
