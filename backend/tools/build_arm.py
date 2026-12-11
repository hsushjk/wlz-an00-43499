#!/usr/bin/env python3
"""Build one helper from device/src with the Android NDK.

    python tools/build_arm.py tracer.c tracer.exe
    python tools/build_arm.py libub_exec.c libub_exec.so -shared

Options:
    -shared   build a shared object (-fPIC, no -static)
    -nosys    add -DNOTOOLS, for code that calls syscalls directly

The NDK is taken from $ANDROID_NDK_HOME, $ANDROID_NDK, $ANDROID_HOME/ndk/*, or
a clang named aarch64-linux-android21-clang on PATH.
"""

import glob
import os
import subprocess
import sys

BACKEND = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))  # <root>/backend
SRC = os.path.join(BACKEND, "device", "src")
OUT = os.path.join(BACKEND, "build")


def find_clang():
    host = "windows-x86_64" if os.name == "nt" else "linux-x86_64"
    names = ["aarch64-linux-android21-clang.cmd", "aarch64-linux-android21-clang"]
    roots = []

    ndk = os.environ.get("ANDROID_NDK_HOME") or os.environ.get("ANDROID_NDK")
    if ndk:
        roots.append(ndk)
    sdk = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT")
    if sdk:
        roots.extend(sorted(glob.glob(os.path.join(sdk, "ndk", "*")), reverse=True))
        roots.append(os.path.join(sdk, "ndk-bundle"))
    for root in roots:
        for name in names:
            candidate = os.path.join(
                root, "toolchains", "llvm", "prebuilt", host, "bin", name
            )
            if os.path.isfile(candidate):
                return candidate
    for name in names:
        for folder in os.environ.get("PATH", "").split(os.pathsep):
            candidate = os.path.join(folder, name)
            if os.path.isfile(candidate):
                return candidate
    return ""


def main():
    args = sys.argv[1:]
    if len(args) < 2:
        print(__doc__)
        return 2
    cc = find_clang()
    if not cc:
        print("[-] NDK not found; set ANDROID_NDK_HOME")
        return 1
    src, out = args[0], args[1]
    os.makedirs(OUT, exist_ok=True)
    cmd = [cc, "-O2", "-Wall", "-o", os.path.join(OUT, out),
           os.path.join(SRC, src)]
    if "-shared" in args:
        cmd[1:1] = ["-shared", "-fPIC"]
    else:
        cmd.insert(1, "-static")
    if "-nosys" in args:
        cmd.append("-DNOTOOLS")
    print(" ".join(cmd))
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode:
        print(p.stderr[-2000:])
    return p.returncode


if __name__ == "__main__":
    sys.exit(main())