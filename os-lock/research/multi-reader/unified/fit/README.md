# 应急池耗尽后保留 PI，同时保持任务结构体大小

本实验限定于 Linux 5.10.274 的赛题 x86-64 SMP 配置。普通的配对锁读操作无需改调用点。任务缓存、堆分配和全局 8 条应急记录均不可用时，每个任务还可以登记一次。即便很多任务同时走到这一步，写者仍能找到各自的持锁者。

## 记录放在哪里

[内核补丁](fit.diff) 在 [紧凑版](../README.md) 上应用，与 [上轮方案](../spill/README.md) 二选一。两版均由 CONFIG_RWLOCK_PI_PAIRED_SPILL 控制，默认关闭。字段定义和内部记录布局发生了变化，所有模块都要重编。

| 内容 | 上轮专属记录 | 本轮存放方式 |
|---|---:|---|
| 双向链表和锁地址 | 24 B | 包含在 mr3_node 内 |
| 优先级来源和登记 CPU | 16 B | 包含在 mr3_node 内，CPU 字段分出一位标识记录类型 |
| 所属任务指针 | 8 B | 嵌入记录的地址经 container_of 得到任务 |
| 写者等待队列指针 | 8 B | 单独放在 task_struct 的 paired_drain |
| 合计 | 56 B | 40 B 节点加 8 B 指针 |

1. 在 thread_struct 内部，iopl_warn 之后到 fpu 之前有 40 B 可供 8 B 对齐的对象使用。用正常的 C 字段声明将节点放在相对偏移 152 至 191。fpu 依然从偏移 192 开始，没有复用任何寄存器状态，变长区域继续位于末尾。
2. 原来的 paired_counted 挪到 pagefault_disabled 后的 4 B 空隙，测试开关 paired_fail_alloc 放到 stack_refcount 之后。原先在偏移 2024 利用的一个字现在存放 paired_drain。任务结构和线程结构的大小都未增加，计数宽度保持不变。没有新建池，也没有挪用内核栈。
3. 编译检查限制 sizeof(task_struct)、thread 和 fpu 偏移、节点大小和两个标量的对齐位置。禁用结构随机化后才能选择本实验。其他配置可能无法通过检查。如需移植，应重新测布局，并沿用基本版本直到验证完成。

## 正确性边界

- 普通记录和任务专属记录有相同的 mr3_node。读者在桶锁内完整设置记录类型、锁地址和 CPU，再发布链表节点。普通入口直接传固定类型，慢路径根据当前任务内嵌节点的地址判断类型。写者只在桶锁内判断类型，专属记录由成员地址推回任务，普通记录从所属 guard 读取 owner。跨桶锁传递前保留任务引用。
- 取消和正常释放均走原先的 MR 优先级来源管理与 pending 计数协议。在桶锁内清除等待队列引用，再减少 pending。解锁始终按登记时的 CPU 找桶。子任务初始化清掉继承的节点和队列引用，任务退出时检查泄漏。
- 每个任务只多保证一条同时在用的记录。持有这条记录时，若另一把锁也遇到分配失败和池耗尽，普通读仍转入计数。已知嵌套调用点可照[自备记录示例](../spill/README.md)使用配套接口。trylock 策略保持原样。只支持显式配对对象、可睡眠任务上下文和同任务解锁。禁止递归和升级。
- 该变体改变了 mr3_guard 字段布局。外部调用者应按接口使用记录，避免读取内部字段。独立 MR API、配对锁接口与任务专属节点分开管理。

## 构建和复查

在 linux-5.10 根目录运行。构建脚本在临时副本工作。QEMU 负责启动客体，不向宿主内核加载模块。

```bash
lab=os-lock/research/multi-reader/unified
work=$(mktemp -d)
SPILL=fit JOBS=8 "$lab/build.sh" "$work/build"
"$lab/layout.sh" "$work/build"
"$lab/fit/compile-check.sh" "$work/build"
"$lab/run.sh" "$work/build"
python3 "$lab/check.py" "$work/build" --fit
PI_ACCEL=tcg ./os-lock/run-pi-demo.sh --contest-mr "$work/build/kernel" --out "$work/regression"
```

- [布局脚本](layout.sh) 在副本中反向应用补丁还原紧凑版，再生成上轮版本。三套头文件共用同一份 Kbuild 配置，分别开关测试字段。核对完整结构体大小、寄存器状态偏移、普通 guard 和配对锁等尺寸。
- [分支编译检查](compile-check.sh) 在关闭故障注入时分别开关专属记录，单独用 -Werror 编译两个锁实现。完整启动测试使用打开故障注入的配置。
- [边界测试](edge.diff) 在上轮四种分配失败场景之外，专门持有 8 条借用记录，再获取第 9 条应急记录。检查写 trylock 失败，迁移到最后一个 CPU，按原登记桶解锁，验证重复释放被拒绝、写 trylock 成功。单 CPU 客体仅检查同 CPU 释放。取消写者后逐一核对任务的 paired_drain 已清空。
- [跨锁测试](chain.diff) 在无关锁占满共享池时验证 R、RA 和 RB 确实使用内嵌节点。检查器分别核验 A 的 mr3_spill_unlock 和 B 的 paired_mr_release_guarded，防止仅凭最终优先级判断路径。
