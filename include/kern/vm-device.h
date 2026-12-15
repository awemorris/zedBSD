/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Device-owned memory shared by VM regions and transient user-access pins.
 */

#ifndef KERN_VM_DEVICE_H
#define KERN_VM_DEVICE_H

#include <kern/atomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VM_DEVICE_MMIO 1U
/* Normal non-cacheable RAM remains managed memory and permits ordinary byte copies. */
#define VM_DEVICE_UNCACHED_RAM 2U
/* MMIO whose user translations write-combine (only together with VM_DEVICE_MMIO). */
#define VM_DEVICE_WRITE_COMBINE 4U
/*
 * The mapping belongs to the address space that made it: a fork leaves its
 * range empty in the child, as Linux's VM_DONTCOPY does.  A driver asks for
 * it where the storage is owned by one open session whose release must not
 * wait for a forked child to exec or exit (a GPU allocation).  It is not a
 * storage identity and combines with any of the bits above.
 */
#define VM_DEVICE_NO_FORK 8U

struct file;

/*
 * Immutable storage retained by the device until the final release callback.
 * A mapping's lifetime includes every forked/split region and in-flight pin.
 * The file keeps its open device session alive until that callback completes.
 */
struct vm_device_mapping {
	refcount_t references;
	struct file *file;
	uint64_t physical;
	void *address;
	size_t bytes;
	uint32_t attributes;
	uint32_t max_prot;
	void (*release)(void *);
	void *owner;
};

/*
 * The caller owns the storage until create succeeds; failure consumes nothing.
 * Success retains file and transfers one eventual release callback to the VM.
 */
int vm_device_create(struct file *file, uint64_t physical, void *address, size_t bytes, uint32_t attributes, uint32_t max_prot, void (*release)(void *), void *owner, struct vm_device_mapping **result);
/* Whether this port's user translations can write-combine device pages (VM_DEVICE_WRITE_COMBINE). */
bool vm_device_write_combine_supported(void);
void vm_device_ref(struct vm_device_mapping *mapping);
void vm_device_put(struct vm_device_mapping *mapping);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
uint32_t vm_device_page_attributes(const struct vm_device_mapping *mapping);
int vm_device_read(struct vm_device_mapping *mapping, size_t offset, void *destination, size_t bytes);
int vm_device_write(struct vm_device_mapping *mapping, size_t offset, const void *source, size_t bytes);
#endif

#endif
