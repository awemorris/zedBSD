/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sysctl tree.
 *
 * The kernel exposes a fixed set of leaves: CPU counts, the message buffer,
 * the host name, and the buffer cache knobs.  The meta operations translate
 * between names and object identifiers and enumerate the leaves.
 */

#include "kern/sysctl.h"
#include "kern/boot.h"
#include "kern/boot-banner.h"
#include "kern/vfs.h"
#include "kern/buf.h"
#include "kern/io-stats.h"
#include "kern/cache-memory.h"
#include "kern/writeback.h"
#include "kern/readahead.h"
#include "kern/mount.h"
#include "kern/klog.h"
#include "kern/lock.h"
#include "kern/sched.h"
#include "kern/clock.h"
#include "kern/net/tcp-socket.h"
#include "kern/desktop-balancer.h"
#include "kern/process.h"
#include "kern/thread.h"
#include "kern/vmspace.h"
#include "kern/exec-stack.h"
#include "kern/cred.h"
#include <kern/kcrt.h>
#include <kern/kmem.h>
#include <kern/os-name.h>
#include <kern/pmem.h>

#include <uapi/errno.h>
#include <hal/hal.h>
#include <stdint.h>
#include <uapi/sysctl.h>
#include <uapi/abi.h>

#if defined(__has_include)
#if __has_include(<kern-build-id.h>)
#include <kern-build-id.h>
#endif
#endif

#ifndef ZEDBSD_VERSION
#define ZEDBSD_VERSION "unknown"
#endif

/* The value of a macro as a string. */
#define KERN_TEXT(token)	#token
#define KERN_NUMBER(macro)	KERN_TEXT(macro)

/*
 * The compiler that built this file, and so the kernel, from the compiler's
 * own macros: its name and version.  zcc's version has no patch level.  The
 * name is left out for a compiler that defines none of these.
 */
#if defined(__ZCC__)
#define KERN_COMPILER	"zcc-" KERN_NUMBER(__ZCC_MAJOR__) "." KERN_NUMBER(__ZCC_MINOR__)
#elif defined(__clang__)
#define KERN_COMPILER	"clang-" KERN_NUMBER(__clang_major__) "." KERN_NUMBER(__clang_minor__) "." KERN_NUMBER(__clang_patchlevel__)
#elif defined(__GNUC__)
#define KERN_COMPILER	"gcc-" KERN_NUMBER(__GNUC__) "." KERN_NUMBER(__GNUC_MINOR__) "." KERN_NUMBER(__GNUC_PATCHLEVEL__)
#endif

static const char kern_ostype[] = ZEDBSD_OS_NAME;
static const char kern_osrelease[] = ZEDBSD_VERSION;

/*
 * kern.osversion, which uname reports as the version, cut to the 64 bytes it
 * holds.  The commit and date come before the compiler, so a long
 * ZEDBSD_VERSION cuts the compiler first.  sysinst finds this string in a
 * kernel file by its shape: three words after the name, so no space joins the
 * compiler to the date.
 */
#if defined(ZEDBSD_BUILD_ID) && defined(KERN_COMPILER)
static const char kern_osversion[] = ZEDBSD_OS_NAME " " ZEDBSD_VERSION " (" ZEDBSD_BUILD_ID "/" KERN_COMPILER ")";
#elif defined(ZEDBSD_BUILD_ID)
static const char kern_osversion[] = ZEDBSD_OS_NAME " " ZEDBSD_VERSION " (" ZEDBSD_BUILD_ID ")";
#elif defined(KERN_COMPILER)
static const char kern_osversion[] = ZEDBSD_OS_NAME " " ZEDBSD_VERSION " (" KERN_COMPILER ")";
#else
static const char kern_osversion[] = ZEDBSD_OS_NAME " " ZEDBSD_VERSION;
#endif

#define SYSCTL_NAME_MAX 64U

/* The most drivers whose held devices hw.gpu.start answers for. */
#define GPU_START_DRIVERS_MAX	4U

struct sysctl_leaf {
	int oid[3];
	unsigned oidlen;
	const char *name;
};

static const struct sysctl_leaf leaves[] = {
	{{ CTL_HW, HW_NCPU, 0 }, 2, "hw.ncpu"},
	{{ CTL_HW, HW_NCPUONLINE, 0 }, 2, "hw.ncpuonline"},
	{{ CTL_HW, HW_MEMORY_STATS, 0 }, 2, "hw.memory.stats"},
	{{ CTL_HW, HW_GPU_ATTACHING, 0 }, 2, "hw.gpu.attaching"},
	{{ CTL_HW, HW_GPU_START, 0 }, 2, "hw.gpu.start"},
	{{ CTL_HW, HW_USB_TRACE, 0 }, 2, "hw.usb.trace"},
	{{ CTL_HW, HW_CPUTIMES, 0 }, 2, "hw.cputimes"},
	{{ CTL_HW, HW_DISKSTATS, 0 }, 2, "hw.diskstats"},
	{{ CTL_HW, HW_GPUTELEMETRY, 0 }, 2, "hw.gputelemetry"},
	{{ CTL_HW, HW_GPU_STAGES, 0 }, 2, "hw.gpu.powervr.stages"},
	{{ CTL_HW, HW_TRYBOOT, 0 }, 2, "hw.tryboot"},
	{{ CTL_HW, HW_GPU_V3D_POOL, 0 }, 2, "hw.gpu.v3d.pool"},
	{{ CTL_HW, HW_FDT, 0 }, 2, "hw.fdt"},
	{{ CTL_KERN, KERN_MSGBUF, 0 }, 2, "kern.msgbuf"},
	{{ CTL_KERN, KERN_MSGBUF_SIZE, 0 }, 2, "kern.msgbuf_size"},
	{{ CTL_KERN, KERN_MSGBUF_DROPPED, 0 }, 2, "kern.msgbuf_dropped"},
	{{ CTL_KERN, KERN_HOSTNAME, 0 }, 2, "kern.hostname"},
	{{ CTL_KERN, KERN_OSTYPE, 0 }, 2, "kern.ostype"},
	{{ CTL_KERN, KERN_OSRELEASE, 0 }, 2, "kern.osrelease"},
	{{ CTL_KERN, KERN_OSVERSION, 0 }, 2, "kern.osversion"},
	{{ CTL_KERN, KERN_ABIVERSION, 0 }, 2, "kern.abiversion"},
	{{ CTL_KERN, KERN_BANNER, 0 }, 2, "kern.banner"},
	{{ CTL_KERN, KERN_BOOT_FIRMWARE, 0 }, 2, "kern.boot.firmware_partition"},
	{{ CTL_KERN, KERN_BOOT_CONFIGURATION, 0 }, 2, "kern.boot.config_partition"},
	{{ CTL_KERN, KERN_BOOT_CONFIG_MATCHES, 0 }, 2, "kern.boot.config_matches"},
	{{ CTL_KERN, KERN_BOOT_ROOT_IMAGE, 0 }, 2, "kern.boot.root_image"},
	{{ CTL_KERN, KERN_BOOT_LOGIN, 0 }, 2, "kern.boot.login"},
	{{ CTL_KERN, KERN_BOOT_KMSG, 0 }, 2, "kern.boot.kmsg"},
#if CONFIG_KERN_DESKTOP_BALANCER
	{{ CTL_KERN, KERN_DESKTOP_BALANCER, 0 }, 2, "kern.desktop_balancer"},
#endif
	{{ CTL_NET, NET_TCPSTATS, 0 }, 2, "net.tcpstats"},
	{{ CTL_NET, NET_TCP, NET_TCP_CONGESTION }, 3, "net.tcp.congestion"},
	{{ CTL_NET, NET_TCP, NET_TCP_RACK }, 3, "net.tcp.rack"},
	{{ CTL_NET, NET_TCP, NET_TCP_FRTO }, 3, "net.tcp.frto"},
	{{ CTL_NET, NET_TCP, NET_TCP_SLOW_START_AFTER_IDLE }, 3, "net.tcp.slow_start_after_idle"},
	{{ CTL_NET, NET_TCP, NET_TCP_PACING }, 3, "net.tcp.pacing"},
	{{ CTL_NET, NET_TCP, NET_TCP_HYSTART }, 3, "net.tcp.hystart"},
	{{ CTL_NET, NET_TCP, NET_TCP_TIMESTAMPS }, 3, "net.tcp.timestamps"},
	{{ CTL_NET, NET_TCP, NET_TCP_PMTUD }, 3, "net.tcp.pmtud"},
	{{ CTL_NET, NET_TCP, NET_TCP_PMTUD_BLACKHOLE }, 3, "net.tcp.pmtud_blackhole"},
	{{ CTL_NET, NET_TCP, NET_TCP_ECN }, 3, "net.tcp.ecn"},
	{{ CTL_NET, NET_TCP, NET_TCP_SYNCOOKIES }, 3, "net.tcp.syncookies"},
	{{ CTL_NET, NET_TCP, NET_TCP_FASTOPEN }, 3, "net.tcp.fastopen"},
#if CONFIG_TCP_TEST_LOSS
	{{ CTL_NET, NET_TCP, NET_TCP_TEST_LOSS }, 3, "net.tcp.test_loss"},
#endif
	{{ CTL_VFS, VFS_BUFCACHE, VFS_BUFCACHE_MAX_BYTES }, 3,
	 "vfs.bufcache.max_bytes"},
	{{ CTL_VFS, VFS_BUFCACHE, VFS_BUFCACHE_CURRENT_BYTES }, 3,
	 "vfs.bufcache.current_bytes"},
	{{ CTL_VFS, VFS_BUFCACHE, VFS_BUFCACHE_DIRTY_BYTES }, 3,
	 "vfs.bufcache.dirty_bytes"},
	{{ CTL_VFS, VFS_BUFCACHE, VFS_BUFCACHE_STATS }, 3,
	 "vfs.bufcache.stats"},
	{{ CTL_VFS, VFS_IO, VFS_IO_STATS }, 3, "vfs.io.stats"},
	{{ CTL_VFS, VFS_CACHE_MEMORY, VFS_CACHE_MEMORY_STATS }, 3, "vfs.cache_memory.stats"},
	{{ CTL_VFS, VFS_CACHE_MEMORY, VFS_CACHE_MEMORY_TARGET }, 3, "vfs.cache_memory.target_bytes"},
	{{ CTL_VFS, VFS_READAHEAD, VFS_READAHEAD_STATS }, 3, "vfs.readahead.stats"},
	{{ CTL_VFS, VFS_WRITEBACK, VFS_WRITEBACK_STATS }, 3, "vfs.writeback.stats"},
	{{ CTL_VFS, VFS_WRITEBACK, VFS_WRITEBACK_CONTROL }, 3, "vfs.writeback.control"},
};

static struct spinlock hostname_lock;

/*
 * How many GPU devices a driver has attached but not yet published a node
 * for or given up on (hw.gpu.attaching).
 *
 * A driver that finishes its bring-up after the attach (the i915 starts its
 * device on a worker) counts the device from the attach, which comes before
 * init, until its node is published or its start has failed.  The graphical
 * login waits for /dev/gpu0 only while this is nonzero, so a machine without
 * such a device falls back to the console at once.  It is changed only by
 * atomic operations and never goes below zero.
 */
static atomic_uint_t gpu_attaching;

/*
 * The operations behind hw.gpu.start, one table per driver that offers a
 * start root can ask for, and how many of the slots are used.
 *
 * Each driver adds its table once on the boot thread while it registers,
 * before user space runs, so a sysctl call never sees the list change.  The
 * tables stay for the whole kernel lifetime; zero used slots means no driver
 * holds devices.
 */
static const struct kern_gpu_start_ops *gpu_start_ops[GPU_START_DRIVERS_MAX];
static unsigned gpu_start_ops_count;

/*
 * The operations behind hw.tryboot, or NULL on a board without a trial
 * boot.  Installed once by the firmware driver, before the first sysctl
 * call can need them, and kept for the kernel's lifetime.
 */
static const struct kern_tryboot_ops *tryboot_ops;

/*
 * The function behind hw.gpu.powervr.stages, or NULL without the driver.
 * Installed once on the boot thread before user space runs, like the
 * tables in gpu_start_ops.
 */
static kern_gpu_stages_read_t gpu_stages_read;

/*
 * The function behind hw.gpu.v3d.pool, or NULL before the driver installs
 * it.  Installed once, which may be while user space runs (a GPU that root
 * starts), so it is stored with release order and read with acquire order.
 */
static kern_gpu_pool_read_t gpu_pool_read;

/*
 * The function that counts a process's GPU memory, or NULL before a GPU
 * registers.  Stored with release order and read with acquire order, since
 * a GPU may register while user space runs.
 */
static kern_gpu_memory_read_t gpu_memory_read;

/*
 * The HW_USB_TRACE_ bits of hw.usb.trace: which USB transfers the drivers
 * describe in the kernel log.  0 from boot; only the superuser changes it,
 * through the sysctl, and the drivers read it at each transfer.
 */
static volatile uint64_t usb_trace;
static char hostname[KERN_HOST_NAME_MAX + 1U] = "zedbsd";

/* The most GPUs hw.gputelemetry lists. */
#define GPU_TELEMETRY_MAX	8U

/* One GPU hw.gputelemetry lists: its driver's name, the function that reads it, and its context. */
struct gpu_telemetry_source {
	char driver[16];
	kern_gpu_telemetry_read_t read;
	void *context;
};

/*
 * The GPUs hw.gputelemetry lists.
 *
 * A driver appends one under gpu_telemetry_lock and publishes it by raising
 * gpu_telemetry_count with release; a reader loads the count with acquire
 * and reads the sources below it without the lock.  Nothing is ever taken
 * out: a source and its context live as long as the kernel.
 */
static struct gpu_telemetry_source gpu_telemetry_sources[GPU_TELEMETRY_MAX];
static atomic_uint_t gpu_telemetry_count;
static struct spinlock gpu_telemetry_lock;

/*
 * The maximum flattened device tree size exported through hw.fdt.
 * Matches SYSCALL_SYSCTL_OUTPUT_MAX in src/kern/syscall.c (1 MiB).
 */
#define SYSCTL_FDT_MAX		(1U * 1024U * 1024U)
#define SYSCTL_FDT_HEADER_SIZE	40U
#define SYSCTL_FDT_MAGIC	0xd00dfeedU
#define SYSCTL_FDT_OLDEST_VER	17U
#define SYSCTL_FDT_MAX_DEPTH	32U
#define SYSCTL_FDT_BEGIN_NODE	1U
#define SYSCTL_FDT_END_NODE	2U
#define SYSCTL_FDT_PROP		3U
#define SYSCTL_FDT_NOP		4U
#define SYSCTL_FDT_END		9U

static int sysctl_gpu_start(void *oldp, size_t *oldlenp, const void *newp, size_t newlen, int superuser);
static int sysctl_usb_trace(void *oldp, size_t *oldlenp, const void *newp, size_t newlen, int superuser);
static int sysctl_tryboot(void *oldp, size_t *oldlenp, const void *newp, size_t newlen, int superuser);
static int sysctl_cputimes(void *oldp, size_t *oldlenp, const void *newp, size_t newlen);
static int sysctl_diskstats(void *oldp, size_t *oldlenp, const void *newp, size_t newlen);
static int sysctl_tcpstats(void *oldp, size_t *oldlenp, const void *newp, size_t newlen, int superuser);
static int sysctl_tcp_congestion(void *oldp, size_t *oldlenp, const void *newp, size_t newlen, int superuser);
static int sysctl_tcp_switch(int name, void *oldp, size_t *oldlenp, const void *newp, size_t newlen, int superuser);
#if CONFIG_TCP_TEST_LOSS
static int sysctl_tcp_test_loss(void *oldp, size_t *oldlenp, const void *newp, size_t newlen, int superuser);
#endif
static int sysctl_gputelemetry(void *oldp, size_t *oldlenp, const void *newp, size_t newlen);
static int sysctl_writeback(const int *name, void *oldp, size_t *oldlenp, const void *newp, size_t newlen, int superuser);
static int oid_compare(const int *a, unsigned alen, const int *b, unsigned blen);
static const struct sysctl_leaf *find_oid(const int *oid, unsigned oidlen);
static int sysctl_output(void *oldp, size_t *oldlenp, const void *value, size_t size);
static int sysctl_banner(void *oldp, size_t *oldlenp);
static int sysctl_process_path(struct process *caller, pid_t pid, void *oldp, size_t *oldlenp);
static int sysctl_gpu_stages(void *oldp, size_t *oldlenp, const void *newp, size_t newlen);
static int sysctl_gpu_pool(void *oldp, size_t *oldlenp, const void *newp, size_t newlen);
static uint32_t sysctl_fdt_be32(const uint8_t *bytes);
static int sysctl_fdt_sanitize(uint8_t *blob, size_t size);
static int sysctl_fdt_handoff(uint64_t *physical_address, size_t *limit);
static int sysctl_fdt(void *oldp, size_t *oldlenp, const void *newp, size_t newlen);
static int sysctl_boot_parameter(enum kern_boot_parameter_key key, void *oldp, size_t *oldlenp, const void *newp, size_t newlen);
static int sysctl_meta(int operation, void *oldp, size_t *oldlenp, const void *newp, size_t newlen);
#if CONFIG_KERN_DESKTOP_BALANCER
static int sysctl_desktop_balancer(void *oldp, size_t *oldlenp, const void *newp, size_t newlen);
#endif

/*
 * Initializes the host name lock.
 */
void
sysctl_init(
	void)
{
	spin_init(&hostname_lock, LOCK_RANK_DEVICE, "hostname");
	spin_init(&gpu_telemetry_lock, LOCK_RANK_DEVICE, "gpu telemetry");
}

/*
 * Reports the kernel's identification, the text kern.osversion gives.
 */
const char *
sysctl_kernel_version(
	void)
{
	/* The constant string of this build. */
	return kern_osversion;
}

/* Gives kern.banner, the line of the banner that names the system. */
static int
sysctl_banner(
	void *oldp,
	size_t *oldlenp)
{
	char banner[KERN_BOOT_BANNER_LINE_MAX];
	size_t length;
	int error;

	/* The line with its NUL. */
	length = kern_boot_banner_line(banner, sizeof(banner));
	error = sysctl_output(oldp, oldlenp, banner, length + 1U);
	return error;
}

/*
 * Lists a GPU in hw.gputelemetry: its driver's name, the
 * function that reads it and its context, which live as long as the
 * kernel.  A context already listed is not listed again.  Returns 0, or
 * ENOSPC when the list is full, EINVAL without a function.
 */
int
kern_gpu_telemetry_register(
	const char *driver,
	kern_gpu_telemetry_read_t read,
	void *context)
{
	struct gpu_telemetry_source *source;
	unsigned long irq;
	unsigned count;
	unsigned index;
	size_t length;

	/* A source needs its function. */
	if (read == NULL || driver == NULL)
		return EINVAL;

	/* Appended under the lock, published by the count. */
	irq = spin_lock_irqsave(&gpu_telemetry_lock);

	/* A context already listed stays as it is. */
	count = atomic_load_acquire(&gpu_telemetry_count);
	for (index = 0; index < count; index++) {
		if (gpu_telemetry_sources[index].context == context) {
			spin_unlock_irqrestore(&gpu_telemetry_lock, irq);
			return 0;
		}
	}

	/* A full list. */
	if (count >= GPU_TELEMETRY_MAX) {
		spin_unlock_irqrestore(&gpu_telemetry_lock, irq);
		return ENOSPC;
	}

	/* The new source, whole before the count shows it. */
	source = &gpu_telemetry_sources[count];
	kern_memset(source, 0, sizeof(*source));
	length = kern_strlen(driver);
	if (length > sizeof(source->driver) - 1U)
		length = sizeof(source->driver) - 1U;
	kern_memcpy(source->driver, driver, length);
	source->read = read;
	source->context = context;
	atomic_store_release(&gpu_telemetry_count, count + 1U);

	/* Another driver may list its GPU now. */
	spin_unlock_irqrestore(&gpu_telemetry_lock, irq);

	/* Succeeded: the GPU is listed. */
	return 0;
}

/*
 * Counts a GPU device whose driver has attached it and will publish its node
 * later.
 */
void
kern_gpu_attach_begin(
	void)
{
	/* One more device is on its way to a published node. */
	(void)atomic_fetch_add_relaxed(&gpu_attaching, 1U);

	/* Notes when it began, against when it ends. */
	kern_log_boot_step("a GPU device began attaching");
}

/*
 * Uncounts a GPU device whose node is now published or never will be.
 *
 * Each call matches one kern_gpu_attach_begin(); an unmatched call leaves
 * the count at zero.
 */
void
kern_gpu_attach_end(
	void)
{
	unsigned expected;
	int exchanged;

	/* Takes one device off the count, unless the count is already zero. */
	expected = atomic_load_acquire(&gpu_attaching);
	while (expected != 0U) {
		exchanged = atomic_compare_exchange(&gpu_attaching, &expected, expected - 1U);
		if (exchanged)
			break;
	}

	/* Notes when a GPU's node came (or its driver gave up), which the graphical login waits for. */
	kern_log_boot_step("a GPU device finished attaching");
	kern_log_console_report("a GPU device finished attaching");
}

/*
 * Reports which USB transfers the kernel log describes.
 */
uint64_t
kern_usb_trace(
	void)
{
	uint64_t bits;

	/* The bits root set last. */
	bits = atomic_u64_load_acquire(&usb_trace);

	/* Succeeded: the bits. */
	return bits;
}

/*
 * Adds a driver's operations to those behind hw.gpu.start.
 */
void
kern_gpu_start_ops_set(
	const struct kern_gpu_start_ops *ops)
{
	unsigned index;

	/* A driver that registers twice keeps its one place. */
	for (index = 0U; index < gpu_start_ops_count; index++) {
		if (gpu_start_ops[index] == ops)
			return;
	}

	/* A driver past the limit is left out; its devices then start by themselves only. */
	if (gpu_start_ops_count >= GPU_START_DRIVERS_MAX) {
		kern_logf("sysctl: hw.gpu.start: more than %u drivers hold devices; one is left out\n",
		    GPU_START_DRIVERS_MAX);
		return;
	}

	/* Publishes the driver's operations for every later sysctl call. */
	gpu_start_ops[gpu_start_ops_count] = ops;
	gpu_start_ops_count++;
}

/*
 * Installs the operations behind hw.tryboot.
 */
void
kern_tryboot_ops_set(
	const struct kern_tryboot_ops *ops)
{
	/* Publishes the firmware driver's operations for every later sysctl call. */
	tryboot_ops = ops;
}

/*
 * Installs the function behind hw.gpu.powervr.stages.
 */
void
kern_gpu_stages_set(
	kern_gpu_stages_read_t read)
{
	/* Publishes the driver's function for every later sysctl call. */
	gpu_stages_read = read;
}

/*
 * Installs the function behind hw.gpu.v3d.pool.
 */
void
kern_gpu_pool_set(
	kern_gpu_pool_read_t read)
{
	/* Publishes the driver's function for every later sysctl call. */
	__atomic_store_n(&gpu_pool_read, read, __ATOMIC_RELEASE);
}

/*
 * Installs the function that counts a process's GPU memory.
 */
void
kern_gpu_memory_set(
	kern_gpu_memory_read_t read)
{
	/* Publishes the framework's function for every later question. */
	__atomic_store_n(&gpu_memory_read, read, __ATOMIC_RELEASE);
}

/*
 * Counts a process's GPU memory.
 */
int
kern_gpu_memory_read(
	int32_t pid,
	struct kern_gpu_memory *memory)
{
	kern_gpu_memory_read_t read;
	int known;

	/* Without a GPU nothing is known. */
	kern_memset(memory, 0, sizeof(*memory));
	read = __atomic_load_n(&gpu_memory_read, __ATOMIC_ACQUIRE);
	if (read == NULL)
		return 0;

	/* Asks the framework; an answer that is not whole is not given. */
	known = read(pid, memory);
	if (!known)
		kern_memset(memory, 0, sizeof(*memory));

	/* 1 when every GPU the process uses told. */
	return known;
}

/*
 * Reads or writes one sysctl leaf.
 *
 * Reads follow the usual protocol: with oldp NULL the required size is
 * reported, otherwise the value is copied when it fits.  Writes need the
 * superuser and an exact value size.
 */
int
kern_sysctl(
	const int *name,
	unsigned namelen,
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen,
	int superuser)
{
	struct bufcache_stats stats;
	struct io_stats io_stats;
	struct cache_memory_stats cache_memory;
	struct readahead_report readahead;
	struct memory_stats memory;
	struct root_image_info root_image;
	struct hal_memstat hal_memory;
	const char *new_name;
	uint64_t value;
	uint32_t cpus;
	uint32_t attaching;
	int abi_version;
	unsigned long irq;
	size_t length;
	size_t i;
	size_t capacity;
	size_t needed;
	int error;

	/* Rejects an empty or overlong object identifier. */
	if (name == NULL || namelen == 0 || namelen > CTL_MAXNAME)
		return EINVAL;

	/* Routes the meta operations. */
	if (namelen == 2 && name[0] == CTL_SYSCTL) {
		error = sysctl_meta(name[1], oldp, oldlenp, newp, newlen);
		return error;
	}

	/* Reports the CPU count for both hardware leaves. */
	if (namelen == 2 &&
	    name[0] == CTL_HW &&
	    (name[1] == HW_NCPU || name[1] == HW_NCPUONLINE)) {
		cpus = hal_cpu_count();
		if (newp != NULL || newlen != 0)
			return EPERM;
		error = sysctl_output(oldp, oldlenp, &cpus, sizeof(cpus));
		return error;
	}

	/* Reports the GPU devices whose node the graphical login may still wait for. */
	if (namelen == 2 && name[0] == CTL_HW && name[1] == HW_GPU_ATTACHING) {
		if (newp != NULL || newlen != 0)
			return EPERM;
		attaching = atomic_load_acquire(&gpu_attaching);
		error = sysctl_output(oldp, oldlenp, &attaching, sizeof(attaching));
		return error;
	}

	/* Reports or starts the GPU devices a driver holds for root's start. */
	if (namelen == 2 && name[0] == CTL_HW && name[1] == HW_GPU_START) {
		error = sysctl_gpu_start(oldp, oldlenp, newp, newlen, superuser);
		return error;
	}

	/* Reports or sets whether the next reset boots the trial configuration. */
	if (namelen == 2 && name[0] == CTL_HW && name[1] == HW_TRYBOOT) {
		error = sysctl_tryboot(oldp, oldlenp, newp, newlen, superuser);

		/* Reports why the request could not be read or written. */
		if (error != 0)
			return error;

		/* Succeeded: the request is reported and any new one is in force. */
		return 0;
	}

	/* Reports or sets which USB transfers the log describes. */
	if (namelen == 2 && name[0] == CTL_HW && name[1] == HW_USB_TRACE) {
		error = sysctl_usb_trace(oldp, oldlenp, newp, newlen, superuser);

		/* Reports why the setting could not be read or written. */
		if (error != 0)
			return error;

		/* Succeeded: the setting is reported and any new one is in force. */
		return 0;
	}

	/* Reports each CPU's ticks by what it was doing. */
	if (namelen == 2 && name[0] == CTL_HW && name[1] == HW_CPUTIMES) {
		error = sysctl_cputimes(oldp, oldlenp, newp, newlen);
		return error;
	}

	/* Reports each physical disk's work. */
	if (namelen == 2 && name[0] == CTL_HW && name[1] == HW_DISKSTATS) {
		error = sysctl_diskstats(oldp, oldlenp, newp, newlen);
		return error;
	}

	/* Reports each TCP socket's state and counts. */
	if (namelen == 2 && name[0] == CTL_NET && name[1] == NET_TCPSTATS) {
		error = sysctl_tcpstats(oldp, oldlenp, newp, newlen, superuser);
		return error;
	}

	/* Reports or sets the congestion control new TCP sockets start with. */
	if (namelen == 3 && name[0] == CTL_NET && name[1] == NET_TCP && name[2] == NET_TCP_CONGESTION) {
		error = sysctl_tcp_congestion(oldp, oldlenp, newp, newlen, superuser);
		return error;
	}

	/* Reports or sets one of TCP's switches, numbered from net.tcp.rack on (TCP refuses a number it has none for). */
	if (namelen == 3 && name[0] == CTL_NET && name[1] == NET_TCP && name[2] >= NET_TCP_RACK) {
		error = sysctl_tcp_switch(name[2], oldp, oldlenp, newp, newlen, superuser);
		return error;
	}

#if CONFIG_TCP_TEST_LOSS
	/* Reports or sets a test kernel's TCP loss rule. */
	if (namelen == 3 && name[0] == CTL_NET && name[1] == NET_TCP && name[2] == NET_TCP_TEST_LOSS) {
		error = sysctl_tcp_test_loss(oldp, oldlenp, newp, newlen, superuser);
		return error;
	}
#endif

	/* Reports each GPU's work as its driver keeps it. */
	if (namelen == 2 && name[0] == CTL_HW && name[1] == HW_GPUTELEMETRY) {
		error = sysctl_gputelemetry(oldp, oldlenp, newp, newlen);
		return error;
	}

	/* Reports how far the PowerVR driver has come, as its text. */
	if (namelen == 2 && name[0] == CTL_HW && name[1] == HW_GPU_STAGES) {
		error = sysctl_gpu_stages(oldp, oldlenp, newp, newlen);
		return error;
	}

	/* Reports what the VideoCore driver's buffer pool holds, as its text. */
	if (namelen == 2 && name[0] == CTL_HW && name[1] == HW_GPU_V3D_POOL) {
		error = sysctl_gpu_pool(oldp, oldlenp, newp, newlen);
		return error;
	}

	/* Reports the boot flattened device tree with RNG seeds zeroed. */
	if (namelen == 2 && name[0] == CTL_HW && name[1] == HW_FDT) {
		error = sysctl_fdt(oldp, oldlenp, newp, newlen);
		return error;
	}

	/* Distinguishes reported RAM from the allocator's address span. */
	if (namelen == 2 && name[0] == CTL_HW && name[1] == HW_MEMORY_STATS) {
		if (newp != NULL || newlen != 0)
			return EPERM;
		kern_memset(&hal_memory, 0, sizeof(hal_memory));
		hal_get_memstat(&hal_memory);
		kern_memset(&memory, 0, sizeof(memory));
		memory.version = MEMORY_STATS_VERSION;
		memory.boot_ranges_valid = hal_memory.boot_ranges_valid;
		memory.boot_range_count = hal_memory.boot_range_count;
		memory.boot_usable_bytes = hal_memory.boot_usable_bytes;
		memory.boot_highest_end = hal_memory.boot_highest_end;
		memory.boot_usable_highest_end = hal_memory.boot_usable_highest_end;
		memory.direct_mapped_bytes = hal_memory.direct_mapped_bytes;
		memory.allocator_initial_bytes = hal_memory.allocator_initial_bytes;
		memory.boot_reclaim_bytes = hal_memory.boot_reclaim_bytes;
		memory.allocator_metadata_bytes = hal_memory.allocator_metadata_bytes;
		memory.allocator_scan_words = hal_memory.allocator_scan_words;
		memory.allocator_max_extent_scan_words = hal_memory.allocator_max_extent_scan_words;
		memory.allocator_max_irqoff_cycles = hal_memory.allocator_max_irqoff_cycles;
		memory.boot_memory_source = hal_memory.boot_memory_source;
		memory.physical_managed_bytes = hal_memory.physical_total;
		memory.physical_reserved_bytes = hal_memory.physical_reserved;
		memory.physical_allocated_bytes = hal_memory.physical_allocated;
		memory.physical_free_bytes = hal_memory.physical_free;
		return sysctl_output(oldp, oldlenp, &memory, sizeof(memory));
	}

	/* Root-image admission reads current referenced objects, not boot text. */
	if (namelen == 2 && name[0] == CTL_KERN && name[1] == KERN_BOOT_ROOT_IMAGE) {
		if (newp != NULL || newlen != 0)
			return EPERM;
		error = kern_vfs_root_image_info(&root_image);
		if (error != 0)
			return error;
		return sysctl_output(oldp, oldlenp, &root_image, sizeof(root_image));
	}

	/* The login= boot parameter, for the graphical login's sessiond and init's order of the services. */
	if (namelen == 2 && name[0] == CTL_KERN && name[1] == KERN_BOOT_LOGIN) {
		error = sysctl_boot_parameter(KERN_BOOT_PARAMETER_LOGIN, oldp, oldlenp, newp, newlen);

		/* Reports why the parameter could not be given. */
		if (error != 0)
			return error;

		/* Succeeded: the parameter, or its size, is the caller's. */
		return 0;
	}

	/* The kmsg= boot parameter, for init's order of the services. */
	if (namelen == 2 && name[0] == CTL_KERN && name[1] == KERN_BOOT_KMSG) {
		error = sysctl_boot_parameter(KERN_BOOT_PARAMETER_KMSG, oldp, oldlenp, newp, newlen);

		/* Reports why the parameter could not be given. */
		if (error != 0)
			return error;

		/* Succeeded: the parameter, or its size, is the caller's. */
		return 0;
	}

#if CONFIG_KERN_DESKTOP_BALANCER
	/* Reports what the desktop thread balancer saw and did. */
	if (namelen == 2 && name[0] == CTL_KERN && name[1] == KERN_DESKTOP_BALANCER) {
		error = sysctl_desktop_balancer(oldp, oldlenp, newp, newlen);

		/* Reports why the report could not be given. */
		if (error != 0)
			return error;

		/* Succeeded: the report, or its size, is the caller's. */
		return 0;
	}

#endif
	/* Reports retained loader identities independently from boot parameters. */
	if (namelen == 2 && name[0] == CTL_KERN &&
	    name[1] >= KERN_BOOT_FIRMWARE && name[1] <= KERN_BOOT_CONFIG_MATCHES) {
		const char *selector;
		uint64_t matches;

		if (newp != NULL || newlen != 0)
			return EPERM;
		if (name[1] == KERN_BOOT_CONFIG_MATCHES) {
			matches = kern_boot_config_matches();
			return sysctl_output(oldp, oldlenp, &matches, sizeof(matches));
		}
		selector = kern_boot_source_selector(name[1] == KERN_BOOT_CONFIGURATION);
		return sysctl_output(oldp, oldlenp, selector, kern_strlen(selector) + 1);
	}

	/* Reports a process's executable path, or the caller's initial stack bounds. */
	if (namelen == 4 && name[0] == CTL_KERN && name[1] == KERN_PROC &&
	    (name[2] == KERN_PROC_PATHNAME || name[2] == KERN_PROC_STACK)) {
		struct process *process;
		struct kern_proc_stack stack_info;

		if (newp != NULL || newlen != 0)
			return EPERM;
		process = (curthread != NULL) ? curthread->proc : NULL;
		if (process == NULL)
			return EINVAL;
		if ((int)name[3] != -1 && (pid_t)name[3] != process->pid) {
			/* Only the executable's path is told about another process. */
			if (name[2] != KERN_PROC_PATHNAME)
				return ESRCH;

			/* Reports the other process's path, if the caller may see it. */
			error = sysctl_process_path(process, (pid_t)name[3], oldp, oldlenp);

			/* Reports why the path could not be given. */
			if (error != 0)
				return error;

			/* Succeeded: the path, or its size, is the caller's. */
			return 0;
		}
		if (name[2] == KERN_PROC_PATHNAME) {
			if (process->exec_path[0] == '\0')
				return ENOENT;
			return sysctl_output(oldp, oldlenp, process->exec_path,
			    kern_strlen(process->exec_path) + 1U);
		}
		if (process->vmspace == NULL ||
		    process->vmspace->stack_top <= process->vmspace->stack_bottom)
			return ENOENT;
		rwlock_rlock(&process->vmspace->lock);
		stack_info.stack_bottom = (uint64_t)exec_stack_report_bottom(
		    process->vmspace->stack_bottom, process->vmspace->stack_top,
		    process->vmspace->stack_reach, process->vmspace->stack_limit);
		stack_info.stack_top = (uint64_t)process->vmspace->stack_top;
		stack_info.guard_size =
		    (uint64_t)(process->vmspace->stack_bottom - process->vmspace->stack_guard_bottom);
		rwlock_runlock(&process->vmspace->lock);
		return sysctl_output(oldp, oldlenp, &stack_info, sizeof(stack_info));
	}

	/* Handles the kernel leaves. */
	if (namelen == 2 && name[0] == CTL_KERN) {
		/* The host name is the only writable kernel leaf. */
		if (name[1] == KERN_HOSTNAME) {
			if (newp != NULL) {
				new_name = newp;
				if (!superuser)
					return EPERM;
				if (newlen == 0 || newlen > KERN_HOST_NAME_MAX)
					return EINVAL;

				/* Rejects a name with a terminator, slash, or whitespace. */
				for (i = 0; i < newlen; i++) {
					if (new_name[i] == '\0' ||
					    new_name[i] == '/' ||
					    new_name[i] == ' ' ||
					    new_name[i] == '\t' ||
					    new_name[i] == '\n')
						return EINVAL;
				}

				/* Installs the new name. */
				irq = spin_lock_irqsave(&hostname_lock);
				kern_memcpy(hostname, new_name, newlen);
				hostname[newlen] = '\0';
				spin_unlock_irqrestore(&hostname_lock, irq);
			} else if (newlen != 0) {
				return EINVAL;
			}

			/* Reports the current name with its terminator. */
			irq = spin_lock_irqsave(&hostname_lock);
			length = kern_strlen(hostname) + 1U;
			error = sysctl_output(oldp, oldlenp, hostname, length);
			spin_unlock_irqrestore(&hostname_lock, irq);
			return error;
		}

		/* Every other kernel leaf is read-only. */
		if (newp != NULL || newlen != 0)
			return EPERM;
		if (name[1] == KERN_OSTYPE)
			return sysctl_output(oldp, oldlenp, kern_ostype, sizeof(kern_ostype));
		if (name[1] == KERN_OSRELEASE)
			return sysctl_output(oldp, oldlenp, kern_osrelease, sizeof(kern_osrelease));
		if (name[1] == KERN_OSVERSION)
			return sysctl_output(oldp, oldlenp, kern_osversion, sizeof(kern_osversion));
		if (name[1] == KERN_ABIVERSION) {
			abi_version = KERN_ABI_VERSION;
			return sysctl_output(oldp, oldlenp, &abi_version, sizeof(abi_version));
		}

		/* Reports the line the kernel started with. */
		if (name[1] == KERN_BANNER) {
			error = sysctl_banner(oldp, oldlenp);
			return error;
		}

		/* Reports the message buffer capacity. */
		if (name[1] == KERN_MSGBUF_SIZE) {
			value = kern_log_capacity();
			error = sysctl_output(oldp, oldlenp, &value, sizeof(value));
			return error;
		}

		/* Reports the bytes dropped from the message buffer. */
		if (name[1] == KERN_MSGBUF_DROPPED) {
			(void)kern_log_snapshot(NULL, 0, &value);
			error = sysctl_output(oldp, oldlenp, &value, sizeof(value));
			return error;
		}

		/* Copies the message buffer to the superuser, sizing it on a NULL buffer. */
		if (name[1] == KERN_MSGBUF) {
			/* The log can hold parts of a program's memory and kernel addresses. */
			if (!superuser)
				return EPERM;
			if (oldlenp == NULL) {
				if (oldp == NULL)
					return 0;
				return EINVAL;
			}

			capacity = *oldlenp;
			needed = kern_log_snapshot(NULL, 0, NULL);
			*oldlenp = needed;
			if (oldp == NULL)
				return 0;
			if (capacity < needed)
				return ENOMEM;
			needed = kern_log_snapshot(oldp, capacity, NULL);
			*oldlenp = needed;
			if (needed > capacity)
				return ENOMEM;
			return 0;
		}

		/* Reports an unknown kernel leaf. */
		return ENOENT;
	}

	/* Exposes cumulative I/O events without allowing counter resets. */
	if (namelen == 3 && name[0] == CTL_VFS &&
	    name[1] == VFS_IO && name[2] == VFS_IO_STATS) {
		if (newp != NULL || newlen != 0)
			return EPERM;
		io_stats_snapshot(&io_stats);
		return sysctl_output(oldp, oldlenp, &io_stats, sizeof(io_stats));
	}

	/* Exposes optional read accounting with explicit conservative byte attribution. */
	if (namelen == 3 && name[0] == CTL_VFS &&
	    name[1] == VFS_READAHEAD && name[2] == VFS_READAHEAD_STATS) {
		if (newp != NULL || newlen != 0)
			return EPERM;
		readahead_report(&readahead);
		error = sysctl_output(oldp, oldlenp, &readahead, sizeof(readahead));
		return error;
	}

	/* Exposes shared ownership and commits only successful clean-cache shrinks. */
	if (namelen == 3 && name[0] == CTL_VFS && name[1] == VFS_CACHE_MEMORY) {
		cache_memory_get_stats(&cache_memory);
		if (name[2] == VFS_CACHE_MEMORY_STATS) {
			if (newp != NULL || newlen != 0)
				return EPERM;
			error = sysctl_output(oldp, oldlenp, &cache_memory, sizeof(cache_memory));
			return error;
		}

		if (name[2] != VFS_CACHE_MEMORY_TARGET)
			return ENOENT;
		value = cache_memory.target_bytes;
		error = sysctl_output(oldp, oldlenp, &value, sizeof(value));
		if (error != 0)
			return error;
		if (newp == NULL)
			return newlen == 0 ? 0 : EINVAL;
		if (!superuser)
			return EPERM;
		if (newlen != sizeof(value))
			return EINVAL;
		kern_memcpy(&value, newp, sizeof(value));
		error = cache_memory_set_target(value);
		return error;
	}

	/* Dispatches the explicit per-mount writeback policy interface. */
	if (namelen == 3 && name[0] == CTL_VFS && name[1] == VFS_WRITEBACK)
		return sysctl_writeback(name, oldp, oldlenp, newp, newlen, superuser);

	/* Everything else must be a known buffer cache leaf. */
	if (namelen != 3 ||
	    name[0] != CTL_VFS ||
	    name[1] != VFS_BUFCACHE ||
	    find_oid(name, namelen) == NULL)
		return ENOENT;

	/* Serves the buffer cache leaves from one statistics snapshot. */
	buf_get_stats(&stats);
	switch (name[2]) {
	case VFS_BUFCACHE_MAX_BYTES:
		/* Reports the limit, then applies a superuser's new limit. */
		value = stats.max_bytes;
		error = sysctl_output(oldp, oldlenp, &value, sizeof(value));
		if (error != 0)
			return error;
		if (newp == NULL) {
			if (newlen == 0)
				return 0;
			return EINVAL;
		}

		if (!superuser)
			return EPERM;
		if (newlen != sizeof(value))
			return EINVAL;
		kern_memcpy(&value, newp, sizeof(value));
		error = buf_set_max_bytes(value);
		return error;
	case VFS_BUFCACHE_CURRENT_BYTES:
	case VFS_BUFCACHE_DIRTY_BYTES:
		if (newp != NULL || newlen != 0)
			return EPERM;
		if (name[2] == VFS_BUFCACHE_CURRENT_BYTES)
			value = stats.current_bytes;
		else
			value = stats.dirty_bytes;
		error = sysctl_output(oldp, oldlenp, &value, sizeof(value));
		return error;
	case VFS_BUFCACHE_STATS:
		if (newp != NULL || newlen != 0)
			return EPERM;
		error = sysctl_output(oldp, oldlenp, &stats, sizeof(stats));
		return error;
	default:
		break;
	}

	/* Reports an unknown buffer cache leaf. */
	return ENOENT;
}

/* Decodes one big-endian 32-bit word from a device tree byte slice. */
static uint32_t
sysctl_fdt_be32(
	const uint8_t *bytes)
{
	uint32_t value;

	/* Combines the four bytes in network byte order. */
	value = ((uint32_t)bytes[0] << 24) |
	    ((uint32_t)bytes[1] << 16) |
	    ((uint32_t)bytes[2] << 8) |
	    (uint32_t)bytes[3];

	/* Succeeded. */
	return value;
}

/*
 * Validates a copied device tree blob and zeroes /chosen/rng-seed and
 * /chosen/kaslr-seed in place.
 */
static int
sysctl_fdt_sanitize(
	uint8_t *blob,
	size_t size)
{
	uint32_t magic;
	uint32_t total_size;
	uint32_t struct_off;
	uint32_t struct_size;
	uint32_t strings_off;
	uint32_t strings_size;
	uint32_t version;
	uint32_t compatible_version;
	uint32_t struct_end;
	uint32_t offset;
	uint32_t token;
	uint32_t depth;
	uint32_t name_end;
	uint32_t name_len;
	uint32_t padded;
	uint32_t prop_len;
	uint32_t name_off;
	uint32_t payload;
	const char *node_name;
	const char *prop_name;
	uint32_t strings_rem;
	uint32_t idx;
	int term_found;
	int in_chosen;
	int saw_root;
	int ended;

	/* Refuses a missing blob or one smaller than the v17 header. */
	if (blob == NULL || size < SYSCTL_FDT_HEADER_SIZE || size > SYSCTL_FDT_MAX)
		return EINVAL;

	/* Checks magic, total size, and v17 compatibility on the private copy. */
	magic = sysctl_fdt_be32(blob + 0U);
	total_size = sysctl_fdt_be32(blob + 4U);
	struct_off = sysctl_fdt_be32(blob + 8U);
	strings_off = sysctl_fdt_be32(blob + 12U);
	version = sysctl_fdt_be32(blob + 20U);
	compatible_version = sysctl_fdt_be32(blob + 24U);
	strings_size = sysctl_fdt_be32(blob + 32U);
	struct_size = sysctl_fdt_be32(blob + 36U);
	if (magic != SYSCTL_FDT_MAGIC || (size_t)total_size != size)
		return EINVAL;
	if (version < SYSCTL_FDT_OLDEST_VER || compatible_version > SYSCTL_FDT_OLDEST_VER)
		return ENOTSUP;

	/* Verifies that the structure and strings blocks fit inside the blob. */
	if ((struct_off & 3U) != 0U || (struct_size & 3U) != 0U)
		return EINVAL;
	if (struct_off < SYSCTL_FDT_HEADER_SIZE || struct_off > total_size)
		return EINVAL;
	if (struct_size > total_size - struct_off)
		return EINVAL;
	if (strings_off < SYSCTL_FDT_HEADER_SIZE || strings_off > total_size)
		return EINVAL;
	if (strings_size > total_size - strings_off)
		return EINVAL;

	/* Walks every token in the structure block, checking bounds and strings. */
	struct_end = struct_off + struct_size;
	offset = struct_off;
	depth = 0U;
	in_chosen = 0;
	saw_root = 0;
	ended = 0;
	while (offset < struct_end) {
		if (struct_end - offset < 4U)
			return EINVAL;
		token = sysctl_fdt_be32(blob + offset);
		offset += 4U;

		if (token == SYSCTL_FDT_BEGIN_NODE) {
			/* Rejects multiple root nodes or nesting deeper than the limit. */
			if (depth == 0U && saw_root != 0)
				return EINVAL;
			saw_root = 1;
			depth++;
			if (depth > SYSCTL_FDT_MAX_DEPTH)
				return ERANGE;

			/* Requires the node name to terminate within the structure block. */
			name_end = offset;
			while (name_end < struct_end && blob[name_end] != 0U)
				name_end++;
			if (name_end == struct_end)
				return EINVAL;
			node_name = (const char *)(blob + offset);
			if (depth == 2U && kern_strcmp(node_name, "chosen") == 0)
				in_chosen = 1;

			name_len = name_end - offset;
			padded = (name_len + 1U + 3U) & ~3U;
			if (padded > struct_end - offset)
				return EINVAL;
			offset += padded;
		} else if (token == SYSCTL_FDT_END_NODE) {
			/* Pops one node level and clears /chosen tracking when leaving it. */
			if (depth == 0U)
				return EINVAL;
			if (depth == 2U)
				in_chosen = 0;
			depth--;
		} else if (token == SYSCTL_FDT_PROP) {
			/* Rejects properties outside any node or truncated headers. */
			if (depth == 0U || struct_end - offset < 8U)
				return EINVAL;
			prop_len = sysctl_fdt_be32(blob + offset);
			name_off = sysctl_fdt_be32(blob + offset + 4U);
			payload = offset + 8U;

			/* Requires the property name to be NUL-terminated inside strings. */
			if (name_off >= strings_size)
				return EINVAL;
			prop_name = (const char *)(blob + strings_off + name_off);
			strings_rem = strings_size - name_off;
			term_found = 0;
			for (idx = 0U; idx < strings_rem; idx++) {
				if (prop_name[idx] == '\0') {
					term_found = 1;
					break;
				}
			}
			if (term_found == 0)
				return EINVAL;

			/* Verifies the value and its 4-byte padding fit in the structure block. */
			if (prop_len > UINT32_MAX - 3U)
				return EINVAL;
			padded = (prop_len + 3U) & ~3U;
			if (padded > struct_end - payload)
				return EINVAL;

			/* Clears secret seed values under /chosen in the caller's copy. */
			if (in_chosen != 0 &&
			    depth == 2U &&
			    (kern_strcmp(prop_name, "rng-seed") == 0 ||
			     kern_strcmp(prop_name, "kaslr-seed") == 0))
				kern_memset(blob + payload, 0, padded);

			offset = payload + padded;
		} else if (token == SYSCTL_FDT_NOP) {
			/* No payload follows a NOP token. */
		} else if (token == SYSCTL_FDT_END) {
			/* Ends the structure block only when all nodes are closed. */
			if (depth != 0U || saw_root == 0)
				return EINVAL;
			ended = 1;
			break;
		} else {
			return EINVAL;
		}
	}

	/* Requires a terminating FDT_END token. */
	if (ended == 0)
		return EINVAL;

	/* Succeeded: the copy is valid and any RNG seeds are zeroed. */
	return 0;
}

/* Locates the boot FDT physical address and size bound from architecture handoff. */
static int
sysctl_fdt_handoff(
	uint64_t *physical_address,
	size_t *limit)
{
	const uint64_t *single;
	const uint64_t *range;

	/* Checks Raspberry Pi 5 handoff (single 64-bit physical address). */
	single = hal_get_arch_handoff("rpi5.fdt");
	if (single != NULL && *single != 0ULL) {
		*physical_address = *single;
		*limit = SYSCTL_FDT_MAX;
		return 0;
	}

	/* Checks Raspberry Pi 4 handoff (single 64-bit physical address). */
	single = hal_get_arch_handoff("rpi4.fdt");
	if (single != NULL && *single != 0ULL) {
		*physical_address = *single;
		*limit = SYSCTL_FDT_MAX;
		return 0;
	}

	/* Checks riscv64 handoff ([physical base, range size]). */
	range = hal_get_arch_handoff("riscv64.fdt");
	if (range != NULL && range[0] != 0ULL && range[1] != 0ULL) {
		*physical_address = range[0];
		if (range[1] > (uint64_t)SYSCTL_FDT_MAX)
			*limit = SYSCTL_FDT_MAX;
		else
			*limit = (size_t)range[1];
		return 0;
	}

	/* Reports that this machine provides no boot device tree. */
	return ENOENT;
}

/*
 * Reads hw.fdt: returns a sanitized copy of the boot flattened device tree,
 * readable by all callers, or ENOENT on platforms without one.
 */
static int
sysctl_fdt(
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen)
{
	uint64_t physical_address;
	size_t limit;
	const volatile uint8_t *raw;
	uint8_t header[SYSCTL_FDT_HEADER_SIZE];
	uint32_t magic;
	uint32_t total_size;
	uint8_t *copy;
	size_t i;
	int error;

	/* Rejects writes: hw.fdt is read-only. */
	if (newp != NULL || newlen != 0U)
		return EPERM;

	/* Resolves the handoff entry for this platform. */
	error = sysctl_fdt_handoff(&physical_address, &limit);
	if (error != 0)
		return error;

	/* Rejects a handoff smaller than the FDT header. */
	if (limit < SYSCTL_FDT_HEADER_SIZE)
		return EINVAL;

	/* Maps the reserved boot FDT into kernel virtual memory. */
	raw = (const volatile uint8_t *)kern_pmem_to_kernel((hal_physaddr_t)physical_address);
	if (raw == NULL)
		return ENOENT;

	/* Reads the header and totalsize once before copying the blob. */
	for (i = 0U; i < SYSCTL_FDT_HEADER_SIZE; i++)
		header[i] = raw[i];
	magic = sysctl_fdt_be32(header + 0U);
	total_size = sysctl_fdt_be32(header + 4U);
	if (magic != SYSCTL_FDT_MAGIC ||
	    total_size < SYSCTL_FDT_HEADER_SIZE ||
	    (size_t)total_size > limit ||
	    total_size > SYSCTL_FDT_MAX)
		return EINVAL;

	/* Copies the blob into a private buffer so seeds can be cleared safely. */
	copy = kern_malloc(total_size);
	if (copy == NULL)
		return ENOMEM;
	kern_memcpy(copy, (const void *)(uintptr_t)raw, total_size);

	/* Validates the structure and zeroes /chosen seed properties. */
	error = sysctl_fdt_sanitize(copy, total_size);
	if (error != 0) {
		kern_memset(copy, 0, total_size);
		kern_free(copy);
		return error;
	}

	/* Outputs the sanitized blob or its required length. */
	error = sysctl_output(oldp, oldlenp, copy, total_size);
	kern_memset(copy, 0, total_size);
	kern_free(copy);
	if (error != 0)
		return error;

	/* Succeeded: the sanitized FDT or its size was returned. */
	return 0;
}

/* Orders two object identifiers lexicographically. */
static int
oid_compare(
	const int *a,
	unsigned alen,
	const int *b,
	unsigned blen)
{
	unsigned i;
	unsigned count;

	/* Compares the common prefix element by element. */
	count = blen;
	if (alen < blen)
		count = alen;
	for (i = 0; i < count; i++) {
		if (a[i] < b[i])
			return -1;
		if (a[i] > b[i])
			return 1;
	}

	/* A shorter identifier with an equal prefix orders first. */
	if (alen < blen)
		return -1;
	if (alen > blen)
		return 1;

	/* Reports equal identifiers. */
	return 0;
}

/* Finds the leaf with an exact object identifier. */
static const struct sysctl_leaf *
find_oid(
	const int *oid,
	unsigned oidlen)
{
	unsigned i;

	/* Searches the fixed leaf table. */
	for (i = 0; i < sizeof(leaves) / sizeof(leaves[0]); i++) {
		if (oid_compare(oid, oidlen, leaves[i].oid, leaves[i].oidlen) == 0)
			return &leaves[i];
	}

	/* Reports an unknown identifier. */
	return NULL;
}

/* Copies a value out following the sysctl sizing protocol. */
static int
sysctl_output(
	void *oldp,
	size_t *oldlenp,
	const void *value,
	size_t size)
{
	size_t capacity;

	/* Without a length there is nothing to size or copy. */
	if (oldlenp == NULL) {
		if (oldp == NULL)
			return 0;
		return EINVAL;
	}

	/* Reports the required size before copying. */
	capacity = *oldlenp;
	*oldlenp = size;
	if (oldp == NULL)
		return 0;
	if (capacity < size)
		return ENOMEM;

	/* Copies the value. */
	kern_memcpy(oldp, value, size);

	/* Reports the copied value. */
	return 0;
}

/*
 * Copies out another process's executable path, for root and for a caller of
 * that process's effective user.
 */
static int
sysctl_process_path(
	struct process *caller,
	pid_t pid,
	void *oldp,
	size_t *oldlenp)
{
	struct process *target;
	struct ucred *caller_credential;
	struct ucred *target_credential;
	int visible;
	int error;

	/* Finds the process asked about, holding it while it is read. */
	target = process_find_ref(pid);
	if (target == NULL)
		return ESRCH;

	/* The identities of both sides, each held while they are compared. */
	caller_credential = cred_process_ref(caller);
	target_credential = cred_process_ref(target);

	/* Root sees every process, anyone else only those of its own user. */
	visible = 0;
	if (caller_credential != NULL && target_credential != NULL) {
		if (caller_credential->euid == 0)
			visible = 1;
		else if (caller_credential->euid == target_credential->euid)
			visible = 1;
	}

	/*
	 * A process of another user is answered as if there were none.  The path
	 * is a fixed array whose last byte is only ever zero, so reading it
	 * without a lock stays inside it, though a program being run in that
	 * process at the same moment may leave a mix of the two paths.
	 */
	error = ESRCH;
	if (visible) {
		if (target->exec_path[0] == '\0')
			error = ENOENT;
		else
			error = sysctl_output(oldp, oldlenp, target->exec_path, kern_strlen(target->exec_path) + 1U);

		/* Ends the copy, which a longer path written meanwhile would leave open. */
		if (error == 0 && oldp != NULL)
			((char *)oldp)[*oldlenp - 1U] = '\0';
	}

	/* Lets go of both identities and the process. */
	cred_release(target_credential);
	cred_release(caller_credential);
	process_release(target);

	/* Reports why the path could not be given. */
	if (error != 0)
		return error;

	/* Succeeded: the path, or its size, is the caller's. */
	return 0;
}

/*
 * Copies out one boot parameter as a string, "" when the boot did not give it.
 *
 * The parameters are what the loader passed, so they can only be read.
 */
static int
sysctl_boot_parameter(
	enum kern_boot_parameter_key key,
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen)
{
	const char *value;
	size_t size;
	int error;

	/* Refuses a write: the boot's parameters are fixed. */
	if (newp != NULL || newlen != 0)
		return EPERM;

	/* Looks the parameter up; one the boot did not give reads as the empty string. */
	value = kern_boot_parameters_value(kern_boot_parameters_current(), key);
	if (value == NULL)
		value = "";

	/* Copies it out with its terminating NUL. */
	size = kern_strlen(value) + 1U;
	error = sysctl_output(oldp, oldlenp, value, size);
	if (error != 0)
		return error;

	/* Succeeded: the parameter, or its size, is the caller's. */
	return 0;
}

/*
 * Reads hw.cputimes: the header and each CPU's ticks.
 *
 * The value is built straight into the caller's buffer, a CPU at a time,
 * so its size grows with the CPUs and not the stack.  A buffer too small
 * fails with ENOMEM and the length needed.
 */
static int
sysctl_cputimes(
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen)
{
	struct cpu_times_header header;
	struct cpu_times_entry entry;
	struct sched_cpu_time time;
	uint8_t *output;
	uint32_t count;
	uint32_t cpu;
	size_t needed;
	size_t capacity;
	int error;

	/* Read-only. */
	if (newp != NULL || newlen != 0)
		return EPERM;

	/* The length a reader needs: the header and an entry a CPU. */
	count = hal_cpu_count();
	needed = sizeof(header) + (size_t)count * sizeof(entry);

	/* Without a length there is nothing to size or copy. */
	if (oldlenp == NULL) {
		if (oldp == NULL)
			return 0;
		return EINVAL;
	}

	/* The length needed, and nothing more without a buffer or with one too small. */
	capacity = *oldlenp;
	*oldlenp = needed;
	if (oldp == NULL)
		return 0;
	if (capacity < needed)
		return ENOMEM;

	/* The header. */
	kern_memset(&header, 0, sizeof(header));
	header.version = CPU_TIMES_VERSION;
	header.struct_size = sizeof(header);
	header.element_size = sizeof(entry);
	header.count = count;
	header.hz = kern_clock_tick_rate();
	output = oldp;
	kern_memcpy(output, &header, sizeof(header));

	/* Each CPU's ticks after it (a CPU the scheduler does not have reads zero). */
	for (cpu = 0; cpu < count; cpu++) {
		kern_memset(&entry, 0, sizeof(entry));
		error = sched_cpu_time(cpu, &time);
		if (error == 0) {
			entry.user = time.user;
			entry.system = time.system;
			entry.idle = time.idle;
			entry.other = time.other;
		}

		/* Its place after the header. */
		kern_memcpy(output + sizeof(header) + (size_t)cpu * sizeof(entry), &entry, sizeof(entry));
	}

	/* Succeeded: the value is in the buffer. */
	return 0;
}

/*
 * Reads hw.diskstats: the header and each physical whole disk's work,
 * written by the disk registry under its lock.  A buffer too
 * small fails with ENOMEM and the length needed.
 */
static int
sysctl_diskstats(
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen)
{
	size_t needed;
	size_t capacity;
	int error;

	/* Read-only. */
	if (newp != NULL || newlen != 0)
		return EPERM;

	/* Without a length there is nothing to size or copy. */
	if (oldlenp == NULL) {
		if (oldp == NULL)
			return 0;
		return EINVAL;
	}

	/* The value, or only its length without a buffer. */
	capacity = *oldlenp;
	error = disk_stats_copy(oldp, capacity, &needed);
	*oldlenp = needed;

	/* Reports a buffer too small. */
	if (error != 0)
		return error;

	/* Succeeded: the value (or its length) is given. */
	return 0;
}

/*
 * Reads net.tcpstats: the header and each TCP socket's state and counts,
 * written by the TCP registry under its lock.  A buffer too
 * small fails with ENOMEM and the length needed.  The sequence numbers are
 * given to the superuser only.
 */
static int
sysctl_tcpstats(
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen,
	int superuser)
{
	size_t needed;
	size_t capacity;
	int error;

	/* Read-only. */
	if (newp != NULL || newlen != 0)
		return EPERM;

	/* Without a length there is nothing to size or copy. */
	if (oldlenp == NULL) {
		if (oldp == NULL)
			return 0;
		return EINVAL;
	}

	/* The value, or only its length without a buffer. */
	capacity = *oldlenp;
	error = tcp_stats_copy(oldp, capacity, &needed, superuser);
	*oldlenp = needed;

	/* Reports a buffer too small. */
	if (error != 0)
		return error;

	/* Succeeded: the value (or its length) is given. */
	return 0;
}

/*
 * Reads or sets net.tcp.congestion: the name of the congestion control new
 * TCP sockets start with, and its NUL.  Only the superuser sets one, by its
 * name (a NUL after it not needed).
 */
static int
sysctl_tcp_congestion(
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen,
	int superuser)
{
	const char *name;
	unsigned cc;
	int error;

	/* A length without a value asks for nothing that can be written. */
	if (newp == NULL && newlen != 0)
		return EINVAL;

	/* Sets the control by its name. */
	if (newp != NULL) {
		/* Only the superuser chooses it for every new socket. */
		if (!superuser)
			return EPERM;

		/* A name this kernel has. */
		error = tcp_cc_lookup(newp, newlen, &cc);
		if (error != 0)
			return error;

		/* Has new sockets start with it. */
		tcp_cc_set_default(cc);
	}

	/* Reports the name in force, with its NUL. */
	cc = tcp_cc_default();
	name = tcp_cc_name(cc);
	error = sysctl_output(oldp, oldlenp, name, kern_strlen(name) + 1U);
	if (error != 0)
		return error;

	/* Succeeded: the name is reported. */
	return 0;
}

/*
 * Reports or sets one of TCP's switches (net.tcp.rack and the like): a
 * uint32_t of 0 or 1 (net.tcp.ecn: 0 to 4), set by the superuser.
 */
static int
sysctl_tcp_switch(
	int name,
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen,
	int superuser)
{
	uint32_t value;
	unsigned current;
	int error;

	/* A length without a value asks for nothing that can be written. */
	if (newp == NULL && newlen != 0)
		return EINVAL;

	/* Sets the switch. */
	if (newp != NULL) {
		/* Only the superuser changes TCP for every connection. */
		if (!superuser)
			return EPERM;

		/* A whole value. */
		if (newlen != sizeof(value))
			return EINVAL;

		/* Copies the new value in and applies it. */
		kern_memcpy(&value, newp, sizeof(value));
		error = tcp_switch_set((unsigned)name, value);
		if (error != 0)
			return error;
	}

	/* Reports the switch as it stands. */
	error = tcp_switch_get((unsigned)name, &current);
	if (error != 0)
		return error;

	/* Copies the value out. */
	value = current;
	error = sysctl_output(oldp, oldlenp, &value, sizeof(value));
	if (error != 0)
		return error;

	/* Succeeded: the switch is reported. */
	return 0;
}

#if CONFIG_TCP_TEST_LOSS
/*
 * Reports or sets a test kernel's TCP loss rule (net.tcp.test_loss): a
 * struct tcp_test_loss of its version, set by the superuser.
 */
static int
sysctl_tcp_test_loss(
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen,
	int superuser)
{
	struct tcp_test_loss rule;
	int error;

	/* A length without a value asks for nothing that can be written. */
	if (newp == NULL && newlen != 0)
		return EINVAL;

	/* Sets the rule. */
	if (newp != NULL) {
		/* Only the superuser makes TCP lose segments. */
		if (!superuser)
			return EPERM;

		/* A whole rule. */
		if (newlen != sizeof(rule))
			return EINVAL;

		/* Copies the new rule in and applies it. */
		kern_memcpy(&rule, newp, sizeof(rule));
		error = tcp_test_loss_set(&rule);
		if (error != 0)
			return error;
	}

	/* Reports the rule in force with its counts. */
	tcp_test_loss_get(&rule);
	error = sysctl_output(oldp, oldlenp, &rule, sizeof(rule));
	if (error != 0)
		return error;

	/* Succeeded: the rule is reported. */
	return 0;
}
#endif

/*
 * Reads hw.gputelemetry: the header and each listed GPU as its driver reads
 * it.  A GPU whose driver fails to read it is left out.  A
 * buffer too small fails with ENOMEM and the length needed (every listed
 * GPU's, so a reader that asks again with it has room).
 */
static int
sysctl_gputelemetry(
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen)
{
	struct gpu_telemetry_header header;
	struct gpu_telemetry_entry entry;
	const struct gpu_telemetry_source *source;
	uint8_t *output;
	unsigned listed;
	unsigned index;
	uint32_t count;
	size_t needed;
	size_t capacity;
	int error;

	/* Read-only. */
	if (newp != NULL || newlen != 0)
		return EPERM;

	/* The length every listed GPU takes. */
	listed = atomic_load_acquire(&gpu_telemetry_count);
	needed = sizeof(header) + (size_t)listed * sizeof(entry);

	/* Without a length there is nothing to size or copy. */
	if (oldlenp == NULL) {
		if (oldp == NULL)
			return 0;
		return EINVAL;
	}

	/* The length needed, and nothing more without a buffer or with one too small. */
	capacity = *oldlenp;
	*oldlenp = needed;
	if (oldp == NULL)
		return 0;
	if (capacity < needed)
		return ENOMEM;

	/* Each GPU its driver reads, after the header's place. */
	output = oldp;
	count = 0;
	for (index = 0; index < listed; index++) {
		/* The entry with its driver's name, the rest for the driver. */
		source = &gpu_telemetry_sources[index];
		kern_memset(&entry, 0, sizeof(entry));
		kern_memcpy(entry.driver, source->driver, sizeof(entry.driver));
		error = source->read(source->context, &entry);
		if (error != 0)
			continue;

		/* Into the next place. */
		kern_memcpy(output + sizeof(header) + (size_t)count * sizeof(entry), &entry, sizeof(entry));
		count++;
	}

	/* The header, with the GPUs read; the length is theirs. */
	kern_memset(&header, 0, sizeof(header));
	header.version = GPU_TELEMETRY_VERSION;
	header.struct_size = sizeof(header);
	header.element_size = sizeof(entry);
	header.count = count;
	kern_memcpy(output, &header, sizeof(header));
	*oldlenp = sizeof(header) + (size_t)count * sizeof(entry);

	/* Succeeded: the value is in the buffer. */
	return 0;
}

/*
 * Reads or sets hw.usb.trace, the HW_USB_TRACE_ bits; only the superuser
 * may set them.
 */
static int
sysctl_usb_trace(
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen,
	int superuser)
{
	uint64_t bits;
	int error;

	/* A length without a value asks for nothing that can be written. */
	if (newp == NULL && newlen != 0)
		return EINVAL;

	/* Sets the bits when root gives new ones. */
	if (newp != NULL) {
		/* Only the superuser may turn the descriptions on or off. */
		if (!superuser)
			return EPERM;

		/* The bits are one 64-bit word. */
		if (newlen != sizeof(bits))
			return EINVAL;

		kern_memcpy(&bits, newp, sizeof(bits));
		atomic_u64_store_release(&usb_trace, bits);
	}

	/* Reports the bits in force. */
	bits = atomic_u64_load_acquire(&usb_trace);
	error = sysctl_output(oldp, oldlenp, &bits, sizeof(bits));
	if (error != 0)
		return error;

	/* Succeeded: the bits are reported. */
	return 0;
}

/*
 * Reads hw.gpu.powervr.stages: the driver's text with its terminating NUL.
 */
static int
sysctl_gpu_stages(
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen)
{
	char text[KERN_GPU_STAGES_MAX];
	size_t length;
	int error;

	/* The leaf is read only. */
	if (newp != NULL || newlen != 0)
		return EPERM;

	/* Without the driver there is no text. */
	if (gpu_stages_read == NULL)
		return ENOENT;

	/* The driver writes its text, always terminated. */
	length = gpu_stages_read(text, sizeof(text));
	if (length >= sizeof(text))
		length = sizeof(text) - 1U;
	text[length] = '\0';

	/* Reports the text and its NUL. */
	error = sysctl_output(oldp, oldlenp, text, length + 1U);
	return error;
}

/*
 * Reads hw.gpu.v3d.pool: the driver's text with its terminating NUL.
 */
static int
sysctl_gpu_pool(
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen)
{
	kern_gpu_pool_read_t read;
	char text[KERN_GPU_POOL_MAX];
	size_t length;
	int error;

	/* The leaf is read only. */
	if (newp != NULL || newlen != 0)
		return EPERM;

	/* Without the driver there is no text. */
	read = __atomic_load_n(&gpu_pool_read, __ATOMIC_ACQUIRE);
	if (read == NULL)
		return ENOENT;

	/* The driver writes its text, always terminated. */
	length = read(text, sizeof(text));
	if (length >= sizeof(text))
		length = sizeof(text) - 1U;
	text[length] = '\0';

	/* Reports the text and its NUL. */
	error = sysctl_output(oldp, oldlenp, text, length + 1U);

	/* Reports why the text could not be given. */
	if (error != 0)
		return error;

	/* Succeeded: the text, or its size, is the caller's. */
	return 0;
}

/*
 * Reads or writes hw.gpu.start.
 *
 * A write of 1 by the superuser starts the held devices first; the read
 * then reports how many are still held.
 */
static int
sysctl_gpu_start(
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen,
	int superuser)
{
	uint64_t request;
	uint64_t held;
	uint64_t driver_held;
	unsigned index;
	unsigned started;
	int first_error;
	int error;

	/* A length without a value asks for nothing that can be written. */
	if (newp == NULL && newlen != 0)
		return EINVAL;

	/* Starts the held devices when root asks for it. */
	if (newp != NULL) {
		/* Only the superuser may start a device. */
		if (!superuser)
			return EPERM;

		/* The request is one 64-bit word. */
		if (newlen != sizeof(request))
			return EINVAL;

		/* The only request is 1, "start them". */
		kern_memcpy(&request, newp, sizeof(request));
		if (request != 1U)
			return EINVAL;

		/*
		 * Hands the held devices to the start of each driver that holds
		 * some.  Every such driver is asked even when an earlier one
		 * fails, and the first failure is the answer.
		 */
		started = 0U;
		first_error = 0;
		for (index = 0U; index < gpu_start_ops_count; index++) {
			/* A driver that holds nothing is not asked. */
			driver_held = gpu_start_ops[index]->held();
			if (driver_held == 0U)
				continue;

			/* Starts this driver's held devices. */
			started++;
			error = gpu_start_ops[index]->start();
			if (error != 0 && first_error == 0)
				first_error = error;
		}

		/* Without a driver that holds devices there is nothing to start. */
		if (started == 0U)
			return ENODEV;

		/* Reports the first driver's refusal. */
		if (first_error != 0)
			return first_error;
	}

	/* Counts the devices still held by every driver; without a driver none is. */
	held = 0U;
	for (index = 0U; index < gpu_start_ops_count; index++) {
		driver_held = gpu_start_ops[index]->held();
		held += driver_held;
	}

	/* Reports the count to a caller that asked for it. */
	error = sysctl_output(oldp, oldlenp, &held, sizeof(held));
	if (error != 0)
		return error;

	/* Succeeded: the count is reported and any requested start has begun. */
	return 0;
}

/*
 * Reads or writes hw.tryboot.
 *
 * A write by the superuser asks the firmware for the trial boot (1) or
 * takes the request back (0); the read then reports what the firmware
 * holds.
 */
static int
sysctl_tryboot(
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen,
	int superuser)
{
	uint64_t request;
	uint64_t armed;
	int error;

	/* A length without a value asks for nothing that can be written. */
	if (newp == NULL && newlen != 0)
		return EINVAL;

	/* A board without a trial boot has nothing to report or set. */
	if (tryboot_ops == NULL)
		return ENODEV;

	/* Hands root's request to the firmware. */
	if (newp != NULL) {
		/* Only the superuser may change how the board boots next. */
		if (!superuser)
			return EPERM;

		/* The request is one 64-bit word. */
		if (newlen != sizeof(request))
			return EINVAL;

		/* The request is 1, "boot the trial next", or 0, "do not". */
		kern_memcpy(&request, newp, sizeof(request));
		if (request > 1U)
			return EINVAL;

		/* Passes the request on to the firmware. */
		error = tryboot_ops->set(request);
		if (error != 0)
			return error;
	}

	/* Asks the firmware what it holds now. */
	armed = 0U;
	error = tryboot_ops->get(&armed);
	if (error != 0)
		return error;

	/* Reports the answer to a caller that asked for it. */
	error = sysctl_output(oldp, oldlenp, &armed, sizeof(armed));
	if (error != 0)
		return error;

	/* Succeeded: the request is reported and any new one is in force. */
	return 0;
}

#if CONFIG_KERN_DESKTOP_BALANCER
/*
 * Reads kern.desktop_balancer: the balancer's report as of its last look,
 * with the scheduler's counters as they stand.
 */
static int
sysctl_desktop_balancer(
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen)
{
	struct desktop_balancer_info info;
	int error;

	/* Read-only. */
	if (newp != NULL || newlen != 0)
		return EPERM;

	/* Fills the report and copies it out, or only its size without a buffer. */
	kern_desktop_balancer_info(&info);
	error = sysctl_output(oldp, oldlenp, &info, sizeof(info));
	if (error != 0)
		return error;

	/* Succeeded: the report is the caller's. */
	return 0;
}

#endif
/* Handles the name, identifier, and enumeration meta operations. */
static int
sysctl_meta(
	int operation,
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen)
{
	const struct sysctl_leaf *leaf;
	const struct sysctl_leaf *next;
	const char *name;
	const int *current;
	unsigned current_len;
	unsigned i;
	int error;

	/* Translates a terminated name to its identifier. */
	if (operation == CTL_SYSCTL_NAME2OID) {
		name = newp;
		if (name == NULL ||
		    newlen == 0 ||
		    newlen > SYSCTL_NAME_MAX ||
		    name[newlen - 1U] != '\0')
			return EINVAL;
		for (i = 0; i < sizeof(leaves) / sizeof(leaves[0]); i++) {
			if (!kern_strcmp(name, leaves[i].name)) {
				error = sysctl_output(oldp, oldlenp, leaves[i].oid,
				    leaves[i].oidlen * sizeof(int));
				return error;
			}
		}

		return ENOENT;
	}

	/* Translates an identifier to its terminated name. */
	if (operation == CTL_SYSCTL_OIDNAME) {
		if (newp == NULL ||
		    newlen == 0 ||
		    newlen % sizeof(int) != 0 ||
		    newlen / sizeof(int) > CTL_MAXNAME)
			return EINVAL;
		leaf = find_oid(newp, (unsigned)(newlen / sizeof(int)));
		if (leaf == NULL)
			return ENOENT;
		error = sysctl_output(oldp, oldlenp, leaf->name, kern_strlen(leaf->name) + 1U);
		return error;
	}

	/* Reports the smallest identifier after the given one. */
	if (operation == CTL_SYSCTL_NEXT) {
		current = newp;
		next = NULL;
		if (newlen % sizeof(int) != 0 || newlen / sizeof(int) > CTL_MAXNAME)
			return EINVAL;
		current_len = (unsigned)(newlen / sizeof(int));
		for (i = 0; i < sizeof(leaves) / sizeof(leaves[0]); i++) {
			if (current_len != 0 &&
			    oid_compare(leaves[i].oid, leaves[i].oidlen,
			    current, current_len) <= 0)
				continue;
			if (next != NULL &&
			    oid_compare(leaves[i].oid, leaves[i].oidlen,
			    next->oid, next->oidlen) >= 0)
				continue;
			next = &leaves[i];
		}

		if (next == NULL)
			return ENOENT;
		error = sysctl_output(oldp, oldlenp, next->oid, next->oidlen * sizeof(int));
		return error;
	}

	/* Reports an unknown meta operation. */
	return ENOENT;
}

/* Validates control before changing policy and sizes reports before filling them. */
static int
sysctl_writeback(
	const int *name,
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen,
	int superuser)
{
	struct writeback_control request;
	struct mount *mount;
	size_t capacity;
	int error;

	/* Supports size queries without allocating a large intermediate report. */
	if (name[2] == VFS_WRITEBACK_STATS) {
		if (newp != NULL || newlen != 0)
			return EPERM;
		if (oldlenp == NULL)
			return oldp == NULL ? 0 : EINVAL;
		capacity = *oldlenp;
		*oldlenp = sizeof(struct writeback_report);
		if (oldp == NULL)
			return 0;
		if (capacity < sizeof(struct writeback_report))
			return ENOMEM;
		writeback_policy_report(oldp);
		return 0;
	}

	/* Restricts mutations to exact versioned root-only requests on a live mount. */
	if (name[2] != VFS_WRITEBACK_CONTROL)
		return ENOENT;
	if (!superuser)
		return EPERM;
	if (newp == NULL)
		return EOPNOTSUPP;
	if (newlen != sizeof(request) || oldp != NULL || oldlenp != NULL)
		return EINVAL;
	kern_memcpy(&request, newp, sizeof(request));
	if (request.version != WRITEBACK_REPORT_VERSION || request.enabled > 1 ||
	    request.path[0] != '/' || kern_memchr(request.path, '\0', sizeof(request.path)) == NULL)
		return EINVAL;
	mount = mount_find_ref(request.path);
	if (mount == NULL)
		return ENOENT;
	error = writeback_mount_set(mount, (int)request.enabled);
	mount_release(mount);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}
