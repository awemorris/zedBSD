POSIX.1-2024 threads and realtime
=================================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

Threads, mutexes, condition variables, barriers, spin locks, thread-local storage, semaphores, message queues, timers, asynchronous I/O, shared memory objects, memory locking, scheduling and realtime signals.
Source tree compared: the zedBSD tree at commit `a8a987eb1a` (rows read again since: see [Revisions after the survey](README.md#revisions-after-the-survey)). Spec: XSH, the function index of Issue 8.

## How the rows were produced

Each function of the standard's index is looked up in the header it names (the header is preprocessed with GCC under `_XOPEN_SOURCE=800`, `-nostdinc`, `-I include/libc -I include`) and in the symbols of the C library, which was compiled from `src/libc` for x86_64 and read with `llvm-nm`. The libc source that defines the function and the kernel calls (`KERN_SYS_*`) its body uses are recorded. A function is placed in this document by what implements it: a function whose body calls the kernel directly is in [syscalls](syscalls.md), one that the standard groups with threads or realtime facilities is in [threads-realtime](threads-realtime.md), and the rest is in [libc](libc.md). A function that is not defined anywhere is placed by its header.

Depth is `P` (presence) unless a row says `R`: a row marked `R` was read against the reference page, and the gap is stated. The rows of the `XSI` option and of the option groups were judged in the later stages: a row with no read or measured result is depth `P` and its Evidence is the mechanical result; an `n/a` row belongs to an option that zedBSD reports as unsupported (see [options](options.md)).

| Function | Hdr | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- | --- |
| `aio_cancel` | aio.h | Base | supported | P | declared, defined in libc (`src/libc/aio.c:125`); every request has completed before it is asked, so it reports `AIO_ALLDONE` (`EINVAL` when the descriptor is not the request's) |
| `aio_error` | aio.h | Base | supported | P | declared, defined in libc (`src/libc/aio.c:79`) |
| `aio_fsync` | aio.h | FSC | supported | R | src/libc/aio.c: `fsync` or `fdatasync` runs inside the call (POSIX allows it); the result is read with `aio_error` and `aio_return`, and the completion is announced as for `aio_read()`; a `sigevent` that cannot be announced fails with `EINVAL` |
| `aio_read` | aio.h | Base | partial | R | src/libc/aio.c: the request completes synchronously inside the call (`pread`, POSIX allows it), so the call returns after the transfer. The completion is announced as the request's `sigevent` says: `SIGEV_NONE` nothing; `SIGEV_SIGNAL` queues the signal to the calling process with the code `SI_ASYNCIO` and the request's value (the kernel gives that code only to a process that signals itself); `SIGEV_THREAD` runs the function in a new thread made by the service that timers and message queues share (the thread starts with the mask of the thread that submitted the request, with the service's reserved signal blocked). A `sigevent` that cannot be announced (a signal number outside `1` to `SIGRTMAX`, no function for `SIGEV_THREAD`, an unknown kind) fails the call with `EINVAL`. A `SIGEV_THREAD` thread that cannot be created loses the notification, because the caller has already returned. `aio_reqprio` other than 0 fails with `EINVAL` (prioritized I/O is not provided). `_POSIX_ASYNCHRONOUS_IO` is `202405L`, `sysconf(_SC_ASYNCHRONOUS_IO)` reports it and `pathconf(_PC_ASYNC_IO)` reports 1 |
| `aio_return` | aio.h | Base | supported | P | declared, defined in libc (`src/libc/aio.c:94`) |
| `aio_suspend` | aio.h | Base | supported | P | declared, defined in libc (`src/libc/aio.c:145`); a submitted request has completed, so it returns 0 at once when any request of the list was submitted, and otherwise waits out the timeout and fails with `EAGAIN` |
| `aio_write` | aio.h | Base | partial | R | same as `aio_read()` |
| `call_once` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2910`) |
| `clock_getcpuclockid` | time.h | CPT | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_CPUTIME` is -1) |
| `cnd_broadcast` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2921`) |
| `cnd_destroy` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2937`) |
| `cnd_init` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2947`) |
| `cnd_signal` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2963`) |
| `cnd_timedwait` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2979`) |
| `cnd_wait` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2997`) |
| `lio_listio` | aio.h | Base | partial | R | src/libc/aio.c: each entry is submitted as `aio_read()` or `aio_write()` submits it (a `LIO_NOP` or null entry is skipped) and announced with its own `sigevent`, so the limits of `aio_read()` hold. With `LIO_NOWAIT` the `sigevent` of the call (`SIGEV_SIGNAL` or `SIGEV_THREAD`) is announced after the last entry, and is checked before any entry starts; with `LIO_WAIT` it is ignored. A refused or unknown entry, or with `LIO_WAIT` a transfer that failed, makes the call fail with `EIO` after the other entries have run |
| `mlock` | sys/mman.h | MLR | supported | R | src/kern/vm/vmspace-unmap.c pins the pages; but `_POSIX_MEMLOCK_RANGE` is -1, so the option is implemented and not advertised |
| `mlockall` | sys/mman.h | ML | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_MEMLOCK` is -1) |
| `mq_close` | mqueue.h | MSG | supported | R | src/libc/mqueue.c |
| `mq_getattr` | mqueue.h | MSG | supported | R | src/libc/mqueue.c |
| `mq_notify` | mqueue.h | MSG | supported | R | src/libc/mqueue.c: `SIGEV_NONE`, `SIGEV_SIGNAL` and `SIGEV_THREAD`; a `SIGEV_THREAD` registration keeps a record in libc, and the service that timers and asynchronous I/O share starts the function; any other kind fails with `EINVAL` |
| `mq_open` | mqueue.h | MSG | partial | R | src/libc/mqueue.c and src/kern/posix-mq.c: the queue lives in the kernel and its descriptor is an ordinary file descriptor; the default is 10 messages of 8192 bytes, and a queue holds at most 1024 messages of 65536 bytes with at most 4 MiB in all (a larger `mq_maxmsg`, `mq_msgsize` or product fails with `ENOSPC`, a value of 0 or less with `EINVAL`); 256 queues exist at once and together reserve at most 16 MiB |
| `mq_receive` | mqueue.h | MSG | supported | R | src/libc/mqueue.c |
| `mq_send` | mqueue.h | MSG | supported | R | src/libc/mqueue.c: priority order, `O_NONBLOCK` |
| `mq_setattr` | mqueue.h | MSG | supported | R | src/libc/mqueue.c |
| `mq_timedreceive` | mqueue.h | MSG | supported | R | src/libc/mqueue.c |
| `mq_timedsend` | mqueue.h | MSG | supported | R | src/libc/mqueue.c |
| `mq_unlink` | mqueue.h | MSG | supported | R | src/libc/mqueue.c |
| `mtx_destroy` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3014`) |
| `mtx_init` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3024`) |
| `mtx_lock` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3059`) |
| `mtx_timedlock` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3075`) |
| `mtx_trylock` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3092`) |
| `mtx_unlock` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3108`) |
| `munlock` | sys/mman.h | MLR | supported | R | src/kern/vm/vmspace-unmap.c; see `mlock()` |
| `munlockall` | sys/mman.h | ML | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_MEMLOCK` is -1) |
| `posix_mem_offset` | sys/mman.h | TYM | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_TYPED_MEMORY_OBJECTS` is -1) |
| `posix_typed_mem_get_info` | sys/mman.h | TYM | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_TYPED_MEMORY_OBJECTS` is -1) |
| `posix_typed_mem_open` | sys/mman.h | TYM | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_TYPED_MEMORY_OBJECTS` is -1) |
| `pthread_atfork` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:689`) |
| `pthread_attr_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1118`) |
| `pthread_attr_getdetachstate` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1163`) |
| `pthread_attr_getguardsize` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1212`) |
| `pthread_attr_getinheritsched` | pthread.h | TPS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIORITY_SCHEDULING` is -1) |
| `pthread_attr_getschedparam` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1267`) |
| `pthread_attr_getschedpolicy` | pthread.h | TPS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIORITY_SCHEDULING` is -1) |
| `pthread_attr_getscope` | pthread.h | TPS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIORITY_SCHEDULING` is -1) |
| `pthread_attr_getstack` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1249`) |
| `pthread_attr_getstacksize` | pthread.h | TSS | supported | P | declared and defined |
| `pthread_attr_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1099`) |
| `pthread_attr_setdetachstate` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1129`) |
| `pthread_attr_setguardsize` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1195`) |
| `pthread_attr_setinheritsched` | pthread.h | TPS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIORITY_SCHEDULING` is -1) |
| `pthread_attr_setschedparam` | pthread.h | Base | partial | R | src/libc/pthread.c: a non-zero `sched_priority` fails with `ENOTSUP` |
| `pthread_attr_setschedpolicy` | pthread.h | TPS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIORITY_SCHEDULING` is -1) |
| `pthread_attr_setscope` | pthread.h | TPS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIORITY_SCHEDULING` is -1) |
| `pthread_attr_setstack` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1228`) |
| `pthread_attr_setstacksize` | pthread.h | TSS | supported | P | declared and defined |
| `pthread_barrier_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2352`) |
| `pthread_barrier_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2331`) |
| `pthread_barrier_wait` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2367`) |
| `pthread_barrierattr_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2443`) |
| `pthread_barrierattr_getpshared` | pthread.h | TSH | supported | H | `src/libc/pthread-pshared.c:100`: reads the stored `pshared` field; `EINVAL` (and nothing written) when the attribute object or the result pointer is null. Checked in a host test |
| `pthread_barrierattr_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2427`) |
| `pthread_barrierattr_setpshared` | pthread.h | TSH | supported | P | declared and defined |
| `pthread_cancel` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2737`); kernel call `thread_cancel` |
| `pthread_cleanup_pop` | pthread.h | Base | supported | P | defined as a macro in the header |
| `pthread_cleanup_push` | pthread.h | Base | supported | P | defined as a macro in the header |
| `pthread_cond_broadcast` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1920`) |
| `pthread_cond_clockwait` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1869`) |
| `pthread_cond_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1738`) |
| `pthread_cond_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1719`) |
| `pthread_cond_signal` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1892`) |
| `pthread_cond_timedwait` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1847`) |
| `pthread_cond_wait` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1830`) |
| `pthread_condattr_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1766`) |
| `pthread_condattr_getclock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1814`) |
| `pthread_condattr_getpshared` | pthread.h | TSH | supported | H | `src/libc/pthread-pshared.c:52`: reads the stored `pshared` field; `EINVAL` (and nothing written) when the attribute object or the result pointer is null. Checked in a host test |
| `pthread_condattr_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1749`) |
| `pthread_condattr_setclock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1797`) |
| `pthread_condattr_setpshared` | pthread.h | TSH | supported | R | src/libc/pthread.c: same as the mutex |
| `pthread_create` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:388`); kernel call `thread_create` |
| `pthread_detach` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:637`) |
| `pthread_equal` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:835`) |
| `pthread_exit` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:553`); kernel call `thread_exit` |
| `pthread_getcpuclockid` | pthread.h, time.h | TCT | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_CPUTIME` is -1) |
| `pthread_getschedparam` | pthread.h | TPS | supported | P | declared, defined in libc (`src/libc/pthread.c:1308`) |
| `pthread_getspecific` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2684`) |
| `pthread_join` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:586`); kernel call `thread_join` |
| `pthread_key_create` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2609`) |
| `pthread_key_delete` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2644`) |
| `pthread_kill` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2718`); kernel call `thread_kill` |
| `pthread_mutex_clocklock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1641`) |
| `pthread_mutex_consistent` | pthread.h | Base | partial | R | src/libc/pthread.c: always fails (`ENOTSUP`, or `EINVAL` for a non-robust mutex); robust mutexes are not provided |
| `pthread_mutex_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1405`) |
| `pthread_mutex_getprioceiling` | pthread.h | RPP | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_ROBUST_PRIO_PROTECT` is -1) |
| `pthread_mutex_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1381`) |
| `pthread_mutex_lock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1607`) |
| `pthread_mutex_setprioceiling` | pthread.h | RPP | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_ROBUST_PRIO_PROTECT` is -1) |
| `pthread_mutex_timedlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1677`) |
| `pthread_mutex_trylock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1561`) |
| `pthread_mutex_unlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1694`) |
| `pthread_mutexattr_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1442`) |
| `pthread_mutexattr_getprioceiling` | pthread.h | RPP | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_ROBUST_PRIO_PROTECT` is -1) |
| `pthread_mutexattr_getprotocol` | pthread.h | MC1 | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIO_INHERIT` and `_POSIX_THREAD_PRIO_PROTECT` are -1) |
| `pthread_mutexattr_getpshared` | pthread.h | TSH | supported | H | `src/libc/pthread-pshared.c:28`: reads the stored `pshared` field; `EINVAL` (and nothing written) when the attribute object or the result pointer is null. Checked in a host test |
| `pthread_mutexattr_getrobust` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1509`) |
| `pthread_mutexattr_gettype` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1453`) |
| `pthread_mutexattr_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1424`) |
| `pthread_mutexattr_setprioceiling` | pthread.h | RPP | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_ROBUST_PRIO_PROTECT` is -1) |
| `pthread_mutexattr_setprotocol` | pthread.h | MC1 | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIO_INHERIT` and `_POSIX_THREAD_PRIO_PROTECT` are -1) |
| `pthread_mutexattr_setpshared` | pthread.h | TSH | supported | R | src/libc/pthread.c: the flag selects shared futex words (`usync`) for the lock and its waiters |
| `pthread_mutexattr_setrobust` | pthread.h | Base | partial | R | src/libc/pthread.c: `PTHREAD_MUTEX_ROBUST` is rejected with `ENOTSUP`; robust mutexes are not provided |
| `pthread_mutexattr_settype` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1469`) |
| `pthread_once` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2562`) |
| `pthread_rwlock_clockrdlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2051`) |
| `pthread_rwlock_clockwrlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2178`) |
| `pthread_rwlock_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1965`) |
| `pthread_rwlock_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1947`) |
| `pthread_rwlock_rdlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2011`) |
| `pthread_rwlock_timedrdlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2094`) |
| `pthread_rwlock_timedwrlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2221`) |
| `pthread_rwlock_tryrdlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1982`) |
| `pthread_rwlock_trywrlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2111`) |
| `pthread_rwlock_unlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2238`) |
| `pthread_rwlock_wrlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2138`) |
| `pthread_rwlockattr_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2300`) |
| `pthread_rwlockattr_getpshared` | pthread.h | TSH | supported | H | `src/libc/pthread-pshared.c:76`: reads the stored `pshared` field; `EINVAL` (and nothing written) when the attribute object or the result pointer is null. Checked in a host test |
| `pthread_rwlockattr_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2284`) |
| `pthread_rwlockattr_setpshared` | pthread.h | TSH | supported | R | src/libc/pthread.c: same as the mutex |
| `pthread_self` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:817`) |
| `pthread_setcancelstate` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2763`) |
| `pthread_setcanceltype` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2793`) |
| `pthread_setschedparam` | pthread.h | TPS | partial | R | src/libc/pthread.c: `SCHED_FIFO` and `SCHED_RR` fail with `ENOTSUP`; only `SCHED_OTHER` with priority 0 is accepted |
| `pthread_setschedprio` | pthread.h | TPS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIORITY_SCHEDULING` is -1) |
| `pthread_setspecific` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2662`) |
| `pthread_sigmask` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2700`) |
| `pthread_spin_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2493`) |
| `pthread_spin_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2474`) |
| `pthread_spin_lock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2524`) |
| `pthread_spin_trylock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2504`) |
| `pthread_spin_unlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2545`) |
| `pthread_testcancel` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2826`); kernel call `thread_cancel` |
| `sched_get_priority_max` | sched.h | PS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_PRIORITY_SCHEDULING` is -1) |
| `sched_get_priority_min` | sched.h | PS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_PRIORITY_SCHEDULING` is -1) |
| `sched_getparam` | sched.h | PS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_PRIORITY_SCHEDULING` is -1) |
| `sched_getscheduler` | sched.h | PS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_PRIORITY_SCHEDULING` is -1) |
| `sched_rr_get_interval` | sched.h | PS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_PRIORITY_SCHEDULING` is -1) |
| `sched_setparam` | sched.h | PS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_PRIORITY_SCHEDULING` is -1) |
| `sched_setscheduler` | sched.h | PS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_PRIORITY_SCHEDULING` is -1) |
| `sched_yield` | sched.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3967`); kernel call `sched_yield` |
| `sem_clockwait` | semaphore.h | Base | supported | P | declared, defined in libc (`src/libc/semaphore.c:161`) |
| `sem_close` | semaphore.h | Base | supported | P | declared, defined in libc (`src/libc/semaphore.c:339`) |
| `sem_destroy` | semaphore.h | Base | supported | P | declared, defined in libc (`src/libc/semaphore.c:69`) |
| `sem_getvalue` | semaphore.h | Base | supported | P | declared, defined in libc (`src/libc/semaphore.c:222`) |
| `sem_init` | semaphore.h | Base | supported | P | declared, defined in libc (`src/libc/semaphore.c:43`) |
| `sem_open` | semaphore.h | Base | supported | P | declared, defined in libc (`src/libc/semaphore.c:242`) |
| `sem_post` | semaphore.h | Base | supported | P | declared, defined in libc (`src/libc/semaphore.c:187`) |
| `sem_timedwait` | semaphore.h | Base | supported | P | declared, defined in libc (`src/libc/semaphore.c:136`) |
| `sem_trywait` | semaphore.h | Base | supported | P | declared, defined in libc (`src/libc/semaphore.c:89`) |
| `sem_unlink` | semaphore.h | Base | supported | P | declared, defined in libc (`src/libc/semaphore.c:364`) |
| `sem_wait` | semaphore.h | Base | supported | P | declared, defined in libc (`src/libc/semaphore.c:120`) |
| `shm_open` | sys/mman.h | SHM | supported | H | `src/libc/shm.c:45`: the object is the regular file `/dev/shm/<name>`; the name must be a slash and one name part that is neither `.` nor `..` and is at most `NAME_MAX` bytes (a longer one is `ENAMETOOLONG`, any other violation `EINVAL`). The access mode must be `O_RDONLY` or `O_RDWR` (`O_WRONLY` is `EINVAL`), `O_RDONLY` with `O_TRUNC` is `EINVAL`, `O_CREAT`, `O_EXCL` and `O_TRUNC` are passed on and every other flag is dropped. The descriptor always has `FD_CLOEXEC` set, whether or not the caller passed `O_CLOEXEC`; a symbolic link and any file that is not a regular file are refused with `EINVAL`. Checked in a host test with a fake file system; not run on a target |
| `shm_unlink` | sys/mman.h | SHM | supported | H | `src/libc/shm.c:145`: removes `/dev/shm/<name>` after the same name check as `shm_open()` |
| `sigqueue` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:505`); kernel call `sigqueue`, which also takes a flag that gives the signal the code `SI_ASYNCIO` instead of `SI_QUEUE`; the C library uses it for asynchronous I/O, and the kernel accepts it only for a signal that a process sends to itself (any other process or an unknown flag fails with `EINVAL`) |
| `sigtimedwait` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:424`); kernel call `sigtimedwait` |
| `sigwait` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:478`) |
| `sigwaitinfo` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:461`) |
| `thrd_create` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3124`) |
| `thrd_current` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3160`) |
| `thrd_detach` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3176`) |
| `thrd_equal` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3192`) |
| `thrd_exit` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3209`) |
| `thrd_join` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3219`) |
| `thrd_sleep` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3243`) |
| `thrd_yield` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3259`) |
| `timer_create` | signal.h, time.h | Base | supported | P | declared, defined in libc (`src/libc/timer.c:145`); kernel call `timer_create` |
| `timer_delete` | time.h | Base | supported | P | declared, defined in libc (`src/libc/timer.c:262`); kernel call `timer_delete` |
| `timer_getoverrun` | time.h | Base | supported | P | declared, defined in libc (`src/libc/timer.c:417`); kernel call `timer_getoverrun` |
| `timer_gettime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/timer.c:372`); kernel call `timer_gettime` |
| `timer_settime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/timer.c:325`); kernel call `timer_settime` |
| `tss_create` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3269`) |
| `tss_delete` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3286`) |
| `tss_get` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3296`) |
| `tss_set` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3312`) |

Summary of the 185 functions: 4 missing, 27 n/a, 10 partial, 144 supported.

