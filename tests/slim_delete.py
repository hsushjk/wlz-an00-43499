# -*- coding: utf-8 -*-
"""Delete only build-unreferenced vendored third-party subtrees.

Safety: paths are matched against `git ls-files` (tracked files only), with an
explicit ALLOWLIST of directory prefixes taken from the build-dep audit. A DENY
guard re-checks that no deleted path is under a build-critical prefix.

Usage: python _slim_delete.py [--execute]
  (default = dry run)
"""
import os
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXECUTE = "--execute" in sys.argv

EXT = "frontend/native/src/external/"

# Exact directory prefixes that the audit proved are NOT referenced by any
# Android.mk / Cargo.toml / build.rs / build.gradle / build.py.
DELETE_PREFIXES = [
    # selinux: only libsepol/{src,cil/src,include} is built; everything else dead
    EXT + "selinux/python/",
    EXT + "selinux/policycoreutils/",
    EXT + "selinux/gui/",
    EXT + "selinux/libsemanage/",
    EXT + "selinux/checkpolicy/",
    EXT + "selinux/secilc/",
    EXT + "selinux/sandbox/",
    EXT + "selinux/mcstrans/",
    EXT + "selinux/restorecond/",
    EXT + "selinux/semodule-utils/",
    EXT + "selinux/scripts/",
    EXT + "selinux/dbus/",
    EXT + "selinux/.github/",
    EXT + "selinux/.circleci/",
    EXT + "selinux/libselinux/man/",
    EXT + "selinux/libselinux/src/",
    EXT + "selinux/libselinux/utils/",
    EXT + "selinux/libselinux/rust/",
    EXT + "selinux/libselinux/fuzzers/",
    EXT + "selinux/libsepol/man/",
    EXT + "selinux/libsepol/tests/",
    EXT + "selinux/libsepol/utils/",
    EXT + "selinux/libsepol/fuzz/",
    # lz4: only lz4/lib/ is built
    EXT + "lz4/programs/",
    EXT + "lz4/tests/",
    EXT + "lz4/doc/",
    EXT + "lz4/examples/",
    EXT + "lz4/contrib/",
    EXT + "lz4/build/",
    EXT + "lz4/ossfuzz/",
    EXT + "lz4/.github/",
    # xz: only linux/lib/xz + include built
    EXT + "xz-embedded/userspace/",
    # lsplt: only src/main/jni built
    EXT + "lsplt/docs/",
    EXT + "lsplt/test/",
    EXT + "lsplt/.github/",
    # cxx-rs: only src/macro/flags/gen-lib/tools built
    EXT + "cxx-rs/tests/",
    EXT + "cxx-rs/demo/",
    EXT + "cxx-rs/book/",
    EXT + "cxx-rs/third-party/",
    EXT + "cxx-rs/syntax/",
    EXT + "cxx-rs/.bcr/",
    EXT + "cxx-rs/.devcontainer/",
    EXT + "cxx-rs/.github/",
    EXT + "cxx-rs/.vscode/",
    EXT + "cxx-rs/gen/cmd/",
    EXT + "cxx-rs/gen/build/",
]

# Anything under these is FORBIDDEN to delete (build-critical).
DENY_PREFIXES = [
    EXT + "Android.mk/",  # directory-style only; exact file handled below
    EXT + "xz-embedded/linux/lib/xz/",
    EXT + "xz-embedded/linux/include/linux/",
    EXT + "xz_config/",
    EXT + "lz4/lib/",
    EXT + "lz4-sys/",
    EXT + "selinux/libsepol/src/",
    EXT + "selinux/libsepol/cil/src/",
    EXT + "selinux/libsepol/include/",
    EXT + "lsplt/lsplt/src/main/jni/",
    EXT + "system_properties/",
    EXT + "libcxx/include/",
    EXT + "libcxx/abi.cpp",
    EXT + "libcxx/Android.mk",
    EXT + "crt0/",
    EXT + "cxx-rs/src/",
    EXT + "cxx-rs/macro/",
    EXT + "cxx-rs/flags/",
    EXT + "cxx-rs/gen/lib/",
    EXT + "cxx-rs/tools/",
    EXT + "cxx-rs/Cargo.toml",
    EXT + "cxx-rs/Cargo.lock",
]

tracked = subprocess.check_output(
    ["git", "-C", REPO, "ls-files"], text=True, encoding="utf-8"
).splitlines()

to_delete = []
for path in tracked:
    p = path.replace("\\", "/")
    if any(p.startswith(d) for d in DELETE_PREFIXES):
        # DENY guard only matters for files selected for deletion.
        if any(p.startswith(d) for d in DENY_PREFIXES):
            raise SystemExit(f"DENY guard tripped: {p} is build-critical")
        to_delete.append(path)

# Also delete all tracked .po/.pot anywhere (pure gettext translations)
for path in tracked:
    p = path.replace("\\", "/")
    if p.endswith(".po") or p.endswith(".pot"):
        if path not in to_delete:
            to_delete.append(path)

print(f"Tracked files: {len(tracked)}")
print(f"To delete:     {len(to_delete)}  ({100*len(to_delete)/len(tracked):.1f}%)")

from collections import Counter
by_top = Counter()
for p in to_delete:
    parts = p.replace("\\", "/").split("/")
    key = "/".join(parts[:5]) if len(parts) >= 5 else p
    by_top[key] += 1
print("\nBy subtree:")
for k, v in by_top.most_common():
    print(f"  {v:5}  {k}")

if not EXECUTE:
    print("\n[DRY RUN] no files deleted. Re-run with --execute")
    sys.exit(0)

deleted = 0
for path in to_delete:
    full = os.path.join(REPO, path.replace("/", os.sep))
    if os.path.exists(full):
        os.remove(full)
        deleted += 1
print(f"\nDeleted {deleted} files")
