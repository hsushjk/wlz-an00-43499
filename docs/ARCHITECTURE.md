# 架构

这台机器的 root 全在用户态完成：没有 bootloader 解锁、没有 boot 镜像补丁、没有 magiskinit。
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
│        /dev/.hagisk_dev/hu (uid 0, u:r:toolbox:s0)                  │
│             └─ magiskd  /data/local/mg7/magisk                      │
│                  ├─ .magisk/alt/su        (su 客户端)               │
│                  ├─ /vendor/bin/su        (PATH 影子)               │
│                  ├─ /data/adb/modules     (模块)                    │
│                  └─ Magisk App            (com.hw.m43499)    │
│                                                                     │
│  layer 2: zn-daemon ──▶ 新 zygote（maps 里有 libzygisk）             │
│  layer 3: vectord   ──▶ system_server 里的 Vector 模块（GET_BINDER） │
└─────────────────────────────────────────────────────────────────────┘
```

## 1. 漏洞与 relay

`libexp.so` 是设备自带的 userspace 内核洞（CVE-2026-43499），通过 `LD_PRELOAD` 加载到
`sh` 进程执行。它做三件事：

1. 篡改内核对象拿到一次性的 root 执行能力，成功后留下 relay `/dev/.hagisk_dev/hu`
   （该路径编译在 payload 里，`hagisk` 只是历史命名，与 Hagisk App 无关）；
2. 把持有被改写页的进程（`cve-exp64-*`）的 `oom_score_adj` 设为 `-1000` 保护起来；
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

## 3. su 的发布与 /vendor/bin 影子

App 找 `su` 只走 `$PATH`，本机 `$PATH` 上唯一可写目录是 `/vendor/bin`：

1. 原目录是 erofs（只读），但已被一个 `/data` bind mount 覆盖，所以先把内容复制到
   `/data/local/vinimg`，再用 tmpfs 盖住 `/vendor/bin` 并回填；
2. 放入 `su` 与 `magisk` 软链；
3. **回放 SELinux 标签**：新 tmpfs 里的文件默认是 `tmpfs:s0`，init 拒绝执行 vendor HAL；
   从原始 erofs（`/mnt/verofs`）逐个 `ls -Z` 抄回标签。

第 3 步是踩过坑的：标签不对时 zygote 重启后 init 起不了 `vendor.huawei.hardware.audio.service`，
AudioFlinger 不发布，`system_server` 卡在 `AudioSystem.getParameters`，watchdog 循环杀进程。

`su` 客户端被 App 拉起时没有 `MAGISKTMP`，fork 版 `su` 会依次读 `/dev/dtag`、
`/dev/wakeup_gpio`、`/dev/.hagisk_dev/dir` 自举，再决定挂载命名空间：
如果客户端已经能看到 `MAGISKTMP`，直接用全局命名空间，避免 pty 打不开导致空 shell。

## 4. 模块

`/data/adb/magisk/util_functions.sh` 与 busybox 由 `ensure_magisk_bin()` 一次性补上
（宿主机从 APK assets 取脚本）。没有它，模块安装脚本第一行就会判定
「Please install Magisk v20.4+!」。该目录在 `/data` 上，重启也在，清了数据才需要重补。

模块安装 / 启用 / 禁用全部走 App 自带的上游实现，不需要额外适配；`.disable` 标记在
`root --mode disable` 与 App 的模块列表里都会用到。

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

见 [ZYGISK.md](ZYGISK.md)。一句话：Zygisk Next 只在 **init 拉起新 zygote** 时向其要
`libzygisk.so`，所以只能 `setprop ctl.restart zygote`；Vector 的 `vectord` 必须先于新
`system_server` 就位，否则系统桥永远建不起来。

## 7. 设计取舍

| 选择 | 原因 | 代价 |
| --- | --- | --- |
| 不改 boot / 不刷分区 | 无法解锁 BL | root 不持久，重启重来 |
| 守护在用户态自己启动 | 没有 magiskinit 路径 | 需自己维护 `MAGISKTMP`、`su` 发布、模块阶段 |
| `/vendor/bin` 用 tmpfs 影子 | `$PATH` 里唯一可写目录 | 每次 root 都要回填与回放标签 |
| App 走 `su` 子进程探测 | libsu 输出不可用 | 4 秒轮询、首帧可能显示 `?` |
| 内置 Zygisk 关闭，改用 Zygisk Next | 官方 Zygisk 依赖 magiskinit/property 注入 | 多一层模块与 zygote 重启 |