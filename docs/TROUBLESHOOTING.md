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
| `root` 后 zygote 里没有 `libzygisk` | ZN 模块被禁用 / 没有 monitor（`inject_state:4`） | 在模块页启用 ZN，重跑 `root`（会自动重载）；不要只重启 `zygote_secondary`，见 [ZYGISK.md](ZYGISK.md) |
| `root` 后框架很慢、黑屏、system_server 反复重启 | `/vendor/bin` 的 SELinux 标签回放失败 | 重跑 `root` 让 `relabel_vendor()` 重放；不要用空 tmpfs 手工盖 `/system` |
| App 主页 Zygisk 显示「禁用」但模块能用 | App 判断 `pidof zn-daemon` 失败（域/路径） | `wlz.py status` 看 zn-daemon；重启 App；重跑 `root` |
| Vector 管理器一直「未激活」 | `vectord` 晚于 system_server，或旧 vectord 占着 socket | 重跑 `root`（会先杀旧 vectord、再起 service.sh、再重启 zygote） |
| 模块列表提示「zygisk 未启用，此模块暂停加载」 | 旧版 App 用内置 Zygisk 判据 | 用本仓库的 App（judge 已改为 `zn-daemon`） |
| 模块列表出现 `{ZN Magisk Compat}` | ZN 生成的临时模块 | 正常，勿启用/删除，见 [ZYGISK.md](ZYGISK.md) |
| root 在装了别的 root App 后掉线 | 第三方 root App 抢占同一套内核状态并杀 magiskd | 先 `am force-stop <那个包名>` 再重跑 `root` |
| 设备自己重启 / 黑屏 | 漏洞踩到坏页（见 [STABILITY.md](STABILITY.md)） | 重启后重跑 `root`；连续多次同地址 panic 就换 payload |
| `adb shell` 所有命令 `error: closed` 或 `sh: cannot execute` | `/system/lib64` 被空 tmpfs 盖过 | 只能重启；之后不要再覆盖 `/system` |
| 软重启后 Xposed 没了 | `stop; start` 只保留已运行的守护进程 | 重跑 `wlz.py root`（自动重载所有启用模块） |
| 普通重启后全没了 | 预期行为（root 不持久） | `python tools\wlz.py root` |

## 环境检测（Momo 等）

环境检测 App（Momo 等）看的是**自己进程里能看见什么**。四类报告项里，
两类可以按进程隐藏，两类属于全系统特征。

| 报告项 | 真实来源 | 能否关掉 |
| --- | --- | --- |
| 找到可执行文件 `su` | mountinfo 里 source=`magisk` 的 `/vendor/bin` 挂载 + `.magisk/worker` 挂载，而非 PATH 里那个 su 符号链接 | **能，按应用**：白名单外 App 的 zygote/进程 ns 被 `revert_unmount()` 清掉这些挂载。实测：即便把 Momo 放进白名单、PATH 里能看到 `su`，只要 magisk/worker 挂载被清，它也不报这一项 |
| SELinux 允许 neverallow 条目 | 这套 userspace root 把内核策略里**全部 3822 个 SELinux domain 设成 permissive**（stock 策略 0 条 permissive）。与 `execmem` 无关——stock 和 root 策略里 `allow zygote zygote:process … execmem` 完全一样 | **不能**：这是 root 本身的固有代价。非 root 启动（stock 策略、0 permissive）Momo 不报此项，root 后必报。覆盖 `/sys/fs/selinux/policy` 文件无效（Momo 4.4.1 不读 policy 文件，只读 `/sys/fs/selinux/enforce` 与 `security.selinux` xattr）；在线重载策略会 kernel panic，且改回 enforcing 会让 su 失效 |
| 找到 Magisk | 同 su：mountinfo 里的 magisk/worker 挂载（`.magisk/worker/...`、`upperdir=/adb/modules`） | **能，按应用**：白名单外 App 的 ns 会被 revert；zygote ns 清理后其 fork 的子进程（含短命检测进程）都继承干净视图 |
| ART 参数异常 | `dalvik.vm.dex2oat-flags=--inline-max-code-units=0`，Vector 运行时设置 | **能**：`wlz.py stop` 会 `resetprop -d` 掉它，实测这一项消失 |

> **neverallow 实测结论（2026-12-11）**：严格 diff `/vendor/etc/selinux/precompiled_sepolicy`
> （非 root stock，87301 条规则、**0 permissive**）与 root 后 `/sys/fs/selinux/policy`
> （91123 条规则、**3822 permissive**）：新增的 3822 条全是 `permissive <domain>`，
> 零删除，`execmem` 规则两边一致。**不要**再按旧说法去改 ZN 的 `sepolicy.rule` 或
> `rules.rs` 的 execmem——那不是成因。给不给某个 App 授权也不影响这一项。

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

**双向行为（当前 fork）**：本机 logd 无 `events` buffer、`am_proc_start` 恒为 0，
且 Zygisk 关闭，原 logcat revert 引擎从不触发。fork 因此加了不依赖 logcat/Zygisk/XP
的 `/proc` 轮询引擎（`native/src/core/deny/logcat.cpp` 的 `hide_proc_poll()`）：
- 对 zygote（`u:r:zygote:s0`）和 deny target（白名单外 App）：清掉 magisk/worker 挂载。
  zygote 的 `/vendor/bin` 是全局 `shared` 组的 **slave**，在它 ns 里 umount 不传播回全局；
  但要跳过与 daemon 同 ns 的窗口（zygote 刚重启尚未 unshare），否则会删掉 root 自己的 su。
- 对白名单内 App：`restore_su_ns()` 补挂一个 **source=`sdcard`** 的 benign `/vendor/bin`
  （su→`.magisk/alt/su`、magisk→`MAGISKTMP/magisk`）。source 不能用 `magisk`，否则会被
  revert 再次清掉。因为 libsu 靠 PATH 找字面量 `su`，没有这一补挂，放行的 App 也拿不到 root。

所以"放行"与"隐藏"并不冲突：放行 App 能提权、同时 magisk/worker 挂载仍被清；
未放行 App 连 su 符号链接都看不到。改完允许列表要强制停掉并重开目标 App。
验证（白名单生效时，未允许的进程里 su 应消失，vendor 其它二进制应保留）：

```powershell
python tools\wlz.py su -c 'magisk --whitelist exec sh -c "command -v su || echo NO_SU; ls /vendor/bin | wc -l"'
# 期望：NO_SU 和一个接近原厂的数量（约 286）
```

注意隐藏按 `/proc` 轮询 + zygote ns 清理生效：改完允许列表要强制停掉并重开目标 App
才会看到效果。实测（2026-12-11）：**无论 Momo 在不在白名单里**，它都只报 neverallow 一项——
未放行时 PATH 里也看不到 su，放行后能看到 su 但 magisk/worker 挂载仍被清，两种情况都不报
"找到 su"/"找到 Magisk"。ART 项由 `wlz.py stop` 清掉。唯一剩下的是 root 固有的 neverallow。

### 关闭态破坏最小

不需要 Zygisk/Xposed 时跑 `python tools\wlz.py stop`：杀两层 daemon、删 Vector 运行时写的
dex2oat 属性。**`stop` 不改模块的启用状态**——要彻底关掉 ZN/Vector，去 Magisk App 的模块页关掉它们。
恢复时重跑 `wlz.py root`（自动重载所有已启用模块）。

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