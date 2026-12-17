# proj63 三锁优先级继承 · RC14

**参赛默认使用 [RC14 复现指南](../OS_LOCK_README.md)**。在仓库根目录执行 `./os-lock/rc14/demo.sh`，完整回归追加 `full`。

## RC1 历史场景与构建

RC1 的基础配置为 **core**。用同一颗 Linux 5.10.274 内核中的普通锁和显式 PI 锁做对照。快速模式回答“谁被提权、谁应保持原优先级”，完整模式再验证竞争、撤销、时延记录、跨核和跨锁链。

| 配置 | 选入范围 | 使用边界 |
|---|---|---|
| core | Mutex、rwsem、独立 rwlock_pi_t，共用 RT-Mutex 传递机制 | 读写锁能向入口持有者传递，排空时没有逐读者实时捐赠 |
| mr | core 加独立的可睡眠 MR v7 多读者锁 | 扩展示范，使用显式 guard，单独构建。只测试 x86-64 SMP。未替换原有三锁 |

两版均关闭 Boost C，均不引入 B3 分流、旧版四槽锁或性能对照副本。MR 仅在扩展源码副本中修改调度器，不改变普通 rwlock_t 的布局或 API。原生自旋锁的 IRQ、BH 用法不能迁移到可睡眠 PI 接口。MR 不支持递归、升级、跨任务释放、环形依赖和 Deadline 带宽继承。基础版保留 Boost C 源码，研究报告中的历史结果和 RC1 验收分开。

可选的 [RC2 候选构建与真机验证](rc2/README.md) 包含 B3 + MR 批量交接、固定重试对照及锁依赖调试版。RC1 入口保持不变。

## 从源码构建

在仓库根目录、原生 x86-64 Linux 环境使用 Bash、GNU 工具链、[内核构建依赖](../OS_LOCK_BASELINE.md)、静态 /bin/busybox、Python 3 和 QEMU x86。构建目录放在仓库外，父目录需存在，路径不含空白。脚本拒绝覆盖已有目录。扩展版额外使用 tar 和 patch。

```bash
out="$HOME/proj63-core-build"
JOBS=8 ./os-lock/build-contest.sh core "$out"
PI_QUICK=1 ./os-lock/run-pi-demo.sh --contest --prebuilt "$out/demo/bzImage" "$out/demo/initramfs.cpio.gz"
./os-lock/run-pi-demo.sh --contest --prebuilt "$out/demo/bzImage" "$out/demo/initramfs.cpio.gz"
```

构建扩展时改用 `./os-lock/build-contest.sh mr "$HOME/proj63-mr-build"` 和 `--contest-mr`，两个文件都要取自新构建目录。脚本只给源码副本应用 [MR 单一增量](research/multi-reader/mr-v7.diff)。不要叠加其他历史补丁。

两种演示均使用 4 vCPU、2 GiB 客体，独立启动，不改宿主内核。默认有可读写 /dev/kvm 时选 KVM，否则选 TCG，可用 `PI_ACCEL=tcg` 明确指定。功能验证可以看 TCG，比较时延需固定硬件、时钟、调度配置和负载。运行器会显示实际加速后端和独立日志路径。快速模式结束标记为 `PI QUICK PASS`，完整模式为 `PI DEMO PASS`。

## 每轮测什么

[场景模块](pi_matrix.c)按以下顺序让线程持锁和等待。默认三轮，core 每轮 20 项，mr 每轮 29 项。数字为第一名持有者在竞争成立后的有效 prio。120 是普通任务，98 和 49 对应 FIFO 1 和 FIFO 50。每次结束核查恢复、没有遗留阻塞和提权关系。表中“保持”是对非捐赠路径的预期检查，不能计为成功提权。

| 日志键 | 场景 | 预期及校验 |
|---|---|---|
| write_read | 普通写者持有，高优先级读者等待 | 写者 120 → 49 → 120 |
| write_write | 普通写者持有，高优先级写者等待，含 mutex 独占竞争 | 持有者 120 → 49 → 120 |
| lower_waiter / equal_waiter | 持有者 49，等待者 98 或 49，含 mutex | 保持 49，检查确有等待关系 |
| read_read | 普通读者持有，实时读者加入 | 两名读者可同时处于读区，原读者保持 120 |
| read_write | 单读者持有，高优先级写者等待 | 基础读写锁保持 120，MR 提升到 49 |
| many_write | 四名读者含普通和实时任务，高优先级写者等待 | 检查所有读者的优先级，逐个释放，最后一个退出前写者不能进入 |
| late_reader | 四名读者持有，普通写者关闭准入，随后高优先级读者到达 | 迟到读者不能越过写者，写者升到 49，只有 MR 继续向原读者传递 |
| cancel_writer | 四名读者持有，排空中的高优先级写者被取消 | rwsem 和 MR 检查 -EINTR、恢复和重新准入。rwlock_pi_t 不提供可中断接口 |

## 完整回归的额外检查

- [Mutex](mutex_pi_test.c) 覆盖普通锁、RT-Mutex、静态与动态 PI 初始化，含中等优先级任务干扰的有无对照、信号、跨核和链式继承。
- [rwsem](rwsem_pi_test.c) 覆盖普通与 PI、降级、非持有者释放、信号取消、入口与排空。另跑 8 线程下的 8读0写、7读1写、4读4写、0读8写，每线程 25,000 次。这四项验证完成量，互斥与并发性另由场景测试检查。
- [rwlock](rwlock_pi_test.c) 覆盖原生与 PI、同核/跨核、干扰开关、独立任务响应和排空。另跑 9 组可靠性测试，包括读多写少、写多读少、全写、长读、trylock、迁移与载荷一致性。
- 三锁组合验证六种排列 × 两种 CPU 放置、单等待者及多等待者取消。扩展镜像同样执行基础版的全部检查。原有时延和压力测试针对原有三锁，MR 另外增加每轮 9 项功能检查。
- [校验器](check-contest.py)核对具体用例、轮次、优先级和完成记录。重复、缺失、错误恢复、客体异常均应失败。可直接重验完整日志，基础版执行 `python3 os-lock/check-contest.py serial.log 0`，扩展版末尾用 1。快速日志追加 `--quick`。时延无强制达标值。

完整日志的 40 条 mutex、96 条 rwsem、144 条 rwlock 记录共 280 条。rwlock 有 24 条独立任务响应对照。不同场景指标不同，不应把 CPU 用时等同于等待墙钟时延，也不能用 TCG 证明真机最坏等待上界。
