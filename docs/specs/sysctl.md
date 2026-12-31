# System variables (sysctl)

Status: specification

This is the list of the kernel's system variables: every name the kernel
answers through [`sysctl(2)`](../../userland/base/man/man2/sysctl.2) and
[`sysctlbyname(2)`](../../userland/base/man/man2/sysctlbyname.2), and the
names the [`sysctl(8)`](../../userland/base/sysctl/sysctl.8) command adds of
its own. [`sysctl(7)`](../../userland/base/man/man7/sysctl.7) describes each
variable in full; this page is the one table of all of them.

The kernel's table of names is in [`src/kern/sysctl.c`](../../src/kern/sysctl.c),
and the numbers and the structures it returns are in
[`include/uapi/sysctl.h`](../../include/uapi/sysctl.h). Where this page and
those files disagree, the files are right.

## How to read the tables

- **Name**: the dotted name that `sysctlbyname(2)` and `sysctl(8)` take.
- **MIB**: the numeric name that `sysctl(2)` takes, as the symbols of
  `include/uapi/sysctl.h` and their numbers, for example
  `{CTL_NET, NET_TCP, NET_TCP_ECN}` = `{4, 2, 11}`.
- **Type**: the C type of the value, or the structure it is.
- **Access**: whether the variable can only be read, or can also be written,
  and by whom.
- **Default**: the value after boot, where there is one.
- **Values**: the values a write accepts, where the variable can be written.
- **Meaning**: what the variable is and what a change does, in one sentence.
  A variable that exists only in a kernel built with a configuration option
  says so here.
- **Manual**: the manual page that describes the variable in full.

## hw

| Name | MIB | Type | Access | Default | Values | Meaning | Manual |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `hw.ncpu` | `{CTL_HW, HW_NCPU}` = `{1, 1}` | uint32 | Read-only | The CPU count | — | The number of CPUs the kernel runs on, as the hardware layer reports it. | `sysctl(7)` |
| `hw.ncpuonline` | `{CTL_HW, HW_NCPUONLINE}` = `{1, 2}` | uint32 | Read-only | The CPU count | — | The same number as `hw.ncpu`. | `sysctl(7)` |
| `hw.memory.stats` | `{CTL_HW, HW_MEMORY_STATS}` = `{1, 3}` | struct memory_stats | Read-only | — | — | The physical memory of the machine and how the kernel uses it. | `sysctl(7)` |
| `hw.gpu.attaching` | `{CTL_HW, HW_GPU_ATTACHING}` = `{1, 4}` | uint32 | Read-only | 0 when no GPU is being set up | — | How many GPU devices a driver has attached but has not yet published a node for or given up on. | `sysctl(7)` |
| `hw.gpu.start` | `{CTL_HW, HW_GPU_START}` = `{1, 5}` | uint64 | Read; write by the superuser | The number of devices held back | 1 | Reads how many GPU devices a driver holds until asked; writing 1 starts them. | `sysctl(7)` |
| `hw.cputimes` | `{CTL_HW, HW_CPUTIMES}` = `{1, 6}` | struct cpu_times_header, then struct cpu_times_entry per CPU | Read-only | — | — | The clock ticks each CPU spent in user mode, system mode, idle and between threads. | `sysctl(7)` |
| `hw.diskstats` | `{CTL_HW, HW_DISKSTATS}` = `{1, 7}` | struct disk_stats_header, then struct disk_stats_entry per disk | Read-only | — | — | The work of each whole physical disk since it appeared. | `sysctl(7)` |
| `hw.gputelemetry` | `{CTL_HW, HW_GPUTELEMETRY}` = `{1, 8}` | struct gpu_telemetry_header, then struct gpu_telemetry_entry per GPU | Read-only | — | — | The work of each GPU, for the drivers that count it. | `sysctl(7)` |
| `hw.usb.trace` | `{CTL_HW, HW_USB_TRACE}` = `{1, 10}` | uint64 | Read; write by the superuser | 0 | The `HW_USB_TRACE_*` bits; bit 1 describes mass storage commands | Which USB transfers the drivers describe in the kernel log. | `sysctl(7)` |
| `hw.gpu.powervr.stages` | `{CTL_HW, HW_GPU_STAGES}` = `{1, 11}` | string (at most 256 bytes) | Read-only | — | — | How far the PowerVR driver has come since boot, as `stage=state` words; `ENOENT` without the driver. | `sysctl(7)` |
| `hw.tryboot` | `{CTL_HW, HW_TRYBOOT}` = `{1, 12}` | uint64 | Read; write by the superuser | 0 | 0, 1 | Whether the next reset boots the board's trial configuration once; `ENODEV` on a board without one. | `sysctl(7)` |
| `hw.gpu.v3d.pool` | `{CTL_HW, HW_GPU_V3D_POOL}` = `{1, 13}` | string (at most 128 bytes) | Read-only | — | — | The Raspberry Pi GPU driver's buffer pool, as `pool_kib=`, `used_kib=`, `peak_kib=` and `longest_kib=` words, and `snapshot_kib=`, the converted texture copies its renderer keeps (from the pool or not); `ENOENT` without the driver or before it has started its engine. | `sysctl(7)` |

## kern

| Name | MIB | Type | Access | Default | Values | Meaning | Manual |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `kern.msgbuf` | `{CTL_KERN, KERN_MSGBUF}` = `{2, 1}` | text | Read by the superuser only | — | — | The kernel message buffer as it is now (what `dmesg(8)` shows). | `sysctl(7)` |
| `kern.msgbuf_size` | `{CTL_KERN, KERN_MSGBUF_SIZE}` = `{2, 2}` | uint64 | Read-only | The buffer's capacity | — | The capacity of the message buffer in bytes. | `sysctl(7)` |
| `kern.msgbuf_dropped` | `{CTL_KERN, KERN_MSGBUF_DROPPED}` = `{2, 3}` | uint64 | Read-only | 0 | — | The bytes of messages lost because the buffer was full. | `sysctl(7)` |
| `kern.hostname` | `{CTL_KERN, KERN_HOSTNAME}` = `{2, 4}` | string | Read; write by the superuser | `zedbsd` | 1 to 64 bytes, with no NUL, slash, space, tab or newline | The name of the host. | `sysctl(7)` |
| `kern.ostype` | `{CTL_KERN, KERN_OSTYPE}` = `{2, 14}` | string | Read-only | `zedBSD` | — | The operating system name. | `sysctl(7)` |
| `kern.osrelease` | `{CTL_KERN, KERN_OSRELEASE}` = `{2, 15}` | string | Read-only | The kernel's release | — | The release version string of the running kernel. | `sysctl(7)` |
| `kern.osversion` | `{CTL_KERN, KERN_OSVERSION}` = `{2, 16}` | string | Read-only | The release, with the build identifier when there is one | — | The full version string of the running kernel. | `sysctl(7)` |
| `kern.abiversion` | `{CTL_KERN, KERN_ABIVERSION}` = `{2, 17}` | int | Read-only | The value of `KERN_ABI_VERSION` the kernel was built with | — | The base ABI version of the running system; a package built for a higher version does not run on it. | `sysctl(7)` |
| `kern.banner` | `{CTL_KERN, KERN_BANNER}` = `{2, 18}` | string | Read-only | The first line of the boot | — | The line the kernel names the system with when it starts, without a line break; `getty(8)` shows it over the login prompt. | `sysctl(7)` |
| `kern.boot.firmware_partition` | `{CTL_KERN, KERN_BOOT_FIRMWARE}` = `{2, 5}` | string | Read-only | `unavailable` when the loader did not record it | — | The partition the loader recorded as the firmware partition, as `PARTUUID=` and a UUID. | `sysctl(7)` |
| `kern.boot.config_partition` | `{CTL_KERN, KERN_BOOT_CONFIGURATION}` = `{2, 6}` | string | Read-only | `unavailable` when the loader did not record it | — | The partition the loader recorded as the configuration partition. | `sysctl(7)` |
| `kern.boot.config_matches` | `{CTL_KERN, KERN_BOOT_CONFIG_MATCHES}` = `{2, 7}` | uint64 | Read-only | 0 when the loader did not record it | — | How many volumes matched the loader's search for the boot configuration. | `sysctl(7)` |
| `kern.boot.root_image` | `{CTL_KERN, KERN_BOOT_ROOT_IMAGE}` = `{2, 8}` | struct root_image_info | Read-only | All fields 0 when the root is not an image | — | Whether the root file system is a disk image read through a loop device, and which file holds it. | `sysctl(7)` |
| `kern.boot.login` | `{CTL_KERN, KERN_BOOT_LOGIN}` = `{2, 9}` | string | Read-only | Empty when the boot did not give `login=` | — | The value of the `login=` boot parameter. | `sysctl(7)` |
| `kern.boot.kmsg` | `{CTL_KERN, KERN_BOOT_KMSG}` = `{2, 10}` | string | Read-only | Empty when the boot did not give `kmsg=` | — | The value of the `kmsg=` boot parameter. | `sysctl(7)` |
| `kern.desktop_balancer` | `{CTL_KERN, KERN_DESKTOP_BALANCER}` = `{2, 11}` | struct desktop_balancer_info | Read-only | — | — | What the desktop thread balancer saw and did. Only in a kernel built with `CONFIG_KERN_DESKTOP_BALANCER` (off by default). | `sysctl(7)` |
| None | `{CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, pid}` = `{2, 12, 12, pid}` | string | Read-only | — | — | The path of a process's executable: the caller's (pid -1 or its own), one of the caller's effective user, or any for the superuser; `ESRCH` otherwise. | `sysctl(7)` |

## net

| Name | MIB | Type | Access | Default | Values | Meaning | Manual |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `net.tcpstats` | `{CTL_NET, NET_TCPSTATS}` = `{4, 1}` | struct tcp_stats_header, then struct tcp_stats_entry per socket | Read-only | — | — | The state of every TCP socket and what it has done since it was created; the sequence numbers go to the superuser only. The fields are in [tcp.md](tcp.md#4-statistics-nettcpstats). | `sysctl(7)` |
| `net.tcp.congestion` | `{CTL_NET, NET_TCP, NET_TCP_CONGESTION}` = `{4, 2, 1}` | string | Read; write by the superuser | `cubic` (`CONFIG_TCP_CC_DEFAULT`) | `reno`, `cubic`, `bbr`; `EINVAL` for an empty name, `ESRCH` for an unknown one | The congestion control a new TCP socket starts with. A socket that exists keeps its own; an accepted connection takes it only when the listener chose one with `TCP_CONGESTION`. | `sysctl(7)` |
| `net.tcp.rack` | `{CTL_NET, NET_TCP, NET_TCP_RACK}` = `{4, 2, 3}` | uint32 | Read; write by the superuser | 1 | 0, 1 | Find losses by the time each segment was sent (RACK, RFC 8985) as well as by SACK and three duplicate acknowledgements. Connections follow it from their next decision on. | `sysctl(7)` |
| `net.tcp.frto` | `{CTL_NET, NET_TCP, NET_TCP_FRTO}` = `{4, 2, 4}` | uint32 | Read; write by the superuser | 1 | 0, 1 | Check a retransmission timeout for being spurious (F-RTO, RFC 5682) and undo the window cut. Effective from each connection's next decision. | `sysctl(7)` |
| `net.tcp.slow_start_after_idle` | `{CTL_NET, NET_TCP, NET_TCP_SLOW_START_AFTER_IDLE}` = `{4, 2, 5}` | uint32 | Read; write by the superuser | 1 | 0, 1 | A connection idle for longer than its retransmission timeout restarts from the initial window (RFC 5681). Effective from each connection's next decision. | `sysctl(7)` |
| `net.tcp.pacing` | `{CTL_NET, NET_TCP, NET_TCP_PACING}` = `{4, 2, 6}` | uint32 | Read; write by the superuser | 0 | 0, 1 | Spread each connection's segments over the round trip instead of bursts. BBR paces whatever this says. Effective from each connection's next decision. | `sysctl(7)` |
| `net.tcp.hystart` | `{CTL_NET, NET_TCP, NET_TCP_HYSTART}` = `{4, 2, 7}` | uint32 | Read; write by the superuser | 1 | 0, 1 | End the first slow start early when the round trip grows (HyStart++, RFC 9406). Effective from each connection's next decision. | `sysctl(7)` |
| `net.tcp.timestamps` | `{CTL_NET, NET_TCP, NET_TCP_TIMESTAMPS}` = `{4, 2, 8}` | uint32 | Read; write by the superuser | 1 | 0, 1 | New connections offer the timestamps option (RFC 7323). A connection already open keeps what its handshake chose. | `sysctl(7)` |
| `net.tcp.pmtud` | `{CTL_NET, NET_TCP, NET_TCP_PMTUD}` = `{4, 2, 9}` | uint32 | Read; write by the superuser | 1 | 0, 1 | A connection over IPv4 takes the path MTU an ICMP fragmentation needed message reports (RFC 1191). Effective from each connection's next decision. | `sysctl(7)` |
| `net.tcp.pmtud_blackhole` | `{CTL_NET, NET_TCP, NET_TCP_PMTUD_BLACKHOLE}` = `{4, 2, 10}` | uint32 | Read; write by the superuser | 1 | 0, 1 | A connection whose full-sized segment times out twice in a row cuts its segments to 1024 bytes. Effective from each connection's next decision. | `sysctl(7)` |
| `net.tcp.ecn` | `{CTL_NET, NET_TCP, NET_TCP_ECN}` = `{4, 2, 11}` | uint32 | Read; write by the superuser | 2 (`TCP_ECN_ACCEPT`) | 0 to 4 (`TCP_ECN_OFF`, `TCP_ECN_ON`, `TCP_ECN_ACCEPT`, `TCP_ECN_ACCURATE`, `TCP_ECN_ACCURATE_ACCEPT`), as FreeBSD's `net.inet.tcp.ecn.enable`; `EINVAL` otherwise | What new connections do about Explicit Congestion Notification. Connections opened from then on; open ones keep what they agreed. | `sysctl(7)` |
| `net.tcp.syncookies` | `{CTL_NET, NET_TCP, NET_TCP_SYNCOOKIES}` = `{4, 2, 12}` | uint32 | Read; write by the superuser | 1 (`TCP_SYNCOOKIES_ON`) | 0 never, 1 while half-open connections fill the backlog, 2 always; `EINVAL` otherwise | When a listener answers a SYN with a SYN cookie (RFC 4987). Effective from the next SYN. | `sysctl(7)` |
| `net.tcp.fastopen` | `{CTL_NET, NET_TCP, NET_TCP_FASTOPEN}` = `{4, 2, 13}` | uint32 | Read; write by the superuser | 0 | Bits: 1 client (`TCP_FASTOPEN_CLIENT`), 2 server (`TCP_FASTOPEN_SERVER`); `EINVAL` for another bit | Which sides may use TCP Fast Open (RFC 7413). With 0, `TCP_FASTOPEN` fails with `EPERM`. Effective from the next use. | `sysctl(7)` |
| `net.tcp.test_loss` | `{CTL_NET, NET_TCP, NET_TCP_TEST_LOSS}` = `{4, 2, 2}` | struct tcp_test_loss | Read; write by the superuser | No rule | See `struct tcp_test_loss` | The rule by which TCP drops its own segments to test loss recovery. Only in a kernel built with `CONFIG_TCP_TEST_LOSS`. | `sysctl(7)` |

## vfs

| Name | MIB | Type | Access | Default | Values | Meaning | Manual |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `vfs.bufcache.max_bytes` | `{CTL_VFS, VFS_BUFCACHE, VFS_BUFCACHE_MAX_BYTES}` = `{3, 1, 1}` | uint64 | Read; write by the superuser | `CONFIG_BUF_CACHE_KIB` KiB when set, else one eighth of the physical memory | A multiple of the page size, 1 MiB to half the physical memory; `EINVAL` otherwise, `EBUSY` when the cache cannot shrink | The most memory the buffer cache may use. | `sysctl(7)` |
| `vfs.bufcache.current_bytes` | `{CTL_VFS, VFS_BUFCACHE, VFS_BUFCACHE_CURRENT_BYTES}` = `{3, 1, 2}` | uint64 | Read-only | — | — | The bytes the buffer cache holds now. | `sysctl(7)` |
| `vfs.bufcache.dirty_bytes` | `{CTL_VFS, VFS_BUFCACHE, VFS_BUFCACHE_DIRTY_BYTES}` = `{3, 1, 3}` | uint64 | Read-only | — | — | The bytes of them not yet written to the disk. | `sysctl(7)` |
| `vfs.bufcache.stats` | `{CTL_VFS, VFS_BUFCACHE, VFS_BUFCACHE_STATS}` = `{3, 1, 4}` | struct bufcache_stats | Read-only | — | — | The counters of the buffer cache. | `sysctl(7)` |
| `vfs.io.stats` | `{CTL_VFS, VFS_IO, VFS_IO_STATS}` = `{3, 2, 1}` | struct io_stats | Read-only | — | — | Cumulative counts of the I/O paths. | `sysctl(7)` |
| `vfs.cache_memory.stats` | `{CTL_VFS, VFS_CACHE_MEMORY, VFS_CACHE_MEMORY_STATS}` = `{3, 3, 1}` | struct cache_memory_stats | Read-only | — | — | How the memory that the file caches share is owned. | `sysctl(7)` |
| `vfs.cache_memory.target_bytes` | `{CTL_VFS, VFS_CACHE_MEMORY, VFS_CACHE_MEMORY_TARGET}` = `{3, 3, 2}` | uint64 | Read; write by the superuser | Half the managed memory, rounded down to a page | A multiple of the page size, no more than the managed memory less the reserve; `EINVAL` otherwise, `EBUSY` when the caches cannot shrink | The soft target for the memory the caches own together; mandatory requests and the buffer cache's minimum share may exceed it. | `sysctl(7)` |
| `vfs.readahead.stats` | `{CTL_VFS, VFS_READAHEAD, VFS_READAHEAD_STATS}` = `{3, 5, 1}` | struct readahead_report | Read-only | — | — | What read-ahead did. | `sysctl(7)` |
| `vfs.writeback.stats` | `{CTL_VFS, VFS_WRITEBACK, VFS_WRITEBACK_STATS}` = `{3, 4, 1}` | struct writeback_report | Read-only | — | — | The state of the background writing of dirty data. | `sysctl(7)` |
| `vfs.writeback.control` | `{CTL_VFS, VFS_WRITEBACK, VFS_WRITEBACK_CONTROL}` = `{3, 4, 2}` | struct writeback_control | Write-only, the superuser | — | A `struct writeback_control` of the current version | Turns the background writing of one mounted file system on or off. | `sysctl(7)` |

## Names only sysctl(8) knows

These names are not kernel variables. The `sysctl(8)` command reads them from
elsewhere and shows them as if they were.

| Name | MIB | Type | Access | Default | Values | Meaning | Manual |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `vm.commit` | None (read from `/dev/system`) | Text | Read-only | — | — | The commit limit, the bytes committed and still available, and the physical memory and swap in bytes. | `sysctl(8)` |
