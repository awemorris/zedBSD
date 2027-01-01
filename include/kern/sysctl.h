/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_KERN_SYSCTL_H
#define KERN_KERN_SYSCTL_H

#include <stddef.h>
#include <stdint.h>

/*
 * What a GPU driver lets root do with the devices it holds back at boot
 * (hw.gpu.start).
 *
 * A driver that can hold its devices until root asks for the start (the
 * i915 with the boot parameter i915.start=manual, the xe) hands these to the
 * kernel once, while it registers.  Several drivers may hand theirs; the
 * kernel answers hw.gpu.start for all of them together.  The operations live
 * as long as the kernel.
 */
struct kern_gpu_start_ops {
	/* Reports how many devices are held for the start. */
	uint64_t (*held)(void);

	/* Starts every held device; ENODEV when none is held. */
	int (*start)(void);
};

/*
 * What a firmware driver lets root do with the board's trial boot
 * (hw.tryboot).
 *
 * A driver whose firmware can boot a trial configuration once on the next
 * reset hands these to the kernel once, when its firmware interface is
 * ready.  The operations live as long as the kernel.
 */
struct kern_tryboot_ops {
	/* Reports whether the next reset boots the trial configuration. */
	int (*get)(uint64_t *armed);

	/* Asks for the trial boot on the next reset (1) or takes it back (0). */
	int (*set)(uint64_t armed);
};

void
kern_tryboot_ops_set(
	const struct kern_tryboot_ops *ops);

/*
 * Counts a GPU device whose driver has attached it and will publish its node
 * later (hw.gpu.attaching).
 */
void
kern_gpu_attach_begin(void);

/*
 * Uncounts a GPU device whose node is now published or never will be.
 */
void
kern_gpu_attach_end(void);

/*
 * Reports which USB transfers the kernel log describes (hw.usb.trace, the
 * HW_USB_TRACE_ bits).
 */
uint64_t
kern_usb_trace(void);

/*
 * Adds a driver's operations to those behind hw.gpu.start; each driver calls
 * it once, on the boot thread, before user space runs.  A table already
 * added is not added again, and a driver past the kernel's limit is logged
 * and left out.
 */
void
kern_gpu_start_ops_set(
	const struct kern_gpu_start_ops *ops);

struct gpu_telemetry_entry;

/*
 * Reads one GPU's telemetry into an entry whose driver name is filled and
 * whose other fields are zero: the driver sets the fields it keeps and
 * their bits in valid.  Returns 0, or an errno to leave the GPU out.
 */
typedef int (*kern_gpu_telemetry_read_t)(void *context, struct gpu_telemetry_entry *entry);

/*
 * Lists a GPU in hw.gputelemetry: its driver's name, the
 * function that reads it and its context, which must live as long as the
 * kernel.  The same context is listed once.  Returns 0, or ENOSPC when the
 * list is full.
 */
int
kern_gpu_telemetry_register(
	const char *driver,
	kern_gpu_telemetry_read_t read,
	void *context);

/*
 * Writes the text of hw.gpu.powervr.stages into text (capacity bytes) and
 * returns its length without a NUL.
 */
typedef size_t (*kern_gpu_stages_read_t)(char *text, size_t capacity);

/*
 * Installs the function behind hw.gpu.powervr.stages; called once, on the
 * boot thread, before user space runs.
 */
void
kern_gpu_stages_set(
	kern_gpu_stages_read_t read);

/*
 * Writes the text of hw.gpu.v3d.pool into text (capacity bytes) and returns
 * its length without a NUL.
 */
typedef size_t (*kern_gpu_pool_read_t)(char *text, size_t capacity);

/*
 * Installs the function behind hw.gpu.v3d.pool; called once, when the
 * driver starts its engine, which may be while user space already runs.
 * The function must depend only on what it publishes itself.
 */
void
kern_gpu_pool_set(
	kern_gpu_pool_read_t read);

/*
 * The memory the GPUs hold for one process, in bytes: system memory,
 * memory of the GPU's own, and buffers other processes made that it opened.
 * A buffer is in system or local of the process that made it alone.
 */
struct kern_gpu_memory {
	uint64_t system_bytes;
	uint64_t local_bytes;
	uint64_t imported_bytes;
};

/*
 * Counts the memory the GPUs hold for the process with an ID into memory,
 * which is zero on entry.  Returns 1, or 0 when a driver the process uses
 * does not tell.
 */
typedef int (*kern_gpu_memory_read_t)(int32_t pid, struct kern_gpu_memory *memory);

/*
 * Installs the function that counts a process's GPU memory; the GPU
 * framework calls it when a device registers, always with the same one.
 */
void
kern_gpu_memory_set(
	kern_gpu_memory_read_t read);

#ifndef KERN_HEADER_DRIVER_ONLY
/*
 * Counts a process's GPU memory.  Returns 1, or 0 with zeros when it is not
 * known: no GPU registered, or a driver that does not tell.
 */
int
kern_gpu_memory_read(
	int32_t pid,
	struct kern_gpu_memory *memory);

/* The sysctl tree's own calls and limit, which only the kernel uses. */

void
sysctl_init(void);

/* Reports the kernel's identification, the text kern.osversion gives. */
const char *
sysctl_kernel_version(void);

/* The most bytes of hw.gpu.powervr.stages, its NUL included. */
#define KERN_GPU_STAGES_MAX	256U

/* The most bytes of hw.gpu.v3d.pool, its NUL included. */
#define KERN_GPU_POOL_MAX	128U

int
kern_sysctl(
	const int *name,
	unsigned namelen,
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen,
	int superuser);
#endif

#endif
