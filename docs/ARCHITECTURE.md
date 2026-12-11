# 架构

root 在用户态完成、没有 magiskinit。
下面按链路自上而下说明每一环为什么必须存在，以及它依赖的内核/SELinux 事实。

## 总览

```
┌──────────────────────────────────────────────────────────────────────┐
│ host: tools/wlz.py                                                  │
│   adb push payload → LD_PRELOAD 执行 → 等 relay → 部署 daemon → su   │
└───────────────────────────────┬──────────────────────────────────────┘
                                │ adb
┌───────────────────────────────▼──────────────────────────────────────┐
│ device                                                              │
│                                                                     │
│  sh (u:r:shell:s0)                                                  │
│   └─ libexp.so  ──CVE-2026-43499──▶  root relay                     │
│        /dev/.hwroot_dev/hu (uid 0, u:r:toolbox:s0)                  │
│             └─ magiskd  /data/local/mg7/magisk                      │
│                  ├─ .magisk/alt/su        (su 客户端)               │
│                  ├─ /vendor/bin/su        (PATH 影子)               │
│                  ├─ /data/adb/modules     (模块)                    │
│                  └─ Magisk App            (com.hw.m43499)    │
│                                                                     │
│  root 后自动重载所有已启用模块的 service.sh + 重启 zygote：          │
│    zn-daemon ──▶ 新 zygote（maps 里有 libzygisk）                    │
│    vectord   ──▶ system_server 里的 Vector 模块（GET_BINDER）        │
└─────────────────────────────────────────────────────────────────────┘
```

## 1. 漏洞与 relay

`libexp.so` 是设备自带的 userspace 内核洞（CVE-2026-43499），通过 `LD_PRELOAD` 加载到
`sh` 进程执行：

1. 篡改内核对象拿到一次性的 root 执行能力，成功后留下 relay `/dev/.hwroot_dev/hu`
   （该路径编译在 payload 里）；
2. 把持有被改写页的进程（`cve-exp64-*`）的 `oom_score_adj` 设为 `-1000` 保护；
3. 进程退出后**自删** `/data/local/tmp/stub/libexp.so`（正常行为，不是脚本错误）。

`wlz.py` 以固定环境变量调用它：

| 变量 | 作用 |
| --- | --- |
| `ROOTSVC=1 SVC_SID=73 ...` | 让 payload 把 root 能力投递到 service 上下文 |
| `HW_TSEC_INPLACE=1` | 把 `cred->security` 写回内核自己的 24 字节 slab 对象（稳定性加固，见 STABILITY.md） |
| `EXPLOIT_ATTEMPTS=8` | 单次执行内的重试次数 |
| `TMPDIR=/data/local/tmp/stub` | payload 自己的临时目录 |

**域**：relay 落在 `u:r:toolbox:s0`。工具链所有 root 进程（magiskd、su、模块脚本）都继承这个域，
它比 `su` 域窄：能读大部分系统文件、能改 `/data`，但访问 `untrusted_app` 数据目录需要显式策略。

## 2. 没有 magiskinit 的 magiskd

上游 Magisk 的启动依赖 magiskinit 在 ramdisk 里 `2rd` / `preinit`。本机没有可写的 boot ramdisk，
所以由 fork 的守护进程（`native/src/core/daemon.rs`）自己完成启动：

| 上游由 magiskinit 做 | fork 的 daemon 自己做 |
| --- | --- |
| 建 `/data/adb/magisk`、`.magisk/`、`MAGISKTMP` | `daemon_entry()` 里 `mkdir` + `chcon u:object_r:magisk_file:s0`，把 `MAGISKTMP` 写回环境 |
| 发布 `su` 到 `MAGISKTMP/su` | `hw_install_su()` 复制自身到 `.magisk/bin/su`，再发布 `.magisk/alt/su`（0755） |
| 跑 `post-fs-data` / `late_start` 模块脚本 | `hw_auto_stage()` 在 daemon 起来后补跑这两个阶段 |
| 开机时写版本信息 | `hw_info` 表 + App 侧读取，见第 5 节 |

安全模式只看按键组合（`key_combo`），不再因为 `boot_cnt` 累计而永久进安全模式；`is_client()`
除自身 inode 外还认 `su` 的 inode 与 `/proc/<pid>/cmdline` 里的 `su`，并在 `cred.uid < 10000`
时放行普通 App 作为客户端——真正的 root 授权仍由 `policies` 表决定。

## 3. su 的发布与 /vendor/bin

App 找 `su` 只走 `$PATH`，本机 `$PATH` 上唯一可写目录是 `/vendor/bin`：

1. 原目录是 erofs（只读），但已被一个 `/data` bind mount 覆盖，所以先把内容复制到
   `/data/local/vinimg`，再用 tmpfs 盖住 `/vendor/bin` 并回填；
2. 放入 `su` 与 `magisk` 软链；
3. **回放 SELinux 标签**：新 tmpfs 里的文件默认是 `tmpfs:s0`，init 拒绝执行 vendor HAL；
   从原始 erofs（`/mnt/verofs`）逐个 `ls -Z` 抄回标签。

第 3 步是踩过坑的：标签不对时 zygote 重启后 init 起不了 `vendor.huawei.hardware.audio.service`，
AudioFlinger 不发布，`system_server` 卡在 `AudioSystem.getParameters`，watchdog 循环杀进程。

`su` 客户端被 App 拉起时没有 `MAGISKTMP`，fork 版 `su` 会依次读 `/dev/dtag`、
`/dev/wakeup_gpio`、`/dev/.hwroot_dev/dir` 自举，再决定挂载命名空间：
如果客户端已经能看到 `MAGISKTMP`，直接用全局命名空间，避免 pty 打不开导致空 shell。

## 4. 模块

`/data/adb/magisk/util_functions.sh` 与 busybox 由 `ensure_magisk_bin()` 一次性补上
（宿主机从 APK assets 取脚本）。没有它，模块安装脚本第一行就会判定
「Please install Magisk v20.4+!」。该目录在 `/data` 上，重启也在，清了数据才需要重补。

模块安装 / 启用 / 禁用全部走 App 自带的上游实现，不需要额外适配；`.disable` 标记在
`root --mode disable` 与 App 的模块列表里都会用到。

## 4.5 白名单隐藏（Shamiko 式）

此分支已彻底移除原版 Magisk 的 denylist（排除列表），白名单是唯一的隐藏机制：
**默认对所有 App 隐藏，只有名单里的包能看到 root**。入口是 fork C++ hide 引擎
`native/src/core/deny/utils.cpp` 的 `is_deny_target()`——两条 unmount 路径都汇聚到它：

| 路径 | 触发 |
| --- | --- |
| `logcat.cpp` 的 `am_proc_start` 事件 | 每个新 App 进程启动时 fork，setns 进它的 mnt ns 调 `revert_unmount()` |
| Zygisk `get_process_info()` → `update_deny_flags()` | 置 `ProcessOnDenyList`/`DenyListEnforced`，`zygisk_should_load_module()` 据此不加载模块 |

白名单模式在 `is_deny_target()` 开头反转判定：uid 的 app_id < 10000（root / shell / 系统 uid）
恒返回 false，普通 App 返回 `!whitelist_contains(uid)`。`update_deny_flags()` 同时置
`DenyListEnforced`（内部 flag 名保留以兼容 Zygisk 公开 API），保证两条路径都生效。
名单存在 `allowlist(package_name, process)` 表（schema 16 复合主键，`process=''` = 整包），
由 `magisk --whitelist ...` 经原生 socket CLI 管理（Rust 只做参数透传，内部符号
`denylist_*` / `RequestCode::DENYLIST` 保留以兼容 cxx bridge）。DB schema 15 删除旧
`denylist` 表；schema 16 重建 allowlist 加 process 列，v15 行迁为 `process=''`。

进程级判定：`whitelist_contains(uid, process)` 先查整包规则（`process=''` 命中即放行），
否则要求进程名精确匹配。process 来源是 logcat `am_proc_start`(tag 30014) 的 process_name
（本机 ZN 独立注入下唯一生效路径）与 Zygisk `GetInfo` 的 nice_name。su 闸门
`allowlist_contains_uid()` 仍按 uid 判定（任一条目即开），可见性才按进程细分。

**su 授权闸门**（`utils.cpp::allowlist_contains_uid()`，经 cxx bridge 暴露给 Rust）：
白名单不只是隐藏开关，还是 su 授权的硬约束。`su/daemon.rs::get_su_info()` 在 3 秒缓存
之前调用它——不在白名单的 uid 直接 `SuInfo::deny`；`su/db.rs::uid_granted_root()` 同步
校验 Zygisk 的 `ProcessGrantedRoot` flag。因此仅写 `policies` 而不进 `allowlist` 拿不到
root，绕过 App 直接调 `su` 也一样。管理器与 `is_exempt_sys_uid()` 保留豁免：
root(0)/shell(2000)/webview(1053)/isolated(-1)，其余 `uid < 10000` 的厂商系统签名应用
（如天际通 uid 5525）不再豁免，需进 allowlist 才能拿 su、才能看到 root。
App 的「访问权限」tab 一次勾选同时写 `allowlist` + `policies`，即建立在这个硬闸门之上。

继承了原 deny 引擎的底层能力并针对白名单修正：
① whitelist 引擎自身启动 logcat 线程，不依赖任何 denylist 开关；
② `logcat.cpp` 对 isolated service（UID 90000）原本因父进程不在 `zygote_map` 而跳过，
现补上 `app_zygote` 的 mnt ns 作为参照；
③ zygote 重启时重建 allowlist 缓存并清理已卸载包，避免 UID 变化导致的陈旧项。
启用时杀掉 usap/app_zygote，让隐藏对已缓存进程立即生效。

**`/proc` 轮询引擎（本机必需）**：本机 logd 没有 `events` buffer，`am_proc_start` 恒为 0，
且内置 Zygisk 关闭，上表两条触发路径实际上都不会触发。`hide_proc_poll()`
（`native/src/core/deny/logcat.cpp`）每秒扫 `/proc`，managed by `start_hide_proc_poll()`
（`utils.cpp::enable_whitelist()`，仅在 `!zygisk_enabled()` 时启动），完成两件事：

| 目标 | 动作 | 为什么安全 |
| --- | --- | --- |
| zygote / 白名单外 App | setns 进其 mnt ns 调 `revert_unmount()` | zygote 的 `/vendor/bin` 是全局 `shared:56` 的 slave，umount 不传播回全局；对 zygote 还要跳过与 daemon 同 ns 的重启窗口，否则会删掉 root 自己的 su |
| 白名单内 App | `restore_su_ns()` 补挂 source=`sdcard` 的 benign `/vendor/bin` | libsu 靠 PATH 找字面量 `su`，source 不能用 `magisk`（会被 revert 清掉）；补挂后放行 App 能提权，同时 magisk/worker 挂载仍被清 |

这样无需 Zygisk/XP 也能覆盖短命检测进程（它们从已清理的 zygote fork 出来即继承干净视图），
同时放行 App 照常拿 root。

**局限**：只隐藏「可见性」类特征。SELinux permissive/neverallow（root 把全系统 3822 个
domain 设为 permissive 的固有结果）、常驻进程自身的 maps、root 目录全局存在这三类是硬伤，
白名单解决不了（见 TROUBLESHOOTING.md）。

## 5. App 侧

- **运行环境检查**：上游要求 `/data/adb/magisk` 那套文件齐全，本机凑不齐，所以 fork 在
  `Env` 初始化时跳过该检查，并只信任 `magisk -v` / `-V` 的输出。
- **root 状态**：libsu 的 `newJob().exec()` 拿不到 stdout/stderr，只有退出码；fork 用反射
  重置 libsu 的 root 缓存，并在超时后重试。
- **状态四格**：Ramdisk / SELinux / Zygisk / Xposed 每 4 秒刷新一次，探测走 `su` 子进程
  （`ProcessBuilder`），不依赖 libsu 的输出捕获。
- **Zygisk 判定**：`pidof zn-daemon` 有输出即视为可用（内置 Zygisk 开关在本机必须关闭）。
- **Xposed 判定**：`/data/adb/lspd/cli status --json` 里 `"success": true`；Vector 2.2 不注册
  `serial_vector` 系统服务，`service list` 判据永远为假。

## 6. Zygisk 与 Vector

见 [ZYGISK.md](ZYGISK.md)：Zygisk Next 只在 **init 拉起新 zygote** 时向其要
`libzygisk.so`，所以只能 `setprop ctl.restart zygote`；Vector 的 `vectord` 必须先于新
`system_server` 就位
