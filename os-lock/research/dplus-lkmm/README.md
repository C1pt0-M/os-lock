# D+ 两槽 rwsem：LKMM 研究模型

os-lock 项目面向 Linux 5.10.274，研究并实现 mutex、rwsem 和任务上下文专用 PI rwlock 的按锁启用优先级继承机制。D+ 是独立的 rwsem 研究路线：快读先占用固定 RT-Mutex 槽并复查门状态，写者关门后按顺序获取各槽，可向持槽的读者捐赠优先级。本目录研究同一槽的等待位、队首资格、慢解交接，以及交接能否传递受保护的数据。

**D+ 尚未合入 `gitee-work`，P3-FD 总验收仍为 B：已有局部机器证据和指定路径的静态组合论证，尚无端到端载荷安全性的综合 `Never`。** 这里的 litmus 是研究投影，不是内核实现或运行期回归测试。

## 基线与运行

- Linux **5.10.274**；交付基线及本研究采用的公共 RT-Mutex、LKMM 配置为 `b8bbaae87394d3f5e2c9ea9cf24639a9342766ca`。D+ F2 协议来自本地实验提交 `cec7298300c1580b1a362dfebc7ea34a157fbdcd`，不要求从公开 clone 取得该分支即可运行 litmus。
- 使用 **herd7 7.58** 和该 Git 基线的 [`tools/memory-model/`](../../../tools/memory-model/)；不要混用其他版本的 `linux-kernel.cfg`、`.cat`、`.bell` 或 `.def`。运行这些模型不需要编译或启动内核。
- 把 `herd7` 及其配套模型库安装到 Linux/WSL 环境。下例要求 Bash 和 GNU `timeout`；可将 `model` 改为下表中另一个随附文件名。从仓库内执行，输出写入新的临时目录，不覆盖旧记录：

```bash
repo=$(git rev-parse --show-toplevel)
model=FSlowUnlockReachability.litmus
out=$(mktemp -d "${TMPDIR:-/tmp}/os-lock-lkmm.XXXXXXXX")
herd7 -version

if (
  cd "$repo/tools/memory-model" &&
  ulimit -v 4194304 &&
  ulimit -c 0 &&
  timeout --kill-after=0.5s 118s herd7 -conf linux-kernel.cfg \
    -v -candidates true -optace true -variant OptRfRMW \
    -dotmode plain -show all -showinitrf true -showinitwrites true \
    -showraw po,rf,co,fr,hb,rmw,ctrl -doshow po,rf,co,fr,hb,rmw,ctrl \
    -o "$out" "$repo/os-lock/research/dplus-lkmm/models/$model"
) >"$out/stdout.log" 2>"$out/stderr.log"; then
  status=0
else
  status=$?
fi
printf '%s\n' "$status" >"$out/wrapper-exit.txt"
printf 'Evidence: %s\n' "$out"
```

这条命令用于独立复现历史模型，不是历史观测包装器。它保存的是 `timeout` 的退出码，不单独采集 herd7 的退出码；历史命令、资源口径和结果以台账证据为准。本次发布准备仅做了 Bash 语法检查，未在干净环境中进行端到端复现。历史归档记录的 `Observation FSlowUnlockReachability Sometimes 2 4` 是复现时的预期结果，不是本次发布准备新运行得到的结果。实际运行时请检查 herd7 的原始 `Observation`，不能仅凭退出码或 DOT 文件存在判定通过。

## 随附模型

| 模型 | 检查的问题 | 归档判定 |
|---|---|---|
| [`FSlowUnlockSend`](models/FSlowUnlockSend.litmus) | 检查选定失败快解路径的发送边界是否出现空队列或非 WAITERS-only 字。模型保留两次独立写入 `65`，覆盖 F 失败 CAS 的两个读源；仅检查发送终态，不检查载荷。 | `Never 0 2` |
| [`QueueHeadAccept`](models/QueueHeadAccept.litmus) | W2 为队首时，正常认领是否可达。 | `Sometimes 1 1` |
| [`QueueHeadReject`](models/QueueHeadReject.litmus) | W2 非队首时，真实守卫能否阻止出队或安装 owner。 | `Never 0 2` |
| [`QueueHeadNoGuard`](models/QueueHeadNoGuard.litmus) | **故意去掉队首守卫的反面对照**：非队首能否非法认领。 | `Sometimes 1 1` |
| [`W2ReceiveGuardedNonHead`](models/W2ReceiveGuardedNonHead.litmus) | FD 接收投影中，非队首能否越过条件分支认领。 | `Never 0 1` |
| [`W2ReceiveGuardedPayload`](models/W2ReceiveGuardedPayload.litmus) | W2 通过队首检查、安装 owner 并放锁后，能否读取 R 或 F 的旧载荷。仅覆盖接收投影。 | `Never 0 1` |
| [`BIntervalWitness`](models/BIntervalWitness.litmus) | M 是否能取得并归还同一 b，W2 随后是否能认领；无载荷谓词。 | `Sometimes 1 6` |
| [`BIntervalPayloadReachable`](models/BIntervalPayloadReachable.litmus) | 在合法交接后缀中，W2 认领后读到 `p=fp=1` 是否可达；不是旧读反例或安全证明。 | `Sometimes 1 49` |
| [`FSlowUnlockReachability`](models/FSlowUnlockReachability.litmus) | M 入队后 F 快解能否真实失败，随后经同一 `wait_lock` 慢解、交接并由 M 认领；第 3 图从入队后写入的第二份 `65` 读取。无载荷谓词。 | `Sometimes 2 4` |

## 判定和范围

- `Never` 表示在该输入、LKMM 和路径约束下没有满足查询谓词的执行；不代表源协议穷举通过。`Sometimes` 表示查询在一些执行中成立、另一些不成立。它可能是可达性见证，也可能是刻意损坏对照的坏结果，须看查询和执行图。数字是见证计数，不是发生率。
- **Timeout**、**Stack overflow** 都不是 herd7 的 `Observation`，表示此次运行未得到判定。未运行阶段没有机器结果。个别超时运行留下的完整图也可能只属于非目标路径。
- 模型区分普通 owner handoff、实际 `wait_lock` 释放与获取、队首检查和 owner 安装。限制于指定对象和持有代；唤醒用路径标记投影，不证明调度器行为。慢解可达模型里排队的 M 对应旧 Hop-FM 的排队角色 W2，并不等同于旧模型的非排队 `trylock` 中继 M。
- 不覆盖完整 D+、任意排队历史、取消、重新入队、额外重试/中继或槽复用；局部 `Never` 和可达性图不能替代端到端判定。

[RESULTS.tsv](RESULTS.tsv) 同时保留随附结果、相关历史对照、联合与中间载荷失败以及未启动阶段。`herd7_observation` 保留原始 `Observation` 行；`-` 表示无相应记录。`target_dot` 指原归档中有与该次检查相关的完整图，并不意味着图满足坏结果谓词。`publication` 的取值：`included` 表示模型随本批附带；`archived` 表示模型保存在原实验归档中，本批未随附；`not_created` 表示只有计划名称，尚未创建模型。`herd7_exit` 与 `wrapper_exit` 分列，`wall_clock` 标明历史计时口径。证据路径相对原实验工作区，不是仓库内链接；日志、DOT 和历史运行器不随本批发布。输入及证据的 SHA-256 用于与归档核对。
