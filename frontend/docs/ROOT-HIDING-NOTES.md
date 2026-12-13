# Root 检测与隐藏引擎

本机是 HUAWEI WLZ-AN00，HarmonyOS 4.2，userspace root，没有 magiskinit 和真正的 boot 阶段。root 由 `wlz.py` 的漏洞留在 `u:r:toolbox:s0` 的 relay 上，再由 fork 的 magiskd 接管。以下是真机实测和逆向结论。

## 隐藏引擎为什么用 /proc 轮询

本机 logd 没有 `events` buffer，`am_proc_start`（tag 30014）恒为 0；内置 Zygisk 关闭时，`native/src/core/deny/logcat.cpp` 的 logcat revert 引擎从不触发，所有 App 都能看到 29 条 magisk/worker 挂载和 `/vendor/bin/su`。内核没有 `CONFIG_CONNECTOR`/`CONFIG_PROC_EVENTS`，netlink proc connector 也不可用。

`enable_whitelist()`（`native/src/core/deny/utils.cpp`，仅在 `!zygisk_enabled()` 分支）因此额外启动 `start_hide_proc_poll()`，只靠 `/proc` 轮询，不依赖任何框架：

- zygote（`u:r:zygote:s0`）和 deny target：setns 进 mnt ns 调 `revert_unmount()`。zygote 的 `/vendor/bin` 挂载是全局 `shared:56` 组的 slave（`master:56`），在它自己的 ns 里 umount 不会传播回全局。zygote 刚重启、还没 unshare 时仍与 daemon 同 ns，这时 revert 会传播回全局、删掉 root 自己的 su；`revert_zygote_ns()` 先比对 `read_ns(pid)` 和 `read_ns(getpid())`，相同就跳过，setns 之后再复核一次才 umount。
- 白名单内的 App：`restore_su_ns()` 补挂 source=`sdcard` 的 benign `/vendor/bin`，其中 su 指向 `$MAGISKTMP/.magisk/alt/su`，magisk 指向 `$MAGISKTMP/magisk`。source 不能是 `magisk`，否则会被 revert 再清掉。libsu 靠 PATH 找字面量 `su`，没有这个补挂，放行的 App 执行 `su` 只会得到 `su: inaccessible or not found`，表现就是 App 里放行了却拿不到 root。

poll 线程还有两条和本机 fuse 相关的约束：revert 前 make-private 不能带 `MS_REC`，否则会把 `/storage/emulated` 从 fuse peer group 里剥离，zygote 重启后 fuse 挂载无法迁移，永久 `Transport endpoint is not connected`；`uid < 10000` 的原生 daemon（logd 1036、lmkd 1069）不能当 deny target，它们的 unshare ns 里 `/vendor/bin` 是全局 su 层的 shared peer，revert 时 umount 会传播回全局。两条都已修在 `logcat.cpp`（commit 9197de9）。

## 授权是两处一起判

App UI 勾选一次写两处：

1. `magisk --whitelist add PKG` / `adduid UID` 写 `allowlist` / `allowlist_uid` 表；
2. `syncPolicy()` → `PolicyDao.update()` 写 `policies` 表 `SuPolicy::ALLOW`。

`allowlist` 是 native 硬门禁。`su/daemon.rs::get_su_info()` 在 3 秒缓存之前调用 `allowlist_contains_uid(uid)`（`native/src/core/deny/utils.cpp`），不在名单直接 deny；`su/db.rs::uid_granted_root()` 也先校验。只有 `policies` 行而没有 allowlist 行拿不到 root。豁免的 uid 是 root(0)、shell(2000)、webview(1053)、isolated(-1) 和管理器 `com.hw.m43499`。

## neverallow 的成因

早期说法是 ZN 的 `sepolicy.rule` 里有 `allow ... process execmem` 被 Momo 读到。这个说法不成立。

对比 stock `/vendor/etc/selinux/precompiled_sepolicy` 和 root 后的 `/sys/fs/selinux/policy`：stock 87301 条规则、0 permissive；root 后 91123 条规则、3822 permissive。新增的 3822 条全是 `permissive <domain>`，零删除，`execmem` 规则两边一致。也就是说漏洞拿到内核权限后把全系统所有 domain 设成了 permissive，让 su 和 magiskd 不被 SELinux 拦。非 root 启动时 Momo 不报 neverallow，root 后必报。

覆盖 `/sys/fs/selinux/policy` 文件（全局、zygote ns、App ns）都无效，在线把 stock 策略写进 `/sys/fs/selinux/load` 曾触发 kernel panic，改回 enforcing 会让 su 失效。内核没有 `/sys/fs/selinux/permissive` 接口（`SECURITY_SELINUX_DEVELOP` 未开），没法逐 domain 翻转。neverallow 是这套 userspace root 的固有代价，在不破坏 root 的前提下消不掉。

## Momo 4.4.1 的检测信号

来源：`libmahoshojo.so`（175984 B），用 `llvm-objdump` 和 capstone/pyelftools 逐指令逆向。字符串在 `.init_array`（175 个 `decrypt.*` 构造函数）里做单字节 XOR 解密，运行时是明文，静态按解密后的 VA 引用。全库只有一个约 0x237ec 的 `main` 状态机，没有独立函数符号。下面的地址是这个 so 的虚拟地址（first LOAD 的 vaddr 等于 offset，也是文件偏移）。

### 找到 su：PATH 遍历 + access(F_OK)

- `0xc88c–0xc8ac` `getenv("PATH")`（串 VA 0x2b830）
- `0xc8b0–0xc8b8` `strtok(path, ":")`（串 VA 0x2b82c）
- `0xc9e8–0xca10` `sprintf(buf, "%s/su", dir)` + `access(buf, F_OK)`（fmt VA 0x2b824）
- 命中置 bss flag `[0x2c6dc]` / `[0x2c6e0]`，`0x15ce0` OR 进总结果

这是纯 PATH 文件存在性检测，不读 mountinfo。mountinfo 由另一个函数（`0x8904–0x9400`）用 raw `openat` 读取，和这一项无关。`access(F_OK)` 跟随符号链接，dangling 链接会返回 -1，不置位。放行 Momo 时 PATH 里有 `/vendor/bin/su` 却不报这一项，就是因为链接目标在已 umount 的 sdcard tmpfs 里。全库没有 `faccessat`，只有 `access`（PLT 0x28b10）。

### 找到 Magisk：五组判定并存

native 同时具备以下五组判定：

| 组 | 信号 | 地址 / 字符串 |
| --- | --- | --- |
| PATH | `%s/magisk` + `access(F_OK)` | 0xc94c–0xc96c，fmt VA 0x2b818 |
| mountinfo | 扫 `/adb/modules/`、`upperdir=`、`/data/adb/`、`/dev/root` | 函数 0x8904–0x9400，串 VA 0x2b9c0/0x2b9a0/0x2b918/0x2b9d0 |
| maps | 扫路径前缀 + `libriru`/`base.apk`/`base.odex` | 函数 0x9470–0xa100 |
| 固定文件 | `/sdcard/Download/magisk_patched.img`、`/sdcard/TWRP`、`/data/system/taichi` 等 | 0xf000–0xf400、0x10f90、0x11154 |
| 属性值 | `strstr(propval, "magisk")` | 0x118e0–0x118fc，串 VA 0x2bb20 |

各组的结果都写进同一块 bss flag（0x2c6c0–0x2c6ec），由 `0x15ce0–0x15e2c` OR 汇总。UI 的项索引到 flag 的映射在混淆 DEX/资源里没解开，无法确定 UI 那条"找到 Magisk"由哪一组触发。结合 A/B（mountinfo 清空后仍不报），mountinfo 那组参与度下降，其余组至少其一参与。

明确排除的是 `/proc/net/unix` abstract socket（全库无此串）、`faccessat`（未导入）和 maps 里搜 `libmagisk.so`（串表里没这个串）。

### ART 参数

- `0x115a4–0x115c8` `__system_property_get("dalvik.vm.dex2oat-flags")`（串 VA 0x2bb60）
- `0x1165c–0x1166c` `strstr(propval, "inline-max-code-units=")`（串 VA 0x2bb40）
- 结果放 bss flag `[0x2c6e4]`
- 另有一条基于进程 cmdline 的同类检查（`0x11694–0x116b4` + `0x170ec` 的 `openat`，串 `dex2oat-cmdline`/`inline-max-code-units`）

这与 `wlz.py stop` 删掉该 prop 后该项消失吻合。

### 证据强度

| 检测项 | 信号 | 强度 |
| --- | --- | --- |
| 找到 su | `getenv("PATH")` + `strtok(":")` + `access("%s/su",F_OK)` | 确认 |
| su 符号链接为何不报 | `access` 跟随符号链接，目标不存在返回 -1 | 逻辑确认，设备链接目标状态为推断 |
| 找到 Magisk | 五组信号各自确认，哪组对应 UI 项 | 组确认，映射未确定 |
| Magisk socket / faccessat | 不存在 | 静态排除 |
| ART 参数 | `system_property_get` + `strstr("inline-max-code-units=")` | 确认 |

真机 Momo 4.4.1 用 uiautomator 文字 dump（不是截图）核对过：放行和撤销 Momo 两种状态下，详情里都只有 neverallow 一项。
