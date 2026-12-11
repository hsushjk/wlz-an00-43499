#include <sys/types.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <map>
#include <set>
#include <vector>

#include <sqlite.hpp>
#include <core.hpp>

#include "deny.hpp"

using namespace std;

// Shamiko-style whitelist hide engine.
//
// The classic denylist was removed from this fork. Root is now hidden from
// every app by default and exposed only to packages listed in the `allowlist`
// SQL table. The process matching / mount-revert / logcat machinery below is
// shared infrastructure inherited from the old deny engine and is kept intact:
// it is what makes hiding actually work (isolated processes, webview zygote,
// stacked mount umounts, etc.).

// Guards the allowlist caches below
static pthread_mutex_t data_lock = PTHREAD_MUTEX_INITIALIZER;

// True while whitelist hiding is active; the logcat/mount-revert thread only
// runs in this state.
atomic<bool> whitelist_mode = false;

// app_id -> allowed process names. An empty string means the whole package
// (all processes); a non-empty entry grants visibility only to that exact
// process name (am_proc_start / nice_name form, e.g. "com.pkg:remote").
static unique_ptr<map<int, set<string, StringCmp>>> whitelist_procs_;
#define whitelist_procs (*whitelist_procs_)
// Package names with any entry, used by scan_deny_apps() to prune uninstalled
// packages. Duplicated here because the DB is keyed by package, not by uid.
static unique_ptr<set<string, StringCmp>> whitelist_pkgs_;
#define whitelist_pkgs (*whitelist_pkgs_)
// app_ids with at least one entry, for a cheap early-out in the hot path.
static unique_ptr<set<int>> whitelist_ids_;
#define whitelist_ids (*whitelist_ids_)
// Raw uid rules. Package rules are resolved through the package manager; a uid
// rule is already an app id, so it also covers sharedUserId groups, cloned
// packages and processes whose package name cannot be resolved.
static unique_ptr<set<int>> whitelist_uids_;
#define whitelist_uids (*whitelist_uids_)

static int get_app_id(const string &pkg) {
    if (pkg == ISOLATED_MAGIC)
        return -1;
    if (pkg == WEBVIEW_ZYGOTE_MAGIC)
        return WEBVIEW_ZYGOTE_UID;
    return MagiskD::Get().get_app_id(pkg);
}

// (Re)load the allowlist from the DB into memory. Packages that are no longer
// installed (app id == 0) are skipped here and pruned by scan_deny_apps().
static bool load_whitelist() {
    default_new(whitelist_pkgs_);
    default_new(whitelist_ids_);
    default_new(whitelist_procs_);
    default_new(whitelist_uids_);
    whitelist_pkgs.clear();
    whitelist_ids.clear();
    whitelist_procs.clear();
    whitelist_uids.clear();
    bool ok = db_exec("SELECT package_name, process FROM allowlist", {},
                   [](StringSlice, const DbValues &values) {
        const char *pkg = values.get_text(0);
        if (!pkg) return;
        int id = get_app_id(pkg);
        if (id == 0) return;  // package uninstalled; stale entry
        const char *proc = values.get_text(1);
        whitelist_pkgs.emplace(pkg);
        whitelist_procs[id].emplace(proc ? proc : "");
        if (id > 0) whitelist_ids.emplace(id);
    });
    ok = db_exec("SELECT uid FROM allowlist_uid", {},
                 [](StringSlice, const DbValues &values) {
        int id = values.get_int(0);
        if (id > 0) whitelist_uids.emplace(id);
    }) && ok;
    return ok;
}

// Does this (uid, process) pair belong to the allowlist?
// - A whole-package entry (process == "") grants visibility to every process.
// - A process-specific entry grants it only to that exact process name.
// `process` is the am_proc_start / nice_name form (e.g. "com.pkg:remote") and
// is supplied by both the logcat engine and the Zygisk GetInfo path.
static bool whitelist_contains(int uid, string_view process) {
    mutex_guard lock(data_lock);
    if (!whitelist_pkgs_) load_whitelist();
    int app_id = to_app_id(uid);
    // A uid rule covers every process of that uid, so it short-circuits before
    // any process-name matching.
    if (whitelist_uids.find(app_id) != whitelist_uids.end()) return true;
    auto it = whitelist_procs.find(app_id);
    if (it == whitelist_procs.end()) return false;
    const auto &procs = it->second;
    if (procs.empty()) return false;
    // Whole-package rule wins regardless of which process this is.
    if (procs.find("") != procs.end()) return true;
    if (process.empty()) return false;
    return procs.find(string(process)) != procs.end();
}

// Uids below AID_APP_START are NOT uniformly harmless: that range mixes root,
// shell, webview zygote and OEM system-signed apps (e.g. Huawei iConnect,
// uid 5525). The old blanket `app_id < 10000` exemption let every one of them
// see root and obtain su. Only these identities stay exempt now; every other
// system uid is treated like a regular app and must be on the allowlist.
// Keep this purely numeric (no get_app_id / DB access) so it is safe to call
// from the logcat thread's forked children. The manager is handled separately:
// allowlist_contains_uid() checks it dynamically, and the hide engine covers
// it via whitelist_ids (enable_whitelist seeds the manager into the allowlist).
static bool is_exempt_sys_uid(int app_id) {
    if (app_id < AID_ROOT) return true;            // ISOLATED_MAGIC (-1)
    if (app_id == AID_ROOT) return true;           // root (0)
    if (app_id == AID_SHELL) return true;          // shell (2000), adb root
    if (app_id == WEBVIEW_ZYGOTE_UID) return true; // webview zygote (1053)
    return false;
}

// Native gate for the SU daemon: the allowlist is the single source of truth
// for "who may obtain root". App-side double writes are not sufficient -- su
// can be invoked directly (adb, libsu, third-party shells) without going
// through the manager, so the check has to live here.
//
// Exceptions:
//   - root/shell/webview/isolated (is_exempt_sys_uid) keep their historical su
//     access; they still need a row in `policies` to actually be granted.
//   - this fork's manager is always allowed, even before enable_whitelist()
//     had a chance to seed the DB row. Without this the App would lock itself
//     out of the very CLI that maintains the allowlist.
bool allowlist_contains_uid(int uid) {
    int app_id = to_app_id(uid);
    if (is_exempt_sys_uid(app_id)) return true;
    int mid = get_app_id(WHITELIST_MANAGER_PKG);
    if (mid > 0 && mid == app_id) return true;
    // su is uid-based and cannot tell processes apart, so ANY allowlist entry
    // for this uid (whole-package or process-specific) opens the su gate.
    // Visibility stays process-specific via whitelist_contains()/is_deny_target().
    mutex_guard lock(data_lock);
    if (!whitelist_pkgs_) load_whitelist();
    if (whitelist_uids.find(app_id) != whitelist_uids.end()) return true;
    return whitelist_ids.find(app_id) != whitelist_ids.end();
}

// Leave /proc fd opened as we're going to read from it repeatedly
static DIR *procfp;

template<class F>
static void crawl_procfs(const F &fn) {
    rewinddir(procfp);
    dirent *dp;
    int pid;
    while ((dp = readdir(procfp))) {
        pid = parse_int(dp->d_name);
        if (pid > 0 && !fn(pid))
            break;
    }
}

static bool str_eql(string_view a, string_view b) { return a == b; }
static bool str_starts_with(string_view a, string_view b) { return a.starts_with(b); }

template<bool str_op(string_view, string_view) = str_eql>
static bool proc_name_match(int pid, string_view name) {
    char buf[4019];
    sprintf(buf, "/proc/%d/cmdline", pid);
    if (auto fp = open_file(buf, "re")) {
        fgets(buf, sizeof(buf), fp.get());
        if (str_op(buf, name)) {
            return true;
        }
    }
    return false;
}

bool proc_context_match(int pid, string_view context) {
    char buf[PATH_MAX];
    char con[1024] = {0};

    sprintf(buf, "/proc/%d", pid);
    if (lgetfilecon(buf, byte_data{ con, sizeof(con) })) {
        return string_view(con).starts_with(context);
    }
    return false;
}

template<bool matcher(int, string_view) = &proc_name_match>
static void kill_process(const char *name, bool multi = false) {
    crawl_procfs([=](int pid) -> bool {
        if (matcher(pid, name)) {
            kill(pid, SIGKILL);
            LOGD("hide: kill PID=[%d] (%s)\n", pid, name);
            return multi;
        }
        return true;
    });
}

static bool validate(const char *pkg, const char *proc) {
    bool pkg_valid = false;
    bool proc_valid = true;

    if (str_eql(pkg, ISOLATED_MAGIC)) {
        pkg_valid = true;
        for (char c; (c = *proc); ++proc) {
            if (isalnum(c) || c == '_' || c == '.')
                continue;
            if (c == ':')
                break;
            proc_valid = false;
            break;
        }
    } else if (str_eql(pkg, WEBVIEW_ZYGOTE_MAGIC)) {
        pkg_valid = true;
        proc_valid = str_eql(proc, WEBVIEW_ZYGOTE_MAGIC);
    } else {
        for (char c; (c = *pkg); ++pkg) {
            if (isalnum(c) || c == '_')
                continue;
            if (c == '.') {
                pkg_valid = true;
                continue;
            }
            pkg_valid = false;
            break;
        }

        for (char c; (c = *proc); ++proc) {
            if (isalnum(c) || c == '_' || c == ':' || c == '.')
                continue;
            proc_valid = false;
            break;
        }
    }
    return pkg_valid && proc_valid;
}

// Rebuild the allowlist caches and prune entries for uninstalled packages.
// The historical name is kept because the cxx bridge (zygote restart) calls it.
void scan_deny_apps() {
    if (!whitelist_pkgs_)
        return;
    mutex_guard lock(data_lock);
    vector<string> stale;
    for (const auto &pkg : whitelist_pkgs) {
        if (get_app_id(pkg.data()) == 0)
            stale.push_back(pkg);
    }
    char sql[4096];
    for (const auto &pkg : stale) {
        ssprintf(sql, sizeof(sql), "DELETE FROM allowlist WHERE package_name='%s'", pkg.data());
        db_exec(sql);
    }
    if (!stale.empty())
        load_whitelist();
}

// ---------- Whitelist mode (Shamiko-style) ----------

bool whitelist_enabled() {
    return whitelist_mode;
}

bool hide_engine_active() {
    return whitelist_mode;
}

// Validate a process name: empty (whole package) or alnum/_/:/. characters,
// matching the am_proc_start / nice_name form.
static bool valid_process(const char *proc) {
    if (!proc || !*proc) return true;
    for (const char *c = proc; *c; ++c) {
        if (isalnum(static_cast<unsigned char>(*c)) || *c == '_' || *c == ':' || *c == '.')
            continue;
        return false;
    }
    return true;
}

static int whitelist_add(const char *pkg, const char *proc) {
    if (!validate(pkg, pkg) || !valid_process(proc))
        return DenyResponse::INVALID_PKG;
    const char *p = (proc && *proc) ? proc : "";
    {
        mutex_guard lock(data_lock);
        if (!whitelist_pkgs_) load_whitelist();
        int id = get_app_id(pkg);
        if (id > 0) {
            auto &procs = whitelist_procs[id];
            if (procs.find(p) != procs.end())
                return DenyResponse::ITEM_EXIST;
        }
    }
    char sql[4096];
    ssprintf(sql, sizeof(sql),
             "INSERT OR REPLACE INTO allowlist (package_name, process) VALUES('%s','%s')", pkg, p);
    if (!db_exec(sql)) return DenyResponse::ERROR;
    // Reload under lock so the caches reflect the composite key exactly.
    { mutex_guard lock(data_lock); load_whitelist(); }
    return DenyResponse::OK;
}

int whitelist_add(int client) {
    string pkg = read_string(client);
    string proc = read_string(client);
    return whitelist_add(pkg.data(), proc.data());
}

static int whitelist_rm(const char *pkg, const char *proc) {
    {
        mutex_guard lock(data_lock);
        if (!whitelist_pkgs_) load_whitelist();
        int id = get_app_id(pkg);
        if (id <= 0) return DenyResponse::ITEM_NOT_EXIST;
        auto it = whitelist_procs.find(id);
        if (it == whitelist_procs.end()) return DenyResponse::ITEM_NOT_EXIST;
        if (proc && *proc) {
            if (it->second.find(proc) == it->second.end())
                return DenyResponse::ITEM_NOT_EXIST;
        }
    }
    char sql[4096];
    if (proc && *proc)
        ssprintf(sql, sizeof(sql),
                 "DELETE FROM allowlist WHERE package_name='%s' AND process='%s'", pkg, proc);
    else
        ssprintf(sql, sizeof(sql),
                 "DELETE FROM allowlist WHERE package_name='%s'", pkg);
    if (!db_exec(sql)) return DenyResponse::ERROR;
    { mutex_guard lock(data_lock); load_whitelist(); }
    return DenyResponse::OK;
}

int whitelist_rm(int client) {
    string pkg = read_string(client);
    string proc = read_string(client);
    return whitelist_rm(pkg.data(), proc.data());
}

// ---------- Raw uid rules ----------

static int add_uid_rule(int uid) {
    int app_id = to_app_id(uid);
    if (app_id <= 0) return DenyResponse::ERROR;
    {
        mutex_guard lock(data_lock);
        if (!whitelist_uids_) load_whitelist();
        if (whitelist_uids.find(app_id) != whitelist_uids.end())
            return DenyResponse::ITEM_EXIST;
    }
    char sql[128];
    ssprintf(sql, sizeof(sql), "INSERT OR REPLACE INTO allowlist_uid (uid) VALUES(%d)", app_id);
    if (!db_exec(sql)) return DenyResponse::ERROR;
    { mutex_guard lock(data_lock); load_whitelist(); }
    return DenyResponse::OK;
}

int whitelist_add_uid(int client) {
    return add_uid_rule(read_int(client));
}

static int rm_uid_rule(int uid) {
    int app_id = to_app_id(uid);
    {
        mutex_guard lock(data_lock);
        if (!whitelist_uids_) load_whitelist();
        if (whitelist_uids.find(app_id) == whitelist_uids.end())
            return DenyResponse::ITEM_NOT_EXIST;
    }
    char sql[128];
    ssprintf(sql, sizeof(sql), "DELETE FROM allowlist_uid WHERE uid=%d", app_id);
    if (!db_exec(sql)) return DenyResponse::ERROR;
    { mutex_guard lock(data_lock); load_whitelist(); }
    return DenyResponse::OK;
}

int whitelist_rm_uid(int client) {
    return rm_uid_rule(read_int(client));
}

void whitelist_ls(int client) {
    // Whole-package rows print as bare `pkg` (keeps the App's listAllowed()
    // working); process-specific rows print as `pkg:process`; raw uid rules
    // print as `#uid`.
    write_int(client, static_cast<int>(DenyResponse::OK));
    db_exec("SELECT package_name, process FROM allowlist", {},
            [&](StringSlice, const DbValues &values) {
        const char *pkg = values.get_text(0);
        if (!pkg) return;
        string entry = pkg;
        const char *proc = values.get_text(1);
        if (proc && *proc) { entry += ":"; entry += proc; }
        write_int(client, static_cast<int>(entry.size()));
        xwrite(client, entry.data(), entry.size());
    });
    // Raw uid rules print as `#10283`: '#' cannot appear in a package name, so
    // the two row kinds never collide.
    db_exec("SELECT uid FROM allowlist_uid ORDER BY uid", {},
            [&](StringSlice, const DbValues &values) {
        int id = values.get_int(0);
        if (id <= 0) return;
        string entry = "#" + to_string(id);
        write_int(client, static_cast<int>(entry.size()));
        xwrite(client, entry.data(), entry.size());
    });
    write_int(client, 0);
    close(client);
}

int enable_whitelist() {
    if (!whitelist_mode) {
        {
            mutex_guard lock(data_lock);
            if (access("/proc/self/ns/mnt", F_OK) != 0) {
                LOGW("whitelist: kernel does not support mount namespace\n");
                return DenyResponse::NO_NS;
            }
            if (procfp == nullptr && (procfp = opendir("/proc")) == nullptr)
                return DenyResponse::ERROR;
            if (!load_whitelist())
                return DenyResponse::ERROR;

            LOGI("* Enable Whitelist mode (hide root from all but allowlist)\n");
            // Always allow this fork's manager so root detection / su still work.
            // Seeded inside the lock; whitelist_add can no longer be called here
            // because it takes data_lock itself (would deadlock).
            whitelist_pkgs.emplace(WHITELIST_MANAGER_PKG);
            int mid = get_app_id(WHITELIST_MANAGER_PKG);
            if (mid > 0) {
                whitelist_ids.emplace(mid);
                whitelist_procs[mid].emplace("");  // whole package
            }
            whitelist_mode = true;
        }
        // Persist the manager outside the lock (db_exec does not need data_lock).
        db_exec("INSERT OR REPLACE INTO allowlist (package_name, process) "
                "VALUES('" WHITELIST_MANAGER_PKG "','')");

        if (!MagiskD::Get().zygisk_enabled()) {
            if (new_daemon_thread(&logcat)) {
                whitelist_mode = false;
                return DenyResponse::ERROR;
            }
            // Some userspaces (e.g. Huawei/HarmonyOS) ship logd without an
            // `events` buffer, so the logcat thread above never sees
            // am_proc_start and never reverts anything. Start an independent
            // /proc polling engine that performs the same revert_unmount()
            // without relying on logcat events, Zygisk, or Xposed.
            start_hide_proc_poll();
        }
        // On Android Q+, kill blastula pool and all app zygotes so the new
        // hiding policy takes effect immediately.
        if (SDK_INT >= 29) {
            kill_process("usap32", true);
            kill_process("usap64", true);
            kill_process<&proc_context_match>("u:r:app_zygote:s0", true);
        }
    }
    db_exec("INSERT OR REPLACE INTO settings (key, value) VALUES('whitelist_mode', 1)");
    return DenyResponse::OK;
}

int disable_whitelist() {
    if (whitelist_mode.exchange(false))
        LOGI("* Disable Whitelist mode\n");
    db_exec("INSERT OR REPLACE INTO settings (key, value) VALUES('whitelist_mode', 0)");
    return DenyResponse::OK;
}

// Historical name kept for the cxx bridge / bootstage call site.
void initialize_denylist() {
    int wl = 0;
    db_exec("SELECT value FROM settings WHERE key='whitelist_mode'", {},
            [&](StringSlice, const DbValues &v) { wl = v.get_int(0); });
    if (wl != 0) enable_whitelist();
}

bool is_deny_target(int uid, string_view process) {
    // No hiding engine active -> never hide anything.
    if (!whitelist_mode)
        return false;

    int app_id = to_app_id(uid);

    // Tightened exemption: only root/shell/webview/isolated always see root.
    // OEM system-signed apps (e.g. Huawei iConnect, uid 5525) used to slip
    // through the old `app_id < 10000` blanket and keep all magisk mounts
    // visible; they are now subject to the allowlist like any normal app.
    if (is_exempt_sys_uid(app_id))
        return false;

    // Whitelist mode inverts the classic semantics: hide from everyone except
    // the allowlisted packages.
    return !whitelist_contains(uid, process);
}

void update_deny_flags(int uid, rust::Str process, uint32_t &flags) {
    if (is_deny_target(uid, { process.begin(), process.end() })) {
        flags |= +ZygiskStateFlags::ProcessOnDenyList;
    }
    if (whitelist_mode) {
        flags |= +ZygiskStateFlags::DenyListEnforced;
    }
}
