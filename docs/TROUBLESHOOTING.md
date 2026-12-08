# 排障

按症状查。命令默认在仓库根目录执行。

| 症状 | 原因 | 处理 |
| --- | --- | --- |
| `[-] no adb device` | USB 模式不对 / 未授权调试 | 手机切「传输文件」模式，确认 `adb devices` 出现设备；必要时 `adb kill-server && adb start-server` |
| `[-] no relay; the exploit did not take` | 漏洞失败，内核状态残留 | 重启手机，等 `sys.boot_completed=1` 后重跑 `root`；不要连续重试 |
| 跑完 `root` 但 `su` 提示 `Permission denied` | 策略未写 / `MAGISKTMP` 缺失 | 重跑 `root`；检查 `/dev/dtag` 与 `.magisk/alt/su` 是否存在 |
| `status` 里 magisk app 一直是 `[--]` | App 未安装或包名不符 | 从 GitHub Releases 下载安装 APK（`com.hw.m43499`）；确认 `pm list packages com.hw.m43499` |
| App 显示「未安装 Magisk」但进程在跑 | libsu 缓存 / 版本读取失败 | 重开 App；仍不行则重装 App 后重跑 `root` |
| 模块安装报 `Please install Magisk v20.4+!` | 缺 `/data/adb/magisk/util_functions.sh` | 重跑 `root`（`ensure_magisk_bin()` 会补）；或手动从 APK assets 复制 |
| `zygisk` 后 zygote 里没有 `libzygisk` | `zygisksu/disable` 标记存在 / daemon 是旧的 / 没起 monitor（`inject_state:4`） | 按 [ZYGISK.md](ZYGISK.md) 的配方重来（含 `zygiskd service-stage`）；不要只重启 `zygote_secondary` |
| `zygisk` 后框架很慢、黑屏、system_server 反复重启 | `/vendor/bin` 的 SELinux 标签回放失败 | 重跑 `root` 让 `relabel_vendor()` 重放；不要用空 tmpfs 手工盖 `/system` |
| App 主页 Zygisk 显示「禁用」但模块能用 | App 判断 `pidof zn-daemon` 失败（域/路径） | `wlz.py status` 看 zn-daemon；重启 App；重跑 `zygisk` |
| Vector 管理器一直「未激活」 | `vectord` 晚于 system_server 启动 | `wlz.py xposed`（顺序已保证）；或先起 `service.sh` 再 `ctl.restart zygote` |
| `xposed` 报 `no zygote has the zygisk loader mapped` | 第 2 层没起来 | 先 `wlz.py zygisk`，成功后再 `xposed` |
| 模块列表提示「zygisk 未启用，此模块暂停加载」 | 旧版 App 用内置 Zygisk 判据 | 用本仓库的 App（judge 已改为 `zn-daemon`） |
| 模块列表出现 `{ZN Magisk Compat}` | ZN 生成的临时模块 | 正常，勿启用/删除，见 [ZYGISK.md](ZYGISK.md) |
| root 在装了别的 root App 后掉线 | 第三方 root App 抢占同一套内核状态并杀 magiskd | 先 `am force-stop <那个包名>` 再重跑 `root` |
| 设备自己重启 / 黑屏 | 漏洞踩到坏页（见 [STABILITY.md](STABILITY.md)） | 重启后重跑 `root`；连续多次同地址 panic 就换 payload |
| `adb shell` 所有命令 `error: closed` 或 `sh: cannot execute` | `/system/lib64` 被空 tmpfs 盖过 | 只能重启；之后不要再覆盖 `/system` |
| 软重启后 Xposed 没了 | `stop; start` 只保留 root 与 Zygisk | 重跑 `wlz.py xposed` |
| 普通重启后全没了 | 预期行为（root 不持久） | `python tools\wlz.py root` |

## 环境检测（Momo 等）

环境检测 App（Momo 等）看的是**自己进程里能看见什么**。四类报告项里，
两类可以按进程隐藏，两类属于全系统特征。

| 报告项 | 真实来源 | 能否关掉 |
| --- | --- | --- |
| 找到可执行文件 `su` | `/vendor/bin/su` → `/data/local/mg7/.magisk/alt/su`，PATH 全局可见 | **能，按应用**：开启白名单后，未加入允许列表的 App 启动时 su 挂载被卸载，`su` 文件对它不存在 |
| SELinux 允许 neverallow 条目 | root 的 sepolicy 给 `zygote`/`system_server` 加了 `process execmem` | 不能（root 策略本身）；其中 Zygisk 注入需要的那两条由 ZN 自带规则提供 |
| 找到 Magisk | momo 命名空间里 `.magisk/worker/vendor/bin/*.sec` 全局挂载 | 白名单可隐藏 su 挂载；worker 挂载项实测仍有 namespace 竞态，偶发可见 |
| ART 参数异常 | `dalvik.vm.dex2oat-flags=--inline-max-code-units=0`，Vector 运行时设置 | **能**：`wlz.py stop` 或 App「停止 Zygisk / 框架」会 `resetprop -d` 掉它，实测这一项消失 |

### 让指定应用看不到 su

此分支已移除 denylist，改用**白名单**：开启后默认对所有 App 隐藏 root，
只有加入允许列表的 App 能看到 su。用法：

```powershell
python tools\wlz.py whitelist on              # 开启白名单（默认对所有 App 藏 root）
python tools\wlz.py whitelist add 目标.包名     # 需要 root 的 App 才加入允许列表
python tools\wlz.py whitelist ls
```

关键实现点：`publish_su()` 把 `/vendor/bin` 的 tmpfs 挂载 **source 必须是
`magisk`**（不是 `tmpfs`）。magiskd 的 `revert_unmount()` 只卸载 source 为
`magisk` 或 root 以 `/adb/modules` 开头的挂载；早期版本用 `tmpfs` 作 source，
隐藏对它完全无效。本版本已修正，且 `root` 会原地纠正旧标签挂载。
验证（白名单生效时，未允许的进程里 su 应消失，vendor 其它二进制应保留）：

```powershell
python tools\wlz.py su -c 'magisk --whitelist exec sh -c "command -v su || echo NO_SU; ls /vendor/bin | wc -l"'
# 期望：NO_SU 和一个接近原厂的数量（约 286）
```

注意隐藏在**应用进程 specialization 时**生效：改完允许列表要强制停掉并重开目标 App
才会看到效果。实测未加入白名单的 Momo 从 4 项降到 2 项（su 与 ART 两项消失，前提是同时 stop 了 Vector）。

### 关闭态破坏最小

不需要 Zygisk/Xposed 时跑 `python tools\wlz.py stop`
（或 App 设置 → 临时 root 扩展 → 停止 Zygisk / 框架）：杀两层 daemon、删 dex2oat
属性、给两层模块打 `disable` 防止下次开机复活。`stop` 之后要恢复，
跑 `wlz.py zygisk` / `xposed`，或 App 里点对应按钮。

## 收集信息

```powershell
python tools\wlz.py status
python tools\wlz.py su -c 'dmesg | tail -50'
python tools\wlz.py su -c 'logcat -d -t 300 | grep -Ei "zygisk|vector|FATAL|AndroidRuntime"'
```

App 内：设置 → 故障排查 → 「root 后崩溃信息收集」会打包 pstore / dmesg / logcat / magisk.db
到 `/sdcard/Download/magisk-trap-<时间戳>.zip`。

## 清理与回滚

- 只清 root：重启手机。
- 清 App 数据：`pm clear com.hw.m43499`。
- 完全移除：重启后即可删除 `/data/local/mg7`、`/data/adb/modules/{zygisksu,zygisk_vector}`、
  `/data/adb/lspd`、`/data/local/vinimg`（mount 与 tmpfs 随重启消失，不会残留到下次开机）。