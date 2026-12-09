# Huawei Nova 6 5G (WLZ-AN00) 临时 root

**HarmonyOS 4.2.0.121 / kernel 5.10.43**

![Magisk App 主页](docs/images/home.png)

---

## 快速开始

准备：手机已开 USB 调试；安装配套的 Magisk App（[Releases](https://github.com/hsushjk/wlz-an00-43499/releases) 里的 `magisk-hw-43499-31.1.apk`，或自己构建）。

Zygisk / Xposed 现在由**用户自己刷官方 zip**：在 Magisk App 的模块页安装
[Zygisk Next](https://github.com/Dr-TSNG/ZygiskNext/releases) 和 [Vector](https://github.com/JingMatrix/Vector/releases)，
并在模块页启用它们（安装/启用/移除都是标准 Magisk 操作，不再有内置模块）。两层都实测兼容官方包。

```powershell
python tools\wlz.py root      # 第 1 层：root（约 30 秒）
python tools\wlz.py status    # 逐层检查状态
python tools\wlz.py su -c id  # 以 root 执行命令
```

能跑通上面三条，root 就绪。装好并启用官方模块后，Zygisk / Xposed 按需启动：

```powershell
python tools\wlz.py zygisk    # 第 2 层：启动 Zygisk Next（会重启一次 zygote）
python tools\wlz.py xposed    # 第 3 层：启动 Vector Xposed 框架（会再重启一次 zygote）
python tools\wlz.py stop      # 关掉上面两层，回到纯 root 状态（不改模块的启用状态）
```

> 注意：临时 root 环境没有开机脚本阶段，所以每次 reboot 或 `root` 之后，即使模块已启用，也要再跑一次
> `zygisk` / `xposed`（或在 App「临时 root 扩展」里点对应按钮）来把守护进程拉起来。

## 能力

| 层 | 命令 | 装了什么 | 依赖 | 重启影响 |
| --- | --- | --- | --- | --- |
| root | `root` | relay + magiskd + `su` + `/vendor/bin` 影子 | 无 | 全部失效，需重跑 |
| Zygisk | `zygisk` | Zygisk Next 的 `zn-daemon`，注入 zygote | 第 1 层 | zygote 重启后需重跑 |
| Xposed | `xposed` | Vector 的 `vectord` + 系统桥 | 第 2 层 | 需再跑一次 `xposed` |

三层互相独立：只要 root 装模块跑脚本就只跑 `root`；要 Zygisk 模块（Shamiko 等）再跑 `zygisk`；
要 Xposed 模块才需要 `xposed`。`stop` 会关掉后两层并清掉 Vector 运行时写的 dex2oat 属性，
回到纯 root 状态——这是痕迹最小的形态；App 里对应的就是「停止 Zygisk / 框架」。
su 路径、模块挂载和 root sepolicy 属于 root 本身，无法在不牺牲 root 的前提下撤销，
详见 [docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md) 的「环境检测」一节。

## 工作链路

```
exploit (LD_PRELOAD libexp.so, shell 域)
  └─ root relay  /dev/.hwroot_dev/hu            (uid 0, u:r:toolbox:s0)
       └─ magiskd  /data/local/mg7/magisk        (无 magiskinit 的 Magisk v31.1 fork)
            ├─ su        /data/local/mg7/.magisk/alt/su → /vendor/bin/su（tmpfs）
            └─ modules   /data/adb/modules         （App 安装、启用、禁用）
```

| 环节 | 说明 |
| --- | --- |
| 漏洞 | 设备自带 `libexp.so`（CVE-2026-43499 内核洞）。必须在 `sys.boot_completed=1` 之后以 `LD_PRELOAD` 方式加载到 `sh` 里执行，约 15–18 秒拿到 root relay |
| relay | 漏洞留下的 `/dev/.hwroot_dev/hu`（路径写死在 payload 里），可 `-c '命令'` 以 root 执行，域为 `u:r:toolbox:s0` |
| magiskd | 配套 Magisk fork（[magisk-hw-43499](https://github.com/hsushjk/magisk-hw-43499)）。没有 magiskinit：守护自己在 `/data/local/mg7` 建 `.magisk/{bin,alt,device}`、安装 `su`、写版本信息，并补跑模块脚本 |
| su | 内核拒绝执行 0700 目录里的二进制，因此守护把 `su` 发布到 `.magisk/alt/su`（0755），再在 `/vendor/bin` 上盖 tmpfs 放 `su`/`magisk` 软链——App 的 `$PATH` 只认这一条路 |
| App | fork 版 App 跳过上游的「运行环境检查」，并修正了 libsu 一次性缓存导致的 root 误判 |

更细的机制见 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)。

## 命令参考

| 命令 | 说明 |
| --- | --- |
| `root [--mode standard\|disable]` | 等开机完成 → 缺 relay 就跑漏洞 → 选模块处理方式 → 部署并重启 magiskd → 发布 `/dev/dtag` 提示 → 授权 App 与 shell → 盖 `/vendor/bin` → 打印状态。standard 模式不动模块的启用状态；只有选 `disable` 才给所有模块打 `.disable`（防崩兜底） |
| `zygisk` | 确认 ZN 模块已装且启用 → 重起 `zn-daemon`、跑 `zygiskd service-stage` 起 monitor、`ctl.restart zygote`，校验 zygote maps 里的 `libzygisk` |
| `xposed` | 第 2 层之上先起 `vectord`（PATH 带 Magisk busybox，官方 service.sh 无需改动），再重启 zygote，用 `cli status --json` 校验系统桥 |
| `stop` | 杀 `vectord`/`zn-daemon`、`resetprop -d dalvik.vm.dex2oat-flags`，回到纯 root；**不改模块的启用状态** |
| `layers` | 只读报告 ZN / Vector 的安装、启用、守护状态。模块的安装/开关都在 Magisk App 的模块页自己做 |
| `status` | 依次检查 relay / magiskd / su / Magisk App / zn-daemon / 注入 / vectord / 系统桥 |
| `su [-c] <命令>` | 通过 `su` 执行；`-c` 可省略 |
| `whitelist [on\|off\|add PKG\|rm PKG\|ls\|status]` | Shamiko 式隐藏：默认对所有 App 藏 root，只有白名单里的包能看到（见下） |

环境变量（都有默认值，可选）：

| 变量 | 作用 |
| --- | --- |
| `ADB` | adb 可执行文件路径。默认 `$ANDROID_HOME/platform-tools/adb`，再退回 PATH |
| `ANDROID_SERIAL` | 多设备时指定序列号（与 adb 自身语义一致） |
| `WLZ_MAGISK` | 要部署的 magisk 二进制。默认 `build/magisk` |
| `WLZ_APK` | Magisk APK 路径（仅用于取 `util_functions.sh`）。默认 `out/app-release.apk`（本地构建产物，缺失时可从 Releases 下载后重命名） |

`--binary <path>` 可单独指定 magisk；其余参数无。

## 模块处理方式

拿到临时 root、部署守护之前会问一次：

```
[?] 获取 root 前的模块处理方式：
    1) 标准流程 —— 模块保持原样
    2) 模块预先禁用 —— 给所有已安装模块加上 .disable
```

选 2 时给 `/data/adb/modules/*` 每个模块打 `.disable`（已打过跳过），适合「root获取后死机」；

## 统一访问列表 / 白名单（Shamiko 式 + native su 闸门）

App 底部「访问权限」tab 是唯一入口：所有已安装应用一个列表、一个勾选，
一次同时写 `allowlist`（root 可见性）与 `policies`（su 授权）。**未加入列表的应用
既看不到 root 也拿不到 su**——后者由 native 闸门强制保证：绕过 App 直接调 `su`、
或只往 `policies` 写授权而不进 `allowlist`，一样拿不到 root。管理器与 shell(uid 2000)
始终保留。勾选受生物识别保护，进入该 tab 会自动开启白名单模式。

命令行同样可用（状态存在 `allowlist` DB 表）：

```
python wlz.py whitelist on              # 开启：默认对所有 App 藏 root
python wlz.py whitelist add com.xxx.app  # 允许整个 App（所有进程）看到 root + 拿到 su
python wlz.py whitelist add com.xxx.app com.xxx.app:remote  # 只放行这一个进程
python wlz.py whitelist rm com.xxx.app   # 撤销整包规则
python wlz.py whitelist ls               # 列出白名单（整包=裸包名，进程=pkg:process）
python wlz.py whitelist adduid 10283     # 原始 uid 规则：覆盖共用此 uid 的一切包/进程
python wlz.py whitelist rmduid 10283     # 撤销 uid 规则
python wlz.py whitelist status           # 查询开关状态
python wlz.py whitelist off              # 关闭：root 恢复对所有 App 可见
```

**进程级细粒度**：`add pkg process` 只让该进程（如 `com.pkg:remote`）看到 root，同一 App
的其它进程继续隐藏。真机验证：WPS 整包放行时主进程与 `:pushservice` 均 29 个挂载；
只放行主进程后，`:pushservice` 降为 0。判定走 logcat 引擎的 `am_proc_start` 进程名，
不依赖 Magisk 内置 Zygisk（本机是 ZN 独立注入）。注意进程级**只管可见性**——su 授权
是 uid 级的，进程级条目配合 policies 授权即可拿到 su。App 的「访问权限」只管整包规则。

**uid 级规则（最强）**：`adduid <uid>` 直接把整个 uid 加入允许列表——共享 `sharedUserId` 的
包组、应用分身/克隆（不同 uid 则是独立规则）全部覆盖。uid 命中时包/进程规则冗余，CLI `ls`
以 `#10283` 这样的 `#` 开头行显示（包名不可能含 `#`，无歧义）。App 规则编辑对话框里
"整个 uid" 开关管理同一条规则，开启时下面的整包/进程子设置自动禁用。

此分支已**彻底移除原版 Magisk 的排除列表（denylist）**，白名单是唯一的隐藏机制：
底层由 `magisk --whitelist` CLI 管理，`utils.cpp::allowlist_contains_uid()` 经 cxx bridge
接到 `su/daemon.rs` 与 `su/db.rs`，开启时重启隐藏引擎并杀掉已缓存的 zygote/app_zygote
使隐藏立即生效。真机 Momo 4.4.1：开启后检测项从 4 项降到 1 项（仅剩 SELinux neverallow）。
注意：白名单只隐藏「可见性」类特征，SELinux neverallow 规则、常驻进程自身的 maps、
root 目录全局存在这三类硬伤它解决不了。`uid < 10000` 的豁免已收紧为只保留
root(0)/shell(2000)/webview(1053)/isolated(-1)；其它系统签名的厂商应用（如天际通
uid 5525）不再豁免，重启其进程后挂载视图会被清空（真机 29→0），su 也被 native 闸门拒绝。

## Magisk App（配套 fork）

- 版本号与上游一致（`31.1`，versionCode `31100`），`magisk -v` → `31.1:MAGISK:R`。
- 主页只显示当前已安装版本，状态区是 SELinux / Zygisk / Xposed 三格（不再显示 Ramdisk）；没有「重新安装 / 更新」按钮，避免误触。
- 顶栏只剩电源菜单（重启/软重启/Recovery/Bootloader/Download/EDL）；菜单里的**软重启**会先弹确认框，
  执行 `stop; sleep 2; start` 重启全部用户态（EMUI 会静默忽略 `reboot userspace`）。root 与 Zygisk 保留，
  Xposed 需要重跑 `wlz.py xposed`。**已移除「安全模式」菜单项**：native 侧 (`bootstages.rs`) 在本机刻意
  忽略 bootloop 计数（`let safe_mode = key_combo;`），且临时 root 没有 boot-complete 阶段去重置它，
  计数器每次重启 magiskd 都 +1，导致该菜单项随机自动打勾；模块启用/禁用现在统一在模块页管理。
- 设置页：`临时 root 扩展` 顶部显示两个层模块的开关状态（`Zygisk Next：开/关 · Vector：开/关`），
  下面是 加载模块 / 启动 Zygisk / 启动 Zygisk+Xposed / 停止 四个操作；→ 主题语言 → Magisk → 超级用户 →
  故障排查。原来的「App」栏（随机包名、检查更新、DoH、更新通道、下载路径）已删除。
  白名单开关/入口已从设置页移除，统一由底部「访问权限」tab 管理；超级用户的身份验证、多用户模式、
  挂载命名空间模式三个设置项也已移除（授权只由访问权限列表决定，后两项在本机单用户架构下无意义）。
- **Zygisk Next / Vector 由用户自己刷官方 zip 安装**，不再预置、不再隐藏：模块页能正常看到它们并开关/移除。
  实测官方 ZN 1.5.3、Vector 2.2 均兼容；唯一的坑是官方 Vector 的 `service.sh` 用了
  `unshare --propagation`（本机 toybox 不支持），但 Magisk 自带 busybox 支持——启动脚本把 busybox 目录加进
  PATH 即可，模块文件一字不改。App 和 `wlz.py` 的启动按钮都已按此处理。APK 因此不再内嵌两个模块包（体积从
  约 38.6 MB 降到约 30.3 MB）。
- 主页底部：仓库 → 关于上游 → 支持上游。
- 模块列表按 `zn-daemon` 是否在跑判断 Zygisk 是否可用，使用 Zygisk Next 时不会误报「暂停加载」。
- **加载模块**：临时 root 之后新装的模块（例如带 `system/` 覆盖目录的）要重启 magiskd 重跑
  post-fs-data 才会 magic-mount；点此按钮即执行，用 `pidof` 精确杀守护进程并轮询确认它回来，
  期间 root 会短暂中断。**不会**改动任何模块的 disable 标记——模块是否启用由模块页决定。
- 设置 → 故障排查 →「root 后崩溃信息收集」：打包 pstore / dmesg / logcat / magisk.db 到
  `/sdcard/Download/magisk-trap-<时间戳>.zip`。

App 与工具链都不自动安装 App，也不会在 root 后自动更新它。

## 已知问题/限制

- **SELinux**：`enforce=1`；可用域是漏洞留下的 `u:r:toolbox:s0`，`su` 子进程也在该域，
  访问 `untrusted_app` 的路径需要单独放行或改用 App 自己执行。

## 稳定性

漏洞是在改内核内存，执行后会「retain reclaimed kernel pages」；这些页之后一旦被回收或重用，
内核可能出错。实测：带 root 的普通重启是干净的；`magiskpolicy --live` 必崩
载荷已加 `HW_TSEC_INPLACE=1`（cred 安全块写回内核自己的 slab 对象），脚本默认开启。

规范：每次开机只跑一次漏洞；不要反复重跑「加固」；不要杀漏洞进程；出问题重启重来。
完整实验记录与取舍见 [docs/STABILITY.md](docs/STABILITY.md)，Zygisk/Xposed 细节见
[docs/ZYGISK.md](docs/ZYGISK.md)，排障见 [docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md)。

## 目录

```
tools/wlz.py            一键 root / zygisk / xposed / status / su
tools/build_arm.py      用 NDK 编一个 device/src 里的探针
tools/soak.py           稳定性浸泡：定时采样 su / uptime
device/src/             研究用 C 探针（ubridge、tracer、namespace）
build/                  payload.so、magisk 二进制、util_functions.sh
out/                    本地构建输出（不入库；APK 发布在 GitHub Releases）
docs/                   架构、稳定性、Zygisk、排障、开发说明
```

## 构建

**payload**（漏洞载荷）：

```
git clone --depth 1 https://github.com/qwe28256/IonStack-HW
cd IonStack-HW && python build_nomake.py
copy build\WLZ-AN00\bin\cve.so ..\wlz-an00-43499\build\payload.so
```

**magisk 二进制 + App**：见 [magisk-hw-43499](https://github.com/hsushjk/magisk-hw-43499)
的 `FORK.md`。注意必须用 release 构建（`python build.py -r native magisk` 与
`gradlew :apk:assembleRelease`）

## 许可与致谢

本仓库代码（`tools/`、`device/`）以 MIT 发布，见 [LICENSE](LICENSE)。

其他组件遵循各自许可：
[IonStack-HW](https://github.com/qwe28256/IonStack-HW)（漏洞载荷）、
[Magisk](https://github.com/topjohnwu/magisk)、
[Zygisk Next](https://github.com/Dr-TSNG/ZygiskNext)、
[Vector](https://github.com/JingMatrix/Vector) 与 LSPosed。

仅供本机型个人研究与自用，请遵守当地法律与设备厂商条款。
