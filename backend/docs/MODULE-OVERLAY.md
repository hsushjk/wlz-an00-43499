# Module file overlay

Magisk 风格的模块用几种标记来控制文件如何进入系统。这份文档记录每种标记在本项目里的实际行为。

本机没有 ramdisk，`magiskinit` 不会运行，`/system`、`/vendor` 都是只读 erofs，受 dm-verity 保护。没有任何办法真正写入这些分区，所有"替换"和"删除"都只是 daemon 挂载命名空间里的覆盖，重启即消失。

挂载树由 `native/src/core/module.rs::apply_modules()` 构建：

1. 遍历每个启用模块的 `system/`，合并成一棵虚拟树（`FsNode`）。
2. 和真实文件系统比对，确定哪些目录要用 tmpfs 重建（`commit_tmpfs`）。
3. 用 `MS_MOVE` 把重建好的目录从 worker 移到真实路径（`commit`）。

## `.replace`

放在模块的 `system/<dir>/.replace`，空文件即可。

```
module/
└── system/
    └── bin/
        ├── .replace
        ├── mytool
        └── another
```

被标记的目录不与真实目录合并，完全变成模块目录的内容。真实目录里的其他文件在这个命名空间里不可见。

`commit()`（`module.rs:313`）看到 `.replace` 就把父目录标记为需要 tmpfs；根目录的 `system/.replace` 会被拒绝并打印一条警告，因为那等于替换整个 `/system`。`commit_tmpfs()`（`module.rs:369`）遇到 `.replace` 时不再镜像真实文件，直接把模块子目录 bind mount 上去。

真实目录的权限、属主和 SELinux 上下文仍会通过 `clone_attr()` 复制，不会因为权限不对而无法访问。想保留真实文件就必须自己把它们复制进模块目录。

## `remove`

放在模块根目录的 `remove` 文件。下次启动时 `collect_modules()`（`module.rs:731`）先执行 `uninstall.sh`（如果有），再删除整个模块目录，模块不再参与挂载。

这是真的删除，不是标记。它和 `.disable` 的区别是：`.disable` 只是禁用，目录还在；`remove` 会把目录删掉。卸载脚本运行时模块文件已经拿不到了，需要清理的东西要在脚本里处理完。

## `skip_mount`

放在模块根目录的 `skip_mount` 文件。`apply_modules()`（`module.rs:928`）跳过这个模块的 `system/`，但模块仍是启用状态，`post-fs-data.sh`、`service.sh` 照常执行。

模块只提供运行时服务（改属性、拉守护进程），不需要覆盖文件时用它。

## Whiteout

在模块的 `system/` 下放一个字符设备 `0:0`：

```bash
mknod module/system/bin/foo c 0 0
```

这个路径在合并后的树里变成白障，真实文件被遮蔽，且不挂载替代品。`collect()`（`module.rs:260`）把字符设备 `0:0` 识别为 whiteout，`commit_tmpfs()`（`module.rs:447`）对它不挂任何东西。

只有字符设备 `c 0 0` 会被识别，普通空文件不行。这是删除单个文件的唯一手段，`.replace` 只能替换整个目录。

## 标记对照

| 标记 | 位置 | 作用范围 | 可逆 | 用途 |
|------|------|----------|------|------|
| `.replace` | `system/<dir>/.replace` | 整个目录 | 是 | 完整替换目录 |
| `remove` | `<module>/remove` | 整个模块 | 否 | 卸载模块 |
| `skip_mount` | `<module>/skip_mount` | 模块的 `system/` | 是 | 只要脚本不要文件 |
| whiteout (`c 0 0`) | `system/<path>` | 单个文件 | 是 | 删掉某个系统文件 |
| `.disable` | `<module>/.disable` | 整个模块 | 是 | 临时禁用模块 |

## 本机特有的两点

### worker 目录

`commit()` 在目录需要 tmpfs 时这样收尾：

```rust
if is_tmpfs {
    self.commit_tmpfs(path.reborrow())?;
    bind_mount("move", path.worker(), path.real(), true);
}
```

`MS_MOVE` 之后，`$MAGISKTMP/.magisk/worker/system/bin` 就是 `/system/bin` 的挂载根。此时递归删除 worker 目录会让 `/system/bin` 指向一个已删除的 dentry（`mountinfo` 里显示 `...//deleted`），整个目录变空。

2026-12-11 发生过一次：`--hot-install` 的清理用 `remove_all()` 清了 worker 目录，`/system/bin` 被清空，`sh` 消失，`adb shell` 失效，只能重启恢复。worker 目录树只能 `umount`，不能删除。

### hot-install

`magisk --hot-install` 重建整个模块挂载树，不需要重启。之后 fork 出的新进程看到新挂载，已经运行的进程保留启动时的视图。system 分区仍然只读，覆盖只发生在挂载层。

清理时只匹配两类挂载：`target` 含 `/.magisk/worker/`，或 `root` 含 `/.magisk/worker/`。只匹配 `target` 会漏掉全部 overlay 根——MOVE 之后它们的 `target` 是真实路径，worker 路径出现在 `root` 字段里。

`/data/adb/modules` 在 `/data`（f2fs，可写），安装、删除、打标记都正常。模块内容不会被复制到任何系统分区，`apply_modules()` 只做 bind mount。
