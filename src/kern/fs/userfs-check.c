/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Validation of daemon-supplied userfs messages, directory entries and ioctl
 * arguments.
 *
 * All values arriving from a userfs daemon are copied into kernel memory once
 * and validated here before the filesystem uses them.  Every function is pure:
 * it takes no lock, allocates no memory and reads no global kernel state.
 */

#include <stddef.h>
#include <stdint.h>
#include <uapi/errno.h>
#include <uapi/types.h>
#include <uapi/userfs.h>

#include "kern/fs/userfs-check.h"

/* POSIX file type and permission masks carried in userfs_attr.mode and userfs_entry.type. */
#define USERFS_MODE_TYPE_MASK		0170000U
#define USERFS_MODE_REG			0100000U
#define USERFS_MODE_DIR			0040000U
#define USERFS_MODE_VALID_MASK		(USERFS_MODE_TYPE_MASK | 07777U)
#define USERFS_MODE_VISIBLE_MASK	(USERFS_MODE_TYPE_MASK | 0777U)

/* Bounds for attribute timestamps, block counts and directory record alignment. */
#define USERFS_NSEC_MAX			999999999U
#define USERFS_BLOCKS_MAX		((uint64_t)INT64_MAX / 512U)
#define USERFS_ENTRY_ALIGN		8U

/* Allowed mount flags, source-name byte bounds and statvfs block-size bounds. */
#define USERFS_MOUNT_FLAGS_MASK		(USERFS_MOUNT_READONLY | USERFS_MOUNT_NOEXEC)
#define USERFS_MOUNT_NAME_MIN_BYTE	0x21U
#define USERFS_MOUNT_NAME_MAX_BYTE	0x7eU
#define USERFS_SPACE_BLOCK_MIN		512U
#define USERFS_SPACE_BLOCK_MAX		1048576U

static int userfs_bytes_all_zero(const void *memory, size_t length);
static int userfs_check_range(uint64_t offset, uint64_t length, uint64_t size, uint64_t *end);

/*
 * Checks a single directory entry name returned by the daemon.
 *
 * A valid name is 1 to USERFS_NAME_MAX bytes long, contains neither '/' nor
 * NUL, and is neither "." nor "..".  Invalid names return EIO.
 */
int
userfs_check_name(
	const char *name,
	size_t length)
{
	size_t index;

	/* Refuses a missing name pointer. */
	if (name == NULL)
		return EIO;

	/* Refuses an empty name or one longer than the protocol limit. */
	if (length == 0U || length > USERFS_NAME_MAX)
		return EIO;

	/* Refuses the synthetic self directory name ".". */
	if (length == 1U && name[0] == '.')
		return EIO;

	/* Refuses the synthetic parent directory name "..". */
	if (length == 2U &&
	    name[0] == '.' &&
	    name[1] == '.')
		return EIO;

	/* Refuses embedded path separators and NUL bytes. */
	for (index = 0U; index < length; index++) {
		if (name[index] == '/' || name[index] == '\0')
			return EIO;
	}

	/* Succeeded: the name is valid for one directory component. */
	return 0;
}

/*
 * Checks a node attribute structure returned by the daemon.
 *
 * When expected_node is nonzero, attr->node must match it.  All fields are
 * checked against the protocol's version-1 limits, returning EIO on failure.
 */
int
userfs_check_attr(
	const struct userfs_attr *attr,
	uint64_t expected_node)
{
	uint32_t file_type;

	/* Refuses a missing attribute pointer. */
	if (attr == NULL)
		return EIO;

	/* Refuses the reserved node number 0. */
	if (attr->node == 0U)
		return EIO;

	/* Requires the returned node number to match when the caller expects a specific node. */
	if (expected_node != 0U && attr->node != expected_node)
		return EIO;

	/* Accepts only regular files and directories. */
	file_type = attr->mode & USERFS_MODE_TYPE_MASK;
	if (file_type != USERFS_MODE_REG && file_type != USERFS_MODE_DIR)
		return EIO;

	/* Refuses unknown mode bits outside the file type and standard 12-bit permissions. */
	if ((attr->mode & ~USERFS_MODE_VALID_MASK) != 0U)
		return EIO;

	/* Refuses file sizes that exceed a signed 64-bit byte offset. */
	if (attr->size > (uint64_t)INT64_MAX)
		return EIO;

	/* Refuses 512-byte block counts whose byte equivalent exceeds INT64_MAX. */
	if (attr->blocks > USERFS_BLOCKS_MAX)
		return EIO;

	/* Refuses out-of-range sub-second nanosecond fields while allowing any int64_t second. */
	if (attr->atime_nsec > USERFS_NSEC_MAX)
		return EIO;

	/* Refuses an out-of-range modification time nanosecond field. */
	if (attr->mtime_nsec > USERFS_NSEC_MAX)
		return EIO;

	/* Refuses an out-of-range status-change time nanosecond field. */
	if (attr->ctime_nsec > USERFS_NSEC_MAX)
		return EIO;

	/* Refuses undefined attribute flags in version 1. */
	if (attr->flags != 0U)
		return EIO;

	/* Refuses a nonzero reserved field. */
	if (attr->reserved != 0U)
		return EIO;

	/* Succeeded: all attribute fields satisfy the protocol limits. */
	return 0;
}

/*
 * Computes the effective VFS mode from a validated attribute record.
 *
 * Set-uid, set-gid and sticky bits are stripped so that only the file type
 * and 0777 permission bits survive.
 */
mode_t
userfs_attr_mode(
	const struct userfs_attr *attr)
{
	mode_t mode;

	/* Returns zero when no attribute record was provided. */
	if (attr == NULL)
		return 0;

	/* Strips set-id and sticky bits while keeping file type and rwx permissions. */
	mode = (mode_t)(attr->mode & USERFS_MODE_VISIBLE_MASK);

	/* Succeeded: reports the sanitized file mode. */
	return mode;
}

/*
 * Filters a daemon-supplied errno value against the protocol allowlist.
 *
 * Zero passes through as zero, ENOSYS is translated to EOPNOTSUPP, listed
 * error numbers pass through unchanged, and all other values become EIO.
 */
int
userfs_check_error(
	uint32_t error)
{
	/* Translates the daemon error number according to the protocol allowlist. */
	switch (error) {
	case 0U:
		return 0;
	case ENOSYS:
		return EOPNOTSUPP;
	case EPERM:
	case ENOENT:
	case EIO:
	case EACCES:
	case EEXIST:
	case ENOTDIR:
	case EISDIR:
	case EINVAL:
	case EFBIG:
	case ENOSPC:
	case EROFS:
	case ENAMETOOLONG:
	case ENOTEMPTY:
	case EDQUOT:
	case ESTALE:
	case EOPNOTSUPP:
	case EBUSY:
	case ENETUNREACH:
	case EHOSTUNREACH:
	case ETIMEDOUT:
	case ECANCELED:
		return (int)error;
	default:
		break;
	}

	/* Replaces every unlisted error number with EIO. */
	return EIO;
}

/*
 * Checks the wire shape of one reply record against the request kind.
 *
 * Structural mismatches return EINVAL so the daemon can retry the reply.
 * Attribute field values are not validated here; callers pass them to
 * userfs_check_attr() so bad metadata reports EIO to the requester.
 */
int
userfs_check_reply(
	const struct userfs_reply *reply,
	size_t given,
	uint32_t kind)
{
	int allows_descriptor;
	int allows_attr;
	int allows_flags;
	int allows_replaced;
	int attr_zero;

	/* Refuses a missing reply pointer. */
	if (reply == NULL)
		return EINVAL;

	/* Refuses a caller buffer length that does not match one reply record. */
	if (given != sizeof(*reply))
		return EINVAL;

	/* Refuses a reply whose declared size does not match the version-1 record size. */
	if (reply->size != sizeof(*reply))
		return EINVAL;

	/* Determines which reply fields are permitted for this request kind. */
	allows_descriptor = 0;
	allows_attr = 0;
	allows_flags = 0;
	allows_replaced = 0;
	switch (kind) {
	case USERFS_LOOKUP:
	case USERFS_GETATTR:
	case USERFS_SETATTR:
	case USERFS_CREATE:
	case USERFS_MKDIR:
	case USERFS_UNLINK:
	case USERFS_RMDIR:
		allows_attr = 1;
		break;
	case USERFS_OPENDIR:
		allows_descriptor = 1;
		break;
	case USERFS_OPEN:
		allows_descriptor = 1;
		allows_attr = 1;
		allows_flags = 1;
		break;
	case USERFS_FETCH:
	case USERFS_MODIFY:
	case USERFS_SYNC:
		break;
	case USERFS_RENAME:
		allows_attr = 1;
		allows_replaced = 1;
		break;
	default:
		return EINVAL;
	}

	/* Ignores all remaining payload fields when the reply reports an error. */
	if (reply->error != 0U)
		return 0;

	/* Refuses a nonzero first reserved field in a successful reply. */
	if (reply->reserved != 0U)
		return EINVAL;

	/* Refuses a nonzero trailing reserved field in a successful reply. */
	if (reply->reserved2 != 0U)
		return EINVAL;

	/* Requires a non-negative descriptor when expected, and -1 otherwise. */
	if (allows_descriptor != 0) {
		if (reply->descriptor < 0)
			return EINVAL;
	} else {
		if (reply->descriptor != -1)
			return EINVAL;
	}

	/* Permits USERFS_REPLY_PRESENT on OPEN replies and zero flags on all others. */
	if (allows_flags != 0) {
		if ((reply->flags & ~USERFS_REPLY_PRESENT) != 0U)
			return EINVAL;
	} else {
		if (reply->flags != 0U)
			return EINVAL;
	}

	/* Requires unused attribute bytes to be zero for kinds that carry no attributes. */
	if (allows_attr == 0) {
		attr_zero = userfs_bytes_all_zero(&reply->attr, sizeof(reply->attr));
		if (attr_zero == 0)
			return EINVAL;
	}

	/* Checks RENAME replacement fields, which must remain zero on other replies. */
	if (allows_replaced != 0) {
		if (reply->replaced == 0U && reply->replaced_nlink != 0U)
			return EINVAL;
	} else {
		if (reply->replaced != 0U)
			return EINVAL;

		/* Refuses a nonzero replaced link count on non-RENAME replies. */
		if (reply->replaced_nlink != 0U)
			return EINVAL;
	}

	/* Succeeded: the reply record matches the expected shape for this kind. */
	return 0;
}

/*
 * Checks one directory-list record at the expected byte position.
 *
 * Verifies bounds, alignment, header fields, entry name and zero padding
 * without reading past available bytes.  Malformed records return EIO.
 */
int
userfs_check_entry(
	const void *record,
	size_t available,
	uint64_t position,
	const struct userfs_entry **entry,
	const char **name)
{
	const struct userfs_entry *header;
	const unsigned char *raw;
	const char *entry_name;
	size_t alignment;
	uint32_t name_end;
	uint32_t expected_size;
	int name_error;
	int padding_zero;

	/* Refuses a missing record buffer. */
	if (record == NULL)
		return EIO;

	/* Refuses a buffer pointer that is not naturally aligned for the entry header. */
	alignment = _Alignof(struct userfs_entry);
	if (((uintptr_t)record & (alignment - 1U)) != 0U)
		return EIO;

	/* Refuses a buffer shorter than the fixed 32-byte entry header. */
	if (available < sizeof(*header))
		return EIO;

	/* Interprets the leading bytes as the entry header. */
	header = (const struct userfs_entry *)record;
	raw = (const unsigned char *)record;

	/* Refuses a record size smaller than the fixed header. */
	if (header->size < sizeof(*header))
		return EIO;

	/* Refuses a record size that is not a multiple of 8 bytes. */
	if ((header->size & (USERFS_ENTRY_ALIGN - 1U)) != 0U)
		return EIO;

	/* Refuses a record whose declared size extends beyond available bytes. */
	if ((size_t)header->size > available)
		return EIO;

	/* Version 1 places the name immediately after the 32-byte header. */
	if (header->name_offset != sizeof(*header))
		return EIO;

	/* Bounds name_length before adding it to name_offset. */
	if (header->name_length == 0U || header->name_length > USERFS_NAME_MAX)
		return EIO;

	/* Requires size to equal name_offset + name_length rounded up to 8 bytes. */
	name_end = header->name_offset + header->name_length;
	expected_size = (name_end + (USERFS_ENTRY_ALIGN - 1U)) & ~(USERFS_ENTRY_ALIGN - 1U);
	if (header->size != expected_size)
		return EIO;

	/* Requires the stored file offset to match the caller's read position. */
	if (header->position != position)
		return EIO;

	/* Refuses the invalid node number 0. */
	if (header->node == 0U)
		return EIO;

	/* Permits only regular files and directories in directory listings. */
	if (header->type != USERFS_MODE_REG && header->type != USERFS_MODE_DIR)
		return EIO;

	/* Validates the component name stored after the header. */
	entry_name = (const char *)(raw + header->name_offset);
	name_error = userfs_check_name(entry_name, (size_t)header->name_length);
	if (name_error != 0)
		return name_error;

	/* Requires every padding byte between the name and the end of the record to be zero. */
	padding_zero = userfs_bytes_all_zero(raw + name_end, (size_t)(header->size - name_end));
	if (padding_zero == 0)
		return EIO;

	/* Returns the validated header pointer when requested by the caller. */
	if (entry != NULL)
		*entry = header;

	/* Returns the validated name pointer when requested by the caller. */
	if (name != NULL)
		*name = entry_name;

	/* Succeeded: the directory entry record is well-formed. */
	return 0;
}

/*
 * Checks a userfs_buffer descriptor passed to RECEIVE or REPLY.
 *
 * Rejects nonzero reserved fields and invalid lengths with EINVAL, and
 * rejects 64-bit user addresses that do not fit in a pointer with EFAULT.
 */
int
userfs_check_buffer(
	const struct userfs_buffer *buffer,
	int is_receive)
{
	/* Refuses a missing buffer descriptor pointer. */
	if (buffer == NULL)
		return EINVAL;

	/* Refuses a nonzero reserved field. */
	if (buffer->reserved != 0U)
		return EINVAL;

	/* Checks the buffer length against the requirement of RECEIVE or REPLY. */
	if (is_receive != 0) {
		if (buffer->length < USERFS_MESSAGE_MAX)
			return EINVAL;
	} else {
		if (buffer->length != sizeof(struct userfs_reply))
			return EINVAL;
	}

	/* Prevents upper-bit truncation of 64-bit addresses on 32-bit platforms. */
	if (buffer->address > (uint64_t)UINTPTR_MAX)
		return EFAULT;

	/* Succeeded: the buffer descriptor is valid for the ioctl. */
	return 0;
}

/*
 * Checks a byte range for USERFS_IOC_FILL with daemon memory (address != 0).
 *
 * Enforces the USERFS_FILL_MAX per-call cap, unit alignment, EOF bounds and
 * addition overflow protection, storing the range end in *end on success.
 */
int
userfs_check_fill(
	uint64_t offset,
	uint64_t length,
	uint64_t size,
	uint64_t *end)
{
	int error;

	/* Refuses an empty fill or one larger than the per-call copy limit. */
	if (length == 0U || length > USERFS_FILL_MAX)
		return EINVAL;

	/* Checks overflow, unit alignment and EOF bounds. */
	error = userfs_check_range(offset, length, size, end);
	if (error != 0)
		return error;

	/* Succeeded: the fill range is valid. */
	return 0;
}

/*
 * Checks a byte range for USERFS_IOC_FILL with address == 0.
 *
 * Applies the same alignment, overflow and EOF checks as userfs_check_fill()
 * without capping length at USERFS_FILL_MAX.
 */
int
userfs_check_present(
	uint64_t offset,
	uint64_t length,
	uint64_t size,
	uint64_t *end)
{
	int error;

	/* Checks nonzero length, overflow, unit alignment and EOF bounds. */
	error = userfs_check_range(offset, length, size, end);
	if (error != 0)
		return error;

	/* Succeeded: the already-present range is valid. */
	return 0;
}

/*
 * Checks a userfs_mount request structure.
 *
 * Checks version first (returning EPROTONOSUPPORT on mismatch), then checks
 * flags, reserved fields and the mount source name, leaving features unchecked.
 */
int
userfs_check_mount(
	const struct userfs_mount *mount)
{
	size_t index;
	size_t reserved_count;
	unsigned char byte;

	/* Refuses a missing mount request pointer. */
	if (mount == NULL)
		return EINVAL;

	/* Reports a protocol version mismatch before inspecting any other fields. */
	if (mount->version != USERFS_VERSION)
		return EPROTONOSUPPORT;

	/* Refuses unknown mount flags. */
	if ((mount->flags & ~USERFS_MOUNT_FLAGS_MASK) != 0U)
		return EINVAL;

	/* Refuses a nonzero first reserved field. */
	if (mount->reserved != 0U)
		return EINVAL;

	/* Refuses any nonzero element in the trailing reserved array. */
	reserved_count = sizeof(mount->reserved2) / sizeof(mount->reserved2[0]);
	for (index = 0U; index < reserved_count; index++) {
		if (mount->reserved2[index] != 0U)
			return EINVAL;
	}

	/* Verifies that name is NUL-terminated and uses only printable non-space ASCII bytes. */
	for (index = 0U; index < sizeof(mount->name); index++) {
		byte = (unsigned char)mount->name[index];
		if (byte == 0U)
			break;

		/* Refuses spaces, control characters, DEL and non-ASCII bytes. */
		if (byte < USERFS_MOUNT_NAME_MIN_BYTE || byte > USERFS_MOUNT_NAME_MAX_BYTE)
			return EINVAL;
	}

	/* Refuses an empty mount source name. */
	if (index == 0U)
		return EINVAL;

	/* Refuses a mount source name that lacks a terminating NUL byte. */
	if (index == sizeof(mount->name))
		return EINVAL;

	/* Refuses a mount source name beginning with '/' so it cannot mimic a device path. */
	if (mount->name[0] == '/')
		return EINVAL;

	/* Succeeded: the mount parameters are valid. */
	return 0;
}

/*
 * Checks filesystem capacity figures passed to USERFS_IOC_SPACE.
 *
 * Requires block_size to be a power of two between 512 and 1048576, free
 * counts not to exceed totals, and blocks * block_size not to exceed INT64_MAX.
 */
int
userfs_check_space(
	const struct userfs_space *space)
{
	uint64_t max_blocks;

	/* Refuses a missing space structure pointer. */
	if (space == NULL)
		return EINVAL;

	/* Refuses block sizes outside the supported 512-byte to 1-MiB range. */
	if (space->block_size < USERFS_SPACE_BLOCK_MIN || space->block_size > USERFS_SPACE_BLOCK_MAX)
		return EINVAL;

	/* Refuses block sizes that are not a power of two. */
	if ((space->block_size & (space->block_size - 1U)) != 0U)
		return EINVAL;

	/* Refuses block counts whose total byte size would overflow or exceed INT64_MAX. */
	max_blocks = (uint64_t)INT64_MAX / space->block_size;
	if (space->blocks > max_blocks)
		return EINVAL;

	/* Refuses a free block count larger than the total block count. */
	if (space->blocks_free > space->blocks)
		return EINVAL;

	/* Refuses a free node count larger than the total node count. */
	if (space->nodes_free > space->nodes)
		return EINVAL;

	/* Succeeded: the filesystem capacity figures are valid. */
	return 0;
}

/* Checks whether every byte in memory[0..length - 1] is zero. */
static int
userfs_bytes_all_zero(
	const void *memory,
	size_t length)
{
	const unsigned char *bytes;
	size_t index;

	/* Scans every byte and stops on the first nonzero value. */
	bytes = (const unsigned char *)memory;
	for (index = 0U; index < length; index++) {
		if (bytes[index] != 0U)
			return 0;
	}

	/* Succeeded: every byte in the region is zero. */
	return 1;
}

/* Checks shared alignment, overflow and EOF bounds for fill and present ranges. */
static int
userfs_check_range(
	uint64_t offset,
	uint64_t length,
	uint64_t size,
	uint64_t *end)
{
	uint64_t range_end;

	/* Refuses a zero-length range. */
	if (length == 0U)
		return EINVAL;

	/* Refuses a range starting at or beyond EOF. */
	if (offset >= size)
		return EINVAL;

	/* Refuses an offset that does not begin on a USERFS_UNIT boundary. */
	if ((offset % USERFS_UNIT) != 0U)
		return EINVAL;

	/* Refuses an addition that would overflow uint64_t. */
	if (length > UINT64_MAX - offset)
		return EINVAL;

	/* Computes the exclusive end offset after overflow has been ruled out. */
	range_end = offset + length;

	/* Refuses a range that extends past the file's size. */
	if (range_end > size)
		return EINVAL;

	/* Requires the range to end either on a unit boundary or at exact EOF. */
	if (range_end != size && (range_end % USERFS_UNIT) != 0U)
		return EINVAL;

	/* Returns the validated exclusive end offset when requested. */
	if (end != NULL)
		*end = range_end;

	/* Succeeded: the byte range satisfies all bounds and alignment rules. */
	return 0;
}
