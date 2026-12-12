POSIX.1-2024 threads and realtime
=================================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

Threads, mutexes, condition variables, barriers, spin locks, thread-local storage, semaphores, message queues, timers, asynchronous I/O, shared memory objects, memory locking, scheduling and realtime signals.
Source tree compared: the zedBSD tree at commit `a8a987eb1a`. Spec: XSH, the function index of Issue 8.

## How the rows were produced

Each function of the standard's index is looked up in the header it names (the header is preprocessed with GCC under `_XOPEN_SOURCE=800`, `-nostdinc`, `-I include/libc -I include`) and in the symbols of the C library, which was compiled from `src/libc` for x86_64 and read with `llvm-nm`. The libc source that defines the function and the kernel calls (`KERN_SYS_*`) its body uses are recorded. A function is placed in this document by what implements it: a function whose body calls the kernel directly is in [syscalls](syscalls.md), one that the standard groups with threads or realtime facilities is in [threads-realtime](threads-realtime.md), and the rest is in [libc](libc.md). A function that is not defined anywhere is placed by its header.

Depth is `P` (presence) unless a row says `R`: a row marked `R` was read against the reference page, and the gap is stated. The rows of the `XSI` option and of the option groups were judged in the later stages: a row with no read or measured result is depth `P` and its Evidence is the mechanical result; an `n/a` row belongs to an option that zedBSD reports as unsupported (see [options](options.md)).

| Function | Hdr | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- | --- |
| `aio_cancel` | aio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2511`) |
| `aio_error` | aio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2469`) |
| `aio_fsync` | aio.h | FSC | partial | R | src/libc/posix.c: synchronous; `SIGEV_THREAD` notification ignored; see `aio_read()` |
| `aio_read` | aio.h | Base | partial | R | src/libc/posix.c: the request completes synchronously inside the call (POSIX allows it); only `SIGEV_SIGNAL` notification is delivered, `SIGEV_THREAD` is ignored; `aio_reqprio` must be 0; `_POSIX_ASYNCHRONOUS_IO` is reported as -1 although the interface is provided |
| `aio_return` | aio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2482`) |
| `aio_suspend` | aio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2531`) |
| `aio_write` | aio.h | Base | partial | R | same as `aio_read()` |
| `call_once` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2909`) |
| `clock_getcpuclockid` | time.h | CPT | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_CPUTIME` is -1) |
| `cnd_broadcast` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2920`) |
| `cnd_destroy` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2936`) |
| `cnd_init` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2946`) |
| `cnd_signal` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2962`) |
| `cnd_timedwait` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2978`) |
| `cnd_wait` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2996`) |
| `lio_listio` | aio.h | Base | partial | R | src/libc/posix.c: synchronous; `SIGEV_THREAD` notification ignored; see `aio_read()` |
| `mlock` | sys/mman.h | MLR | supported | R | src/kern/vm/vmspace-unmap.c pins the pages; but `_POSIX_MEMLOCK_RANGE` is -1, so the option is implemented and not advertised |
| `mlockall` | sys/mman.h | ML | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_MEMLOCK` is -1) |
| `mq_close` | mqueue.h | MSG | supported | R | src/libc/mqueue.c |
| `mq_getattr` | mqueue.h | MSG | supported | R | src/libc/mqueue.c |
| `mq_notify` | mqueue.h | MSG | partial | R | src/libc/mqueue.c: `SIGEV_NONE` and `SIGEV_SIGNAL` only; `SIGEV_THREAD` fails with `ENOTSUP` (timers do support `SIGEV_THREAD`) |
| `mq_open` | mqueue.h | MSG | partial | R | src/libc/mqueue.c: the queue holds at most 16 messages of 256 bytes and a process 16 open descriptors; a larger `mq_maxmsg` or `mq_msgsize` fails with `EINVAL` |
| `mq_receive` | mqueue.h | MSG | supported | R | src/libc/mqueue.c |
| `mq_send` | mqueue.h | MSG | supported | R | src/libc/mqueue.c: priority order, `O_NONBLOCK` |
| `mq_setattr` | mqueue.h | MSG | supported | R | src/libc/mqueue.c |
| `mq_timedreceive` | mqueue.h | MSG | supported | R | src/libc/mqueue.c |
| `mq_timedsend` | mqueue.h | MSG | supported | R | src/libc/mqueue.c |
| `mq_unlink` | mqueue.h | MSG | supported | R | src/libc/mqueue.c |
| `mtx_destroy` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3013`) |
| `mtx_init` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3023`) |
| `mtx_lock` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3058`) |
| `mtx_timedlock` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3074`) |
| `mtx_trylock` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3091`) |
| `mtx_unlock` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3107`) |
| `munlock` | sys/mman.h | MLR | supported | R | src/kern/vm/vmspace-unmap.c; see `mlock()` |
| `munlockall` | sys/mman.h | ML | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_MEMLOCK` is -1) |
| `posix_mem_offset` | sys/mman.h | TYM | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_TYPED_MEMORY_OBJECTS` is -1) |
| `posix_typed_mem_get_info` | sys/mman.h | TYM | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_TYPED_MEMORY_OBJECTS` is -1) |
| `posix_typed_mem_open` | sys/mman.h | TYM | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_TYPED_MEMORY_OBJECTS` is -1) |
| `pthread_atfork` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:688`) |
| `pthread_attr_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1117`) |
| `pthread_attr_getdetachstate` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1162`) |
| `pthread_attr_getguardsize` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1211`) |
| `pthread_attr_getinheritsched` | pthread.h | TPS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIORITY_SCHEDULING` is -1) |
| `pthread_attr_getschedparam` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1266`) |
| `pthread_attr_getschedpolicy` | pthread.h | TPS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIORITY_SCHEDULING` is -1) |
| `pthread_attr_getscope` | pthread.h | TPS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIORITY_SCHEDULING` is -1) |
| `pthread_attr_getstack` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1248`) |
| `pthread_attr_getstacksize` | pthread.h | TSS | supported | P | declared and defined |
| `pthread_attr_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1098`) |
| `pthread_attr_setdetachstate` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1128`) |
| `pthread_attr_setguardsize` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1194`) |
| `pthread_attr_setinheritsched` | pthread.h | TPS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIORITY_SCHEDULING` is -1) |
| `pthread_attr_setschedparam` | pthread.h | Base | partial | R | src/libc/pthread.c: a non-zero `sched_priority` fails with `ENOTSUP` |
| `pthread_attr_setschedpolicy` | pthread.h | TPS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIORITY_SCHEDULING` is -1) |
| `pthread_attr_setscope` | pthread.h | TPS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIORITY_SCHEDULING` is -1) |
| `pthread_attr_setstack` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1227`) |
| `pthread_attr_setstacksize` | pthread.h | TSS | supported | P | declared and defined |
| `pthread_barrier_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2351`) |
| `pthread_barrier_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2330`) |
| `pthread_barrier_wait` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2366`) |
| `pthread_barrierattr_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2442`) |
| `pthread_barrierattr_getpshared` | pthread.h | TSH | missing | P | not declared and not defined |
| `pthread_barrierattr_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2426`) |
| `pthread_barrierattr_setpshared` | pthread.h | TSH | supported | P | declared and defined |
| `pthread_cancel` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2736`); kernel call `thread_cancel` |
| `pthread_cleanup_pop` | pthread.h | Base | supported | P | defined as a macro in the header |
| `pthread_cleanup_push` | pthread.h | Base | supported | P | defined as a macro in the header |
| `pthread_cond_broadcast` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1919`) |
| `pthread_cond_clockwait` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1868`) |
| `pthread_cond_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1737`) |
| `pthread_cond_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1718`) |
| `pthread_cond_signal` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1891`) |
| `pthread_cond_timedwait` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1846`) |
| `pthread_cond_wait` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1829`) |
| `pthread_condattr_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1765`) |
| `pthread_condattr_getclock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1813`) |
| `pthread_condattr_getpshared` | pthread.h | TSH | missing | P | not declared and not defined |
| `pthread_condattr_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1748`) |
| `pthread_condattr_setclock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1796`) |
| `pthread_condattr_setpshared` | pthread.h | TSH | supported | R | src/libc/pthread.c: same as the mutex |
| `pthread_create` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:387`); kernel call `thread_create` |
| `pthread_detach` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:636`) |
| `pthread_equal` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:834`) |
| `pthread_exit` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:552`); kernel call `thread_exit` |
| `pthread_getcpuclockid` | pthread.h, time.h | TCT | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_CPUTIME` is -1) |
| `pthread_getschedparam` | pthread.h | TPS | supported | P | declared, defined in libc (`src/libc/pthread.c:1307`) |
| `pthread_getspecific` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2683`) |
| `pthread_join` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:585`); kernel call `thread_join` |
| `pthread_key_create` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2608`) |
| `pthread_key_delete` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2643`) |
| `pthread_kill` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2717`); kernel call `thread_kill` |
| `pthread_mutex_clocklock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1640`) |
| `pthread_mutex_consistent` | pthread.h | Base | partial | R | src/libc/pthread.c: always fails (`ENOTSUP`, or `EINVAL` for a non-robust mutex); robust mutexes are not provided |
| `pthread_mutex_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1404`) |
| `pthread_mutex_getprioceiling` | pthread.h | RPP | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_ROBUST_PRIO_PROTECT` is -1) |
| `pthread_mutex_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1380`) |
| `pthread_mutex_lock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1606`) |
| `pthread_mutex_setprioceiling` | pthread.h | RPP | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_ROBUST_PRIO_PROTECT` is -1) |
| `pthread_mutex_timedlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1676`) |
| `pthread_mutex_trylock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1560`) |
| `pthread_mutex_unlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1693`) |
| `pthread_mutexattr_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1441`) |
| `pthread_mutexattr_getprioceiling` | pthread.h | RPP | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_ROBUST_PRIO_PROTECT` is -1) |
| `pthread_mutexattr_getprotocol` | pthread.h | MC1 | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIO_INHERIT` and `_POSIX_THREAD_PRIO_PROTECT` are -1) |
| `pthread_mutexattr_getpshared` | pthread.h | TSH | missing | P | not declared and not defined |
| `pthread_mutexattr_getrobust` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1508`) |
| `pthread_mutexattr_gettype` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1452`) |
| `pthread_mutexattr_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1423`) |
| `pthread_mutexattr_setprioceiling` | pthread.h | RPP | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_ROBUST_PRIO_PROTECT` is -1) |
| `pthread_mutexattr_setprotocol` | pthread.h | MC1 | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIO_INHERIT` and `_POSIX_THREAD_PRIO_PROTECT` are -1) |
| `pthread_mutexattr_setpshared` | pthread.h | TSH | supported | R | src/libc/pthread.c: the flag selects shared futex words (`usync`) for the lock and its waiters |
| `pthread_mutexattr_setrobust` | pthread.h | Base | partial | R | src/libc/pthread.c: `PTHREAD_MUTEX_ROBUST` is rejected with `ENOTSUP`; robust mutexes are not provided |
| `pthread_mutexattr_settype` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1468`) |
| `pthread_once` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2561`) |
| `pthread_rwlock_clockrdlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2050`) |
| `pthread_rwlock_clockwrlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2177`) |
| `pthread_rwlock_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1964`) |
| `pthread_rwlock_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1946`) |
| `pthread_rwlock_rdlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2010`) |
| `pthread_rwlock_timedrdlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2093`) |
| `pthread_rwlock_timedwrlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2220`) |
| `pthread_rwlock_tryrdlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:1981`) |
| `pthread_rwlock_trywrlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2110`) |
| `pthread_rwlock_unlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2237`) |
| `pthread_rwlock_wrlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2137`) |
| `pthread_rwlockattr_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2299`) |
| `pthread_rwlockattr_getpshared` | pthread.h | TSH | missing | P | not declared and not defined |
| `pthread_rwlockattr_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2283`) |
| `pthread_rwlockattr_setpshared` | pthread.h | TSH | supported | R | src/libc/pthread.c: same as the mutex |
| `pthread_self` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:816`) |
| `pthread_setcancelstate` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2762`) |
| `pthread_setcanceltype` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2792`) |
| `pthread_setschedparam` | pthread.h | TPS | partial | R | src/libc/pthread.c: `SCHED_FIFO` and `SCHED_RR` fail with `ENOTSUP`; only `SCHED_OTHER` with priority 0 is accepted |
| `pthread_setschedprio` | pthread.h | TPS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_THREAD_PRIORITY_SCHEDULING` is -1) |
| `pthread_setspecific` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2661`) |
| `pthread_sigmask` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2699`) |
| `pthread_spin_destroy` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2492`) |
| `pthread_spin_init` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2473`) |
| `pthread_spin_lock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2523`) |
| `pthread_spin_trylock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2503`) |
| `pthread_spin_unlock` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2544`) |
| `pthread_testcancel` | pthread.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:2825`); kernel call `thread_cancel` |
| `sched_get_priority_max` | sched.h | PS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_PRIORITY_SCHEDULING` is -1) |
| `sched_get_priority_min` | sched.h | PS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_PRIORITY_SCHEDULING` is -1) |
| `sched_getparam` | sched.h | PS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_PRIORITY_SCHEDULING` is -1) |
| `sched_getscheduler` | sched.h | PS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_PRIORITY_SCHEDULING` is -1) |
| `sched_rr_get_interval` | sched.h | PS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_PRIORITY_SCHEDULING` is -1) |
| `sched_setparam` | sched.h | PS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_PRIORITY_SCHEDULING` is -1) |
| `sched_setscheduler` | sched.h | PS | n/a | P | not declared and not defined; the option is reported unsupported (`_POSIX_PRIORITY_SCHEDULING` is -1) |
| `sched_yield` | sched.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4451`); kernel call `sched_yield` |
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
| `shm_open` | sys/mman.h | SHM | supported | R | src/libc/shm.c: objects shared between processes; `shm_unlink` removes the name |
| `shm_unlink` | sys/mman.h | SHM | supported | R | src/libc/shm.c |
| `sigqueue` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:505`); kernel call `sigqueue` |
| `sigtimedwait` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:424`); kernel call `sigtimedwait` |
| `sigwait` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:478`) |
| `sigwaitinfo` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:461`) |
| `thrd_create` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3123`) |
| `thrd_current` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3159`) |
| `thrd_detach` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3175`) |
| `thrd_equal` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3191`) |
| `thrd_exit` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3208`) |
| `thrd_join` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3218`) |
| `thrd_sleep` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3242`) |
| `thrd_yield` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3258`) |
| `timer_create` | signal.h, time.h | Base | supported | P | declared, defined in libc (`src/libc/timer.c:145`); kernel call `timer_create` |
| `timer_delete` | time.h | Base | supported | P | declared, defined in libc (`src/libc/timer.c:262`); kernel call `timer_delete` |
| `timer_getoverrun` | time.h | Base | supported | P | declared, defined in libc (`src/libc/timer.c:417`); kernel call `timer_getoverrun` |
| `timer_gettime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/timer.c:372`); kernel call `timer_gettime` |
| `timer_settime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/timer.c:325`); kernel call `timer_settime` |
| `tss_create` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3268`) |
| `tss_delete` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3285`) |
| `tss_get` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3295`) |
| `tss_set` | threads.h | Base | supported | P | declared, defined in libc (`src/libc/pthread.c:3311`) |

Summary of the 185 functions: 4 missing, 27 n/a, 10 partial, 144 supported.

