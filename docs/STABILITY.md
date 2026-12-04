# 稳定性

漏洞是在改内核内存，不是内存安全 bug：执行过程中它会改写若干对象，并「retain reclaimed
kernel pages」（日志里的 `stability keeper`）。这些页之后一旦被系统回收或重新分配，内核就可能
出错。这一页记录实测到过的崩溃、已经做掉的加固，以及使用上的硬性规范。

## 观测到的问题

| 现象 | 现场 | 根因 | 状态 |
| --- | --- | --- | --- |
| 关机 / 重启后 `mm/slub.c:4431` BUG | `pc: kfree+0x131c`，`lr: put_cred_rcu+0x98` | 伪造的 `task_security_struct`（sid 73）指向被扣住的页，`security_cred_free()` 把它 `kfree()` | 已修：`HW_TSEC_INPLACE=1` 把安全块写回对象自己的 24 字节 slab |
| 执行 `magiskpolicy --live` 必崩 | `policydb_destroy+0x7f0` Oops → 重启 | 载入策略触发内核 `policydb_destroy`，踩到被改写的页 | 不修：流程不需要 live 策略，禁止手工执行 |
| CFI failure → 黑屏 | `CFI failure ... filp_close` | 被改写页上的函数指针被重新分配 | 已修：`HW_TSEC_INPLACE` 与 fake_task 的 `__state/on_rq/cpus_ptr` 补齐 |
| 偶发 `try_to_wake_up+0x740` 空 `cpus_ptr` | stamp panic | fake task 缺字段 | 已修：payload 内补 `__state/on_rq/cpus_ptr` |
| 多次尝试后内核不稳定 | 第二次跑 exp 才失败 | 首次尝试残留 | 已修：`EXPLOIT_ATTEMPTS=8` + 每轮清理 `noise.log`、`HOME=stub` |
| 僵尸进程堆积 | `/data/local/tmp` 每轮多一个 `libexp-*` | payload 线程池出口问题 | 已修：fork 版载荷更新 |
| 拿到 root 后仍被判定「未授权」 | App 显示已安装但 su 失败 | 策略表没写 / MAGISKTMP 缺失 | 已修：`grant_policies()` + `/dev/dtag` |

## 已做的加固

- **`HW_TSEC_INPLACE=1`**：`cred->security` 不再指向扣住的页，而是写回内核自己的 slab 对象
  （日志 `rootsvc: tsec in-place orig_sec=... len=24`）。这是目前最重要的一条，`wlz.py` 默认开启。
- **fake_task 字段补齐**：`__state` / `on_rq` / `cpus_ptr`，避免 `try_to_wake_up` 空指针。
- **fake cred_jar 毒化窗口**：从 5 ms 收紧到 100 µs（R2–R4 修复），降低多 CPU freelist 竞争。
- **`.bss` scratch 懒初始化**：避免被系统覆写后再当 scratch 用。
- **进程保护**：payload 把持有页的进程 `oom_score_adj` 设为 `-1000`；不要杀它。

## 实测矩阵

| 操作 | 结果 |
| --- | --- |
| 带 root 普通重启 `adb reboot` | 干净（2/2，`sys.boot.reason=reboot,shell`，pstore 无记录） |
| 只重启 zygote（`ctl.restart zygote`） | 安全；框架 40 秒左右回来（2026-12-04 连续多次验证） |
| 软重启（`stop; sleep 2; start`） | 安全；内核不重启，root 与 Zygisk 保留，Vector 需重跑 |
| `magiskpolicy --live` | **必崩**，随后自动重启 |
| 载入策略后的关机 | 曾出现 `put_cred_rcu → kfree` BUG（已被 `HW_TSEC_INPLACE` 覆盖） |
| 持续浸泡（`tools/soak.py`，12 分钟） | 全程 su 正常、uptime 连续 |

## 硬性规范

1. **每次开机只跑一次漏洞**。`wlz.py root` 在 relay 已存在时会跳过漏洞。
2. **不要为了「更稳」反复重跑加固**：每跑一次就多改一次内核内存。
3. **不要杀 `cve-exp64-*` 进程**：杀掉只会把那些页还给分配器。
4. **不要用「软重启」清内核残留**：`stop; start` 只重启用户态，被扣住的页一个都不会恢复；
   框架重建是内存分配高峰，反而更容易踩到。只有真正重启（内核重启）才能清空。
5. **崩溃不损坏数据**：重启后重跑 `root` 即可。root 本来就不持久。
6. 需要观察时直接读内核日志：`/dev/.hagisk_dev/hu -c 'dmesg | tail'`。

## 什么时候该担心

- 单次 `kernel_panic` 记录（`sys.boot.reason` 含 `kernel_panic`）：说明这次漏洞踩到了坏页，
  重启重来即可，工具会打印提示。
- 连续多次、同一地址的 panic：先不要再用这份 payload，换回仓库自带版本并记录地址。
- 系统无明显原因重启、且 pstore 有 `put_cred_rcu` / `kfree` 记录：多半是老 payload 或手工
  跑过 `magiskpolicy --live`。

`tools/soak.py` 可用于日常验证：每 60 秒采样一次 `su id` 与 uptime，跑满指定时长即可。