# Zygisk Next 与 Vector（Xposed）

本机没有 magiskinit，官方 Zygisk 无法注入，所以 Zygisk 由 [Zygisk Next](https://github.com/Dr-TSNG/ZygiskNext)
（ZN）在用户态完成；Xposed 由 [Vector](https://github.com/JingMatrix/Vector) 在 Zygisk 之上提供。

**两者都是用户在 Magisk App 模块页从官方 zip 安装的普通模块**。工具不再预置、不内置、也不提供
`zygisk` / `xposed` 专属命令——`wlz.py root` 拉起 root 后会**自动重跑所有已启用模块的 `service.sh`
并重启一次 zygote**，让 ZN 注入和 Vector 系统桥一并生效。模块页的开关就是唯一的启用/禁用入口。

## 为什么需要"重载"

临时 root 没有真正的开机阶段：magiskd 启动时会跑一次 post-fs-data（ZN 的 `post-fs-data.sh` 由此拉起
`zn-daemon`），但 **service 阶段不会自动跑**，而 ZN 的 zygote monitor 和 Vector 的 `vectord` 都在各自的
`service.sh` 里启动；同时已经运行的 system_server 没有经过注入。所以 `root` 完成后会：

1. 杀掉可能残留的旧 `vectord`（它持有控制 socket，旧实例会让新 daemon 无法注入 system_server）；
2. 遍历 `/data/adb/modules/*`，对每个**已启用且有 `service.sh`** 的模块执行其 `service.sh`；
3. `setprop ctl.restart zygote`，让新 zygote / system_server 带上注入的 loader 和 Vector 桥。

这就是 Magisk 原生 service 阶段 + zygote 重启的等价流程，通用、不针对具体模块。

### 唯一的主动兼容：Vector 的 busybox PATH

官方 Vector 的 `service.sh` 用 `unshare --propagation slave -m` 起 `vectord`。本机 `/system/bin/unshare`
（toybox）不支持 `--propagation`，但 **Magisk 自带 busybox 的 unshare 支持**。所以 `root` 重载时若检测到
Vector 已启用，会先把 `$MAGISKTMP/.magisk/busybox` 加进 PATH——官方 `service.sh` / `daemon` **一字不改**
即可正常工作。这是整套方案里唯一针对具体模块的特殊处理。

## ZN 注入机制（诊断用）

- 模块目录：`/data/adb/modules/zygisksu`，`post-fs-data.sh` 只起 daemon；负责注入的是 daemon 的
  **zygote monitor**，由 `service.sh` 通过 `zygiskd service-stage` 启动。
- 没有 monitor 时 `zygiskd status` 显示 `inject_state:4`，重启 zygote 也不会注入。
- 起 daemon 时不要带 `ZYGISK_ENABLED` / `KLOG_ENABLED` / `MAGISKTMP` 环境变量（会让 monitor 起不来）。
  重载脚本会 `unset ZYGISK_ENABLED`。
- 只有**新拉起**的 zygote 会注入；`zygote_secondary` 单独重启不够。
- 模块被禁用（有 `disable` 标记）时 zygote maps 里永远没有 `libzygisk`——去模块页启用即可。

### 判定标准（三条同时满足）

1. `pidof zn-daemon` 有输出；
2. 新 zygote 的 `/proc/<pid>/maps` 里有 `libzygisk`（`wlz.py status` 会检查）；
3. `logcat | grep zn-zygisk-loader64` 有 `preloaded N/N modules`。

`zygiskd status` 的 `zygote_states:3 / inject_state:1 / hook_mode:1` 可作为参考，但不要只看它。

### 不要动 `/system/lib64`

上游做法是把 `libzygisk.so` 放进 `/system/lib64` 或改 native bridge prop，这套在 EMUI 上**不要用**：ZN
自带 loader。曾经用空 tmpfs 盖 `/system/lib64` 期待"重挂"，直接把 adb 与所有动态链接程序弄死，只能重启恢复。

## 判定"已激活"

- `wlz.py status` 依次检查 relay / magiskd / su / App / zn-daemon / 注入 / vectord / 系统桥。
- Vector 的判据是 `/data/adb/lspd/cli status --json` 的 `"success": true`；Vector 2.2 **不会**注册
  `serial_vector` 系统服务，`service list` 判据永远为假。App 主页状态格已采用该判据。
- 日志与数据：`/data/adb/lspd/log/verbose_*.log`、`modules_*.log`。

## `zn_magisk_compat` 是什么

ZN 在 Magisk 上自动生成的**临时兼容模块**，把自身运行时的挂载文件以 Magisk 模块 mount 文件的形式挂进
系统，让两套机制共存。`module.prop` 写明 `[Please DO NOT enable]`，日志里有
`zn_magisk_compat: loading mount files`。不要启用、不要删除，ZN 自己会在禁用/卸载时清理。

## App 侧

「临时 root 扩展」现在只剩「加载模块」一个通用操作：临时 root 之后新装的模块（带 `system/` 覆盖目录的）
要重启 magiskd 重跑 post-fs-data 才会 magic-mount；它不碰任何模块的 disable 标记。ZN / Vector 的开关
在模块页做，守护进程的启动由 `wlz.py root` 自动完成。主页 Zygisk / Xposed 两格只是状态显示。
