# proj63 RC2 候选版与物理机验证

当前参赛版请使用 [RC14 入口](../../OS_LOCK_README.md)。本页仅记录 RC2。

RC1 的 core 和 mr 保留原入口。RC2 将 B3 配对读写锁、MR v7、16/256 次重试和有界批量交接整合到同一份私有内核源码。三个构建都关闭 Boost C、分配失败注入和批次计数。不会改动源码树中的通用内核文件。试验补丁只影响新建的构建副本。

| build-contest.sh 参数 | 用途 |
|---|---|
| rc2 | 正常候选，允许首名普通读者替队首最多 7 名合格读者登记 |
| rc2-short | 相同重试和配对后端，不应用批量补丁。用作吞吐对照 |
| rc2-debug | 批量候选，启用 PROVE_LOCKING、DEBUG_RT_MUTEXES、DEBUG_ATOMIC_SLEEP、DEBUG_LIST 和 DEBUG_PREEMPT。仅验正确性 |

三个版本都有独立的内核版本后缀。运行时仅显式初始化的配对对象使用可睡眠的 MR 后端。B3 复用六个基本读写接口，原生 rwlock_t 保留自旋语义。仅限允许睡眠的任务上下文，禁止递归、升级、跨任务释放、IRQ 和 BH 用法。普通读者登记分配失败时可借用 8 个全局应急记录，全部用完则退化为计数，保留互斥但不保证逐个提权。未解决所有内存压力下的传递。

## 从仓库重建

依赖见 [RC1](../CONTEST.md)。在 linux-5.10 根目录执行，构建目录必须在仓库外。输出较大，调试版和对照版可按需构建。

```bash
out=$(mktemp -d)
for v in rc2 rc2-debug rc2-short; do
    JOBS=8 ./os-lock/build-contest.sh "$v" "$out/$v" || exit 1
done
d="$out/rc2/demo"
PI_QUICK=1 ./os-lock/run-pi-demo.sh --contest-rc2 --prebuilt "$d/bzImage" "$d/initramfs.cpio.gz"
./os-lock/run-pi-demo.sh --contest-rc2 --prebuilt "$d/bzImage" "$d/initramfs.cpio.gz"
./os-lock/rc2/stress.sh "$out/rc2-debug" "$out/debug-stress" 10
./os-lock/rc2/usb.sh "$out/usb" "$out/rc2" "$out/rc2-debug" "$out/rc2-short"
```

快速模式在 4 vCPU 上依次跑基础与独立 MR 矩阵 87 项、配对锁矩阵 27 项、队列边界 50 项。完整模式增加两套链路与撤销、两套并发压力、原 suite 3 的原生和配对对照，以及 RC1 的其余测试。队列测试核对 10 名读者、写者分隔、8 名读者提权与撤销、FIFO 写者优先、可中断读者取消。此处检查可观察行为，精确批次直方图仍由研究版单独测量。测试模块复用 [队列场景](../research/multi-reader/unified/mix/batch/bound.c) 和 [配对移植](../research/multi-reader/unified/eval/rc1.diff)。压力模块只从模块初始化入口运行，复用静态工作数组前会等待前一批线程全部退出。

[stress.sh](stress.sh) 使用同一镜像内的队列和压力模块，在 8 vCPU KVM 上单独启动，最后一项为每组 2 至 60 秒。调试版最后加载 [state.c](state.c) 确认 debug_locks 没有被关闭。Lockdep 检查实际执行到的锁依赖，无法证明所有调度交错安全。MR 的读者登记记录也没有覆盖整个读临界区的独立 lockdep 模型。

## 用 U 盘在物理机验证

可直接用准备好的 usb 目录。重新生成时需要 systemd-bootx64.efi，可通过 EFI_LOADER 指定本机文件。脚本只生成普通文件，不会分区、格式化、安装系统或改宿主启动项。

1. 选择允许测试的备用 x86-64 UEFI 机器，至少 4 个逻辑 CPU，建议 4 GiB 以上内存，接显示器和键盘。镜像未签名，需使用允许启动该镜像的测试机。若固件拒绝，换允许的实验机。老内核可能不支持部分新硬件。
2. 准备已有独立 FAT32 分区的空白专用 U 盘。把 **usb 目录里面的内容** 复制到 U 盘根目录。核对根目录能看到 EFI/BOOT/BOOTX64.EFI、loader、proj63、PROJ63.TAG 和 SHA256SUMS。保留原文件层级。不要放到系统的 EFI 分区。可在 U 盘根目录执行 `sha256sum -c SHA256SUMS`。
3. 用机器的一次性启动菜单选择该 U 盘的 UEFI 项。先选 **Proj63 rc2 quick**，随后分别启动 **rc2-debug full**、**rc2 full** 和 **rc2-short full**。建议每次只连接这个测试 U 盘。测试在内存里运行，maxcpus=4，校验程序要求在线 CPU 为 0–3。不要把测试内核安装为日常系统。
4. 完成后看屏幕上的 guest exit。输入列出的测试 U 盘分区名，例如 sda1，实际以屏幕为准。没有显示时按 r 回车刷新。程序先只读检查 USB 来源和标记文件，输入大写 SAVE 回车才写新日志。等待 Saved PI001.LOG 或其他递增编号，经过同步、卸载、重新只读挂载和内容核对后才确认。输入 p 回车关机。若执行中卡住，记录最后一屏，不能将缺失的日志计作通过。
5. 关机后把日志复制到开发机。用下面的命令逐份检查。退出码为 0、最后出现相应版本的 PASS 才算通过。保留原始日志和镜像散列。分发日志前注意检查其中的硬件信息。

```bash
python3 os-lock/rc2/check.py /path/to/PI001.LOG 1  # quick
python3 os-lock/rc2/check.py /path/to/PI002.LOG 0  # full
```

记录主板和 CPU 型号、逻辑核、内存、供电模式、启动项和温度条件。固定同一台机器，正常版与 short 交替先后顺序，至少重复 3 对完整启动。校验输出的 load 第 1 列为 0 原生或 2 配对，第 2 列为读者数，第 3 列为千次/秒。原 suite 3 每线程 5000 次，只能用来比较固定任务量吞吐。调试版单独报告。此套件不产生 7 读 1 写持续窗口写者 P99，不能把之前的 KVM 尾延迟当成实机结果。
