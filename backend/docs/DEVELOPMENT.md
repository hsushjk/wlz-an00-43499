# 开发说明

本仓库是**前端 + 后端一体**的唯一仓库：

- `frontend/` — Magisk App 与 native 守护/隐藏引擎（原 `magisk-hw-43499`，已并入本仓库）
- `backend/` — 宿主机 root 工具、漏洞载荷与设备侧探针

改动前先读 [ARCHITECTURE.md](ARCHITECTURE.md) 与 [STABILITY.md](STABILITY.md)，
前端构建见 [../../frontend/FORK.md](../../frontend/FORK.md)。

## 布局

```
backend/
  tools/wlz.py         主工具（仅标准库）
  tools/build_arm.py   用 NDK 编 device/src 里的探针
  tools/soak.py        浸泡测试（复用 wlz.py 的 adb 层）
  device/src/          研究探针，正常流程不依赖
  build/               payload.so / magisk / util_functions.sh
  docs/                文档
frontend/
  app/ native/ scripts/ tools/ docs/   Magisk App + native 引擎源码
  build.py config.prop               构建系统（config.prop 不入库）
  out/                               本地构建输出（不入库）
```

## device/src 里的探针

| 文件 | 用途 |
| --- | --- |
| `libub_pkg.c` | ubridge 的 App 侧一半：`execve` 时把 `libub_exec.so` 塞进子进程 |
| `libub_exec.c` | ubridge 的子进程一半：恢复凭据、建 pty、交给 App、`execve` 目标命令 |
| `uforge.c` | 模拟真实 App 的 root 请求（监听 abstract socket、拉起 su、收 pty） |
| `tracer.c` | 对 libexp.so 做 ptrace 系统调用跟踪，定位崩溃首现场 |
| `initns.c` | 进入目标 pid 的 mount namespace 检查 |
| `probe_sock.c` | 探测 unix socket 可达性 |
| `ptattach.c` | 探测当前域能否 ptrace attach 目标 pid |

这些是逆向与调试用，不参与 `wlz.py root`。编译示例：

```powershell
python backend\tools\build_arm.py tracer.c tracer.exe           # 静态可执行
python backend\tools\build_arm.py libub_exec.c libub_exec.so -shared
```

NDK 查找顺序：`$ANDROID_NDK_HOME` → `$ANDROID_NDK` → `$ANDROID_HOME/ndk/*` → PATH 里的
`aarch64-linux-android21-clang`。

## 构建 payload

```powershell
git clone --depth 1 https://github.com/qwe28256/IonStack-HW
cd IonStack-HW
python build_nomake.py                    # Windows 上没有 make，脚本复刻 Makefile
copy build\WLZ-AN00\bin\cve.so ..\wlz-an00-43499\backend\build\payload.so
```

payload 被 `LD_PRELOAD` 后自行删除设备上的副本（`/data/local/tmp/stub/libexp.so`），属正常行为。

## 构建 magisk 与 APK

在仓库根目录的 `frontend/` 下：

```powershell
cd frontend
py -3 build.py -r native magisk                          # release 二进制，debug 会 SIGTRAP
cd app
.\gradlew.bat :apk:assembleRelease                       # 需要 JDK 25
```

产物：`frontend/native/out/arm64-v8a/magisk` 与
`frontend/app/apk/build/outputs/apk/release/apk-release.apk`。
`backend/build/magisk` 是二进制快照，跟随仓库；APK 不提交，发布时作为 GitHub Release 资产上传，
并更新 Release 说明里的 SHA-256。构建后需把新二进制同步到
`backend/build/magisk`，`wlz.py` 才会部署它。

App 是固定包名 `com.hw.m43499` 的 release 版（签名配置来自 `frontend/config.prop`，不入库）。
包名硬编码在 `frontend/app/build-logic/src/main/java/Setup.kt`（`applicationId`）与
`frontend/app/core/build.gradle.kts`（`APP_PACKAGE_NAME`）。旧版原包名
`com.topjohnwu.magisk` 的 App 不要再装。

## 调试

```powershell
# 设备上直接看 relay
adb shell /dev/.hwroot_dev/hu -c id

# zygote 注入检查
adb shell for p in /proc/[0-9]*; do grep -qa libzygisk $p/maps && echo $p; done

# Vector 状态
adb shell /data/adb/lspd/cli status --json

# 内核日志（root）
python backend\tools\wlz.py su -c 'dmesg | tail -80'
```
