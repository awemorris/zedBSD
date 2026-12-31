/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of lsblk's collection (userland/base/lsblk/collect.c).
 *
 * The pure steps run on records the test makes up, and every expected value
 * is worked out by hand in the comments: the system steps run on files of
 * the host, where a node of /dev cannot be answered by the kernel.
 *
 * Usage: lsblk-host-test SCRATCH_DIRECTORY (an empty directory of the test's).
 */

#include <sys/ioctl.h>

#include "check.h"
#include "userland/base/lsblk/collect.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The records of the list's fake devices are made by fake_device. */
static void test_block_table_step3(void);
static void test_hardware_names(void);

/*
 * Makes a list of count all-zero records with no parent, as the header allows.
 */
static struct lsblk_list
fake_list(
	size_t count)
{
	struct lsblk_list list;
	size_t i;

	/* Allocates the array. */
	list.devices = calloc(count, sizeof(*list.devices));
	list.count = count;
	list.capacity = count;

	/* Gives every record no parent. */
	for (i = 0; i < count; i++)
		list.devices[i].parent = LSBLK_NO_PARENT;

	/* The list. */
	return list;
}

/*
 * Fills one record of a fake list.
 */
static void
fake_device(
	struct lsblk_list *list,
	size_t index,
	const char *name,
	unsigned int known,
	unsigned int type,
	uint32_t registration,
	uint32_t parent_registration,
	uint64_t start)
{
	struct lsblk_device *device;

	/* Sets the fields a step 1 and step 2 would have set. */
	device = &list->devices[index];
	snprintf(device->name, sizeof(device->name), "%s", name);
	device->known = known;
	device->type = type;
	device->registration = registration;
	device->parent_registration = parent_registration;
	device->start = start;
}

/*
 * Makes one hw.diskstats entry.
 */
static struct disk_stats_entry
fake_entry(
	const char *name,
	uint32_t kind,
	uint32_t flags)
{
	struct disk_stats_entry entry;

	/* Zeroes it, then sets the three fields the collection reads. */
	memset(&entry, 0, sizeof(entry));
	snprintf(entry.name, sizeof(entry.name), "%s", name);
	entry.kind = kind;
	entry.flags = flags;

	/* The entry. */
	return entry;
}

/*
 * Makes one mount table entry.
 */
static struct kern_mount_info
fake_mount(
	uint32_t device,
	uint32_t kind,
	const char *source,
	const char *target)
{
	struct kern_mount_info mount;

	/* Zeroes it, then sets the fields the collection reads. */
	memset(&mount, 0, sizeof(mount));
	mount.device = device;
	mount.kind = kind;
	snprintf(mount.source, sizeof(mount.source), "%s", source);
	snprintf(mount.target, sizeof(mount.target), "%s", target);

	/* The entry. */
	return mount;
}

/*
 * B1: a list of a root user, where every record has GEOMETRY.
 */
static void
test_root_list(void)
{
	static const struct {
		const char *name;
		unsigned int type;
		uint32_t registration;
		uint32_t parent_registration;
		uint64_t start;
	} table[7] = {
		{ "nvme0n1p2", LSBLK_TYPE_PART, 12, 10, 2099200 },
		{ "nvme0n1", LSBLK_TYPE_DISK, 10, 0, 0 },
		{ "nvme0n1p1", LSBLK_TYPE_PART, 11, 10, 2048 },
		{ "sda", LSBLK_TYPE_DISK, 20, 0, 0 },
		{ "sda1", LSBLK_TYPE_PART, 21, 20, 2048 },
		{ "loop0", LSBLK_TYPE_LOOP, 30, 0, 0 },
		{ "nvme0n1p10", LSBLK_TYPE_PART, 13, 10, 9999999 }
	};
	static const size_t expected_order[7] = { 5, 1, 2, 0, 6, 3, 4 };
	static const unsigned int expected_depth[7] = { 0, 0, 1, 1, 1, 0, 1 };
	struct lsblk_list list;
	struct disk_stats_entry entries[3];
	struct kern_mount_info mounts[10];
	size_t order[7];
	unsigned int depth[7];
	size_t i;
	int error;

	/* Makes the list. */
	list = fake_list(7);
	for (i = 0; i < 7; i++)
		fake_device(&list, i, table[i].name, LSBLK_KNOWN_NODE | LSBLK_KNOWN_GEOMETRY, table[i].type, table[i].registration, table[i].parent_registration, table[i].start);

	/* Step 4: nvme0n1 is NVMe, sda is a removable USB disk, mmcblk0 is not listed. */
	entries[0] = fake_entry("nvme0n1", DISK_STATS_KIND_NVME, 0);
	entries[1] = fake_entry("sda", DISK_STATS_KIND_USB, DISK_STATS_REMOVABLE);
	entries[2] = fake_entry("mmcblk0", DISK_STATS_KIND_SDMMC, 0);
	error = lsblk_attach_transport(&list, entries, 3);
	CHECK_UNSIGNED(error, 0);
	CHECK_STRING(list.devices[0].transport, "nvme");
	CHECK_STRING(list.devices[1].transport, "nvme");
	CHECK_STRING(list.devices[2].transport, "nvme");
	CHECK_STRING(list.devices[6].transport, "nvme");
	CHECK_STRING(list.devices[3].transport, "usb");
	CHECK_STRING(list.devices[4].transport, "usb");
	CHECK_STRING(list.devices[5].transport, "");
	for (i = 0; i < 7; i++) {
		CHECK((list.devices[i].known & LSBLK_KNOWN_FLAGS) == 0);
		CHECK(list.devices[i].read_only == 0);
		CHECK(list.devices[i].removable == 0);
		if (i == 5)
			CHECK((list.devices[i].known & LSBLK_KNOWN_TRANSPORT) == 0);
		else
			CHECK((list.devices[i].known & LSBLK_KNOWN_TRANSPORT) != 0);
	}

	/* Step 5: the parents come from the registrations, and a second run changes nothing. */
	for (i = 0; i < 2; i++) {
		error = lsblk_link(&list);
		CHECK_UNSIGNED(error, 0);
		CHECK_UNSIGNED(list.devices[0].parent, 1);
		CHECK_UNSIGNED(list.devices[2].parent, 1);
		CHECK_UNSIGNED(list.devices[6].parent, 1);
		CHECK_UNSIGNED(list.devices[4].parent, 3);
		CHECK(list.devices[1].parent == LSBLK_NO_PARENT);
		CHECK(list.devices[3].parent == LSBLK_NO_PARENT);
		CHECK(list.devices[5].parent == LSBLK_NO_PARENT);
		CHECK_STRING(list.devices[0].parent_name, "nvme0n1");
		CHECK_STRING(list.devices[2].parent_name, "nvme0n1");
		CHECK_STRING(list.devices[6].parent_name, "nvme0n1");
		CHECK_STRING(list.devices[4].parent_name, "sda");
		CHECK_STRING(list.devices[1].parent_name, "");
		CHECK_STRING(list.devices[3].parent_name, "");
		CHECK_STRING(list.devices[5].parent_name, "");
	}

	/*
	 * Step 6: device 12 is nvme0n1p2; 21 is sda1; the bind mount and tmpfs
	 * belong to no record; a device 0 is found by name; device 11 has five
	 * mounts of which four fit.
	 */
	mounts[0] = fake_mount(12, 0, "nvme0n1p2", "/");
	mounts[1] = fake_mount(21, 0, "sda1", "/mnt/usb");
	mounts[2] = fake_mount(12, KERN_MOUNT_INFO_BIND, "", "/bind");
	mounts[3] = fake_mount(0, 0, "tmpfs", "/tmp");
	mounts[4] = fake_mount(0, 0, "sda1", "/mnt/second");
	mounts[5] = fake_mount(11, 0, "nvme0n1p1", "/a");
	mounts[6] = fake_mount(11, 0, "nvme0n1p1", "/b");
	mounts[7] = fake_mount(11, 0, "nvme0n1p1", "/c");
	mounts[8] = fake_mount(11, 0, "nvme0n1p1", "/d");
	mounts[9] = fake_mount(11, 0, "nvme0n1p1", "/e");
	error = lsblk_attach_mounts(&list, mounts, 10);
	CHECK_UNSIGNED(error, 0);
	CHECK_UNSIGNED(list.devices[0].mountpoint_count, 1);
	CHECK_STRING(list.devices[0].mountpoints[0], "/");
	CHECK_UNSIGNED(list.devices[4].mountpoint_count, 2);
	CHECK_STRING(list.devices[4].mountpoints[0], "/mnt/usb");
	CHECK_STRING(list.devices[4].mountpoints[1], "/mnt/second");
	CHECK_UNSIGNED(list.devices[2].mountpoint_count, 4);
	CHECK_STRING(list.devices[2].mountpoints[0], "/a");
	CHECK_STRING(list.devices[2].mountpoints[1], "/b");
	CHECK_STRING(list.devices[2].mountpoints[2], "/c");
	CHECK_STRING(list.devices[2].mountpoints[3], "/d");
	CHECK_UNSIGNED(list.devices[1].mountpoint_count, 0);
	CHECK_UNSIGNED(list.devices[3].mountpoint_count, 0);
	CHECK_UNSIGNED(list.devices[5].mountpoint_count, 0);
	CHECK_UNSIGNED(list.devices[6].mountpoint_count, 0);
	for (i = 0; i < 7; i++)
		CHECK((list.devices[i].known & LSBLK_KNOWN_MOUNTS) != 0);

	/*
	 * Order: the records without a parent are loop0 (5), nvme0n1 (1) and sda
	 * (3), in name order; nvme0n1's children by start 2048, 2099200 and
	 * 9999999 are 2, 0 and 6; sda's child is 4.
	 */
	error = lsblk_order(&list, order, depth);
	CHECK_UNSIGNED(error, 0);
	for (i = 0; i < 7; i++) {
		CHECK_UNSIGNED(order[i], expected_order[i]);
		CHECK_UNSIGNED(depth[i], expected_depth[i]);
	}

	/* Frees the list; a second free of the emptied list is harmless. */
	lsblk_list_free(&list);
	CHECK_UNSIGNED(list.count, 0);
	lsblk_list_free(&list);
	lsblk_list_free(NULL);
}

/*
 * B2: a list of an ordinary user, where no record has GEOMETRY.
 */
static void
test_user_list(void)
{
	static const char *const names[7] = { "sda", "sda1", "sda10", "nvme0n1", "nvme0n10", "nvme0n1p1", "zram0" };
	static const char *const expected_names[7] = { "nvme0n1", "nvme0n1p1", "nvme0n10", "sda", "sda1", "sda10", "zram0" };
	static const unsigned int expected_depth[7] = { 0, 1, 0, 0, 1, 1, 0 };
	struct lsblk_list list;
	struct disk_stats_entry entries[3];
	size_t order[7];
	unsigned int depth[7];
	size_t i;
	int error;

	/* Makes the list. */
	list = fake_list(7);
	for (i = 0; i < 7; i++)
		fake_device(&list, i, names[i], LSBLK_KNOWN_NODE, LSBLK_TYPE_UNKNOWN, 0, 0, 0);

	/* Step 4: sda is a removable USB disk; nvme0n10 is a read-only NVMe disk. */
	entries[0] = fake_entry("sda", DISK_STATS_KIND_USB, DISK_STATS_REMOVABLE);
	entries[1] = fake_entry("nvme0n1", DISK_STATS_KIND_NVME, 0);
	entries[2] = fake_entry("nvme0n10", DISK_STATS_KIND_NVME, DISK_STATS_READ_ONLY);
	error = lsblk_attach_transport(&list, entries, 3);
	CHECK_UNSIGNED(error, 0);
	CHECK_UNSIGNED(list.devices[0].type, LSBLK_TYPE_DISK);
	CHECK_UNSIGNED(list.devices[0].removable, 1);
	CHECK_UNSIGNED(list.devices[0].read_only, 0);
	CHECK((list.devices[0].known & LSBLK_KNOWN_FLAGS) != 0);
	CHECK((list.devices[0].known & LSBLK_KNOWN_TRANSPORT) != 0);
	CHECK_STRING(list.devices[0].transport, "usb");
	CHECK_UNSIGNED(list.devices[3].type, LSBLK_TYPE_DISK);
	CHECK_STRING(list.devices[3].transport, "nvme");
	CHECK_UNSIGNED(list.devices[4].type, LSBLK_TYPE_DISK);
	CHECK_UNSIGNED(list.devices[4].read_only, 1);
	CHECK_STRING(list.devices[4].transport, "nvme");
	CHECK_STRING(list.devices[1].transport, "usb");
	CHECK_STRING(list.devices[2].transport, "usb");
	CHECK_STRING(list.devices[5].transport, "nvme");
	CHECK_UNSIGNED(list.devices[1].type, LSBLK_TYPE_UNKNOWN);
	CHECK((list.devices[6].known & LSBLK_KNOWN_TRANSPORT) == 0);
	CHECK_STRING(list.devices[6].transport, "");

	/* Step 5: the names tell the partitions. */
	error = lsblk_link(&list);
	CHECK_UNSIGNED(error, 0);
	CHECK_UNSIGNED(list.devices[1].parent, 0);
	CHECK_UNSIGNED(list.devices[2].parent, 0);
	CHECK_UNSIGNED(list.devices[1].type, LSBLK_TYPE_PART);
	CHECK_UNSIGNED(list.devices[2].type, LSBLK_TYPE_PART);
	CHECK_UNSIGNED(list.devices[5].parent, 3);
	CHECK_UNSIGNED(list.devices[5].type, LSBLK_TYPE_PART);
	CHECK_STRING(list.devices[5].parent_name, "nvme0n1");
	CHECK(list.devices[4].parent == LSBLK_NO_PARENT);
	CHECK_UNSIGNED(list.devices[4].type, LSBLK_TYPE_DISK);
	CHECK(list.devices[6].parent == LSBLK_NO_PARENT);
	CHECK_UNSIGNED(list.devices[6].type, LSBLK_TYPE_UNKNOWN);

	/*
	 * Order: "nvme0n1" < "nvme0n10" by the numbers 1 < 10, then sda, then
	 * zram0; the children have no GEOMETRY, so they go by name: "sda1" <
	 * "sda10" by 1 < 10.
	 */
	error = lsblk_order(&list, order, depth);
	CHECK_UNSIGNED(error, 0);
	for (i = 0; i < 7; i++) {
		CHECK_STRING(list.devices[order[i]].name, expected_names[i]);
		CHECK_UNSIGNED(depth[i], expected_depth[i]);
	}

	lsblk_list_free(&list);
}

/*
 * B3: the order of names.
 */
static void
test_name_compare(void)
{
	char nines[40];
	char ones[40];

	/* Letters, numbers, and the end of a name. */
	CHECK(lsblk_name_compare("sda", "sdb") < 0);
	CHECK(lsblk_name_compare("sdb", "sda") > 0);
	CHECK(lsblk_name_compare("nvme0n1", "nvme1n1") < 0);
	CHECK(lsblk_name_compare("nvme0n1p2", "nvme0n1p10") < 0);
	CHECK(lsblk_name_compare("sda", "sda") == 0);
	CHECK(lsblk_name_compare("sda", "sda1") < 0);
	CHECK(lsblk_name_compare("loop0", "nvme0n1") < 0);

	/* Equal numbers: the run with more zeros is later, and the rest is not looked at. */
	CHECK(lsblk_name_compare("a01", "a1") > 0);
	CHECK(lsblk_name_compare("a1", "a01") < 0);
	CHECK(lsblk_name_compare("a1x", "a01b") < 0);
	CHECK(lsblk_name_compare("a0", "a00") < 0);

	/* A number of 31 digits is larger than one of 30 digits, whatever the digits. */
	strcpy(nines, "a");
	memset(nines + 1, '9', 30);
	nines[31] = '\0';
	strcpy(ones, "a1");
	memset(ones + 2, '0', 30);
	ones[32] = '\0';
	CHECK(lsblk_name_compare(nines, ones) < 0);
	CHECK(lsblk_name_compare(ones, nines) > 0);
}

/*
 * B4: the system steps, on the files of the host.
 */
static void
test_system_steps(
	const char *scratch)
{
	struct lsblk_list list;
	struct lsblk_device device;
	char directory[512];
	char path[600];
	int descriptor;
	int error;

	/* A directory "dev" with an ordinary file has no block node. */
	snprintf(directory, sizeof(directory), "%s/dev", scratch);
	error = mkdir(directory, 0700);
	CHECK_UNSIGNED(error, 0);
	snprintf(path, sizeof(path), "%s/dev/x", scratch);
	descriptor = open(path, O_WRONLY | O_CREAT, 0600);
	CHECK(descriptor >= 0);
	if (descriptor >= 0)
		close(descriptor);

	memset(&list, 0, sizeof(list));
	error = lsblk_scan_directory(&list, directory);
	CHECK_UNSIGNED(error, 0);
	CHECK_UNSIGNED(list.count, 0);
	lsblk_list_free(&list);

	/* A missing directory, and missing arguments. */
	snprintf(path, sizeof(path), "%s/nonexistent", scratch);
	error = lsblk_scan_directory(&list, path);
	CHECK_UNSIGNED(error, ENOENT);
	error = lsblk_scan_directory(NULL, directory);
	CHECK_UNSIGNED(error, EINVAL);
	error = lsblk_scan_directory(&list, NULL);
	CHECK_UNSIGNED(error, EINVAL);

	/* An ordinary file does not answer BLKGETINFO: the record is refused. */
	snprintf(path, sizeof(path), "%s/dev/x", scratch);
	memset(&device, 0, sizeof(device));
	error = lsblk_query_node(&device, path, LSBLK_WANT_IDENTITY);
	CHECK_UNSIGNED(error, 0);
	CHECK(device.refused != 0);
	CHECK((device.known & LSBLK_KNOWN_GEOMETRY) == 0);
	CHECK((device.known & LSBLK_KNOWN_IDENTITY) == 0);

	/* A missing node is refused with the error of the open. */
	snprintf(path, sizeof(path), "%s/dev/missing", scratch);
	memset(&device, 0, sizeof(device));
	error = lsblk_query_node(&device, path, 0);
	CHECK_UNSIGNED(error, 0);
	CHECK_UNSIGNED(device.refused, ENOENT);
	error = lsblk_query_node(NULL, path, 0);
	CHECK_UNSIGNED(error, EINVAL);
	error = lsblk_query_node(&device, NULL, 0);
	CHECK_UNSIGNED(error, EINVAL);

	/* The usage of a file system: the scratch directory's own. */
	list = fake_list(2);
	fake_device(&list, 0, "sda1", LSBLK_KNOWN_NODE | LSBLK_KNOWN_MOUNTS, LSBLK_TYPE_UNKNOWN, 0, 0, 0);
	fake_device(&list, 1, "sda2", LSBLK_KNOWN_NODE | LSBLK_KNOWN_MOUNTS, LSBLK_TYPE_UNKNOWN, 0, 0, 0);
	list.devices[0].mountpoint_count = 1;
	snprintf(list.devices[0].mountpoints[0], sizeof(list.devices[0].mountpoints[0]), "%s", scratch);
	error = lsblk_attach_usage(&list);
	CHECK_UNSIGNED(error, 0);
	CHECK((list.devices[0].known & LSBLK_KNOWN_FS_USAGE) != 0);
	CHECK(list.devices[0].fs_size > 0);
	CHECK(list.devices[0].fs_used <= list.devices[0].fs_size);
	CHECK(list.devices[0].fs_avail <= list.devices[0].fs_size);
	CHECK((list.devices[1].known & LSBLK_KNOWN_FS_USAGE) == 0);
	CHECK_UNSIGNED(list.devices[1].fs_size, 0);
	error = lsblk_attach_usage(NULL);
	CHECK_UNSIGNED(error, EINVAL);
	lsblk_list_free(&list);

	/* The names of the transports. */
	CHECK_STRING(lsblk_transport_name(DISK_STATS_KIND_NVME), "nvme");
	CHECK_STRING(lsblk_transport_name(DISK_STATS_KIND_USB), "usb");
	CHECK_STRING(lsblk_transport_name(DISK_STATS_KIND_UAS), "usb");
	CHECK_STRING(lsblk_transport_name(DISK_STATS_KIND_IDE), "ata");
	CHECK_STRING(lsblk_transport_name(DISK_STATS_KIND_SDMMC), "mmc");
	CHECK_STRING(lsblk_transport_name(DISK_STATS_KIND_SCSI), "scsi");
	CHECK_STRING(lsblk_transport_name(DISK_STATS_KIND_OTHER), "");
	CHECK_STRING(lsblk_transport_name(99), "");

	/* The whole collection on the host's own /dev: it finds the nodes or none, and never fails. */
	memset(&list, 0, sizeof(list));
	error = lsblk_collect(&list, LSBLK_WANT_IDENTITY | LSBLK_WANT_FS_USAGE);
	CHECK_UNSIGNED(error, 0);
	lsblk_list_free(&list);
	error = lsblk_collect(NULL, 0);
	CHECK_UNSIGNED(error, EINVAL);
	list = fake_list(1);
	error = lsblk_collect(&list, 0);
	CHECK_UNSIGNED(error, EINVAL);
	lsblk_list_free(&list);
}

/*
 * B5: wrong arguments and input that is not to be trusted.
 */
static void
test_bad_input(void)
{
	struct lsblk_list list;
	struct lsblk_list empty;
	struct disk_stats_entry entry;
	struct kern_mount_info mount;
	struct disk_stats_entry entries[1];
	struct kern_mount_info mounts[1];
	size_t order[3];
	unsigned int depth[3];
	int error;

	/* Missing lists and missing arrays with a count. */
	memset(&empty, 0, sizeof(empty));
	error = lsblk_attach_transport(NULL, NULL, 0);
	CHECK_UNSIGNED(error, EINVAL);
	error = lsblk_attach_mounts(NULL, NULL, 0);
	CHECK_UNSIGNED(error, EINVAL);
	error = lsblk_link(NULL);
	CHECK_UNSIGNED(error, EINVAL);
	error = lsblk_order(NULL, order, depth);
	CHECK_UNSIGNED(error, EINVAL);
	list = fake_list(1);
	fake_device(&list, 0, "sda", LSBLK_KNOWN_NODE, LSBLK_TYPE_UNKNOWN, 0, 0, 0);
	error = lsblk_attach_transport(&list, NULL, 1);
	CHECK_UNSIGNED(error, EINVAL);
	error = lsblk_attach_mounts(&list, NULL, 1);
	CHECK_UNSIGNED(error, EINVAL);
	error = lsblk_attach_transport(&list, NULL, 0);
	CHECK_UNSIGNED(error, 0);
	error = lsblk_attach_mounts(&list, NULL, 0);
	CHECK_UNSIGNED(error, 0);
	error = lsblk_order(&list, NULL, depth);
	CHECK_UNSIGNED(error, EINVAL);
	error = lsblk_order(&list, order, NULL);
	CHECK_UNSIGNED(error, EINVAL);
	error = lsblk_order(&empty, NULL, NULL);
	CHECK_UNSIGNED(error, 0);
	lsblk_list_free(&list);

	/* A name of 32 bytes with no NUL matches no record, and nothing is read past it. */
	list = fake_list(1);
	fake_device(&list, 0, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", LSBLK_KNOWN_NODE, LSBLK_TYPE_UNKNOWN, 0, 0, 0);
	CHECK_UNSIGNED(strlen(list.devices[0].name), 31);
	memset(&entry, 0, sizeof(entry));
	memset(entry.name, 'a', sizeof(entry.name));
	entry.kind = DISK_STATS_KIND_NVME;
	entries[0] = entry;
	error = lsblk_attach_transport(&list, entries, 1);
	CHECK_UNSIGNED(error, 0);
	CHECK((list.devices[0].known & LSBLK_KNOWN_TRANSPORT) == 0);
	CHECK_STRING(list.devices[0].transport, "");

	/* A source of 256 bytes with no NUL matches no record; a target of 256 bytes is cut to 255. */
	memset(&mount, 0, sizeof(mount));
	memset(mount.source, 'a', sizeof(mount.source));
	memset(mount.target, 'b', sizeof(mount.target));
	mounts[0] = mount;
	error = lsblk_attach_mounts(&list, mounts, 1);
	CHECK_UNSIGNED(error, 0);
	CHECK_UNSIGNED(list.devices[0].mountpoint_count, 0);
	snprintf(mount.source, sizeof(mount.source), "%s", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
	mounts[0] = mount;
	error = lsblk_attach_mounts(&list, mounts, 1);
	CHECK_UNSIGNED(error, 0);
	CHECK_UNSIGNED(list.devices[0].mountpoint_count, 1);
	CHECK_UNSIGNED(strlen(list.devices[0].mountpoints[0]), LSBLK_PATH_MAX - 1U);
	lsblk_list_free(&list);

	/* A parent outside the list, and a loop of parents, are shown at the top. */
	list = fake_list(3);
	fake_device(&list, 0, "a", LSBLK_KNOWN_NODE, LSBLK_TYPE_UNKNOWN, 0, 0, 0);
	fake_device(&list, 1, "b", LSBLK_KNOWN_NODE, LSBLK_TYPE_UNKNOWN, 0, 0, 0);
	fake_device(&list, 2, "c", LSBLK_KNOWN_NODE, LSBLK_TYPE_UNKNOWN, 0, 0, 0);
	list.devices[0].parent = 99;
	list.devices[1].parent = 2;
	list.devices[2].parent = 1;
	error = lsblk_order(&list, order, depth);
	CHECK_UNSIGNED(error, 0);
	CHECK_UNSIGNED(order[0], 0);
	CHECK_UNSIGNED(order[1], 1);
	CHECK_UNSIGNED(order[2], 2);
	CHECK_UNSIGNED(depth[0], 0);
	CHECK_UNSIGNED(depth[1], 0);
	CHECK_UNSIGNED(depth[2], 0);
	lsblk_list_free(&list);
}

/*
 * B6: step 3 fills EACCES records from a block table, including partitions
 * and cached identities, while leaving non-EACCES records alone.
 */
static void
test_block_table_step3(void)
{
	struct lsblk_list list;
	struct system_block_info entries[3];
	size_t order[3];
	unsigned int depth[3];
	int error;

	/* Two EACCES records (whole disk and partition) plus one ENOENT record. */
	list = fake_list(3);
	fake_device(&list, 0, "nvme0n1", LSBLK_KNOWN_NODE, LSBLK_TYPE_UNKNOWN, 0, 0, 0);
	fake_device(&list, 1, "nvme0n1p1", LSBLK_KNOWN_NODE, LSBLK_TYPE_UNKNOWN, 0, 0, 0);
	fake_device(&list, 2, "sd0", LSBLK_KNOWN_NODE, LSBLK_TYPE_UNKNOWN, 0, 0, 0);
	list.devices[0].refused = EACCES;
	list.devices[1].refused = EACCES;
	list.devices[2].refused = ENOENT;

	memset(entries, 0, sizeof(entries));

	entries[0].index = 0U;
	entries[0].version = KERN_SYSTEM_BLOCK_VERSION;
	entries[0].struct_size = sizeof(entries[0]);
	entries[0].transport = DISK_STATS_KIND_NVME;
	entries[0].info.version = KERN_BLOCK_VERSION;
	entries[0].info.struct_size = sizeof(entries[0].info);
	entries[0].info.device = 10U;
	entries[0].info.sector_size = 512U;
	entries[0].info.sector_count = 2000U;
	snprintf(entries[0].info.name, sizeof(entries[0].info.name), "nvme0n1");

	entries[1].index = 1U;
	entries[1].version = KERN_SYSTEM_BLOCK_VERSION;
	entries[1].struct_size = sizeof(entries[1]);
	entries[1].transport = DISK_STATS_KIND_NVME;
	entries[1].info.version = KERN_BLOCK_VERSION;
	entries[1].info.struct_size = sizeof(entries[1].info);
	entries[1].info.device = 11U;
	entries[1].info.parent_device = 10U;
	entries[1].info.flags = KERN_BLOCK_PARTITION;
	entries[1].info.sector_size = 512U;
	entries[1].info.sector_count = 1000U;
	entries[1].info.parent_offset = 2048U;
	snprintf(entries[1].info.name, sizeof(entries[1].info.name), "nvme0n1p1");
	entries[1].identity_known = 1U;
	entries[1].identity.flags = KERN_BLKID_TYPE | KERN_BLKID_UUID;
	snprintf(entries[1].identity.type, sizeof(entries[1].identity.type), "ufs");
	snprintf(entries[1].identity.uuid, sizeof(entries[1].identity.uuid), "abcd-1234");

	/* An entry for sd0 must not touch a record whose refused is ENOENT. */
	entries[2].index = 2U;
	entries[2].version = KERN_SYSTEM_BLOCK_VERSION;
	entries[2].struct_size = sizeof(entries[2]);
	entries[2].info.version = KERN_BLOCK_VERSION;
	entries[2].info.struct_size = sizeof(entries[2].info);
	entries[2].info.device = 20U;
	snprintf(entries[2].info.name, sizeof(entries[2].info.name), "sd0");

	error = lsblk_attach_table(&list, entries, 3, LSBLK_WANT_IDENTITY);
	CHECK_UNSIGNED(error, 0);
	CHECK_UNSIGNED(list.devices[0].refused, 0);
	CHECK((list.devices[0].known & LSBLK_KNOWN_GEOMETRY) != 0);
	CHECK((list.devices[0].known & LSBLK_KNOWN_TRANSPORT) != 0);
	CHECK_STRING(list.devices[0].transport, "nvme");
	CHECK((list.devices[0].known & LSBLK_KNOWN_IDENTITY) == 0);

	CHECK_UNSIGNED(list.devices[1].refused, 0);
	CHECK((list.devices[1].known & LSBLK_KNOWN_GEOMETRY) != 0);
	CHECK_UNSIGNED(list.devices[1].type, LSBLK_TYPE_PART);
	CHECK_STRING(list.devices[1].transport, "nvme");
	CHECK((list.devices[1].known & LSBLK_KNOWN_IDENTITY) != 0);
	CHECK_STRING(list.devices[1].identity.uuid, "abcd-1234");

	CHECK_UNSIGNED(list.devices[2].refused, ENOENT);
	CHECK((list.devices[2].known & LSBLK_KNOWN_GEOMETRY) == 0);

	/* Linking and ordering then place nvme0n1p1 under nvme0n1. */
	CHECK_UNSIGNED(lsblk_link(&list), 0);
	CHECK_UNSIGNED(list.devices[1].parent, 0);
	CHECK_UNSIGNED(lsblk_order(&list, order, depth), 0);
	CHECK_UNSIGNED(depth[0], 0);
	CHECK_UNSIGNED(depth[1], 1);

	lsblk_list_free(&list);
}

/*
 * The names of the hardware are attached by name whatever step 2 answered;
 * an entry with no name is skipped, and a string the kernel did not terminate
 * is cut at the end of its field.
 */
static void
test_hardware_names(void)
{
	struct lsblk_list list;
	struct system_block_info entries[4];
	size_t i;
	int error;

	/* A disk root could open, its partition, a disk the table lacks, one with full fields, and a nameless record. */
	list = fake_list(5);
	fake_device(&list, 0, "sda", LSBLK_KNOWN_NODE | LSBLK_KNOWN_GEOMETRY, LSBLK_TYPE_DISK, 1, 0, 0);
	fake_device(&list, 1, "sda1", LSBLK_KNOWN_NODE, LSBLK_TYPE_UNKNOWN, 0, 0, 0);
	fake_device(&list, 2, "nvme0n1", LSBLK_KNOWN_NODE, LSBLK_TYPE_UNKNOWN, 0, 0, 0);
	fake_device(&list, 3, "sdb", LSBLK_KNOWN_NODE, LSBLK_TYPE_UNKNOWN, 0, 0, 0);
	fake_device(&list, 4, "", LSBLK_KNOWN_NODE, LSBLK_TYPE_UNKNOWN, 0, 0, 0);
	list.devices[1].refused = EACCES;

	memset(entries, 0, sizeof(entries));
	for (i = 0U; i < 4U; i++) {
		entries[i].version = KERN_SYSTEM_BLOCK_VERSION;
		entries[i].struct_size = sizeof(entries[i]);
		entries[i].info.version = KERN_BLOCK_VERSION;
		entries[i].info.struct_size = sizeof(entries[i].info);
	}

	snprintf(entries[0].info.name, sizeof(entries[0].info.name), "sda");
	snprintf(entries[0].vendor, sizeof(entries[0].vendor), "SanDisk");
	snprintf(entries[0].model, sizeof(entries[0].model), "Cruzer Blade");
	snprintf(entries[0].serial, sizeof(entries[0].serial), "4C530001230101");
	snprintf(entries[0].table, sizeof(entries[0].table), "dos");

	snprintf(entries[1].info.name, sizeof(entries[1].info.name), "sda1");
	snprintf(entries[1].table, sizeof(entries[1].table), "dos");

	/* This one has no name, so it must match nothing, not even the record with none. */
	snprintf(entries[2].model, sizeof(entries[2].model), "nameless");

	snprintf(entries[3].info.name, sizeof(entries[3].info.name), "sdb");
	memset(entries[3].vendor, 'V', sizeof(entries[3].vendor));
	memset(entries[3].model, 'M', sizeof(entries[3].model));
	memset(entries[3].serial, 'S', sizeof(entries[3].serial));
	memset(entries[3].table, 'T', sizeof(entries[3].table));

	error = lsblk_attach_hardware(&list, entries, 4);
	CHECK_UNSIGNED(error, 0);

	CHECK((list.devices[0].known & LSBLK_KNOWN_HARDWARE) != 0);
	CHECK_STRING(list.devices[0].vendor, "SanDisk");
	CHECK_STRING(list.devices[0].model, "Cruzer Blade");
	CHECK_STRING(list.devices[0].serial, "4C530001230101");
	CHECK_STRING(list.devices[0].table, "dos");
	CHECK_UNSIGNED(list.devices[0].refused, 0);

	CHECK((list.devices[1].known & LSBLK_KNOWN_HARDWARE) != 0);
	CHECK_STRING(list.devices[1].model, "");
	CHECK_STRING(list.devices[1].table, "dos");
	CHECK_UNSIGNED(list.devices[1].refused, EACCES);

	CHECK((list.devices[2].known & LSBLK_KNOWN_HARDWARE) == 0);
	CHECK((list.devices[4].known & LSBLK_KNOWN_HARDWARE) == 0);

	/* The full fields keep one byte for the end: 11, 47, 31 and 7 characters. */
	CHECK_UNSIGNED(strlen(list.devices[3].vendor), 11);
	CHECK_UNSIGNED(strlen(list.devices[3].model), 47);
	CHECK_UNSIGNED(strlen(list.devices[3].serial), 31);
	CHECK_UNSIGNED(strlen(list.devices[3].table), 7);

	/* Arguments out of range. */
	CHECK_UNSIGNED(lsblk_attach_hardware(NULL, entries, 4), EINVAL);
	CHECK_UNSIGNED(lsblk_attach_hardware(&list, NULL, 4), EINVAL);
	CHECK_UNSIGNED(lsblk_attach_hardware(&list, NULL, 0), 0);

	lsblk_list_free(&list);
}

/*
 * Runs every group of checks.
 */
int
main(
	int argc,
	char **argv)
{
	/* Needs the scratch directory the runner gives. */
	if (argc < 2) {
		fprintf(stderr, "usage: lsblk-host-test SCRATCH_DIRECTORY\n");
		return EXIT_FAILURE;
	}

	/* Runs the groups. */
	test_root_list();
	test_user_list();
	test_name_compare();
	test_system_steps(argv[1]);
	test_bad_input();
	test_block_table_step3();
	test_hardware_names();

	/* Reports. */
	return check_finish("lsblk");
}
