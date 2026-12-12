POSIX.1-2024 system interfaces: the kernel
==========================================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

System interfaces that the kernel provides, or that need a kernel facility, including the functions that wrap one system call.
Source tree compared: the zedBSD tree at commit `a8a987eb1a`. Spec: XSH, the function index of Issue 8.

## How the rows were produced

Each function of the standard's index is looked up in the header it names (the header is preprocessed with GCC under `_XOPEN_SOURCE=800`, `-nostdinc`, `-I include/libc -I include`) and in the symbols of the C library, which was compiled from `src/libc` for x86_64 and read with `llvm-nm`. The libc source that defines the function and the kernel calls (`KERN_SYS_*`) its body uses are recorded. A function is placed in this document by what implements it: a function whose body calls the kernel directly is in [syscalls](syscalls.md), one that the standard groups with threads or realtime facilities is in [threads-realtime](threads-realtime.md), and the rest is in [libc](libc.md). A function that is not defined anywhere is placed by its header.

Depth is `P` (presence) unless a row says `R`: a row marked `R` was read against the reference page, and the gap is stated. The rows of the `XSI` option and of the option groups were judged in the later stages: a row with no read or measured result is depth `P` and its Evidence is the mechanical result; an `n/a` row belongs to an option that zedBSD reports as unsupported (see [options](options.md)).

| Function | Hdr | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- | --- |
| `FD_CLR` | sys/select.h | Base | supported | P | defined as a macro in the header |
| `FD_ISSET` | sys/select.h | Base | supported | P | defined as a macro in the header |
| `FD_SET` | sys/select.h | Base | supported | P | defined as a macro in the header |
| `FD_ZERO` | sys/select.h | Base | supported | P | defined as a macro in the header |
| `_Exit` | stdlib.h, unistd.h | Base | supported | P | declared, defined in libc |
| `_Fork` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4285`); kernel call `fork` |
| `_exit` | stdlib.h, unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:632`); kernel call `exit` |
| `abort` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:690`) |
| `accept` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:188`); kernel call `accept` |
| `accept4` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:207`); kernel call `accept` |
| `access` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4892`); kernel call `access` |
| `alarm` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3508`) |
| `bind` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:132`); kernel call `bind` |
| `chdir` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1227`); kernel call `chdir` |
| `chmod` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4929`); kernel call `chmod` |
| `chown` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4983`); kernel call `chown` |
| `clock_getres` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2401`); kernel call `clock_getres` |
| `clock_gettime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2383`); kernel call `clock_gettime` |
| `clock_nanosleep` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3408`) |
| `clock_settime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2419`); kernel call `clock_settime` |
| `close` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:707`); kernel call `close` |
| `connect` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:151`); kernel call `connect` |
| `creat` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1093`) |
| `dup` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:754`); kernel call `dup` |
| `dup2` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:770`); kernel call `dup2` |
| `dup3` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:787`); kernel call `dup3` |
| `execve` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4306`); kernel call `execve` |
| `faccessat` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4909`); kernel call `faccessat` |
| `fchdir` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1243`); kernel call `fchdir` |
| `fchmod` | sys/stat.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4946`); kernel call `fchmod` |
| `fchmodat` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4963`); kernel call `fchmodat` |
| `fchown` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5001`); kernel call `fchown` |
| `fchownat` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5037`); kernel call `fchownat` |
| `fcntl` | fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:805`); kernel call `fcntl` |
| `fdatasync` | unistd.h | SIO | supported | P | kernel call `fdatasync` |
| `fexecve` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4359`); kernel call `fexecve` |
| `fork` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4239`); kernel call `fork` |
| `fstat` | sys/stat.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1210`); kernel call `fstat` |
| `fstatat` | fcntl.h, sys/stat.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4872`); kernel call `fstatat` |
| `fstatvfs` | sys/statvfs.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2707`); kernel call `fstatvfs` |
| `fsync` | unistd.h | FSC | supported | P | kernel call `fsync` |
| `ftruncate` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2350`); kernel call `ftruncate` |
| `futimens` | sys/stat.h, fcntl.h, sys/time.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:5117`); kernel call `futimens` |
| `getcwd` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1259`); kernel call `getcwd` |
| `getegid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4650`); kernel call `getegid` |
| `getentropy` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5244`); kernel call `getentropy` |
| `geteuid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4599`); kernel call `geteuid` |
| `getgid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4615`); kernel call `getgid` |
| `getgroups` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4666`); kernel call `getgroups` |
| `getpeername` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:640`); kernel call `getpeername` |
| `getpgid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4499`); kernel call `getpgid` |
| `getpgrp` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4483`); kernel call `getpgrp` |
| `getpid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4435`); kernel call `getpid` |
| `getppid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4467`); kernel call `getppid` |
| `getpriority` | sys/resource.h | XSI | supported | R | src/kern/syscall.c: `PRIO_PROCESS`, `PRIO_PGRP`, `PRIO_USER`; lowest value of the selected processes |
| `getresgid` | unistd.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:4631`); kernel call `getresgid` |
| `getresuid` | unistd.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:4580`); kernel call `getresuid` |
| `getrlimit` | sys/resource.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3633`); kernel call `getrlimit` |
| `getrusage` | sys/resource.h | XSI | supported | R | src/kern/syscall.c: `RUSAGE_SELF` and `RUSAGE_CHILDREN`; fills `ru_utime` and `ru_stime` (the members the standard names) |
| `getsid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4548`); kernel call `getsid` |
| `getsockname` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:621`); kernel call `getsockname` |
| `getsockopt` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:680`); kernel call `getsockopt` |
| `getuid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4564`); kernel call `getuid` |
| `grantpt` | stdlib.h | XSI | supported | R | src/libc/termios.c: validates the descriptor with `TIOCGPTN` |
| `kill` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:244`); kernel call `kill` |
| `killpg` | signal.h | XSI | supported | R | src/libc/xsi-process.c: `kill(-pgrp)`; a group of 1 or less fails with `EINVAL` |
| `lchown` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5019`); kernel call `lchown` |
| `link` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2241`) |
| `linkat` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2220`); kernel call `linkat` |
| `listen` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:170`); kernel call `listen` |
| `lseek` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1192`); kernel call `lseek` |
| `lstat` | fcntl.h, sys/stat.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4854`); kernel call `lstat` |
| `mkdir` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1878`); kernel call `mkdir` |
| `mkdirat` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1895`); kernel call `mkdirat` |
| `mkfifo` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1933`) |
| `mkfifoat` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1914`); kernel call `mknodat` |
| `mknod` | sys/stat.h, fcntl.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:1970`) |
| `mknodat` | sys/stat.h, fcntl.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:1950`); kernel call `mknodat` |
| `mmap` | sys/mman.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1401`); kernel call `mmap` |
| `mprotect` | sys/mman.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1439`); kernel call `mprotect` |
| `msgctl` | sys/msg.h | XSI | partial | R | src/libc/sysv-ipc.c: `IPC_SET` is accepted and ignored; `IPC_STAT` fills the permission, times and counts from the queue |
| `msgget` | sys/msg.h | XSI | partial | R | src/libc/sysv-ipc.c: built on a POSIX message queue fixed at 16 messages of up to 248 bytes (`msgsnd` returns `EMSGSIZE` above that); the permission bits come from the queue object |
| `msgrcv` | sys/msg.h | XSI | partial | R | src/libc/sysv-ipc.c: drains and refills the queue to select by type (not atomic against a concurrent reader's order); polling every 10 ms; no `EIDRM` |
| `msgsnd` | sys/msg.h | XSI | partial | R | src/libc/sysv-ipc.c: waits by polling every 10 ms; the 248-byte limit of `msgget()`; a queue removed while a caller waits is not reported with `EIDRM` |
| `msync` | sys/mman.h | XSI | supported | R | src/kern/syscall.c: rounds to pages and calls `vmspace_sync` |
| `munmap` | sys/mman.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1422`); kernel call `munmap` |
| `nanosleep` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3222`); kernel call `nanosleep` |
| `nice` | unistd.h | XSI | supported | R | src/libc/posix.c and the kernel nice value: the value is clamped to -20..20 (the standard's range is -20..19) |
| `open` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:646`); kernel call `open` |
| `openat` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:676`); kernel call `openat` |
| `pause` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3575`) |
| `pipe` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:961`) |
| `pipe2` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:943`); kernel call `pipe2` |
| `poll` | poll.h | Base | supported | P | declared, defined in libc (`src/libc/poll.c:64`) |
| `posix_close` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:726`) |
| `posix_devctl` | devctl.h | DC | supported | R | src/libc/posix.c: checks the size against the command encoding and calls `ioctl` |
| `posix_fadvise` | fcntl.h | ADV | supported | R | src/libc/fallocate.c: validates the arguments and accepts the advice without effect (allowed) |
| `posix_fallocate` | fcntl.h | ADV | supported | R | src/libc/fallocate.c |
| `posix_getdents` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5801`); kernel call `getdents` |
| `posix_madvise` | sys/mman.h | ADV | supported | R | src/libc/posix.c: calls `madvise` and returns the error number |
| `posix_openpt` | stdlib.h | XSI | supported | R | src/libc/termios.c: opens `/dev/ptmx`; flags other than `O_RDWR`, `O_NOCTTY`, `O_CLOEXEC`, `O_NONBLOCK` fail with `EINVAL` |
| `posix_spawn` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:4163`) |
| `posix_spawnattr_getflags` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:4018`) |
| `posix_spawnattr_getpgroup` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:4056`) |
| `posix_spawnattr_getschedparam` | spawn.h, sched.h | SPN | n/a | P | not declared and not defined; needs the `PS` option (process scheduling), which is reported unsupported |
| `posix_spawnattr_getschedpolicy` | spawn.h, sched.h | SPN | n/a | P | needs `PS`, which is reported unsupported |
| `posix_spawnattr_getsigdefault` | signal.h, spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:4126`) |
| `posix_spawnattr_getsigmask` | signal.h, spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:4089`) |
| `posix_spawnattr_setflags` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:4034`) |
| `posix_spawnattr_setpgroup` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:4072`) |
| `posix_spawnattr_setschedparam` | spawn.h, sched.h | SPN | n/a | P | needs `PS`, which is reported unsupported |
| `posix_spawnattr_setschedpolicy` | spawn.h, sched.h | SPN | n/a | P | needs `PS`, which is reported unsupported |
| `posix_spawnattr_setsigdefault` | signal.h, spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:4142`) |
| `posix_spawnattr_setsigmask` | signal.h, spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:4105`) |
| `posix_spawnp` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:4184`) |
| `ppoll` | poll.h | Base | supported | P | declared, defined in libc (`src/libc/poll.c:32`); kernel call `ppoll` |
| `pread` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1015`); kernel call `pread` |
| `pselect` | sys/select.h | Base | supported | P | declared, defined in libc (`src/libc/poll.c:102`); kernel call `pselect` |
| `ptsname` | stdlib.h | XSI | supported | R | src/libc/termios.c: `/dev/pts/N`, per-thread buffer |
| `ptsname_r` | stdlib.h | XSI | supported | R | src/libc/termios.c: `ERANGE` when the buffer is too small |
| `pwrite` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1035`); kernel call `pwrite` |
| `raise` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:537`) |
| `read` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:977`); kernel call `read` |
| `readlink` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2314`) |
| `readlinkat` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2294`); kernel call `readlinkat` |
| `readv` | sys/uio.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:1055`); kernel call `readv` |
| `recv` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:293`) |
| `recvfrom` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:270`); kernel call `recvfrom` |
| `recvmsg` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:428`); kernel call `recvmsg` |
| `rmdir` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2153`); kernel call `rmdir` |
| `select` | sys/select.h | Base | supported | P | declared, defined in libc (`src/libc/poll.c:138`) |
| `semctl` | sys/sem.h | XSI | partial | R | src/libc/sysv-ipc.c: `GETALL` and `SETALL` transfer only the first semaphore; `GETPID` returns 0, `GETNCNT` and `GETZCNT` return 0; `IPC_SET` is ignored |
| `semget` | sys/sem.h | XSI | supported | R | src/libc/sysv-ipc.c: one POSIX named semaphore per member |
| `semop` | sys/sem.h | XSI | partial | R | src/libc/sysv-ipc.c: the operations are not atomic as a set (undone by a rollback on failure); `sem_op == 0` never waits (fails with `EAGAIN`); no `SEM_UNDO` and no `semadj` handling at exit or fork; no `EIDRM` |
| `send` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:251`) |
| `sendmsg` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:312`); kernel call `sendmsg` |
| `sendto` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:228`); kernel call `sendto` |
| `setegid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4732`); kernel call `setegid` |
| `seteuid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4700`); kernel call `seteuid` |
| `setgid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4716`); kernel call `setgid` |
| `setpgid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4515`); kernel call `setpgid` |
| `setpriority` | sys/resource.h | XSI | supported | R | src/kern/syscall.c: needs the owner or the superuser, only the superuser lowers the value; feeds the scheduler |
| `setregid` | unistd.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:4801`); kernel call `setregid` |
| `setresgid` | unistd.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:4818`); kernel call `setresgid` |
| `setresuid` | unistd.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:4783`); kernel call `setresuid` |
| `setreuid` | unistd.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:4766`); kernel call `setreuid` |
| `setrlimit` | sys/resource.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3664`); kernel call `setrlimit` |
| `setsid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4532`); kernel call `setsid` |
| `setsockopt` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:659`); kernel call `setsockopt` |
| `setuid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4684`); kernel call `setuid` |
| `shmat` | sys/shm.h | XSI | partial | R | src/libc/sysv-ipc.c: at most 64 attachments per process (`EMFILE`); the attach count is not kept |
| `shmctl` | sys/shm.h | XSI | partial | R | src/libc/sysv-ipc.c: `IPC_SET` ignored; `IPC_STAT` does not fill `shm_nattch`, `shm_cpid` or `shm_lpid`; `IPC_RMID` removes the name at once (the segment lives while mapped) |
| `shmdt` | sys/shm.h | XSI | supported | R | src/libc/sysv-ipc.c |
| `shmget` | sys/shm.h | XSI | supported | R | src/libc/sysv-ipc.c: one POSIX shared memory object per key; size checked against the existing segment |
| `shutdown` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:603`); kernel call `shutdown` |
| `sigaction` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:62`); kernel call `sigaction` |
| `sigaltstack` | signal.h | XSI | supported | R | src/kern/signal.c, thread.c: per thread; used for handlers installed with `SA_ONSTACK`; copied to the child of `fork()`, cleared by `exec`, disabled in a new thread (the XSI rules) |
| `sigpending` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:200`); kernel call `sigpending` |
| `sigprocmask` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:158`); kernel call `sigprocmask` |
| `sigsuspend` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:218`); kernel call `sigsuspend` |
| `sockatmark` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:89`) |
| `socket` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:70`); kernel call `socket` |
| `socketpair` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:112`); kernel call `socketpair` |
| `stat` | fcntl.h, sys/stat.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4836`); kernel call `stat` |
| `statvfs` | sys/statvfs.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2689`); kernel call `statvfs` |
| `symlink` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2277`) |
| `symlinkat` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2258`); kernel call `symlinkat` |
| `sync` | unistd.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:1166`); kernel call `sync` |
| `tcdrain` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:146`) |
| `tcflow` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:187`) |
| `tcflush` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:162`) |
| `tcgetattr` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:30`) |
| `tcgetpgrp` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:277`) |
| `tcgetsid` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:294`) |
| `tcsendbreak` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:328`) |
| `tcsetattr` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:80`) |
| `tcsetpgrp` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:311`) |
| `time` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:8366`) |
| `times` | sys/times.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:8324`); kernel call `times` |
| `truncate` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2332`); kernel call `truncate` |
| `umask` | sys/stat.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2367`); kernel call `umask` |
| `uname` | sys/utsname.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5581`) |
| `unlink` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2118`); kernel call `unlink` |
| `unlinkat` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2134`); kernel call `unlinkat` |
| `unlockpt` | stdlib.h | XSI | supported | R | src/libc/termios.c: `TIOCSPTLCK` |
| `utimensat` | sys/stat.h, fcntl.h, sys/time.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:5058`); kernel call `utimensat` |
| `utimes` | sys/stat.h, fcntl.h, sys/time.h | XSI | supported | R | src/libc/xsi-process.c: converts to `utimensat`; rejects `tv_usec` outside the range |
| `wait` | sys/wait.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3596`) |
| `waitid` | sys/wait.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3612`); kernel call `waitid` |
| `waitpid` | sys/wait.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3260`); kernel call `waitpid` |
| `write` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:996`); kernel call `write` |
| `writev` | sys/uio.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:1074`); kernel call `writev` |

Summary of the 192 functions: 4 n/a, 8 partial, 180 supported.

## Kernel system calls

The kernel dispatches the calls of [syscall.h](../../include/uapi/syscall.h) in [syscall.c](../../src/kern/syscall.c); every number in the enumeration has a handler, and an unknown number returns `ENOSYS`. The table shows which C library functions that the standard names call each system call directly. A call that no listed function uses is called only through a helper inside the C library or is specific to zedBSD.

| System call | Called directly by (standard functions) |
| --- | --- |
| `accept` | `accept`, `accept4` |
| `access` | `access` |
| `atomic` | - |
| `bind` | `bind` |
| `brk` | - |
| `chdir` | `chdir` |
| `chmod` | `chmod` |
| `chown` | `chown` |
| `chroot` | - |
| `clock_getres` | `clock_getres` |
| `clock_gettime` | `clock_gettime` |
| `clock_settime` | `clock_settime` |
| `close` | `close` |
| `connect` | `connect` |
| `dup` | `dup` |
| `dup2` | `dup2` |
| `dup3` | `dup3` |
| `execve` | `execve` |
| `exit` | `_exit` |
| `faccessat` | `faccessat` |
| `fchdir` | `fchdir` |
| `fchmod` | `fchmod` |
| `fchmodat` | `fchmodat` |
| `fchown` | `fchown` |
| `fchownat` | `fchownat` |
| `fcntl` | `fcntl` |
| `fdatasync` | `fdatasync` |
| `fexecve` | `fexecve` |
| `fgetxattr` | - |
| `flistxattr` | - |
| `flock` | - |
| `fork` | `_Fork`, `fork` |
| `fremovexattr` | - |
| `fsetxattr` | - |
| `fstat` | `fstat` |
| `fstatat` | `fstatat` |
| `fstatvfs` | `fstatvfs` |
| `fsync` | `fsync` |
| `ftruncate` | `ftruncate` |
| `futimens` | `futimens` |
| `getcwd` | `getcwd` |
| `getdents` | `posix_getdents`, `readdir` |
| `getegid` | `getegid` |
| `getentropy` | `getentropy` |
| `geteuid` | `geteuid` |
| `getgid` | `getgid` |
| `getgroups` | `getgroups` |
| `getitimer` | - |
| `getpeername` | `getpeername` |
| `getpgid` | `getpgid` |
| `getpgrp` | `getpgrp` |
| `getpid` | `getpid` |
| `getppid` | `getppid` |
| `getpriority` | `getpriority` |
| `getresgid` | `getresgid` |
| `getresuid` | `getresuid` |
| `getrlimit` | `getrlimit` |
| `getrusage` | `getrusage` |
| `getsid` | `getsid` |
| `getsockname` | `getsockname` |
| `getsockopt` | `getsockopt` |
| `getuid` | `getuid` |
| `getxattr` | - |
| `ioctl` | `posix_devctl` |
| `kill` | `kill` |
| `lchown` | `lchown` |
| `lgetxattr` | - |
| `linkat` | `linkat` |
| `listen` | `listen` |
| `listxattr` | - |
| `llistxattr` | - |
| `lremovexattr` | - |
| `lseek` | `lseek` |
| `lsetxattr` | - |
| `lstat` | `lstat` |
| `mincore` | - |
| `mkdir` | `mkdir` |
| `mkdirat` | `mkdirat` |
| `mknodat` | `mkfifoat`, `mknodat` |
| `mlock` | `mlock` |
| `mmap` | `mmap` |
| `mount` | - |
| `mprotect` | `mprotect` |
| `msync` | `msync` |
| `munlock` | `munlock` |
| `munmap` | `munmap` |
| `nanosleep` | `nanosleep` |
| `open` | `open` |
| `openat` | `openat` |
| `pipe` | - |
| `pipe2` | `pipe2` |
| `ppoll` | `ppoll` |
| `pread` | `pread` |
| `pselect` | `pselect` |
| `ptrace` | - |
| `pwrite` | `pwrite` |
| `quotactl` | - |
| `read` | `read` |
| `readlinkat` | `readlinkat` |
| `readv` | `readv` |
| `recvfrom` | `recvfrom` |
| `recvmsg` | `recvmsg` |
| `removexattr` | - |
| `rename` | `rename` |
| `renameat` | `renameat` |
| `renameat2` | - |
| `riscv_flush_icache` | - |
| `rmdir` | `rmdir` |
| `sandbox_spawn` | - |
| `sched_yield` | `sched_yield` |
| `sendmsg` | `sendmsg` |
| `sendto` | `sendto` |
| `setegid` | `setegid` |
| `seteuid` | `seteuid` |
| `setgid` | `setgid` |
| `setgroups` | - |
| `setitimer` | - |
| `setpgid` | `setpgid` |
| `setpriority` | `setpriority` |
| `setproctitle` | - |
| `setregid` | `setregid` |
| `setresgid` | `setresgid` |
| `setresuid` | `setresuid` |
| `setreuid` | `setreuid` |
| `setrlimit` | `setrlimit` |
| `setsid` | `setsid` |
| `setsockopt` | `setsockopt` |
| `setuid` | `setuid` |
| `setxattr` | - |
| `shutdown` | `shutdown` |
| `sigaction` | `sigaction` |
| `sigaltstack` | `sigaltstack` |
| `sigpending` | `sigpending` |
| `sigprocmask` | `sigprocmask` |
| `sigqueue` | `sigqueue` |
| `sigreturn` | - |
| `sigsuspend` | `sigsuspend` |
| `sigtimedwait` | `sigtimedwait` |
| `snapshotctl` | - |
| `socket` | `socket` |
| `socketpair` | `socketpair` |
| `stat` | `stat` |
| `statvfs` | `statvfs` |
| `symlinkat` | `symlinkat` |
| `sync` | `sync` |
| `sysctl` | - |
| `thread_cancel` | `pthread_cancel`, `pthread_testcancel` |
| `thread_create` | `pthread_create` |
| `thread_detach` | - |
| `thread_exit` | `pthread_exit` |
| `thread_join` | `pthread_join` |
| `thread_kill` | `pthread_kill` |
| `thread_self` | - |
| `timer_create` | `timer_create` |
| `timer_delete` | `timer_delete` |
| `timer_getoverrun` | `timer_getoverrun` |
| `timer_gettime` | `timer_gettime` |
| `timer_settime` | `timer_settime` |
| `times` | `clock`, `times` |
| `truncate` | `truncate` |
| `umask` | `umask` |
| `unlink` | `unlink` |
| `unlinkat` | `unlinkat` |
| `unmount` | - |
| `usync` | - |
| `utimensat` | `utimensat` |
| `vfork` | - |
| `wait4` | - |
| `waitid` | `waitid` |
| `waitpid` | `waitpid` |
| `write` | `write` |
| `writev` | `writev` |

