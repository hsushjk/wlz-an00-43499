# Root / 隐藏引擎实测笔记（本机：HUAWEI WLZ-AN00，userspace root）

本机没有 magiskinit、没有真正的 boot 阶段，root 由 `wlz.py` 的 userspace exploit
留在 `u:r:toolbox:s0` 的 relay 上，再由 fork 的 magiskd 接管。以下都是 2026-12-11
真机实测结论，与早期基于 ZN/Zygisk 的推断不同，以此为准。

## 1. 隐藏触发：不能依赖 logcat events / Zygisk / XP

本机 logd **没有 `events` buffer**，`am_proc_start`（tag 30014）恒为 0；
内置 Zygisk 关闭时 `native/src/core/deny/logcat.cpp` 的 logcat revert 引擎从不触发，
所有 App 都会看到 29 条 magisk/worker 挂载和 `/vendor/bin/su`。
内核 `CONFIG_CONNECTOR`/`CONFIG_PROC_EVENTS` 未设置，netlink proc connector 也不可用。

因此 `enable_whitelist()`（`native/src/core/deny/utils.cpp`，仅在 `!zygisk_enabled()`
分支）额外启动 `start_hide_proc_poll()`，纯 `/proc` 轮询，不依赖任何框架：

- **zygote**（`u:r:zygote:s0`）与 deny target：setns 进 mnt ns 调 `revert_unmount()`。
  zygote 的 `/vendor/bin` 挂载是全局 `shared:56` 组的 **slave**（`master:56`），
  在其 ns 里 umount 不传播回全局。
  关键陷阱：zygote 刚重启、尚未 unshare 时仍与 daemon 同 ns，此时 revert 会传播回全局、
  删掉 root 自己的 su。`revert_zygote_ns()` 必须比对 `read_ns(pid)` 与 `read_ns(getpid())`，
  相同则跳过；setns 后再复核一次才 umount。
- **白名单内 App**：`restore_su_ns()` 补挂 source=`sdcard` 的 benign `/vendor/bin`
  （su→`$MAGISKTMP/.magisk/alt/su`，magisk→`$MAGISKTMP/magisk`）。
  source 不能是 `magisk`，否则会被 revert 再次清掉。libsu 靠 PATH 找字面量 `su`，
  没有这个补挂，放行的 App 执行 `su` 只会得到 `su: inaccessible or not found`——
  表现就是"App 里放行了却拿不到 root"。

## 2. 授权是双门禁（`policies` + `allowlist`）

App UI 勾选一次会写两处：

1. `magisk --whitelist add PKG` / `adduid UID` → `allowlist` / `allowlist_uid` 表；
2. `syncPolicy()` → `PolicyDao.update()` → `policies` 表 `SuPolicy::ALLOW`。

`allowlist` 是 native 硬门禁：`su/daemon.rs::get_su_info()` 在 3 秒缓存之前调用
`allowlist_contains_uid(uid)`（`native/src/core/deny/utils.cpp`），不在名单直接 deny；
`su/db.rs::uid_granted_root()` 同样先校验。只有 `policies` 行而没有 allowlist 行拿不到 root。
豁免：root(0)/shell(2000)/webview(1053)/isolated(-1)/管理器 `com.hw.m43499`。

## 3. neverallow 的真实成因（推翻旧结论）

旧说法："ZN 的 `sepolicy.rule` 里 `allow ... process execmem` 被 Momo 读到"。
实测证伪：

- 严格 diff stock `/vendor/etc/selinux/precompiled_sepolicy`（非 root 时内核所用策略）
  与 root 后 `/sys/fs/selinux/policy`：
  stock 87301 条规则、**0 permissive**；root 后 91123 条规则、**3822 permissive**。
  新增的 3822 条全是 `permissive <domain>`，零删除；`execmem` 规则两边完全一致。
  即 exploit 拿到内核权限后把全系统所有 domain 设成 permissive，以保证 su/magiskd 不被 SELinux 拦。
- 非 root 启动（stock 策略）Momo 不报 neverallow，root 后必报——与用户观察一致。
- `/vendor/etc/selinux/precompiled_sepolicy` 就是"干净策略"参考（比 live 小 720 字节）。
- 覆盖 `/sys/fs/selinux/policy` 文件（全局 / zygote ns / App ns）**均无效**；
  Momo 4.4.1 native 库（全字符串 255 key XOR 暴力解码 + dynsym）没有 sepolicy 解析器、
  没有 libsepol，只读 `/sys/fs/selinux/enforce` 与 `getxattr("security.selinux")`。
- 在线把 stock policy 写进 `/sys/fs/selinux/load` 曾触发 kernel panic；且改回 enforcing
  会让 su 直接失效。内核无 `/sys/fs/selinux/permissive` 接口（`DEVELOP` 未开），
  无法逐 domain 翻转。

结论：neverallow 是这套 userspace-root（全局 permissive）的固有代价，
与 ZN/execmem/某个 App 是否授权无关，也不能在不破坏 root 的前提下消除。
它落在用户最初目标"除 neverallow 外继续隐藏"的边界内。

## 4. Momo 4.4.1 三条检测各对应什么信号（native 静态逆向铁证）

来源：`libmahoshojo.so`（175,984 B）用 `llvm-objdump` + capstone/pyelftools 逐指令逆向。
字符串在 `.init_array`（175 个 `decrypt.*` 构造函数）里单字节 XOR 解密，运行时明文，
静态按解密后 VA 引用。全库只有一个 ~0x237ec 的 `main` 状态机（无独立函数符号）。
下列地址均为该 so 的虚拟地址（first LOAD 的 vaddr==offset，也即文件偏移）。

### 4.1 "找到可执行程序 su" = PATH 遍历 + access(F_OK)，NOT mountinfo

- `0xc88c–0xc8ac` `getenv("PATH")`（串 VA 0x2b830）；
- `0xc8b0–0xc8b8` `strtok(path, ":")`（串 VA 0x2b82c raw `80 ba` xor 0xba = `:`）；
- `0xc94c–0xc96c` `sprintf(buf, "%s/magisk", dir)` + `access(buf, F_OK)`（fmt VA 0x2b818）；
- `0xc9e8–0xca10` `sprintf(buf, "%s/su", dir)` + `access(buf, F_OK)`（fmt VA 0x2b824）；
- 命中置 bss flag `[0x2c6dc]` / `[0x2c6e0]`，`0x15ce0` OR 进总结果。

**铁证：纯 PATH 文件存在性检测，不读 mountinfo。** mountinfo 由另一个函数
`0x8904–0x9400` 用 raw `openat`（`mov x8,#0x38; svc #0`）读取，与此项无关。
`access(F_OK)` 会跟随符号链接——所以 benign PATH su 若是 dangling 链接
（`/vendor/bin` 被 revert 后目标不存在）就返回 -1，不置位。这解释了实测：
放行 Momo 时 PATH 里有 `/vendor/bin/su` 却不报该项（链接目标在已 umount 的 sdcard tmpfs 里）。
全库无 `faccessat`，只有 `access`（PLT 0x28b10）。

### 4.2 "找到 Magisk" = 5 组判定并存（哪组对应 UI 项无法静态唯一坐实）

native 同时具备以下 magisk 判定，每组都有铁证地址：

| 组 | 信号 | 地址 / 字符串 |
| --- | --- | --- |
| (a) | PATH 里 `%s/magisk` + `access(F_OK)` | 0xc94c–0xc96c，fmt VA 0x2b818 |
| (b) | mountinfo 扫 `/adb/modules/`、`upperdir=`、`/data/adb/`、`/dev/root` | 函数 0x8904–0x9400，串 VA 0x2b9c0/0x2b9a0/0x2b918/0x2b9d0 |
| (c) | maps 扫路径前缀 + `libriru`/`base.apk`/`base.odex` | 函数 0x9470–0xa100 |
| (d) | 固定文件 `access`：`/sdcard/Download/magisk_patched.img`、`/sdcard/TWRP`、`/data/system/taichi` 等 | 0xf000–0xf400、0x10f90、0x11154 |
| (e) | 属性值里 `strstr(..., "magisk")` | 0x118e0–0x118fc，串 VA 0x2bb20（xor 0x97） |

**明确排除**：`/proc/net/unix` abstract socket（全库无此串，历史笔记的 socket 猜测不成立）、
`faccessat`（未导入）、maps 里搜 `libmagisk.so`（串表无此串）。

诚实结论：这 5 组各自是铁证，但结果都写进同一块 bss flag（0x2c6c0–0x2c6ec）由
`0x15ce0–0x15e2c` OR 汇总，UI 的 `App.get(i)` 索引→flag 映射在混淆 DEX/资源里没解开，
**无法静态唯一坐实"UI 那条'找到 Magisk'由哪一组触发"**。结合 A/B（mountinfo 清空后仍不报），
(b) 参与度下降；(a)/(d)/(e) 至少其一参与——此项标为**推断**。

### 4.3 "ART 参数异常" = system_property_get + strstr（铁证）

- `0x115a4–0x115c8` `__system_property_get("dalvik.vm.dex2oat-flags")`（串 VA 0x2bb60）；
- `0x1165c–0x1166c` `strstr(propval, "inline-max-code-units=")`（串 VA 0x2bb40）；
- 结果放 bss flag `[0x2c6e4]`；
- 另有第二条基于进程 cmdline 的同类检查（`0x11694–0x116b4` + `0x170ec` 内 `openat`，
  串 "dex2oat-cmdline"/"inline-max-code-units"）。

与实测"`wlz.py stop` 删掉该 prop 后该项消失"完全吻合。

### 4.4 证据强度汇总（诚实版）

| 检测项 | 信号 | 强度 |
| --- | --- | --- |
| 找到 su | `getenv("PATH")` + `strtok(":")` + `access("%s/su",F_OK)` | **铁证** |
| su symlink 为何不报 | `access` 跟随符号链接，dangling/目标不存在 → -1 | 逻辑铁证 / 设备链接目标状态为推断 |
| 找到 Magisk | 5 组信号各自铁证；"哪组=UI 项" | 组铁证 / 映射**无法坐实** |
| Magisk socket / faccessat | 不存在 | **静态排除** |
| ART 参数 | `system_property_get` + `strstr("inline-max-code-units=")` | **铁证** |
