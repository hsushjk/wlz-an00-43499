# Huawei Nova 6 5G (WLZ-AN00) 临时 root

**HarmonyOS 4.2.0.121 / kernel 5.10.43**

![Magisk App 主页](backend/docs/images/home.png)

本仓库是**前端 + 后端一体**的唯一仓库：

- `frontend/` — Magisk App 与 native 守护/隐藏引擎（原 `magisk-hw-43499`，已并入）
- `backend/` — 宿主机 root 工具、漏洞载荷、设备侧探针

> 本文档是唯一主文档，覆盖快速开始、架构、Zygisk/Vector、稳定性、排障、开发。
> 只有两篇**确实很长**的专项技术附录另起文件：
> - [模块文件覆盖机制（REPLACE/REMOVE/SKIP/hot-install）](backend/docs/MODULE-OVERLAY.md)
> - [Root 隐藏引擎与 Momo 4.4.1 检测逆向笔记](frontend/docs/ROOT-HIDING-NOTES.md)

---

## 快速开始

准备：手机已开 USB 调试；安装配套的 Magisk App（[Releases](https://github.com/hsushjk/wlz-an00-43499/releases) 里的 `magisk-hw-43499-31.1.apk`，或从 `frontend/` 自己构建）。所有命令都在仓库根目录执行。

Zygisk / Xposed 由**用户自己刷官方 zip**：在 Magisk App 的模块页安装 Zygisk 实现和 [Vector](https://github.com/JingMatrix/Vector)。Zygisk 有两套**可任选其一**，均实测兼容：

- [Zygisk Next](https://github.com/Dr-TSNG/ZygiskNext) 1.5.3（守护进程 `zn-daemon`）
- [NeoZygisk](https://github.com/JingMatrix/NeoZygisk) 2.4（守护进程 `zygisk-ptrace64`，drop-in 替换 ZN，module id 同为 `zygisksu`，**两者不能共存**）

装好后在模块页启用它们（安装/启用/移除都是标准 Magisk 操作，不再有内置模块）。

想在浏览器里管理 ZN（状态、排除列表、设置、导出 Bugreport）？再从 [Releases](https://github.com/hsushjk/wlz-an00-43499/releases) 刷入 `zn_webui-1.0.zip`（源码 [`backend/magisk/zn-webui/`](backend/magisk/zn-webui/)），重启后打开 **http://127.0.0.1:18080/**。它给官方 ZN 的 WebUI 补了 `ksu.exec` 兼容层，不改官方模块文件，CGI 是严格命令白名单。NeoZygisk 本身**没有 WebUI**（官方 release 只有 CLI：`monitor | trace | ctl | version`），模块目录里的 `webroot/` 是原 ZN 残留。

```powershell
python backend\tools\wlz.py root      # 一条命令：root + 自动重载所有已启用模块（约 60 秒）
python backend\tools\wlz.py status    # 检查状态
python backend\tools\wlz.py su -c id  # 以 root 执行命令
python backend\tools\wlz.py stop      # 停掉模块守护进程，回到纯 root（不改模块启用状态）
```

`root` 在链路就绪后会**自动重跑所有已启用模块的 `service.sh`** 并拉起隐藏引擎，**不会重启 zygote**（重启 zygote 会短暂打断 `/sdcard` 的 fuse 后端，约 12 秒自恢复，见[排障](#sdcard-短暂断连zygote-重启约-12-秒自恢复)）。只要模块在 Magisk App 里是启用状态，Zygisk 注入和 Vector 系统桥都会自动生效——**不需要任何 zygisk/xposed 专属命令**。没有 `zygisk` / `xposed` 子命令了：这些模块的开与关完全在 App 的模块页管理。

唯一的主动兼容：如果检测到 Vector 已启用，`root` 会自动把 Magisk busybox 加进 PATH（官方 Vector 的 `service.sh` 用了 `unshare --propagation`，toybox 不支持、busybox 支持），模块文件一字不改。

## 能力

| 命令 | 装了什么 | 重启影响 |
| --- | --- | --- |
| `root` | relay + magiskd + `su` + `/vendor/bin` 影子 + 自动重载已启用模块 | 全部失效，需重跑 |
| `stop` | 停掉 `vectord` / `zn-daemon` / `zygisk-ptrace64`，删 Vector 运行时 dex2oat 属性 | — |

启用哪些模块、模块本身做什么，全部由 Magisk App 的模块页决定。这个工具只负责把 pure Magisk 的临时 root 链路拉起来，然后按 Magisk 原生的方式（service 阶段）让已启用的模块生效。su 路径、模块挂载和 root sepolicy 属于 root 本身，无法在不牺牲 root 的前提下撤销。

## 命令参考

| 命令 | 说明 |
| --- | --- |
| `root [--mode standard\|disable]` | 等开机完成 → 缺 relay 就跑漏洞 → 选模块处理方式 → 部署并重启 magiskd → 发布 `/dev/dtag` 提示 → 授权 App 与 shell → 盖 `/vendor/bin` → **自动重载所有启用模块**（跑各自 `service.sh`，Vector 启用时加 busybox PATH）→ 打印状态。standard 不动模块启用状态；只有 `disable` 才给所有模块打 `.disable`（防崩兜底） |
| `stop` | 杀 `vectord` / `zn-daemon` / `zygisk-ptrace64`、`resetprop -d dalvik.vm.dex2oat-flags`，回到纯 root；**不改模块的启用状态** |
| `status` | 依次检查 relay / magiskd / su / Magisk App / zn-daemon / 注入 / vectord / 系统桥 |
| `su [-c] <命令>` | 通过 `su` 执行；`-c` 可省略 |
| `whitelist [on\|off\|add PKG\|rm PKG\|ls\|adduid UID\|rmduid UID\|status]` | Shamiko 式隐藏：默认对所有 App 藏 root，只有白名单里的包能看到（见下） |

环境变量（都有默认值，可选）：

| 变量 | 作用 |
| --- | --- |
| `ADB` | adb 可执行文件路径。默认 `$ANDROID_HOME/platform-tools/adb`，再退回 PATH |
| `ANDROID_SERIAL` | 多设备时指定序列号（与 adb 自身语义一致） |
| `WLZ_MAGISK` | 要部署的 magisk 二进制。默认 `backend/build/magisk` |
| `WLZ_APK` | Magisk APK 路径（仅用于取 `util_functions.sh`）。默认 `frontend/out/app-release.apk`，回退 `frontend/out/app-debug.apk` |

## 模块处理方式

拿到临时 root、部署守护之前会问一次：

```
[?] 获取 root 前的模块处理方式：
    1) 标准流程 —— 模块保持原样
    2) 模块预先禁用 —— 给所有已安装模块加上 .disable
```

选 2 时给 `/data/adb/modules/*` 每个模块打 `.disable`（已打过跳过），适合「root获取后死机」。

## 统一访问列表 / 白名单（Shamiko 式 + native su 闸门）

App 底部「访问权限」tab 是唯一入口：所有已安装应用一个列表、一个勾选，一次同时写 `allowlist`（root 可见性）与 `policies`（su 授权）。**未加入列表的应用既看不到 root 也拿不到 su**——后者由 native 闸门强制保证：绕过 App 直接调 `su`、或只往 `policies` 写授权而不进 `allowlist`，一样拿不到 root。管理器与 shell(uid 2000) 始终保留。勾选受生物识别保护，进入该 tab 会自动开启白名单模式。

命令行同样可用（状态存在 `allowlist` DB 表）：

```
python backend\tools\wlz.py whitelist on              # 开启：默认对所有 App 藏 root
python backend\tools\wlz.py whitelist add com.xxx.app  # 允许整个 App（所有进程）看到 root + 拿到 su
python backend\tools\wlz.py whitelist add com.xxx.app com.xxx.app:remote  # 只放行这一个进程
python backend\tools\wlz.py whitelist rm com.xxx.app   # 撤销整包规则
python backend\tools\wlz.py whitelist ls               # 列出白名单（整包=裸包名，进程=pkg:process）
python backend\tools\wlz.py whitelist adduid 10283     # 原始 uid 规则：覆盖共用此 uid 的一切包/进程
python backend\tools\wlz.py whitelist rmduid 10283     # 撤销 uid 规则
python backend\tools\wlz.py whitelist status           # 查询开关状态
python backend\tools\wlz.py whitelist off              # 关闭：root 恢复对所有 App 可见
```

**进程级细粒度**：`add pkg process` 只让该进程（如 `com.pkg:remote`）看到 root，同一 App 的其它进程继续隐藏。判定走隐藏引擎对进程名的跟踪，不依赖 Magisk 内置 Zygisk。进程级**只管可见性**——su 授权是 uid 级的，进程级条目配合 policies 授权即可拿到 su。App 的「访问权限」只管整包规则。

**uid 级规则（最强）**：`adduid <uid>` 直接把整个 uid 加入允许列表——共享 `sharedUserId` 的包组、应用分身/克隆（不同 uid 则是独立规则）全部覆盖。uid 命中时包/进程规则冗余，CLI `ls` 以 `#10283` 这样的 `#` 开头行显示（包名不可能含 `#`，无歧义）。App 规则编辑对话框里"整个 uid"开关管理同一条规则。

此分支已**彻底移除原版 Magisk 的排除列表（denylist）**，白名单是唯一的隐藏机制：底层由 `magisk --whitelist` CLI 管理，`utils.cpp::allowlist_contains_uid()` 经 cxx bridge 接到 `su/daemon.rs` 与 `su/db.rs`，开启时重启隐藏引擎。真机 Momo 4.4.1：开启后检测项从 4 项降到 1 项（仅剩 SELinux neverallow）。白名单只隐藏「可见性」类特征；SELinux neverallow、常驻进程自身的 maps、root 目录全局存在这三类硬伤它解决不了。`uid < 10000` 的豁免收紧为只保留 root(0)/shell(2000)/webview(1053)/isolated(-1)；其它系统签名的厂商应用（如天际通 uid 5525）不再豁免。

隐藏引擎的实现细节（`hide_proc_poll()` / `restore_su_ns()` 的两条路径、zygote ns 的 slave 语义、source 必须字面量 `magisk`/`sdcard`）与 Momo 四条检测对应的 native 逆向铁证，见[专项附录](frontend/docs/ROOT-HIDING-NOTES.md)。

## Magisk App（配套 fork）

- 版本号与上游一致（`31.1`，versionCode `31100`），`magisk -v` → `31.1:MAGISK:R`。
- 主页只显示当前已安装版本，状态区是 **SELinux / 模块 / Zygisk** 三格（不再是 SELinux/Zygisk/Xposed）：
  - **模块**：显示 `已启用/总数`（如 `10/11`）。
  - **Zygisk**：兼容 ZN 与 NeoZygisk 检测——守护进程存在（`zn-daemon` 或 `zygisk-ptrace64`）**且** loader 已映射进 zygote 才算启用；点开可看版本/守护/模块详情。
  - 没有「重新安装 / 更新」按钮，避免误触。
- 模块页**不再显示「Zygisk 未启用，此模块暂停加载」**：本机 Zygisk 恒可用（ZN 或 Neo 二选一），zygisk/ 模块始终加载。
- 顶栏只剩电源菜单（重启/软重启/Recovery/Bootloader/Download/EDL）；菜单里的**软重启**会先弹确认框，执行 `stop; sleep 2; start` 重启全部用户态（EMUI 会静默忽略 `reboot userspace`）。软重启会**先杀掉** `zn-daemon` / `vectord` / `zygisk-ptrace64`：它们是独立原生进程，不随 `stop; start` 消失；不杀的话 ZN/Neo 的 monitor 会给每个新 zygote 继续注入，即使模块已在模块页禁用。要恢复模块，重跑 `root`。**已移除「安全模式」菜单项**：native 侧刻意忽略 bootloop 计数（`let safe_mode = key_combo;`），该菜单项会随机自动打勾。
- 设置页：只有 主题语言 → Magisk → 超级用户 → 故障排查，`临时 root 扩展` 整栏已移除（root 已自动重载模块）。原来的「App」栏（随机包名、检查更新、DoH、更新通道、下载路径）已删除。白名单开关/入口统一由底部「访问权限」tab 管理；超级用户的身份验证、多用户模式、挂载命名空间模式三个设置项也已移除。
- **Zygisk 实现 / Vector 由用户自己刷官方 zip 安装**，不再预置、不再隐藏：模块页能正常看到它们并开关/移除。APK 不再内嵌模块包（体积从约 38.6 MB 降到约 30.3 MB）。
- 主页底部：仓库 → 关于上游 → 支持上游。
- 设置 → 故障排查 →「root 后崩溃信息收集」：打包 pstore / dmesg / logcat / magisk.db 到 `/sdcard/Download/magisk-trap-<时间戳>.zip`。

App 与工具链都不自动安装 App，也不会在 root 后自动更新它。

---

## 架构

root 在用户态完成、没有 magiskinit。按链路自上而下：

```
host: tools/wlz.py
  adb push payload → LD_PRELOAD 执行 → 等 relay → 部署 daemon → su
        │ adb
device:
  sh (u:r:shell:s0)
   └─ libexp.so  ──CVE-2026-43499──▶  root relay /dev/.hwroot_dev/hu (uid 0, u:r:toolbox:s0)
        └─ magiskd  /data/local/mg7/magisk
             ├─ .magisk/alt/su        (su 客户端)
             ├─ /vendor/bin/su        (PATH 影子)
             ├─ /data/adb/modules     (模块)
             └─ Magisk App            (com.hw.m43499)
  root 后自动重载所有已启用模块的 service.sh：
    zn-daemon / zygisk-ptrace64 ──▶ 新 zygote（maps 里有 libzygisk）
    vectord ──▶ system_server 里的 Vector 模块
```

**1. 漏洞与 relay**：`libexp.so` 是设备自带的 userspace 内核洞（CVE-2026-43499），以 `LD_PRELOAD` 加载到 `sh` 执行，篡改内核对象拿到一次性 root 能力并留下 relay `/dev/.hwroot_dev/hu`（路径编译在 payload 里）；把持有被改写页的进程（`cve-exp64-*`）`oom_score_adj` 设为 `-1000` 保护；退出后**自删** `/data/local/tmp/stub/libexp.so`（正常）。`wlz.py` 固定传入 `ROOTSVC=1 SVC_SID=73 ...`、`HW_TSEC_INPLACE=1`（稳定性加固）、`EXPLOIT_ATTEMPTS=8`、`TMPDIR=/data/local/tmp/stub`。relay 与所有 root 进程落在 `u:r:toolbox:s0`：能读大部分系统文件、能改 `/data`，但访问 `untrusted_app` 数据目录需显式策略。

**2. 没有 magiskinit 的 magiskd**：上游靠 magiskinit 在 ramdisk 里 `2rd`/`preinit`，本机没有可写 ramdisk，由 fork 的 `native/src/core/daemon.rs` 自己做：建 `/data/adb/magisk`/`.magisk`/`MAGISKTMP` 并写回环境；`hw_install_su()` 发布 `.magisk/alt/su`(0755)；`hw_auto_stage()` 补跑 post-fs-data/late_start；`hw_info` 表写版本信息供 App 读。安全模式只看按键组合，不再因 `boot_cnt` 累计永久进入。

**3. su 的发布与 /vendor/bin**：App 找 `su` 只走 `$PATH`，本机唯一可写目录是 `/vendor/bin`。原目录是只读 erofs 但被 `/data` bind mount 覆盖：先把内容复制到 `/data/local/vinimg`，用 tmpfs 盖住 `/vendor/bin` 并回填 `su`/`magisk` 软链，再从原始 erofs(`/mnt/verofs`) 逐个 `ls -Z` **回放 SELinux 标签**（标签不对会导致 zygote 重启后 audio HAL 起不来、`system_server` 卡死）。su 客户端被拉起时没有 `MAGISKTMP`，fork 版会读 `/dev/dtag` 等自举；若客户端已能看到 `MAGISKTMP` 直接用全局命名空间，避免 pty 打不开。

**4. 模块**：`/data/adb/magisk/util_functions.sh` 与 busybox 由 `ensure_magisk_bin()` 从 APK assets 一次性补上（否则模块安装报 `Please install Magisk v20.4+!`）。安装/启用/禁用全走 App 自带的上游实现。模块文件的 REPLACE/REMOVE/SKIP 语义与 hot-install 原理见[专项附录](backend/docs/MODULE-OVERLAY.md)。

**5. 白名单隐藏**：见上「统一访问列表」与[隐藏引擎逆向笔记](frontend/docs/ROOT-HIDING-NOTES.md)。核心是 `/proc` 轮询引擎（本机 logd 无 events buffer、am_proc_start 恒为 0，原 logcat revert 引擎不触发），对 zygote/白名单外 App 清挂载、对白名单内 App 补挂 benign `/vendor/bin`。

**6. App 状态刷新**：SELinux/模块/Zygisk 三格每 4 秒刷新，探测走 `su` 子进程（`ProcessBuilder`），不依赖 libsu 的输出捕获（本机 libsu 缓存的 root shell 可能"成功但空流"）。

---

## Zygisk Next / NeoZygisk 与 Vector

本机没有 magiskinit，官方 Zygisk 无法注入，所以 Zygisk 由用户装的用户态模块提供；Xposed 由 [Vector](https://github.com/JingMatrix/Vector) 在 Zygisk 之上提供。两者都是**普通 Magisk 模块**，开关在模块页做，`root` 会自动重载。

**重载机制**：临时 root 没有真正的开机阶段——magiskd 启动会跑一次 post-fs-data（ZN 的 `post-fs-data.sh` 由此起 daemon），但 service 阶段不自动跑，而 ZN 的 zygote monitor、Neo 的 tracer、Vector 的 `vectord` 都在各自 `service.sh` 里启动。所以 `root` 完成后会：① 杀旧 `vectord`（旧实例占着控制 socket 会让新 daemon 无法注入 system_server）；② 遍历 `/data/adb/modules/*`，对每个**已启用且有 `service.sh`** 的模块执行它；③ 拉起隐藏引擎。

**两代 Zygisk 实现的注入机制**：

| | Zygisk Next 1.5.3 | NeoZygisk 2.4 |
| --- | --- | --- |
| 守护 | `zn-daemon`（ zygiskd64 + zygote monitor） | `zygisk-ptrace64` tracer + `zygiskd64` worker |
| 注入 | zygote monitor 在 zygote fork 时注入 | `PTRACE_SEIZE` pid 1 + `PTRACE_O_TRACEFORK` |
| 状态查看 | `znctl status` / `znctl dump-zn`、WebUI | CLI 仅 `monitor/ trace/ ctl/ version`（无 status；`action.sh` 调的 `status` 子命令实际不存在，会报错，不影响运行） |
| 判定注入成功 | `pidof zn-daemon` + zygote maps 有 `libzygisk` + 日志 `preloaded N/N modules` | `pidof zygisk-ptrace64` + init 的 `TracerPid` 指向它 + zygote maps 有 `libzygisk` |
| 注意 | `znctl dump-zn` 的 `Modules:0` **不代表**模块没工作（corepatch 等照常生效），不要据此判断 | 无 WebUI；模块目录里的 `webroot/` 是原 ZN 残留 |

**zn_magisk_compat**：ZN 在 Magisk 上自动生成的临时兼容模块，把运行时挂载文件以 Magisk 模块 mount 文件形式挂进系统。日志有 `zn_magisk_compat: loading mount files`，`module.prop` 写明 `[Please DO NOT enable]`。不要启用、不要删除，ZN 禁用/卸载时自己清理。

**Vector 判定**：`/data/adb/lspd/cli status --json` 的 `"success": true`（Vector 2.2 **不会**注册 `serial_vector` 系统服务，`service list` 判据永远为假）。日志与数据在 `/data/adb/lspd/log/verbose_*.log`、`modules_*.log`。

**唯一主动兼容**：官方 Vector 的 `service.sh` 用 `unshare --propagation slave -m` 起 `vectord`，本机 toybox 的 unshare 不支持 `--propagation` 但 Magisk busybox 支持。`root` 检测到 Vector 启用时把 `$MAGISKTMP/.magisk/busybox` 加进 PATH，官方脚本一字不改。

**不要动 `/system/lib64`**：上游把 `libzygisk.so` 放 `/system/lib64` 或改 native bridge prop 的做法在 EMUI 上**不要用**（ZN/Neo 自带 loader）。曾用空 tmpfs 盖 `/system/lib64` 期待"重挂"，直接把 adb 与所有动态链接程序弄死，只能重启恢复。

---

## 稳定性

漏洞是在改内核内存，执行过程中会改写若干对象并「retain reclaimed kernel pages」（日志 `stability keeper`）。这些页之后被回收/重分配时内核可能出错。

**观测到的问题与处理**：

| 现象 | 根因 | 状态 |
| --- | --- | --- |
| 关机/重启后 `mm/slub.c:4431` BUG（`put_cred_rcu → kfree`） | 伪造的 `task_security_struct`(sid 73) 指向被扣住的页 | 已修：`HW_TSEC_INPLACE=1` 写回对象自己的 24 字节 slab |
| `magiskpolicy --live` 必崩（`policydb_destroy`） | 载入策略踩到被改写的页 | 不修：流程不需要 live 策略，**禁止手工执行** |
| CFI failure 黑屏 / 偶发空 `cpus_ptr` | 被改写页函数指针被重分配 / fake task 缺字段 | 已修：`HW_TSEC_INPLACE` 与 fake_task 的 `__state/on_rq/cpus_ptr` 补齐 |
| 多次尝试后内核不稳定 | 首次尝试残留 | 已修：`EXPLOIT_ATTEMPTS=8` + 每轮清理 `noise.log`、`HOME=stub` |
| 僵尸进程堆积 | payload 线程池出口问题 | 已修：fork 版载荷更新 |
| 拿到 root 仍"未授权" | 策略表没写 / MAGISKTMP 缺失 | 已修：`grant_policies()` + `/dev/dtag` |

**已做加固**：`HW_TSEC_INPLACE=1`（wlz.py 默认开启，最重要）；fake_task 字段补齐；fake cred_jar 毒化窗口从 5ms 收紧到 100µs；`.bss` scratch 懒初始化；持页进程 `oom_score_adj=-1000`（**不要杀它**）。

**实测**：带 root 普通重启 `adb reboot` 干净（`sys.boot.reason=reboot,shell`）；只重启 zygote 安全（框架约 40 秒回来）；软重启 `stop; start` 安全（内核不重启，root 与 Zygisk 保留，Vector 需重跑）；`magiskpolicy --live` **必崩**随后自动重启；浸泡测试（`tools/soak.py`）全程 su 正常。**规范**：每次开机只跑一次漏洞；不要反复"加固"；不要杀漏洞进程；出问题重启重来。

---

## 排障

按症状查，命令默认在仓库根目录执行。

| 症状 | 原因 | 处理 |
| --- | --- | --- |
| `[-] no adb device` | USB 模式不对 / 未授权调试 | 手机切「传输文件」，确认 `adb devices`；必要时 `adb kill-server && adb start-server` |
| `[-] no relay; the exploit did not take` | 漏洞失败，内核状态残留 | 重启手机，等 `sys.boot_completed=1` 后重跑 `root`；不要连续重试 |
| 跑完 `root` 但 `su` 提示 `Permission denied` | 策略未写 / MAGISKTMP 缺失 | 重跑 `root`；检查 `/dev/dtag` 与 `.magisk/alt/su` |
| `status` 里 magisk app 一直 `[--]` | App 未安装/包名不符 | 装 Releases 的 APK（`com.hw.m43499`）；`pm list packages com.hw.m43499` |
| App 显示「未安装 Magisk」但进程在跑 | libsu 缓存 / 版本读取失败 | 重开 App；仍不行重装 App 后重跑 `root` |
| 模块安装报 `Please install Magisk v20.4+!` | 缺 `/data/adb/magisk/util_functions.sh` | 重跑 `root`（`ensure_magisk_bin()` 会补） |
| root 后 zygote 没有 `libzygisk` | Zygisk 模块被禁用 / 没注入 | 模块页启用 ZN 或 Neo；确认守护进程在跑且 zygote maps 有 `libzygisk` |
| 框架慢/黑屏/system_server 反复重启 | `/vendor/bin` SELinux 标签回放失败 | 重跑 `root` 让 `relabel_vendor()` 重放；不要手工用空 tmpfs 盖 `/system` |
| App 主页 Zygisk 显示「禁用」但模块能用 | 探测 `pidof` 失败（域/路径） | `wlz.py status` 看守护进程；重启 App；重跑 `root` |
| 模块列表出现 `{ZN Magisk Compat}` | ZN 生成的临时模块 | 正常，勿启用/删除 |
| root 在装了别的 root App 后掉线 | 第三方抢占内核状态并杀 magiskd | 先 `am force-stop <包名>` 再重跑 `root` |
| 设备自己重启/黑屏 | 漏洞踩到坏页 | 重启后重跑 `root`；连续同地址 panic 就换 payload |
| `adb shell` 报 `error: closed` / `cannot execute` | `/system/lib64` 被空 tmpfs 盖过 | 只能重启；之后不要再覆盖 `/system` |
| 普通重启后全没了 | 预期行为（root 不持久） | `python backend\tools\wlz.py root` |
| **`/sdcard` 短暂 `Transport endpoint is not connected`** | zygote 重启触发 fuse 后端重建，约 12 秒自恢复 | 见下节 |

### `/sdcard` 短暂断连（zygote 重启，约 12 秒自恢复）

**症状**：zygote 重启后 `/sdcard` 短暂报 `Transport endpoint is not connected`，随后**自动恢复**。文件一直没丢——底层 `/mnt/pass_through/0/emulated`（sdcardfs `/data/media`）全程可写。

**根因（2026-12-12 查清，commit 9197de9；推翻此前所有结论）**：A/B（真实读写判据，不是 df）证明——无隐藏引擎线程时 zygote 重启后 fuse 先断再约 t+16s 自恢复；引擎在跑（旧版）则永不恢复。zygote/fuse 后端重启本身**不会永久断 fuse**（fuse 挂载会自动从旧连接迁移到新连接）。真正的问题在隐藏引擎的 `/proc` poll 线程，它同时解释两个症状：① fuse 永久断——revert 前 `mount(NULL,"/",MS_PRIVATE|MS_REC)` 递归把 `/storage/emulated` 从 fuse peer group 剥离导致迁移失败；② su 层消失——`is_exempt_sys_uid` 收紧后 logd/lmkd 等 uid<10000 原生 daemon 被当 deny target，其 unshare ns 里 `/vendor/bin` 是全局 su 层的 shared peer，revert umount 传播回全局删掉 root 的 su。

**修法**：poll revert 路径**跳过 uid<10000 原生 daemon**；`restore_su_ns` 与 revert 前 make-private **去掉 MS_REC**，只把 `/` 设 private——切断 `/vendor/bin` umount 回传但不碰 fuse peer。验证：完整 root + zygote 重启 → fuse t+6s 断、t+18s 自恢复 RW_OK；su 层全程在、白名单 app 全程 uid=0；三个 zygote 干净。**框架与 sdcard 可共存。**

**被证伪的旧结论（不要写回去）**："只能 adb reboot 恢复"、"Vector 与 fuse 固有冲突必须二选一"、"华为 rc boot_completed 三条件缺一不可"。手工 `umount /storage/emulated` 会让 fuse 挂载整个消失、回落成空 3.7G tmpfs，别做。判断 fuse 状态用 `df -h /sdcard` 或真实读写（`d -d /sdcard/DCIM` 目录还在不能判断）。

### 环境检测（Momo 等）

环境检测 App 看的是**自己进程里能看见什么**。真机 Momo 4.4.1 实测（uiautomator 文字 dump，非截图）：放行/撤销 Momo 两态详情**都只有 neverallow 一项**。

| 报告项 | 真实来源 | 能否关掉 |
| --- | --- | --- |
| 找到 `su` | `getenv("PATH")`→`strtok(":")`→`access("<dir>/su")`，**不读 mountinfo**（native 静态逆向 0xc88c–0xca10 铁证） | **能，按应用**：`access` 跟随符号链接，白名单外 App 的 su 链接目标被 umount → -1 |
| 找到 Magisk | native 有 5 组判定（PATH `access`/mountinfo 扫 `/data/adb`/maps 扫 `libriru`/固定文件/属性值 `strstr`）；哪组对应 UI 项无法静态唯一坐实 | 隐藏引擎清 mountinfo 可覆盖其中一组；当前配置实测不报 |
| ART 参数异常 | `__system_property_get("dalvik.vm.dex2oat-flags")` + `strstr("inline-max-code-units=")` | **能**：`wlz.py stop` 会 `resetprop -d` 掉它 |
| SELinux neverallow | 漏洞把内核策略里**全部 3822 个 SELinux domain 设为 permissive**（stock 策略 87301 条规则 0 permissive，root 后 91123 条 3822 permissive；新增全是 `permissive <domain>`，零删除，`execmem` 两边一致） | **不能**：root 固有代价。覆盖 policy 文件无效（Momo 不读它）；在线重载会 panic；改回 enforcing 让 su 失效 |

**不要**再按旧说法去改 ZN 的 `sepolicy.rule` 或 `rules.rs` 的 execmem——那不是成因。详细逆向（含各检测项的地址/字符串铁证）见[专项附录](frontend/docs/ROOT-HIDING-NOTES.md)。

### 关闭态 / 收集信息 / 清理回滚

不需要 Zygisk/Xposed 时跑 `wlz.py stop`：杀守护、删 Vector 运行时 dex2oat 属性，**不改模块启用状态**。要彻底关掉 ZN/Neo/Vector，去模块页关掉它们；恢复重跑 `root`。

```powershell
python tools\wlz.py status
python tools\wlz.py su -c 'dmesg | tail -50'
python tools\wlz.py su -c 'logcat -d -t 300 | grep -Ei "zygisk|vector|FATAL|AndroidRuntime"'
```

- 只清 root：重启手机。清 App 数据：`pm clear com.hw.m43499`。
- 完全移除：重启后删 `/data/local/mg7`、`/data/adb/modules/{zygisksu,zygisk_vector}`、`/data/adb/lspd`、`/data/local/vinimg`（mount/tmpfs 随重启消失）。
- **不要用 `magisk --remove-modules`**（带不带 `-n` 都一样）：它清的是**整个** `/data/adb/modules`，不是单个模块。要删单个模块用 `rm -rf /data/adb/modules/<id>` 然后重启/软重启让 Magisk 重扫。误删恢复细节见 [MODULE-OVERLAY.md](backend/docs/MODULE-OVERLAY.md) 末尾。

---

## 开发说明

本仓库前端 + 后端一体。`backend/tools/wlz.py` 仅用标准库。`device/src/` 是逆向/调试探针，不参与 `root`，正常流程不依赖：

| 文件 | 用途 |
| --- | --- |
| `libub_pkg.c` | ubridge 的 App 侧一半：`execve` 时把 `libub_exec.so` 塞进子进程 |
| `libub_exec.c` | ubridge 的子进程一半：恢复凭据、建 pty、交给 App、`execve` 目标命令 |
| `uforge.c` | 模拟真实 App 的 root 请求（监听 abstract socket、拉起 su、收 pty） |
| `tracer.c` | 对 `libexp.so` 做 ptrace 系统调用跟踪，定位崩溃首现场 |
| `initns.c` | 进入目标 pid 的 mount namespace 检查 |
| `probe_sock.c` | 探测 unix socket 可达性 |
| `ptattach.c` | 探测当前域能否 ptrace attach 目标 pid |

编译探针：`python backend\tools\build_arm.py tracer.c tracer.exe`（静态）或 `... libub_exec.c libub_exec.so -shared`；NDK 查找顺序 `$ANDROID_NDK_HOME` → `$ANDROID_NDK` → `$ANDROID_HOME/ndk/*` → PATH 的 `aarch64-linux-android21-clang`。

### 回归与属性测试

我们修过的每个 bug 都固化成了可执行测试，防止静默回归；在仓库根目录运行（纯离线，不碰设备）：

```powershell
py -3 -m pip install pytest hypothesis   # 一次
py -3 -m pytest tests -v                 # 当前 34 项全绿
```

`tests/test_regressions.py`（逐 bug，docstring 里带修复 commit）、`tests/test_rust_invariants.py`（native 六项修复：fail-open、uid 漂移、sulog、hot-install）、`tests/test_invariants.py`（隐式不变量：有限域穷举证明 / Hypothesis 性质 / 明确记录的反例）。细节见 [tests/README.md](tests/README.md)。

### 代码裁剪（2026-12-13）

全仓 5140 个 tracked 文件里，**99% 的行数是 vendored 第三方源码包自带的、构建系统根本不引用的附属物**；我们真正写的代码只有约 293 个文件 / 6.4 万行。删除了 **2336 个文件（45.4%，92 万行）**，全部是构建零引用的第三方附加内容：

- `external/selinux/`：只保留 `libsepol/{src,cil/src,include}`（`external/Android.mk` 唯一编译的部分）；删除 python / gui / policycoreutils / libsemanage / checkpolicy / secilc / sandbox / mcstrans / restorecond / scripts / dbus / libselinux 全部 / libsepol 的 man+tests+utils+fuzz
- 所有 `.po`/`.pot` gettext 翻译（312 个）
- `external/lz4/`：只保留 `lib/`；删除 programs / tests / doc / examples / contrib / build / ossfuzz / .github
- `external/lsplt/`：只保留 `src/main/jni/`；删除 docs / test / .github
- `external/xz-embedded/`：只保留 `linux/lib/xz` + `linux/include/linux`；删除 userspace
- `external/cxx-rs/`：只保留 src / macro / flags / gen/lib / tools；删除 tests / demo / book / third-party / 重复副本 / CI 目录

**第二轮精简（又 251 个文件）**：用**静态 include 闭包分析**（从我们自己的源码 + 6 个静态库的编译单元出发，递归跟随 `#include`，只保留闭包内的文件）再删：
- `libcxx/include` 1666 个头文件里 **1591 个都在实际 include 链上**，只有 75 个死头文件可删；`libcxx/modules/` 36 个（其 Android.mk 指向不存在的 `ndk-modules/init.mk`）
- `libselinux/` 剩余 15 个（build 零引用）、`libsepol/cil/test/` 38 个纯单测、`cil/src/android.c`（唯一未被 Android.mk 列出的 .c）
- `cxx-rs/gen/src/` 35 个重复副本、各第三方 foreign build metadata（bazel/buck/clang-format 等）

**安全方法与两个被拦下的坑**：安全 tag `pre-slim-20261213` / `pre-slim2-20261213` / `pre-slim3-20261213` 指向每轮删除前的树；删除脚本用 `git ls-files` 白名单前缀 + DENY guard 双重约束。坑一：`cxx-rs/gen/{cmd,build}` 的 `Cargo.toml` 被 Cargo 解析依赖图时读取（第一轮误删后恢复）；坑二：这俩 crate 虽有 `cfg(any())` 永不编译，但 Cargo 仍要求它们的 `src/` 提供有效 target（第二轮误删 `src/` 后恢复）。每轮删除后四套验证全绿：`cargo check`、`build.py native`（C/C++ + Rust 四个二进制）、`build.py app`（Gradle）、34 项测试。

**为什么不能"快 100 倍"**：实测 native clean build 26–44 秒，编译成本几乎全在**真正被编译的第三方代码**（libsepol 67 个 .c、libcxx 1591 个 include 链上的头文件、6 个静态库），这些删了就会弄坏构建。仓库文件数减半 ≠ 编译量减半；要让编译真变快只能减少实际编译单元（换更薄的 libcxx、去掉不需要的 sepolicy 特性），那属于改架构而非删死代码，本轮不做。

**调试命令**：

```powershell
adb shell /dev/.hwroot_dev/hu -c id                       # 直接看 relay
adb shell 'for p in /proc/[0-9]*; do grep -qa libzygisk $p/maps && echo $p; done'  # zygote 注入
adb shell /data/adb/lspd/cli status --json                # Vector 状态
python backend\tools\wlz.py su -c 'dmesg | tail -80'      # 内核日志
```

---

## 目录

```
frontend/               Magisk App + native 守护/隐藏引擎 + 构建系统（原 magisk-hw-43499）
  app/ native/ scripts/ tools/ docs/   前端源码
  build.py config.prop                 构建（config.prop 不入库）
  out/                                 本地构建输出（不入库）
  docs/ROOT-HIDING-NOTES.md            隐藏引擎与 Momo 检测逆向笔记（专项附录）
backend/                宿主机工具 + 漏洞载荷 + 设备探针
  tools/wlz.py           一键 root / status / su / whitelist
  tools/build_arm.py     用 NDK 编一个 device/src 里的探针
  tools/soak.py          稳定性浸泡：定时采样 su / uptime
  device/src/            研究用 C 探针（ubridge、tracer、namespace）
  build/                 payload.so、magisk 二进制、util_functions.sh
  magisk/                zn-webui 模块源码
  docs/MODULE-OVERLAY.md 模块文件覆盖机制与 hot-install（专项附录）
```

## 构建

**payload**（漏洞载荷）：

```
git clone --depth 1 https://github.com/qwe28256/IonStack-HW
cd IonStack-HW && python build_nomake.py
copy build\WLZ-AN00\bin\cve.so ..\wlz-an00-43499\backend\build\payload.so
```

被 `LD_PRELOAD` 后 payload 会自删设备副本（`/data/local/tmp/stub/libexp.so`），属正常。

**magisk 二进制 + App**：在 `frontend/` 下构建，见 [frontend/FORK.md](frontend/FORK.md)。必须 release 构建（debug 会 SIGTRAP）：

```powershell
cd frontend
py -3 build.py -r native magisk                          # 需要 JDK 25 + magisk 版 NDK
cd app && .\gradlew.bat :apk:assembleRelease             # 需要 JDK 25
```

构建后把 `frontend/native/out/arm64-v8a/magisk` 同步到 `backend/build/magisk`，`wlz.py` 才会部署它。App 是固定包名 `com.hw.m43499` 的 release 版，签名来自 `frontend/config.prop`（不入库）；包名硬编码在 `frontend/app/build-logic/src/main/java/Setup.kt` 与 `frontend/app/core/build.gradle.kts`。**必须用 kokona 证书签名**，否则与 daemon 的 TRUSTED_CERT 不符会被自动卸载。

> **干净 clone 首次构建**：`out/generated/{flags.rs,flags.h}` 和 `native/src/*/*-rs.cpp`（cxx FFI 绑定）由构建系统自动生成、不入库。请**始终通过 `build.py native` / `build.py app` 入口构建**——它们会先生成这些文件再编译。直接跑 `cargo check` 会因缺 `flags.rs` 失败，属预期：先跑一次 `py -3 build.py native` 即可。`config.prop` 从 `config.prop.sample` 复制（至少填 `version` / `abiList`，签名项可选；不填则不签名）。

## 许可与致谢

本仓库后端代码（`backend/tools/`、`backend/device/`）以 MIT 发布，见 [LICENSE](LICENSE)；`frontend/` 遵循上游 Magisk 的 GPLv3。

其他组件遵循各自许可：[IonStack-HW](https://github.com/qwe28256/IonStack-HW)（漏洞载荷）、[Magisk](https://github.com/topjohnwu/magisk)、[Zygisk Next](https://github.com/Dr-TSNG/ZygiskNext)、[NeoZygisk](https://github.com/JingMatrix/NeoZygisk)、[Vector](https://github.com/JingMatrix/Vector) 与 LSPosed。

仅供本机型个人研究与自用，请遵守当地法律与设备厂商条款。
