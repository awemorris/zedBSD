/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for block_ioctl in src/kern/dev/devfs.c.
 *
 * A user program's ioctl on a block device reaches only the requests
 * the uapi publishes.  A disk driver's own control (DISK_IOCTL_GET_GEOMETRY and
 * any other number) takes a kernel pointer, so block_ioctl never hands it the
 * caller's argument: the request is refused with ENOTTY and the disk layer is
 * not called.  The published requests keep working.
 *
 * tests/devfs-block-ioctl-host-test.sh cuts block_ioctl out of devfs.c into a
 * file and builds this test against it (BLOCK_IOCTL_SOURCE), so the test runs
 * the real function with the kernel primitives stubbed.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <uapi/block.h>
#include <uapi/blkid.h>
#include <uapi/errno.h>

#define DEVFS_HIGH

struct mutex {
	int held;
};

struct backing_claim {
	int unused;
};

struct disk {
	int unused;
};

struct ucred {
	int super;
};

struct file {
	struct mutex f_lock;
	void *f_data;
	struct backing_claim *f_block_claim;
};

/* What the stubs saw. */
static int disk_ioctl_calls;
static unsigned long disk_ioctl_request;
static void *disk_ioctl_argument;
static int caller_is_super;
static int reserve_calls;
static int reload_calls;
static int copyin_calls;
static int copyout_calls;

static struct ucred the_cred;

static struct ucred *
cred_current_ref(void)
{
	the_cred.super = caller_is_super;
	return &the_cred;
}

static int
cred_is_superuser(struct ucred *cred)
{
	return cred->super;
}

static void
cred_release(struct ucred *cred)
{
	(void)cred;
}

static void
mutex_lock(struct mutex *mutex)
{
	mutex->held = 1;
}

static void
mutex_unlock(struct mutex *mutex)
{
	mutex->held = 0;
}

static int
block_reserve(struct file *file, uintptr_t argument)
{
	(void)file;
	(void)argument;
	reserve_calls++;
	return 0;
}

static int
disk_admin_io_begin(struct disk *disk, struct backing_claim *claim)
{
	(void)disk;
	(void)claim;
	return 0;
}

static void
disk_admin_io_end(struct disk *disk, struct backing_claim *claim)
{
	(void)disk;
	(void)claim;
}

static int
partition_reload_claimed(struct disk *disk, struct backing_claim *claim)
{
	(void)disk;
	(void)claim;
	reload_calls++;
	return 0;
}

static int
copyin(uintptr_t user, void *kernel, size_t length)
{
	(void)user;
	copyin_calls++;
	memset(kernel, 0, length);
	return 0;
}

static int
copyout(const void *kernel, uintptr_t user, size_t length)
{
	(void)kernel;
	(void)user;
	(void)length;
	copyout_calls++;
	return 0;
}

static int
disk_block_info(struct disk *disk, struct kern_block_info *info)
{
	(void)disk;
	info->sector_count = 7U;
	return 0;
}

static int
block_identity_get(struct disk *disk, struct block_identity *identity)
{
	(void)disk;
	memset(identity, 0, sizeof(*identity));
	return 0;
}

/* The disk layer's control: it must be reached by nothing from a user program. */
static __attribute__((unused)) int
disk_ioctl(struct disk *disk, unsigned long request, void *argument)
{
	(void)disk;
	disk_ioctl_calls++;
	disk_ioctl_request = request;
	disk_ioctl_argument = argument;
	return 0;
}

#include BLOCK_IOCTL_SOURCE

static int failures;

static void
check(int condition, const char *what)
{
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

static void
reset(void)
{
	disk_ioctl_calls = 0;
	disk_ioctl_request = 0;
	disk_ioctl_argument = NULL;
	caller_is_super = 1;
	reserve_calls = 0;
	reload_calls = 0;
	copyin_calls = 0;
	copyout_calls = 0;
}

int
main(void)
{
	struct disk disk;
	struct file file;
	unsigned long request;
	uintptr_t kernel_address;
	int error;

	memset(&file, 0, sizeof(file));
	file.f_data = &disk;
	kernel_address = (uintptr_t)0xffff800000100000ULL;

	/* DISK_IOCTL_GET_GEOMETRY is 1.  It is refused and never reaches the disk. */
	reset();
	error = block_ioctl(&file, 1UL, 0x1000U);
	check(error == ENOTTY, "request 1 with a user address is ENOTTY");
	check(disk_ioctl_calls == 0, "request 1 does not reach the disk");
	reset();
	error = block_ioctl(&file, 1UL, kernel_address);
	check(error == ENOTTY, "request 1 with a kernel address is ENOTTY");
	check(disk_ioctl_calls == 0, "request 1 with a kernel address does not reach the disk");
	reset();
	error = block_ioctl(&file, 1UL, 0);
	check(error == ENOTTY && disk_ioctl_calls == 0, "request 1 with no argument is refused");

	/* Any number the uapi does not publish is refused the same way, as root too. */
	for (request = 0; request < 0x2000UL; request++) {
		if (request == BLKGETINFO || request == BLKGETIDENTITY ||
		    request == BLKREREADPART || request == BLKRESERVE)
			continue;
		reset();
		error = block_ioctl(&file, request, kernel_address);
		if (error != ENOTTY || disk_ioctl_calls != 0) {
			printf("FAIL: unpublished request %lu: error %d, disk calls %d\n",
			    request, error, disk_ioctl_calls);
			failures++;
			break;
		}
	}
	reset();
	error = block_ioctl(&file, 0xffffffffUL, kernel_address);
	check(error == ENOTTY && disk_ioctl_calls == 0, "a large unpublished request is refused");
	reset();
	caller_is_super = 0;
	error = block_ioctl(&file, 1UL, 0x1000U);
	check(error == ENOTTY && disk_ioctl_calls == 0, "request 1 by a non-root caller is refused");

	/* A file whose disk is gone still answers ENXIO to an unknown request. */
	reset();
	file.f_data = NULL;
	error = block_ioctl(&file, 1UL, 0x1000U);
	check(error == ENXIO && disk_ioctl_calls == 0, "a gone disk answers ENXIO");
	file.f_data = &disk;

	/* The published requests are unchanged. */
	reset();
	error = block_ioctl(&file, BLKGETINFO, 0x1000U);
	check(error == 0 && copyin_calls == 1 && copyout_calls == 1, "BLKGETINFO copies in and out");
	check(disk_ioctl_calls == 0, "BLKGETINFO does not call the disk control");

	reset();
	error = block_ioctl(&file, BLKGETIDENTITY, 0x1000U);
	check(error == 0 && copyout_calls == 1, "BLKGETIDENTITY copies out");
	reset();
	error = block_ioctl(&file, BLKGETIDENTITY, 0);
	check(error == EFAULT, "BLKGETIDENTITY with no address is EFAULT");

	reset();
	error = block_ioctl(&file, BLKREREADPART, 0);
	check(error == 0 && reload_calls == 1, "BLKREREADPART reloads the table");
	reset();
	error = block_ioctl(&file, BLKREREADPART, 5U);
	check(error == EINVAL && reload_calls == 0, "BLKREREADPART with an argument is EINVAL");
	reset();
	caller_is_super = 0;
	error = block_ioctl(&file, BLKREREADPART, 0);
	check(error == EPERM && reload_calls == 0, "BLKREREADPART needs root");

	reset();
	error = block_ioctl(&file, BLKRESERVE, 0x1000U);
	check(error == 0 && reserve_calls == 1, "BLKRESERVE reserves");
	reset();
	caller_is_super = 0;
	error = block_ioctl(&file, BLKRESERVE, 0x1000U);
	check(error == EPERM && reserve_calls == 0, "BLKRESERVE needs root");

	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
