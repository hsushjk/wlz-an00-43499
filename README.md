# Huawei Nova 6 5G (WLZ-AN00) 临时 root

在 **HarmonyOS 4.2.0.121 / kernel 5.10.43 / Android 12** 上，用 userspace 内核漏洞拿到临时 root，
并跑起自编译的 Magisk 守护、`su` 与 Magisk App。不刷分区、不解 BL、不改 boot。

**重启即失效**：重新连上电脑跑一次 `python tools\wlz.py root` 即可恢复。

![Magisk App 主页](docs/images/home.png)

---

## 快速开始

前提：手机已开 USB 调试并授权本机；已安装配套的 Magisk App（`com.hw.m43499`，
版本 `31.1` / versionCode `31100`，见 [out/app-release.apk](out/app-release.apk)）。

```powershell
python tools\wlz.py root      # 第 1 层：root（约 30 秒）
python tools\wlz.py status    # 逐层检查状态
python tools\wlz.py su -c id  # 以 root 执行命令
```

能跑通上面三条，root 就绪。Zygisk / Xposed 是可选的两层，按需再叠：

```powershell
python tools\wlz.py zygisk    # 第 2 层：Zygisk Next（会重启一次 zygote）
python tools\wlz.py xposed    # 第 3 层：Vector Xposed 框架（会再重启一次 zygote）
```

## 三层能力

| 层 | 命令 | 装了什么 | 依赖 | 重启影响 |
| --- | --- | --- | --- | --- |
| root | `root` | relay + magiskd + `su` + `/vendor/bin` 影子 | 无 | 全部失效，需重跑 |
| Zygisk | `zygisk` | Zygisk Next 的 `zn-daemon`，注入 zygote | 第 1 层 | zygote 重启后需重跑 |
| Xposed | `xposed` | Vector 的 `vectord` + 系统桥 | 第 2 层 | 需再跑一次 `xposed` |

三层互相独立：只要 root 装模块跑脚本就只跑 `root`；要 Zygisk 模块（Shamiko 等）再跑 `zygisk`；
要 Xposed 模块才需要 `xposed`。

## 工作链路

```
exploit (LD_PRELOAD libexp.so, shell 域)
  └─ root relay  /dev/.hagisk_dev/hu            (uid 0, u:r:toolbox:s0)
       └─ magiskd  /data/local/mg7/magisk        (无 magiskinit 的 Magisk v31.1 fork)
            ├─ su        /data/local/mg7/.magisk/alt/su → /vendor/bin/su（tmpfs 影子）
            └─ modules   /data/adb/modules         （App 安装、启用、禁用）
```

| 环节 | 说明 |
| --- | --- |
| 漏洞 | 设备自带 `libexp.so`（CVE-2026-43499 内核洞）。必须在 `sys.boot_completed=1` 之后以 `LD_PRELOAD` 方式加载到 `sh` 里执行，约 15–18 秒拿到 root relay |
| relay | 漏洞留下的 `/dev/.hagisk_dev/hu`，可 `-c '命令'` 以 root 执行，域为 `u:r:toolbox:s0` |
| magiskd | 配套 Magisk fork（[magisk-hw-43499](https://github.com/hsushjk/magisk-hw-43499)）。没有 magiskinit：守护自己在 `/data/local/mg7` 建 `.magisk/{bin,alt,device}`、安装 `su`、写版本信息，并补跑模块脚本 |
| su | 内核拒绝执行 0700 目录里的二进制，因此守护把 `su` 发布到 `.magisk/alt/su`（0755），再在 `/vendor/bin` 上盖 tmpfs 放 `su`/`magisk` 软链——App 的 `$PATH` 只认这一条路 |
| App | fork 版 App 跳过上游的「运行环境检查」，并修正了 libsu 一次性缓存导致的 root 误判 |

更细的机制见 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)。

## 命令参考

| 命令 | 说明 |
| --- | --- |
| `root [--mode standard\|disable]` | 等开机完成 → 缺 relay 就跑漏洞 → 选模块处理方式 → 部署并重启 magiskd → 发布 `/dev/dtag` 提示 → 授权 App 与 shell → 盖 `/vendor/bin` → 打印状态 |
| `zygisk` | 删 `zygisksu/disable`、重起 `zn-daemon`、`ctl.restart zygote`，校验 zygote maps 里的 `libzygisk` |
| `xposed` | 第 2 层之上先起 `vectord`，再重启 zygote，用 `cli status --json` 校验系统桥 |
| `status` | 依次检查 relay / magiskd / su / Magisk App / zn-daemon / 注入 / vectord / 系统桥 |
| `su [-c] <命令>` | 通过 `su` 执行；`-c` 可省略 |

环境变量（都有默认值，可选）：

| 变量 | 作用 |
| --- | --- |
| `ADB` | adb 可执行文件路径。默认 `$ANDROID_HOME/platform-tools/adb`，再退回 PATH |
| `ANDROID_SERIAL` | 多设备时指定序列号（与 adb 自身语义一致） |
| `WLZ_MAGISK` | 要部署的 magisk 二进制。默认 `build/magisk` |
| `WLZ_APK` | Magisk APK 路径（仅用于取 `util_functions.sh`）。默认 `out/app-release.apk`（缺失时回退 `out/app-debug.apk`） |

`--binary <path>` 可单独指定 magisk；其余参数无。

## 模块处理方式

拿到临时 root、部署守护之前会问一次：

```
[?] 获取 root 前的模块处理方式：
    1) 标准流程 —— 模块保持原样
    2) 模块预先禁用 —— 给所有已安装模块加上 .disable，重启后一律不加载
```

选 2 时给 `/data/adb/modules/*` 每个模块打 `.disable`（已打过跳过），适合「装完模块就开不了机」；
开机后逐个删掉对应模块的 `.disable` 恢复。非交互场景默认走 1，也可显式 `root --mode disable`。

## Magisk App（配套 fork）

- 版本号与上游一致（`31.1`，versionCode `31100`），`magisk -v` → `31.1:MAGISK:R`。
- 主页只显示当前已安装版本，没有「重新安装 / 更新」按钮，避免误触。
- 顶栏只剩电源菜单；菜单里的**软重启**会先弹确认框，执行 `stop; sleep 2; start` 重启全部用户态
  （EMUI 会静默忽略 `reboot userspace`）。root 与 Zygisk 保留，Xposed 需要重跑 `wlz.py xposed`。
- 设置页：`临时 root 扩展`（启动 Zygisk / 启动 Zygisk+Xposed / 停止）→ 主题语言 → Superuser →
  Magisk → 故障排查；原来的「App」栏（随机包名、检查更新、DoH、更新通道、下载路径）已删除。
- 主页底部：仓库 → 关于上游 → 支持上游。
- 模块列表按 `zn-daemon` 是否在跑判断 Zygisk 是否可用，使用 Zygisk Next 时不会误报「暂停加载」。
- 设置 → 故障排查 →「root 后崩溃信息收集」：打包 pstore / dmesg / logcat / magisk.db 到
  `/sdcard/Download/magisk-trap-<时间戳>.zip`。

App 与工具链都不自动安装 App，也不会在 root 后自动更新它。

## 已知限制

- **不能持久**：重启、断电、`kill magiskd` 都会失去 root，重跑 `root` 即可。
- **官方 Zygisk 开关无效**：没有 magiskinit，App 里那个开关走官方路径，保持关闭；Zygisk 走第 2 层。
- **Ramdisk 显示「是」**：界面文案，本机并没有 boot ramdisk。
- **App 的「重新安装」**：指向官方安装流程（需要 boot 镜像补丁），本机不会成功，忽略即可。
- **SELinux**：`enforce=1`；可用域是漏洞留下的 `u:r:toolbox:s0`，`su` 子进程也在该域，
  访问 `untrusted_app` 的路径需要单独放行或改用 App 自己执行。
- **Hagisk App**：会抢占同一套内核状态并杀掉 magiskd；先 `am force-stop com.luelue.hagisk` 再重跑。
- 漏洞每次失败后**必须重启**再试（内核状态会残留）。

## 稳定性

漏洞是在改内核内存，执行后会「retain reclaimed kernel pages」；这些页之后一旦被回收或重用，
内核可能出错。实测：带 root 的普通重启是干净的；`magiskpolicy --live` 必崩（不要手工跑）。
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
out/app-release.apk    配套 Magisk App（个人签名 release 版）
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
`gradlew :apk:assembleRelease`），本机 debug 版一启动就 SIGTRAP。

## 许可与致谢

本仓库代码（`tools/`、`device/`）以 MIT 发布，见 [LICENSE](LICENSE)。

其他组件遵循各自许可：
[IonStack-HW](https://github.com/qwe28256/IonStack-HW)（漏洞载荷）、
[Magisk](https://github.com/topjohnwu/magisk)、
[Zygisk Next](https://github.com/Dr-TSNG/ZygiskNext)、
[Vector](https://github.com/JingMatrix/Vector) 与 LSPosed。

仅供本机型个人研究与自用，请遵守当地法律与设备厂商条款。