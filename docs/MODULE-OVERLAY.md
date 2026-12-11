# 模块文件覆盖机制：REPLACE / REMOVE / SKIP

这份文档说明 Magisk 风格的模块如何**替换**或**删除**系统里的文件，以及每一种
标记在 `magisk-hw-43499` 的挂载实现里到底做了什么。

背景约束：本机没有 ramdisk，`magiskinit` 从不运行，`/system`、`/vendor` 等分区
都是只读 `erofs`，由 dm-verity 保护。所以**没有任何办法真正写入系统分区**。
所有"替换"和"删除"都只是在 daemon 的挂载命名空间里做**覆盖**，重启即消失。

挂载树由 `native/src/core/module.rs::apply_modules()` 构建：

1. 遍历每个启用模块的 `system/` 目录，合并成一棵虚拟树（`FsNode`）。
2. 与真实文件系统对比，决定哪些目录需要用 tmpfs 重建（`commit_tmpfs`）。
3. 把重建好的目录用 `MS_MOVE` 移出 worker 区，落到真实路径上（`commit`）。

---

## 1. `.replace` — 目录整体替换

**位置**：模块内的 `system/<dir>/.replace`（空文件即可）

```
module/
└── system/
    └── bin/
        ├── .replace          ← 标记：整个 /system/bin 用本模块目录替换
        ├── mytool
        └── another
```

**效果**：`/system/bin` 不再与真实目录合并，而是**完全变成模块目录的内容**。
真实 `/system/bin` 里的其他文件在这个命名空间里不可见。

**实现**（`module.rs:313`、`module.rs:369`）：

```rust
// commit(): 见到 .replace 就把父目录标记为需要 tmpfs
if name == ".replace" {
    return if is_root_dir {
        // 根目录不允许 replace
        warn!("Unable to replace '{}', ignore request", path.real());
        false
    } else {
        is_tmpfs = true;
        true
    };
}
```

```rust
// commit_tmpfs(): 有 .replace 时不再镜像真实文件，直接挂模块子目录
if let Some(FsNode::File { src }) = children.remove(".replace")
    && let Some(replace_dir) = src.parent_dir()
{
    for (name, node) in children {
        // 子目录直接 bind mount 模块目录，不再递归镜像
        mount_dummy("mount", &src, path.worker(), true)?;
    }
    // 跳过镜像
    return Ok(());
}
```

**关键点**：

- `.replace` 只对**子目录**有效。模块根目录的 `system/.replace` 会被拒绝并打
  `warn!`，因为那等于要求替换整个 `/system`。
- 一旦某个目录被 replace，它的**所有**真实内容都消失。想保留原文件就必须把
  它们一并复制进模块目录。这是最容易踩的坑。
- 被 replace 的目录仍然会 `clone_attr()` 复制真实目录的权限、属主和 SELinux
  上下文，所以不会因为权限不对而导致整个目录不可访问。

---

## 2. `remove` — 卸载模块

**位置**：模块根目录下的 `remove` 文件

```
module/
└── remove        ← 下次启动时删除整个模块
```

**效果**：`collect_modules()` 在扫描时看到 `remove` 就执行卸载，模块目录被
整个删掉，且不参与挂载。

**实现**（`module.rs:731`）：

```rust
if dir.contains_path(cstr!("remove")) {
    info!("{name}: remove");
    if dir.contains_path(cstr!("uninstall.sh")) {
        run_uninstall_script(name);
    }
    dir.remove_all()?;
    e.unlink()?;
    return Ok(());
}
```

**关键点**：

- 先跑 `uninstall.sh`（如果存在），再删目录。卸载脚本拿不到模块文件了，所以
  它必须自己把要清理的东西处理完。
- 这是**不可逆**的：模块目录真的被删了，不是标记。想重新安装必须重新刷 zip。
- 和 `.disable` 的区别：`.disable`（注意有个点）只是禁用，目录还在；
  `remove` 是删除。

---

## 3. `skip_mount` — 跳过挂载但保留模块

**位置**：模块根目录下的 `skip_mount` 文件

```
module/
└── skip_mount    ← 不挂载 system/，但 service.sh 等脚本照常运行
```

**效果**：`apply_modules()` 跳过这个模块的 `system/` 目录，但模块本身仍是
"启用"状态，`post-fs-data.sh`、`service.sh` 依然会执行。

**实现**（`module.rs:928`）：

```rust
// Check whether skip_mount
let skip = paths.append("skip_mount");
if skip.module().exists() {
    continue;
}
```

**用途**：模块只提供运行时服务（改属性、拉守护进程），不需要覆盖任何文件时，
用它省掉无谓的挂载操作。

---

## 4. Whiteout — 删除单个文件

**位置**：模块 `system/` 下的**字符设备 0:0**

```bash
# 让 /system/bin/foo 在模块命名空间里消失
mknod module/system/bin/foo c 0 0
```

**效果**：该路径在合并后的树里变成"白障"，真实文件被遮蔽，且不挂载任何替代品。

**实现**（`module.rs:260`、`module.rs:447`）：

```rust
// collect(): 字符设备 0:0 识别为 whiteout
if attr.is_whiteout() {
    children.entry(name).or_insert_with(|| FsNode::Whiteout);
}
```

```rust
// commit_tmpfs(): whiteout 只是不挂东西，真实文件因此不可见
FsNode::Whiteout => {
    module_log!("delete", path.real(), "null");
}
```

**关键点**：

- 这是唯一能删除**单个文件**的手段。`.replace` 只能整个目录替换。
- 必须是真的字符设备 `c 0 0`，普通空文件不会被识别。
- 在 `adb shell` 里创建：`mknod <path> c 0 0`（需要 root）。

---

## 5. 三种标记的对比

| 标记 | 位置 | 作用范围 | 可逆 | 典型用途 |
|------|------|----------|------|----------|
| `.replace` | `system/<dir>/.replace` | 整个目录 | 是（重启/卸载模块） | 完整替换某个目录 |
| `remove` | `<module>/remove` | 整个模块 | **否**（目录被删） | 卸载模块 |
| `skip_mount` | `<module>/skip_mount` | 模块的 `system/` | 是 | 只要脚本不要文件 |
| whiteout (`c 0 0`) | `system/<path>` | 单个文件 | 是 | 删掉某个系统文件 |
| `.disable` | `<module>/.disable` | 整个模块 | 是 | 临时禁用模块 |

---

## 6. 本机特有的注意事项

### 6.1 worker 目录是挂载源，绝不能删

`commit()` 在目录需要 tmpfs 时执行：

```rust
if is_tmpfs {
    self.commit_tmpfs(path.reborrow())?;
    // 把 worker 目录 MOVE 到真实路径
    bind_mount("move", path.worker(), path.real(), true);
}
```

`MS_MOVE` 之后，`$MAGISKTMP/.magisk/worker/system/bin` **就是** `/system/bin`
的挂载根。此时如果对 worker 目录做递归删除，`/system/bin` 会指向一个已被删除的
dentry（mountinfo 里显示 `...//deleted`），整个目录对所有进程变成空的。

2026-12-11 就发生过一次：`--hot-install` 的清理逻辑用 `remove_all()` 清了
worker 目录，`/system/bin` 被清空，`sh` 消失，`adb shell` 完全失效，只能重启
手机恢复。

**规则**：worker 目录树只 `umount`，永不删除。见
`native/src/core/mount.rs::clean_module_overlay()` 的注释。

### 6.2 hot-install 的语义

`magisk --hot-install` 会重建整个模块挂载树，无需重启：

- **立即生效**：之后 fork 出的新进程看到新挂载。
- **不生效**：已经在运行的进程保留它们启动时的挂载视图。
- **system 分区**：仍然只读，覆盖只发生在挂载层。

清理时只匹配两类挂载：

- `target` 含 `/.magisk/worker/`（worker 内的镜像）
- `root` 含 `/.magisk/worker/`（被 MOVE 出去的 overlay 根）

只匹配 `target` 会漏掉全部 overlay 根，因为 MOVE 之后它们的 `target` 是
`/system/bin` 这样的真实路径，worker 路径出现在 `root` 字段里。

### 6.3 模块目录本身的位置

`/data/adb/modules` 在 `/data` 上（f2fs，可写），所以安装、删除、打标记都正常。
但模块内容**不会**被复制到任何系统分区——`apply_modules()` 只做 bind mount。
