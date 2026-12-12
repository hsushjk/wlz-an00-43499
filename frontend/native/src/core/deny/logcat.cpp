#include <unistd.h>
#include <android/log.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/mount.h>
#include <ctime>
#include <dirent.h>
#include <atomic>
#include <string>
#include <map>

#include <core.hpp>

#include "deny.hpp"

using namespace std;

struct logger_entry {
    uint16_t len;      /* length of the payload */
    uint16_t hdr_size; /* sizeof(struct logger_entry) */
    int32_t pid;       /* generating process's pid */
    uint32_t tid;      /* generating process's tid */
    uint32_t sec;      /* seconds since Epoch */
    uint32_t nsec;     /* nanoseconds */
    uint32_t lid;      /* log id of the payload, bottom 4 bits currently */
    uint32_t uid;      /* generating process's uid */
};

#define LOGGER_ENTRY_MAX_LEN (5 * 1024)
struct log_msg {
    union [[gnu::aligned(4)]] {
        unsigned char buf[LOGGER_ENTRY_MAX_LEN + 1];
        struct logger_entry entry;
    };
};

struct AndroidLogEntry {
    time_t tv_sec;
    long tv_nsec;
    android_LogPriority priority;
    int32_t uid;
    int32_t pid;
    int32_t tid;
    const char *tag;
    size_t tagLen;
    size_t messageLen;
    const char *message;
};

struct [[gnu::packed]] android_event_header_t {
    int32_t tag;    // Little Endian Order
};

struct [[gnu::packed]] android_event_int_t {
    int8_t type;    // EVENT_TYPE_INT
    int32_t data;   // Little Endian Order
};

struct [[gnu::packed]] android_event_string_t {
    int8_t type;    // EVENT_TYPE_STRING;
    int32_t length; // Little Endian Order
    char data[];
};

struct [[gnu::packed]] android_event_list_t {
    int8_t type;    // EVENT_TYPE_LIST
    int8_t element_count;
} ;

// 30014 am_proc_start (User|1|5),(PID|1|5),(UID|1|5),(Process Name|3),(Type|3),(Component|3)
struct [[gnu::packed]] android_event_am_proc_start {
    android_event_header_t tag;
    android_event_list_t list;
    android_event_int_t user;
    android_event_int_t pid;
    android_event_int_t uid;
    android_event_string_t process_name;
//  android_event_string_t type;
//  android_event_string_t component;
};

// 3040 boot_progress_ams_ready (time|2|3)

extern "C" {

[[gnu::weak]] struct logger_list *android_logger_list_alloc(int mode, unsigned int tail, pid_t pid);
[[gnu::weak]] void android_logger_list_free(struct logger_list *list);
[[gnu::weak]] int android_logger_list_read(struct logger_list *list, struct log_msg *log_msg);
[[gnu::weak]] struct logger *android_logger_open(struct logger_list *list, log_id_t id);
[[gnu::weak]] int android_log_processLogBuffer(struct logger_entry *buf, AndroidLogEntry *entry);

}

// zygote pid -> mnt ns
static map<int, struct stat> zygote_map;
bool logcat_exit;

static int read_ns(const int pid, struct stat *st) {
    char path[32];
    sprintf(path, "/proc/%d/ns/mnt", pid);
    return stat(path, st);
}

static int parse_ppid(int pid) {
    char path[32];
    int ppid;
    sprintf(path, "/proc/%d/stat", pid);
    auto stat = open_file(path, "re");
    if (!stat) return -1;
    // PID COMM STATE PPID .....
    fscanf(stat.get(), "%*d %*s %*c %d", &ppid);
    return ppid;
}

static void check_zygote() {
    zygote_map.clear();
    int proc = open("/proc", O_RDONLY | O_CLOEXEC);
    auto proc_dir = xopen_dir(proc);
    if (!proc_dir) return;
    struct stat st{};
    for (dirent *entry; (entry = readdir(proc_dir.get()));) {
        int pid = parse_int(entry->d_name);
        if (pid <= 0) continue;
        if (fstatat(proc, entry->d_name, &st, 0)) continue;
        if (st.st_uid != 0) continue;
        if (proc_context_match(pid, "u:r:zygote:s0") && parse_ppid(pid) == 1) {
            if (read_ns(pid, &st) == 0) {
                LOGI("logcat: zygote PID=[%d]\n", pid);
                zygote_map[pid] = st;
            }
        }
    }
}

static void process_main_buffer(struct log_msg *msg) {
    AndroidLogEntry entry{};
    if (android_log_processLogBuffer(&msg->entry, &entry) < 0) return;
    entry.tagLen--;
    auto tag = string_view(entry.tag, entry.tagLen);
    auto revert = [](int pid, const char *name, int uid) {
        kill(pid, SIGSTOP);
        if (fork_dont_care() == 0) {
            LOGI("logcat: revert [%s] PID=[%d] UID=[%d]\n", name, pid, uid);
            revert_unmount(pid);
            kill(pid, SIGCONT);
            _exit(0);
        }
    };

    // Unlike app zygote, webview zygote UID is fixed. This means we don't have to
    // handle edge cases where apps print logs themselves and lead us into a honeycomb
    if (tag == "WebViewZygoteInit") {
        int pid = msg->entry.pid;
        if (entry.uid != WEBVIEW_ZYGOTE_UID || entry.message[0] != 'S') {
            return;
        }

        if (is_deny_target(WEBVIEW_ZYGOTE_UID, WEBVIEW_ZYGOTE_MAGIC)) {
            revert(pid, WEBVIEW_ZYGOTE_MAGIC, WEBVIEW_ZYGOTE_UID);
        } else {
            LOGD("logcat: skip [%s] PID=[%d] UID=[%d]\n",
                 WEBVIEW_ZYGOTE_MAGIC, pid, WEBVIEW_ZYGOTE_UID);
        }
        return;
    }

    static bool ready = false;
    if (tag == "AppZygote") {
        if (entry.uid != 1000) return;
        if (entry.message[0] == 'S') {
            ready = true;
        } else {
            ready = false;
        }
        return;
    }

    if (!ready || tag != "AppZygoteInit") return;
    if (!proc_context_match(msg->entry.pid, "u:r:app_zygote:s0")) return;
    ready = false;

    char cmdline[1024];
    sprintf(cmdline, "/proc/%d/cmdline", msg->entry.pid);
    if (auto f = open_file(cmdline, "re")) {
        fgets(cmdline, sizeof(cmdline), f.get());
    } else {
        return;
    }

    if (is_deny_target(entry.uid, cmdline)) {
        int pid = msg->entry.pid;
        revert(pid, cmdline, entry.uid);
    } else {
        LOGD("logcat: skip [%s] PID=[%d] UID=[%d]\n", cmdline, msg->entry.pid, entry.uid);
    }
}

static void process_events_buffer(struct log_msg *msg) {
    if (msg->entry.uid != 1000) return;
    auto event_data = &msg->buf[msg->entry.hdr_size];
    auto event_header = reinterpret_cast<const android_event_header_t *>(event_data);
    if (event_header->tag == 30014) {
        auto am_proc_start = reinterpret_cast<const android_event_am_proc_start *>(event_data);
        auto proc = string_view(am_proc_start->process_name.data,
                                am_proc_start->process_name.length);
        if (is_deny_target(am_proc_start->uid.data, proc)) {
            int pid = am_proc_start->pid.data;
            if (fork_dont_care() == 0) {
                int ppid = parse_ppid(pid);
                auto it = zygote_map.find(ppid);
                if (it == zygote_map.end()) {
                    // Isolated services are forked from app_zygote, whose PID
                    // is not in zygote_map. Fall back to its namespace so we
                    // still unmount for these hidden processes.
                    struct stat st{};
                    if (proc_context_match(ppid, "u:r:app_zygote:s0") &&
                        read_ns(ppid, &st) == 0) {
                        it = zygote_map.emplace(ppid, st).first;
                    } else {
                        LOGW("logcat: skip [%.*s] PID=[%d] UID=[%d] PPID=[%d]; parent not zygote\n",
                             (int) proc.length(), proc.data(),
                             pid, am_proc_start->uid.data, ppid);
                        _exit(0);
                    }
                }

                char path[16];
                ssprintf(path, sizeof(path), "/proc/%d", pid);
                struct stat st{};
                int fd = syscall(__NR_pidfd_open, pid, 0);
                if (fd > 0 && setns(fd, CLONE_NEWNS) == 0) {
                    pid = getpid();
                } else {
                    close(fd);
                    fd = -1;
                }
                while (read_ns(pid, &st) == 0 && it->second.st_ino == st.st_ino) {
                    if (stat(path, &st) == 0 && st.st_uid == 0) {
                        usleep(10 * 1000);
                    } else {
                        LOGW("logcat: skip [%.*s] PID=[%s] UID=[%d]; namespace not isolated\n",
                             (int) proc.length(), proc.data(),
                             path + 6, am_proc_start->uid.data);
                        _exit(0);
                    }
                    if (fd > 0) setns(fd, CLONE_NEWNS);
                }
                close(fd);

                LOGI("logcat: revert [%.*s] PID=[%d] UID=[%d]\n",
                     (int) proc.length(), proc.data(), pid, am_proc_start->uid.data);
                revert_unmount(pid);
                _exit(0);
            }
        } else {
            LOGD("logcat: skip [%.*s] PID=[%d] UID=[%d]\n",
                 (int) proc.length(), proc.data(),
                 am_proc_start->pid.data, am_proc_start->uid.data);
        }
        return;
    }
    if (event_header->tag == 3040) {
        LOGD("logcat: soft reboot\n");
        check_zygote();
    }
}

[[noreturn]] void run() {
    while (true) {
        const unique_ptr<logger_list, decltype(&android_logger_list_free)> logger_list{
            android_logger_list_alloc(0, 1, 0), &android_logger_list_free};

        for (log_id id: {LOG_ID_MAIN, LOG_ID_EVENTS}) {
            auto *logger = android_logger_open(logger_list.get(), id);
            if (logger == nullptr) continue;
        }

        struct log_msg msg{};
        while (true) {
            if (!hide_engine_active()) {
                break;
            }

            if (android_logger_list_read(logger_list.get(), &msg) <= 0) {
                break;
            }

            switch (msg.entry.lid) {
                case LOG_ID_EVENTS:
                    process_events_buffer(&msg);
                    break;
                case LOG_ID_MAIN:
                    process_main_buffer(&msg);
                default:
                    break;
            }
        }

        if (!hide_engine_active()) {
            break;
        }

        sleep(1);
    }

    LOGD("logcat: terminate\n");
    pthread_exit(nullptr);
}

void *logcat(void *) {
    check_zygote();
    run();
}

// ---------------------------------------------------------------------------
// /proc polling fallback for devices that have NO logcat events buffer.
//
// The logcat engine above reverts magisk mounts when it sees the am_proc_start
// event (tag 30014). Some Huawei/HarmonyOS userspaces ship logd without an
// `events` ring buffer at all, so am_proc_start is never delivered and the
// engine never fires -- every app keeps the 29 magisk / worker mounts and
// `/vendor/bin/su` stays on PATH. This fallback watches /proc directly and
// reverts any deny-target app whose mount namespace has become isolated.
//
// It deliberately needs NEITHER Zygisk NOR an Xposed framework: it performs
// the very same revert_unmount() the logcat path calls, driven by a plain
// /proc scan. It is started only when built-in Zygisk is off (same condition
// as the logcat thread), so on normal devices it is simply not present.
// ---------------------------------------------------------------------------

// Does /proc/<pid>/mountinfo still show any magisk trace? This is a cheap
// pre-check so we only fork a revert child when there is actually something
// to remove; once reverted the check turns false and the process is skipped.
static bool mnt_has_trace(int pid) {
    char path[64];
    ssprintf(path, sizeof(path), "/proc/%d/mountinfo", pid);
    auto f = open_file(path, "re");
    if (!f) return false;
    char line[4096];
    bool found = false;
    while (fgets(line, sizeof(line), f.get())) {
        // source=="magisk" (the /vendor/bin su tmpfs), worker mounts
        // (.../.magisk/worker/...), and module module-mounts (/adb/modules)
        // are exactly what revert_unmount() removes.
        if (strstr(line, "magisk") || strstr(line, "/adb/modules")) {
            found = true;
            break;
        }
    }
    return found;
}

// An app process inherits the zygote's mount namespace at fork and only later
// unshares into its own. Reverting before that point would umount the shared
// zygote namespace and break every app. Compare the pid's mnt ns with its
// parent's: only revert once they differ (process is truly isolated).
static bool mnt_ns_isolated(int pid) {
    int ppid = parse_ppid(pid);
    if (ppid <= 0) return false;
    struct stat self_ns{}, parent_ns{};
    if (read_ns(pid, &self_ns) != 0 || read_ns(ppid, &parent_ns) != 0)
        return false;
    return self_ns.st_ino != parent_ns.st_ino;
}

static bool read_proc_identity(int pid, int &uid, std::string &proc) {
    char path[64];
    ssprintf(path, sizeof(path), "/proc/%d/status", pid);
    auto sf = open_file(path, "re");
    if (!sf) return false;
    char line[512];
    bool got_uid = false;
    while (fgets(line, sizeof(line), sf.get())) {
        if (strncmp(line, "Uid:", 4) == 0) {
            sscanf(line + 4, "%d", &uid);
            got_uid = true;
            break;
        }
    }
    if (!got_uid) return false;

    ssprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
    auto cf = open_file(path, "re");
    if (!cf) return false;
    char buf[1024] = {0};
    if (!fgets(buf, sizeof(buf), cf.get())) return false;
    proc.assign(buf);  // NUL-separated cmdline -> first field (package name)
    return !proc.empty();
}

// Revert the magisk mounts in a zygote's mount namespace. Every app process is
// forked from a zygote, so cleaning the zygote once makes ALL its descendants
// inherit an unmounted view -- including the short-lived isolated detection
// processes (MahoService et al.) that a /proc poll can never catch in time.
//
// This works without Zygisk or Xposed because on this device the zygote's
// /vendor/bin mount is a SLAVE peer (`master:56`) of the global `shared:56`
// group: an umount inside the zygote's namespace does NOT propagate back to
// the global namespace that holds root's own /vendor/bin/su. revert_unmount()
// already unmounts exactly the three kinds of mounts we need (source==magisk
// su tmpfs, /adb/modules roots, and .magisk/worker targets).
static void revert_zygote_ns(int pid) {
    // CRITICAL: a zygote that just restarted may still share the daemon's
    // (global) mount namespace, because it unshares lazily on first fork. Its
    // mounts would be `shared:56`, not `master:56`, and an umount would
    // propagate back and remove root's own /vendor/bin/su. Never touch a
    // zygote in the same namespace as us; the next poll catches it once it has
    // unshared into its own slave namespace.
    struct stat zns{}, own_ns{};
    if (read_ns(pid, &zns) != 0 || read_ns(getpid(), &own_ns) != 0) return;
    if (zns.st_ino == own_ns.st_ino) return;

    if (fork_dont_care() == 0) {
        // Re-check after fork, then enter the namespace.
        struct stat zns2{};
        if (read_ns(pid, &zns2) != 0 || zns2.st_ino != zns.st_ino) _exit(0);
        if (switch_mnt_ns(pid) != 0) _exit(0);
        // Confirm we actually landed in the target (slave) namespace and not
        // the global one before unmounting anything.
        struct stat now_ns{};
        if (read_ns(getpid(), &now_ns) != 0 || now_ns.st_ino != zns.st_ino) _exit(0);
        LOGI("hide[zygote]: revert zygote PID=[%d]\n", pid);
        // pid<0 => operate on the namespace we just entered. No make-private
        // needed: the zygote is a slave, so umount stays local by design.
        revert_unmount(-1);
        _exit(0);
    }
}

// Restore a PATH-visible `su` for an ALLOWLISTED app whose namespace had
// /vendor/bin removed by the zygote revert above.
//
// Authorisation alone (allowlist + policies rows written by the App UI) is NOT
// enough: third-party libsu execs a literal `su` from $PATH, and our zygote
// revert stripped the `magisk` /vendor/bin tmpfs from every app. Without su on
// PATH the granted app hits `su: inaccessible or not found` and "looks like it
// was never granted" -- exactly the reported symptom.
//
// We re-add a benign tmpfs carrying su/magisk symlinks ONLY inside this
// allowlisted app's private namespace. Deny targets (Momo et al.) never reach
// this function -- they stay reverted and never see su. The mount is marked
// private so it cannot propagate back to the global/root namespace.
static void restore_su_ns(int pid) {
    // Parent-side idempotency: /proc/<pid>/root resolves inside the target's
    // mount namespace, so avoid a fork on every scan once su is already there.
    char probe[64];
    ssprintf(probe, sizeof(probe), "/proc/%d/root/vendor/bin/su", pid);
    if (access(probe, X_OK) == 0) return;

    const char *mt = getenv("MAGISKTMP");
    if (!mt || mt[0] != '/') return;
    std::string image(mt);
    while (image.size() > 1 && image.back() == '/') image.pop_back();
    std::string su = image + "/.magisk/alt/su";
    std::string magisk = image + "/magisk";
    if (access(su.c_str(), X_OK) != 0) return;
    if (access("/data/local/vinimg", F_OK) != 0) return;

    if (fork_dont_care() == 0) {
        // Never touch the daemon's own (global) namespace: that would either
        // re-expose su everywhere or fail to be an isolated app at all.
        struct stat tns{}, ons{};
        if (read_ns(pid, &tns) != 0 || read_ns(getpid(), &ons) != 0) _exit(0);
        if (tns.st_ino == ons.st_ino) _exit(0);
        if (switch_mnt_ns(pid) != 0) _exit(0);
        struct stat nns{};
        if (read_ns(getpid(), &nns) != 0 || nns.st_ino != tns.st_ino) _exit(0);
        // Already restored on a previous scan -> idempotent no-op.
        if (access("/vendor/bin/su", X_OK) == 0) _exit(0);
        // Sever propagation so the mount stays local to this app namespace.
        // Non-recursive: MS_REC would also detach /storage/emulated's fuse peer
        // and break /sdcard after a zygote restart.
        mount(nullptr, "/", nullptr, MS_PRIVATE, nullptr);
        char script[2048];
        ssprintf(script, sizeof(script),
                 "mount -t tmpfs sdcard -o mode=755 /vendor/bin 2>/dev/null; "
                 "cp -a /data/local/vinimg/. /vendor/bin/ 2>/dev/null; "
                 "ln -sf '%s' /vendor/bin/su 2>/dev/null; "
                 "ln -sf '%s' /vendor/bin/magisk 2>/dev/null",
                 su.c_str(), magisk.c_str());
        execl("/system/bin/sh", "sh", "-c", script, (char *) nullptr);
        _exit(0);
    }
}

[[noreturn]] static void *hide_proc_poll(void *) {
    // Give the engine / first app wave time to settle before the first scan.
    sleep(2);
    constexpr int POLL_INTERVAL = 1;
    while (true) {
        if (hide_engine_active()) {
            int proc = open("/proc", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            auto dir = xopen_dir(proc);
            if (dir) {
                dirent *de;
                while ((de = readdir(dir.get()))) {
                    int pid = parse_int(de->d_name);
                    if (pid <= 0) continue;

                    // Zygotes are root-owned and thus exempt from
                    // is_deny_target(); handle them explicitly. Cleaning the
                    // zygote covers every app forked afterwards, which is the
                    // only reliable way to hide from short-lived isolated
                    // processes on a device without an events buffer / Zygisk.
                    if (proc_context_match(pid, "u:r:zygote:s0")) {
                        if (mnt_has_trace(pid)) revert_zygote_ns(pid);
                        continue;
                    }

                    int uid = -1;
                    std::string pname;
                    if (!read_proc_identity(pid, uid, pname)) continue;

                    // is_deny_target() already exempts root/shell/webview and
                    // excludes allowlisted packages (incl. the manager).
                    if (!is_deny_target(uid, pname)) {
                        // Allowlisted app (or exempt identity): the zygote
                        // revert stripped /vendor/bin from its namespace, so
                        // give it a PATH-visible su back. This is what makes
                        // an App-UI "grant" actually usable by libsu apps.
                        // Deny targets never reach here and stay clean.
                        if (uid >= 10000 && allowlist_contains_uid(uid)
                            && mnt_ns_isolated(pid))
                            restore_su_ns(pid);
                        continue;
                    }
                    // Only third-party apps (uid >= 10000) live in a private
                    // mount namespace we can safely revert. Native daemons
                    // (logd/lmkd/etc., uid < 10000) share the GLOBAL mount
                    // namespace: their /vendor/bin is a shared peer of root's
                    // own su layer, so an umount there propagates back and
                    // deletes su for everyone. Hiding from them is pointless
                    // (they are not detection targets), so skip them. This
                    // also avoids detaching the global fuse peer on make-private.
                    if (uid < 10000) continue;
                    if (!mnt_ns_isolated(pid)) continue;
                    if (!mnt_has_trace(pid)) continue;

                    // Never revert a process living in the daemon's own mount
                    // namespace (the global one that holds root's su). Without
                    // Zygisk some native/system processes stay in it; umounting
                    // there would kill root for everyone.
                    struct stat target_ns{}, own_ns{};
                    if (read_ns(pid, &target_ns) != 0 || read_ns(getpid(), &own_ns) != 0)
                        continue;
                    if (target_ns.st_ino == own_ns.st_ino) continue;

                    if (fork_dont_care() == 0) {
                        // Enter the target app's mount namespace.
                        if (switch_mnt_ns(pid) != 0) _exit(0);
                        // Without Zygisk there is no unshare hook to make the
                        // app's namespace private first. Its mounts are peers
                        // of the global shared group, so an umount here would
                        // PROPAGATE BACK and remove root's own /vendor/bin/su.
                        // Sever propagation inside the target before reverting
                        // (equivalent to what the Zygisk unshare hook does).
                        // Only make "/" itself private, NOT recursive. MS_REC would
                        // also detach /storage/emulated from its shared fuse peer
                        // group; then a zygote-triggered distributedfileservice
                        // restart can't migrate the fuse mount onto the new
                        // connection and /sdcard stays ENOTCONN forever. A
                        // non-recursive make-private still stops the umount of
                        // /vendor/bin from propagating back to the global ns.
                        mount(nullptr, "/", nullptr, MS_PRIVATE, nullptr);
                        LOGI("hide[proc]: revert [%s] PID=[%d] UID=[%d]\n",
                             pname.c_str(), pid, uid);
                        // pid<0 => operate on the current namespace we just
                        // entered, no second setns.
                        revert_unmount(-1);
                        _exit(0);
                    }
                }
            }
        }
        sleep(POLL_INTERVAL);
    }
}

static std::atomic<bool> poll_started{false};

void start_hide_proc_poll() {
    if (poll_started.exchange(true)) return;
    if (new_daemon_thread(&hide_proc_poll)) {
        poll_started = false;
        LOGW("hide[proc]: failed to start /proc poll thread\n");
    }
}
