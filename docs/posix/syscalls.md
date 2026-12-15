POSIX.1-2024 system interfaces: the kernel
==========================================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

System interfaces that the kernel provides, or that need a kernel facility, including the functions that wrap one system call.
Source tree compared: the zedBSD tree at commit `a8a987eb1a` (rows read again since: see [Revisions after the survey](README.md#revisions-after-the-survey)). Spec: XSH, the function index of Issue 8.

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
| `_Fork` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3594`); kernel call `fork` |
| `_exit` | stdlib.h, unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:402`); kernel call `exit` |
| `abort` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:731`) |
| `accept` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:188`); kernel call `accept` |
| `accept4` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:207`); kernel call `accept` |
| `access` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4201`); kernel call `access` |
| `alarm` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2817`) |
| `bind` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:132`); kernel call `bind` |
| `chdir` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:997`); kernel call `chdir` |
| `chmod` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4238`); kernel call `chmod` |
| `chown` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4292`); kernel call `chown` |
| `clock_getres` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1925`); kernel call `clock_getres` |
| `clock_gettime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1907`); kernel call `clock_gettime` |
| `clock_nanosleep` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2717`) |
| `clock_settime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1943`); kernel call `clock_settime` |
| `close` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:477`); kernel call `close` |
| `connect` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:151`); kernel call `connect` |
| `creat` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:863`) |
| `dup` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:524`); kernel call `dup` |
| `dup2` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:540`); kernel call `dup2` |
| `dup3` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:557`); kernel call `dup3` |
| `execve` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3615`); kernel call `execve`; the argument and environment strings and their pointer tables together take at most `ARG_MAX` (262144) bytes, more fails with `E2BIG` |
| `faccessat` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4218`); kernel call `faccessat` |
| `fchdir` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1013`); kernel call `fchdir` |
| `fchmod` | sys/stat.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4255`); kernel call `fchmod` |
| `fchmodat` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4272`); kernel call `fchmodat` |
| `fchown` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4310`); kernel call `fchown` |
| `fchownat` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4346`); kernel call `fchownat` |
| `fcntl` | fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:575`); kernel call `fcntl` |
| `fdatasync` | unistd.h | SIO | supported | P | kernel call `fdatasync` |
| `fexecve` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3668`); kernel call `fexecve` |
| `fork` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3548`); kernel call `fork` |
| `fstat` | sys/stat.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:980`); kernel call `fstat` |
| `fstatat` | fcntl.h, sys/stat.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4181`); kernel call `fstatat` |
| `fstatvfs` | sys/statvfs.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2016`); kernel call `fstatvfs` |
| `fsync` | unistd.h | FSC | supported | P | kernel call `fsync` |
| `ftruncate` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1874`); kernel call `ftruncate` |
| `futimens` | sys/stat.h, fcntl.h, sys/time.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:4426`); kernel call `futimens` |
| `getcwd` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1029`); kernel call `getcwd` |
| `getegid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3959`); kernel call `getegid` |
| `getentropy` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4517`); kernel call `getentropy` |
| `geteuid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3908`); kernel call `geteuid` |
| `getgid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3924`); kernel call `getgid` |
| `getgroups` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3975`); kernel call `getgroups` |
| `getpeername` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:640`); kernel call `getpeername` |
| `getpgid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3808`); kernel call `getpgid` |
| `getpgrp` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3792`); kernel call `getpgrp` |
| `getpid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3744`); kernel call `getpid` |
| `getppid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3776`); kernel call `getppid` |
| `getpriority` | sys/resource.h | XSI | supported | R | src/kern/syscall.c: `PRIO_PROCESS`, `PRIO_PGRP`, `PRIO_USER`; lowest value of the selected processes |
| `getresgid` | unistd.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:3940`); kernel call `getresgid` |
| `getresuid` | unistd.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:3889`); kernel call `getresuid` |
| `getrlimit` | sys/resource.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2942`); kernel call `getrlimit` |
| `getrusage` | sys/resource.h | XSI | supported | R | src/kern/syscall.c: `RUSAGE_SELF` and `RUSAGE_CHILDREN`; fills `ru_utime` and `ru_stime` (the members the standard names) |
| `getsid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3857`); kernel call `getsid` |
| `getsockname` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:621`); kernel call `getsockname` |
| `getsockopt` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:680`); kernel call `getsockopt` |
| `getuid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3873`); kernel call `getuid` |
| `grantpt` | stdlib.h | XSI | supported | R | src/libc/termios.c: validates the descriptor with `TIOCGPTN` |
| `kill` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:285`); kernel call `kill` |
| `killpg` | signal.h | XSI | supported | R | src/libc/xsi-process.c: `kill(-pgrp)`; a group of 1 or less fails with `EINVAL` |
| `lchown` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4328`); kernel call `lchown` |
| `link` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1765`) |
| `linkat` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1744`); kernel call `linkat` |
| `listen` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:170`); kernel call `listen` |
| `lseek` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:962`); kernel call `lseek` |
| `lstat` | fcntl.h, sys/stat.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4163`); kernel call `lstat` |
| `mkdir` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1402`); kernel call `mkdir` |
| `mkdirat` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1419`); kernel call `mkdirat` |
| `mkfifo` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1457`) |
| `mkfifoat` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1438`); kernel call `mknodat` |
| `mknod` | sys/stat.h, fcntl.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:1494`) |
| `mknodat` | sys/stat.h, fcntl.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:1474`); kernel call `mknodat` |
| `mmap` | sys/mman.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1171`); kernel call `mmap` |
| `mprotect` | sys/mman.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1209`); kernel call `mprotect` |
| `msgctl` | sys/msg.h | XSI | supported | R | src/kern/ipc/sysv-msg.c, called through `src/libc/sysv-ipc.c`: `IPC_STAT`, `IPC_SET` and `IPC_RMID`; `IPC_SET` takes the owner, the group, the permission bits and `msg_qbytes`, and only the superuser may raise `msg_qbytes` (`EPERM` otherwise; the value must be 1 to 1 MiB); a caller who is neither owner, creator nor superuser gets `EPERM` for `IPC_SET` and `IPC_RMID` and `EACCES` for `IPC_STAT` without read permission |
| `msgget` | sys/msg.h | XSI | supported | R | src/kern/ipc/sysv-msg.c, called through `src/libc/sysv-ipc.c`: the queue is a kernel object (not a POSIX queue); a new queue holds at most 16384 bytes (`msg_qbytes`); 128 queues exist at once (`ENOSPC` after that); `EEXIST`, `ENOENT` and `EACCES` as the reference page says |
| `msgrcv` | sys/msg.h | XSI | supported | R | src/kern/ipc/sysv-msg.c: the selection by type (0, positive, negative, `MSG_EXCEPT`) is one function, `ipc_logic_msg_step` in src/kern/ipc/sysv-msg-logic.c, and the message is taken under the table's lock, so two readers never take the same one; waits on a kernel wait queue (no polling); `E2BIG` without `MSG_NOERROR` leaves the message queued; `ENOMSG` with `IPC_NOWAIT`; `EIDRM` when the queue is removed during the wait; a cancellation point |
| `msgsnd` | sys/msg.h | XSI | supported | R | src/kern/ipc/sysv-msg.c: a message type below 1 or a text over 8192 bytes fails with `EINVAL`, as does a text larger than the queue's `msg_qbytes`; a send that does not fit in the queue (16384 bytes by default) or in the system (1 MiB and 8192 messages in all queues) waits, or fails with `EAGAIN` with `IPC_NOWAIT`; `EIDRM` when the queue is removed during the wait; a cancellation point |
| `msync` | sys/mman.h | XSI | supported | R | src/kern/syscall.c: rounds to pages and calls `vmspace_sync` |
| `munmap` | sys/mman.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1192`); kernel call `munmap` |
| `nanosleep` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2531`); kernel call `nanosleep` |
| `nice` | unistd.h | XSI | supported | R | src/libc/posix.c and the kernel nice value: the value is clamped to -20..20 (the standard's range is -20..19) |
| `open` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:416`); kernel call `open` |
| `openat` | sys/stat.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:446`); kernel call `openat` |
| `pause` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2884`) |
| `pipe` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:731`) |
| `pipe2` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:713`); kernel call `pipe2` |
| `poll` | poll.h | Base | supported | P | declared, defined in libc (`src/libc/poll.c:64`) |
| `posix_close` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:496`) |
| `posix_devctl` | devctl.h | DC | supported | R | src/libc/posix.c: checks the size against the command encoding and calls `ioctl` |
| `posix_fadvise` | fcntl.h | ADV | supported | R | src/libc/fallocate.c: validates the arguments and accepts the advice without effect (allowed) |
| `posix_fallocate` | fcntl.h | ADV | supported | R | src/libc/fallocate.c |
| `posix_getdents` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5074`); kernel call `getdents` |
| `posix_madvise` | sys/mman.h | ADV | supported | R | src/libc/posix.c: calls `madvise` and returns the error number |
| `posix_openpt` | stdlib.h | XSI | supported | R | src/libc/termios.c: opens `/dev/ptmx`; flags other than `O_RDWR`, `O_NOCTTY`, `O_CLOEXEC`, `O_NONBLOCK` fail with `EINVAL` |
| `posix_spawn` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3472`) |
| `posix_spawnattr_getflags` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3327`) |
| `posix_spawnattr_getpgroup` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3365`) |
| `posix_spawnattr_getschedparam` | spawn.h, sched.h | SPN | n/a | P | not declared and not defined; needs the `PS` option (process scheduling), which is reported unsupported |
| `posix_spawnattr_getschedpolicy` | spawn.h, sched.h | SPN | n/a | P | needs `PS`, which is reported unsupported |
| `posix_spawnattr_getsigdefault` | signal.h, spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3435`) |
| `posix_spawnattr_getsigmask` | signal.h, spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3398`) |
| `posix_spawnattr_setflags` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3343`) |
| `posix_spawnattr_setpgroup` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3381`) |
| `posix_spawnattr_setschedparam` | spawn.h, sched.h | SPN | n/a | P | needs `PS`, which is reported unsupported |
| `posix_spawnattr_setschedpolicy` | spawn.h, sched.h | SPN | n/a | P | needs `PS`, which is reported unsupported |
| `posix_spawnattr_setsigdefault` | signal.h, spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3451`) |
| `posix_spawnattr_setsigmask` | signal.h, spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3414`) |
| `posix_spawnp` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3493`) |
| `ppoll` | poll.h | Base | supported | P | declared, defined in libc (`src/libc/poll.c:32`); kernel call `ppoll` |
| `pread` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:785`); kernel call `pread` |
| `pselect` | sys/select.h | Base | supported | P | declared, defined in libc (`src/libc/poll.c:102`); kernel call `pselect` |
| `ptsname` | stdlib.h | XSI | supported | R | src/libc/termios.c: `/dev/pts/N`, per-thread buffer |
| `ptsname_r` | stdlib.h | XSI | supported | R | src/libc/termios.c: `ERANGE` when the buffer is too small |
| `pwrite` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:805`); kernel call `pwrite` |
| `raise` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:578`) |
| `read` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:747`); kernel call `read` |
| `readlink` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1838`) |
| `readlinkat` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1818`); kernel call `readlinkat` |
| `readv` | sys/uio.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:825`); kernel call `readv` |
| `recv` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:293`) |
| `recvfrom` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:270`); kernel call `recvfrom` |
| `recvmsg` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:428`); kernel call `recvmsg` |
| `rmdir` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1677`); kernel call `rmdir` |
| `select` | sys/select.h | Base | supported | P | declared, defined in libc (`src/libc/poll.c:138`) |
| `semctl` | sys/sem.h | XSI | supported | R | src/kern/ipc/sysv-ipc.c: `GETVAL`, `SETVAL`, `GETALL`, `SETALL`, `GETPID`, `GETNCNT`, `GETZCNT`, `IPC_STAT`, `IPC_SET` (owner, group and permission bits) and `IPC_RMID`; `GETPID` is the process that last changed the value, and the two counts are the threads now waiting; a set value over 32767 is `ERANGE`; `SETVAL` and `SETALL` clear the undo records of the semaphores they set |
| `semget` | sys/sem.h | XSI | supported | R | src/kern/ipc/sysv-ipc.c: a kernel object; at most 256 semaphores in a set and 128 sets at once (`EINVAL` and `ENOSPC`); an existing set smaller than `nsems` gives `EINVAL` |
| `semop` | sys/sem.h | XSI | supported | R | src/kern/ipc/sysv-ipc.c: the whole list is tried on a copy of the values and takes effect as a whole or not at all, in array order; `sem_op == 0` waits for zero; at most 64 operations (`E2BIG`), `sem_num` out of range is `EFBIG`, a value over 32767 is `ERANGE`; waits on a kernel wait queue and ends with `EIDRM` when the set is removed; `SEM_UNDO` keeps an adjustment per process and semaphore that is applied when the process ends and kept across `exec` (a forked child starts with none); at most 256 adjustments per process (`EINVAL`) and 4096 in the system (`ENOSPC`) |
| `send` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:251`) |
| `sendmsg` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:312`); kernel call `sendmsg` |
| `sendto` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:228`); kernel call `sendto` |
| `setegid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4041`); kernel call `setegid` |
| `seteuid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4009`); kernel call `seteuid` |
| `setgid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4025`); kernel call `setgid` |
| `setpgid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3824`); kernel call `setpgid` |
| `setpriority` | sys/resource.h | XSI | supported | R | src/kern/syscall.c: needs the owner or the superuser, only the superuser lowers the value; feeds the scheduler |
| `setregid` | unistd.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:4110`); kernel call `setregid` |
| `setresgid` | unistd.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:4127`); kernel call `setresgid` |
| `setresuid` | unistd.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:4092`); kernel call `setresuid` |
| `setreuid` | unistd.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:4075`); kernel call `setreuid` |
| `setrlimit` | sys/resource.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2973`); kernel call `setrlimit` |
| `setsid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3841`); kernel call `setsid` |
| `setsockopt` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:659`); kernel call `setsockopt` |
| `setuid` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3993`); kernel call `setuid` |
| `shmat` | sys/shm.h | XSI | supported | R | src/kern/ipc/sysv-shm.c: the segment is a file of the memory file system that is mapped shared; `SHM_RDONLY` and `SHM_RND` (the boundary is the page size, 4096); an address that is not on the boundary without `SHM_RND` is `EINVAL`; there is no limit on the number of attaches per process; the count is kept for `shm_nattch`, and a fork's copy counts as an attach |
| `shmctl` | sys/shm.h | XSI | supported | R | src/kern/ipc/sysv-shm.c: `IPC_STAT` fills `shm_nattch`, `shm_cpid` and `shm_lpid`; `IPC_SET` takes the owner, the group and the permission bits; `IPC_RMID` takes the identifier away at once, and the memory lives until the last attach is gone |
| `shmdt` | sys/shm.h | XSI | supported | R | src/kern/ipc/sysv-shm.c: detaches the attach that starts at the address (`EINVAL` otherwise); a process's attaches are also detached when it ends or calls `exec` |
| `shmget` | sys/shm.h | XSI | supported | R | src/kern/ipc/sysv-shm.c: a new segment is 1 byte to 1 GiB (`EINVAL` outside); 128 segments exist at once (`ENOSPC`); an existing segment smaller than `size` gives `EINVAL`; the memory is backed by a file under `/dev/shm` that the kernel unlinks at once |
| `shutdown` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:603`); kernel call `shutdown` |
| `sigaction` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:103`); kernel call `sigaction` |
| `sigaltstack` | signal.h | XSI | supported | R | src/kern/proc/signal.c, thread.c: per thread; used for handlers installed with `SA_ONSTACK`; copied to the child of `fork()`, cleared by `exec`, disabled in a new thread (the XSI rules) |
| `sigpending` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:241`); kernel call `sigpending` |
| `sigprocmask` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:199`); kernel call `sigprocmask` |
| `sigsuspend` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:259`); kernel call `sigsuspend` |
| `sockatmark` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:89`) |
| `socket` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:70`); kernel call `socket` |
| `socketpair` | sys/socket.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:112`); kernel call `socketpair` |
| `stat` | fcntl.h, sys/stat.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4145`); kernel call `stat` |
| `statvfs` | sys/statvfs.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1998`); kernel call `statvfs` |
| `symlink` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1801`) |
| `symlinkat` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1782`); kernel call `symlinkat` |
| `sync` | unistd.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:936`); kernel call `sync` |
| `tcdrain` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:146`) |
| `tcflow` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:187`) |
| `tcflush` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:162`) |
| `tcgetattr` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:30`) |
| `tcgetpgrp` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:277`) |
| `tcgetsid` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:294`) |
| `tcsendbreak` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:328`) |
| `tcsetattr` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:80`) |
| `tcsetpgrp` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:311`) |
| `time` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7720`) |
| `times` | sys/times.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7678`); kernel call `times` |
| `truncate` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1856`); kernel call `truncate` |
| `umask` | sys/stat.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1891`); kernel call `umask` |
| `uname` | sys/utsname.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4854`) |
| `unlink` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1642`); kernel call `unlink` |
| `unlinkat` | unistd.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1658`); kernel call `unlinkat` |
| `unlockpt` | stdlib.h | XSI | supported | R | src/libc/termios.c: `TIOCSPTLCK` |
| `utimensat` | sys/stat.h, fcntl.h, sys/time.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:4367`); kernel call `utimensat` |
| `utimes` | sys/stat.h, fcntl.h, sys/time.h | XSI | supported | R | src/libc/xsi-process.c: converts to `utimensat`; rejects `tv_usec` outside the range |
| `wait` | sys/wait.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2905`) |
| `waitid` | sys/wait.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2921`); kernel call `waitid` |
| `waitpid` | sys/wait.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2569`); kernel call `waitpid` |
| `write` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:766`); kernel call `write` |
| `writev` | sys/uio.h | XSI | supported | P | declared, defined in libc (`src/libc/posix.c:844`); kernel call `writev` |

Summary of the 192 functions: 4 n/a, 0 partial, 188 supported.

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

