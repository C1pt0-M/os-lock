# RC14 RT-Mutex 持有者字段

[owner.diff](owner.diff) 应用于 [RC13](../rc13/README.md) 的完整补丁序列之后。只修改 `kernel/locking/rtmutex.c`，不变更轮询预算、优先级传递和读者授权。

## 为什么改

`owner` 同时保存任务指针、等待位和 PI 标签。慢路径持有 `wait_lock`，但 MR 入口轮询、持有者检查和快速路径仍会访问同一个字。增强 KCSAN 在调试版捕获到等待者标记与持有者读取冲突，在普通配置派生版也捕获到唤醒交接与读取或比较交换尝试的冲突。

- 调试版设置等待位时没有无锁快速路径写入者。普通版清等待位时，当前任务仍是持有者，其他任务无法用快速路径获取锁。两处在 `wait_lock` 下用 `READ_ONCE` 取完整字，更新指定位后用 `WRITE_ONCE` 发布。普通版设置等待位仍使用比较交换循环和成功后的屏障。
- 唤醒队首时，等待者仍在队列中。一次写入清除任务指针，保留等待位和原 PI 标签。无等待者的 futex 解锁按原语义写入空指针。初始化时对象尚未发布，保持原样。
- 单次访问标记约束编译器对共享字的访问。它们不提供原子读改写或额外的获取、释放语义。写方互斥和排序仍依赖原有锁、原子指令和屏障。

## 复测

在内核源码根目录执行，环境见[比赛说明](../CONTEST.md)。

```bash
set -e
out=$(mktemp -d)
for v in rc14 rc14-fault; do
    ./os-lock/build-contest.sh "$v" "$out/$v"
    demo="$out/$v/demo"
    PI_ACCEL=kvm PI_QUICK=1 ./os-lock/run-pi-demo.sh --contest-rc2 --prebuilt \
        "$demo/bzImage" "$demo/initramfs.cpio.gz"
    ./os-lock/rc2/stress.sh "$out/$v" "$out/stress-$v" 5
done
./os-lock/rc14/test.sh "$out/rc14/source"
./os-lock/rc8/test.sh "$out/rc14/source"
./os-lock/rc10/test.sh "$out/rc14/source"
./os-lock/rc3/test.sh "$out/rc14-fault" "$out/donation"
./os-lock/rc8/phases.sh "$out/rc14-fault" "$out/phases"
PI_ACCEL=kvm ./os-lock/run-pi-demo.sh --contest-rc2 --prebuilt \
    "$out/rc14/demo/bzImage" "$out/rc14/demo/initramfs.cpio.gz"
```

[字段测试](test.sh) 从应用补丁后的内核提取函数，使用宿主侧桩函数统计单次访问，检查等待位的设置、重复设置、清除、交接与 futex 解锁。它覆盖 12,291 组地址与标签组合。并发验证另外使用 KVM 和 KCSAN。

复查竞态时，普通配置和锁调试配置都要覆盖。分别启用任务局部分配失败注入、KCSAN 自检和 DEBUG_FS，关闭 KCSAN_EARLY_ENABLE，测试期间通过 debugfs 开启检查。增强配置关闭 KCSAN_ASSUME_PLAIN_WRITES_ATOMIC 和 KCSAN_REPORT_VALUE_CHANGE_ONLY，启用 KCSAN_INTERRUPT_WATCHER，保留原子访问检查。检查报告的两个直接访问位置，区分计时器中断的被打断栈。目标报告消失不能代替全内核零竞态验收。

## 本地复测结论

普通版完整功能回归、普通版与 KASAN 版快速回归和八核 9 种各 5 秒的压力均通过。KASAN 版在 1、2、3、4、8 核各完成 32 轮分配失败注入，并在 3、4 核各完成 24 个竞争阶段。

在相同的增强 KCSAN 参数和工作负载下，按两个直接访问栈复核，普通配置派生版（2、4、8 核）的 owner 冲突报告由 RC13 的 22 条降为 0，调试配置派生版（1、2、3、4、8 核）由 118 条降为 0。目标访问仍有插桩。各次采样数量和宿主负载有差异，结果只表示本次未复现。标准配置仍有其他竞态计数，全内核严格检查未通过。
