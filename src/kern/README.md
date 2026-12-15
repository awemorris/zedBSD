# Kernel source layout

`src/kern/` holds the platform-neutral kernel.  Each directory is one layer
of it.  A directory's files call each other freely; code outside a directory
reaches it through the headers in `include/kern/`.  File names keep the
prefix of their directory (`tty/tty-csi.c`, `tmpfs/tmpfs-dir.c`), so a file
is found by its base name wherever it lives.

A header that only the files of one directory include (for example
`tty/tty-csi.h`) sits in that directory.  A header that other directories or
drivers include belongs in `include/kern/`.

A private header (`*_private.h`) is included only by the files of the
directory it sits in.  What a file outside the directory calls is declared
in a public header of `include/kern/`, never in a private one, and a
private header never lives in `include/kern/`.

## Directories

| Directory | What it holds |
| --- | --- |
| `vfs/` | The name space and the open files: mount table, path lookup, name cache, inodes, open files and their transactions, descriptor tables, typed descriptor objects, pipes and FIFOs, poll, POSIX ACLs, disk quotas, record locks |
| `block/` | The disk layer below the VFS: the disk registry and block I/O submission, partitions, filesystem and partition identity, backing-store claims, the buffer cache, readahead, writeback, the page cache budget, the loop device, and the shared I/O support used by the storage drivers |
| `fs/` | The disk file systems that sit on the VFS: UFS (with its journal), FAT and overlayfs |
| `tmpfs/` | The memory file system and its directory index, page index and slab |
| `dev/` | Character devices and `/dev` (registry, devfs, attributes), the surface the kernel offers to drivers (interrupts, physical memory, device I/O, data cache, uncached views), the `/dev/null`, `/dev/zero`, `/dev/random` and `/dev/system` devices, and system events |
| `tty/` | Terminals: line discipline, VT escape sequences, input and output processing, serial line settings, the text display surface the consoles draw on, and the `/dev/console` and controlling-terminal device |
| `ipc/` | System V IPC (messages, semaphores, shared memory) and POSIX message queues, with the pure decisions they share |
| `proc/` | Processes and threads: the process tree, signals, ptrace, credentials, resource limits, POSIX timers, robust mutexes, user-space synchronization, and the sandbox call set |
| `exec/` | `exec`, `spawn` and the ELF loader |
| `sched/` | The scheduler and its hints, including the desktop balancer |
| `power/` | Thermal management, the CPU performance framework, system sleep and user-process freezing |
| `test/` | The kernel's test support: checkpoints, fault injection, and the record of the last user fault |
| `net/` | The network stack |
| `platform/` | One file per platform, see `platform/README.md` |
| `vm/` | Virtual memory: address spaces, objects, swap |

## The files that stay here

The top level holds the core every other directory leans on, and nothing
else.

- Start-up: `entry.c` (with its allocator `heap.c` and `heap.h`), `main.c`,
  `init.c`, `boot.c`.
- Synchronization and time: `lock.c`, `waitq.c`, `clock.c`.
- The entries from user mode and from the HAL: `syscall.c`, `fault.c`,
  `uaccess.c`.
- Logging, panic and the C runtime: `klog.c`, `panic.c`, `kcrt.c`.
- Random numbers and hashes: `random.c`, `sha256.c`.
- Other whole-kernel services: `sysctl.c`, `shutdown.c`.

## Where a new file goes

1. Put it in the directory whose layer it belongs to, using the table above.
   Name it with the directory's prefix when the directory has one.
2. Put a private header next to the files that include it, and declare what
   other directories call in `include/kern/`.
3. Add the file to `KERN_SOURCES` in `mk/kernel.mk`, in the group of its
   directory.  A file that builds only for a configuration option goes in the
   conditional block of that option, together with the files of the same
   option (the `CONFIG_KERN_THERMAL` files all live in `power/`, the
   `CONFIG_KERN_DESKTOP_BALANCER` files all live in `sched/`).
4. Add a file at the top level only when it is part of the core above and no
   directory fits.  Read this file before you do; a new top-level file
   usually means a directory is missing a line in the table.
5. Do not create a directory for one or two files.  Put them in the nearest
   layer.
