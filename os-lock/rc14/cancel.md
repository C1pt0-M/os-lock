# 双核优先级取消复测

等待者写入睡眠状态后可能被抢占。这时它已离开 CPU，但仍在运行队列上，优先级传递可能尚未完成。测试按调度器 `try_to_wake_up()` 中的读取顺序确认目标状态、`on_rq == 0` 和 SMP 下的 `on_cpu == 0`。确认阻塞后立即检查优先级，沿用原有超时和轮询间隔。条件中不包含预期优先级。

从源码树根目录执行。需要 KVM、QEMU、静态 BusyBox 和已经完成构建的 RC14 内核目录。已有旧版内核构建时只需重新编译测试模块，确保内核目录与模块匹配。

```bash
set -e
out=$(mktemp -d)
./os-lock/build-contest.sh rc14 "$out/rc14"
build="$out/rc14/build"
./os-lock/run-pi-demo.sh --contest-rc2 "$build" --prepare-only --out "$out/new"
./os-lock/rc14/cancel.sh "$build" "$out/new/modules" "$out/logs" 100
```

末项为每个套件的轮数，范围 1 至 999，默认 100。输出目录须为新路径。分别以默认参数和 `nohz=off` 启动双核虚拟机，依次运行多等待者取消（suite 9）及单等待者取消（suite 8）。每轮每套件检查两种顺序和两种 CPU 布局。100 轮合计 400 次模块加载、1,600 个用例。

检查器要求每轮只出现一次初始化记录，逐条匹配优先级、取消返回值和退出状态。BusyBox 重试成功不能抵消首次加载失败。若内核启用 KCSAN，脚本在测试开始前打开检测，结束后保存统计。功能与 KCSAN 分开显示，任一失败均返回非零。查看 `default.serial`、`periodic.serial` 定位首个异常。
