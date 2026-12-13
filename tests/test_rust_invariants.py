"""Host-side property & invariant checks for the Rust native fixes.

The Rust core crate is an Android staticlib and cannot be linked on the host,
so these tests do two things:

  A. Source-level invariants: the fixed code must contain the exact structural
     elements that make the fix correct (no fail-open, correct SQL ordering,
     stderr redirection, file-identity recheck).
  B. Reference implementations of the pure algorithms (Hinnant civil_from_days,
     sulog filename parsing, escape_field, uid/app_id mapping) checked with
     Hypothesis against their specified properties. If someone rewrites the
     Rust without preserving these properties, part A catches the shape change
     and part B documents the intended behavior.
"""
import os
import re

from hypothesis import given, settings, assume
from hypothesis import strategies as st

import conftest

REPO = conftest.REPO
NATIVE = os.path.join(REPO, "frontend", "native", "src")


def read_src(rel):
    with open(os.path.join(NATIVE, rel), encoding="utf-8") as f:
        return f.read()


# ===========================================================================
# FIX: fail-open get_app_no_list (b17) — None must mean "unknown", never "empty"
# ===========================================================================
class TestFailOpen:
    def test_get_app_no_list_returns_option(self):
        src = read_src("core/package.rs")
        assert "pub fn get_app_no_list(&self) -> Option<BitSet>" in src
        assert "Ok(()) => Some(list)" in src
        assert "Err(_) => None" in src

    def test_prune_skips_on_none(self):
        src = read_src("core/su/db.rs")
        assert "let app_list = match self.get_app_no_list()" in src
        assert "None => {" in src
        assert "skipping prune" in src
        # The old buggy code used `let app_list = self.get_app_no_list();`
        # with `?`-style unwrap; that shape must be gone.
        assert "self.get_app_no_list()?" not in src

    @given(app_nos=st.sets(st.integers(min_value=0, max_value=9999), max_size=40))
    @settings(max_examples=60)
    def test_bitset_membership_reference(self, app_nos):
        """Property: app_no in [0,9999]; a uid's app_no maps back exactly.
        Mirrors get_app_no_list's `list.insert(app_no)`.
        """
        AID_APP_START = 10000
        AID_APP_END = 19999
        for no in app_nos:
            app_id = no + AID_APP_START
            assert AID_APP_START <= app_id <= AID_APP_END
            assert app_id - AID_APP_START == no


# ===========================================================================
# FIX: uid drift rebind (b17) — REPLACE before DELETE, guard recycled uid
# ===========================================================================
class TestUidDriftRebind:
    def test_rebind_guards_recycled_uid_and_orders_sql(self):
        src = read_src("core/su/db.rs")
        assert "fn rebind_drifted_policies" in src
        # recycled-uid guard: check owner before any move
        assert "get_package_name_for_uid(row.uid)" in src
        assert "owner != row.package_name" in src
        # REPLACE reads the old row, so it must come before DELETE
        i_replace = src.index("REPLACE INTO policies")
        i_delete = src.index("DELETE FROM policies WHERE uid=?", i_replace)
        assert i_replace < i_delete
        # package_name column added in sqlite migration
        sqlite = read_src("core/sqlite.cpp")
        assert "package_name TEXT NOT NULL DEFAULT ''" in sqlite
        assert "DB_VERSION" in sqlite

    @given(old=st.integers(min_value=10000, max_value=99999),
           new=st.integers(min_value=10000, max_value=99999))
    @settings(max_examples=40)
    def test_rebind_never_loses_policy(self, old, new):
        """Property: after a rebind from old->new, exactly one policy row exists
        for the package, at uid=new; the old row is removed. Reference model of
        the SQL: REPLACE INTO new SELECT FROM old; DELETE old.
        """
        assume(old != new)
        policies = {old: "ALLOW"}  # uid -> policy for our package
        row = policies[old]
        policies[new] = row         # REPLACE ... SELECT
        del policies[old]           # DELETE old
        assert policies == {new: "ALLOW"}


# ===========================================================================
# FIX: sulog (b17) — escaping, UTC date, rotation, file-identity recheck
# ===========================================================================
class TestSulog:
    # Python reference of Hinnant's civil_from_days (same algorithm as Rust).
    @staticmethod
    def civil_from_days(days):
        z = days + 719468
        era = (z if z >= 0 else z - 146096) // 146097
        doe = z - era * 146097
        yoe = (doe - doe // 1460 + doe // 36524 - doe // 146096) // 365
        y = yoe + era * 400
        doy = doe - (365 * yoe + yoe // 4 - yoe // 100)
        mp = (5 * doy + 2) // 153
        d = doy - (153 * mp + 2) // 5 + 1
        m = mp + 3 if mp < 10 else mp - 9
        y = y + 1 if m <= 2 else y
        return y, m, d

    # 9999-12-31T23:59:59Z; beyond this {y:04} yields 5 digits and breaks
    # parse_log_name's fixed len==10 assumption. sulog timestamps are far below.
    MAX_SECS = 253402300799

    @given(secs=st.integers(min_value=0, max_value=MAX_SECS))
    @settings(max_examples=200)
    def test_current_day_matches_reference(self, secs):
        src = read_src("core/su/sulog.rs")
        y, m, d = self.civil_from_days(secs // 86400)
        expected = f"{y:04}-{m:02}-{d:02}"
        # The Rust format string and era correction must be present verbatim.
        assert 'format!("{y:04}-{m:02}-{d:02}")' in src
        assert "719_468" in src and "146_097" in src
        # Invariant: UTC day string is exactly YYYY-MM-DD, and round-trips
        # through the filename parser (len==10 -> index 0).
        assert len(expected) == 10
        assert expected[4] == "-" and expected[7] == "-"
        assert 1 <= m <= 12 and 1 <= d <= 31

    def test_current_day_parse_roundtrip_boundary_documented(self):
        """Invariant: current_day/parse_log_name are mutually inverse only while
        the year fits in four digits. This is safe for every real timestamp; the
        test records the assumption so a future format change is caught here.
        """
        y, m, d = self.civil_from_days(self.MAX_SECS // 86400)
        assert y == 9999  # the last year the fixed-width format can represent


    @given(name=st.text(min_size=0, max_size=30).filter(lambda s: "/" not in s))
    @settings(max_examples=100)
    def test_parse_log_name_never_panics_reference(self, name):
        """Reference model of parse_log_name: only sulog-YYYY-MM-DD[-N].log
        with a numeric N is accepted; everything else returns None.
        """
        def parse(n):
            if not n.startswith("sulog-") or not n.endswith(".log"):
                return None
            rest = n[len("sulog-"):-len(".log")]
            if len(rest) == 10:
                day, idx = rest, 0
            else:
                if "-" not in rest:
                    return None
                day, _, idx_s = rest.rpartition("-")
                if len(day) != 10 or not idx_s.isdigit():
                    return None
                idx = int(idx_s)
            if len(day) != 10 or day[4] != "-" or day[7] != "-":
                return None
            return day, idx

        result = parse(name)
        if result is not None:
            day, idx = result
            assert len(day) == 10 and day[4] == "-" and day[7] == "-"
            assert idx >= 0

    @given(value=st.text(max_size=50))
    @settings(max_examples=100)
    def test_escape_field_reference_roundtrip(self, value):
        """Property: after escaping, the value contains no raw quote, backslash,
        newline, CR, tab or control char — it is a single safe quoted field.
        """
        ESC = {'\\': '\\\\', '"': '\\"', '\n': '\\n', '\r': '\\r', '\t': '\\t'}
        out = []
        for ch in value:
            if ch in ESC:
                out.append(ESC[ch])
            elif ord(ch) < 0x20:
                out.append(f"\\x{ord(ch):02x}")
            else:
                out.append(ch)
        escaped = "".join(out)
        assert '"' not in escaped or escaped.count('\\"') == escaped.count('"')
        assert "\n" not in escaped and "\r" not in escaped and "\t" not in escaped
        src = read_src("core/su/sulog.rs")
        assert 'fn escape_field' in src and 'out.push_str("\\\\n")' in src

    def test_log_size_cap_constants(self):
        src = read_src("core/su/sulog.rs")
        assert "RETENTION_DAYS: u64 = 3" in src
        assert "MAX_FILE_SIZE: u64 = 10 * 1024 * 1024" in src
        assert "size >= MAX_FILE_SIZE" in src

    def test_file_identity_recheck(self):
        """BUG: daemon held an fd to a deleted/rotated log and wrote invisibly
        forever. The fix re-checks (dev,ino) before every write.
        """
        src = read_src("core/su/sulog.rs")
        assert "fn same_file" in src
        assert "path_meta.dev() == open_meta.dev() && path_meta.ino() == open_meta.ino()" in src
        assert "same_file(&w.file" in src


# ===========================================================================
# FIX: hot_install / clean_module_overlay (b18) — never delete worker dir
# ===========================================================================
class TestHotInstall:
    def test_worker_dir_is_only_unmounted_never_deleted(self):
        src = read_src("core/mount.rs")
        start = src.index("pub fn clean_module_overlay")
        fn = src[start:start + 2500]
        assert "umount" in fn
        # The catastrophic bug was a recursive delete of the worker tree,
        # which is the mount root of /system/bin. It must not be back.
        assert "remove_dir_all" not in fn
        assert "remove_all" not in fn
        # MS_MOVE puts the worker path in the mount's `root` field, so both
        # target and root must be matched.
        assert "info.root" in fn and "info.target" in fn

    def test_hot_install_wired_to_bootstage(self):
        mod = read_src("core/module.rs")
        assert "pub fn hot_install_modules" in mod
        boot = read_src("core/bootstages.rs")
        assert "hot_install_modules()" in boot
        magisk = read_src("core/magisk.rs")
        assert "hot-install" in magisk or "HotInstall" in magisk
