# 实现细节与排障

这份文档展开说明 root 链路、Zygisk/Vector 的加载、稳定性处理和常见问题。快速开始和命令用法见根目录 README。

## 架构

root 在用户态完成，没有 magiskinit。链路自上而下：

```
host: tools/wlz.py
  adb push payload → LD_PRELOAD 执行 → 等 relay → 部署 daemon → su
        │ adb
device:
  sh (u:r:shell:s0)
   └─ libexp.so  ──CVE-2026-43499──▶  root relay /dev/.hwroot_dev/hu (uid 0, u:r:toolbox:s0)
        └─ magiskd  /data/local/mg7/magisk
             ├─ .magisk/alt/su        su 客户端
             ├─ /vendor/bin/su        PATH 影子
             ├─ /data/adb/modules     模块
             └─ Magisk App            com.hw.m43499
  root 后自动重载所有已启用模块的 service.sh：
    zn-daemon / zygisk-ptrace64 ──▶ 新 zygote（maps 里有 libzygisk）
    vectord ──▶ system_server 里的 Vector 模块
```

### 漏洞与 relay

`libexp.so` 利用设备自带的用户态内核漏洞（CVE-2026-43499），以 `LD_PRELOAD` 加载到 `sh` 执行，篡改内核对象拿到一次性 root 能力，留下 relay `/dev/.hwroot_dev/hu`。relay 路径编译在 payload 里。持有被改写页的进程（`cve-exp64-*`）`oom_score_adj` 设为 `-1000`，退出后会自删 `/data/local/tmp/stub/libexp.so`。

`wlz.py` 传给 payload 的环境变量：

- `ROOTSVC=1 SVC_SID=73 SVC_FINAL_INIT=1 SVC_CTX_NAME=off`
- `HW_TSEC_INPLACE=1`
- `EXPLOIT_ATTEMPTS=8`
- `TMPDIR=/data/local/tmp/stub`

relay 和所有 root 进程落在 `u:r:toolbox:s0`：能读大部分系统文件、能改 `/data`，但访问 `untrusted_app` 数据目录需要显式策略。

### 没有 magiskinit 的 magiskd

上游靠 magiskinit 在 ramdisk 里完成 `2rd`/`preinit`，本机没有可写 ramdisk。fork 的 `native/src/core/daemon.rs` 自己做这些事：建 `/data/adb/magisk`、`.magisk`、`MAGISKTMP` 并写回环境；`hw_install_su()` 发布 `.magisk/alt/su`（0755）；`hw_auto_stage()` 补跑 post-fs-data 和 late_start；`hw_info` 表写版本信息供 App 读。安全模式只看按键组合，不再因 `boot_cnt` 累计永久进入。

### su 与 /vendor/bin

App 找 `su` 只走 `$PATH`，本机唯一可写目录是 `/vendor/bin`。原目录是只读 erofs，但被 `/data` bind mount 覆盖。做法是先把内容复制到 `/data/local/vinimg`，用 tmpfs 盖住 `/vendor/bin` 并回填 `su`/`magisk` 软链，再从原始 erofs（`/mnt/verofs`）逐个 `ls -Z` 回放 SELinux 标签。标签不对会导致 zygote 重启后 audio HAL 起不来、`system_server` 卡死。

su 客户端被拉起时没有 `MAGISKTMP`，fork 版会读 `/dev/dtag` 自举。客户端已能看到 `MAGISKTMP` 时直接用全局命名空间，避免 pty 打不开。

### 模块

`/data/adb/magisk/util_functions.sh` 与 busybox 由 `ensure_magisk_bin()` 从 APK assets 一次性补上，否则模块安装会报 `Please install Magisk v20.4+!`。安装、启用、禁用走 App 自带的上游实现。模块文件的 REPLACE/REMOVE/SKIP 语义见[模块文件覆盖](MODULE-OVERLAY.md)。

### 白名单隐藏

核心是 `/proc` 轮询引擎：本机 logd 没有 events buffer、`am_proc_start` 恒为 0，原 logcat revert 引擎不触发。引擎对 zygote 和白名单外的 App 清挂载，对白名单内的 App 补挂 benign `/vendor/bin`。详见[Root 检测与隐藏引擎](../../frontend/docs/ROOT-HIDING-NOTES.md)。

### App 状态刷新

SELinux、模块、Zygisk 三格每 4 秒刷新，探测走 `su` 子进程（`ProcessBuilder`），不依赖 libsu 的输出捕获。本机 libsu 缓存的 root shell 可能"成功但空流"。

## Zygisk 与 Vector

本机没有 magiskinit，官方 Zygisk 无法注入，所以 Zygisk 由用户装的用户态模块提供，Xposed 由 [Vector](https://github.com/JingMatrix/Vector) 在 Zygisk 之上提供。两者都是普通 Magisk 模块，开关在模块页做，`root` 自动重载。

临时 root 没有真正的开机阶段：magiskd 启动会跑一次 post-fs-data（ZN 的 `post-fs-data.sh` 由此起 daemon），但 service 阶段不自动跑，而 ZN 的 zygote monitor、Neo 的 tracer、Vector 的 `vectord` 都在各自 `service.sh` 里启动。所以 `root` 完成后会杀旧 `vectord`（旧实例占着控制 socket 会让新 daemon 无法注入 system_server），遍历 `/data/adb/modules/*` 执行每个已启用模块的 `service.sh`，再拉起隐藏引擎。

| | Zygisk Next 1.5.3 | NeoZygisk 2.4 |
| --- | --- | --- |
| 守护 | `zn-daemon`（zygiskd64 + zygote monitor） | `zygisk-ptrace64` tracer + `zygiskd64` worker |
| 注入 | zygote monitor 在 zygote fork 时注入 | `PTRACE_SEIZE` pid 1 + `PTRACE_O_TRACEFORK` |
| 状态查看 | `znctl status` / `znctl dump-zn`、WebUI | CLI 仅 `monitor`/`trace`/`ctl`/`version` |
| 判定注入 | `pidof zn-daemon` + zygote maps 有 `libzygisk` + 日志 `preloaded N/N modules` | `pidof zygisk-ptrace64` + init 的 `TracerPid` 指向它 + zygote maps 有 `libzygisk` |

`zn_magisk_compat` 是 ZN 在 Magisk 上自动生成的临时兼容模块，把运行时挂载文件以 Magisk 模块 mount 文件形式挂进系统。日志有 `zn_magisk_compat: loading mount files`，`module.prop` 写明 `[Please DO NOT enable]`。不要启用，也不要删除，ZN 禁用或卸载时自己清理。

Vector 状态用 `/data/adb/lspd/cli status --json` 的 `"success": true` 判定。Vector 2.2 不注册 `serial_vector` 系统服务，`service list` 判据永远为假。日志与数据在 `/data/adb/lspd/log/verbose_*.log`、`modules_*.log`。

`znctl dump-zn` 显示 `Modules:0` 不代表模块没工作，corepatch 等照常生效，不要据此判断。

本机唯一的主动兼容是：官方 Vector 的 `service.sh` 用 `unshare --propagation slave -m` 起 `vectord`，toybox 的 unshare 不支持 `--propagation`，Magisk busybox 支持。`root` 检测到 Vector 启用时把 `$MAGISKTMP/.magisk/busybox` 加进 PATH，官方脚本不改。

上游把 `libzygisk.so` 放 `/system/lib64` 或改 native bridge prop 的做法在 EMUI 上不要用（ZN/Neo 自带 loader）。曾用空 tmpfs 盖 `/system/lib64`，结果 adb 和所有动态链接程序都失效，只能重启恢复。

## 稳定性

漏洞在改内核内存，执行过程中会改写若干对象并 retain reclaimed kernel pages（日志 `stability keeper`）。这些页被回收或重分配时内核可能出错。

| 现象 | 根因 | 处理 |
| --- | --- | --- |
| 关机/重启后 `mm/slub.c:4431` BUG（`put_cred_rcu → kfree`） | 伪造的 `task_security_struct`（sid 73）指向被扣住的页 | 已修：`HW_TSEC_INPLACE=1` 写回对象自己的 24 字节 slab |
| `magiskpolicy --live` 必崩（`policydb_destroy`） | 载入策略踩到被改写的页 | 不修，流程不需要 live 策略，禁止手工执行 |
| CFI failure 黑屏 / 偶发空 `cpus_ptr` | 被改写页函数指针被重分配 / fake task 缺字段 | 已修：`HW_TSEC_INPLACE` 与 fake_task 的 `__state/on_rq/cpus_ptr` 补齐 |
| 多次尝试后内核不稳定 | 首次尝试残留 | 已修：`EXPLOIT_ATTEMPTS=8` + 每轮清理 `noise.log`、`HOME=stub` |
| 僵尸进程堆积 | payload 线程池出口问题 | 已修：fork 版载荷更新 |
| 拿到 root 仍"未授权" | 策略表没写 / MAGISKTMP 缺失 | 已修：`grant_policies()` + `/dev/dtag` |

加固项：`HW_TSEC_INPLACE=1`（`wlz.py` 默认开启）、fake_task 字段补齐、fake cred_jar 毒化窗口从 5ms 收紧到 100µs、`.bss` scratch 懒初始化、持页进程 `oom_score_adj=-1000`（不要杀它）。

实测：带 root 普通重启 `adb reboot` 干净（`sys.boot.reason=reboot,shell`）；只重启 zygote 安全（框架约 40 秒回来）；软重启 `stop; start` 安全（内核不重启，root 与 Zygisk 保留，Vector 需重跑）；`magiskpolicy --live` 必崩随后自动重启；浸泡测试（`tools/soak.py`）全程 su 正常。每次开机只跑一次漏洞，不反复加固，不杀漏洞进程，出问题重启重来。

## 排障

| 症状 | 原因 | 处理 |
| --- | --- | --- |
| `[-] no adb device` | USB 模式不对 / 未授权调试 | 手机切"传输文件"，确认 `adb devices`；必要时 `adb kill-server && adb start-server` |
| `[-] no relay; the exploit did not take` | 漏洞失败，内核状态残留 | 重启手机，等 `sys.boot_completed=1` 后重跑 `root`，不要连续重试 |
| 跑完 `root` 但 `su` 提示 `Permission denied` | 策略未写 / MAGISKTMP 缺失 | 重跑 `root`；检查 `/dev/dtag` 与 `.magisk/alt/su` |
| `status` 里 magisk app 一直 `[--]` | App 未安装/包名不符 | 装 Releases 的 APK（`com.hw.m43499`）；`pm list packages com.hw.m43499` |
| App 显示"未安装 Magisk"但进程在跑 | libsu 缓存 / 版本读取失败 | 重开 App；仍不行重装 App 后重跑 `root` |
| 模块安装报 `Please install Magisk v20.4+!` | 缺 `/data/adb/magisk/util_functions.sh` | 重跑 `root`，`ensure_magisk_bin()` 会补 |
| root 后 zygote 没有 `libzygisk` | Zygisk 模块被禁用 / 没注入 | 模块页启用 ZN 或 Neo；确认守护进程在跑且 zygote maps 有 `libzygisk` |
| 框架慢/黑屏/system_server 反复重启 | `/vendor/bin` SELinux 标签回放失败 | 重跑 `root` 让 `relabel_vendor()` 重放；不要手工用空 tmpfs 盖 `/system` |
| App 主页 Zygisk 显示"禁用"但模块能用 | 探测 `pidof` 失败（域/路径） | `wlz.py status` 看守护进程；重启 App；重跑 `root` |
| 模块列表出现 `{ZN Magisk Compat}` | ZN 生成的临时模块 | 正常，勿启用/删除 |
| root 在装了别的 root App 后掉线 | 第三方抢占内核状态并杀 magiskd | 先 `am force-stop <包名>` 再重跑 `root` |
| 设备自己重启/黑屏 | 漏洞踩到坏页 | 重启后重跑 `root`；连续同地址 panic 就换 payload |
| `adb shell` 报 `error: closed` / `cannot execute` | `/system/lib64` 被空 tmpfs 盖过 | 只能重启，之后不要再覆盖 `/system` |
| 普通重启后全没了 | 预期行为，root 不持久 | `python backend\tools\wlz.py root` |
| `/sdcard` 短暂 `Transport endpoint is not connected` | zygote 重启触发 fuse 后端重建，约 12 秒自恢复 | 见下节 |

### /sdcard 短暂断连

zygote 重启后 `/sdcard` 短暂报 `Transport endpoint is not connected`，随后自动恢复。文件一直没丢，底层 `/mnt/pass_through/0/emulated` 全程可写。

A/B 测试（真实读写判据，不是 df）证明：没有隐藏引擎线程时，zygote 重启后 fuse 先断再约 t+16s 自恢复；引擎在跑（旧版）则永不恢复。zygote 和 fuse 后端重启本身不会永久断 fuse，fuse 挂载会自动从旧连接迁移到新连接。真正的问题在隐藏引擎的 `/proc` poll 线程，它同时解释两个症状：revert 前 `mount(NULL,"/",MS_PRIVATE|MS_REC)` 递归把 `/storage/emulated` 从 fuse peer group 剥离，导致迁移失败；`is_exempt_sys_uid` 收紧后 logd/lmkd 等 uid<10000 原生 daemon 被当 deny target，其 unshare ns 里 `/vendor/bin` 是全局 su 层的 shared peer，revert umount 传播回全局删掉 root 的 su。

修法（commit 9197de9）：poll revert 路径跳过 uid<10000 原生 daemon；`restore_su_ns` 与 revert 前 make-private 去掉 `MS_REC`，只把 `/` 设 private，切断 `/vendor/bin` umount 回传但不碰 fuse peer。验证结果是完整 root 加 zygote 重启后 fuse t+6s 断、t+18s 自恢复 RW_OK，su 层全程在，白名单 app 全程 uid=0，三个 zygote 干净。

手工 `umount /storage/emulated` 会让 fuse 挂载整个消失，回落成空 3.7G tmpfs，不要做。判断 fuse 状态用 `df -h /sdcard` 或真实读写，`ls /sdcard/DCIM` 目录还在不能判断。

### 环境检测

环境检测 App 看的是自己进程里能看见什么。真机 Momo 4.4.1 用 uiautomator 文字 dump（不是截图）核对过，放行和撤销 Momo 两种状态下，详情里都只有 neverallow 一项。

| 报告项 | 真实来源 | 能否关掉 |
| --- | --- | --- |
| 找到 `su` | `getenv("PATH")` → `strtok(":")` → `access("<dir>/su")`，不读 mountinfo | 能，按应用：`access` 跟随符号链接，白名单外 App 的 su 链接目标被 umount 后返回 -1 |
| 找到 Magisk | native 有五组判定（PATH access、mountinfo、maps、固定文件、属性值），哪组对应 UI 项无法确定 | 隐藏引擎清 mountinfo 可覆盖其中一组，当前配置实测不报 |
| ART 参数异常 | `__system_property_get("dalvik.vm.dex2oat-flags")` + `strstr("inline-max-code-units=")` | 能，`wlz.py stop` 会 `resetprop -d` 掉它 |
| SELinux neverallow | 漏洞把内核策略里全部 3822 个 SELinux domain 设为 permissive（stock 87301 条规则 0 permissive，root 后 91123 条 3822 permissive，新增全是 `permissive <domain>`，零删除） | 不能，root 固有代价 |

详细的逆向地址和数据在[Root 检测与隐藏引擎](../../frontend/docs/ROOT-HIDING-NOTES.md)。

### 关闭与清理

不需要 Zygisk/Xposed 时跑 `wlz.py stop`：杀守护、删 Vector 运行时 dex2oat 属性，不改模块启用状态。要彻底关掉 ZN/Neo/Vector，去模块页关掉，恢复重跑 `root`。

```powershell
python tools\wlz.py status
python tools\wlz.py su -c 'dmesg | tail -50'
python tools\wlz.py su -c 'logcat -d -t 300 | grep -Ei "zygisk|vector|FATAL|AndroidRuntime"'
```

只清 root 就重启手机，清 App 数据用 `pm clear com.hw.m43499`。完全移除要重启后删 `/data/local/mg7`、`/data/adb/modules/{zygisksu,zygisk_vector}`、`/data/adb/lspd`、`/data/local/vinimg`（mount/tmpfs 随重启消失）。

不要用 `magisk --remove-modules`（带不带 `-n` 都一样）：它清的是整个 `/data/adb/modules`，不是单个模块。删单个模块用 `rm -rf /data/adb/modules/<id>` 然后重启，让 Magisk 重扫。误删恢复见[MODULE-OVERLAY.md](MODULE-OVERLAY.md) 末尾。

## 开发说明

`backend/tools/wlz.py` 只用标准库。`device/src/` 是逆向和调试探针，不参与 `root`，正常流程不依赖：

| 文件 | 用途 |
| --- | --- |
| `libub_pkg.c` | ubridge 的 App 侧，在 `execve` 时把 `libub_exec.so` 塞进子进程 |
| `libub_exec.c` | ubridge 的子进程侧，恢复凭据、建 pty、交给 App、`execve` 目标命令 |
| `uforge.c` | 模拟真实 App 的 root 请求（监听 abstract socket、拉起 su、收 pty） |
| `tracer.c` | 对 `libexp.so` 做 ptrace 系统调用跟踪，定位崩溃首现场 |
| `initns.c` | 进入目标 pid 的 mount namespace 检查 |
| `probe_sock.c` | 探测 unix socket 可达性 |
| `ptattach.c` | 探测当前域能否 ptrace attach 目标 pid |

编译探针用 `python backend\tools\build_arm.py tracer.c tracer.exe`（静态）或 `... libub_exec.c libub_exec.so -shared`。NDK 查找顺序是 `$ANDROID_NDK_HOME` → `$ANDROID_NDK` → `$ANDROID_HOME/ndk/*` → PATH 的 `aarch64-linux-android21-clang`。

### 回归与属性测试

修过的每个 bug 都固化成可执行测试，在仓库根目录运行，纯离线、不碰设备：

```powershell
py -3 -m pip install pytest hypothesis
py -3 -m pytest tests -v
```

`tests/test_regressions.py` 逐 bug 对应修复 commit，`tests/test_rust_invariants.py` 覆盖 native 六项修复（fail-open、uid 漂移、sulog、hot-install），`tests/test_invariants.py` 记录隐式不变量（有限域穷举证明、Hypothesis 性质、反例）。见 [tests/README.md](../../tests/README.md)。

### 代码裁剪

全仓原有 5140 个 tracked 文件，其中 99% 的行数是 vendored 第三方源码包自带、构建系统不引用的附属物，自己写的代码约 293 个文件、6.4 万行。第一轮删除 2336 个文件（45.4%，92 万行）：

- `external/selinux/` 只保留 `libsepol/{src,cil/src,include}`，其余（python、gui、policycoreutils、libsemanage、checkpolicy、secilc、sandbox、mcstrans、restorecond、scripts、dbus、libselinux、libsepol 的 man/tests/utils/fuzz）全删
- 所有 `.po`/`.pot` gettext 翻译（312 个）
- `external/lz4/` 只保留 `lib/`，删 programs、tests、doc、examples、contrib、build、ossfuzz、.github
- `external/lsplt/` 只保留 `src/main/jni/`，删 docs、test、.github
- `external/xz-embedded/` 只保留 `linux/lib/xz` 和 `linux/include/linux`，删 userspace
- `external/cxx-rs/` 只保留 src、macro、flags、gen/lib、tools，删 tests、demo、book、third-party、重复副本、CI

第二轮用静态 include 闭包分析再删 251 个：从自己的源码和 6 个静态库的编译单元出发递归跟随 `#include`，只保留闭包内的文件。`libcxx/include` 1666 个头文件里 1591 个都在 include 链上，只有 75 个死头文件可删；`libcxx/modules/` 36 个（Android.mk 指向不存在的 `ndk-modules/init.mk`）；`libselinux/` 剩余 15 个、`libsepol/cil/test/` 38 个纯单测、`cil/src/android.c`（唯一未被 Android.mk 列出的 .c）；`cxx-rs/gen/src/` 35 个重复副本和 foreign build metadata。

安全 tag `pre-slim-20261213`、`pre-slim2-20261213`、`pre-slim3-20261213` 指向每轮删除前的树；删除脚本用 `git ls-files` 白名单前缀加 DENY guard。有两个坑：`cxx-rs/gen/{cmd,build}` 的 `Cargo.toml` 会被 Cargo 解析依赖图时读取，它们虽然 `cfg(any())` 永不编译，但 Cargo 要求 `src/` 提供有效 target（第一轮误删 Cargo.toml、第二轮误删 src，都从 tag 恢复了）。每轮删除后 `cargo check`、`build.py native`、`build.py app`、34 项测试全绿。

仓库文件数减半不等于编译量减半。实测 native clean build 26–44 秒，编译成本几乎全在真正被编译的第三方代码（libsepol 67 个 .c、libcxx 1591 个 include 链头文件、6 个静态库）。要真加速只能减少实际编译单元，那属于改架构，本轮不做。
