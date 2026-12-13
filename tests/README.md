# Regression & property tests

This directory turns every bug this fork has fixed into an executable check, so
the fixes cannot silently regress. It runs on the host (no device required).

## Run

```powershell
py -3 -m pip install pytest hypothesis   # one time
py -3 -m pytest tests -v
```

Current status: **34 tests passing**, including Hypothesis property tests and
exhaustive proofs of the finite-domain invariants.

## What is covered

- `test_regressions.py` — one test per fixed bug (git-log driven index in the
  module docstring): adb discovery, mount source `magisk`, uid exemption,
  zygisk false positive, never-restart-zygote, uid picker, .gitignore newline,
  module count probe, relay quoting.
- `test_rust_invariants.py` — the native fixes: fail-open `get_app_no_list`,
  uid-drift rebind (REPLACE-before-DELETE), sulog (UTC date, filename parser,
  escaping, rotation, file-identity recheck), hot-install / worker-dir safety.
  Pure algorithms get a Python reference implementation checked with
  Hypothesis; fix structure is checked against the real Rust source.
- `test_invariants.py` — implicit invariants, each either PROVEN by exhaustive
  enumeration (`to_app_id` roundtrip, system-uid exemption, app_no range),
  checked by Hypothesis, or recorded as a COUNTEREXAMPLE with its precondition
  (e.g. module count `total - disabled >= 0` only holds when `.disable` files
  are one-per-module-dir).

**Nothing here modifies the device or runtime files.** Pure offline safety net.

## Slimming verification (2026-12-13)

45.4% of tracked files (2336) were removed — all build-unreferenced vendored
third-party *source-package extras* (selinux Python bindings/manpages/tests,
gettext `.po` files, lz4 programs/tests/docs, lsplt docs). See the root
README "代码裁剪" section for the exact list and the safety method.

After deletion all of these were re-verified green:
- `py -3 build.py cargo check` (Rust)
- `py -3 build.py native` (ndk-build C/C++ + Rust static libs, all 4 binaries)
- `py -3 build.py app` (Gradle/Kotlin)
- `py -3 -m pytest tests` (34 tests)

Safety tag `pre-slim-20261213` points at the pre-deletion tree. One caught
issue: `cxx-rs/gen/{cmd,build}` looked dead but Cargo resolves them as path
dependencies; they were restored from the tag (165 files, <0.8 MB).

## Adding a test for a new fix

1. Add a test with a `BUG(<commit>):` docstring naming the commit and mechanism.
2. Prefer testing the real artifact (import `wlz.py`, read the actual source).
3. For Rust logic, mirror the pure algorithm in Python and assert the fix's
   structural marker in the Rust source.
4. Run the full suite before and after any code change.
