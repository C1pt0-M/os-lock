# OS 锁项目：源码基线与来源

## 上游来源

- 项目：Linux stable kernel
- 官方仓库：https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux-stable.git
- 获取分支：`linux-5.10.y`
- 固定提交：`3a323bc22b881a5bdc1646080f93f5ecb22850bf`
- 内核版本：`5.10.274`

本项目的首个私有快照提交导入上述版本的原始源码，不代表本团队原创实现了 Linux。原有 `COPYING`、`LICENSES/` 及源码中的版权和许可声明保持不变；具体文件以其原有许可为准。

`gitee-work` 是用于私有备份和后续实验提交的独立快照分支，不包含上游此前的完整提交链。原来的 `lock-work` 分支及 `baseline-5.10.274` 标签保留上游基线引用；`upstream` 远程用于追溯官方来源。后续内核修改须逐次提交并说明增量贡献。

## 已验证的开发环境

- Windows 11 + Ubuntu 22.04 WSL2
- GCC 11.4.0，GNU Make 4.3
- QEMU 6.2.0，使用 KVM 加速
- 客体配置：4 个虚拟 CPU、2 GiB 内存
- 客体已启动的版本：`5.10.274-baseline`
- 客体当前时钟源：`kvm-clock`
- 基线内核配置：本目录的 `OS_LOCK_BASELINE.config`
- 已启用普通内核抢占和 PI-futex；此配置不是 PREEMPT_RT 实时内核

基线配置包含 KVM 客体支持。此前未启用 KVM 客体支持、回退至 HPET 的启动记录不应与该配置混为同一性能基线。

## 构建与测试边界

当前本机使用源码目录外的 `../build-baseline/` 保存构建产物；`bzImage`、initramfs 和构建日志不纳入本次源码快照。后续实验应使用独立构建目录，避免覆盖已验证的基线镜像。

`os-lock/bench.c`、`os-lock/bench_sleep.c` 是指导老师提供的非官方测试，按原文件逐字节保存，未修改循环次数或逻辑。它们通过用户态 PI mutex 在竞争时进入 PI-futex/rt_mutex 路径；现有结果只用于初步验证和观测，不能单独证明内核改进或硬实时保证。

`os-lock/bench_checked.c` 是单独的校验版，保留三个线程、持锁睡眠、按顺序创建线程的负载形态，默认每线程 500000 次、请求睡眠 1000 ns。它检查 pthread/时钟调用，查询实际调度策略和优先级，并重试被信号中断的 nanosleep。任一关键调用失败即终止整个测试，不继续输出看似有效的延迟统计。该版本没有新增绑核、启动屏障或 PI 开关对照，仍不是受控优先级翻转测试。校验本身也改变了少量测量开销，不应把它和原版之间的数值差异视为内核收益。

原始测试校验值：

- `bench.c` SHA-256：`df907efea0193729ba21cbddb364acd1dac6c2b9961e97894f21d5526d32b0d4`
- `bench_sleep.c` SHA-256：`684448699d59eaeb6136d8b46f81ab84afe196e4aba3edbdbb38ef10f1180f6e`

## 重建与运行

在 Ubuntu WSL2 中安装 `build-essential git bc bison flex libssl-dev libelf-dev libncurses-dev qemu-system-x86 busybox-static`。KVM 设备必须存在且当前用户可读写；不要为运行测试替换 WSL 自己的内核。

从仓库根目录重建基线内核（已有且配置匹配时无需重复）：

```bash
mkdir -p ../build-baseline
cp OS_LOCK_BASELINE.config ../build-baseline/.config
make O=../build-baseline olddefconfig
make O=../build-baseline -j6 bzImage
```

`os-lock/run-baseline.sh` 使用仓库旁的 `../build-baseline/`，检查配置与已保存基线一致，以 `-O2 -Wall -Wextra -static -pthread` 编译测试、生成 initramfs，然后以 KVM、4 vCPU、2 GiB 启动 QEMU。路径不能包含空白字符；不需要 sudo。构建产物放在 `../build-baseline/os-lock-tests/`，不写入源码目录。

```bash
# 只编译和打包，不启动虚拟机：这是最小构建检查。
./os-lock/run-baseline.sh --prepare-only

# 确认没有其他实验 QEMU 正在运行后启动。
./os-lock/run-baseline.sh
```

脚本将当前源码提交、工作区状态、编译器版本及参数写入输出目录的 `environment.txt`。客体启动后确认实际内核、时钟源，先运行 1000 次/线程的短校验：

```sh
uname -r
cat /sys/devices/system/clocksource/clocksource0/current_clocksource
# 预期为 5.10.274-baseline、kvm-clock。
timeout 30 /bin/bench_checked_smoke
# 成功应打印各线程 verified policy SCHED_FIFO、优先级 10/11/12。
echo $?
# 预期退出码 0。若报错，先停下，不采集正式时延。
```

完整校验版及两个原版测试分别运行；不要并发运行来制造额外干扰：

```sh
timeout 300 /bin/bench_checked
timeout 300 /bin/bench_sleep
timeout 30 /bin/bench
```

`bench_checked_smoke` 与完整校验版来自同一源码，额外使用 `-DITERATIONS=1000` 编译，仅用于短检查，不与 500000 次版本直接比较性能。可通过编译宏把 `SLEEP_NS` 设为 0 来验证空临界区，但比较前后内核时必须固定同一二进制、负载和环境。

运行 SCHED_FIFO 的权限不足时，校验版必须明确失败；不要把这种失败后的数字当成实时测试。退出客体输入 `exit`；客体失去响应时使用 QEMU 的 `Ctrl+A` 后 `X`。实验结果应保存实际客体配置和多次运行记录，不能只选最好一次。
