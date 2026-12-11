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
| `root` 后 zygote 里没有 `libzygisk` | ZN 模块被禁用 / 没有 monitor（`inject_state:4`） | 在模块页启用 ZN，重跑 `root`；本版本**不再重启 zygote**（见下节），所以 ZN 的注入不会因 root 而生效——需要 ZN 时请用软重启 `stop; start` |
| `root` 后框架很慢、黑屏、system_server 反复重启 | `/vendor/bin` 的 SELinux 标签回放失败 | 重跑 `root` 让 `relabel_vendor()` 重放；不要用空 tmpfs 手工盖 `/system` |
| App 主页 Zygisk 显示「禁用」但模块能用 | App 判断 `pidof zn-daemon` 失败（域/路径） | `wlz.py status` 看 zn-daemon；重启 App；重跑 `root` |
| Vector 管理器一直「未激活」 | `vectord` 晚于 system_server，或旧 vectord 占着 socket | 重跑 `root`（会先杀旧 vectord、再起 service.sh）；本版本不再重启 zygote，所以注入 system_server 需要软重启 `stop; start` |
| 模块列表提示「zygisk 未启用，此模块暂停加载」 | 旧版 App 用内置 Zygisk 判据 | 用本仓库的 App（judge 已改为 `zn-daemon`） |
| 模块列表出现 `{ZN Magisk Compat}` | ZN 生成的临时模块 | 正常，勿启用/删除，见 [ZYGISK.md](ZYGISK.md) |
| root 在装了别的 root App 后掉线 | 第三方 root App 抢占同一套内核状态并杀 magiskd | 先 `am force-stop <那个包名>` 再重跑 `root` |
| 设备自己重启 / 黑屏 | 漏洞踩到坏页（见 [STABILITY.md](STABILITY.md)） | 重启后重跑 `root`；连续多次同地址 panic 就换 payload |
| `adb shell` 所有命令 `error: closed` 或 `sh: cannot execute` | `/system/lib64` 被空 tmpfs 盖过 | 只能重启；之后不要再覆盖 `/system` |
| 软重启后 Xposed 没了 | `stop; start` 只保留已运行的守护进程 | 重跑 `wlz.py root`（自动重载所有启用模块） |
| 普通重启后全没了 | 预期行为（root 不持久） | `python tools\wlz.py root` |
| **`/sdcard` 报 `Transport endpoint is not connected`，存储管理显示没存储** | 曾重启过 zygote，见下节 | **重启手机**即恢复；本版本已不再重启 zygote，不会再发生 |

## `/sdcard` 消失（fuse 后端被 zygote 重启打断）

**症状**：root 后 `/sdcard` 读写报 `Transport endpoint is not connected`，`df -h /sdcard`
无输出，存储管理显示「没有存储」。但文件**没丢**——`/mnt/pass_through/0/emulated`
照常可写，只是 `/storage/emulated` 这层 fuse 命中层断了。

**成因**（华为 `/system/etc/init/distributed_file.rc`）：

```
on property:init.svc.zygote=running && property:sys.boot_completed=1 \
        && property:sys.distributedfile_feature.enable=true
    restart distributedfiledaemon
        → onrestart restart distributedfileservice
```

`distributedfileservice` 就是 `/storage/emulated` 的 fuse 后端。它一重启就开一条
**新的** fuse 连接，而所有既有 peer 挂载（`/storage/emulated`、`/mnt/user/0/emulated`、
`/mnt/installer/0/emulated`、`/mnt/androidwritable/0/emulated`）仍然绑在**已死**的
那条连接上，于是访问全部 `ENOTCONN`。实测健康时只有 2 条 fuse 连接，反复重启 zygote
会累积到 6 条。

**实测否掉的三条弯路**（不要再试）：

- `setprop sys.distributedfile_feature.enable false` —— 确实能阻止 daemon 重启
  （pid 不变），但 `/sdcard` **照样断**。断连来自 zygote 重启这个动作本身。
- 把 `/vendor/bin` 的挂载 source 改成 `magisk`（让 revert 能识别）—— 隐藏变对了，
  但 zygote 重启后 `/sdcard` 仍然断。
- 手工 `umount /storage/emulated` 再让 daemon 重挂 —— 会让 fuse 挂载**整个消失**，
  `/sdcard` 回落成空的 3.7G tmpfs，比原来更糟。别这么做。

**修法（部分）**：`wlz.py` 不再主动重启 zygote。原先那次重启只为把 Zygisk / Xposed 注入
`system_server`；本 fork 不用它们，而隐藏引擎（magiskd 的 `/proc` 轮询线程）由
`magisk --whitelist enable` 直接拉起，也不需要重启 zygote。`restart_zygote()` 已删除。

**Vector 框架是残留触发源（2026-12-12 实测确认）**：仅删掉 `wlz.py` 的主动 zygote 重启
并不能完全避免断连。实测——**只要 Vector 框架（`zygisk_vector` 模块）处于启用状态，
哪怕没启用任何依赖它的模块，重启并 root 后仍然会掉 `/sdcard`**（主 zygote pid 不变，
即并非 `wlz.py` 重启 zygote 所致；root 期间 logcat 出现
`TransTdcDeathCallback: com.huawei.mdfs.DistributedFileService`，即 fuse 后端在 root
阶段被重启）。禁用 Vector 后同一流程 `/sdcard` 正常。判断是 Vector 启用后的进程活动
触发了华为 `distributed_file.rc` 的 `restart distributedfiledaemon`，属于 Vector 与
本机 fuse 后端的固有冲突，不是 `wlz.py` 的 zygote 重启。要在保留 sdcard 的前提下用
root，就在 App 模块页禁用 `zygisk_vector`；需要 ZN/Vector 时接受 sdcard 会断、用后重启。

**恢复**：已经断了的话，直接 `adb reboot`（等同于重启手机，adb 与 `/data` 全程不受影响，
不需要碰电源键）；fuse 挂载只能在正常开机时由 `distributedfileservice` 重新建立。
重启后 root 会掉，重跑 `wlz.py root` 即可。若启用着 Vector，重跑 root 后 sdcard 会再次断。

## 环境检测（Momo 等）

环境检测 App（Momo 等）看的是**自己进程里能看见什么**。四类报告项里，
两类可以按进程隐藏，两类属于全系统特征。

> **信号判定的铁证来自 native 静态逆向**（`libmahoshojo.so` 逐指令，详见
> [../../frontend/docs/ROOT-HIDING-NOTES.md](../../frontend/docs/ROOT-HIDING-NOTES.md) 第 4 节）。一个曾写错、现已纠正的点：
> "找到 su" **不是** mountinfo 扫描，而是 PATH 遍历 + `access()`。

| 报告项 | 真实来源（native 铁证） | 能否关掉 |
| --- | --- | --- |
| 找到可执行文件 `su` | `getenv("PATH")` → `strtok(":")` → 对每个分量 `access("<dir>/su", F_OK)`（也查 `%s/magisk`）。**不读 mountinfo**（0xc88c–0xca10） | **能，按应用**：`access()` 跟随符号链接；白名单外 App 的 `/vendor/bin` 被 revert 后 su 链接目标不存在→`access` 返回 -1。实测放行 Momo 时 PATH 有 su 符号链接却不报（链接目标在已 umount 的 sdcard tmpfs 里） |
| SELinux 允许 neverallow 条目 | 这套 userspace root 把内核策略里**全部 3822 个 SELinux domain 设成 permissive**（stock 策略 0 条 permissive）。与 `execmem` 无关——stock 和 root 策略里 `allow zygote zygote:process … execmem` 完全一样 | **不能**：root 固有代价。非 root（stock 策略、0 permissive）不报，root 后必报。覆盖 policy 文件无效（Momo 不读它，只读 `/sys/fs/selinux/enforce` 与 `security.selinux` xattr）；在线重载会 panic，改回 enforcing 让 su 失效 |
| 找到 Magisk | native 有 **5 组**判定：(a) PATH `%s/magisk`+`access`；(b) mountinfo 扫 `/adb/modules/`、`upperdir=`、`/data/adb/`；(c) maps 扫路径+`libriru`/`base.apk`；(d) 固定文件 `access`；(e) 属性值 `strstr("magisk")`。均已坐实存在，但**哪组=UI 那条无法静态唯一确定**（flag 汇总后映射未解开） | 隐藏引擎清 mountinfo 挂载可覆盖 (b)；其余信号按应用未必都能清。实测放行/撤销 Momo 两态都不报，所以当前配置下这一项是干净的 |
| ART 参数异常 | `__system_property_get("dalvik.vm.dex2oat-flags")` + `strstr(value,"inline-max-code-units=")`（0x115a4/0x115c8/0x1166c），另有 cmdline 第二条 | **能**：`wlz.py stop` 会 `resetprop -d` 掉它，实测这一项消失 |

> **neverallow 实测结论（2026-12-11）**：严格 diff `/vendor/etc/selinux/precompiled_sepolicy`
> （非 root stock，87301 条规则、**0 permissive**）与 root 后 `/sys/fs/selinux/policy`
> （91123 条规则、**3822 permissive**）：新增的 3822 条全是 `permissive <domain>`，
> 零删除，`execmem` 规则两边一致。**不要**再按旧说法去改 ZN 的 `sepolicy.rule` 或
> `rules.rs` 的 execmem——那不是成因。给不给某个 App 授权也不影响这一项。

> **A/B 实测（uiautomator 文字 dump，非截图）**：放行 Momo（`ns su=/vendor/bin/su, ns mg=0`）
> 与撤销 Momo（`ns su=NO, ns mg=0`）两态，详情**都只有 neverallow 一项**——
> 即当前配置下 su/Magisk/ART 三项都不触发。neverallow 按你的要求保留。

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

> **不要用 `magisk --remove-modules`**（带不带 `-n` 都一样）。它清的是**整个**
> `/data/adb/modules` 目录，不是某一个模块——11 个模块会一起消失，且 Magisk App 的
> 模块页会短暂残留旧卡片（切页重进才刷新）。要删单个模块就 `rm -rf /data/adb/modules/<id>`
> 然后重启（或软重启 `stop; start`）让 Magisk 重新扫描。
>
> 误删后的恢复：自有模块从工作区源码重新打包（`module.prop` 里 `id=` 与目录名不一致时，
> `magisk --install-module` 会在 `modules_update/<id>` 下**再套一层同名目录**，需要
> `mv $D/<id>/* $D/` 拍平）；ZN / Vector 从官方 Releases 重装；恢复后按删除前的启用状态
> 补回 `disable` 标记，并清掉残留的 `update` 标记。

## 相关文档

- 模块文件的 `.replace` / `remove` / `skip_mount` / whiteout 语义，以及
  `--hot-install` 的挂载重建原理和 worker 目录的安全约束：见 [MODULE-OVERLAY.md](MODULE-OVERLAY.md)。
  **尤其注意**：worker 目录是 `/system/bin` 等挂载的源，任何递归删除都会让这些目录变空。