# Huawei Nova 6 5G (WLZ-AN00) 临时 root

本项目是基于 userspace 的 root，并非标准 Magisk 环境。适用于 WLZ-AN00 / HarmonyOS 4.2.0.121 / kernel 5.10.43，理论上这套方案经过移植也可以适用于其它华为手机/只能用magisk管理器的手机

![Magisk App 主页](backend/docs/images/home.jpg)

- `frontend/` — Magisk App 与 native 守护/隐藏引擎
- `backend/` — 宿主机 root 工具、漏洞载荷、设备侧探针
- `module/` - 衍生模块，适用于华为/HMOS 系统，可选刷入。

## 本项目兼容的Zygisk和框架（可选使用）

- 实测兼容的Zygisk：[NeoZygisk](https://github.com/JingMatrix/NeoZygisk) ，[ZygiskNext(闭源)](https://github.com/Dr-TSNG/ZygiskNext) 
- 实测兼容的框架：[Vector](https://github.com/JingMatrix/Vector) 
> 若要使用 `ZygiskNext` ，推荐一并刷入 `zn-webui` 来获得WebUI能力，见下文

## 衍生模块（可选刷入）

可通过`releases`页下载`modules.optional.zip`

也可通过仓库`module/`找单个模块

| # | 压缩包 | 模块名称（ID） | 主要功能 | 实现要点 |
|---|--------|---------------|---------|---------|
| 1 | `anti_root_detect.zip` | 反 Root 检测（华为 STP）<br>`anti_root_detect` | 让 HMOS 和华为系 App 认为环境正常，不针对第三方 App 的 root 检测 | 停止 `hwsecurity-hal`，并把 `persist.sys.root.status` 改写为 `0`；由 watchdog 进程守护，可随时开关 |
| 2 | `hmos-slimmer.zip` | (慎用)hmos 瘦身<br>`hmos-slimmer` | 批量禁用华为生态功能以“瘦身”，默认全禁；可编辑 `config.sh` 选择保留项 | 8 组开关：多设备协同、投屏、分享、桌面模式、AI 助手、推送、华为账号、应用市场；每组整组禁用对应包名 + prop + settings。|
| 3 | `kill_ads.zip` | 禁用华为推荐/广告<br>`kill_ads` | 关闭系统推荐与广告 | 禁用 `magazine`、`recsys`、`suggestion`、`searchservice`、`ohos.search` 等包，并置零相关广告 settings（如 `magazine_unlock_enabled`、`location_huawei_ads`） |
| 4 | `kill_telemetry.zip` | 禁用遥测/数据采集<br>`kill_telemetry` | 关闭华为诊断/数据上报 | 禁用 `hiview`、`hiviewtunnel`，关闭 bastet 服务及 hiview 上报相关 prop |
| 5 | `kill-sched.zip` | (不建议使用)禁用性能调度<br>`kill-sched` | 关闭华为性能调度策略 | 禁用 `com.huawei.iaware`、`com.huawei.powergenie`，并关闭 `persist.sys.iaware` 等调度 prop |
| 6 | `kill-update.zip` | 禁用系统更新<br>`kill-update` | 屏蔽华为 OTA 系统更新 | 禁用 `dupdateengine`、`hwouc`，同时可阻止系统完整性检查 |
| 7 | `no-pure.zip` | 停用纯净模式<br>`no-pure` | 关闭安装器查验、主动防御与风控，并把新装 App 自动拉入免报白名单 | 改写纯净模式/风控相关 prop 和 settings（如 `pure_mode_enable`、`package_verifier_enable`、`app_check_risk`）|
| 8 | `zn-webui.zip` | ZN WebUI<br>`zn-webui` | 用浏览器访问 Zygisk Next 管理器（`http://127.0.0.1:18080/`），无需 KSU bridge | 从官方 ZN 模块复制 webroot，注入桥接 shim，用 busybox httpd 起本地服务；自动跟随官方 ZN webroot 版本 |

## 快速开始

准备：手机已开 USB 调试；已安装 Releases 里的 `magisk-hw-43499-31.1.apk`，或从 `frontend/` 自己构建）。在仓库根目录执行：

```powershell
python backend\tools\wlz.py root      # root + 自动重载所有已启用模块（约 60 秒，若失败重启手机再试）
python backend\tools\wlz.py status    # 检查状态
python backend\tools\wlz.py su -c id  # 以 root 执行命令
python backend\tools\wlz.py stop      # 停掉模块守护进程，回到纯 root（不改模块启用状态）
```
## 命令参考

| 命令 | 说明 |
| --- | --- |
| `root [--mode standard\|disable]` | 等开机完成 → 缺 relay 就跑漏洞 → 选模块处理方式 → 部署并重启 magiskd → 发布 `/dev/dtag` → 授权 App 与 shell →  `/vendor/bin` → 自动重载所有启用模块（各自 `service.sh`，Vector 启用时加 busybox PATH）→ 打印状态。standard 不动模块启用状态；只有 `disable` 才给所有模块打 `.disable`|
| `stop` | 杀 `vectord` / `zn-daemon` / `zygisk-ptrace64`、`resetprop -d dalvik.vm.dex2oat-flags`，回到纯 root；不改模块的启用状态 |
| `status` | 依次检查 relay / magiskd / su / Magisk App / zn-daemon / 注入 / vectord / 桥 |
| `su [-c] <命令>` | 通过 `su` 执行；`-c` 可省略 |
| `whitelist [on\|off\|add PKG\|rm PKG\|ls\|adduid UID\|rmduid UID\|status]` | 类 Shamiko 式隐藏：默认对所有 App 藏 root，只有白名单里的包能看到（见下） |

环境变量（都有默认值，可选）：

| 变量 | 作用 |
| --- | --- |
| `ADB` | adb 可执行文件路径。默认 `$ANDROID_HOME/platform-tools/adb`，再退回 PATH |
| `ANDROID_SERIAL` | 多设备时指定序列号（与 adb 自身语义一致） |
| `WLZ_MAGISK` | 要部署的 magisk 二进制。默认 `backend/build/magisk` |
| `WLZ_APK` | Magisk APK 路径（仅用于取 `util_functions.sh`）。默认 `frontend/out/app-release.apk`，回退 `frontend/out/app-debug.apk` |

## 统一访问列表 / 白名单（Shamiko 式 + native su 闸门）

App 底部「访问权限」tab 是唯一入口：所有已安装应用一个列表、一个勾选，一次同时写 `allowlist`（root 可见性）与 `policies`（su 授权）。未加入列表的应用既看不到 root 也拿不到 su——后者由 native 闸门强制保证：绕过 App 直接调 `su`、或只往 `policies` 写授权而不进 `allowlist`，一样拿不到 root。管理器与 shell(uid 2000) 始终保留。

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

此分支已彻底移除原版 Magisk 的排除列表（denylist），白名单是唯一的隐藏机制：由 `magisk --whitelist` CLI 管理，`utils.cpp::allowlist_contains_uid()` 经 cxx bridge 接到 `su/daemon.rs` 与 `su/db.rs`，开启时重启隐藏引擎。真机 Momo 4.4.1：开启后检测项仅剩 SELinux neverallow。

## 构建

payload（漏洞载荷）：

```
git clone --depth 1 https://github.com/qwe28256/IonStack-HW
cd IonStack-HW && python build_nomake.py
copy build\WLZ-AN00\bin\cve.so ..\wlz-an00-43499\backend\build\payload.so
```

被 `LD_PRELOAD` 后 payload 会自删设备副本（`/data/local/tmp/stub/libexp.so`），属正常。

magisk 二进制 + App：在 `frontend/` 下构建，见 [frontend/FORK.md](frontend/FORK.md)。：

```powershell
cd frontend
py -3 build.py -r native magisk                          # 需要 JDK 25 + magisk 版 NDK
cd app && .\gradlew.bat :apk:assembleRelease             # 需要 JDK 25
```

构建后把 `frontend/native/out/arm64-v8a/magisk` 同步到 `backend/build/magisk`，`wlz.py` 才会部署它。App 是固定包名 `com.hw.m43499` 的 release 版，签名来自 `frontend/config.prop`；包名硬编码在 `frontend/app/build-logic/src/main/java/Setup.kt` 与 `frontend/app/core/build.gradle.kts`。App 必须与 native 用同一份 `config.prop` 签名：`build.py` 会从 keystore 自动导出证书、编译进 daemon 的 `TRUSTED_CERT`；两者不一致时 App 会被自动卸载。

## 其它文档

- [实现细节与排障](backend/docs/DETAILS.md)
- [模块文件覆盖机制](backend/docs/MODULE-OVERLAY.md)
- [Root 检测与隐藏引擎](frontend/docs/ROOT-HIDING-NOTES.md)

## 许可与致谢

本仓库整体以 GPL-3.0 发布，见 [LICENSE](LICENSE)；`frontend/` 沿用上游 Magisk 的 GPLv3。

其他组件遵循各自许可：[IonStack-HW](https://github.com/qwe28256/IonStack-HW)（漏洞载荷）、[Magisk](https://github.com/topjohnwu/magisk)、[Zygisk Next](https://github.com/Dr-TSNG/ZygiskNext)、[NeoZygisk](https://github.com/JingMatrix/NeoZygisk)、[Vector](https://github.com/JingMatrix/Vector) 与 LSPosed。

仅供本机型个人研究与自用，请遵守当地法律与设备厂商条款。
