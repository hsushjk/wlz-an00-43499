#!/usr/bin/env python3
"""Temporary root for the Huawei Nova 6 5G (WLZ-AN00).

HarmonyOS 4.2 on this phone has no unlockable bootloader and no ramdisk path, so
nothing survives a reboot: root comes from a userspace kernel exploit that has to
be re-run from the host, and Magisk is driven without magiskinit.  This script
performs the whole chain from the host side and leaves a working `su` behind:

    exploit (LD_PRELOAD) -> root relay -> magiskd -> su (via /vendor/bin)

Zygisk Next / Vector are ordinary Magisk modules the user installs from the
official zips and toggles on the modules screen. `root` brings up the chain and
then automatically replays the enabled modules' service stage and restarts
zygote, so every enabled module (including ZN / Vector) becomes active without
any layer-specific command. This tool never installs, enables or disables a
module.

Only userspace is touched: no partition is written and no bootloader is
involved, so a reboot simply undoes everything.

Commands:
    python wlz.py root [--mode standard|disable]   bring up root, then auto-reload enabled modules
    python wlz.py stop                             stop module daemons (back to plain root)
    python wlz.py layers                           report ZN / Vector install + daemon state
    python wlz.py status                           report every layer
    python wlz.py su [-c] <command>                run a command as root
    python wlz.py whitelist [on|off|add PKG [PROC]|rm PKG [PROC]|
                             adduid UID|rmduid UID|ls|status]
                                                   Shamiko-style hide: root visible
                                                   only to allowlisted packages;
                                                   adduid/rmduid manage raw uid rules

Environment:
    ADB            path to adb (default: $ANDROID_HOME/platform-tools, then PATH)
    ANDROID_SERIAL device serial (same variable adb itself uses)
    WLZ_MAGISK     magisk binary to deploy (default: backend/build/magisk)
    WLZ_APK        Magisk APK (default: frontend/out/app-release.apk,
                   fallback frontend/out/app-debug.apk)

The magisk binary and the exploit payload are prebuilt and shipped in
backend/build/; rebuilding them is documented in ../../frontend/FORK.md.
"""

import argparse
import hashlib
import os
import subprocess
import sys
import tempfile
import time

# Piped stdout on Windows defaults to GBK; the Chinese prompts would come out
# mangled in PowerShell 7, which expects UTF-8.
if not sys.stdout.isatty():
    for _stream in (sys.stdout, sys.stderr):
        try:
            _stream.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass


def _find_adb():
    """Locate adb: $ADB, an SDK install, PATH, then common Windows bundles."""
    import shutil
    explicit = os.environ.get("ADB")
    if explicit and os.path.isfile(explicit):
        return explicit
    exe = "adb.exe" if os.name == "nt" else "adb"
    for key in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        sdk = os.environ.get(key)
        if sdk:
            candidate = os.path.join(sdk, "platform-tools", exe)
            if os.path.isfile(candidate):
                return candidate
    found = shutil.which("adb")
    if found:
        return found
    if os.name == "nt":
        local = os.environ.get("LOCALAPPDATA", "")
        prog = os.environ.get("ProgramFiles", "")
        prog86 = os.environ.get("ProgramFiles(x86)", "")
        candidates = [
            os.path.join(local, "Android", "Sdk", "platform-tools", exe),
            os.path.join(local, "Programs", "scrcpy", exe),
            os.path.join(prog, "scrcpy", exe),
            os.path.join(prog, "Escrcpy", "resources", "extra", "win", "scrcpy", exe),
            os.path.join(prog86, "Escrcpy", "resources", "extra", "win", "scrcpy", exe),
        ]
        for candidate in candidates:
            if os.path.isfile(candidate):
                return candidate
    return "adb" if shutil.which("adb") else ""


ADB = _find_adb()
# With one device attached -s is unnecessary; ANDROID_SERIAL picks one of many.
SERIAL = os.environ.get("ANDROID_SERIAL", "")

TOOLS = os.path.dirname(os.path.abspath(__file__))          # <root>/backend/tools
BACKEND = os.path.dirname(TOOLS)                             # <root>/backend
ROOT = os.path.dirname(BACKEND)                              # <root>
FRONTEND = os.path.join(ROOT, "frontend")                    # Magisk App + native engine
BUILD = os.path.join(BACKEND, "build")
PAYLOAD = os.path.join(BUILD, "payload.so")
UTILFS = os.path.join(BUILD, "util_functions.sh")
MAGISK_BIN = os.environ.get("WLZ_MAGISK") or os.path.join(BUILD, "magisk")
APK = os.environ.get("WLZ_APK") or (
    os.path.join(FRONTEND, "out", "app-release.apk")
    if os.path.exists(os.path.join(FRONTEND, "out", "app-release.apk"))
    else os.path.join(FRONTEND, "out", "app-debug.apk")
)

IMAGE = "/data/local/mg7"                       # MAGISKTMP: where magiskd lives
STUB = "/data/local/tmp/stub"                   # shell-writable, exec-capable
EXP = STUB + "/libexp.so"                       # the exploit payload on device
# The payload leaves its root relay at this fixed path (compiled into the
# payload binary; see the architecture section of the root README.md).
RELAY = "/dev/.hwroot_dev/hu"
DTAG = "/dev/dtag"                              # world-readable MAGISKTMP hint
VINIMG = "/data/local/vinimg"                   # /vendor/bin shadow source copy
SU = IMAGE + "/.magisk/alt/su"                  # the su the app gets to use
ZN = "/data/adb/modules/zygisksu"               # Zygisk Next module root
MODULES = "/data/adb/modules"                   # Magisk module dir
LSPD = "/data/adb/lspd"                         # Vector daemon data/log dir
APP_PKG = "com.hw.m43499"


def _scratch(name):
    """A throwaway helper script path outside the repository tree."""
    return os.path.join(tempfile.gettempdir(), name)


def adb(*args, timeout=180):
    if not ADB:
        sys.exit("[-] adb not found: set ADB to adb.exe, or install platform-tools")
    cmd = [ADB] + (["-s", SERIAL] if SERIAL else []) + list(args)
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
        return (p.stdout or "") + (p.stderr or "")
    except FileNotFoundError:
        sys.exit("[-] cannot execute adb: %s" % ADB)
    except subprocess.TimeoutExpired:
        return "<timeout>"


def sh(command, timeout=180):
    return adb("shell", command, timeout=timeout).strip()


def push(local, remote):
    adb("push", local, remote)


def relay(command, timeout=180):
    """Run one command as root through the exploit's relay."""
    quoted = command.replace("'", "'\\''")
    return sh("%s -c '%s'" % (RELAY, quoted), timeout=timeout).strip()


def relay_ready():
    return relay("id -u").endswith("0")


def relay_test(expr):
    """True when a remote `test <expr>` succeeds (test prints nothing itself)."""
    return relay("test %s && echo y || echo n" % expr).strip() == "y"


def app_uid():
    """Current uid of the Magisk app, or '' when it is not installed."""
    out = sh("dumpsys package %s | grep userId=" % APP_PKG)
    if "userId=" not in out:
        return ""
    return out.split("userId=")[-1].split()[0].strip()


def _md5(path):
    with open(path, "rb") as f:
        return hashlib.md5(f.read()).hexdigest()


def ensure_payload():
    """Stage the exploit payload on the device.

    The shipped build/payload.so is authoritative; when it is missing the
    already staged copy on the device is accepted, otherwise fail loudly.
    """
    if os.path.exists(PAYLOAD):
        want = _md5(PAYLOAD)
        have = sh("md5sum %s 2>/dev/null | cut -d' ' -f1" % EXP)
        if have != want:
            print("[*] pushing payload (%s)" % want[:8])
            push(PAYLOAD, EXP)
            have = sh("md5sum %s 2>/dev/null | cut -d' ' -f1" % EXP)
        if have == want:
            return True
        print("[-] payload push failed")
        return False
    if sh("test -f %s && echo yes" % EXP) == "yes":
        return True
    print("[-] build/payload.so is missing; restore it from the repository "
          "(see README: 编译 payload)")
    return False


def start_exploit():
    """Fire the userspace exploit; it leaves a root relay at RELAY."""
    if not ensure_payload():
        return False
    env = (
        "ROOTSVC=1 SVC_SID=73 SVC_FINAL_INIT=1 SVC_CTX_NAME=off "
        "HW_TSEC_INPLACE=1 "
        "EXPLOIT_ATTEMPTS=8 TMPDIR=%s LD_PRELOAD=%s" % (STUB, EXP)
    )
    print("[*] firing the exploit (about 15 s, adb may hiccup)")
    # Detach: the exploit reparents itself into the service and the adb shell
    # session dies with the channel it rode on.
    adb(
        "shell",
        "cd %s && %s setsid /system/bin/sh -c exit >/sdcard/exp.out 2>&1 &"
        % (STUB, env),
        timeout=30,
    )
    for _ in range(40):
        time.sleep(1)
        if relay_ready():
            print("[+] root relay is up")
            return True
    print("[-] no relay; the exploit did not take (reboot and retry)")
    return False


def deploy_daemon(binary):
    """Install a release magisk under IMAGE and (re)start the daemon."""
    if not os.path.isfile(binary):
        print("[-] magisk binary not found: %s" % binary)
        print("    build it from frontend/ (see frontend/FORK.md) or set WLZ_MAGISK")
        return False
    push(binary, STUB + "/magisk-new")
    script = """
T=%s
# Kill by process name (comm), not by cmdline substring: matching the full
# cmdline also catches any su/relay shell whose arguments happen to mention
# "magiskd", killing the caller and interrupting the deploy.
for p in $(pidof magiskd); do
  kill -9 $p 2>/dev/null
done
sleep 2
cp -f %s/magisk-new $T/magisk
chmod 0755 $T/magisk
rm -f $T/.magisk/bin/su $T/.magisk/alt/su
cd /dev
MAGISKTMP=$T setsid $T/magisk --daemon </dev/null >/dev/null 2>&1 &
sleep 5
chcon u:object_r:system_file:s0 $T $T/magisk $T/.magisk/alt/su $T/.magisk/bin/su 2>/dev/null
""" % (IMAGE, STUB)
    local = _scratch("wlz_deploy.sh")
    with open(local, "w", encoding="utf-8", newline="\n") as f:
        f.write(script)
    push(local, "/data/local/tmp/wlz_deploy.sh")
    print(relay("sh /data/local/tmp/wlz_deploy.sh 2>&1 | tail -2"))
    return True


def publish_hint():
    """Leave a world-readable MAGISKTMP hint for su clients."""
    relay(
        "printf '%s' '%s' > %s; chmod 0644 %s; chcon u:object_r:system_file:s0 %s"
        % (IMAGE, DTAG, DTAG, DTAG, DTAG)
    )


def publish_su():
    """Shadow /vendor/bin with a tmpfs that carries our `su`.

    The app only looks for `su` on $PATH, and the one directory on that path we
    can write is /vendor/bin.  The stock directory is erofs (read-only), so a
    tmpfs is mounted over it and repopulated from VINIMG.

    IMPORTANT: the mount source must be literally `magisk`, not `tmpfs`.
    magiskd's denylist unmount (native/src/core/mount.rs::revert_unmount) only
    touches mounts whose source == "magisk" or whose root starts with
    "/adb/modules".  A plain `tmpfs` source makes the denylist blind to this
    shadow, so a denylisted app would still see /vendor/bin/su.  With the
    `magisk` label, a denylisted app gets this overlay unmounted during
    specialization: su disappears and the stock erofs /vendor/bin (with all
    normal vendor binaries but no su) shows through instead.
    """
    relay(
        "if [ ! -d %(img)s ]; then mkdir -p %(img)s; cp -a /vendor/bin/. %(img)s/; fi"
        % {"img": VINIMG}
    )
    script = r"""
# Only a single layer whose source is literally `magisk` is denylist-aware.
# Reuse it as-is; otherwise peel every old layer (an earlier release mounted
# this with source `tmpfs`, which the denylist cannot see) before re-mounting.
layers=$(grep -c ' /vendor/bin ' /proc/self/mountinfo)
if [ "$layers" -eq 1 ] && grep ' /vendor/bin ' /proc/self/mountinfo | grep -q ' - tmpfs magisk '; then
  :  # already correct
else
  i=0
  while [ "$i" -lt 8 ] && grep -q ' /vendor/bin ' /proc/self/mountinfo; do
    umount -l /vendor/bin 2>/dev/null
    sleep 1
    i=$((i + 1))
  done
  grep -q ' /vendor/bin ' /proc/self/mountinfo && { echo "cannot clear old /vendor/bin mounts"; exit 2; }
  mount -t tmpfs magisk -o mode=755 /vendor/bin || exit 2
  cp -a %(img)s/. /vendor/bin/ 2>/dev/null
fi
ln -sf %(image)s/magisk /vendor/bin/magisk
ln -sf %(su)s /vendor/bin/su
echo source=$(grep ' /vendor/bin ' /proc/self/mountinfo | head -1 | sed 's/.* - tmpfs \([^ ]*\).*/\1/')
echo files=$(ls /vendor/bin | wc -l)
""" % {"img": VINIMG, "su": SU, "image": IMAGE}
    local = _scratch("wlz_vendor.sh")
    with open(local, "w", encoding="utf-8", newline="\n") as f:
        f.write(script)
    push(local, "/data/local/tmp/wlz_vendor.sh")
    print(relay("sh /data/local/tmp/wlz_vendor.sh 2>&1 | tail -2"))
    relabel_vendor()


# A fresh tmpfs carries no seclabel: every copied file would be tmpfs:s0 and
# init refuses to exec a vendor HAL with that label.  Replay the stock erofs
# labels instead.  Getting this wrong breaks the framework on the next zygote
# restart (AudioFlinger never publishes, system_server watchdog-loops).
RELABEL_VENDOR = r"""
dev=$(awk '$2=="/vendor"{print $1; exit}' /proc/mounts)
[ -n "$dev" ] || exit 1
mkdir -p /mnt/verofs
mount -t erofs -o ro "$dev" /mnt/verofs 2>/dev/null || true
RC=/mnt/verofs/bin
[ -d "$RC" ] || exit 1
n=0
for f in $(ls -A "$RC"); do
  ctx=$(ls -Zd "$RC/$f" 2>/dev/null | awk '{print $1}')
  [ -n "$ctx" ] && chcon "$ctx" "/vendor/bin/$f" 2>/dev/null && n=$((n+1))
  if [ -d "$RC/$f" ]; then
    for g in $(ls -A "$RC/$f"); do
      c=$(ls -Zd "$RC/$f/$g" 2>/dev/null | awk '{print $1}')
      [ -n "$c" ] && chcon "$c" "/vendor/bin/$f/$g" 2>/dev/null && n=$((n+1))
    done
  fi
done
echo relabeled=$n
"""


def relabel_vendor():
    """Replay the stock erofs labels onto the /vendor/bin shadow."""
    local = _scratch("wlz_relabel.sh")
    with open(local, "w", encoding="utf-8", newline="\n") as f:
        f.write(RELABEL_VENDOR)
    push(local, "/data/local/tmp/wlz_relabel.sh")
    print(relay("sh /data/local/tmp/wlz_relabel.sh 2>&1 | tail -2"))


def grant_policies(uid):
    """Allow root for the app and for adb shell (SuPolicy::Allow == 2)."""
    for target in (uid, "2000"):
        if not target:
            continue
        relay(
            "cd /data/local/tmp && %s/magisk --sqlite "
            "\"insert or replace into policies (uid,policy,until,logging,notification) "
            "values (%s,2,0,1,1)\" >/dev/null 2>&1" % (IMAGE, target)
        )


def ensure_magisk_bin():
    """Populate /data/adb/magisk, which every module install depends on.

    scripts/module_installer.sh starts with
        [ -f /data/adb/magisk/util_functions.sh ] || require_new_magisk
    and only magiskinit creates that directory on a normal install.  This phone
    has no ramdisk path, so stage the script (plus a busybox) once.  /data
    survives reboots, so this is a one-time fix per data wipe.
    """
    if "staged" in relay(
        "test -f /data/adb/magisk/util_functions.sh && echo staged"
    ):
        return True
    if not os.path.exists(UTILFS):
        import zipfile

        with zipfile.ZipFile(APK) as z, open(UTILFS, "wb") as f:
            f.write(z.read("assets/util_functions.sh"))
    push(UTILFS, "/data/local/tmp/util_functions.sh")
    out = relay(
        "mkdir -p /data/adb/magisk"
        " && cp -f /data/local/tmp/util_functions.sh /data/adb/magisk/"
        " && chmod 0755 /data/adb/magisk/util_functions.sh"
        " && { [ -f /data/adb/magisk/busybox ]"
        " || cp -f %s/.magisk/busybox/busybox /data/adb/magisk/busybox; }"
        " && chmod 0755 /data/adb/magisk/busybox"
        " && chcon u:object_r:system_file:s0 /data/adb/magisk"
        " /data/adb/magisk/util_functions.sh /data/adb/magisk/busybox"
        " && echo staged" % IMAGE
    )
    print("[*] /data/adb/magisk:", out.strip().splitlines()[-1] if out.strip() else "?")
    return "staged" in out


def disable_all_modules():
    """Root-flow guard: mark every installed module disabled before finishing.

    A module that cannot survive this ROM boots into a loop, and the phone has no
    recovery.  The `.disable` marker makes the next boot skip every module, and
    Magisk honors it without a working UI.
    """
    out = relay(
        "n=0; for d in %s/*; do [ -f \"$d/module.prop\" ] || continue; "
        "[ -f \"$d/disable\" ] && continue; "
        "touch \"$d/disable\" && n=$((n+1)) && echo \"${d##*/}\"; done; "
        "echo \"count=$n\"" % MODULES
    )
    names = [x for x in out.split() if x and not x.startswith("count=")]
    print("[*] modules pre-disabled: %d%s"
          % (len(names), (": " + ", ".join(names)) if names else ""))
    return True


def auto_reload():
    """Replay the service stage of every enabled module. Never touches zygote.

    A temporary root has no real boot: magiskd's post-fs-data starts daemons
    (e.g. ZN's), but a module that only comes up in the service stage -- Vector's
    `vectord`, and ZN's zygote monitor -- stays inactive. Replaying what
    Magisk's late_start does makes those modules live.

    DO NOT restart zygote here. On this device (Huawei WLZ-AN00 / HarmonyOS)
    `setprop ctl.restart zygote` makes init restart the sdcard fuse backend:

        /system/etc/init/distributed_file.rc
        on property:init.svc.zygote=running && sys.boot_completed=1 ...
            restart distributedfiledaemon      -> onrestart distributedfileservice

    distributedfileservice is the /storage/emulated fuse daemon. It opens a NEW
    fuse connection on restart while every existing peer mount
    (/storage/emulated, /mnt/user/0/emulated, ...) stays bound to the dead one,
    so /sdcard starts failing with "Transport endpoint is not connected" and
    storage manager reports no storage. The data itself is untouched (the
    underlying /mnt/pass_through/0/emulated stays writable); only the fuse
    hit-layer dies, and only a real phone reboot rebuilds it.

    Measured A/B on the device: a root run that skips the zygote restart keeps
    /sdcard at 109G/90G with the fuse daemon pid unchanged, while any zygote
    restart (even with sys.distributedfile_feature.enable=false, which does
    suppress the daemon restart, and even with a source=magisk /vendor/bin)
    breaks it. The zygote restart was only ever needed for Zygisk / Xposed
    injection into system_server; this fork's root works without them, and the
    hide engine (a magiskd /proc poll thread) starts on `whitelist enable`
    without any zygote restart. So the restart is pure cost here.
    """
    vec = MODULES + "/zygisk_vector"
    script = """
MODS=%s
# Kill stale daemons so the module enable state is honoured:
#  - vectord always holds the control socket, and a stale instance blocks a
#    fresh daemon from injecting into system_server;
#  - zn-daemon, if its module is disabled, would otherwise keep injecting every
#    new zygote and make `status` report zygisk(injected) even with ZN off.
# When ZN is enabled, leave its daemon alone (magiskd's post-fs-data started it).
kill -9 $(pidof vectord) 2>/dev/null
if [ -f $MODS/zygisksu/disable ]; then
  killall -9 zn-daemon 2>/dev/null
fi
sleep 1
# Only the Vector module needs busybox for `unshare --propagation`.
if [ -f %s/module.prop ] && [ ! -f %s/disable ]; then
  PATH=%s/.magisk/busybox:$PATH
  export PATH
fi
# ZYGISK_ENABLED would make ZN's service.sh skip its zygote monitor.
unset ZYGISK_ENABLED
n=0
for d in $MODS/*; do
  [ -f "$d/module.prop" ] || continue
  [ -f "$d/disable" ] && continue
  [ -f "$d/service.sh" ] || continue
  ( cd "$d" && setsid nohup sh "$d/service.sh" </dev/null >>/data/local/tmp/wlz_reload.log 2>&1 & )
  n=$((n+1))
done
echo "replayed $n module service script(s)"
sleep 10
""" % (MODULES, vec, vec, IMAGE)
    out = relay(script)
    print("[*] %s" % out.strip().replace("\n", " ") if out.strip() else "[*] service stage replayed")
    return True


def cmd_root(args):
    if adb("get-state").find("device") < 0:
        print("[-] no adb device (check USB debugging and the USB mode)")
        return 1
    reason = sh("getprop sys.boot.reason")
    if "kernel_panic" in reason:
        print("[!] last boot ended in a kernel panic (%s)." % reason)
        print("    That is the exploit damaging kernel memory; nothing persists,")
        print("    so just run the bring-up again.")
    while sh("getprop sys.boot_completed") != "1":
        print("[*] waiting for boot to finish")
        time.sleep(5)
    if not relay_ready() and not start_exploit():
        return 1
    mode = getattr(args, "mode", None)
    if mode is None:
        # Root does not exist yet, so the choice has to be made right after the
        # exploit: that is the first (and only) moment we can touch modules.
        if sys.stdin.isatty():
            print("")
            print("[?] 获取 root 前的模块处理方式：")
            print("    1) 标准流程 —— 模块保持原样")
            print("    2) 模块预先禁用 —— 给所有已安装模块加上 .disable")
            print("       （适用于获取root之后模块触发死机崩溃）")
            try:
                choice = input("    选择 [1/2]（默认 1）: ").strip()
            except EOFError:
                choice = ""
            mode = "disable" if choice == "2" else "standard"
        else:
            mode = "standard"
    if mode == "disable":
        disable_all_modules()
    if not deploy_daemon(args.binary):
        return 1
    publish_hint()
    grant_policies(app_uid())
    publish_su()
    ensure_magisk_bin()
    # Replay the module service stage so enabled modules are live. This does
    # NOT restart zygote -- see auto_reload()'s docstring: on this device any
    # zygote restart makes init restart the sdcard fuse backend and kills
    # /storage/emulated until the next real reboot.
    if mode != "disable" and not auto_reload():
        print("[!] module reload failed; root itself is still up")
    # Start the hide engine (magiskd /proc poll thread). enable_whitelist()
    # spawns the thread directly and the poll then cleans the running zygotes,
    # so this replaces what the (now removed) zygote restart used to trigger
    # via initialize_denylist(). Always call it: it is idempotent, and without
    # a zygote restart nothing else would ever bring the engine up.
    out = relay("%s/magisk --whitelist enable 2>&1" % IMAGE).strip()
    print("[*] hide engine: %s" % (out.splitlines()[-1] if out else "whitelist enabled"))
    # The app is optional: the first three rows are this command's promise.
    checks = status_checks()
    ok = report(checks, required=3)
    if not app_uid():
        print("[!] Magisk App 未安装：本地构建则 adb install frontend/out/app-debug.apk（源码在 frontend/）")
    return 0 if ok else 1


def status_checks():
    return [
        ("relay (root)", relay_ready),
        ("magiskd", lambda: sh("pidof magiskd") != ""),
        ("su", lambda: sh("%s -c 'id -u' 2>/dev/null" % SU) == "0"),
        ("magisk app", lambda: app_uid() != ""),
        ("zygisk (zn-daemon)", lambda: sh("pidof zn-daemon") != ""),
        ("zygisk (injected)", lambda: bool(zygisk_pids().strip())),
        ("xposed (vectord)", lambda: sh("pidof vectord") != ""),
        ("xposed (bridge)", vector_bridge_alive),
    ]


def report(checks, required=None):
    """Print check results; `required` limits which ones decide the exit code."""
    ok = True
    for index, (name, fn) in enumerate(checks):
        try:
            good = bool(fn())
        except Exception:
            good = False
        print(("  [ok] " if good else "  [--] ") + name)
        if required is None or index < required:
            ok = ok and good
    return ok


def cmd_status(args):
    return 0 if report(status_checks()) else 1


def cmd_whitelist(args):
    """Manage Shamiko-style whitelist mode through magiskd's --whitelist CLI."""
    mg = IMAGE + "/magisk"
    action = getattr(args, "wl_action", None) or "status"
    pkg = getattr(args, "wl_pkg", None)
    proc = getattr(args, "wl_proc", None) or ""

    # The manager is always allowed (enforced by the daemon); keep the CLI
    # UX honest by reporting that too. An optional process name narrows the
    # rule to a single process (e.g. com.pkg:remote); omitted = whole package.
    mapping = {
        "on": "enable",
        "off": "disable",
        "status": "status",
        "ls": "ls",
        "add": "add %s %s" % (pkg, proc),
        "rm": "rm %s %s" % (pkg, proc),
        # Raw uid rules (`#uid` rows in ls): cover every package/process that
        # shares the uid (sharedUserId groups, clones).
        "adduid": "adduid %s" % pkg,
        "rmduid": "rmduid %s" % pkg,
    }
    if action in ("add", "rm") and not pkg:
        print("[-] whitelist %s needs a package name" % action)
        return 1
    if action in ("adduid", "rmduid") and not pkg:
        print("[-] whitelist %s needs a uid" % action)
        return 1
    cmd = mapping[action]
    out = relay("MAGISKTMP=%s %s --whitelist %s 2>&1" % (IMAGE, mg, cmd))
    for line in out.splitlines():
        if line.strip():
            print("  " + line.strip())
    if action in ("add", "rm", "adduid", "rmduid"):
        return 0 if "error" not in out.lower() else 1
    if action == "status":
        # The CLI prints "Whitelist is enabled" on stderr when whitelist mode
        # is active (and exits 0); relay() folds stderr into its output.
        return 0 if "enabled" in out.lower() else 1
    return 0


def cmd_su(args):
    parts = args.command or ["id"]
    if parts[:1] == ["-c"]:
        parts = parts[1:]  # the wrapper below already adds -c
    cmd = " ".join(parts) if parts else "id"
    print(sh("%s -c '%s'" % (SU, cmd)))
    return 0


def zygisk_pids():
    """Pids of zygote processes that have the Zygisk loader mapped.

    Zygisk Next only injects the zygote init starts *next*, and Huawei names its
    services differently (zygote, zygote64, zygote_secondary), so ask every
    process whose name looks like a zygote instead of guessing one.
    """
    # The whole loop runs in a subshell with stderr redirected: a process that
    # exits mid-scan makes `sh` itself print "can't open /proc/<pid>/cmdline"
    # (the redirection error is emitted by the shell, not by `tr`), and relay()
    # folds stderr into stdout -- which used to look like a non-empty match and
    # make `status` report zygisk(injected) even with no loader anywhere.
    return relay(
        "( for p in /proc/[0-9]*; do "
        "n=$(tr '\\0' ' ' < $p/cmdline 2>/dev/null); "
        "case \"$n\" in *zygote*) "
        "grep -qa libzygisk $p/maps 2>/dev/null && echo ${p#/proc/}; "
        ";; esac; done ) 2>/dev/null"
    )


def vector_bridge_alive():
    """True when Vector's daemon reports a healthy framework (`cli status`).

    Vector 2.2 does not register a `serial_vector` system service, so the old
    `service list` probe was always false; the daemon's own status is reliable.
    """
    return relay("%s/cli status --json 2>/dev/null" % LSPD).find('"success": true') >= 0


def cmd_layers(args):
    """Read-only diagnosis of the Zygisk Next / Vector modules.

    Both are now ordinary Magisk modules that the user installs and toggles in
    the Magisk app, so this command only reports installation / enable / daemon
    state. Use the app to install or enable them.
    """
    vec = MODULES + "/zygisk_vector"
    for name, path, daemon_name in (
        ("Zygisk Next", ZN, "zn-daemon"),
        ("Vector", vec, "vectord"),
    ):
        state = relay(
            "[ -f %s/module.prop ] || { echo MISSING; exit 0; }; "
            "[ -f %s/disable ] && echo DISABLED || echo ENABLED"
            % (path, path)
        ).strip()
        if state == "MISSING" or not state:
            print("  %-11s : not installed (flash the official zip in the Magisk app)" % name)
            continue
        daemon = sh("pidof %s" % daemon_name).strip()
        print("  %-11s : %-8s daemon=%s" % (
            name, state.lower(), daemon or "off"))
    return 0


def cmd_stop(args):
    """Turn off Zygisk / Vector and clear their runtime traces.

    The su link, the Magisk module mounts and the root sepolicy are global by
    design; removing them would also remove the temporary root. This only
    undoes what the optional layers own: their daemons, the runtime dex2oat
    property Vector installs, and the boot-time disable markers.
    """
    if not relay_ready() and not start_exploit():
        return 1
    relay("kill -9 $(pidof vectord) 2>/dev/null; killall -9 zn-daemon 2>/dev/null")
    resetprop = "/vendor/bin/resetprop"
    if not relay_test("-x %s" % resetprop):
        resetprop = "/data/local/mg7/resetprop"
    relay("%s -d dalvik.vm.dex2oat-flags 2>/dev/null" % resetprop)
    flags = relay("getprop dalvik.vm.dex2oat-flags").strip()
    print("[+] layer daemons stopped; dex2oat flags now: %s" % (flags or "(stock)"))
    print("[*] modules stay as you set them in the Magisk app (enable/disable there)")
    print("[*] su, Magisk mounts and root sepolicy remain (part of the root itself)")
    return 0


def main():
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument(
        "--binary",
        default=MAGISK_BIN,
        help="magisk release binary to deploy (default: build/magisk)",
    )
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("root")
    p.add_argument(
        "--mode", choices=["standard", "disable"],
        help="standard keeps modules as-is; disable marks every module with "
             ".disable before finishing (asked interactively by default)",
    )
    p.set_defaults(fn=cmd_root)
    sub.add_parser("stop").set_defaults(fn=cmd_stop)
    sub.add_parser("status").set_defaults(fn=cmd_status)
    sub.add_parser("layers", help="report ZN / Vector install and daemon state").set_defaults(fn=cmd_layers)
    sub.add_parser("su").set_defaults(fn=cmd_su)
    w = sub.add_parser("whitelist", help="Shamiko-style hide (whitelist mode)")
    w.add_argument(
        "wl_action",
        nargs="?",
        default="status",
        choices=["on", "off", "add", "rm", "adduid", "rmduid", "ls", "status"],
    )
    w.add_argument("wl_pkg", nargs="?", default=None)
    w.add_argument("wl_proc", nargs="?", default=None,
                   help="optional process name, e.g. com.pkg:remote (default: whole package)")
    w.set_defaults(fn=cmd_whitelist)

    argv = sys.argv[1:]
    if argv[:1] == ["su"]:
        # `su` forwards everything verbatim (including -c), which argparse
        # would read as its own options; hand it the tail directly.
        return cmd_su(argparse.Namespace(command=argv[1:]))
    args = ap.parse_args(argv)
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())

