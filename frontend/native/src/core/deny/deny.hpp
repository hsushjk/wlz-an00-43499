#pragma once

#include <string_view>

#define ISOLATED_MAGIC "isolated"
#define WEBVIEW_ZYGOTE_MAGIC "webview_zygote"
#define WEBVIEW_ZYGOTE_UID 1053

// Request codes sent from the `magisk --whitelist` CLI to the daemon.
//
// NOTE: These names/values are kept for ABI compatibility with the existing
// cxx bridge and the internal `RequestCode::DENYLIST` dispatch. The user-facing
// denylist was removed; the engine now only implements Shamiko-style whitelist
// mode (root hidden from every app by default, exposed only to allowlisted apps).
namespace DenyRequest {
enum : int {
    WHITE_ENABLE,
    WHITE_DISABLE,
    WHITE_ADD,
    WHITE_REMOVE,
    WHITE_LIST,
    WHITE_STATUS,
    WHITE_UID_ADD,
    WHITE_UID_REMOVE,

    END
};
}

// Package name of this fork's manager. It is always allowed to see root so
// that the app can still detect the daemon and issue su requests.
#define WHITELIST_MANAGER_PKG "com.hw.m43499"

namespace DenyResponse {
enum : int {
    OK,
    ENFORCED,
    NOT_ENFORCED,
    ITEM_EXIST,
    ITEM_NOT_EXIST,
    INVALID_PKG,
    NO_NS,
    ERROR,

    END
};
}

// Whitelist mode (Shamiko-style) entries. The old denylist CLI entries were
// removed; these are the only configuration operations the daemon accepts now.
int enable_whitelist();
int disable_whitelist();
int whitelist_add(int client);
int whitelist_rm(int client);
// Raw uid rules: read one int (the uid) from the client socket. A uid rule
// allows every process of every package running under that uid.
int whitelist_add_uid(int client);
int whitelist_rm_uid(int client);
void whitelist_ls(int client);
// Protocol: whitelist_add/whitelist_rm read two strings from the client socket:
//   (package, process). An empty process means the whole package.
// whitelist_ls writes pairs of strings (package, process) until an empty
// package terminates the list.
bool whitelist_enabled();
// Rebuild the allowlist caches and prune uninstalled packages. Called on
// zygote restart so removed/reinstalled apps self-heal. (Historical name kept
// for the cxx bridge.)
void scan_deny_apps();
// True while the whitelist hide engine is active; the logcat/mount-revert
// thread runs only in this state.
bool hide_engine_active();

bool proc_context_match(int pid, std::string_view context);
void *logcat(void *arg);
extern bool logcat_exit;
// /proc polling fallback: needed on devices with no logcat events buffer,
// where am_proc_start (tag 30014) is never delivered and the logcat-driven
// revert path never fires. Needs neither Zygisk nor an Xposed framework.
void start_hide_proc_poll();
