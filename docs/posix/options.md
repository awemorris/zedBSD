POSIX.1-2024 option groups
==========================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

The option groups of POSIX.1-2024 and what zedBSD advertises for each, at the tree commit `a8a987eb1a` (rows read again since: see [Revisions after the survey](README.md#revisions-after-the-survey)). A group is advertised through a `_POSIX_*`, `_POSIX2_*` or `_XOPEN_*` macro of `<unistd.h>` (under `_XOPEN_SOURCE=800`). The verdict compares the macro with what the tree provides, in three kinds:

- *provided*: the group is advertised and implemented (possibly with limits);
- *not provided, reported*: the group is absent and the macro is `-1`; the absence is consistent, so the functions of the group are `n/a` in the tables;
- an *inconsistency*: the macro and the tree disagree. An advertised group that is not implemented is a gap in the group; an implemented group that is not advertised only needs the macro.

The standard allows an option macro only the values `-1`, `0` or `202405L`. The tree defines `200809L` for `_POSIX_MESSAGE_PASSING`, `_POSIX_SHARED_MEMORY_OBJECTS`, `_POSIX_THREAD_ATTR_STACKSIZE` and `_POSIX_THREAD_PROCESS_SHARED` (and for the Base groups listed in [headers](headers.md)), which is not one of them. `sysconf` handles every name of the standard and reports the same macro values (see [libc](libc.md)), so it repeats those values.

## Options of the system interfaces and utilities

The function counts are the rows of the tables [libc](libc.md), [syscalls](syscalls.md) and [threads and realtime](threads-realtime.md) whose code names the group: supported / partial / missing / n/a. Items that are not functions (constants, types) are counted in [headers](headers.md).

| Macro | Group | Code | Value in the tree | Functions (supported / partial / missing / n/a) | Verdict | Evidence and action |
| --- | --- | --- | --- | --- | --- | --- |
| `_POSIX_ADVISORY_INFO` | Advisory information | ADV | `202405L` | 4 / 0 / 0 / 0 | provided | `posix_fadvise` accepts and ignores the advice (allowed), `posix_madvise` calls `madvise`, `posix_memalign` and `posix_fallocate` work. Claim stays; the value must be `202405L` (it is). |
| `_POSIX_CPUTIME` | Process CPU-time clocks | CPT | `200809L` | 1 / 0 / 0 / 0 | provided | `CLOCK_PROCESS_CPUTIME_ID` and `clock_getcpuclockid` (the caller's own process only; another is `EPERM`), counted by the kernel at every context switch. A machine without a monotonic counter has no CPU-time clock (`EINVAL`). The macro is `200809L`; the standard allows `-1`, `0` or `202405L`. |
| `_POSIX_DEVICE_CONTROL` | Device control | DC | `202405L` | 1 / 0 / 0 / 0 | provided | `posix_devctl` wraps `ioctl`; the header has the two items. Claim stays. |
| `_POSIX_FSYNC` | File synchronization | FSC | `202405L` | 2 / 0 / 0 / 0 | provided | `fsync` is a kernel call; `aio_fsync` completes inside the call, which the standard allows. Claim stays (XSI requires it). |
| `_POSIX_IPV6` | IPv6 | IP6 | `202405L` | 2 / 0 / 0 / 0 | provided | the kernel network stack has IPv6 for TCP, UDP and ICMP; `in6addr_any`, `in6addr_loopback` and the 32 header items are present. Claim stays. |
| `_POSIX_MEMLOCK` | Process memory locking | ML | `(-1)` | 0 / 0 / 0 / 2 | not provided, reported | `mlockall`, `munlockall`, `MCL_CURRENT`, `MCL_FUTURE` are absent. Consistent. |
| `_POSIX_MEMLOCK_RANGE` | Range memory locking | MLR | `(-1)` | 2 / 0 / 0 / 0 | provided, not advertised | `mlock` and `munlock` keep locked pages out of swap and locked file pages in the cache (`src/kern/vm/vmspace-lock.c`, limited by `RLIMIT_MEMLOCK` and a system-wide limit), and `msync` with `MS_INVALIDATE` reports `EBUSY`; the macro is `-1`. `sysconf(_SC_MEMLOCK_RANGE)` is not handled either. |
| `_POSIX_MESSAGE_PASSING` | Message passing | MSG | `200809L` | 9 / 1 / 0 / 0 | provided with limits | `mq_*` work between processes through the kernel (a queue is a file descriptor), with at most 1024 messages of 65536 bytes per queue and 4 MiB in all; `mq_notify` takes `SIGEV_NONE`, `SIGEV_SIGNAL` and `SIGEV_THREAD`. The macro is `200809L`; the standard allows `-1`, `0` or `202405L`. |
| `_POSIX_PRIORITIZED_IO` | Prioritized I/O | PIO | `(-1)` | - | not provided, reported | `aio_reqprio` other than 0 is rejected. Consistent. |
| `_POSIX_PRIORITY_SCHEDULING` | Process scheduling | PS | `(-1)` | 0 / 0 / 0 / 7 | not provided, reported | the seven `sched_*` functions and the `SCHED_FIFO`/`SCHED_RR` policies are absent; `sched_yield` exists. Consistent. Needed by `_XOPEN_REALTIME`. |
| `_POSIX_RAW_SOCKETS` | Raw sockets | RS | `(-1)` | - | not provided, reported | the kernel has raw ICMP/IP sockets for its own tools; the macro is `-1`. Not examined further. |
| `_POSIX_SHARED_MEMORY_OBJECTS` | Shared memory objects | SHM | `200809L` | 2 / 0 / 0 / 0 | provided | `shm_open` and `shm_unlink` give objects shared between processes; the descriptor of `shm_open` always has `FD_CLOEXEC`, and `<sys/mman.h>` shows the `<fcntl.h>` names it must. The macro is `200809L`. |
| `_POSIX_SPAWN` | Spawn | SPN | `202405L` | 19 / 0 / 0 / 4 | provided | `posix_spawn` and the attribute and file action functions are present; the four scheduling attribute functions need `PS` and are absent. Claim stays. |
| `_POSIX_SPORADIC_SERVER` | Process sporadic server | SS | `(-1)` | - | not provided, reported | `SCHED_SPORADIC` is absent. Consistent. |
| `_POSIX_SYNCHRONIZED_IO` | Synchronized I/O | SIO | `202405L` | 1 / 0 / 0 / 0 | provided | `fdatasync`, `O_SYNC`, `O_DSYNC` work in the kernel, and `<stdlib.h>` shows `O_DSYNC` and `O_RSYNC`. Claim stays. |
| `_POSIX_THREAD_ATTR_STACKADDR` | Thread stack address | TSA | `202405L` | - | provided | required by XSI. Claim stays. |
| `_POSIX_THREAD_ATTR_STACKSIZE` | Thread stack size | TSS | `200809L` | 2 / 0 / 0 / 0 | provided | the macro is `200809L`; the standard allows `-1`, `0` or `202405L`. |
| `_POSIX_THREAD_CPUTIME` | Thread CPU-time clocks | TCT | `200809L` | 1 / 0 / 0 / 0 | provided | `CLOCK_THREAD_CPUTIME_ID` and `pthread_getcpuclockid`, counted by the kernel at every context switch. A machine without a monotonic counter has no CPU-time clock. The macro is `200809L`; the standard allows `-1`, `0` or `202405L`. |
| `_POSIX_THREAD_PRIO_INHERIT` | Mutex priority inheritance | TPI | `(-1)` | - | not provided, reported | `pthread_mutexattr_setprotocol` is absent. Consistent. |
| `_POSIX_THREAD_PRIO_PROTECT` | Mutex priority protection | TPP | `(-1)` | - | not provided, reported | `pthread_mutexattr_setprioceiling` and the ceiling functions are absent. Consistent. |
| `_POSIX_THREAD_PRIORITY_SCHEDULING` | Thread execution scheduling | TPS | `(-1)` | 1 / 1 / 0 / 7 | not provided, reported | `pthread_setschedparam` accepts only `SCHED_OTHER`; the scope, policy and inherit functions are absent. Consistent. |
| `_POSIX_THREAD_PROCESS_SHARED` | Thread process-shared synchronization | TSH | `200809L` | 8 / 0 / 0 / 0 | provided | mutexes, condition variables, reader-writer locks and semaphores work across processes (shared futex words); the four `pthread_*attr_setpshared` and the four `pthread_*attr_getpshared` functions are present. XSI requires the option. The macro is `200809L`. |
| `_POSIX_THREAD_ROBUST_PRIO_INHERIT` | Robust mutex priority inheritance | RPI | `(-1)` | - | not provided, reported | consistent. |
| `_POSIX_THREAD_ROBUST_PRIO_PROTECT` | Robust mutex priority protection | RPP | `(-1)` | 0 / 0 / 0 / 4 | not provided, reported | consistent. |
| `_POSIX_THREAD_SPORADIC_SERVER` | Thread sporadic server | TSP | `(-1)` | - | not provided, reported | consistent. |
| `_POSIX_TYPED_MEMORY_OBJECTS` | Typed memory objects | TYM | `(-1)` | 0 / 0 / 0 / 3 | not provided, reported | the three functions are absent. Consistent. |
| `_POSIX2_C_DEV` | C-language development utilities | CD | `(-1)` | - | not provided, reported | `c17` is installed (`userland/base/cc`); `lex`, `yacc` and `xgettext` have no program, so the option as a whole is not provided. `c17` is required by XSI. |
| `_POSIX2_FORT_RUN` | FORTRAN runtime utilities | FR | `(-1)` | - | not provided, reported | `asa` has no program. Consistent. |
| `_POSIX2_SW_DEV` | Software development utilities | SD | `(-1)` | - | not provided, reported | `make`, `ar` and `strip` are installed. The macro stays `-1`; the option as a whole was not re-examined. |
| `_POSIX2_UPE` | User portability utilities | UP | `(-1)` | - | mostly provided, not advertised | 10 of the 11 utilities are present (`bg crontab fg jobs fc mailx man more talk vi`); `ex` has no command. Required by XSI. Add it (effort M) and advertise. |
| `_XOPEN_UUCP` | UUCP utilities | UU | `(-1)` | - | not provided, reported | `uucp`, `uustat`, `uux` have no program. Consistent. |

The utility groups (CD, FR, SD, UP, UU) count programs, not functions; they are judged in [utilities](utilities.md).

## X/Open option groups

| Macro | Group | Verdict | Evidence and action |
| --- | --- | --- | --- |
| `_XOPEN_UNIX` | XSI option | claimed (`1`), requirements unmet | `_XOPEN_VERSION` is `700` (800 required) and the UP option is not advertised. **Do not claim** until these are fixed (see [xsi](xsi.md)). |
| `_XOPEN_CRYPT` | Encryption group | claimed (`1`), provided | `crypt` accepts a `$6$` setting and the two-character salt of the traditional DES (see [libc](libc.md)). Keep the claim. |
| `_XOPEN_ENH_I18N` | Enhanced internationalization group | claimed (`1`) | must not be `-1` on an XSI system. The wide-character limits are in [environment](environment.md). |
| `_XOPEN_SHM` | Shared memory group | claimed (`1`), provided | must not be `-1` on an XSI system. The System V shared memory functions are in the kernel (see [syscalls](syscalls.md) `shmget`, `shmat`, `shmctl`, `shmdt`). Keep the claim. |
| `_XOPEN_REALTIME` | Realtime group | not claimed (`-1`) | needs `_POSIX_MEMLOCK` (absent), `_POSIX_PRIORITY_SCHEDULING` (absent) and the rest of the list. Consistent. Do not claim. |
| `_XOPEN_REALTIME_THREADS` | Realtime threads group | not claimed (`-1`) | needs priority inheritance, protection and thread scheduling (absent). Consistent. Do not claim. |

`_XOPEN_VERSION` is `700`; the standard requires `800`.

## Groups that zedBSD should not claim

Judged from the macros above. A group is listed when it is advertised, or when an adjacent claim depends on it, and the tree does not meet it.

| Claim | Why not | To claim it |
| --- | --- | --- |
| `_XOPEN_UNIX` (the XSI option) | `_XOPEN_VERSION` is 700; the UP option is not advertised | the two items above |
| `_POSIX_MESSAGE_PASSING` with the value `200809L` | the value is not allowed | value `202405L` |
| `_XOPEN_REALTIME`, `_XOPEN_REALTIME_THREADS`, `_POSIX_PRIORITY_SCHEDULING`, `_POSIX_MEMLOCK`, `_POSIX_TYPED_MEMORY_OBJECTS`, `_POSIX_THREAD_PRIO_*`, `_POSIX_THREAD_PRIORITY_SCHEDULING`, the CPU-time clocks, sporadic servers | the functions are absent | do not claim; the current `-1` is right |

The Base options that Issue 8 made mandatory (`_POSIX_ASYNCHRONOUS_IO`, `_POSIX_THREAD_SAFE_FUNCTIONS` and the others with the wrong value) are Base gaps, not claims to withdraw; see [headers](headers.md).

Not advertised but provided: `_POSIX_MEMLOCK_RANGE` (`mlock`, `munlock`) and the UP utilities except `ex`.

