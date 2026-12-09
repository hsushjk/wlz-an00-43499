# Zygisk Next 与 Vector（Xposed）

本机没有 magiskinit，官方 Zygisk 无法注入，所以 Zygisk 由 [Zygisk Next](https://github.com/Dr-TSNG/ZygiskNext)
（ZN）在用户态完成；Xposed 由 [Vector](https://github.com/JingMatrix/Vector) 在 Zygisk 之上提供。
两层都只在 **zygote 重启**时生效，`wlz.py zygisk` / `wlz.py xposed` 把顺序和校验都封装好了。
模块列表的「zygisk 未启用，此模块暂停加载」判据在 fork 里已改成看 `zn-daemon` 是否在跑，
不会再误报。

## Zygisk Next 的注入机制

- 模块目录：`/data/adb/modules/zygisksu`，含 `post-fs-data.sh`、`service.sh`、`lib64/libzygisk.so`、
  `bin/zygiskd64`（packed，静态字符串很少）。
- `post-fs-data.sh` 只负责启动 `zn-daemon`；负责在 zygote 诞生时注入 loader 的是 daemon 的
  **zygote monitor**，由 `service.sh` 通过 `zygiskd service-stage` 启动（`ZYGISK_ENABLED=1`
  时 service.sh 会跳过它，所以别手动导出这个变量）。
- 没有 monitor 时，`zygiskd status` 会显示 `inject_state:4`，重启 zygote 也不会注入（daemon
  看起来活着，但没人接住 zygote 的 spawn）。
- **起 daemon 时不要给它传运行时环境**：`ZYGISK_ENABLED=1` / `KLOG_ENABLED=1` 会让
  `post-fs-data.sh` 起出来的 `zn-daemon` 永远拉不起 monitor（`service-stage` 静默退出，
  `inject_state` 停在 4）；`MAGISKTMP` 继承进来同样有副作用。正确写法就是下面配方的
  `MODDIR=... sh post-fs-data.sh`，与开机路径一致（App 内嵌脚本 2026-12-05 已按此修正并实测）。
- **只有新拉起的 zygote 会注入**：`ctl.restart zygote` / `stop; start` 都可以；`zygote_secondary`
  单独重启不会。
- **模块是否在模块页启用**：`zygisksu` / `zygisk_vector` 现在是用户在 Magisk App 里自刷官方 zip 安装的
  普通模块。如果模块被禁用（有 `/data/adb/modules/zygisksu/disable`），`zygisk` 会直接提示去 App 里启用，
  不会替你改状态。禁用时 zygote maps 里永远没有 `libzygisk`，`znctl status` 可能看着正常——这是假故障。

### 正确配方（`wlz.py zygisk` 与 App 的启动按钮做的事）

```sh
# 前提：ZN 模块已在 Magisk App 里刷入并启用（不再由脚本安装/清 disable）
killall -9 zn-daemon
MODDIR=/data/adb/modules/zygisksu sh /data/adb/modules/zygisksu/post-fs-data.sh   # daemon（不要带 ZYGISK_ENABLED/KLOG_ENABLED/MAGISKTMP）
nohup setsid /data/adb/modules/zygisksu/bin/zygiskd service-stage &              # monitor（放后台）
setprop ctl.restart zygote
```

顺序不能乱：先起 **daemon**，再起 **monitor**，最后才重启 zygote；顺序错或漏掉
monitor 都会得到 `inject_state:4` 且不注入。

### 判定标准（三条同时满足）

1. `pidof zn-daemon` 有输出；
2. 新 zygote 的 `/proc/<pid>/maps` 里有 `libzygisk`（`wlz.py zygisk` 会逐个数）；
3. `logcat | grep zn-zygisk-loader64` 有 `preloaded N/N modules`。

`zygiskd64 status` 的 `zygote_states:3 / inject_state:1 / hook_mode:1` 可作为参考，但不要只看它。

### 不要动 `/system/lib64`

上游做法是把 `libzygisk.so` 放进 `/system/lib64` 或改 native bridge prop。这套在 EMUI 上
**不要用**：ZN 自带 loader，zygote 只需被要一次 loader。曾经用空 tmpfs 盖 `/system/lib64`
期待「重挂」的尝试直接把 adb 与所有动态链接程序弄死（只有内核和静态二进制还能跑），
只能重启恢复。发布流程里不做任何 `/system` 覆盖。

## 叠加 Vector（Xposed）

模块目录 `/data/adb/modules/zygisk_vector`（用户从官方 zip 刷入，含 `zygisk/arm64-v8a.so`、
`daemon.apk`、`manager.apk`、`service.sh`）。官方 `service.sh` 用
`unshare --propagation slave -m` 起 `vectord` 并设 `LSPD_DIR`。

**唯一的兼容点**：本机 `/system/bin/unshare`（toybox）不支持 `--propagation`，但 Magisk 自带 busybox
的 `unshare` 支持。启动脚本把 `/data/local/mg7/.magisk/busybox` 加进 `PATH` 即可让官方脚本原样运行，
**不需要改模块文件**。`wlz.py xposed` 和 App 的启动按钮都已按此处理。

`wlz.py xposed` 的顺序：

1. `zn_up()`（同上，保证 ZN 已就绪）；
2. `kill -9 $(pidof vectord)`，`PATH=/data/local/mg7/.magisk/busybox:$PATH`（见上），然后
   `cd / && sh /data/adb/modules/zygisk_vector/service.sh`
   （**必须绝对路径**：脚本开头 `cd "${0%/*}"`，相对路径会失败）；
3. `setprop ctl.restart zygote`：Zygisk 注入与 Vector 一起进入新的 zygote / system_server；
4. 校验：`/data/adb/lspd/cli status --json` 返回 `"success": true`，logcat 出现
   `D/VectorZygiskBridge onTransact: action=GET_BINDER callerUid=...`。

**顺序**：`vectord` 必须在 system_server 之前就位。先起框架、后起 daemon 会得到
`E/VectorDaemon: No Vector module reached system_server`，管理器一直显示「未激活」。

判定「已激活」以 `cli status` 为准；Vector 2.2 **不会**在 `service list` 里注册 `serial_vector`，
用旧判据永远为假。App 主页 Xposed 状态格已改为该判据。

日志与数据：

```
/data/adb/lspd/cli status --json      # 状态（success=true 即健康）
/data/adb/lspd/log/verbose_*.log      # 系统桥 OnTransact、模块加载
/data/adb/lspd/log/modules_*.log      # 各模块加载细节
```

## `zn_magisk_compat` 是什么

ZN 在 Magisk 上自动生成的**临时兼容模块**：把自身运行时的挂载文件以 Magisk 模块 mount 文件
的形式挂进系统，让 Magisk 的模块机制与 ZN 的 Zygisk 实现共存。`module.prop` 写明
`[Please DO NOT enable] Temporary generated module of ZN`，日志里每 boot 有
`zn_magisk_compat: loading mount files`。不要启用、不要删除，ZN 自己会在禁用/卸载时清理。

## App 侧

设置 → 「临时 root 扩展」提供三行：

| 行 | 等价操作 |
| --- | --- |
| 加载模块 | 重启 magiskd 重跑 post-fs-data（不动模块启用状态） |
| 启动 Zygisk（Zygisk Next） | 上面的正确配方 |
| 启动 Zygisk + Xposed 框架 | 配方 + `service.sh`（带 busybox PATH）+ 再重启 zygote |
| 停止 Zygisk / 框架 | 杀掉 `zn-daemon` 与 `vectord`，下次重启 zygote 生效；不改模块启用状态 |

两个模块由用户在模块页刷官方 zip 安装/启用/移除，App 不再内置或隐藏它们。

执行是脱离 App 的（reboot 会把 App 自己杀掉），日志在 `/data/local/tmp/hw_layers.log`。
主页 Zygisk/Xposed 两格只是状态显示，不触发这些操作。
