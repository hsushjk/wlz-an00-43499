//! Structured, line-oriented su audit log.
//!
//! One `key=value` line per event, written by the daemon directly. The format is
//! deliberately grep/awk friendly so the log can be inspected from an adb shell
//! without a sqlite client:
//!
//! ```text
//! ts_ns=1765000000000000000 seq=1 type=root_execve version=1 retval=0 pid=... comm="sh" file="/system/bin/su" argv="..."
//! ```
//!
//! Values are escaped so a command containing quotes or newlines cannot break
//! the line structure. Rotation is per day and per size, and the retention
//! window is trimmed on every rotation so the directory cannot grow unbounded.

use crate::consts::LOG_DIR;
use base::warn;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{SystemTime, UNIX_EPOCH};

/// Matches the KernelSU default: three days, 10 MiB per file.
const RETENTION_DAYS: u64 = 3;
const MAX_FILE_SIZE: u64 = 10 * 1024 * 1024;

/// Distinguishes concurrent daemon writers (there should be exactly one, but
/// the seq makes a merged log still sortable if that ever changes).
static SEQ: AtomicU64 = AtomicU64::new(1);

struct Writer {
    day: String,
    index: u32,
    size: u64,
    file: File,
}

static WRITER: Mutex<Option<Writer>> = Mutex::new(None);

fn now_unix() -> (u64, u64) {
    let now = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default();
    (now.as_secs(), now.subsec_nanos() as u64)
}

/// `YYYY-MM-DD` in UTC.
///
/// UTC rather than local time on purpose: the log is diagnostic data that may be
/// read after the timezone changed, and a monotonic filename ordering matters
/// more here than matching what `date` prints on the device.
fn current_day(secs: u64) -> String {
    let days = (secs / 86400) as i64;
    // Howard Hinnant's civil_from_days.
    let z = days + 719_468;
    let era = if z >= 0 { z } else { z - 146_096 } / 146_097;
    let doe = (z - era * 146_097) as u64;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146_096) / 365;
    let y = yoe as i64 + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = if m <= 2 { y + 1 } else { y };
    format!("{y:04}-{m:02}-{d:02}")
}

fn log_dir() -> PathBuf {
    Path::new(LOG_DIR).to_path_buf()
}

fn log_path(day: &str, index: u32) -> PathBuf {
    let name = if index == 0 {
        format!("sulog-{day}.log")
    } else {
        format!("sulog-{day}-{index}.log")
    };
    log_dir().join(name)
}

/// Parse `sulog-YYYY-MM-DD[-N].log` back into `(day, index)`.
fn parse_log_name(path: &Path) -> Option<(String, u32)> {
    let name = path.file_name()?.to_str()?;
    let rest = name.strip_prefix("sulog-")?.strip_suffix(".log")?;
    // rest is either YYYY-MM-DD or YYYY-MM-DD-N
    let (day, index) = match rest.len() {
        10 => (rest.to_string(), 0u32),
        _ => {
            let (day, idx) = rest.rsplit_once('-')?;
            if day.len() != 10 {
                return None;
            }
            (day.to_string(), idx.parse().ok()?)
        }
    };
    if day.as_bytes().get(4) != Some(&b'-') || day.as_bytes().get(7) != Some(&b'-') {
        return None;
    }
    Some((day, index))
}

fn cleanup_expired_logs() {
    let Ok(entries) = fs::read_dir(log_dir()) else {
        return;
    };
    let cutoff = current_day(now_unix().0.saturating_sub(RETENTION_DAYS * 86400));
    for entry in entries.flatten() {
        let path = entry.path();
        let Some((day, _)) = parse_log_name(&path) else {
            continue;
        };
        // Zero-padded dates compare lexicographically.
        if day.as_str() < cutoff.as_str() {
            fs::remove_file(&path).ok();
        }
    }
}

fn open_for_day(day: &str) -> io::Result<(u32, u64, File)> {
    let mut highest = 0u32;
    let mut found = false;
    if let Ok(entries) = fs::read_dir(log_dir()) {
        for entry in entries.flatten() {
            let Some((d, index)) = parse_log_name(&entry.path()) else {
                continue;
            };
            if d == day {
                highest = highest.max(index);
                found = true;
            }
        }
    }

    let mut index = if found { highest } else { 0 };
    let mut path = log_path(day, index);
    let mut size = fs::metadata(&path).map_or(0, |m| m.len());
    // Roll over when the current file is already full, so a restart never
    // appends past the cap.
    if size >= MAX_FILE_SIZE && size > 0 {
        index += 1;
        path = log_path(day, index);
        size = fs::metadata(&path).map_or(0, |m| m.len());
    }

    fs::create_dir_all(log_dir())?;
    let file = OpenOptions::new().create(true).append(true).open(&path)?;
    Ok((index, size, file))
}

/// Escape a value so it survives as a single quoted field.
fn escape_field(value: &str, out: &mut String) {
    for ch in value.chars() {
        match ch {
            '\\' => out.push_str("\\\\"),
            '"' => out.push_str("\\\""),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            ch if ch.is_control() => {
                out.push_str(&format!("\\x{:02x}", ch as u32));
            }
            ch => out.push(ch),
        }
    }
}

/// Append one event line. Failures are logged and swallowed: an audit log must
/// never be able to break the su path it is recording.
pub fn log_event(
    event: &'static str,
    retval: i32,
    pid: i32,
    uid: i32,
    euid: i32,
    comm: &str,
    file: &str,
    argv: &str,
) {
    let (secs, nanos) = now_unix();
    let day = current_day(secs);

    let mut line = String::with_capacity(256);
    let seq = SEQ.fetch_add(1, Ordering::Relaxed);
    line.push_str(&format!(
        "ts_ns={} seq={} type={} version=1 retval={} pid={} uid={} euid={} comm=\"",
        secs * 1_000_000_000 + nanos,
        seq,
        event,
        retval,
        pid,
        uid,
        euid,
    ));
    escape_field(comm, &mut line);
    line.push_str("\" file=\"");
    escape_field(file, &mut line);
    line.push_str("\" argv=\"");
    escape_field(argv, &mut line);
    line.push_str("\"\n");

    let mut guard = match WRITER.lock() {
        Ok(g) => g,
        Err(poisoned) => poisoned.into_inner(),
    };

    let need_open = match guard.as_ref() {
        None => true,
        Some(w) => {
            w.day != day
                || w.size.saturating_add(line.len() as u64) > MAX_FILE_SIZE
                // The file may have been deleted or rotated away behind our
                // back (log cleanup, a fresh install, the user pruning
                // /data/adb). The fd then points at an unlinked inode and every
                // write is invisible forever, so verify the path still resolves
                // to the file we hold open.
                || !same_file(&w.file, &log_path(&w.day, w.index))
        }
    };

    if need_open {
        cleanup_expired_logs();
        match open_for_day(&day) {
            Ok((index, size, file)) => {
                *guard = Some(Writer {
                    day: day.clone(),
                    index,
                    size,
                    file,
                });
            }
            Err(e) => {
                warn!("sulog: cannot open log for {day}: {e}");
                return;
            }
        }
    }

    if let Some(w) = guard.as_mut() {
        match w.file.write_all(line.as_bytes()) {
            Ok(()) => w.size = w.size.saturating_add(line.len() as u64),
            Err(e) => warn!("sulog: write failed: {e}"),
        }
    }
}

/// True when `path` still names the file `open` refers to.
///
/// Compares (st_dev, st_ino): after the path is unlinked or replaced, the
/// numbers no longer match and the caller reopens instead of writing into a
/// file nobody can read.
fn same_file(open: &File, path: &Path) -> bool {
    let Ok(path_meta) = fs::metadata(path) else {
        return false;
    };
    let Ok(open_meta) = open.metadata() else {
        return false;
    };
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        path_meta.dev() == open_meta.dev() && path_meta.ino() == open_meta.ino()
    }
    #[cfg(not(unix))]
    {
        let _ = (path_meta, open_meta);
        true
    }
}

/// Convenience wrapper for the common `su` request shape.
pub fn log_su_request(
    retval: i32,
    pid: i32,
    uid: i32,
    euid: i32,
    comm: &str,
    argv: &[u8],
) {
    // argv arrives as NUL-separated bytes; render it the way a shell would.
    let mut joined = String::new();
    for part in argv.split(|b| *b == 0) {
        if part.is_empty() {
            continue;
        }
        if !joined.is_empty() {
            joined.push(' ');
        }
        joined.push_str(&String::from_utf8_lossy(part));
    }
    log_event(
        "root_execve",
        retval,
        pid,
        uid,
        euid,
        comm,
        "/system/bin/su",
        &joined,
    );
}

/// Read back the newest log lines, newest file first. Used by `magisk --sulog`.
pub fn tail(lines: usize) -> Vec<String> {
    let mut files: Vec<(String, u32, PathBuf)> = Vec::new();
    if let Ok(entries) = fs::read_dir(log_dir()) {
        for entry in entries.flatten() {
            let path = entry.path();
            if let Some((day, index)) = parse_log_name(&path) {
                files.push((day, index, path));
            }
        }
    }
    files.sort();
    let mut out = Vec::new();
    for (_, _, path) in files.iter().rev() {
        let Ok(content) = fs::read_to_string(path) else {
            continue;
        };
        for line in content.lines().rev() {
            if out.len() >= lines {
                return out;
            }
            out.push(line.to_string());
        }
    }
    out
}

/// Path shown by `--sulog --path`.
pub fn current_path() -> String {
    let day = current_day(now_unix().0);
    log_path(&day, 0).to_string_lossy().into_owned()
}
