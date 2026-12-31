/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What lsblk knows of the block devices, and how it learns it.
 *
 * lsblk_collect runs the steps below in order on one list of records.  Each
 * step fills the fields it can and sets their group's bit in the record's
 * known; a field outside a known group is shown as unknown (empty, or null
 * in JSON).  The steps that read the system are kept apart from the pure
 * steps, which a host test runs on records it makes up:
 *
 *   1. lsblk_scan_directory (system): a record for each block node of /dev,
 *      with its name and device number (stat), anyone may.
 *   2. lsblk_query_node (system), for each record: open the node and ask
 *      BLKGETINFO (GEOMETRY) and BLKGETIDENTITY (IDENTITY).  The nodes are
 *      mode 0600, so this works for root only; for anyone else the record
 *      keeps refused = EACCES and only what step 1 found.
 *   3. lsblk_attach_table (pure) with KERN_SYSTEM_GET_BLOCK (anyone may):
 *      fills the records whose refused is EACCES with geometry, parent
 *      registration, transport, and any cached identity (older kernels
 *      that return ENOTTY leave those records as step 2 left them).  The
 *      same table gives, through lsblk_attach_hardware (pure), the names of
 *      the hardware and the partition table's kind of every record.
 *   4. lsblk_attach_transport (pure) with hw.diskstats (anyone may): TRAN,
 *      and RM and RO of the whole disks step 2 could not read.
 *   5. lsblk_link (pure): each record's parent.
 *   6. lsblk_attach_mounts (pure) with KERN_SYSTEM_GET_MOUNTS (anyone may):
 *      MOUNTPOINTS.
 *   7. lsblk_attach_usage (system): statvfs of each mounted record's first
 *      mount point (FS_USAGE), when a chosen column shows it.
 *
 * lsblk_order then gives the order and depth in which the records are shown.
 *
 * Conventions: a function that can fail returns 0 or an errno value
 * (EINVAL for an argument out of range, ENOMEM when memory runs out).
 * Strings in a record are always terminated.  The list owns its records;
 * lsblk_list_free frees them.
 */

#ifndef USERLAND_BASE_LSBLK_COLLECT_H
#define USERLAND_BASE_LSBLK_COLLECT_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include <uapi/blkid.h>
#include <uapi/block.h>
#include <uapi/mountinfo.h>
#include <uapi/sysctl.h>
#include <uapi/system.h>

/* The size of a device's name, NUL included (the kernel's limit). */
#define LSBLK_NAME_MAX		KERN_BLOCK_NAME_MAX

/* The most mount points one record keeps; more are left out. */
#define LSBLK_MOUNTPOINT_MAX	4U

/* The size of a mount point's path, NUL included (the kernel's limit). */
#define LSBLK_PATH_MAX		KERN_MOUNT_INFO_PATH_MAX

/* The size of the transport's name, NUL included ("nvme", "usb", "ata"). */
#define LSBLK_TRANSPORT_MAX	8U

/*
 * The field groups of a record (lsblk_device's known).
 *
 * NODE: name, rdev (step 1).  GEOMETRY: type, registration,
 * parent_registration, read_only, removable, sector_size, sector_count,
 * start (step 2).  IDENTITY: identity (step 2).  TRANSPORT: transport
 * (step 4).  FLAGS: read_only and removable, when GEOMETRY is not known but
 * hw.diskstats gave them (step 4).  MOUNTS: mountpoint_count and
 * mountpoints (step 6; set even when there are none, so that an empty
 * MOUNTPOINTS means "not mounted").  FS_USAGE: fs_size, fs_avail, fs_used
 * (step 7).  HARDWARE: vendor, model, serial, table (step 3).
 */
#define LSBLK_KNOWN_NODE	0x0001U
#define LSBLK_KNOWN_GEOMETRY	0x0002U
#define LSBLK_KNOWN_IDENTITY	0x0004U
#define LSBLK_KNOWN_TRANSPORT	0x0008U
#define LSBLK_KNOWN_FLAGS	0x0010U
#define LSBLK_KNOWN_MOUNTS	0x0020U
#define LSBLK_KNOWN_FS_USAGE	0x0040U
#define LSBLK_KNOWN_HARDWARE	0x0080U

/* What a device is (lsblk_device's type), shown as TYPE. */
#define LSBLK_TYPE_UNKNOWN	0U
#define LSBLK_TYPE_DISK		1U	/* "disk": a whole disk */
#define LSBLK_TYPE_PART		2U	/* "part": a partition (KERN_BLOCK_PARTITION) */
#define LSBLK_TYPE_LOOP		3U	/* "loop": a disk backed by a file (KERN_BLOCK_FILE_BACKED) */

/*
 * The steps lsblk_collect runs besides the ones it always runs
 * (lsblk_collect's wanted).  IDENTITY asks BLKGETIDENTITY in step 2;
 * FS_USAGE runs step 7; HARDWARE reads the block table in step 3 even when
 * no node was refused.  The command sets them only when a chosen column
 * shows what they give.
 */
#define LSBLK_WANT_IDENTITY	0x1U
#define LSBLK_WANT_FS_USAGE	0x2U
#define LSBLK_WANT_HARDWARE	0x4U

/* The parent index of a record that has no parent (lsblk_device's parent). */
#define LSBLK_NO_PARENT		((size_t)-1)

/*
 * One block device: a node of /dev that is a block device.
 *
 * Written by the steps of lsblk_collect, read by the output.  Every field
 * is zero (or empty) until a step fills it.
 *
 * name: the node's name under /dev ("nvme0n1p2").  rdev: the node's device
 * number (st_rdev); MAJ:MIN is major(rdev):minor(rdev).  refused: the error
 * that kept step 2 from the node (EACCES for anyone but root), 0 when it
 * answered.  type: LSBLK_TYPE_*.  registration, parent_registration: the
 * kernel's numbers of the device and of its whole disk (kern_block_info's
 * device and parent_device; parent_registration is 0 for a whole disk).
 * read_only, removable: 1 or 0.  sector_size: bytes per logical sector.
 * sector_count: the device's size in sectors.  start: a partition's first
 * sector on its whole disk (kern_block_info's parent_offset), 0 otherwise.
 * parent: the index in the list of the record's whole disk, or
 * LSBLK_NO_PARENT (step 5).  parent_name: that record's name, "" when none
 * (PKNAME).  transport: TRAN ("nvme", "usb", "ata", "mmc", "scsi"; "" when
 * hw.diskstats names another kind).  identity: what BLKGETIDENTITY gave
 * (FSTYPE, UUID, LABEL, PARTUUID, PARTLABEL; each meaningful only when its
 * KERN_BLKID_* bit is set in identity.flags).  vendor, model, serial: the
 * names of a whole disk's hardware, "" when the kernel knows none and for a
 * partition.  table: the kind of partition table ("gpt", "dos"), "" for
 * none; a partition has its disk's.  mountpoints: the first
 * mountpoint_count paths the device is mounted on, in the order of the
 * mount table.  fs_size, fs_avail, fs_used: bytes of the file system of the
 * first mount point (f_blocks, f_bavail, f_blocks - f_bfree, each times
 * f_frsize).
 */
struct lsblk_device {
	unsigned int known;
	char name[LSBLK_NAME_MAX];
	dev_t rdev;
	int refused;
	unsigned int type;
	uint32_t registration;
	uint32_t parent_registration;
	int read_only;
	int removable;
	uint32_t sector_size;
	uint64_t sector_count;
	uint64_t start;
	size_t parent;
	char parent_name[LSBLK_NAME_MAX];
	char transport[LSBLK_TRANSPORT_MAX];
	struct block_identity identity;
	char vendor[KERN_SYSTEM_BLOCK_VENDOR_MAX];
	char model[KERN_SYSTEM_BLOCK_MODEL_MAX];
	char serial[KERN_SYSTEM_BLOCK_SERIAL_MAX];
	char table[KERN_SYSTEM_BLOCK_TABLE_MAX];
	unsigned int mountpoint_count;
	char mountpoints[LSBLK_MOUNTPOINT_MAX][LSBLK_PATH_MAX];
	uint64_t fs_size;
	uint64_t fs_avail;
	uint64_t fs_used;
};

/*
 * The records lsblk knows, in the order step 1 found them.
 *
 * devices: an array of capacity records, count of them used; allocated
 * and grown with malloc and realloc by the functions here, freed with free
 * by lsblk_list_free (so a test may build a list of its own with malloc).
 * A list initialized to all zeros is empty and valid.
 */
struct lsblk_list {
	struct lsblk_device *devices;
	size_t count;
	size_t capacity;
};

/*
 * Runs every step on an empty list: scans /dev, queries each node, reads
 * hw.diskstats and the mount table, links the records and, when asked,
 * reads the file systems' usage.
 *
 * list: an empty list (all zeros).  wanted: LSBLK_WANT_* or-ed.
 *
 * A step that cannot read its source (hw.diskstats or the mount table
 * refused, or of another version) is skipped and its groups stay unknown;
 * a node that cannot be opened keeps its refused error.  Neither is an
 * error of the whole.
 *
 * Returns 0; or the error of opening /dev (step 1); or ENOMEM (the list is
 * then freed); or EINVAL for a NULL list or a list that is not empty.
 */
int lsblk_collect(struct lsblk_list *list, unsigned int wanted);

/*
 * Adds a record for every block device node of a directory (step 1).
 *
 * directory: "/dev" for lsblk; a test may give another directory.  The
 * entries whose stat says S_ISBLK are kept, with name (cut to
 * LSBLK_NAME_MAX - 1 bytes; a longer name is skipped since no node can be
 * opened by it) and rdev; known gets NODE.  Other entries are skipped, as
 * are "." and "..".
 *
 * Returns 0; or the error of opendir or readdir; or ENOMEM; or EINVAL for a
 * NULL list or directory.  Records added before an error stay in the list.
 */
int lsblk_scan_directory(struct lsblk_list *list, const char *directory);

/*
 * Asks a node of a record what the kernel knows of its device (step 2).
 *
 * path: the node's path ("/dev/" and the record's name).  Opens it
 * read-only, asks BLKGETINFO with kern_block_info's version and size set,
 * and fills type (LOOP when KERN_BLOCK_FILE_BACKED, else PART when
 * KERN_BLOCK_PARTITION, else DISK), registration, parent_registration,
 * read_only, removable, sector_size, sector_count and start; known gets
 * GEOMETRY.  With LSBLK_WANT_IDENTITY in wanted, it then asks
 * BLKGETIDENTITY; known gets IDENTITY when that answers.
 *
 * Returns 0 and sets refused to 0 when BLKGETINFO answered (a failed
 * BLKGETIDENTITY is not an error); or sets refused to the error of the
 * open or of BLKGETINFO and returns 0 too, since a refused node is an
 * ordinary state for anyone but root; or EINVAL for a NULL device or path.
 */
int lsblk_query_node(struct lsblk_device *device, const char *path, unsigned int wanted);

/*
 * Fills records whose step 2 was refused with EACCES from the kernel's
 * block table (step 3).
 *
 * entries: count entries of KERN_SYSTEM_GET_BLOCK (count 0 allowed, entries
 * may be NULL then).  A record with refused == EACCES whose name matches an
 * entry's info.name gets GEOMETRY (type, registration, parent_registration,
 * read_only, removable, sector_size, sector_count, start), transport and
 * TRANSPORT when entry->transport is nonzero, cached identity and IDENTITY
 * when wanted has LSBLK_WANT_IDENTITY and entry->identity_known is nonzero,
 * and refused cleared to 0.
 *
 * Returns 0, or EINVAL for a NULL list or NULL entries with a nonzero
 * count.
 */
int lsblk_attach_table(struct lsblk_list *list, const struct system_block_info *entries, size_t count, unsigned int wanted);

/*
 * Gives each record the names of its hardware and its partition table's kind
 * from the kernel's block table (step 3).
 *
 * entries: count entries of KERN_SYSTEM_GET_BLOCK (count 0 allowed, entries
 * may be NULL then).  Every record whose name matches an entry's info.name,
 * whatever step 2 answered, gets vendor, model, serial and table, each
 * terminated, and HARDWARE.  An entry without a name matches nothing.
 *
 * Returns 0, or EINVAL for a NULL list or NULL entries with a nonzero
 * count.
 */
int lsblk_attach_hardware(struct lsblk_list *list, const struct system_block_info *entries, size_t count);

/*
 * Gives the transport name lsblk shows for a hw.diskstats kind.
 *
 * DISK_STATS_KIND_NVME gives "nvme", USB and UAS "usb", IDE "ata", SDMMC
 * "mmc", SCSI "scsi"; OTHER and any unknown kind give "".  The string is
 * constant.
 */
const char *lsblk_transport_name(uint32_t kind);

/*
 * Attaches what hw.diskstats tells of the whole disks (step 4).
 *
 * entries: count entries of hw.diskstats (count 0 allowed, entries may be
 * NULL then).  A record whose name equals an entry's name (compared up to
 * the entry's terminating NUL or its 32 bytes) gets transport and
 * TRANSPORT; when it lacks GEOMETRY, it also gets read_only and removable
 * from the entry's flags, type DISK, and FLAGS.  Then a record that matched
 * no entry by name and is a partition of such a disk gets the same
 * transport: its parent_registration equals the disk record's
 * registration, both having GEOMETRY; or, lacking GEOMETRY, its name is
 * the disk's name followed by digits, or by "p" and digits (the longest
 * such disk name when several fit).  An entry whose name matches no record
 * is ignored.
 *
 * Returns 0, or EINVAL for a NULL list or NULL entries with a nonzero
 * count.
 */
int lsblk_attach_transport(struct lsblk_list *list, const struct disk_stats_entry *entries, size_t count);

/*
 * Links each record to its whole disk (step 5).
 *
 * A record with GEOMETRY and a nonzero parent_registration gets as parent
 * the record with GEOMETRY whose registration equals it.  A record without
 * GEOMETRY whose type is not DISK gets as parent the record of type DISK
 * (known from GEOMETRY or FLAGS) whose name is the longest such that the
 * record's name is that name followed by digits, or by "p" and digits;
 * such a record also gets type PART.  Any other record gets
 * LSBLK_NO_PARENT and keeps its type.  parent_name is set from the parent
 * ("" without one).  A record is never its own parent.  Running it again
 * gives the same result.
 *
 * Returns 0, or EINVAL for a NULL list.
 */
int lsblk_link(struct lsblk_list *list);

/*
 * Attaches the mount points of the mount table (step 6).
 *
 * mounts: count entries of KERN_SYSTEM_GET_MOUNTS (count 0 allowed, mounts
 * may be NULL then).  An entry with KERN_MOUNT_INFO_BIND in kind is
 * skipped.  Any other entry belongs to the record whose registration equals
 * the entry's device, when the entry's device is not 0 and the record has
 * GEOMETRY; else to the record whose name equals the entry's source.  Its
 * target is added to that record's mountpoints, up to
 * LSBLK_MOUNTPOINT_MAX.  Every record gets MOUNTS.
 *
 * Returns 0, or EINVAL for a NULL list or NULL mounts with a nonzero
 * count.
 */
int lsblk_attach_mounts(struct lsblk_list *list, const struct kern_mount_info *mounts, size_t count);

/*
 * Reads the usage of the file system of each mounted record (step 7).
 *
 * For each record with at least one mount point, statvfs on the first;
 * when it answers, fs_size, fs_avail and fs_used are set and known gets
 * FS_USAGE.  A refused statvfs leaves the record as it was.
 *
 * Returns 0, or EINVAL for a NULL list.
 */
int lsblk_attach_usage(struct lsblk_list *list);

/*
 * Compares two device names in the order lsblk shows them: byte by byte,
 * except that runs of digits compare as numbers ("sda" < "sdb", "nvme0n1"
 * < "nvme1n1", "nvme0n1p2" < "nvme0n1p10").  Two runs compare without
 * converting them (so a run of any length works): leading zeros aside, the
 * longer run is the larger, and runs of the same length compare byte by
 * byte.  Equal numbers with a different count of leading zeros compare the
 * run with fewer zeros first ("a1" < "a01"), and the comparison goes on
 * after the runs only when they are equal in both ways.
 *
 * Returns a negative value, 0 or a positive value as a is before, the same
 * as, or after b.
 */
int lsblk_name_compare(const char *a, const char *b);

/*
 * Gives the order in which the records are shown, as a tree.
 *
 * The records without a parent come first in lsblk_name_compare's order,
 * each followed at once by its children: in the order of start when both
 * have GEOMETRY, else in lsblk_name_compare's order.  order receives the
 * indexes of every record, depth the depth of each in the same place (0
 * for a record without a parent, 1 for a child); both are arrays of at
 * least list->count elements.  A child whose parent is not in the list is
 * shown at depth 0 among the parentless records.
 *
 * Returns 0, or EINVAL for a NULL list, order or depth (order and depth
 * may be NULL when the list is empty).
 */
int lsblk_order(const struct lsblk_list *list, size_t *order, unsigned int *depth);

/*
 * Frees the records of a list and leaves it empty.  NULL is accepted.
 */
void lsblk_list_free(struct lsblk_list *list);

#endif
