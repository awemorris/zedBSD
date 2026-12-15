# Desktop thread balancer

Status: design

The desktop thread balancer is an optional part of the kernel that helps the
scheduler keep a desktop responsive on a machine whose CPUs are not all alike
(performance and efficiency cores). It watches what threads do and whether a
person is using the machine, and tells the scheduler which kind of core and
which priority level each user thread would rather have.

## Boundaries

- The balancer is not a scheduler. Where and when a thread runs stays the
  scheduler's decision. The balancer only attaches a *hint* to a thread
  (`struct sched_hint`, [sched-hint.h](../../include/kern/sched-hint.h)); a
  request the scheduler cannot honour at that moment is refused and asked
  again at a later look.
- The balancer runs in its own kernel thread. The decisions themselves are
  pure functions of what the thread saw
  ([desktop-balancer-policy.c](../../src/kern/sched/desktop-balancer-policy.c)), so
  they can be tested away from the kernel; the thread
  ([desktop-balancer.c](../../src/kern/sched/desktop-balancer.c)) keeps each
  thread's history.
- Inputs: the scheduler's per-thread run counters, the time of the last input
  event, whether the thread's process has presented to a display or submitted
  work to a GPU in the last second, whether it has a controlling terminal, and
  its nice value. The kinds of core come from the kernel's thermal and
  CPU-performance report.

## Enabling it

| Setting | Meaning |
| --- | --- |
| `CONFIG_KERN_DESKTOP_BALANCER=y` (build) | Builds the balancer. The default is `n`; a kernel built with `n` behaves as it did without one |
| `desktop_balancer=off` (boot line) | In a kernel that has the balancer, keeps its thread from starting. The scheduler then uses no hints, and the report below still exists |

The kinds of core need `CONFIG_KERN_THERMAL` and, on x86,
`CONFIG_DRIVER_X86_POWER_CONTROL`. Without them every CPU is of one kind and
only the priority levels apply; no thread is moved between kinds.

## What it decides

The balancer looks at every user thread about every 100 ms while a person is
using the machine or was in the last minute, and about once a second
otherwise. A person counts as active within 5 seconds of the last input event
and as away after 60 seconds without one. Each thread gets the first rule that
matches:

| Rule | Condition | Kind of core |
| --- | --- | --- |
| nice below zero | the process's nice value is negative | fast |
| nice above zero | the process's nice value is positive | efficient, no overflow to other kinds |
| busy | 200 ms or more in user mode without a system call | efficient, default level |
| presenter | its process put an image on a display in the last second | fast, raised |
| GPU | its process put work on a GPU in the last second | fast, raised |
| terminal | its process has a controlling terminal and the person is not away | fast, only where the whole core is free |
| other | everything else | any |

A thread that used half or more of the CPU over the last ten looks is
*heavy* and is not raised, so that it cannot hold other threads back; it stops
being heavy after ten looks in a row below 30 percent. The *busy* mark likewise
turns on quickly and off slowly. A nice value moves the priority level by a step
or two, but no user thread goes above the kernel's default level, and a user
thread that waits too long behind higher levels runs one quantum at a higher
level so it is not starved. A thread is moved at most once in 500 ms, and one
look moves at most 32 threads.

## Report

`kern.desktop_balancer` (`CTL_KERN`, `KERN_DESKTOP_BALANCER`, read only)
returns `struct desktop_balancer_info`
([uapi/sysctl.h](../../include/uapi/sysctl.h)), a fixed-width layout identical
on ILP32 and LP64:

- `version` and `struct_size`: a program checks both before reading further;
  later versions only add fields at the end.
- `flags`: `KERN_DESKTOP_BALANCER_BUILT`, `..._RUNNING` (not set after
  `desktop_balancer=off`) and `..._HYBRID` (the CPUs are of two kinds).
- `state`: away, quiet or active.
- `passes`, `pass_ns_max`, `pass_ns_total`: the number of looks and their
  longest and total time.
- `rule_threads`: how many threads each rule took at the last look.
- `hints`, `moves`, `refused`, `handoffs`, `handoff_retries`,
  `handoff_failures`, `starved`, `kernel_held`, `places`, `places_refused`:
  what the scheduler did with the hints and with the moves the balancer asked
  for.
- `cpu_count` and `cpus` (at most 64): each CPU's kind, whether it is usable,
  its speed with its SMT sibling idle and busy, and its core.

A kernel built without the balancer answers the request with `ENOENT`.
