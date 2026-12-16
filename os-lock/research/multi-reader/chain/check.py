#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Cross-check all seven phases and per-task tracefs stacks on x86-64."""
from pathlib import Path
import re
import sys


def require(ok, message):
    if not ok:
        raise ValueError(message)


def expected():
    for b in (98, 49):
        for first in ("H", "WB", "release"):
            one = (120, b) if first == "H" else (49, -1)
            phases = [("base", -1, -1), ("writerB", -1, b), ("writerA", 120, b),
                      ("both", 49, b), ("one", *one), ("normal", 120, -1),
                      ("clean", -1, -1)]
            for stage, pa, pb in phases:
                if first == "release" and stage == "one":
                    yield f"JOIN {b} release handoff pending=1,1 acquired=3"
                    break
                ra, rb = (pa if pa >= 0 else 120), (pb if pb >= 0 else 120)
                p = min(ra, rb)
                yield (f"JOIN {b} {first} {stage} A={pa} B={pb} RA={ra} RB={rb} "
                       f"R={p} X={p} Y={p} Z={p}")


def stacks(data):
    require(data.count("TRACE_BEGIN\n") == data.count("TRACE_END\n") == 1, "trace markers")
    trace = data.split("TRACE_BEGIN\n")[1].split("TRACE_END\n")[0]
    stats = re.search(r"entries-in-buffer/entries-written: (\d+)/(\d+)", trace)
    require(stats and stats[1] == stats[2], "trace overflow")
    events = {}
    for event in trace.split("sched_pi_setprio: ")[1:]:
        m = re.match(r"comm=pc-join-(\w+) pid=(\d+) oldprio=(\d+) newprio=(\d+)", event)
        require(m, event[:80])
        role, pid, old, new = m.groups()
        steps = events.setdefault(role, {}).setdefault(pid, [])
        steps.append((int(old), int(new)))
        frames = set(re.findall(r"^ => (\w+)", event, re.M))
        release = len(events[role]) in (3, 6)
        if release and new == "120":
            need = ({"mr3_read_unlock", "mr_set"} if role in ("R", "RA", "RB")
                    else {"mark_wakeup_next_waiter", "rt_mutex_slowunlock"})
        elif role == "WA":
            need = {"mr3_read_slow", "task_blocks_on_rt_mutex" if old == "120" else "remove_waiter"}
        else:
            need = {"mr3_scan", "mr_set" if role in ("RA", "RB", "R") else "rt_mutex_adjust_prio_chain"}
        require(need | {"rt_mutex_setprio"} <= frames, (role, frames))
    require(set(events) == {"WA", "RA", "RB", "R", "X", "Y", "Z"}, "trace roles")
    for role, tasks in events.items():
        require(len(tasks) == 6, (role, tasks))
        for i, steps in enumerate(tasks.values()):
            b = 98 if i < 3 else 49
            if role in ("WA", "RA"):
                seq = [120, 49, 120]
            elif role == "RB":
                seq = [120, b, 120]
            else:
                seq = [[120, 98, 49, 98, 120], [120, 98, 49, 120],
                       [120, 98, 49, 120], [120, 49, 120], [120, 49, 120], [120, 49, 120]][i]
            require(steps == list(zip(seq, seq[1:])), (role, steps, seq))
    print("trace4 OK, 100 priority changes across 42 target tasks, verified stacks")


def verify(path):
    for name, n, cpus in [("trace4", 1, 4), ("single", 20, 1), ("quad", 20, 4), ("eight", 20, 8)]:
        data = (path / (name + ".serial")).read_text()
        require(not re.search(r"WARNING:|BUG:|Oops:|Kernel panic|general protection fault|JOIN_FAIL", data), name)
        require(data.count(f"JOIN_PASS rounds={n} cpus={cpus}\n") == 1 and
                data.count("GUEST_EXIT=0\n") == 1, name + " status")
        require(data.count("JOIN_SIZE native=8 backend=40 pair=48 mr=48 guard=64\n") == 1,
                name + " unexpected layout for this configuration")
        rows = re.findall(r"\] (JOIN .*)", data)
        require(rows == list(expected()) * n, name + " incomplete or incorrect snapshots")
        if name == "trace4":
            stacks(data)
        print(f"{name} OK, {6*n} cases, {len(rows)} records")


if __name__ == "__main__":
    verify(Path(sys.argv[1]))
