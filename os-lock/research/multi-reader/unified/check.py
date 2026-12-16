#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Cross-check all seven phases and per-task tracefs stacks on x86-64."""
from pathlib import Path
import re
import sys
from statistics import median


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


def paired_stacks(trace):
    # tracefs merges per-CPU buffers. A different CPU can log another
    # transition before this CPU has appended the matching stack.
    pending = {}
    events = []
    active = None
    for line in trace.splitlines():
        match = re.match(r"^\s*(\S+)\s+\[(\d+)\].*?: (sched_pi_setprio: .*|<stack trace>)$", line)
        if match:
            caller, cpu, record = match.groups()
            key = (cpu, caller)
            if record.startswith("sched_pi_setprio: "):
                require(key not in pending, ("missing stack", key))
                active = None
                pending[key] = (record.split(": ", 1)[1], set())
                events.append(pending[key])
            else:
                require(key in pending, ("unexpected stack", key))
                active = pending.pop(key)[1]
        elif line.startswith(" => "):
            require(active is not None, "orphan frame")
            active.add(line.split()[1].split(".")[0])
    require(not pending and len(events) == trace.count("sched_pi_setprio: ") == 101,
            "unpaired or missing event")
    return events


def stacks(data, spill, fit):
    require(data.count("TRACE_BEGIN\n") == data.count("TRACE_END\n") == 1, "trace markers")
    trace = data.split("TRACE_BEGIN\n")[1].split("TRACE_END\n")[0]
    stats = re.search(r"entries-in-buffer/entries-written: (\d+)/(\d+)", trace)
    require(stats and stats[1] == stats[2], "trace overflow")
    events = {}
    for event, frames in paired_stacks(trace):
        m = re.match(r"comm=pc-join-(\w+) pid=(\d+) oldprio=(\d+) newprio=(\d+)", event)
        require(m, event[:80])
        role, pid, old, new = m.groups()
        steps = events.setdefault(role, {}).setdefault(pid, [])
        steps.append((int(old), int(new)))
        release = len(events[role]) in (3, 6)
        if release and int(new) > int(old):
            need = ({"mr3_read_unlock", "mr_set"} if role in ("R", "RA", "RB")
                    else {"mark_wakeup_next_waiter", "rt_mutex_slowunlock"})
            # The task's embedded node handles A. R releases B with its own guard.
            if fit and role in ("R", "RA", "RB"):
                need = {"mr_set"}
                if role == "R" and new == "120":
                    need.update({"mr3_read_unlock", "paired_mr_release_guarded"})
                else:
                    need.update({"mr3_spill_unlock", "paired_read_unlock"})
            elif role == "R" and new == "98":
                need.add("paired_mr_release_guarded" if spill else "pair_release_read")
        elif role == "WA":
            # Spill admission tail-jumps directly to the interruptible MR path.
            need = {"actor" if spill else "pair_read", "mr3_read_slow", "task_blocks_on_rt_mutex" if old == "120" else "remove_waiter"}
        else:
            need = {"pair_write", "mr3_scan", "mr_set" if role in ("RA", "RB", "R") else "rt_mutex_adjust_prio_chain"}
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
            # R releases A before B. B still donates 98 at A unlock.
            if i == 2 and role == "R":
                seq = [120, 98, 49, 98, 120]
            require(steps == list(zip(seq, seq[1:])), (role, steps, seq))
    print("trace4 OK, 101 priority changes across 42 target tasks, verified stacks")


def costs(name, data):
    paths = ("native", "single_pi", "mr", "pair", "front")
    samples = re.findall(r"\] READ_COST (\d+) (\w+) 12000 (\d+)\n", data)
    require([(int(r), p) for r, p, t in samples] == [(r, p) for r in range(15) for p in paths]
            and data.count("COST_PASS rounds=15\n") == 1, name + " cost samples")
    values = {p: [int(t) for _, key, t in samples if key == p] for p in paths}
    require(all(min(v) > 0 for v in values.values()), name + " invalid timer")
    ns = {p: round(median(v) / 12000, 1) for p, v in values.items()}
    ratio = median(x / y for x, y in zip(values["pair"], values["mr"]))
    print(f"{name} warm read ns/pair {ns}, median paired/direct MR ratio {ratio:.3f}")


def verify(path, spill=False, fit=False):
    for name, n, cpus in [("trace4", 1, 4), ("single", 20, 1), ("quad", 20, 4), ("eight", 20, 8)]:
        data = (path / (name + ".serial")).read_text()
        require(not re.search(r"WARNING:|BUG:|Oops:|Kernel panic|general protection fault|JOIN_FAIL", data), name)
        require(data.count(f"JOIN_PASS rounds={n} cpus={cpus}\n") == 1 and
                data.count("GUEST_EXIT=0\n") == 1, name + " status")
        require(data.count("JOIN_SIZE native=8 backend=40 pair=64 mr=48 guard=56\n") == 1,
                name + " unexpected layout for this configuration")
        require(data.count(f"EDGE_PASS rounds={n} cpus={cpus} tracked=20 reserve=8 counted=2 depth=9 invalid=ok borrow_cancel=ok\n") == 1
                and "EDGE_FAIL" not in data, name + " reader edge cases")
        require(data.count("FORK_PASS parent=0,1 child=0,1 alloc=64\n") == 1,
                name + " cache lifetime or unexpected allocation size")
        if fit:
            require(re.findall(r"\] (FIT_PASS .*)", data) ==
                    [f"FIT_PASS rounds={n} task=7040 thread=2688 fpu=192 node=40 "
                     f"migration={int(cpus > 1)} clean=ok"], name + " layout or spill migration")
        else:
            require("FIT_PASS" not in data, "use --fit for these logs")
        if spill:
            require(data.count(f"SPILL_CHAIN rounds={n} reserved=8 task_readers=3 guarded=2\n") == 1,
                    name + " missing exhausted-pool chain")
            require(data.count(f"SPILL_EDGE rounds={n} tracked=22 reserve=8 spill=2 counted=0 "
                               "cancel=ok redonate=ok deep_counted=2 guarded=22 burst_local=56\n") == 1,
                    name + " missing overflow readers")
            observations = [
                "OVERFLOW single live=22 pending=22 boosted=22 counted=0 last=49,49",
                "OVERFLOW double live=22 pending=20 boosted=20 counted=2 last=120,120",
                "OVERFLOW guarded live=22 pending=22 boosted=22 counted=0 last=49,49",
                "OVERFLOW burst live=64 pending=64 boosted=64 counted=0 last=49,49",
            ]
            require(re.findall(r"\] (OVERFLOW .*)", data) == observations * n,
                    name + " exhausted-pool priority snapshots")
        else:
            require("SPILL_CHAIN" not in data and "SPILL_EDGE" not in data, "use --spill for these logs")
        scenarios = ["write_read", "write_write", "lower_waiter", "equal_waiter",
                     "read_read", "read_write", "many_write", "late_reader", "cancel_writer"]
        matrix = [f"PI_CASE,paired_mr,{case},{r},owner={120 if case == 'read_read' else 49},PASS"
                  for r in range(1, n + 1) for case in scenarios]
        require(re.findall(r"\] (PI_CASE,.*)", data) == matrix and "MATRIX_FAIL" not in data
                and data.count(f"PAIRED_MATRIX_PASS,rounds={n},cases={n*9},mr=1\n") == 1,
                name + " paired matrix")
        rows = re.findall(r"\] (JOIN .*)", data)
        require(rows == list(expected()) * n, name + " incomplete or incorrect snapshots")
        if name == "trace4":
            stacks(data, spill, fit)
        costs(name, data)
        print(f"{name} OK, {6*n} cases, {len(rows)} records, {9*n} matrix, {n} edge rounds")


if __name__ == "__main__":
    require(len(sys.argv) >= 2 and sys.argv[2:] in ([], ["--spill"], ["--fit"]),
            "usage: check.py LOG_DIR [--spill|--fit]")
    verify(Path(sys.argv[1]), bool(sys.argv[2:]), sys.argv[2:] == ["--fit"])
