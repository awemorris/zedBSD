/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_UAPI_SYSCTL_H
#define KERN_UAPI_SYSCTL_H

#include <stdint.h>

#define CTL_MAXNAME	8U

#define CTL_SYSCTL	0
#define CTL_HW	1
#define CTL_KERN	2
#define CTL_VFS	3
#define CTL_NET	4

#define CTL_SYSCTL_NAME2OID	1
#define CTL_SYSCTL_NEXT	2
#define CTL_SYSCTL_OIDNAME	3

#define VFS_BUFCACHE	1
#define VFS_IO	2
#define VFS_CACHE_MEMORY	3
#define VFS_WRITEBACK	4
#define VFS_READAHEAD	5
#define VFS_READAHEAD_STATS	1
#define VFS_WRITEBACK_STATS	1
#define VFS_WRITEBACK_CONTROL	2
#define VFS_CACHE_MEMORY_STATS	1
#define VFS_CACHE_MEMORY_TARGET	2
#define VFS_IO_STATS	1
#define VFS_BUFCACHE_MAX_BYTES	1
#define VFS_BUFCACHE_CURRENT_BYTES	2
#define VFS_BUFCACHE_DIRTY_BYTES	3
#define VFS_BUFCACHE_STATS	4

#define HW_NCPU	1
#define HW_NCPUONLINE	2
#define HW_MEMORY_STATS	3
/*
 * hw.gpu.attaching (uint32_t): how many GPU devices a driver has attached but
 * not yet published a node (/dev/gpuN) for or given up on.  The graphical
 * login waits for /dev/gpu0 only while it is nonzero.
 */
#define HW_GPU_ATTACHING	4
/*
 * hw.gpu.start (uint64_t): how many GPU devices a driver holds for a start
 * root asks for (the i915 with the boot parameter i915.start=manual, the
 * Raspberry Pi 5's V3D and display with the boot parameter
 * rpi5gpu.start=hold; without it they start at boot).
 * Writing 1 as the superuser starts them; with none held the write fails
 * with ENODEV.
 */
#define HW_GPU_START	5
/*
 * hw.cputimes: each CPU's time since boot, counted in clock ticks of hz a
 * second.  The value is a struct cpu_times_header followed by
 * count struct cpu_times_entry, one a CPU in the order of their numbers.
 * Read-only.  A buffer too small fails with ENOMEM and the length needed;
 * a reader asks for the length first (no buffer) or tries again.
 *
 * Each tick is charged to what its CPU was doing: user (a user thread in
 * user mode), system (a thread in the kernel, or a kernel thread), idle
 * (the CPU's idle thread), or other (between threads: the running thread
 * was going to sleep or leaving).  Interrupts are not counted apart: an
 * interrupt or a page fault that stopped a user thread is that thread's
 * user time.  A CPU that is not online has every count 0.
 */
#define HW_CPUTIMES	6

/* The version of the hw.cputimes layout. */
#define CPU_TIMES_VERSION	1U

/*
 * The head of hw.cputimes: the layout's version, the header's size, one
 * entry's size, how many entries follow, and the ticks a second.  Every
 * field has a fixed width, so one layout serves ILP32 and LP64 processes.
 */
struct cpu_times_header {
	uint32_t version;
	uint32_t struct_size;
	uint32_t element_size;
	uint32_t count;
	uint32_t hz;
	uint32_t reserved;
};

/* One CPU's ticks in hw.cputimes. */
struct cpu_times_entry {
	uint64_t user;
	uint64_t system;
	uint64_t idle;
	uint64_t other;
};

_Static_assert(sizeof(struct cpu_times_header) == 24U,
    "hw.cputimes header ABI must be identical on ILP32 and LP64");
_Static_assert(sizeof(struct cpu_times_entry) == 32U,
    "hw.cputimes entry ABI must be identical on ILP32 and LP64");

/*
 * hw.diskstats: each physical whole disk's work since it appeared.
 * The value is a struct disk_stats_header followed by count
 * struct disk_stats_entry, in the order the disks appeared.  Partitions,
 * loop disks and a file system's own disks are not listed: a partition's
 * work is its whole disk's.  Read-only.  A buffer too small fails with
 * ENOMEM and the length needed.
 *
 * read_ns and write_ns add up the time from each request's submission to
 * its completion (their change over the change of the ops is the mean
 * latency); busy_ns is the time the disk had any request outstanding.
 * Only reads and writes count (not flushes); bytes are what completed.
 * A disk that is unplugged and plugged again comes back with another id;
 * the header's generation changes whenever a disk appears or goes.
 */
#define HW_DISKSTATS	7

/* The version of the hw.diskstats layout. */
#define DISK_STATS_VERSION	1U

/* What kind of device a disk is (struct disk_stats_entry's kind). */
#define DISK_STATS_KIND_OTHER	1U
#define DISK_STATS_KIND_NVME	2U
#define DISK_STATS_KIND_USB	3U
#define DISK_STATS_KIND_UAS	4U
#define DISK_STATS_KIND_IDE	5U
#define DISK_STATS_KIND_SDMMC	6U
#define DISK_STATS_KIND_SCSI	7U

/* A disk's flags in hw.diskstats. */
#define DISK_STATS_READ_ONLY	0x00000001U
#define DISK_STATS_REMOVABLE	0x00000002U

/*
 * The head of hw.diskstats: the layout's version, the header's size, one
 * entry's size, how many entries follow, and the generation of the set of
 * disks.  Every field has a fixed width, so one layout serves ILP32 and
 * LP64 processes.
 */
struct disk_stats_header {
	uint32_t version;
	uint32_t struct_size;
	uint32_t element_size;
	uint32_t count;
	uint32_t generation;
	uint32_t reserved;
};

/*
 * One disk in hw.diskstats: its name, kind and flags, its id (never
 * reused while the system runs), the generation it appeared in, its
 * completed reads and writes and their bytes and times, the time it was
 * busy (nanoseconds), and the requests outstanding now.
 */
struct disk_stats_entry {
	char name[32];
	uint32_t kind;
	uint32_t flags;
	uint64_t id;
	uint64_t generation;
	uint64_t read_ops;
	uint64_t write_ops;
	uint64_t read_bytes;
	uint64_t write_bytes;
	uint64_t read_ns;
	uint64_t write_ns;
	uint64_t busy_ns;
	uint32_t inflight;
	uint32_t reserved;
};

_Static_assert(sizeof(struct disk_stats_header) == 24U,
    "hw.diskstats header ABI must be identical on ILP32 and LP64");
_Static_assert(sizeof(struct disk_stats_entry) == 120U,
    "hw.diskstats entry ABI must be identical on ILP32 and LP64");

/*
 * hw.gputelemetry: each GPU's work as its driver keeps it.
 * The value is a struct gpu_telemetry_header followed by count struct
 * gpu_telemetry_entry, one a GPU whose driver reports telemetry (none for a
 * driver that keeps nothing, such as the virtual GPU).  Read-only.  A
 * buffer too small fails with ENOMEM and the length needed.
 *
 * valid says which fields the driver filled (GPU_TELEMETRY_*).  busy_ns
 * adds up the time any engine ran a request, up to time_ns (the driver's
 * clock when it was read), so the change of busy_ns over the change of
 * time_ns is the GPU's use.  The frequencies are in MHz: the one the
 * hardware runs at, the one the driver last asked for, and the range it
 * asks within.  objects_bytes is the memory the GPU's objects hold, of
 * objects_limit.  sleep_ns adds up the time the GPU spent in its
 * power-down idle state (the i915's RC6), so the change of sleep_ns over
 * the change of time_ns is the share of an interval the GPU slept.
 * awake_holds is how many of the GPU's power domains the driver holds
 * awake now, which keeps the GPU out of that state, and awake_wakes how
 * many times the driver has woken a domain.
 */
#define HW_GPUTELEMETRY	8

/* The version of the hw.gputelemetry layout. */
#define GPU_TELEMETRY_VERSION	2U

/* The fields a driver filled (struct gpu_telemetry_entry's valid). */
#define GPU_TELEMETRY_BUSY	0x00000001U
#define GPU_TELEMETRY_CUR_MHZ	0x00000002U
#define GPU_TELEMETRY_REQ_MHZ	0x00000004U
#define GPU_TELEMETRY_RANGE_MHZ	0x00000008U
#define GPU_TELEMETRY_OBJECTS	0x00000010U
#define GPU_TELEMETRY_SLEEP	0x00000020U
#define GPU_TELEMETRY_AWAKE	0x00000040U

/*
 * The head of hw.gputelemetry: the layout's version, the header's size,
 * one entry's size and how many entries follow.  Every field has a fixed
 * width, so one layout serves ILP32 and LP64 processes.
 */
struct gpu_telemetry_header {
	uint32_t version;
	uint32_t struct_size;
	uint32_t element_size;
	uint32_t count;
	uint32_t reserved[2];
};

/* One GPU in hw.gputelemetry. */
struct gpu_telemetry_entry {
	char driver[16];
	uint32_t valid;
	uint32_t reserved;
	uint64_t time_ns;
	uint64_t busy_ns;
	uint64_t objects_bytes;
	uint64_t objects_limit;
	uint32_t cur_mhz;
	uint32_t req_mhz;
	uint32_t min_mhz;
	uint32_t max_mhz;
	uint64_t sleep_ns;
	uint32_t awake_holds;
	uint32_t awake_wakes;
};

_Static_assert(sizeof(struct gpu_telemetry_header) == 24U,
    "hw.gputelemetry header ABI must be identical on ILP32 and LP64");
_Static_assert(sizeof(struct gpu_telemetry_entry) == 88U,
    "hw.gputelemetry entry ABI must be identical on ILP32 and LP64");

/* CTL_HW 9 is retired (the temperatures are read from /dev/thermal); it is not reused. */
/*
 * hw.usb.trace (uint64_t): which USB transfers the kernel describes in its
 * log, as bits.  HW_USB_TRACE_STORAGE writes a line "usb-storage-trace:"
 * for each mass storage command with how long each of its stages took.  0,
 * the default, describes none.  Only the superuser may write it.
 */
#define HW_USB_TRACE	10
#define HW_USB_TRACE_STORAGE	1U
/*
 * hw.gpu.powervr.stages (string, read only): how far the PowerVR driver has
 * come since boot, one "<stage>=<state>" word a stage separated by spaces,
 * where the state is "ok", "-" (not reached) or "fail:<reason>", for
 * example "firmware=ok render-node=ok compute=- ...".  ENOENT without the
 * driver.
 */
#define HW_GPU_STAGES	11
/*
 * hw.tryboot (uint64_t): whether the next reset boots the trial
 * configuration, on a board whose firmware has one (the Raspberry Pi 5's
 * tryboot: the firmware reads tryboot.txt instead of config.txt once, then
 * forgets the request).  1 when the next reset is a trial boot, 0 when it
 * is not.  Only the superuser may write it, 1 to ask for the trial boot and
 * 0 to take the request back.  ENODEV on a board without it.
 */
#define HW_TRYBOOT	12
/*
 * hw.gpu.v3d.pool (string, read only): the low RAM the Raspberry Pi's GPU
 * driver sets aside for its buffers, as "pool_kib=N used_kib=N peak_kib=N
 * longest_kib=N snapshot_kib=N": the pool's size, what is taken now, the
 * most ever taken, the longest free run and the converted texture copies
 * the renderer keeps (from the pool or not), in KiB.  The pool's four are 0
 * when the driver could not set a pool aside.  ENOENT without the driver,
 * or before it has started its engine.
 */
#define HW_GPU_V3D_POOL	13
/*
 * hw.fdt (binary FDT blob, read only): the flattened device tree passed to
 * the kernel at boot, with /chosen/rng-seed and /chosen/kaslr-seed zeroed.
 * Readable by all users.  ENOENT on platforms without a device tree.
 */
#define HW_FDT		14

/*
 * net.tcpstats: each TCP socket's state and what it has done since it was
 * created, to follow a transfer's control over time.  The
 * value is a struct tcp_stats_header followed by count struct
 * tcp_stats_entry, in the order of the kernel's socket registry.
 * Read-only.  A buffer too small fails with ENOMEM and the length needed.
 *
 * Sequence numbers and windows are the connection's own, in bytes.  The
 * counts only grow.  features says which of the fields that depend on a
 * part of TCP this kernel may not have are kept (TCP_STATS_HAVE_*); a
 * field whose bit is clear is 0 and means "not kept", not "zero".
 */
#define NET_TCPSTATS	1

/*
 * net.tcp.congestion: the congestion control a new TCP socket starts with,
 * as its name ("reno", "cubic" or "bbr", TCP_CONGESTION's names).  Reading gives
 * the name and its NUL; the superuser sets another by its name (EINVAL for
 * an empty one, ESRCH for one the kernel does not have).  A socket that
 * already exists keeps its own.
 */
#define NET_TCP			2
#define NET_TCP_CONGESTION	1

/*
 * net.tcp.test_loss: in a kernel built with CONFIG_TCP_TEST_LOSS only (a
 * test image's configuration), the rule by which TCP drops its own
 * segments to test loss recovery (struct tcp_test_loss).  Writing sets the
 * rule (superuser), reading gives it with the drops so far.  Other kernels
 * do not have the name.
 */
#define NET_TCP_TEST_LOSS	2

/*
 * TCP's switches, each a uint32_t of 0 (off) or 1 (on) that the superuser
 * sets for every connection from its next decision on.
 * net.tcp.rack: losses are found by RACK (RFC 8985) too, not only by the
 * SACK scoreboard and three duplicate acknowledgements (1 by default).
 */
#define NET_TCP_RACK		3
/* net.tcp.frto: a timeout is checked for being spurious by F-RTO (RFC 5682) and its window cut undone (1 by default). */
#define NET_TCP_FRTO		4
/*
 * net.tcp.slow_start_after_idle: a connection that sent nothing for longer
 * than its retransmission timeout starts again from the initial window
 * (RFC 5681 section 4.1; 1 by default).
 */
#define NET_TCP_SLOW_START_AFTER_IDLE	5
/*
 * net.tcp.pacing: each connection spreads its segments over the round trip
 * at a rate of its window (twice that in slow start, 1.2 times after)
 * rather than sending them in bursts (0 by default).
 */
#define NET_TCP_PACING		6
/*
 * net.tcp.hystart: the first slow start leaves early when the round trip
 * grows (HyStart++, RFC 9406) rather than only at a loss (1 by default).
 */
#define NET_TCP_HYSTART		7
/*
 * net.tcp.timestamps: new connections offer the timestamps option (RFC
 * 7323: the round trip of every acknowledgement, PAWS, and the Eifel
 * detection of needless resends) and use it when the peer offers it too
 * (1 by default).
 */
#define NET_TCP_TIMESTAMPS	8
/*
 * net.tcp.pmtud: a connection over IPv4 takes the path MTU an ICMP
 * "fragmentation needed" message reports (RFC 1191), once the message
 * quotes one of its segments still unacknowledged (RFC 5927 section 4.1),
 * and cuts its segments to it (1 by default).  Off, such messages are
 * ignored; the segments still go with DF set.
 */
#define NET_TCP_PMTUD		9
/*
 * net.tcp.pmtud_blackhole: a connection whose full-sized segment times out
 * twice in a row cuts its segments to 1024 bytes, in case a path drops the
 * larger packets with no ICMP message to say so (1 by default).
 */
#define NET_TCP_PMTUD_BLACKHOLE	10
/*
 * net.tcp.ecn: Explicit Congestion Notification, a uint32_t the superuser
 * sets for the connections opened from then on (FreeBSD's
 * net.inet.tcp.ecn.enable values).  0: none.  1: a connection asks for
 * ECN (RFC 3168) and agrees to it when asked.  2 (the default): it only
 * agrees when asked.  3: it asks for Accurate ECN (RFC 9768) and agrees to
 * it or to ECN when asked.  4: it agrees to Accurate ECN or ECN when asked
 * and asks for neither.  Another value is refused with EINVAL.
 *
 * Values referenced: FreeBSD 15.0-RELEASE sys/netinet/tcp_ecn.c
 * (net.inet.tcp.ecn.enable, V_tcp_do_ecn: the values 0 to 4, their
 * meanings, and the default 2).
 */
#define NET_TCP_ECN		11

/* net.tcp.ecn's values, as above; the names are this system's. */
#define TCP_ECN_OFF		0U
#define TCP_ECN_ON		1U
#define TCP_ECN_ACCEPT		2U
#define TCP_ECN_ACCURATE	3U
#define TCP_ECN_ACCURATE_ACCEPT	4U

/*
 * net.tcp.syncookies: when a listener answers a SYN with a SYN cookie
 * (RFC 4987 section 3.6) and keeps no half-open connection for it, a
 * uint32_t the superuser sets: 0 never; 1 (the default) only while its
 * half-open connections fill its backlog; 2 always, to test them.
 * Another value is refused with EINVAL.
 *
 * Values referenced: Linux Documentation/networking/ip-sysctl.rst
 * (tcp_syncookies: the values 0 to 2, their meanings, and the default 1).
 */
#define NET_TCP_SYNCOOKIES	12

/* net.tcp.syncookies' values, as above; the names are this system's. */
#define TCP_SYNCOOKIES_OFF	0U
#define TCP_SYNCOOKIES_ON	1U
#define TCP_SYNCOOKIES_ALWAYS	2U

/*
 * net.tcp.fastopen: TCP Fast Open (RFC 7413), a uint32_t of bits the
 * superuser sets.  TCP_FASTOPEN_CLIENT lets a socket that set
 * TCP_FASTOPEN (<uapi/netinet.h>) send data in its SYN;
 * TCP_FASTOPEN_SERVER lets a listener that set it take data from a SYN
 * with a valid cookie.  0 by default; other bits are refused with EINVAL.
 *
 * Values referenced: Linux Documentation/networking/ip-sysctl.rst
 * (tcp_fastopen: the bits 0x1, client, and 0x2, server).
 */
#define NET_TCP_FASTOPEN	13

/* net.tcp.fastopen's bits. */
#define TCP_FASTOPEN_CLIENT	0x1U
#define TCP_FASTOPEN_SERVER	0x2U

/* What a test loss rule drops: nothing, data segments going out, or pure acknowledgements coming in. */
#define TCP_TEST_LOSS_OFF	0U
#define TCP_TEST_LOSS_OUT	1U
#define TCP_TEST_LOSS_IN	2U

/*
 * Which of them: every Nth (every); the last data segment of a flight,
 * sent with nothing queued behind it, the first time it goes (count of
 * them, every Nth of them); or count segments in a row from the start-th
 * of the rule (counted from 1).
 */
#define TCP_TEST_LOSS_EVERY	0U
#define TCP_TEST_LOSS_TAIL	1U
#define TCP_TEST_LOSS_RUN	2U

/* The version of struct tcp_test_loss. */
#define TCP_TEST_LOSS_VERSION	1U

/*
 * A test loss rule.  port, when not 0, limits it to connections whose peer
 * has that port (data sent to it, acknowledgements coming from it).  count bounds the drops (0: no bound).  seen and
 * dropped are what the rule has counted and dropped since it was set (read
 * only).
 */
struct tcp_test_loss {
	uint32_t version;
	uint32_t direction;
	uint32_t pattern;
	uint32_t port;
	uint32_t every;
	uint32_t start;
	uint32_t count;
	uint32_t reserved;
	uint64_t seen;
	uint64_t dropped;
};

_Static_assert(sizeof(struct tcp_test_loss) == 48U,
    "net.tcp.test_loss ABI must be identical on ILP32 and LP64");

/*
 * The version of the net.tcpstats layout (2: the congestion control's
 * fields at the end of an entry; 3: the loss recovery counts after them;
 * 4: the ECN, SYN cookie, Fast Open, offload and BBR fields after those;
 * 5: what the devices hold of the connection after them).
 */
#define TCP_STATS_VERSION	5U

/* The address family of an entry: its addresses are IPv4 (4 bytes) or IPv6 (16). */
#define TCP_STATS_FAMILY_INET	4U
#define TCP_STATS_FAMILY_INET6	6U

/* The fields an entry keeps beyond the ones every version has. */
#define TCP_STATS_HAVE_CWND	0x00000001U
#define TCP_STATS_HAVE_RTT	0x00000002U
#define TCP_STATS_HAVE_WSCALE	0x00000004U
#define TCP_STATS_HAVE_SACK	0x00000008U
#define TCP_STATS_HAVE_FAST_RETRANSMIT	0x00000010U
/*
 * send_unacknowledged, send_next and receive_next are given: the reader is
 * the superuser.  Without the bit the three are 0.  The
 * addresses, ports and every other field are given to every reader, as
 * netstat shows them on other systems.
 */
#define TCP_STATS_HAVE_SEQUENCE	0x00000020U
/*
 * cc, cubic_w_max_kb, cubic_k_ms and cwnd_state are kept (the congestion
 * control: TCP_STATS_CC_*).
 */
#define TCP_STATS_HAVE_CC	0x00000040U
/*
 * The loss recovery counts at the end of an entry are kept (version 3):
 * tlp_probes to pmtu_changes.  A count of a part of TCP the kernel does not
 * have yet stays 0.
 */
#define TCP_STATS_HAVE_RECOVERY	0x00000080U
/* ecn_state and the ECN counts, ce_in to ecn_cuts, are kept (version 4). */
#define TCP_STATS_HAVE_ECN	0x00000100U
/* The SYN cookie counts, syncookies_sent to syncookies_refused, are kept (version 4). */
#define TCP_STATS_HAVE_SYNCOOKIES	0x00000200U
/* The Fast Open counts, fastopen_cookies_sent to fastopen_fallbacks, are kept (version 4). */
#define TCP_STATS_HAVE_FASTOPEN	0x00000400U
/* The offload counts, tso_frames and gro_merges, are kept (version 4). */
#define TCP_STATS_HAVE_OFFLOAD	0x00000800U
/* bbr_state, bbr_bandwidth and bbr_min_rtt_us are kept: the entry's congestion control is BBR (version 4). */
#define TCP_STATS_HAVE_BBR	0x00001000U
/* tsq_held, tsq_ceiling and tsq_rate_shift are kept (version 5). */
#define TCP_STATS_HAVE_TSQ	0x00002000U

/*
 * The congestion control of an entry (cc): RFC 5681's (NewReno), CUBIC
 * (RFC 9438), or BBR (version 3, the IETF's draft-ietf-ccwg-bbr).
 */
#define TCP_STATS_CC_RENO	0U
#define TCP_STATS_CC_CUBIC	1U
#define TCP_STATS_CC_BBR	2U

/*
 * What a connection's ECN is (ecn_state): none, RFC 3168's, or Accurate
 * ECN (RFC 9768).
 */
#define TCP_STATS_ECN_NONE	0U
#define TCP_STATS_ECN_CLASSIC	1U
#define TCP_STATS_ECN_ACCURATE	2U

/* BBR's state (bbr_state), the draft's names. */
#define TCP_STATS_BBR_STARTUP		0U
#define TCP_STATS_BBR_DRAIN		1U
#define TCP_STATS_BBR_PROBE_BW_DOWN	2U
#define TCP_STATS_BBR_PROBE_BW_CRUISE	3U
#define TCP_STATS_BBR_PROBE_BW_REFILL	4U
#define TCP_STATS_BBR_PROBE_BW_UP	5U
#define TCP_STATS_BBR_PROBE_RTT		6U

/*
 * cwnd_state's bits: a sending in the current window of data ended with
 * the congestion window full (it limits the sending, as Linux's
 * is_cwnd_limited); a CUBIC epoch runs; the next CUBIC epoch starts after
 * a timeout (K = 0).
 */
#define TCP_STATS_CWND_BLOCKED		0x00000001U
#define TCP_STATS_CWND_EPOCH		0x00000002U
#define TCP_STATS_CWND_AFTER_TIMEOUT	0x00000004U

/*
 * The head of net.tcpstats: the layout's version, the header's size, one
 * entry's size and how many entries follow; the standard packets of the
 * network stack's pool (how many there are, how many are taken now, the
 * most ever taken, and how many allocations found none free to them: a
 * copy kept for retransmission does not take the last few, which stay for
 * the receive and for what only passes through); the time of
 * the reading in milliseconds since boot; and the pool's jumbo packets in
 * the same counts, with how many of them are kept for the drivers'
 * receive (an allocation outside that reserve that finds none free is a
 * failure).  Every field has a fixed width, so one layout serves ILP32
 * and LP64 processes.
 */
struct tcp_stats_header {
	uint32_t version;
	uint32_t struct_size;
	uint32_t element_size;
	uint32_t count;
	uint32_t packets_total;
	uint32_t packets_used;
	uint32_t packets_used_max;
	uint32_t reserved;
	uint64_t packet_alloc_failures;
	uint64_t time_ms;
	uint32_t jumbo_total;
	uint32_t jumbo_used;
	uint32_t jumbo_used_max;
	uint32_t jumbo_reserve;
	uint64_t jumbo_alloc_failures;
};

/*
 * One TCP socket in net.tcpstats.
 *
 * The state is the kernel's enum tcp_state (0 closed, 1 listen, 2 SYN
 * sent, 3 SYN received, 4 established, 5 FIN wait 1, 6 FIN wait 2, 7 close
 * wait, 8 last ACK, 9 time wait, 10 closing).  An IPv4 address is in the
 * first 4 bytes of its field, in network order.  backoff is how many times the
 * retransmission timeout is doubled: the timeouts since the last valid
 * round-trip sample (a probe of a closed window answered or
 * sent again as it opens sets it back too, and the probes themselves are
 * the persist timer's, apart from it); rto_ms is the timeout
 * it waits now (the connection's, so doubled) and retransmit_in_ms how
 * long is left of it (0: no segment outstanding).  With TCP_STATS_HAVE_RTT, srtt_us and
 * rttvar_us are RFC 6298's smoothed round-trip time and its variation and
 * rtt_samples how many samples they come from; while rtt_samples is 0 the
 * two mean nothing (no sample yet, not a round trip of 0).  rtt_samples
 * took the place of a reserved field of the same size (the layout and
 * version are unchanged; an older kernel leaves it 0).
 * send_window is the window the peer last advertised; receive_window the
 * one this end last put in a segment.  send_next is the end of what was
 * handed to the device (RFC 9293's SND.NXT; segments queued behind a
 * refused one are not part of it), and in_flight_bytes the
 * sequence space sent and not acknowledged; send_segments the segments in
 * the ring, unsent ones included, of send_ring.  receive_bytes and
 * receive_packets are what waits for the reader, of receive_limit_bytes;
 * reorder_segments the segments kept ahead of a gap.
 *
 * The counts: segments sent (every kind) and received; data segments
 * queued for their first transmission and their bytes (send_refused counts
 * the times the device or the packet pool refused one, which then waited
 * in the ring unsent to be sent again, and send_buffer_sleeps the times a
 * writer found no packet for a segment's copy and slept before it tried
 * again); payload bytes taken in order; segments resent by the
 * retransmission path that the device took and their bytes, and how many
 * times that resend was made due at once
 * (immediate_resends: a fast retransmit, a partial acknowledgement in a
 * recovery, or a window that opened for a probe) rather than
 * by a timeout; segments the stack failed to hand to the
 * device (segment_send_failures, an acknowledgement or a resend lost on
 * the way out); acknowledgements received, those that acknowledged
 * nothing new while data was outstanding (duplicate_acks_in), and those
 * ignored as outside the outstanding sequence space (acks_outside); zero
 * windows received and sent; window updates sent by a read; segments
 * wholly before receive_next (old_segments_in) and ahead of it
 * (out_of_order_in, of them out_of_order_kept); in-order segments the
 * receive queue had no room for (receive_refused); and fast
 * retransmissions (with TCP_STATS_HAVE_FAST_RETRANSMIT).
 *
 * With TCP_STATS_HAVE_CC: the congestion control (cc, TCP_STATS_CC_*);
 * CUBIC's window before the last loss in KiB and its K in milliseconds
 * (0 for Reno); and cwnd_state (TCP_STATS_CWND_*).
 *
 * With TCP_STATS_HAVE_RECOVERY: tail loss probes sent (tlp_probes) and
 * those that repaired a loss (tlp_repairs); segments RACK marked lost
 * (rack_lost); recoveries started by the SACK scoreboard or RACK rather
 * than three duplicate acknowledgements (sack_recoveries); window cuts
 * undone because the resends were needless (undo_events); timeouts F-RTO
 * or the timestamps (Eifel) found spurious (spurious_rtos); D-SACK blocks received (dsacks_in);
 * slow starts HyStart++ ended (hystart_exits); sends pacing held back
 * (pacing_waits); segments PAWS dropped (paws_drops); and changes of the
 * segment size for the path MTU (pmtu_changes: an IPv6 Packet Too Big, an
 * IPv4 fragmentation needed, or the black hole fallback).
 *
 * With TCP_STATS_HAVE_ECN: what ECN the connection agreed
 * (ecn_state, TCP_STATS_ECN_*); packets received marked Congestion
 * Experienced (ce_in); the packets the peer reported marked, by
 * acknowledgements with ECE under RFC 3168 or by the Accurate ECN counter
 * (ce_delivered); segments sent with CWR (cwr_out); and window cuts for
 * those reports, at most one a round trip (ecn_cuts).
 *
 * With TCP_STATS_HAVE_SYNCOOKIES, on a listening socket: SYN cookies sent,
 * cookies that came back valid and made a connection, and those refused
 * (forged, too old, or met a full accept queue).
 *
 * With TCP_STATS_HAVE_FASTOPEN: Fast Open cookies sent, SYNs whose data
 * was taken, and Fast Open attempts that fell back to a plain handshake.
 *
 * With TCP_STATS_HAVE_OFFLOAD: segmentation offload frames handed to the
 * device (tso_frames) and received segments merged before TCP
 * (gro_merges).
 *
 * With TCP_STATS_HAVE_BBR: BBR's state (bbr_state, TCP_STATS_BBR_*), its
 * estimate of the path's bandwidth in bytes per second (bbr_bandwidth),
 * and the shortest round trip it keeps (bbr_min_rtt_us; 0 before the first
 * sample).
 *
 * With TCP_STATS_HAVE_TSQ: the bytes the devices hold of the connection
 * (tsq_held, TCP Small Queues), the bound a device's refusal set on
 * them as it has grown since (tsq_ceiling; 0: none), and the shift of the
 * pacing rate that gives the share a connection may keep queued
 * (tsq_rate_shift; 0 before a counted segment, 8 through a wireless
 * device, 10 through any other).
 */
struct tcp_stats_entry {
	uint32_t family;
	uint32_t state;
	uint32_t features;
	uint32_t backoff;
	uint8_t local_address[16];
	uint8_t remote_address[16];
	uint16_t local_port;
	uint16_t remote_port;
	uint32_t rtt_samples;
	uint32_t send_unacknowledged;
	uint32_t send_next;
	uint32_t send_window;
	uint32_t receive_next;
	uint32_t receive_window;
	uint32_t in_flight_bytes;
	uint32_t send_segments;
	uint32_t send_ring;
	uint32_t send_mss;
	uint32_t receive_mss;
	uint32_t reorder_segments;
	uint32_t receive_packets;
	uint32_t receive_bytes;
	uint32_t receive_limit_bytes;
	uint32_t cwnd;
	uint32_t ssthresh;
	uint32_t srtt_us;
	uint32_t rttvar_us;
	uint32_t rto_ms;
	uint32_t retransmit_in_ms;
	uint64_t segments_out;
	uint64_t segments_in;
	uint64_t data_segments_out;
	uint64_t data_bytes_out;
	uint64_t data_bytes_in;
	uint64_t retransmit_segments;
	uint64_t retransmit_bytes;
	uint64_t immediate_resends;
	uint64_t send_refused;
	uint64_t send_buffer_sleeps;
	uint64_t segment_send_failures;
	uint64_t acks_in;
	uint64_t duplicate_acks_in;
	uint64_t acks_outside;
	uint64_t zero_windows_in;
	uint64_t zero_windows_out;
	uint64_t window_updates_out;
	uint64_t old_segments_in;
	uint64_t out_of_order_in;
	uint64_t out_of_order_kept;
	uint64_t receive_refused;
	uint64_t fast_retransmits;
	uint32_t cc;
	uint32_t cubic_w_max_kb;
	uint32_t cubic_k_ms;
	uint32_t cwnd_state;
	uint64_t tlp_probes;
	uint64_t tlp_repairs;
	uint64_t rack_lost;
	uint64_t sack_recoveries;
	uint64_t undo_events;
	uint64_t spurious_rtos;
	uint64_t dsacks_in;
	uint64_t hystart_exits;
	uint64_t pacing_waits;
	uint64_t paws_drops;
	uint64_t pmtu_changes;
	uint32_t ecn_state;
	uint32_t bbr_state;
	uint64_t ce_in;
	uint64_t ce_delivered;
	uint64_t cwr_out;
	uint64_t ecn_cuts;
	uint64_t syncookies_sent;
	uint64_t syncookies_accepted;
	uint64_t syncookies_refused;
	uint64_t fastopen_cookies_sent;
	uint64_t fastopen_data_accepted;
	uint64_t fastopen_fallbacks;
	uint64_t tso_frames;
	uint64_t gro_merges;
	uint64_t bbr_bandwidth;
	uint32_t bbr_min_rtt_us;
	uint32_t reserved4;
	uint32_t tsq_held;
	uint32_t tsq_ceiling;
	uint32_t tsq_rate_shift;
	uint32_t reserved5;
};

_Static_assert(sizeof(struct tcp_stats_header) == 72U,
    "net.tcpstats header ABI must be identical on ILP32 and LP64");
_Static_assert(sizeof(struct tcp_stats_entry) == 552U,
    "net.tcpstats entry ABI must be identical on ILP32 and LP64");

/* Firmware RAM and actually managed RAM are distinct. */
#define MEMORY_STATS_VERSION 2U
struct memory_stats {
	uint32_t version;
	uint32_t boot_ranges_valid;
	uint64_t boot_range_count;
	uint64_t boot_usable_bytes;
	uint64_t boot_highest_end;
	uint64_t boot_usable_highest_end;
	uint64_t direct_mapped_bytes;
	uint64_t allocator_initial_bytes;
	uint64_t physical_managed_bytes;
	uint64_t physical_reserved_bytes;
	uint64_t physical_allocated_bytes;
	uint64_t physical_free_bytes;
	uint64_t boot_reclaim_bytes;
	uint64_t allocator_metadata_bytes;
	uint64_t allocator_scan_words;
	uint64_t allocator_max_extent_scan_words;
	uint64_t allocator_max_irqoff_cycles;
	uint32_t boot_memory_source;
	uint32_t reserved;
};

#define KERN_MSGBUF	1
#define KERN_MSGBUF_SIZE	2
#define KERN_MSGBUF_DROPPED	3
#define KERN_HOSTNAME	4
#define KERN_BOOT_FIRMWARE 5
#define KERN_BOOT_CONFIGURATION 6
#define KERN_BOOT_CONFIG_MATCHES 7
#define KERN_BOOT_ROOT_IMAGE 8
/* The login= boot parameter: "graphical", "console", or "" when it was not given. */
#define KERN_BOOT_LOGIN 9
/* The kmsg= boot parameter: "quiet", "console", or "" when it was not given. */
#define KERN_BOOT_KMSG 10
/*
 * kern.desktop_balancer: what the desktop thread balancer saw and did, as
 * one struct desktop_balancer_info.  Read-only.  Only a kernel built with
 * the balancer has it; others answer ENOENT.  A reader checks version and
 * struct_size: a later version only adds fields at the end.
 */
#define KERN_DESKTOP_BALANCER 11
/*
 * kern.proc: per-process information indexed by pid (-1 for the caller).
 * KERN_PROC_PATHNAME reports the executable's path, of the caller or of a
 * process with the caller's effective user, and of any process to the
 * superuser; KERN_PROC_STACK reports the initial thread's stack range as a
 * struct kern_proc_stack, of the caller only.  Anything else is ESRCH.
 */
#define KERN_PROC		12
#define KERN_PROC_PATHNAME	12
#define KERN_PROC_STACK		13
#define KERN_OSTYPE		14
#define KERN_OSRELEASE		15
#define KERN_OSVERSION		16
/* The base ABI version (int), the value of KERN_ABI_VERSION in <uapi/abi.h>. */
#define KERN_ABIVERSION		17
/* The line the kernel names the system with when it starts (string), as getty shows it over the login prompt. */
#define KERN_BANNER		18

/* The initial thread's stack bounds reported by KERN_PROC_STACK. */
struct kern_proc_stack {
	uint64_t stack_bottom;
	uint64_t stack_top;
	uint64_t guard_size;
};

_Static_assert(sizeof(struct kern_proc_stack) == 24U,
    "kern.proc.stack ABI must be identical on ILP32 and LP64");

/* The version of the kern.desktop_balancer layout. */
#define KERN_DESKTOP_BALANCER_VERSION		1U

/* The most CPUs the report describes; a machine with more lists the first ones. */
#define KERN_DESKTOP_BALANCER_CPU_MAX		64U

/* What the report says beyond its numbers, as bits of flags. */
#define KERN_DESKTOP_BALANCER_BUILT		0x1U	/* the kernel has the balancer */
#define KERN_DESKTOP_BALANCER_RUNNING		0x2U	/* its thread runs (not desktop_balancer=off) */
#define KERN_DESKTOP_BALANCER_HYBRID		0x4U	/* the CPUs are of two kinds */

/* The person at the machine, as the balancer sees it. */
#define KERN_DESKTOP_BALANCER_STATE_AWAY	0U	/* no input for a minute, or none since boot */
#define KERN_DESKTOP_BALANCER_STATE_QUIET	1U	/* input in the last minute */
#define KERN_DESKTOP_BALANCER_STATE_ACTIVE	2U	/* input in the last seconds */

/* The rules, in the order they are tried, which index rule_threads. */
#define KERN_DESKTOP_BALANCER_RULE_NICE_FAST	0U	/* nice below zero: a fast core */
#define KERN_DESKTOP_BALANCER_RULE_NICE_EFFICIENT 1U	/* nice above zero: an efficient core */
#define KERN_DESKTOP_BALANCER_RULE_BUSY		2U	/* computing without system calls */
#define KERN_DESKTOP_BALANCER_RULE_PRESENTER	3U	/* its process puts images on a display */
#define KERN_DESKTOP_BALANCER_RULE_GPU		4U	/* its process puts work on a GPU */
#define KERN_DESKTOP_BALANCER_RULE_TERMINAL	5U	/* its process has a terminal, someone is there */
#define KERN_DESKTOP_BALANCER_RULE_OTHER	6U
#define KERN_DESKTOP_BALANCER_RULES		8U	/* room for one more */

/* The kinds of CPU, as core reports them. */
#define KERN_DESKTOP_BALANCER_CORE_ANY		0U	/* of no known kind */
#define KERN_DESKTOP_BALANCER_CORE_FAST		1U
#define KERN_DESKTOP_BALANCER_CORE_EFFICIENT	2U

/*
 * One CPU as the balancer described it to the scheduler: its kind, whether
 * the hardware lets it be used, its speed with its SMT sibling idle and
 * busy (0..1000, comparable across kinds), and the core it belongs to (the
 * number of the core's first CPU).
 */
struct desktop_balancer_cpu_info {
	uint8_t core;
	uint8_t usable;
	uint16_t rank;
	uint16_t sibling_rank;
	uint16_t core_group;
};

/*
 * The balancer's report: whether it is built and runs and the CPUs are of
 * two kinds, what the person is doing, its looks (how many, the longest
 * and their total time), how many threads each rule took at the last
 * look, the scheduler's counters of what it did with the hints, the moves
 * the balancer asked for that the scheduler took or refused, and the CPUs.
 * Every field has a fixed width, so one layout serves ILP32 and LP64
 * processes.
 */
struct desktop_balancer_info {
	uint32_t version;
	uint32_t struct_size;
	uint32_t flags;
	uint32_t state;
	uint64_t passes;
	uint64_t pass_ns_max;
	uint64_t pass_ns_total;
	uint32_t rule_threads[KERN_DESKTOP_BALANCER_RULES];
	uint64_t hints;
	uint64_t moves;
	uint64_t refused;
	uint64_t handoffs;
	uint64_t handoff_retries;
	uint64_t handoff_failures;
	uint64_t starved;
	uint64_t kernel_held;
	uint64_t places;
	uint64_t places_refused;
	uint64_t reserved[6];
	uint32_t cpu_count;
	uint32_t reserved_cpu;
	struct desktop_balancer_cpu_info cpus[KERN_DESKTOP_BALANCER_CPU_MAX];
};

_Static_assert(sizeof(struct desktop_balancer_cpu_info) == 8U,
    "kern.desktop_balancer CPU ABI must be identical on ILP32 and LP64");
_Static_assert(sizeof(struct desktop_balancer_info) == 720U,
    "kern.desktop_balancer ABI must be identical on ILP32 and LP64");
#define ROOT_IMAGE_VERSION 1U
#define ROOT_IMAGE_OVERLAY 1U
#define ROOT_IMAGE_MOUNTED 2U
#define ROOT_IMAGE_READ_ONLY 4U
#define ROOT_IMAGE_LOOP_READ_ONLY 8U

/* One live root/lower/loop observation; zero flags denotes a native root. */
struct root_image_info {
	uint32_t version;
	uint32_t flags;
	uint64_t loop_device;
	uint64_t backing_device;
	uint64_t backing_inode;
	uint64_t backing_bytes;
};
#define KERN_HOST_NAME_MAX	64U

struct bufcache_stats {
	uint64_t max_bytes;
	uint64_t current_bytes;
	uint64_t data_bytes;
	uint64_t metadata_bytes;
	uint64_t dirty_bytes;
	uint64_t buffers;
	uint64_t hits;
	uint64_t misses;
	uint64_t read_bios;
	uint64_t write_bios;
	uint64_t evictions;
	uint64_t waits;
	uint64_t writeback_errors;
	uint64_t capacity_failures;
	uint64_t physical_failures;
};

#endif
