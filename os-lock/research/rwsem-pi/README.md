# Linux 5.10.274 rwsem PI：Gate PI 与 Scheduler Boost C

本目录发布设计、既有实验结果和可独立应用的研究补丁。**规范内核源码不应用该补丁，没有文件系统或现有 rwsem 调用点被转换。**

| 路线 | 当前定位 |
|---|---|
| A：RT-Mutex Gate PI | 显式初始化的 PI rwsem 对象的默认实现；普通 `init_rwsem()` / `DECLARE_RWSEM()` 仍使用原生 rwsem。 |
| Scheduler Boost C | 默认关闭、逐对象显式启用的 fair 权重增强；补足部分排空期 reader 的 CPU 进度，不替代 RT-Mutex PI。 |
| B | 同步登记原型，仅保留历史性能对照，不再维护。 |
| [D+](../dplus-lkmm/) | 历史研究路线，不是当前实现。P3-FD 指定 F→Q 慢解锁路径的旧 `p`、旧 `fp` 检查分别得到 `Never 0 64`；旧 F 慢取前缀、非排队 M 中继和更宽组合没有端到端判定，不能推论整体 D+ 正确。 |
| Multi-reader Direct PI、Phase-Fair | 保留既有研究比较，不继续实现或扩展。 |

[Btrfs `commit_root_sem` 原生观测](RESULTS.md#btrfs-原生观测)证实多 reader 可以阻塞真实前台提交，但尚未在无额外 CPU 压力下证明存在由 runnable 等待主导的多 reader 长尾，**不接入 C**。当前没有批准启用 C 的实际内核对象。

- [DESIGN.md](DESIGN.md)：两层机制、锁序和使用边界。
- [SCHEDULER_BOOST_C.md](SCHEDULER_BOOST_C.md)：Kconfig、API、登记、迁移和撤销。
- [RESULTS.md](RESULTS.md)：分批列出性能、追踪、候选冒烟和 Btrfs 观测。
- [scheduler-boost-c.patch](patches/scheduler-boost-c.patch)：候选的生产实现差异。不含测试夹具、B 运行时切换、计时探针、镜像或构建产物。

## 在独立工作树复现实现

补丁从候选中提取，适用于此仓库 Linux 5.10.274 的 `gitee-work` 基线 **`6da42afbdeed3d8757e4756da2b96def7b6b2bf9`**。基线已提供 RT-Mutex Gate、`rwbase_pi` 和 PI rwsem API，不需要先应用 B 或 D+。

```sh
# 在包含本目录的仓库根目录执行；补丁始终在独立树中应用。
base=6da42afbdeed3d8757e4756da2b96def7b6b2bf9
patch="$PWD/os-lock/research/rwsem-pi/patches/scheduler-boost-c.patch"
worktree=../rwsem-boost-c-review
git worktree add --detach "$worktree" "$base"
git -C "$worktree" apply --check "$patch"
git -C "$worktree" apply "$patch"
```

启用 `CONFIG_RWSEM_PI` 后，Boost 选项仍为 `n`，除非显式设为 `y`；开启编译选项也不会自动变更任何对象。配置与 API 示例见 [使用说明](SCHEDULER_BOOST_C.md#配置与-api)。补丁可重建实现；[结果页](RESULTS.md)汇总历史数据并说明测试口径，历史夹具和原始追踪未随此包发布，因此不能用生产补丁直接复跑全部历史矩阵。
