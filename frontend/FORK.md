# magisk-hw-43499

`topjohnwu/magisk` 的**华为临时root分支**，目前只支持了一个型号：

- Huawei Nova 6 5G（**WLZ-AN00**）
- HarmonyOS 4.2.0.121（Android 12，kernel 5.10.43）

> root 工具在本仓库的 `backend/`，使用 `backend/tools/wlz.py` 通过 adb 获取临时 root。

上游 Magisk 假设 boot 镜像可改、由 magiskinit 在 ramdisk 里完成启动阶段；本分支没有 magiskinit 也能起 magiskd 并使用 su

## 与上游的差异

### 构建

- `native` 只编 `magisk` 目标：vendored xz-embedded 用了新的内核 API（`kmalloc_obj`），
  `magiskinit` / `magiskboot` 编不过，本机也用不到。`app/build-logic/.../Setup.kt`
  只打包 `magisk`、`libinit-ld.so` 两个产物。
- `config.prop` 固定 `abiList=arm64-v8a`；`version` 用 `31.1`，让 `magisk -v` 输出
  `31.1:MAGISK:R`、`su -v` 输出 `31.1:MAGISKSU`，模块安装的版本比较与官方一致。
- **必须 release 构建**（`py -3 build.py -r native magisk`）：debug 版在试验机启动即SIGTRAP。

### 守护进程（`native/src/core/daemon.rs`、`bootstages.rs`）

- `daemon_entry()`：绑 socket 前 `mkdir` `.magisk`、`.magisk/device`、`.magisk/bin`，
  标记 `u:object_r:magisk_file:s0`，把 `MAGISKTMP` 写回环境；然后 `hw_mark_ready()` +
  `hw_auto_stage()`（开机后补跑 `post-fs-data` / `late_start`）。
- `hw_install_su()`：把 `/proc/self/exe` 复制成 `<MAGISKTMP>/.magisk/bin/su`，再发布一份
  到 `.magisk/alt/su`（`0700` 的目录内核不允许执行，`0755` 的新路径可以）。
- `hw_link_legacy_tmp()`：把 `/dev/.hwroot` 指到镜像目录，兼容旧路径。
- 安全模式只看按键组合（`key_combo`），不再因为 `boot_cnt` 累计而永久进安全模式。
- `is_client()`：除自身 inode 外还认 `su` 的 inode、`/proc/<pid>/cmdline` 的 `su`，并在
  `cred.uid < 10000` 时放行普通 App 作为客户端（真正的 root 授权仍由 `policies` 表决定）。

### `su`（`native/src/core/su/su.cpp`、`daemon.rs`）

- 客户端没有 `MAGISKTMP` 时自举：`hw_discover_magisk_tmp()` 依次读 `/dev/dtag`、
`/dev/wakeup_gpio`、`/dev/.hwroot_dev/dir`（由工具写入镜像根），拿到后 `setenv`。
- 挂载命名空间：客户端已经能看到 `<MAGISKTMP>` 时直接用全局命名空间，避免 pty 在
  client ns 里打不开、只得到空 shell。

### App（`app/core/.../Info.kt`、`ShellInit.kt`、`Layers.kt`、`XSU.kt`，`app/apk/.../home`）

- `Info.init()` 先 `magisk -v` / `magisk -V`，失败则 `su --sqlite "select name, value from
  hw_info"` 读版本号（守护写进这张表），因此没有 `/data/adb/magisk` 也能显示已安装。
- `Info.hwArmLibsuRoot()`：反射把 libsu 的 `currentRootState` 置 1，绕过它一次性缓存
  「没有 root」的判断。
- `ensureEnv()`：跳过上游的运行环境检查（ magiskinit / boot_patch / preinit）。
- Zygisk 状态：本机用 [Zygisk Next](https://github.com/Dr-TSNG/ZygiskNext) 代替内置 Zygisk，
  判据是 `pidof zn-daemon`；模块列表的「zygisk 未启用」因此不会误报。
- Xposed 状态：[Vector](https://github.com/JingMatrix/Vector) 2.x 不注册 `serial_vector`
  服务，判据改用 `/data/adb/lspd/cli status --json` 的 `success`。
- 设置里的「临时 root 扩展」三行（启动 Zygisk / 启动 Zygisk+Xposed / 停止）不依赖 App
  常驻，重启 zygote 会杀掉 App 自身，日志写 `/data/local/tmp/hw_layers.log`。
- 电源菜单的「软重启」执行 `stop; sleep 2; start`：只重建 Android 框架，内核与内存里的
  root 保留，Zygisk 注入随之重建；Xposed 需要重新启动（见配套仓库文档）。

### 统一访问列表 / 白名单模式（`native/src/core/deny/`、`su/`、App「访问权限」tab）

**原版 Magisk 的 denylist（排除列表）已彻底移除**，白名单是唯一的 root 隐藏机制，
并在 native 层进一步成为 su 授权的硬闸门。Shamiko 式「默认隐藏、按需可见」——
root 对所有应用隐藏，只有在允许列表里的应用才能拿到 su 并看到 root。
管理器自己始终可见、不可从列表移除；shell（uid 2000）保留 su 供调试。

- App 底部「超级用户」tab 已被「访问权限」取代：一个应用列表、一个勾选，
  一次同时写 `allowlist`（root 可见性）与 `policies`（su 授权：ALLOW）。
  未在列表中的应用既看不到 root 也拿不到 su。勾选受生物识别保护。
- `native/src/core/deny/utils.cpp` 的 `allowlist_contains_uid()` 是 native 闸门，
  经 cxx bridge 暴露给 su 守护：`su/daemon.rs::get_su_info()` 在 3 秒缓存之前检查，
  `su/db.rs::uid_granted_root()` 同步校验 Zygisk 的 `ProcessGrantedRoot` flag。
  即使应用绕过 App 直接调用 `su`，只要不在白名单就会被拒绝——
  仅写 `policies` 而不在 `allowlist` 依然拿不到 root（已实测）。
- `utils.cpp` 的 `is_deny_target` 在白名单模式下反转；`uid < 10000` 的豁免已收紧为
  `is_exempt_sys_uid()`：仅 root(0)/shell(2000)/webview(1053)/isolated(-1) 恒不隐藏，
  其它厂商系统签名应用（如天际通 uid 5525）不再豁免，纳入 allowlist 判定。
  继承原 deny 引擎的底层能力：logcat umount 事件循环、isolated app zygote
  回退、webview zygote 判定、blastula 查杀、zygote 重启时重建 allowlist 缓存（清理已卸载包）。
- cxx bridge 与 Zygisk 公开 API 的内部符号（`denylist_*` / `RequestCode::DENYLIST` /
  `ProcessOnDenyList` / `DenyListEnforced`）**保留原名原值**以维持 ABI 兼容；仅用户可见 CLI 变更。
- DB schema 14 → 15：删除旧 `denylist` 表及 settings 键，`allowlist(package_name)` 成为唯一名单。
- CLI：`magisk --whitelist status|enable|disable|ls|add PKG [PROC]|rm PKG [PROC]|adduid UID|rmduid UID`。uid 规则（`#uid` 行）是最强规则：共享 `sharedUserId` 的包组与克隆应用一并覆盖，开启后包/进程规则冗余。
  省略 `PROC` 为整包放行（默认）；给 `PROC`（如 `com.pkg:remote`）则只放行该进程，
  同一 App 的其它进程继续隐藏。`ls` 中整包规则显示为裸包名、进程规则显示为 `pkg:process`。
- DB schema 16：`allowlist(package_name, process)` 复合主键；v15 行迁为 `process=''`（整包）。
  su 闸门按 uid 判定（任一 allowlist 条目即开），root 可见性按 (uid, process) 判定——
  商定的边界：进程级只管「可见性」，不动 su 授权。进程级规则由 logcat 引擎的
  `am_proc_start` 进程名（本机 ZN 独立注入、Magisk 内置 Zygisk 关闭，这是唯一生效路径）
  和 Zygisk `GetInfo` 的 nice_name 共同驱动。
- 工具侧同样提供 `python tools/wlz.py whitelist ...` 子命令（add/rm 可跟可选进程名）。
- 原「遵守排除列表」「配置排除列表」、设置页「白名单模式」开关与「配置允许列表」入口
  均已删除；白名单模式由 App 进入「访问权限」时自动强制开启。App 只管理整包规则，
  进程级细粒度规则为 CLI 专用（App 列表不显示 `pkg:process` 条目）。
- 全局反检测属性：`ro.debuggable=0`/`ro.secure=1`/`ro.build.type=user`/`flash.locked=1`/
  `veritymode=enforcing`/`ro.dalvik.vm.native.bridge=0` 由设备基线提供（实测已全部达标），
  无需额外 resetprop。

## 构建

```powershell
$env:ANDROID_HOME     = 'C:\...\sdk'            # 含 build-tools / platform
$env:ANDROID_NDK_HOME = 'C:\...\ndk\magisk'     # NDK r29+，与 wlz 仓库共用
$env:PATH = "$env:USERPROFILE\.cargo\bin;$env:PATH"
$env:JAVA_HOME = 'C:\...\jdk-17'                # 17 或 25 均可，需 ≥17

py -3 build.py -r native magisk                 # native/out/arm64-v8a/magisk
py -3 build.py app                              # out/app-debug.apk
```

`config.prop` 不入库；从 `config.prop.sample` 复制，至少写：

```
version=31.1
abiList=arm64-v8a
```

安装：`adb push out\app-debug.apk /data/local/tmp/` 然后
`adb shell pm install -r -d /data/local/tmp/app-debug.apk`

## 许可

与上游一致：GPLv3。本分支只做机型适配，**不是**上游官方版本；遇到问题不要向上游报告，
反馈请留在仓库的 Issues。
## App 包名

> 上游早在几个版本前弃用了随机包名

本分支的 App 固定使用 `com.hw.m43499`。源码里由两处决定：
`app/build-logic/src/main/java/Setup.kt` 的 `applicationId` 与
`app/core/build.gradle.kts` 的 `APP_PACKAGE_NAME`；native 侧还有
`native/src/include/consts.rs` 的 `APP_PACKAGE_NAME`（daemon 用它找管理器和 provider）。
换包名时这几处必须一起改，否则 daemon 认不出管理器。

