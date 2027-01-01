/* -*- mode: c; c-file-style: "bsd"; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The device filesystem.
 *
 * /dev is synthesized from the character device registry, the disk
 * registry, and the pseudo-terminal table.  Character device inodes are
 * ephemeral and own a reference on the device generation they name, so a
 * re-registered device gets a fresh inode.  The fixed shm, pts, input
 * and backlight directories are recreated whenever they are evicted.  Block
 * device files do sector-granular I/O through a bounce buffer under a
 * backing mutation guard.
 */

#include "kern/devfs.h"
#include "kern/devfs-attr.h"
#include "kern/backing-claim.h"
#include "kern/block-identity.h"
#include "kern/boot.h"
#include "kern/buf.h"
#include "kern/buf-direct.h"
#include "kern/cdev.h"
#include "kern/filedesc.h"
#include "kern/disk.h"
#include "kern/file.h"
#include "kern/inode.h"
#include "kern/io-error.h"
#include "kern/klog.h"
#include "kern/kmem.h"
#include "kern/mount.h"
#include "kern/namei.h"
#include "kern/tty.h"
#include "kern/uaccess.h"
#include "kern/partition.h"
#include "kern/cred.h"
#include "kern/pipe.h"
#include "kern/process.h"
#include "kern/thread.h"
#include "kern/signal.h"
#include "kern/vmspace.h"
#include "kern/vm-reclaim.h"
#include "kern/page.h"
#include <kern/kcrt.h>

#include <uapi/block.h>
#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/gpu.h>
#include <uapi/thermal.h>
#include <limits.h>
#include <stdint.h>
#include <uapi/statvfs.h>

#define DEVFS_BLOCK_INO_BASE 0x100000000ULL
#define DEVFS_NAME_MAX 32U
#define DEVFS_SHM_INO 2U
#define DEVFS_PTS_INO 3U
#define DEVFS_INPUT_INO 4U
#define DEVFS_FD_INO 5U
#define DEVFS_BACKLIGHT_INO 6U
#define DEVFS_PTS_INO_BASE 0x200000000ULL
#define DEVFS_CHAR_INO_BASE 0x300000000ULL
#define DEVFS_FD_INO_BASE 0x400000000ULL
/* The three standard descriptors, named in the root. */
#define DEVFS_STD_INO_BASE 0x500000000ULL
/*
 * The most bytes of whole sectors one raw block transfer hands the disk at
 * once (BUG-304).  It keeps the sector count within 32 bits and bounds how
 * much a failed run leaves unreported.
 */
#define DEVFS_BLOCK_IO_RUN_BYTES (1024U * 1024U)
#define DEVFS_HIGH __attribute__((section(".hightext")))
#ifdef KERN_STORAGE_HOST_TEST
#undef DEVFS_HIGH
#define DEVFS_HIGH
#endif

typedef char devfs_ino_must_be_64_bit[(sizeof(ino_t) >= 8) ? 1 : -1];
#if !defined(KERN_DEVFS_HOST_TEST)
typedef char devfs_dev_must_fit_32_bit[(sizeof(dev_t) <= 4) ? 1 : -1];
#endif

enum devfs_block_io_direction {
	DEVFS_BLOCK_IO_READ,
	DEVFS_BLOCK_IO_WRITE
};

/* One copied namespace entry; its generation is revalidated at readdir. */
struct devfs_dir_entry {
	char name[DEVFS_NAME_MAX];
	ino_t ino;
	enum inode_type type;
	uint64_t generation;
	int character;
};

/* An open directory owns this allocated snapshot until its final close. */
struct devfs_dir_state {
	unsigned count;
	struct devfs_dir_entry *entries;
};

struct devfs_block_io_range {
	uint64_t device_bytes;
	uint64_t position;
	size_t length;
};

static DEVFS_HIGH int component_equal(const struct componentname *component, const char *text);
static DEVFS_HIGH int component_copy(const struct componentname *component, char *name, size_t capacity);
static DEVFS_HIGH int event_name(const char *name);
static DEVFS_HIGH int hidraw_name(const char *name);
static DEVFS_HIGH int bridge_name(const char *name);
static DEVFS_HIGH int smartcard_name(const char *name);
static DEVFS_HIGH int bluetooth_name(const char *name);
static DEVFS_HIGH int serial_port_name(const char *name);
static DEVFS_HIGH int camera_name(const char *name);
static DEVFS_HIGH int security_name(const char *name);
static DEVFS_HIGH int gpu_name(const char *name);
static DEVFS_HIGH int backlight_name(const char *name);
static DEVFS_HIGH ino_t cdev_directory(const char *name);
static DEVFS_HIGH mode_t event_mode(void);
static DEVFS_HIGH int devfs_cdev_inode(struct inode *directory, struct cdev *device, struct inode **result);
static DEVFS_HIGH void devfs_cdev_attributes_apply(struct inode *inode);
static DEVFS_HIGH int devfs_cdev_setattr(struct inode *inode, const struct stat *attributes, unsigned mask);
static DEVFS_HIGH int devfs_fixed_inode(struct inode *directory, ino_t number, struct inode **result);
static DEVFS_HIGH int devfs_lookup(struct inode *directory, const struct componentname *component, struct inode **result);
static DEVFS_HIGH int devfs_getattr(struct inode *inode, struct stat *status);
static DEVFS_HIGH int dir_name_exists(const struct devfs_dir_state *state, const char *name);
static DEVFS_HIGH void devfs_directory_add_cdevs(struct devfs_dir_state *state, ino_t directory, struct cdev **snapshot, unsigned count);
static void devfs_cdev_snapshot_release(struct cdev **snapshot, unsigned count);
static DEVFS_HIGH int devfs_dir_entry_live(const struct devfs_dir_entry *entry);
static DEVFS_HIGH int devfs_dir_open(struct file *file);
static DEVFS_HIGH int devfs_dir_close(struct file *file);
static DEVFS_HIGH int devfs_readdir(struct file *file, struct dirent *entry, int *eof);
static DEVFS_HIGH int block_open(struct file *file);
static DEVFS_HIGH int block_close(struct file *file);
static DEVFS_HIGH void block_discard_gone(struct disk *disk);
static DEVFS_HIGH ssize_t block_pread(struct file *file, void *buffer, size_t length, off_t offset);
static DEVFS_HIGH ssize_t block_read(struct file *file, void *buffer, size_t length);
static DEVFS_HIGH ssize_t block_pwrite(struct file *file, const void *buffer, size_t length, off_t offset);
static DEVFS_HIGH ssize_t block_write(struct file *file, const void *buffer, size_t length);
static DEVFS_HIGH int block_fsync(struct file *file);
static DEVFS_HIGH ssize_t block_pdirect(struct file *file, int write, const struct uaccess_pin *pin, size_t pin_offset, size_t length, off_t offset);
static DEVFS_HIGH int block_ioctl(struct file *file, unsigned long request, uintptr_t argument);
static DEVFS_HIGH int devfs_mount_impl(struct mount *mountp);
static DEVFS_HIGH int devfs_statvfs(struct mount *mountp, struct statvfs *result);
static void devfs_cdev_release(void *data);
static void devfs_release_inode(struct inode *inode);
static DEVFS_HIGH int devfs_descriptor_held(uint64_t descriptor, enum inode_type *type);

static const struct file_ops devfs_block_ops = {
	.open = block_open,
	.close = block_close,
	.read = block_read,
	.write = block_write,
	.pread = block_pread,
	.pwrite = block_pwrite,
	.ioctl = block_ioctl,
	.fsync = block_fsync,
	.pdirect = block_pdirect,
};

/*
 * Changes the ownership or the mode of a character device or a pseudo
 * terminal.
 *
 * These are the metadata changes devfs accepts: handing a terminal to
 * whoever has just logged in is what a login server does, and turning off
 * a terminal's group write bit is what mesg does.  A pseudo terminal keeps
 * them in the terminal table, a character device in the records of devfs-attr.c.
 * Block devices and the directories are what the kernel says they are.
 */
static DEVFS_HIGH int
devfs_setattr(
	struct inode *inode,
	const struct stat *attributes,
	unsigned mask)
{
	uid_t uid;
	gid_t gid;
	mode_t mode;
	uint64_t index;
	int error;

	/* A character device keeps its changes in devfs. */
	if (inode != NULL && attributes != NULL &&
	    inode->i_fop == &cdev_file_ops) {
		error = devfs_cdev_setattr(inode, attributes, mask);
		if (error != 0)
			return error;

		/* Succeeded: later nodes of the device start from the change. */
		return 0;
	}

	/* Refuses anything that is not a terminal under /dev/pts. */
	if (inode == NULL || attributes == NULL ||
	    inode->i_ino < DEVFS_PTS_INO_BASE ||
	    inode->i_ino >= DEVFS_PTS_INO_BASE + UINT32_MAX)
		return EOPNOTSUPP;

	/* Refuses a change to anything but the ownership and the mode. */
	if ((mask & ~(unsigned)(INODE_ATTR_MODE | INODE_ATTR_UID |
	    INODE_ATTR_GID)) != 0)
		return EOPNOTSUPP;
	index = inode->i_ino - DEVFS_PTS_INO_BASE;
	uid = (uid_t)attributes->st_uid;
	gid = (gid_t)attributes->st_gid;
	mode = (mode_t)attributes->st_mode;
	error = tty_pty_attr_set((unsigned)index,
	    (mask & INODE_ATTR_UID) != 0 ? &uid : NULL,
	    (mask & INODE_ATTR_GID) != 0 ? &gid : NULL,
	    (mask & INODE_ATTR_MODE) != 0 ? &mode : NULL);

	/* Reports the outcome of the change. */
	if (error != 0)
		return error;

	/* Keeps the cached node in step with what was just recorded. */
	if ((mask & INODE_ATTR_UID) != 0)
		inode->i_uid = uid;
	if ((mask & INODE_ATTR_GID) != 0)
		inode->i_gid = gid;
	if ((mask & INODE_ATTR_MODE) != 0)
		inode->i_mode = S_IFCHR | (mode & 07777U);
	return 0;
}

static const struct inode_ops devfs_inode_ops = {
	.lookup = devfs_lookup,
	.getattr = devfs_getattr,
	.setattr = devfs_setattr,
};

static const struct file_ops devfs_directory_ops = {
	.open = devfs_dir_open,
	.close = devfs_dir_close,
	.readdir = devfs_readdir,
};

const struct filesystem_type devfs_type = {
	.fs_name = "devfs",
	.fs_flags = FILESYSTEM_NODEV,
	.mount = devfs_mount_impl,
	.statvfs = devfs_statvfs,
};

/* Clamps one byte range to the device and reports the transfer it permits. */
static inline int
devfs_block_io_range_prepare(
	uint64_t block_count,
	uint32_t block_size,
	int64_t offset,
	size_t requested,
	enum devfs_block_io_direction direction,
	struct devfs_block_io_range *range)
{
	uint64_t device_bytes, position, available;

	/* Rejects a malformed request or an unknown direction. */
	if (range == NULL || block_count == 0U || block_size == 0U ||
	    offset < 0 || (direction != DEVFS_BLOCK_IO_READ &&
	    direction != DEVFS_BLOCK_IO_WRITE))
		return EINVAL;

	/* Measures the device and the request without overflowing. */
	if (block_count > UINT64_MAX / block_size)
		return EOVERFLOW;
	device_bytes = block_count * block_size;
	position = (uint64_t)offset;
	if (requested != 0U && (uint64_t)requested > UINT64_MAX - position)
		return EOVERFLOW;

	/* Describes the whole request before any clamping. */
	range->device_bytes = device_bytes;
	range->position = position;
	range->length = requested;
	if (requested == 0U)
		return 0;

	/* A read past the end is empty; a write past the end has no room. */
	if (position >= device_bytes) {
		range->length = 0U;
		return direction == DEVFS_BLOCK_IO_READ ? 0 : ENOSPC;
	}

	/* Shortens a read that runs off the end, and refuses such a write. */
	available = device_bytes - position;
	if ((uint64_t)requested > available) {
		if (direction == DEVFS_BLOCK_IO_WRITE)
			return ENOSPC;
		range->length = (size_t)available;
	}

	/* Reports the permitted transfer. */
	return 0;
}

/* Splits the next block-aligned piece out of a remaining byte range. */
static inline int
devfs_block_io_piece(
	uint64_t position,
	size_t remaining,
	uint32_t block_size,
	uint64_t *block,
	size_t *within,
	size_t *count)
{
	size_t offset, amount;

	/* Rejects a malformed request. */
	if (remaining == 0U || block_size == 0U || block == NULL ||
	    within == NULL || count == NULL)
		return EINVAL;

	/* Takes the part of the containing block that the range still needs. */
	offset = (size_t)(position % block_size);
	amount = (size_t)block_size - offset;
	if (amount > remaining)
		amount = remaining;
	*block = position / block_size;
	*within = offset;
	*count = amount;
	return 0;
}

/*
 * Counts the whole sectors at an aligned position that one transfer can move.
 *
 * Zero means the position is inside a sector or less than a sector remains,
 * so the piece goes through the sector bounce instead.
 */
static inline uint32_t
devfs_block_io_run(
	uint64_t position,
	size_t remaining,
	uint32_t block_size)
{
	size_t bytes;

	/* A position inside a sector starts with a partial piece. */
	if (block_size == 0U || position % block_size != 0U)
		return 0U;

	/* Takes the whole sectors left, up to the bound of one run. */
	bytes = remaining;
	if (bytes > DEVFS_BLOCK_IO_RUN_BYTES)
		bytes = DEVFS_BLOCK_IO_RUN_BYTES;

	/* Reports the sectors; zero when less than one remains. */
	return (uint32_t)(bytes / block_size);
}

/* Tests whether a path component equals a literal name. */
static DEVFS_HIGH int
component_equal(
	const struct componentname *component,
	const char *text)
{
	size_t length;

	/* The lengths and the bytes must agree. */
	length = kern_strlen(text);
	if (component->cn_namelen != length)
		return 0;
	if (kern_memcmp(component->cn_nameptr, text, length) != 0)
		return 0;

	/* Reports a matching component. */
	return 1;
}

/* Copies one bounded path component into a terminated device name. */
static DEVFS_HIGH int
component_copy(
	const struct componentname *component,
	char *name,
	size_t capacity)
{
	/* An empty or overlong component names no device. */
	if (component->cn_namelen == 0 ||
	    component->cn_namelen >= capacity)
		return ENOENT;

	/* Copies and terminates the name. */
	kern_memcpy(name, component->cn_nameptr, component->cn_namelen);
	name[component->cn_namelen] = '\0';

	/* Reports the copied name. */
	return 0;
}

/* Identifies names owned by the /dev/input event namespace. */
static DEVFS_HIGH int
event_name(
	const char *name)
{
	/* Event nodes are named event<n>. */
	if (kern_strncmp(name, "event", 5) != 0)
		return 0;
	return 1;
}

/* Identifies the raw HID devices, which live in /dev/input beside the event devices. */
static DEVFS_HIGH int
hidraw_name(
	const char *name)
{
	int comparison;

	/* Raw HID nodes are named hidraw<n>, as on Linux. */
	comparison = kern_strncmp(name, "hidraw", 6);
	if (comparison != 0)
		return 0;

	/* Succeeded: the name is a raw HID device's. */
	return 1;
}

/*
 * Identifies the input bridge, /dev/input/bridge: the node
 * the Bluetooth daemon makes its HID devices on, beside the devices it
 * makes.
 */
static DEVFS_HIGH int
bridge_name(
	const char *name)
{
	int comparison;

	/* The one node named bridge. */
	comparison = kern_strcmp(name, "bridge");
	if (comparison != 0)
		return 0;

	/* Succeeded: the name is the bridge's. */
	return 1;
}

/* Identifies the smart card readers' slots, /dev/smartcard<n>. */
static DEVFS_HIGH int
smartcard_name(
	const char *name)
{
	int comparison;

	/* Smart card nodes are named smartcard<n>. */
	comparison = kern_strncmp(name, "smartcard", 9);
	if (comparison != 0)
		return 0;

	/* Succeeded: the name is a smart card slot's. */
	return 1;
}

/* Identifies the Bluetooth controllers' HCI nodes, /dev/bluetooth<n>. */
static DEVFS_HIGH int
bluetooth_name(
	const char *name)
{
	int comparison;

	/* Bluetooth nodes are named bluetooth<n>. */
	comparison = kern_strncmp(name, "bluetooth", 9);
	if (comparison != 0)
		return 0;

	/* The number follows at once. */
	if (name[9] < '0' || name[9] > '9')
		return 0;

	/* Succeeded: the name is a Bluetooth controller's. */
	return 1;
}

/* Identifies the serial ports' nodes, /dev/ttyU<n>. */
static DEVFS_HIGH int
serial_port_name(
	const char *name)
{
	size_t stem;
	size_t i;
	int comparison;

	/* Serial port nodes are named ttyU<n>. */
	stem = sizeof(TTY_PORT_NAME) - 1U;
	comparison = kern_strncmp(name, TTY_PORT_NAME, stem);
	if (comparison != 0)
		return 0;

	/* At least one digit follows. */
	if (name[stem] == '\0')
		return 0;

	/* Nothing but digits follows. */
	for (i = stem; name[i] != '\0'; i++) {
		if (name[i] < '0' || name[i] > '9')
			return 0;
	}

	/* Succeeded: the name is a serial port's. */
	return 1;
}

/* Identifies the cameras' nodes, /dev/cam<n>. */
static DEVFS_HIGH int
camera_name(
	const char *name)
{
	int comparison;

	/* Camera nodes are named cam<n>. */
	comparison = kern_strncmp(name, "cam", 3);
	if (comparison != 0)
		return 0;

	/* The number follows at once. */
	if (name[3] < '0' || name[3] > '9')
		return 0;

	/* Succeeded: the name is a camera's. */
	return 1;
}

/* Identifies the security chips' nodes, /dev/security<n>. */
static DEVFS_HIGH int
security_name(
	const char *name)
{
	int comparison;

	/* Security chip nodes are named security<n>. */
	comparison = kern_strncmp(name, "security", 8);
	if (comparison != 0)
		return 0;

	/* The number follows at once. */
	if (name[8] < '0' || name[8] > '9')
		return 0;

	/* Succeeded: the name is a security chip's. */
	return 1;
}

/* Identifies the GPU framework's nodes, /dev/gpu<n>. */
static DEVFS_HIGH int
gpu_name(
	const char *name)
{
	int comparison;

	/* GPU nodes are named gpu<n>. */
	comparison = kern_strncmp(name, "gpu", 3);
	if (comparison != 0)
		return 0;

	/* The number follows at once. */
	if (name[3] < '0' || name[3] > '9')
		return 0;

	/* Succeeded: the name is a GPU's. */
	return 1;
}

/* Identifies names owned by the /dev/backlight namespace. */
static DEVFS_HIGH int
backlight_name(
	const char *name)
{
	int comparison;

	/* Backlight nodes are named backlight<n>, as on FreeBSD. */
	comparison = kern_strncmp(name, "backlight", 9);
	if (comparison != 0)
		return 0;

	/* Succeeded: the name is a backlight's. */
	return 1;
}

/* Reports the directory a character device's name lives in: the root (1) or a fixed one. */
static DEVFS_HIGH ino_t
cdev_directory(
	const char *name)
{
	int input;
	int raw;
	int bridge;
	int backlight;

	/* The event devices, the raw HID devices and the input bridge live in /dev/input. */
	input = event_name(name);
	if (input)
		return DEVFS_INPUT_INO;
	raw = hidraw_name(name);
	if (raw)
		return DEVFS_INPUT_INO;
	bridge = bridge_name(name);
	if (bridge)
		return DEVFS_INPUT_INO;

	/* The backlight devices live in /dev/backlight. */
	backlight = backlight_name(name);
	if (backlight)
		return DEVFS_BACKLIGHT_INO;

	/* Every other device is in the root. */
	return 1;
}

/*
 * Chooses the mode of an input event node from the login= boot parameter,
 * the same word sessiond decides the graphical login by: login=graphical
 * makes the node root's alone from the start, before any program runs, and
 * login=console and no parameter leave it readable by wheel.
 */
static DEVFS_HIGH mode_t
event_mode(
	void)
{
	const struct kern_boot_parameters *parameters;
	const char *login;
	int comparison;

	/* The boot's login= word, none when the boot gave none. */
	parameters = kern_boot_parameters_current();
	login = kern_boot_parameters_value(parameters, KERN_BOOT_PARAMETER_LOGIN);
	if (login == NULL)
		return 0640U;

	/* Only the graphical login closes the nodes to wheel. */
	comparison = kern_strcmp(login, "graphical");
	if (comparison != 0)
		return 0640U;

	/* Succeeded: the nodes are root's alone. */
	return 0600U;
}

/* Creates one ephemeral inode which owns a cdev-generation reference. */
static DEVFS_HIGH int
devfs_cdev_inode(
	struct inode *directory,
	struct cdev *device,
	struct inode **result)
{
	struct inode *inode;
	uint64_t number;
	int error;
	mode_t mode;
	gid_t group;
	int backlight;
	int raw;
	int smartcard;
	int bluetooth;
	int bridge;
	int camera;
	int security;
	int serial;
	int gpu;
	int thermal;
	int thermal_match;
	int thermal_inject_match;

	/* Creates a generation-unique inode and gives it one cdev reference. */
	number = cdev_generation(device);
	if (number > UINT64_MAX - DEVFS_CHAR_INO_BASE)
		return EOVERFLOW;
	error = inode_alloc(directory->i_mount, &inode);
	if (error != 0)
		return error;

	/*
	 * Input event nodes are root's alone on a machine that boots into the
	 * graphical login, where sessiond opens them for the compositor that
	 * holds the seat, and wheel may read them otherwise (event_mode); a
	 * backlight is read by anyone and changed by its owner (the seat's
	 * user, given by sessiond).
	 * A security key's raw HID node and a smart card slot are root's alone
	 * until sessiond gives them to the seat's user (whoever opens them
	 * can ask the key to sign).  A Bluetooth controller is root's
	 * alone: the daemon's privileged part opens it, and so is the node it
	 * makes its HID devices on (the input bridge).
	 * The Zynq's programmable logic is root's: whoever opens it rewrites
	 * the hardware.  A camera is root's until sessiond gives it
	 * to the seat's user: whoever opens it sees the room.  A security
	 * chip's node is root's: whoever holds it speaks to the chip.  The ACPI
	 * namespace node is root's: a write evaluates any AML method, and
	 * methods write the embedded controller and raise SMIs.  A test
	 * kernel's thermal injection node is root's: a made-up sensor can
	 * stop the machine.  The thermal node is read by anyone and opened
	 * for writing by root and the desktop group, whose members choose
	 * the machine's heat and power strategy.  A GPU is
	 * root's and the video group's until sessiond gives it to the seat's
	 * user: a member of that group starts a desktop from the text
	 * console.  A serial port is read and written by root and the dialer
	 * group: whoever opens it talks to whatever is on the cable.
	 */
	backlight = backlight_name(device->name);
	raw = hidraw_name(device->name);
	smartcard = smartcard_name(device->name);
	bluetooth = bluetooth_name(device->name);
	bridge = bridge_name(device->name);
	camera = camera_name(device->name);
	security = security_name(device->name);
	serial = serial_port_name(device->name);
	gpu = gpu_name(device->name);

	/* Recognizes the thermal node, which has its own mode and group, and the injection node. */
	thermal = 0;
	thermal_match = kern_strcmp(device->name, "thermal");
	if (thermal_match == 0)
		thermal = 1;
	thermal_inject_match = kern_strcmp(device->name, "thermal-inject");

	/* Chooses the mode of the node. */
	if (event_name(device->name))
		mode = event_mode();
	else if (backlight)
		mode = 0644U;
	else if (raw || smartcard || bluetooth || bridge || camera || security)
		mode = 0600U;
	else if (kern_strcmp(device->name, "input-inject") == 0)
		mode = 0600U;
	else if (thermal_inject_match == 0)
		mode = 0600U;
	else if (thermal)
		mode = KERN_THERMAL_NODE_MODE;
	else if (kern_strcmp(device->name, "fpga0") == 0)
		mode = 0600U;
	else if (kern_strcmp(device->name, "acpi") == 0)
		mode = 0600U;
	else if (gpu)
		mode = GPU_NODE_MODE;
	else if (serial)
		mode = TTY_PORT_NODE_MODE;
	else
		mode = 0666U;

	/*
	 * A GPU's group is the video group, the thermal node's the desktop
	 * group, a serial port's the dialer group; every other node's is
	 * wheel.
	 */
	group = 0;
	if (gpu)
		group = GPU_NODE_GROUP;
	else if (thermal)
		group = KERN_THERMAL_NODE_GROUP;
	else if (serial)
		group = TTY_PORT_NODE_GROUP;

	/* Describes the device; the inode starts dead until it is published. */
	cdev_ref(device);
	inode->i_type = INODE_CHAR;
	inode_set_number(inode, (ino_t)(DEVFS_CHAR_INO_BASE + number));
	inode->i_op = directory->i_op;
	inode->i_fop = &cdev_file_ops;
	inode->i_data = device;
	inode->i_special = device;
	inode->i_special_destroy = devfs_cdev_release;
	inode->i_linkcount = 1;
	inode->i_gid = group;
	inode->i_mode = S_IFCHR | mode;
	inode->i_rdev = device->rdev;
	inode->i_flags = INODE_DEAD;

	/* Starts from any ownership and mode chown or chmod gave the device. */
	devfs_cdev_attributes_apply(inode);

	/* Closes allocation/unpublish races before exposing the ephemeral inode. */
	if (!cdev_is_published(device)) {
		devfs_release_inode(inode);
		return ENOENT;
	}

	*result = inode;

	/* Reports the created inode. */
	return 0;
}

/* Gives a character device node the ownership and mode recorded for it. */
static DEVFS_HIGH void
devfs_cdev_attributes_apply(
	struct inode *inode)
{
	struct devfs_attr attr;
	int found;

	/* Looks up what chown and chmod set for the device, if anything. */
	found = devfs_attr_lookup(inode->i_rdev, &attr);
	if (!found)
		return;

	/* The node takes what chown and chmod set. */
	inode->i_uid = attr.uid;
	inode->i_gid = attr.gid;
	inode->i_mode = S_IFCHR | attr.mode;

	/* Succeeded: the node carries the recorded ownership and mode. */
	return;
}

/*
 * Records a change of ownership or mode of a character device.
 *
 * The record starts from the node's present attributes the first time the
 * device changes, so a chmod keeps the owner and a chown keeps the mode.
 * The node itself takes the change at once; other nodes of the device take
 * it when they are next looked up or described.
 */
static DEVFS_HIGH int
devfs_cdev_setattr(
	struct inode *inode,
	const struct stat *attributes,
	unsigned mask)
{
	struct devfs_attr initial;
	struct devfs_attr result;
	uid_t new_uid;
	gid_t new_gid;
	mode_t new_mode;
	const uid_t *uid;
	const gid_t *gid;
	const mode_t *mode;
	int error;

	/* Refuses a change to anything but the ownership and the mode. */
	if ((mask & ~(unsigned)(INODE_ATTR_MODE | INODE_ATTR_UID |
	    INODE_ATTR_GID)) != 0)
		return EOPNOTSUPP;

	/* Names the fields the caller asked to change. */
	uid = NULL;
	gid = NULL;
	mode = NULL;
	if ((mask & INODE_ATTR_UID) != 0) {
		new_uid = (uid_t)attributes->st_uid;
		uid = &new_uid;
	}
	if ((mask & INODE_ATTR_GID) != 0) {
		new_gid = (gid_t)attributes->st_gid;
		gid = &new_gid;
	}
	if ((mask & INODE_ATTR_MODE) != 0) {
		new_mode = (mode_t)attributes->st_mode;
		mode = &new_mode;
	}

	/* A device with no record starts from what the node shows now. */
	initial.uid = inode->i_uid;
	initial.gid = inode->i_gid;
	initial.mode = inode->i_mode;

	/* Records the requested fields for every later node of the device. */
	error = devfs_attr_update(inode->i_rdev, &initial, uid, gid, mode,
	    &result);
	if (error != 0)
		return error;

	/* Shows the recorded fields on this node. */
	inode->i_uid = result.uid;
	inode->i_gid = result.gid;
	inode->i_mode = S_IFCHR | result.mode;

	/* Succeeded: the device carries the new ownership and mode. */
	return 0;
}

/* Gets or recreates one evictable fixed devfs directory inode. */
static DEVFS_HIGH int
devfs_fixed_inode(
	struct inode *directory,
	ino_t number,
	struct inode **result)
{
	struct inode *inode;
	int error;

	/* Rejects a missing operand or a number that is not a fixed directory. */
	if (directory == NULL ||
	    result == NULL ||
	    (number != DEVFS_SHM_INO &&
	     number != DEVFS_PTS_INO &&
	     number != DEVFS_INPUT_INO &&
	     number != DEVFS_BACKLIGHT_INO &&
	     number != DEVFS_FD_INO))
		return EINVAL;

	/* The mount-local mutex permits allocation and victim reclaim to sleep. */
	mutex_lock(&directory->i_mount->m_lock);

	error = inode_get(directory->i_mount, number, &inode);
	if (error != 0) {
		/* Recreates an evicted directory with the root's operations. */
		error = inode_alloc(directory->i_mount, &inode);
		if (error != 0) {
			mutex_unlock(&directory->i_mount->m_lock);
			return error;
		}

		inode->i_type = INODE_DIR;
		inode_set_number(inode, number);
		inode->i_op = directory->i_op;
		inode->i_fop = directory->i_fop;
		inode->i_linkcount = 2;
		inode->i_mode = S_IFDIR | 0555U;
		inode->i_flags = INODE_NOCACHE_CHILDREN;
	}

	mutex_unlock(&directory->i_mount->m_lock);

	*result = inode;

	/* Reports the directory inode. */
	return 0;
}

/*
 * Accepts an open of /dev/fd/N.
 *
 * This is the whole of the node's own part in the mechanism, and it does no
 * work beyond checking: the open path itself replaces the file being opened
 * with descriptor N of the calling process, having seen i_descriptor_alias
 * on the node.  Only the open path can do that, because only it owns the
 * descriptor table.
 *
 * The reason it must be a replacement rather than a fresh open is that
 * /dev/fd/N is defined to behave as dup(N) does.  dup does not copy the
 * open file description; it makes a second name for the one that is already
 * there, and the two names then share:
 *
 *   - the file offset, continuously.  Reading through one advances the
 *     other.  Copying the offset here would give the right answer once and
 *     the wrong answer from the first read onwards.
 *   - the status flags.  fcntl(F_SETFL, O_NONBLOCK) through one is seen by
 *     the other.
 *   - the locks that belong to the description: flock and the F_OFD_ family.
 *     A second description would take independent locks and so contend with
 *     the process that already holds them.
 *
 * Re-opening the underlying object instead would also re-check permission,
 * so it could fail where dup succeeds -- a descriptor handed down by a
 * more privileged parent -- and could widen the access mode, which is why
 * the open path additionally refuses a mode the descriptor does not already
 * have.  And it is not possible at all for a pipe, a socket, or a file that
 * has been unlinked, because none of those has a name to open.  A pipe is
 * the common case: it is what a shell's process substitution passes this
 * way, so a scheme that cannot express dup cannot serve the main use.
 *
 * /dev/fd shows each process only its own descriptors, as the 4.4BSD
 * fdescfs and Linux do: readdir lists the descriptors the caller holds, and
 * a lookup of a number the caller does not hold fails with ENOENT.  The
 * answers differ between callers, which is safe because the fixed devfs
 * directories keep their children out of the name cache.  (Listing every
 * number up to KERN_OPEN_MAX for everyone, as SunOS does, made a node for
 * each and so ran the shared inode pool dry: BUG-054.)  stat of a node
 * reports the file the descriptor holds, not the node, and lstat and readdir
 * report a symbolic link to it, as Linux does, so that a walk which does not
 * follow links never enters the directory a descriptor holds (BUG-061; see
 * the stat path).
 */
static DEVFS_HIGH int
devfs_descriptor_open(
	struct file *file)
{
	/* The node carries no state of its own; the open path does the work. */
	(void)file;

	/* Reports successful completion. */
	return 0;
}

/*
 * Reports whether the calling process holds a descriptor and, when it does,
 * sets *type to the type of the file it holds there.
 */
static DEVFS_HIGH int
devfs_descriptor_held(
	uint64_t descriptor,
	enum inode_type *type)
{
	struct process *process;
	struct thread *thread;
	struct file *file;
	int error;
	int pipe;

	/* A caller without a descriptor table holds nothing. */
	thread = curthread;
	if (thread == NULL)
		return 0;
	process = thread->proc;
	if (process == NULL || process->fd == NULL)
		return 0;

	/* Takes a reference to what the descriptor holds, if anything. */
	error = filedesc_get_file(process->fd, (int)descriptor, &file);
	if (error != 0)
		return 0;

	/* The type of what it holds: a file's, or a pipe's or a socket's. */
	pipe = 0;
	if (file->f_inode == NULL)
		pipe = pipe_file_is_pipe(file);
	if (file->f_inode != NULL)
		*type = file->f_inode->i_type;
	else if (pipe)
		*type = INODE_FIFO;
	else
		*type = INODE_SOCKET;

	/* Drops the reference; the caller holds it. */
	(void)file_close(file);
	return 1;
}

/* One node under /dev/fd, which the open path turns into a descriptor. */
static const struct file_ops devfs_descriptor_file_ops = {
	.open = devfs_descriptor_open,
};

/*
 * Makes one node that stands for a descriptor of the calling process.
 *
 * The descriptor number is kept in the minor, which is where the open path
 * reads it from; i_descriptor_alias is what tells it to look, and alias says
 * whether the node is /dev/fd/N or one of the standard names.
 */
static DEVFS_HIGH int
devfs_descriptor_inode(
	struct inode *directory,
	uint64_t descriptor,
	ino_t number,
	unsigned alias,
	struct inode **result)
{
	enum inode_type type;
	struct inode *inode;
	int held;
	int error;

	/* Only a descriptor the caller holds has a name. */
	held = devfs_descriptor_held(descriptor, &type);
	if (!held)
		return ENOENT;

	/* Creates the node unless it is already cached. */
	if (inode_get(directory->i_mount, number, &inode) != 0) {
		error = inode_alloc(directory->i_mount, &inode);
		if (error != 0)
			return error;
		inode->i_type = INODE_CHAR;
		inode_set_number(inode, number);
		inode->i_op = directory->i_op;
		inode->i_fop = &devfs_descriptor_file_ops;
		inode->i_linkcount = 1;
		inode->i_mode = S_IFCHR | 0666U;

		/* The minor is the descriptor the open hands back. */
		inode->i_rdev = (dev_t)(0x00140000U + descriptor);
		inode->i_descriptor_alias = alias;
	}

	*result = inode;

	/* Reports the node. */
	return 0;
}

/* Looks a name up in the root or one of the fixed directories. */
static DEVFS_HIGH int
devfs_lookup(
	struct inode *directory,
	const struct componentname *component,
	struct inode **result)
{
	struct cdev *device;
	struct disk_info info;
	struct inode *inode;
	char name[DEVFS_NAME_MAX];
	unsigned i;
	uint64_t number;
	unsigned char digit;
	ino_t owner;
	int matched;
	int error;

	/* Dot stays put; dot-dot in a fixed directory goes to the root. */
	if (component_equal(component, ".") || component_equal(component, "..")) {
		if (component_equal(component, "..") &&
		    (directory->i_ino == DEVFS_SHM_INO ||
		     directory->i_ino == DEVFS_PTS_INO ||
		     directory->i_ino == DEVFS_INPUT_INO ||
		     directory->i_ino == DEVFS_BACKLIGHT_INO ||
		     directory->i_ino == DEVFS_FD_INO)) {
			error = inode_get(directory->i_mount, 1, result);
			return error;
		}

		inode_ref(directory);
		*result = directory;
		return 0;
	}

	/* /dev/pts names slave terminals by their decimal index. */
	if (directory->i_ino == DEVFS_PTS_INO) {
		number = 0;
		if (component->cn_namelen == 0 || component->cn_namelen > 3U)
			return ENOENT;
		for (i = 0; i < component->cn_namelen; i++) {
			digit = (unsigned char)component->cn_nameptr[i];
			if (digit < '0' || digit > '9')
				return ENOENT;
			number = number * 10U + (digit - '0');
		}

		if (number > UINT32_MAX || !tty_pty_exists((unsigned)number))
			return ENOENT;

		/* Creates the slave inode unless it is cached. */
		if (inode_get(directory->i_mount,
		    (ino_t)(DEVFS_PTS_INO_BASE + number), &inode) != 0) {
			error = inode_alloc(directory->i_mount, &inode);
			if (error != 0)
				return error;
			inode->i_type = INODE_CHAR;
			inode_set_number(inode, (ino_t)(DEVFS_PTS_INO_BASE + number));
			inode->i_op = directory->i_op;
			inode->i_fop = &tty_pty_slave_file_ops;
			inode->i_data = (void *)(uintptr_t)(number + 1U);
			inode->i_linkcount = 1;
			inode->i_mode = S_IFCHR | 0620U;
			inode->i_rdev = (dev_t)(0x00020000U + number);
		}

		/*
		 * The ownership is read afresh even from a cached node,
		 * because a login server changes it between one lookup and
		 * the next and the node itself keeps nothing.
		 */
		{
			uid_t uid;
			gid_t gid;
			mode_t mode;

			if (tty_pty_attr_get((unsigned)number, &uid, &gid,
			    &mode) == 0) {
				inode->i_uid = uid;
				inode->i_gid = gid;
				inode->i_mode = S_IFCHR | mode;
			}
		}

		*result = inode;
		return 0;
	}

	/* The three standard descriptors have names of their own. */
	if (directory->i_ino == 1) {
		number = UINT64_MAX;
		if (component_equal(component, "stdin"))
			number = 0;
		else if (component_equal(component, "stdout"))
			number = 1;
		else if (component_equal(component, "stderr"))
			number = 2;
		if (number != UINT64_MAX) {
			error = devfs_descriptor_inode(directory, number,
			    (ino_t)(DEVFS_STD_INO_BASE + number),
			    INODE_DESCRIPTOR_ALIAS_STANDARD, result);
			return error;
		}
	}

	/* /dev/fd names the caller's own descriptors by their number. */
	if (directory->i_ino == DEVFS_FD_INO) {
		number = 0;
		if (component->cn_namelen == 0 || component->cn_namelen > 4U)
			return ENOENT;
		for (i = 0; i < component->cn_namelen; i++) {
			digit = (unsigned char)component->cn_nameptr[i];
			if (digit < '0' || digit > '9')
				return ENOENT;
			number = number * 10U + (digit - '0');
		}

		if (number >= (uint64_t)KERN_OPEN_MAX)
			return ENOENT;

		/* Returns the node for that descriptor number. */
		error = devfs_descriptor_inode(directory, number,
		    (ino_t)(DEVFS_FD_INO_BASE + number),
		    INODE_DESCRIPTOR_ALIAS_NUMBER, result);
		return error;
	}

	/* Every other name must fit a device name. */
	error = component_copy(component, name, sizeof(name));
	if (error != 0)
		return error;

	/* /dev/input holds only the event devices, /dev/backlight only the backlights. */
	if (directory->i_ino == DEVFS_INPUT_INO ||
	    directory->i_ino == DEVFS_BACKLIGHT_INO) {
		owner = cdev_directory(name);
		if (owner != directory->i_ino)
			return ENOENT;
		device = cdev_find_ref(name);
		if (device == NULL)
			return ENOENT;
		error = devfs_cdev_inode(directory, device, result);
		cdev_release(device);
		return error;
	}

	/* The fixed directories live in the root. */
	if (component_equal(component, "shm")) {
		error = devfs_fixed_inode(directory, DEVFS_SHM_INO, result);
		return error;
	}

	if (component_equal(component, "pts")) {
		error = devfs_fixed_inode(directory, DEVFS_PTS_INO, result);
		return error;
	}

	if (component_equal(component, "input")) {
		error = devfs_fixed_inode(directory, DEVFS_INPUT_INO, result);
		return error;
	}

	/* The backlight devices' directory. */
	matched = component_equal(component, "backlight");
	if (matched) {
		error = devfs_fixed_inode(directory, DEVFS_BACKLIGHT_INO, result);
		return error;
	}

	if (component_equal(component, "fd")) {
		error = devfs_fixed_inode(directory, DEVFS_FD_INO, result);
		return error;
	}

	/* Keeps input event and backlight nodes exclusively below their directories. */
	device = cdev_find_ref(name);
	owner = cdev_directory(name);
	if (device != NULL && owner == 1) {
		error = devfs_cdev_inode(directory, device, result);
		cdev_release(device);
		return error;
	}

	if (device != NULL)
		cdev_release(device);

	/* Anything else must be a disk. */
	if (component->cn_namelen >= sizeof(name))
		return ENOENT;
	if (disk_get_info(name, &info) != 0)
		return ENOENT;

	/* Creates the block inode unless it is cached. */
	if (inode_get(directory->i_mount,
	    (ino_t)(DEVFS_BLOCK_INO_BASE + (uint64_t)info.dev), &inode) != 0) {
		error = inode_alloc(directory->i_mount, &inode);
		if (error != 0)
			return error;
		inode->i_type = INODE_BLOCK;
		inode_set_number(inode, (ino_t)(DEVFS_BLOCK_INO_BASE + (uint64_t)info.dev));
		inode->i_op = directory->i_op;
		inode->i_fop = &devfs_block_ops;
		inode->i_linkcount = 1;
		inode->i_mode = S_IFBLK | 0600U;
		inode->i_rdev = info.dev;
	}

	*result = inode;

	/* Reports the block inode. */
	return 0;
}

/* Describes a devfs inode from its own fields. */
static DEVFS_HIGH int
devfs_getattr(
	struct inode *inode,
	struct stat *status)
{
	const struct inode *dated;

	/* A character device node shows a change made through another node. */
	if (inode->i_fop == &cdev_file_ops)
		devfs_cdev_attributes_apply(inode);

	kern_memset(status, 0, sizeof(*status));
	status->st_dev = mount_device_number(inode->i_mount);
	status->st_ino = inode->i_ino;
	status->st_mode = inode->i_mode;
	status->st_nlink = inode->i_linkcount;
	status->st_rdev = inode->i_rdev;
	status->st_uid = inode->i_uid;
	status->st_gid = inode->i_gid;
	status->st_blksize = 512;

	/* The nodes are made up as they are looked up, so they all carry the time of the mount, which its root keeps. */
	dated = inode;
	if (inode->i_mount != NULL && inode->i_mount->m_root != NULL)
		dated = inode->i_mount->m_root;
	status->st_atim.tv_sec = dated->i_atime.tv_sec;
	status->st_atim.tv_nsec = dated->i_atime.tv_nsec;
	status->st_mtim.tv_sec = dated->i_mtime.tv_sec;
	status->st_mtim.tv_nsec = dated->i_mtime.tv_nsec;
	status->st_ctim.tv_sec = dated->i_ctime.tv_sec;
	status->st_ctim.tv_nsec = dated->i_ctime.tv_nsec;

	/* Reports the described inode. */
	return 0;
}

/* Tests whether a directory snapshot already holds a name. */
static DEVFS_HIGH int
dir_name_exists(
	const struct devfs_dir_state *state,
	const char *name)
{
	unsigned index;
	int comparison;

	/* Prevents block nodes from duplicating a character-device name. */
	for (index = 0; index < state->count; index++) {
		comparison = kern_strcmp(state->entries[index].name, name);
		if (comparison == 0)
			return 1;
	}

	/* The name is absent from the entries already copied. */
	return 0;
}

/* Copies matching devices into storage sized for the retained snapshot. */
static DEVFS_HIGH void
devfs_directory_add_cdevs(
	struct devfs_dir_state *state,
	ino_t directory,
	struct cdev **snapshot,
	unsigned count)
{
	struct cdev *device;
	struct devfs_dir_entry *entry;
	uint64_t generation;
	unsigned index;
	ino_t owner;

	/* Keeps event devices under input, backlights under backlight and other devices under the root. */
	for (index = 0; index < count; index++) {
		device = snapshot[index];
		owner = cdev_directory(device->name);
		if (owner != directory)
			continue;

		/* Omits generations whose inode number cannot be represented. */
		generation = cdev_generation(device);
		if (generation > UINT64_MAX - DEVFS_CHAR_INO_BASE)
			continue;

		/* Records immutable identity without retaining devices until close. */
		entry = &state->entries[state->count];
		kern_memcpy(entry->name, device->name, DEVFS_NAME_MAX);
		entry->name[DEVFS_NAME_MAX - 1U] = '\0';
		entry->ino = (ino_t)(DEVFS_CHAR_INO_BASE + generation);
		entry->type = INODE_CHAR;
		entry->generation = generation;
		entry->character = 1;
		state->count++;
	}

	/* Succeeded: each representable matching device has one copied entry. */
	return;
}

/* Releases all generation references and their temporary pointer array. */
static void
devfs_cdev_snapshot_release(
	struct cdev **snapshot,
	unsigned count)
{
	unsigned index;

	/* Balances the retained snapshot after copying or allocation failure. */
	for (index = 0; index < count; index++)
		cdev_release(snapshot[index]);

	/* Drops pointer storage only after its device references are gone. */
	kern_free(snapshot);

	/* Succeeded: no temporary snapshot ownership remains. */
	return;
}

/* Revalidates an old directory entry against the visible cdev generation. */
static DEVFS_HIGH int
devfs_dir_entry_live(
	const struct devfs_dir_entry *entry)
{
	struct cdev *device;
	uint64_t generation;

	/* Fixed and block entries do not carry cdev-generation lifetimes. */
	if (!entry->character)
		return 1;

	/* A removed name cannot reappear in an already open directory. */
	device = cdev_find_ref(entry->name);
	if (device == NULL)
		return 0;

	/* Captures immutable identity before releasing the lookup reference. */
	generation = cdev_generation(device);
	cdev_release(device);

	/* A newly registered device with the same name is a different entry. */
	if (generation != entry->generation)
		return 0;

	/* Succeeded: this entry still identifies the published generation. */
	return 1;
}

/* Snapshots a directory without imposing a character-device count limit. */
static DEVFS_HIGH int
devfs_dir_open(
	struct file *file)
{
	struct disk_info disks[DISK_MAX];
	struct devfs_dir_state *state;
	struct devfs_dir_entry *entry;
	struct cdev **snapshot;
	enum inode_type descriptor_type;
	size_t allocation_bytes;
	int held;
	unsigned indices[TTY_PTY_MAX];
	unsigned count;
	unsigned character_count;
	unsigned capacity;
	unsigned descriptor_count;
	unsigned disk_count;
	unsigned index;
	unsigned number;
	unsigned used;
	unsigned digit_index;
	char digits[4];
	int error;
	int exists;

	/* Captures every device generation before sizing the entry storage. */
	snapshot = NULL;
	character_count = 0;
	if (file->f_inode->i_ino != DEVFS_PTS_INO) {
		error = cdev_snapshot_alloc(&snapshot, &character_count);
		if (error != 0)
			return error;
	}

	/* Only /dev/fd lists the descriptor numbers (those the caller holds). */
	descriptor_count = 0;
	if (file->f_inode->i_ino == DEVFS_FD_INO)
		descriptor_count = KERN_OPEN_MAX;

	/* Reserves room for all non-character entries without count overflow. */
	if (character_count > UINT_MAX - DISK_MAX - TTY_PTY_MAX - descriptor_count - 10U) {
		devfs_cdev_snapshot_release(snapshot, character_count);
		return EOVERFLOW;
	}

	/* Includes all existing disk slots, terminal slots and fixed directories. */
	capacity = character_count + DISK_MAX + TTY_PTY_MAX + descriptor_count + 10U;

	/* Rejects byte counts that cannot be represented by this architecture. */
	allocation_bytes = (size_t)capacity * sizeof(*entry);
	if (allocation_bytes / sizeof(*entry) != capacity) {
		devfs_cdev_snapshot_release(snapshot, character_count);
		return EOVERFLOW;
	}

	/* Allocates the open-directory owner before its variable-size storage. */
	state = kern_calloc(1, sizeof(*state));
	if (state == NULL) {
		devfs_cdev_snapshot_release(snapshot, character_count);
		return ENOMEM;
	}

	/* Sizes the entry array from the retained snapshot, never a device cap. */
	state->entries = kern_calloc(capacity, sizeof(*state->entries));
	if (state->entries == NULL) {
		devfs_cdev_snapshot_release(snapshot, character_count);
		kern_free(state);
		return ENOMEM;
	}

	/* Selects the namespace represented by this open directory. */
	if (file->f_inode->i_ino == DEVFS_PTS_INO) {
		/* Lists the live slave terminals by their existing bounded indices. */
		count = tty_pty_snapshot(
			indices,
			sizeof(indices) / sizeof(indices[0]));
		for (index = 0; index < count; index++) {
			entry = &state->entries[state->count];

			/* Renders a terminal index least significant decimal digit first. */
			number = indices[index];
			used = 0;
			do {
				digits[used++] = (char)('0' + number % 10U);
				number /= 10U;
			} while (number != 0);

			/* Reverses the digits into their directory name order. */
			for (digit_index = 0; digit_index < used; digit_index++) {
				entry->name[digit_index] =
					digits[used - digit_index - 1U];
			}

			/* Associates the rendered name with its terminal inode number. */
			entry->name[used] = '\0';
			entry->ino = (ino_t)(DEVFS_PTS_INO_BASE + indices[index]);
			entry->type = INODE_CHAR;
			state->count++;
		}
	} else if (file->f_inode->i_ino == DEVFS_FD_INO) {
		/* The descriptors the caller holds, each a link to what it holds. */
		for (index = 0; index < (unsigned)KERN_OPEN_MAX; index++) {
			/* Skips a number the caller does not hold. */
			held = devfs_descriptor_held(index, &descriptor_type);
			if (!held)
				continue;

			entry = &state->entries[state->count];
			number = index;
			used = 0;
			do {
				digits[used++] = (char)('0' + number % 10U);
				number /= 10U;
			} while (number != 0);

			/* Reverses the digits into their directory order. */
			for (digit_index = 0; digit_index < used;
			     digit_index++) {
				entry->name[digit_index] =
					digits[used - digit_index - 1U];
			}

			entry->name[used] = '\0';
			entry->ino = (ino_t)(DEVFS_FD_INO_BASE + index);
			entry->type = INODE_SYMLINK;
			state->count++;
		}
	} else if (file->f_inode->i_ino == DEVFS_INPUT_INO) {
		/* Copies every event device visible at snapshot acquisition. */
		devfs_directory_add_cdevs(state, DEVFS_INPUT_INO, snapshot, character_count);
	} else if (file->f_inode->i_ino == DEVFS_BACKLIGHT_INO) {
		/* Copies every backlight device visible at snapshot acquisition. */
		devfs_directory_add_cdevs(state, DEVFS_BACKLIGHT_INO, snapshot, character_count);
	} else {
		/* Publishes the fixed shared-memory directory in the root listing. */
		entry = &state->entries[state->count];
		kern_strcpy(entry->name, "shm");
		entry->ino = DEVFS_SHM_INO;
		entry->type = INODE_DIR;
		state->count++;

		/* Publishes the fixed terminal directory in the root listing. */
		entry = &state->entries[state->count];
		kern_strcpy(entry->name, "pts");
		entry->ino = DEVFS_PTS_INO;
		entry->type = INODE_DIR;
		state->count++;

		/* Publishes the fixed event directory in the root listing. */
		entry = &state->entries[state->count];
		kern_strcpy(entry->name, "input");
		entry->ino = DEVFS_INPUT_INO;
		entry->type = INODE_DIR;
		state->count++;

		/* Publishes the fixed backlight directory in the root listing. */
		entry = &state->entries[state->count];
		kern_strcpy(entry->name, "backlight");
		entry->ino = DEVFS_BACKLIGHT_INO;
		entry->type = INODE_DIR;
		state->count++;

		/* Publishes the fixed descriptor directory in the root listing. */
		entry = &state->entries[state->count];
		kern_strcpy(entry->name, "fd");
		entry->ino = DEVFS_FD_INO;
		entry->type = INODE_DIR;
		state->count++;

		/* Publishes the three standard descriptors by name. */
		for (index = 0; index < 3U; index++) {
			static const char *const standard[3] = {
				"stdin", "stdout", "stderr"
			};

			entry = &state->entries[state->count];
			kern_strcpy(entry->name, standard[index]);
			entry->ino = (ino_t)(DEVFS_STD_INO_BASE + index);
			entry->type = INODE_SYMLINK;
			state->count++;
		}

		/* Copies every root-level device into its reserved snapshot space. */
		devfs_directory_add_cdevs(state, 1, snapshot, character_count);

		/* Obtains the block entries after retaining character-name precedence. */
		disk_count = 0;
		error = disk_registry_snapshot(disks, DISK_MAX, &disk_count);
		if (error != 0) {
			devfs_cdev_snapshot_release(snapshot, character_count);
			kern_free(state->entries);
			kern_free(state);
			return error;
		}

		/* Hides a disk when a character entry already owns its name. */
		for (index = 0; index < disk_count; index++) {
			exists = dir_name_exists(state, disks[index].name);
			if (exists)
				continue;

			/* Records the block name and its existing device-number identity. */
			entry = &state->entries[state->count];
			kern_memcpy(entry->name, disks[index].name, DEVFS_NAME_MAX);
			entry->name[DEVFS_NAME_MAX - 1U] = '\0';
			entry->ino = (ino_t)(DEVFS_BLOCK_INO_BASE +
				(uint64_t)disks[index].dev);
			entry->type = INODE_BLOCK;
			state->count++;
		}
	}

	/* Transfers the copied snapshot after balancing temporary references. */
	devfs_cdev_snapshot_release(snapshot, character_count);
	file->f_data = state;

	/* Succeeded: this open directory owns every copied entry until close. */
	return 0;
}

/* Frees the variable-size snapshot owned by one open directory. */
static DEVFS_HIGH int
devfs_dir_close(
	struct file *file)
{
	struct devfs_dir_state *state;

	/* A failed open leaves no snapshot for final close to release. */
	state = file->f_data;
	if (state != NULL) {
		kern_free(state->entries);
		kern_free(state);
	}

	/* Prevents a second close from observing transferred ownership. */
	file->f_data = NULL;

	/* Succeeded: no directory-snapshot storage remains owned by the file. */
	return 0;
}

/* Reads the next still-published entry of an open directory snapshot. */
static DEVFS_HIGH int
devfs_readdir(
	struct file *file,
	struct dirent *entry,
	int *eof)
{
	struct devfs_dir_state *state;
	unsigned index;
	int live;

	/* A directory without a snapshot was never successfully opened. */
	state = file->f_data;
	if (state == NULL)
		return EIO;

	/* Treats offsets outside the representable snapshot as end-of-file. */
	if (file->f_offset < 0 || (uint64_t)file->f_offset >= state->count) {
		*eof = 1;
		return 0;
	}

	/* Skips generations removed or replaced since the directory was opened. */
	index = (unsigned)file->f_offset;
	while (index < state->count) {
		live = devfs_dir_entry_live(&state->entries[index]);
		if (live)
			break;

		/* Advances past the removed generation without returning a stale name. */
		index++;
		file->f_offset = (off_t)index;
	}

	/* Reports exhaustion after the last surviving entry has been consumed. */
	if (index >= state->count) {
		*eof = 1;
		return 0;
	}

	/* Copies immutable snapshot data and advances the directory position. */
	kern_memset(entry, 0, sizeof(*entry));
	entry->d_ino = state->entries[index].ino;
	entry->d_type = state->entries[index].type;
	kern_strcpy(entry->d_name, state->entries[index].name);
	file->f_offset++;
	*eof = 0;

	/* Succeeded: returns one current directory entry. */
	return 0;
}

/* Opens the disk behind a block device file. */
static DEVFS_HIGH int
block_open(
	struct file *file)
{
	struct disk *disk;
	int error;

	/* Opens the disk by device number. */
	error = disk_open_by_dev(file->f_inode->i_rdev, &disk);
	if (error != 0)
		return error;

	/* The bounce buffer supports the published 512-byte and 4096-byte sectors. */
	if (disk->d_block_size != 512U && disk->d_block_size != 4096U) {
		disk_close(disk);
		return EOPNOTSUPP;
	}

	file->f_data = disk;

	/* Reports the opened disk. */
	return 0;
}

/* Gives up what the cache holds for a disk whose medium is gone, and says how much; a mounted volume's is left to its unmount. */
static DEVFS_HIGH void
block_discard_gone(
	struct disk *disk)
{
	struct buf_left left;
	uint64_t bytes;
	int mounted;
	int error;

	/* A volume on the device still reads its own lines, and its journal holds some. */
	mounted = mount_on_device(disk);
	if (mounted)
		return;

	/* Forgets the lines; nothing is read back for them. */
	kern_memset(&left, 0, sizeof(left));
	error = buf_discard_dirty(disk, &left);
	if (error != 0)
		return;

	/* Says what was lost; bytes written to the device itself are no file's content. */
	bytes = left.content + left.metadata;
	if (bytes != 0) {
		kern_logf("disk: %s: the medium is gone; bytes of its cache lost: %llu\n",
			  disk->d_name,
			  (unsigned long long)bytes);
	}
}

/* Closes the disk behind a block device file, and reports what a writer left that the disk does not take. */
static DEVFS_HIGH int
block_close(
	struct file *file)
{
	int error;
	int media;
	int passes;

	/* Forgets the description's read-ahead stream. */
	buf_readahead_forget(file);

	/*
	 * Writes back what a writer of the raw device left in the cache, as
	 * its last act on the device.  What failed stays in the cache, for the
	 * flusher to retry, unless the medium is gone.
	 */
	error = 0;
	if (file->f_data != NULL && file->f_block_claim == NULL &&
	    (file_status_flags_get(file) & O_ACCMODE) != O_RDONLY)
		error = buf_sync(file->f_data);

	/* Nobody can write what is left for a medium that is gone. */
	if (error != 0) {
		media = disk_media_status(file->f_data);
		if (media != 0)
			block_discard_gone(file->f_data);
	}

	/* A failure that passes by itself is the flusher's alone. */
	if (error != 0) {
		passes = io_error_passes(error);
		if (passes)
			error = 0;
	}

	/* Final close owns the description; no ioctl or I/O can still borrow it. */
	if (file->f_block_claim != NULL) {
		disk_admin_end(file->f_data, file->f_block_claim);
		backing_claim_release(file->f_block_claim);
		file->f_block_claim = NULL;
	}

	/* Closes the disk when the open succeeded. */
	if (file->f_data != NULL)
		disk_close(file->f_data);
	file->f_data = NULL;

	/* The description is closed all the same; the writer learns that its data is not on the disk. */
	if (error != 0)
		return error;

	/* Succeeded: the disk is closed. */
	return 0;
}

/* Reads bytes from a disk at an offset through the bounce buffer. */
static DEVFS_HIGH ssize_t
block_pread_data(
	struct file *file,
	void *buffer,
	size_t length,
	off_t offset)
{
	struct disk *disk;
	struct devfs_block_io_range range;
	uint8_t bounce[4096];
	uint8_t *output;
	uint64_t position;
	uint64_t block;
	uint32_t block_size;
	uint32_t run;
	size_t total;
	size_t within;
	size_t count;
	int error;

	disk = file->f_data;
	output = buffer;
	total = 0;

	/* Rejects a file without a disk or a disk with another sector size. */
	if (disk == NULL)
		return -EINVAL;
	block_size = disk->d_block_size;
	if (block_size != 512U && block_size != 4096U)
		return -EOPNOTSUPP;

	/* Clips the range to the disk. */
	error = devfs_block_io_range_prepare(disk->d_block_count, block_size,
	    (int64_t)offset, length, DEVFS_BLOCK_IO_READ, &range);
	if (error != 0)
		return -error;
	position = range.position;
	length = range.length;

	/*
	 * Reads whole sectors straight into the caller's buffer as runs, and a
	 * partial sector at either end through the bounce, reporting a short
	 * read on a late error.
	 */
	while (total < length) {
		/* Moves an aligned run of whole sectors in one disk read. */
		run = devfs_block_io_run(position, length - total, block_size);
		if (run != 0U) {
			block = position / block_size;
			if (file->f_block_claim != NULL)
				error = disk_read_direct(disk, block, run, output + total);
			else
				error = disk_read(disk, block, run, output + total);
			if (error != 0) {
				if (total != 0)
					return (ssize_t)total;
				return -error;
			}

			/* Lets the cache read ahead of a sequential reader. */
			if (file->f_block_claim == NULL)
				buf_readahead_observe(file, disk, block, run);

			total += (size_t)run * block_size;
			position += (uint64_t)run * block_size;
			continue;
		}

		/* Finds the sector that holds a partial piece. */
		error = devfs_block_io_piece(position, length - total,
		    block_size, &block, &within, &count);
		if (error != 0) {
			if (total != 0)
				return (ssize_t)total;
			return -error;
		}

		/* Reads that sector into the bounce. */
		if (file->f_block_claim != NULL)
			error = disk_read_direct(disk, block, 1, bounce);
		else
			error = disk_read(disk, block, 1, bounce);
		if (error != 0) {
			if (total != 0)
				return (ssize_t)total;
			return -error;
		}

		/* Copies out the part of the sector the caller asked for. */
		kern_memcpy(output + total, bounce + within, count);
		total += count;
		position += count;
	}

	/* Reports the bytes read. */
	return (ssize_t)total;
}

static DEVFS_HIGH ssize_t
block_pread(struct file *file, void *buffer, size_t length, off_t offset)
{
	ssize_t result;
	int error;

	if (file->f_block_claim == NULL)
		return block_pread_data(file, buffer, length, offset);
	error = disk_admin_io_begin(file->f_data, file->f_block_claim);
	if (error != 0)
		return -error;
	result = block_pread_data(file, buffer, length, offset);
	disk_admin_io_end(file->f_data, file->f_block_claim);
	return result;
}

/* Reads from a disk at the file offset and advances it. */
static DEVFS_HIGH ssize_t
block_read(
	struct file *file,
	void *buffer,
	size_t length)
{
	ssize_t done;

	/* Reads at the current offset and advances past what was read. */
	done = block_pread(file, buffer, length, file->f_offset);
	if (done > 0)
		file->f_offset += done;

	/* Reports the read result. */
	return done;
}

/* Writes bytes to a disk at an offset through the bounce buffer. */
static DEVFS_HIGH ssize_t
block_pwrite_data(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset)
{
	struct disk *disk;
	struct backing_mutation_guard guard;
	struct devfs_block_io_range range;
	uint8_t bounce[4096];
	const uint8_t *input;
	uint64_t position;
	uint64_t first;
	uint64_t last;
	uint64_t block;
	uint32_t block_size;
	uint32_t run;
	size_t total;
	size_t within;
	size_t count;
	int error;

	disk = file->f_data;
	input = buffer;
	total = 0;

	/* Rejects a missing, read-only, or oddly sectored disk. */
	if (disk == NULL)
		return -EINVAL;
	if ((disk->d_flags & DISK_READ_ONLY) != 0)
		return -EROFS;
	block_size = disk->d_block_size;
	if (block_size != 512U && block_size != 4096U)
		return -EOPNOTSUPP;

	/* Clips the range to the disk. */
	error = devfs_block_io_range_prepare(disk->d_block_count, block_size,
	    (int64_t)offset, length, DEVFS_BLOCK_IO_WRITE, &range);
	if (error != 0)
		return -error;
	position = range.position;

	/* Excludes other mutations of the touched sectors; an empty write touches none. */
	length = range.length;
	first = 0;
	last = 0;
	if (length != 0) {
		first = position / block_size;
		last = (position + length - 1U) / block_size;
		error = backing_mutation_begin_disk(disk, first,
		    last - first + 1U, file->f_block_claim, &guard);
		if (error != 0)
			return -error;
	} else {
		kern_memset(&guard, 0, sizeof(guard));
	}
	/* Reserved I/O bypasses the cache. Invalidate overlapping clean lines
	 * while foreign cache admissions and descriptor operations are excluded. */
	if (file->f_block_claim != NULL && length != 0) {
		error = buf_invalidate(disk, first, last - first + 1U, 0);
		if (error != 0) {
			backing_mutation_end(&guard);
			return -error;
		}
	}

	/*
	 * Writes whole sectors straight from the caller's buffer as runs (BUG-304:
	 * one sector per call made the cache write its 4 KiB line every 512
	 * bytes), and merges a partial sector at either end with the disk.
	 */
	while (total < length) {
		/* Moves an aligned run of whole sectors in one disk write. */
		run = devfs_block_io_run(position, length - total, block_size);
		if (run != 0U) {
			block = position / block_size;
			if (file->f_block_claim != NULL)
				error = disk_write_direct_claimed(disk, block, run,
				    input + total, file->f_block_claim);
			else
				error = disk_write_delayed(disk, block, run, input + total);
			if (error != 0) {
				backing_mutation_end(&guard);
				if (total != 0)
					return (ssize_t)total;
				return -error;
			}

			total += (size_t)run * block_size;
			position += (uint64_t)run * block_size;
			continue;
		}

		/* Finds the sector that holds a partial piece. */
		error = devfs_block_io_piece(position, length - total,
		    block_size, &block, &within, &count);
		if (error != 0) {
			backing_mutation_end(&guard);
			if (total != 0)
				return (ssize_t)total;
			return -error;
		}

		/* Reads the rest of that sector, which the write keeps. */
		if (file->f_block_claim != NULL)
			error = disk_read_direct(disk, block, 1, bounce);
		else
			error = disk_read(disk, block, 1, bounce);
		if (error != 0) {
			backing_mutation_end(&guard);
			if (total != 0)
				return (ssize_t)total;
			return -error;
		}

		/* Merges the piece into the sector and writes it back. */
		kern_memcpy(bounce + within, input + total, count);
		if (file->f_block_claim != NULL)
			error = disk_write_direct_claimed(disk, block, 1, bounce, file->f_block_claim);
		else
			error = disk_write(disk, block, 1, bounce);
		if (error != 0) {
			backing_mutation_end(&guard);
			if (total != 0)
				return (ssize_t)total;
			return -error;
		}

		total += count;
		position += count;
	}

	backing_mutation_end(&guard);

	/* Reports the bytes written. */
	return (ssize_t)total;
}

static DEVFS_HIGH ssize_t
block_pwrite(struct file *file, const void *buffer, size_t length, off_t offset)
{
	ssize_t result;
	int error;

	if (file->f_block_claim == NULL)
		return block_pwrite_data(file, buffer, length, offset);
	error = disk_admin_io_begin(file->f_data, file->f_block_claim);
	if (error != 0)
		return -error;
	result = block_pwrite_data(file, buffer, length, offset);
	disk_admin_io_end(file->f_data, file->f_block_claim);
	return result;
}

/* Writes to a disk at the file offset and advances it. */
static DEVFS_HIGH ssize_t
block_write(
	struct file *file,
	const void *buffer,
	size_t length)
{
	ssize_t done;

	/* Writes at the current offset and advances past what was written. */
	done = block_pwrite(file, buffer, length, file->f_offset);
	if (done > 0)
		file->f_offset += done;

	/* Reports the write result. */
	return done;
}

/* The pages one direct piece names in place on the stack; a longer piece allocates its list. */
#define BLOCK_DIRECT_STACK_PAGES 16U

/* The most one direct call moves, as Linux bounds one read or write; a longer one is short. */
#define BLOCK_DIRECT_CALL_MAX ((size_t)0x7ffff000U)

/*
 * Moves one piece of a direct transfer straight to or from the caller's
 * pages: the private pages from the piece's start, at most bytes of them.
 * Pages of a shared mapping or a device, which the disk cannot be given,
 * end the piece; EOPNOTSUPP before anything moved means the piece goes
 * through staging instead.  moved reports the confirmed bytes.
 */
static DEVFS_HIGH int
block_direct_pages(
	struct disk *disk,
	int write,
	const struct uaccess_pin *pin,
	size_t pin_offset,
	size_t bytes,
	uint64_t block,
	const struct backing_claim *claim,
	uint64_t *pages,
	size_t *moved)
{
	const struct vmspace_pinned_page *page;
	uint32_t completed;
	uint32_t count;
	size_t first;
	size_t index;
	size_t number;
	int error;

	*moved = 0;

	/* Names the private pages of the piece, stopping at the first other kind. */
	first = (pin->first_offset + pin_offset) / KERN_PAGE_SIZE;
	number = bytes / KERN_PAGE_SIZE;
	for (index = 0; index < number; index++) {
		page = &pin->pages[first + index];
		if (page->kind != VMSPACE_PINNED_PRIVATE)
			break;
		pages[index] = page->memory.paddr;
	}
	if (index == 0)
		return EOPNOTSUPP;
	number = index;

	/* Moves the pages in place. */
	count = (uint32_t)(number * (KERN_PAGE_SIZE / disk->d_block_size));
	completed = 0;
	error = disk_transfer_pages_claimed(disk, write ? BIO_WRITE : BIO_READ,
	    block, count, pages, (uint32_t)number, claim, &completed);

	/* A read changed the pages the disk filled, as a copy into them would. */
	if (!write) {
		for (index = 0; index < (size_t)completed * disk->d_block_size / KERN_PAGE_SIZE; index++)
			vm_private_page_mark_dirty(pin->pages[first + index].owner.private_page);
	}

	/* Reports the confirmed prefix and why the rest did not move. */
	*moved = (size_t)completed * disk->d_block_size;
	return error;
}

/*
 * Moves one piece of a direct transfer through a staging buffer: for a
 * caller's buffer that does not start a page, pages of a shared mapping,
 * or a disk whose driver does not move pages.
 */
static DEVFS_HIGH int
block_direct_staged(
	struct disk *disk,
	int write,
	const struct uaccess_pin *pin,
	size_t pin_offset,
	size_t bytes,
	uint64_t block,
	const struct backing_claim *claim,
	size_t *moved)
{
	uint32_t count;
	uint8_t *staging;
	int error;

	*moved = 0;

	/* Takes a staging buffer for the piece. */
	staging = kern_malloc(bytes);
	if (staging == NULL)
		return ENOMEM;
	count = (uint32_t)(bytes / disk->d_block_size);

	/* Reads into staging and copies out, or copies in and writes from staging. */
	if (write) {
		error = copyin_pinned(pin, pin_offset, staging, bytes);
		if (error == 0 && claim != NULL)
			error = disk_write_direct_claimed(disk, block, count, staging, claim);
		else if (error == 0)
			error = disk_write_direct(disk, block, count, staging);
	} else {
		error = disk_read_direct(disk, block, count, staging);
		if (error == 0)
			error = copyout_pinned(pin, pin_offset, staging, bytes);
	}
	kern_free(staging);

	/* A piece moves whole or not at all. */
	if (error != 0)
		return error;
	*moved = bytes;
	return 0;
}

/*
 * Moves bytes between a pinned user range and a disk without the cache
 * (O_DIRECT).
 *
 * The offset and the length are whole logical blocks, as on Linux; the
 * caller's buffer may start anywhere, and only the whole pages of it that a
 * private mapping holds go to the disk in place, the rest through staging.
 * The range is clipped to the disk as an ordinary transfer is: a read past
 * the end is short, a write past it has no room.  Before the transfer the
 * cache's dirty lines of the range are written back and, for a write, its
 * lines are left to be read again, before and after, so that a cached
 * reader afterwards reads what was written.  A reserved device (a claim of
 * its own) bypasses the cache already and only checks its claim.  A signal
 * ends a long transfer between pieces with the bytes moved.  A synchronous
 * write flushes the device alone.
 */
static DEVFS_HIGH ssize_t
block_pdirect(
	struct file *file,
	int write,
	const struct uaccess_pin *pin,
	size_t pin_offset,
	size_t length,
	off_t offset)
{
	struct backing_mutation_guard guard;
	struct devfs_block_io_range range;
	const struct backing_claim *claim;
	struct disk *disk;
	struct disk *token;
	uint64_t stack_pages[BLOCK_DIRECT_STACK_PAGES];
	uint64_t *pages;
	uint64_t first;
	uint64_t count;
	uint32_t block_size;
	size_t total;
	size_t piece;
	size_t moved;
	size_t user;
	int guarded;
	int prepared;
	int admitted;
	int finish;
	int durable;
	int error;

	disk = file->f_data;
	claim = file->f_block_claim;

	/* Rejects a file without a disk; an empty request moves nothing. */
	if (disk == NULL || pin == NULL)
		return -EINVAL;
	if (length == 0)
		return 0;

	/* Rejects a pin that does not cover the request, or a read-only disk for a write. */
	if (!pin->active || pin_offset > pin->size || length > pin->size - pin_offset)
		return -EINVAL;
	if (write && (disk->d_flags & DISK_READ_ONLY) != 0)
		return -EROFS;
	block_size = disk->d_block_size;
	if (block_size != 512U && block_size != 4096U)
		return -EOPNOTSUPP;

	/* Refuses a range that is not whole blocks, and clips it to the disk. */
	if (buf_direct_misaligned((int64_t)offset, length, block_size))
		return -EINVAL;
	error = devfs_block_io_range_prepare(disk->d_block_count, block_size,
	    (int64_t)offset, length, write ? DEVFS_BLOCK_IO_WRITE : DEVFS_BLOCK_IO_READ,
	    &range);
	if (error != 0)
		return -error;
	length = range.length;
	if (length == 0)
		return 0;
	if (length > BLOCK_DIRECT_CALL_MAX)
		length = BLOCK_DIRECT_CALL_MAX - BLOCK_DIRECT_CALL_MAX % block_size;
	first = range.position / block_size;
	count = length / block_size;

	/* A long piece names its pages in an allocated list. */
	pages = stack_pages;
	if (length > (size_t)BLOCK_DIRECT_STACK_PAGES * KERN_PAGE_SIZE) {
		pages = kern_malloc((BUF_DIRECT_PIECE_BYTES / KERN_PAGE_SIZE) * sizeof(*pages));
		if (pages == NULL)
			return -ENOMEM;
	}

	/* Admits the transfer: a reserved device by its claim, any other as a cache user. */
	admitted = 0;
	token = NULL;
	if (claim != NULL)
		error = disk_admin_io_begin(disk, claim);
	else
		error = disk_direct_begin(disk, &token);
	if (error == 0)
		admitted = 1;

	/* Excludes other mutations of the range for a write. */
	guarded = 0;
	if (error == 0 && write) {
		error = backing_mutation_begin_disk(disk, first, count, claim, &guard);
		if (error == 0)
			guarded = 1;
	}

	/* Brings the cache's lines of the range in line with the disk. */
	prepared = 0;
	if (error == 0 && claim == NULL) {
		error = buf_direct_prepare(disk, first, (uint32_t)count, write);
		if (error == 0)
			prepared = 1;
	}

	/* Moves the range one piece at a time, in place where it can. */
	total = 0;
	while (error == 0 && total < length) {
		/* A signal ends a long transfer between pieces, with what moved. */
		if (total != 0 && curthread != NULL &&
		    signal_pending_unblocked(curthread))
			break;

		/* Picks the next piece: the caller's whole private pages, or staging. */
		user = (pin->first_offset + pin_offset + total) % KERN_PAGE_SIZE;
		piece = buf_direct_page_piece(user, length - total, KERN_PAGE_SIZE,
		    BUF_DIRECT_PIECE_BYTES);
		if (piece > (size_t)BLOCK_DIRECT_STACK_PAGES * KERN_PAGE_SIZE &&
		    pages == stack_pages)
			piece = (size_t)BLOCK_DIRECT_STACK_PAGES * KERN_PAGE_SIZE;
		moved = 0;
		error = EOPNOTSUPP;
		if (piece != 0)
			error = block_direct_pages(disk, write, pin,
			    pin_offset + total, piece,
			    first + total / block_size, claim, pages, &moved);
		if (error == EOPNOTSUPP && moved == 0) {
			piece = buf_direct_staged_piece(user, length - total,
			    KERN_PAGE_SIZE, block_size, BUF_DIRECT_STAGED_BYTES);
			if (piece == 0 || piece % block_size != 0)
				piece = block_size;
			error = block_direct_staged(disk, write, pin,
			    pin_offset + total, piece,
			    first + total / block_size, claim, &moved);
		}
		total += moved;
	}

	/* A write leaves no line that a reader in the meantime filled from before it. */
	if (prepared && write) {
		finish = buf_direct_prepare(disk, first, (uint32_t)count, 1);
		if (error == 0)
			error = finish;
	}

	/* A synchronous write is durable when the device has flushed it. */
	durable = 0;
	if (write && total != 0 &&
	    (file_status_flags_get(file) & (O_SYNC | O_DSYNC)) != 0)
		durable = bio_flush(disk);

	/* Ends the exclusion and the admission, and frees the page list. */
	if (guarded)
		backing_mutation_end(&guard);
	if (admitted && claim != NULL)
		disk_admin_io_end(disk, claim);
	else if (admitted)
		disk_direct_end(token);
	if (pages != stack_pages)
		kern_free(pages);

	/* Reports a failed flush, else the bytes moved, else why nothing moved. */
	if (durable != 0)
		return -durable;
	if (total != 0 || error == 0)
		return (ssize_t)total;
	return -error;
}

/* Flushes the disk behind a block device file. */
static DEVFS_HIGH int
block_fsync(
	struct file *file)
{
	int error;

	/* A file whose disk is gone cannot be flushed. */
	if (file->f_data == NULL)
		return ENXIO;

	/* Flushes the disk. */
	if (file->f_block_claim != NULL) {
		error = disk_admin_io_begin(file->f_data, file->f_block_claim);
		if (error != 0)
			return error;
	}
	error = disk_sync(file->f_data);
	if (file->f_block_claim != NULL)
		disk_admin_io_end(file->f_data, file->f_block_claim);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes what the cache holds of a disk that is about to be reserved: once
 * the reservation's claim is made, the cache leaves the claimed blocks to the
 * owner and drops its own copies.  What the disk does not take is lost then,
 * which the log says; it must not keep a failing disk from being formatted.
 * Returns an error only for a disk in use and for a failure that passes.
 */
static DEVFS_HIGH int
block_write_cached(
	struct disk *disk)
{
	struct buf_left left;
	uint64_t lines;
	int passes;
	int error;

	/* A mounted volume's lines are the volume's to write. */
	error = mount_disk_writable_busy(disk);
	if (error != 0)
		return error;

	/* Writes them; most disks take them all. */
	error = buf_sync(disk);
	if (error == 0)
		return 0;

	/* A want of memory, say, may be over at the caller's next try. */
	passes = io_error_passes(error);
	if (passes)
		return error;

	/* A sync ends early on a failing disk: tries every line once more, for a bounded time. */
	buf_write_left(disk, BUF_LAST_WRITE_MS, &left);
	if (left.no_memory)
		return ENOMEM;

	/* Says what the disk did not take. */
	lines = buf_dirty_lines(disk);
	if (lines != 0) {
		kern_logf("disk: %s: %llu blocks of the cache that it had not taken are discarded, as it is reserved (error %d)\n",
			  disk->d_name,
			  (unsigned long long)lines,
			  error);
	}

	/* Succeeded: what is left is not to be kept. */
	return 0;
}

/* Acquires the raw claim and open gate together, or releases both on failure.
 * The caller holds f_lock, so descriptor I/O cannot race publication. */
static DEVFS_HIGH int
block_reserve(
	struct file *file,
	uintptr_t argument)
{
	struct kern_block_info expected;
	struct kern_block_info current;
	struct backing_claim *claim;
	struct disk *disk;
	int error;

	if ((file_status_flags_get(file) & O_ACCMODE) != O_RDWR)
		return EBADF;
	if (file->f_block_claim != NULL)
		return EBUSY;
	error = copyin(argument, &expected, sizeof(expected));
	if (error != 0)
		return error;
	disk = file->f_data;
	current = expected;
	error = disk_block_info(disk, &current);
	if (error != 0)
		return error;
	if (kern_memcmp(&current, &expected, sizeof(current)) != 0)
		return ESTALE;
	if (disk->d_media_backing != NULL || (disk->d_flags & DISK_FILE_BACKED) != 0 ||
	    (disk->d_parent != NULL && (disk->d_parent->d_parent != NULL ||
	    (disk->d_flags & DISK_PARTITION) == 0 ||
	    (disk->d_parent->d_flags & DISK_FILE_BACKED) != 0)))
		return EOPNOTSUPP;
	if ((disk->d_flags & DISK_READ_ONLY) != 0)
		return EROFS;

	/* Writes the cached data while the cache may still write these blocks. */
	error = block_write_cached(disk);
	if (error != 0)
		return error;

	/* The claim closes the writer race before the registry closes new opens. */
	error = backing_claim_prepare_disk(disk, 0, disk->d_block_count,
	    BACKING_CLAIM_ADMIN, &claim);
	if (error != 0)
		return error;
	error = disk_admin_begin(disk, claim);
	if (error != 0) {
		backing_claim_release(claim);
		return error;
	}
	/* Drop the cached aliases before any direct write; the cache writes none
	 * of the claimed blocks any more. */
	error = disk_admin_io_begin(disk, claim);
	if (error == 0) {
		error = buf_invalidate_disk(disk, 0);
		disk_admin_io_end(disk, claim);
	}
	if (error != 0) {
		disk_admin_end(disk, claim);
		backing_claim_release(claim);
		return error;
	}
	file->f_block_claim = claim;
	return 0;
}

/* Answers the block ioctls published to user programs and refuses the rest. */
static DEVFS_HIGH int
block_ioctl(
	struct file *file,
	unsigned long request,
	uintptr_t argument)
{
	struct block_identity identity;
	struct kern_block_info info;
	struct ucred *cred;
	int allowed;
	int error;

	/* Requires privilege before validating an administrative reload request. */
	if (request == BLKREREADPART || request == BLKRESERVE) {
		cred = cred_current_ref();
		allowed = cred_is_superuser(cred);
		cred_release(cred);
		if (!allowed)
			return EPERM;

		/* These administrative ioctls serialize with the description's I/O. */
		mutex_lock(&file->f_lock);
		if (request == BLKRESERVE) {
			error = block_reserve(file, argument);
		} else if (argument != 0) {
			error = EINVAL;
		} else if (file->f_block_claim != NULL) {
			error = disk_admin_io_begin(file->f_data, file->f_block_claim);
			if (error == 0) {
				error = partition_reload_claimed(file->f_data, file->f_block_claim);
				disk_admin_io_end(file->f_data, file->f_block_claim);
			}
		} else {
			error = partition_reload_claimed(file->f_data, file->f_block_claim);
		}
		mutex_unlock(&file->f_lock);
		return error;
	}

	/* Copies the versioned geometry query through the user-access boundary. */
	if (request == BLKGETINFO) {
		error = copyin(argument, &info, sizeof(info));
		if (error != 0)
			return error;
		error = disk_block_info(file->f_data, &info);
		if (error != 0)
			return error;
		error = copyout(&info, argument, sizeof(info));
		return error;
	}

	/* A file whose disk is gone answers nothing. */
	if (file->f_data == NULL)
		return ENXIO;

	/* Copies the identity out through the user-access boundary. */
	if (request == BLKGETIDENTITY) {
		if (argument == 0)
			return EFAULT;
		error = block_identity_get(file->f_data, &identity);
		if (error != 0)
			return error;
		error = copyout(&identity, argument, sizeof(identity));
		return error;
	}

	/*
	 * Refuses every other request.  The disk drivers' controls take kernel
	 * pointers and are for in-kernel callers only, so a caller's argument
	 * is never handed to them.
	 */
	return ENOTTY;
}

/* Builds the root and fixed directories of a new devfs mount. */
static DEVFS_HIGH int
devfs_mount_impl(
	struct mount *mountp)
{
	struct inode *input;
	struct inode *pts;
	struct inode *root;
	struct inode *shm;
	int error;

	root = NULL;
	shm = NULL;
	pts = NULL;
	input = NULL;

	/* Constructs every fixed directory before publishing the mount root. */
	error = inode_alloc(mountp, &root);
	if (error != 0)
		goto no_space;

	root->i_type = INODE_DIR;
	inode_set_number(root, 1);
	root->i_op = &devfs_inode_ops;
	root->i_fop = &devfs_directory_ops;
	root->i_linkcount = 1;
	root->i_mode = S_IFDIR | 0555U;
	root->i_flags = INODE_NOCACHE_CHILDREN;
	inode_touch(root, INODE_ATTR_ATIME | INODE_ATTR_MTIME | INODE_ATTR_CTIME);

	error = devfs_fixed_inode(root, DEVFS_SHM_INO, &shm);
	if (error != 0)
		goto no_space;

	error = devfs_fixed_inode(root, DEVFS_PTS_INO, &pts);
	if (error != 0)
		goto no_space;

	error = devfs_fixed_inode(root, DEVFS_INPUT_INO, &input);
	if (error != 0)
		goto no_space;

	/* Transfers root ownership and leaves fixed subdirs safely evictable. */
	root->i_flags |= INODE_ROOT;
	mountp->m_root = root;
	inode_release(shm);
	inode_release(pts);
	inode_release(input);

	/* Reports the mounted filesystem. */
	return 0;

no_space:
	devfs_release_inode(input);
	devfs_release_inode(pts);
	devfs_release_inode(shm);
	devfs_release_inode(root);

	/* Reports why an inode could not be had. */
	return error;
}

/* Describes the current synthesized namespace without a fixed inode quota. */
static DEVFS_HIGH int
devfs_statvfs(
	struct mount *mountp,
	struct statvfs *result)
{
	struct disk_info disks[DISK_MAX];
	unsigned indices[TTY_PTY_MAX];
	unsigned character_count;
	unsigned disk_count;
	unsigned terminal_count;
	int error;

	/* The synthesized namespace is shared by every devfs mount. */
	(void)mountp;

	/* Requires storage for the caller's filesystem description. */
	if (result == NULL)
		return EINVAL;

	/* Measures the existing device classes instead of an artificial capacity. */
	disk_count = 0;
	error = disk_registry_snapshot(disks, DISK_MAX, &disk_count);
	if (error != 0)
		return error;

	/* Samples live character devices and terminal nodes independently. */
	character_count = cdev_count();
	terminal_count = tty_pty_snapshot(
		indices,
		sizeof(indices) / sizeof(indices[0]));

	/* Reports no reserved free-inode pool for this synthesized filesystem. */
	kern_memset(result, 0, sizeof(*result));
	result->f_bsize = 1U;
	result->f_frsize = 1U;
	result->f_files = (fsfilcnt_t)character_count + disk_count +
		terminal_count + 4U;
	result->f_namemax = DEVFS_NAME_MAX - 1U;

	/* Succeeded: registration remains constrained by allocation, not a quota. */
	return 0;
}

/* Releases the cdev reference held by one devfs character inode. */
static void
devfs_cdev_release(
	void *data)
{
	cdev_release(data);
}

/* Marks an unpublished construction dead and drops its caller reference. */
static void
devfs_release_inode(
	struct inode *inode)
{
	/* Ignores an inode that was never allocated. */
	if (inode == NULL)
		return;

	/* A dead inode is not cached when its last reference goes. */
	inode->i_flags |= INODE_DEAD;
	inode_release(inode);
}
