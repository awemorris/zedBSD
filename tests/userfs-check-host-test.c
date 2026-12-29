/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit and fuzz tests for the userfs UAPI layout and pure validation
 * helpers in src/kern/fs/userfs-check.c.
 *
 * Verifies every ABI size, field offset and ioctl encoded size, exercises
 * every boundary condition of all eleven validation functions, checks every
 * error number from 0 through 300 against the protocol allowlist, and feeds
 * over one million deterministic pseudo-random bytes into userfs_check_entry()
 * and userfs_check_reply() using exact-sized heap allocations.
 */

#define _XOPEN_SOURCE 700

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <uapi/userfs.h>

#include "kern/fs/userfs-check.h"

/* Size of the deterministic pseudo-random byte pool and fuzz trial counts. */
#define FUZZ_POOL_BYTES		1048576U
#define FUZZ_ENTRY_TRIALS	500000U
#define FUZZ_REPLY_TRIALS	500000U
#define FUZZ_ENTRY_MAX_LEN	320U
#define FUZZ_FRESH_TRIALS	2000U

/* Extracts the argument byte size encoded in a BSD or x86 Linux ioctl number. */
#define IOCTL_ENCODED_SIZE(number)	(((unsigned long)(number) >> 16) & 0x1fffUL)

/* Total number of individual assertions evaluated during the test run. */
static uint64_t check_count;

/* Total number of assertions that failed during the test run. */
static uint64_t failure_count;

/* State of the deterministic pseudo-random generator used for fuzz inputs. */
static uint64_t prng_state;

static void check_int(int actual, int expected, const char *label);
static void check_u64(uint64_t actual, uint64_t expected, const char *label);
static void check_size(size_t actual, size_t expected, const char *label);
static void check_ptr(const void *actual, const void *expected, const char *label);
static void check_true(int condition, const char *label);
static uint64_t prng_next(void);
static void fill_valid_attr(struct userfs_attr *attr);
static void fill_valid_reply(struct userfs_reply *reply, uint32_t kind);
static void fill_valid_entry(unsigned char *buffer, size_t capacity, uint64_t position, uint64_t node, uint32_t type, const char *name, size_t name_length);
static void fill_valid_mount(struct userfs_mount *mount);
static void fill_valid_space(struct userfs_space *space);
static int expected_mapped_error(uint32_t error);
static void test_abi_layout(void);
static void test_check_name(void);
static void test_check_attr_and_mode(void);
static void test_check_error(void);
static void test_check_reply(void);
static void test_check_entry(void);
static void test_check_buffer(void);
static void test_check_fill_and_present(void);
static void test_check_mount(void);
static void test_check_space(void);
static void test_fuzz_entry_and_reply(void);

/*
 * Runs every validation and fuzz suite and reports total checks and status.
 */
int
main(void)
{
	/* Initializes global counters and the fixed fuzz seed. */
	check_count = 0U;
	failure_count = 0U;
	prng_state = 0x5553455246533032ULL;

	/* Verifies structure sizes, field offsets and ioctl encoded sizes. */
	test_abi_layout();

	/* Exercises every validation function on in-range and out-of-range inputs. */
	test_check_name();
	test_check_attr_and_mode();
	test_check_error();
	test_check_reply();
	test_check_entry();
	test_check_buffer();
	test_check_fill_and_present();
	test_check_mount();
	test_check_space();

	/* Feeds one million deterministic random bytes to entry and reply checkers. */
	test_fuzz_entry_and_reply();

	/* Prints the total number of comparisons evaluated by the test. */
	printf("checks: %llu\n", (unsigned long long)check_count);

	/* Reports overall failure when any assertion failed. */
	if (failure_count != 0U) {
		printf("userfs-check-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: every assertion and fuzz check passed. */
	printf("userfs-check-host-test: PASS\n");
	return 0;
}

/* Records one signed integer comparison. */
static void
check_int(
	int actual,
	int expected,
	const char *label)
{
	/* Counts every evaluated comparison. */
	check_count++;

	/* Reports a mismatch while continuing so all failures surface together. */
	if (actual != expected) {
		printf("FAIL %s: got %d, expected %d\n", label, actual, expected);
		failure_count++;
	}
}

/* Records one 64-bit unsigned integer comparison. */
static void
check_u64(
	uint64_t actual,
	uint64_t expected,
	const char *label)
{
	/* Counts every evaluated comparison. */
	check_count++;

	/* Reports a mismatch with both values formatted in hexadecimal and decimal. */
	if (actual != expected) {
		printf("FAIL %s: got %llu, expected %llu\n",
		       label,
		       (unsigned long long)actual,
		       (unsigned long long)expected);
		failure_count++;
	}
}

/* Records one size_t comparison. */
static void
check_size(
	size_t actual,
	size_t expected,
	const char *label)
{
	/* Counts every evaluated comparison. */
	check_count++;

	/* Reports a size mismatch. */
	if (actual != expected) {
		printf("FAIL %s: got %zu, expected %zu\n", label, actual, expected);
		failure_count++;
	}
}

/* Records one pointer equality comparison. */
static void
check_ptr(
	const void *actual,
	const void *expected,
	const char *label)
{
	/* Counts every evaluated comparison. */
	check_count++;

	/* Reports a pointer mismatch. */
	if (actual != expected) {
		printf("FAIL %s: pointer mismatch\n", label);
		failure_count++;
	}
}

/* Records one boolean invariant check. */
static void
check_true(
	int condition,
	const char *label)
{
	/* Counts every evaluated comparison. */
	check_count++;

	/* Reports a violated invariant. */
	if (condition == 0) {
		printf("FAIL %s\n", label);
		failure_count++;
	}
}

/* Advances the xorshift64* generator and returns the next 64-bit word. */
static uint64_t
prng_next(void)
{
	uint64_t value;

	/* Mixes the 64-bit state with xorshift64* transitions. */
	value = prng_state;
	value ^= value >> 12;
	value ^= value << 25;
	value ^= value >> 27;
	prng_state = value;

	/* Succeeded: returns a scrambled 64-bit pseudo-random value. */
	return value * 2685821657736338717ULL;
}

/* Populates a valid baseline struct userfs_attr for single-field mutation tests. */
static void
fill_valid_attr(
	struct userfs_attr *attr)
{
	/* Clears all fields and sets valid regular-file metadata. */
	memset(attr, 0, sizeof(*attr));
	attr->node = 42U;
	attr->size = 4096U;
	attr->blocks = 8U;
	attr->atime = 1700000000LL;
	attr->mtime = 1700000100LL;
	attr->ctime = 1700000200LL;
	attr->atime_nsec = 123456789U;
	attr->mtime_nsec = 987654321U;
	attr->ctime_nsec = 0U;
	attr->mode = S_IFREG | 0644U;
	attr->nlink = 1U;
	attr->flags = 0U;
	attr->reserved = 0U;
}

/* Populates a valid baseline successful reply for the specified request kind. */
static void
fill_valid_reply(
	struct userfs_reply *reply,
	uint32_t kind)
{
	/* Clears every byte and sets the common record header and default descriptor. */
	memset(reply, 0, sizeof(*reply));
	reply->size = (uint32_t)sizeof(*reply);
	reply->error = 0U;
	reply->id = 7U;
	reply->descriptor = -1;

	/* Fills only the fields permitted for this request kind. */
	switch (kind) {
	case USERFS_LOOKUP:
	case USERFS_GETATTR:
	case USERFS_SETATTR:
	case USERFS_CREATE:
	case USERFS_MKDIR:
	case USERFS_UNLINK:
	case USERFS_RMDIR:
		fill_valid_attr(&reply->attr);
		break;
	case USERFS_OPENDIR:
		reply->descriptor = 3;
		break;
	case USERFS_OPEN:
		reply->descriptor = 4;
		reply->flags = USERFS_REPLY_PRESENT;
		fill_valid_attr(&reply->attr);
		break;
	case USERFS_FETCH:
	case USERFS_MODIFY:
	case USERFS_SYNC:
		break;
	case USERFS_RENAME:
		fill_valid_attr(&reply->attr);
		reply->replaced = 99U;
		reply->replaced_nlink = 0U;
		break;
	default:
		break;
	}
}

/* Builds one valid 8-byte-aligned directory entry record in buffer. */
static void
fill_valid_entry(
	unsigned char *buffer,
	size_t capacity,
	uint64_t position,
	uint64_t node,
	uint32_t type,
	const char *name,
	size_t name_length)
{
	struct userfs_entry header;
	uint32_t record_size;

	/* Clears the destination buffer so all padding bytes start at zero. */
	memset(buffer, 0, capacity);

	/* Computes the aligned record size and populates the fixed header. */
	record_size = ((uint32_t)sizeof(header) + (uint32_t)name_length + 7U) & ~7U;
	header.position = position;
	header.node = node;
	header.size = record_size;
	header.type = type;
	header.name_offset = (uint32_t)sizeof(header);
	header.name_length = (uint32_t)name_length;

	/* Writes the header and name bytes into the destination buffer. */
	memcpy(buffer, &header, sizeof(header));
	memcpy(buffer + sizeof(header), name, name_length);
}

/* Populates a valid baseline struct userfs_mount. */
static void
fill_valid_mount(
	struct userfs_mount *mount)
{
	/* Clears reserved words and sets valid version, flags and source name. */
	memset(mount, 0, sizeof(*mount));
	mount->version = USERFS_VERSION;
	mount->flags = 0U;
	mount->directory = 3;
	mount->features = 0U;
	memcpy(mount->name, "cloud", 6U);
}

/* Populates a valid baseline struct userfs_space. */
static void
fill_valid_space(
	struct userfs_space *space)
{
	/* Sets a valid power-of-two block size and consistent total and free counts. */
	memset(space, 0, sizeof(*space));
	space->block_size = 4096U;
	space->blocks = 100000U;
	space->blocks_free = 50000U;
	space->nodes = 10000U;
	space->nodes_free = 2500U;
}

/* Computes the hand-specified expected output of userfs_check_error(). */
static int
expected_mapped_error(
	uint32_t error)
{
	/* Returns the exact allowlisted mapping specified by the UAPI contract. */
	if (error == 0U)
		return 0;

	/* ENOSYS is mapped to EOPNOTSUPP for callers. */
	if (error == (uint32_t)ENOSYS)
		return EOPNOTSUPP;

	/* Lists the remaining 21 permitted error numbers that pass through unchanged. */
	if (error == (uint32_t)EPERM ||
	    error == (uint32_t)ENOENT ||
	    error == (uint32_t)EIO ||
	    error == (uint32_t)EACCES ||
	    error == (uint32_t)EEXIST ||
	    error == (uint32_t)ENOTDIR ||
	    error == (uint32_t)EISDIR ||
	    error == (uint32_t)EINVAL ||
	    error == (uint32_t)EFBIG ||
	    error == (uint32_t)ENOSPC ||
	    error == (uint32_t)EROFS ||
	    error == (uint32_t)ENAMETOOLONG ||
	    error == (uint32_t)ENOTEMPTY ||
	    error == (uint32_t)EDQUOT ||
	    error == (uint32_t)ESTALE ||
	    error == (uint32_t)EOPNOTSUPP ||
	    error == (uint32_t)EBUSY ||
	    error == (uint32_t)ENETUNREACH ||
	    error == (uint32_t)EHOSTUNREACH ||
	    error == (uint32_t)ETIMEDOUT ||
	    error == (uint32_t)ECANCELED) {
		return (int)error;
	}

	/* Every unlisted error number becomes EIO. */
	return EIO;
}

/* Verifies every ABI struct size, all 63 field offsets and all 5 ioctl sizes. */
static void
test_abi_layout(void)
{
	/* Verifies POSIX mode constants match the octal values assumed by the protocol. */
	check_u64((uint64_t)S_IFMT, 0170000U, "S_IFMT");
	check_u64((uint64_t)S_IFREG, 0100000U, "S_IFREG");
	check_u64((uint64_t)S_IFDIR, 0040000U, "S_IFDIR");
	check_u64((uint64_t)S_ISUID, 0004000U, "S_ISUID");
	check_u64((uint64_t)S_ISGID, 0002000U, "S_ISGID");
	check_u64((uint64_t)S_ISVTX, 0001000U, "S_ISVTX");

	/* Verifies all 8 structure sizes. */
	check_size(sizeof(struct userfs_attr), 80U, "sizeof(userfs_attr)");
	check_size(sizeof(struct userfs_request), 160U, "sizeof(userfs_request)");
	check_size(sizeof(struct userfs_reply), 128U, "sizeof(userfs_reply)");
	check_size(sizeof(struct userfs_entry), 32U, "sizeof(userfs_entry)");
	check_size(sizeof(struct userfs_mount), 96U, "sizeof(userfs_mount)");
	check_size(sizeof(struct userfs_buffer), 16U, "sizeof(userfs_buffer)");
	check_size(sizeof(struct userfs_fill), 32U, "sizeof(userfs_fill)");
	check_size(sizeof(struct userfs_space), 40U, "sizeof(userfs_space)");

	/* Verifies all 13 offsets of struct userfs_attr. */
	check_size(offsetof(struct userfs_attr, node), 0U, "attr.node");
	check_size(offsetof(struct userfs_attr, size), 8U, "attr.size");
	check_size(offsetof(struct userfs_attr, blocks), 16U, "attr.blocks");
	check_size(offsetof(struct userfs_attr, atime), 24U, "attr.atime");
	check_size(offsetof(struct userfs_attr, mtime), 32U, "attr.mtime");
	check_size(offsetof(struct userfs_attr, ctime), 40U, "attr.ctime");
	check_size(offsetof(struct userfs_attr, atime_nsec), 48U, "attr.atime_nsec");
	check_size(offsetof(struct userfs_attr, mtime_nsec), 52U, "attr.mtime_nsec");
	check_size(offsetof(struct userfs_attr, ctime_nsec), 56U, "attr.ctime_nsec");
	check_size(offsetof(struct userfs_attr, mode), 60U, "attr.mode");
	check_size(offsetof(struct userfs_attr, nlink), 64U, "attr.nlink");
	check_size(offsetof(struct userfs_attr, flags), 68U, "attr.flags");
	check_size(offsetof(struct userfs_attr, reserved), 72U, "attr.reserved");

	/* Verifies all 15 offsets of struct userfs_request. */
	check_size(offsetof(struct userfs_request, size), 0U, "request.size");
	check_size(offsetof(struct userfs_request, kind), 4U, "request.kind");
	check_size(offsetof(struct userfs_request, id), 8U, "request.id");
	check_size(offsetof(struct userfs_request, node), 16U, "request.node");
	check_size(offsetof(struct userfs_request, node2), 24U, "request.node2");
	check_size(offsetof(struct userfs_request, content), 32U, "request.content");
	check_size(offsetof(struct userfs_request, offset), 40U, "request.offset");
	check_size(offsetof(struct userfs_request, length), 48U, "request.length");
	check_size(offsetof(struct userfs_request, flags), 56U, "request.flags");
	check_size(offsetof(struct userfs_request, mode), 60U, "request.mode");
	check_size(offsetof(struct userfs_request, name_offset), 64U, "request.name_offset");
	check_size(offsetof(struct userfs_request, name_length), 68U, "request.name_length");
	check_size(offsetof(struct userfs_request, name2_offset), 72U, "request.name2_offset");
	check_size(offsetof(struct userfs_request, name2_length), 76U, "request.name2_length");
	check_size(offsetof(struct userfs_request, attr), 80U, "request.attr");

	/* Verifies all 10 offsets of struct userfs_reply. */
	check_size(offsetof(struct userfs_reply, size), 0U, "reply.size");
	check_size(offsetof(struct userfs_reply, error), 4U, "reply.error");
	check_size(offsetof(struct userfs_reply, id), 8U, "reply.id");
	check_size(offsetof(struct userfs_reply, descriptor), 16U, "reply.descriptor");
	check_size(offsetof(struct userfs_reply, flags), 20U, "reply.flags");
	check_size(offsetof(struct userfs_reply, reserved), 24U, "reply.reserved");
	check_size(offsetof(struct userfs_reply, attr), 32U, "reply.attr");
	check_size(offsetof(struct userfs_reply, replaced), 112U, "reply.replaced");
	check_size(offsetof(struct userfs_reply, replaced_nlink), 120U, "reply.replaced_nlink");
	check_size(offsetof(struct userfs_reply, reserved2), 124U, "reply.reserved2");

	/* Verifies all 6 offsets of struct userfs_entry. */
	check_size(offsetof(struct userfs_entry, position), 0U, "entry.position");
	check_size(offsetof(struct userfs_entry, node), 8U, "entry.node");
	check_size(offsetof(struct userfs_entry, size), 16U, "entry.size");
	check_size(offsetof(struct userfs_entry, type), 20U, "entry.type");
	check_size(offsetof(struct userfs_entry, name_offset), 24U, "entry.name_offset");
	check_size(offsetof(struct userfs_entry, name_length), 28U, "entry.name_length");

	/* Verifies all 7 offsets of struct userfs_mount. */
	check_size(offsetof(struct userfs_mount, version), 0U, "mount.version");
	check_size(offsetof(struct userfs_mount, flags), 4U, "mount.flags");
	check_size(offsetof(struct userfs_mount, directory), 8U, "mount.directory");
	check_size(offsetof(struct userfs_mount, reserved), 12U, "mount.reserved");
	check_size(offsetof(struct userfs_mount, features), 16U, "mount.features");
	check_size(offsetof(struct userfs_mount, name), 24U, "mount.name");
	check_size(offsetof(struct userfs_mount, reserved2), 56U, "mount.reserved2");

	/* Verifies all 3 offsets of struct userfs_buffer. */
	check_size(offsetof(struct userfs_buffer, address), 0U, "buffer.address");
	check_size(offsetof(struct userfs_buffer, length), 8U, "buffer.length");
	check_size(offsetof(struct userfs_buffer, reserved), 12U, "buffer.reserved");

	/* Verifies all 4 offsets of struct userfs_fill. */
	check_size(offsetof(struct userfs_fill, content), 0U, "fill.content");
	check_size(offsetof(struct userfs_fill, offset), 8U, "fill.offset");
	check_size(offsetof(struct userfs_fill, length), 16U, "fill.length");
	check_size(offsetof(struct userfs_fill, address), 24U, "fill.address");

	/* Verifies all 5 offsets of struct userfs_space. */
	check_size(offsetof(struct userfs_space, block_size), 0U, "space.block_size");
	check_size(offsetof(struct userfs_space, blocks), 8U, "space.blocks");
	check_size(offsetof(struct userfs_space, blocks_free), 16U, "space.blocks_free");
	check_size(offsetof(struct userfs_space, nodes), 24U, "space.nodes");
	check_size(offsetof(struct userfs_space, nodes_free), 32U, "space.nodes_free");

	/* Verifies the argument size encoded inside each of the 5 ioctl numbers. */
	check_u64(IOCTL_ENCODED_SIZE(USERFS_IOC_MOUNT), 96U, "IOC_MOUNT size");
	check_u64(IOCTL_ENCODED_SIZE(USERFS_IOC_RECEIVE), 16U, "IOC_RECEIVE size");
	check_u64(IOCTL_ENCODED_SIZE(USERFS_IOC_REPLY), 16U, "IOC_REPLY size");
	check_u64(IOCTL_ENCODED_SIZE(USERFS_IOC_FILL), 32U, "IOC_FILL size");
	check_u64(IOCTL_ENCODED_SIZE(USERFS_IOC_SPACE), 40U, "IOC_SPACE size");
}

/* Exercises all boundary cases of userfs_check_name(). */
static void
test_check_name(void)
{
	char long_name[260];
	int result;

	/* Rejects NULL and zero-length names. */
	result = userfs_check_name(NULL, 1U);
	check_int(result, EIO, "name NULL");

	result = userfs_check_name("a", 0U);
	check_int(result, EIO, "name empty");

	/* Rejects "." and ".." while accepting nearby valid names. */
	result = userfs_check_name(".", 1U);
	check_int(result, EIO, "name dot");

	result = userfs_check_name("..", 2U);
	check_int(result, EIO, "name dotdot");

	result = userfs_check_name("...", 3U);
	check_int(result, 0, "name dotdotdot");

	result = userfs_check_name(".a", 2U);
	check_int(result, 0, "name .a");

	result = userfs_check_name("a.", 2U);
	check_int(result, 0, "name a.");

	result = userfs_check_name("a", 1U);
	check_int(result, 0, "name single char");

	/* Rejects '/' and NUL at any position in the name. */
	result = userfs_check_name("/", 1U);
	check_int(result, EIO, "name slash only");

	result = userfs_check_name("/abc", 4U);
	check_int(result, EIO, "name leading slash");

	result = userfs_check_name("ab/c", 4U);
	check_int(result, EIO, "name middle slash");

	result = userfs_check_name("abc/", 4U);
	check_int(result, EIO, "name trailing slash");

	result = userfs_check_name("\0abc", 4U);
	check_int(result, EIO, "name leading NUL");

	result = userfs_check_name("ab\0c", 4U);
	check_int(result, EIO, "name middle NUL");

	result = userfs_check_name("abc\0", 4U);
	check_int(result, EIO, "name trailing NUL");

	/* Tests the exact 255/256 length boundary and arbitrary non-ASCII bytes. */
	memset(long_name, 'x', sizeof(long_name));
	long_name[0] = ' ';
	long_name[127] = (char)0x80;
	long_name[254] = (char)0xff;

	result = userfs_check_name(long_name, 255U);
	check_int(result, 0, "name 255 bytes");

	result = userfs_check_name(long_name, 256U);
	check_int(result, EIO, "name 256 bytes");

	/* Tests '/' and NUL at the very last byte of a 255-byte name. */
	long_name[254] = '/';
	result = userfs_check_name(long_name, 255U);
	check_int(result, EIO, "name 255 trailing slash");

	long_name[254] = '\0';
	result = userfs_check_name(long_name, 255U);
	check_int(result, EIO, "name 255 trailing NUL");
}

/* Exercises every field boundary of userfs_check_attr() and userfs_attr_mode(). */
static void
test_check_attr_and_mode(void)
{
	struct userfs_attr attr;
	mode_t mode;
	int result;

	/* Rejects a NULL attribute pointer. */
	result = userfs_check_attr(NULL, 0U);
	check_int(result, EIO, "attr NULL");

	/* Verifies the baseline regular file and expected_node matching. */
	fill_valid_attr(&attr);
	result = userfs_check_attr(&attr, 0U);
	check_int(result, 0, "attr baseline expected 0");

	result = userfs_check_attr(&attr, 42U);
	check_int(result, 0, "attr baseline expected match");

	result = userfs_check_attr(&attr, 43U);
	check_int(result, EIO, "attr expected mismatch");

	/* Rejects node 0 regardless of expected_node. */
	fill_valid_attr(&attr);
	attr.node = 0U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr node 0 expected 0");

	result = userfs_check_attr(&attr, 1U);
	check_int(result, EIO, "attr node 0 expected 1");

	/* Accepts UINT64_MAX node number. */
	fill_valid_attr(&attr);
	attr.node = UINT64_MAX;
	result = userfs_check_attr(&attr, UINT64_MAX);
	check_int(result, 0, "attr node UINT64_MAX");

	/* Checks allowed and disallowed file types and extra mode bits. */
	fill_valid_attr(&attr);
	attr.mode = S_IFDIR | 07777U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, 0, "attr dir 07777");

	fill_valid_attr(&attr);
	attr.mode = S_IFREG | 07777U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, 0, "attr reg 07777");

	fill_valid_attr(&attr);
	attr.mode = S_IFLNK | 0777U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr symlink rejected");

	fill_valid_attr(&attr);
	attr.mode = S_IFCHR | 0666U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr chr rejected");

	fill_valid_attr(&attr);
	attr.mode = S_IFBLK | 0666U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr blk rejected");

	fill_valid_attr(&attr);
	attr.mode = S_IFIFO | 0666U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr fifo rejected");

	fill_valid_attr(&attr);
	attr.mode = S_IFSOCK | 0666U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr sock rejected");

	fill_valid_attr(&attr);
	attr.mode = 0644U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr zero type rejected");

	fill_valid_attr(&attr);
	attr.mode = S_IFREG | 0644U | 0x00010000U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr mode bit 16 rejected");

	fill_valid_attr(&attr);
	attr.mode = S_IFDIR | 0755U | 0x80000000U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr mode bit 31 rejected");

	/* Checks size boundaries at 0, INT64_MAX and INT64_MAX + 1. */
	fill_valid_attr(&attr);
	attr.size = 0U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, 0, "attr size 0");

	fill_valid_attr(&attr);
	attr.size = (uint64_t)INT64_MAX;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, 0, "attr size INT64_MAX");

	fill_valid_attr(&attr);
	attr.size = (uint64_t)INT64_MAX + 1U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr size INT64_MAX + 1");

	fill_valid_attr(&attr);
	attr.size = UINT64_MAX;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr size UINT64_MAX");

	/* Checks blocks boundaries at 0, INT64_MAX / 512 and one above. */
	fill_valid_attr(&attr);
	attr.blocks = 0U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, 0, "attr blocks 0");

	fill_valid_attr(&attr);
	attr.blocks = (uint64_t)INT64_MAX / 512U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, 0, "attr blocks max");

	fill_valid_attr(&attr);
	attr.blocks = ((uint64_t)INT64_MAX / 512U) + 1U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr blocks max + 1");

	fill_valid_attr(&attr);
	attr.blocks = UINT64_MAX;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr blocks UINT64_MAX");

	/* Verifies full int64_t timestamps including negative values and INT64_MIN. */
	fill_valid_attr(&attr);
	attr.atime = -1;
	attr.mtime = -1;
	attr.ctime = -1;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, 0, "attr negative time -1");

	fill_valid_attr(&attr);
	attr.atime = INT64_MIN;
	attr.mtime = INT64_MIN;
	attr.ctime = INT64_MIN;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, 0, "attr time INT64_MIN");

	fill_valid_attr(&attr);
	attr.atime = INT64_MAX;
	attr.mtime = INT64_MAX;
	attr.ctime = INT64_MAX;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, 0, "attr time INT64_MAX");

	/* Checks nanosecond boundaries 999999999 and 1000000000 on each timestamp. */
	fill_valid_attr(&attr);
	attr.atime_nsec = 999999999U;
	attr.mtime_nsec = 999999999U;
	attr.ctime_nsec = 999999999U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, 0, "attr nsec 999999999");

	fill_valid_attr(&attr);
	attr.atime_nsec = 1000000000U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr atime_nsec 1000000000");

	fill_valid_attr(&attr);
	attr.mtime_nsec = 1000000000U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr mtime_nsec 1000000000");

	fill_valid_attr(&attr);
	attr.ctime_nsec = 1000000000U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr ctime_nsec 1000000000");

	/* Verifies nlink accepts the full uint32_t range without an INT32_MAX cap. */
	fill_valid_attr(&attr);
	attr.nlink = 0U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, 0, "attr nlink 0");

	fill_valid_attr(&attr);
	attr.nlink = (uint32_t)INT32_MAX + 1U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, 0, "attr nlink INT32_MAX + 1");

	fill_valid_attr(&attr);
	attr.nlink = UINT32_MAX;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, 0, "attr nlink UINT32_MAX");

	/* Rejects nonzero flags and reserved fields. */
	fill_valid_attr(&attr);
	attr.flags = 1U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr flags nonzero");

	fill_valid_attr(&attr);
	attr.reserved = 1U;
	result = userfs_check_attr(&attr, 0U);
	check_int(result, EIO, "attr reserved nonzero");

	/* Verifies userfs_attr_mode() strips set-id and sticky bits and handles NULL. */
	mode = userfs_attr_mode(NULL);
	check_u64((uint64_t)mode, 0U, "attr_mode NULL");

	fill_valid_attr(&attr);
	attr.mode = S_IFREG | S_ISUID | S_ISGID | S_ISVTX | 0751U;
	mode = userfs_attr_mode(&attr);
	check_u64((uint64_t)mode, (uint64_t)(S_IFREG | 0751U), "attr_mode reg strips special bits");

	fill_valid_attr(&attr);
	attr.mode = S_IFDIR | S_ISUID | S_ISGID | S_ISVTX | 0700U;
	mode = userfs_attr_mode(&attr);
	check_u64((uint64_t)mode, (uint64_t)(S_IFDIR | 0700U), "attr_mode dir strips special bits");

	fill_valid_attr(&attr);
	attr.mode = S_IFREG | S_ISUID | 0644U;
	mode = userfs_attr_mode(&attr);
	check_u64((uint64_t)mode, (uint64_t)(S_IFREG | 0644U), "attr_mode strips setuid");

	fill_valid_attr(&attr);
	attr.mode = S_IFREG | S_ISGID | 0644U;
	mode = userfs_attr_mode(&attr);
	check_u64((uint64_t)mode, (uint64_t)(S_IFREG | 0644U), "attr_mode strips setgid");

	fill_valid_attr(&attr);
	attr.mode = S_IFDIR | S_ISVTX | 0755U;
	mode = userfs_attr_mode(&attr);
	check_u64((uint64_t)mode, (uint64_t)(S_IFDIR | 0755U), "attr_mode strips sticky");
}

/* Exercises userfs_check_error() across 0..300 and extreme values. */
static void
test_check_error(void)
{
	uint32_t value;
	int actual;
	int expected;

	/* Compares every value from 0 through 300 against the independent allowlist. */
	for (value = 0U; value <= 300U; value++) {
		actual = userfs_check_error(value);
		expected = expected_mapped_error(value);
		check_int(actual, expected, "check_error 0..300");
	}

	/* Spot-checks ENOSYS translation and out-of-range values. */
	actual = userfs_check_error((uint32_t)ENOSYS);
	check_int(actual, EOPNOTSUPP, "check_error ENOSYS -> EOPNOTSUPP");

	actual = userfs_check_error((uint32_t)EINTR);
	check_int(actual, EIO, "check_error EINTR -> EIO");

	actual = userfs_check_error((uint32_t)EAGAIN);
	check_int(actual, EIO, "check_error EAGAIN -> EIO");

	actual = userfs_check_error((uint32_t)ENOMEM);
	check_int(actual, EIO, "check_error ENOMEM -> EIO");

	actual = userfs_check_error(1000U);
	check_int(actual, EIO, "check_error 1000 -> EIO");

	actual = userfs_check_error(UINT32_MAX);
	check_int(actual, EIO, "check_error UINT32_MAX -> EIO");
}

/* Exercises userfs_check_reply() across all 13 request kinds, errors and fields. */
static void
test_check_reply(void)
{
	struct userfs_reply reply;
	unsigned char *attr_bytes;
	uint32_t kind;
	size_t byte_index;
	int result;

	/* Rejects NULL and mismatched record sizes. */
	result = userfs_check_reply(NULL, sizeof(reply), USERFS_LOOKUP);
	check_int(result, EINVAL, "reply NULL");

	fill_valid_reply(&reply, USERFS_LOOKUP);
	result = userfs_check_reply(&reply, sizeof(reply) - 1U, USERFS_LOOKUP);
	check_int(result, EINVAL, "reply given 127");

	result = userfs_check_reply(&reply, sizeof(reply) + 1U, USERFS_LOOKUP);
	check_int(result, EINVAL, "reply given 129");

	reply.size = (uint32_t)sizeof(reply) - 1U;
	result = userfs_check_reply(&reply, sizeof(reply), USERFS_LOOKUP);
	check_int(result, EINVAL, "reply.size 127");

	reply.size = (uint32_t)sizeof(reply) + 1U;
	result = userfs_check_reply(&reply, sizeof(reply), USERFS_LOOKUP);
	check_int(result, EINVAL, "reply.size 129");

	/* Rejects unknown kinds and notice kinds even when error is nonzero. */
	fill_valid_reply(&reply, USERFS_FETCH);
	result = userfs_check_reply(&reply, sizeof(reply), 0U);
	check_int(result, EINVAL, "reply kind 0");

	result = userfs_check_reply(&reply, sizeof(reply), 14U);
	check_int(result, EINVAL, "reply kind 14");

	result = userfs_check_reply(&reply, sizeof(reply), USERFS_RELEASE);
	check_int(result, EINVAL, "reply kind RELEASE");

	reply.error = ENOENT;
	result = userfs_check_reply(&reply, sizeof(reply), USERFS_RELEASE);
	check_int(result, EINVAL, "reply kind RELEASE with error");

	/* Verifies every valid kind on baseline success, error-ignores-body and reserved fields. */
	for (kind = USERFS_LOOKUP; kind <= USERFS_RENAME; kind++) {
		fill_valid_reply(&reply, kind);
		result = userfs_check_reply(&reply, sizeof(reply), kind);
		check_int(result, 0, "reply valid baseline");

		/* Rejects nonzero reserved and reserved2 in successful replies. */
		fill_valid_reply(&reply, kind);
		reply.reserved = 1U;
		result = userfs_check_reply(&reply, sizeof(reply), kind);
		check_int(result, EINVAL, "reply reserved nonzero");

		fill_valid_reply(&reply, kind);
		reply.reserved2 = 1U;
		result = userfs_check_reply(&reply, sizeof(reply), kind);
		check_int(result, EINVAL, "reply reserved2 nonzero");

		/* Ignores all payload fields when error is nonzero. */
		memset(&reply, 0xaa, sizeof(reply));
		reply.size = (uint32_t)sizeof(reply);
		reply.error = ENOENT;
		result = userfs_check_reply(&reply, sizeof(reply), kind);
		check_int(result, 0, "reply nonzero error ignores payload");

		/* Checks descriptor rules for this kind. */
		fill_valid_reply(&reply, kind);
		if (kind == USERFS_OPEN || kind == USERFS_OPENDIR) {
			reply.descriptor = 0;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, 0, "reply descriptor 0 allowed");

			reply.descriptor = -1;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, EINVAL, "reply descriptor -1 rejected for OPEN/OPENDIR");

			reply.descriptor = INT32_MIN;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, EINVAL, "reply descriptor INT32_MIN rejected");
		} else {
			reply.descriptor = 0;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, EINVAL, "reply descriptor 0 rejected");

			reply.descriptor = -2;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, EINVAL, "reply descriptor -2 rejected");
		}

		/* Checks reply flag rules for this kind. */
		fill_valid_reply(&reply, kind);
		if (kind == USERFS_OPEN) {
			reply.flags = 0U;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, 0, "reply OPEN flags 0");

			reply.flags = USERFS_REPLY_PRESENT;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, 0, "reply OPEN flags PRESENT");

			reply.flags = 2U;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, EINVAL, "reply OPEN unknown flag");

			reply.flags = USERFS_REPLY_PRESENT | 2U;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, EINVAL, "reply OPEN PRESENT plus unknown flag");
		} else {
			reply.flags = USERFS_REPLY_PRESENT;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, EINVAL, "reply non-OPEN PRESENT flag rejected");
		}

		/* Checks unused attr zeroing versus ignoring valid/invalid attr values. */
		if (kind == USERFS_OPENDIR ||
		    kind == USERFS_FETCH ||
		    kind == USERFS_MODIFY ||
		    kind == USERFS_SYNC) {
			for (byte_index = 0U; byte_index < sizeof(reply.attr); byte_index++) {
				fill_valid_reply(&reply, kind);
				attr_bytes = (unsigned char *)&reply.attr;
				attr_bytes[byte_index] = 0x01U;
				result = userfs_check_reply(&reply, sizeof(reply), kind);
				check_int(result, EINVAL, "reply unused attr byte nonzero");
			}
		} else {
			fill_valid_reply(&reply, kind);
			memset(&reply.attr, 0xff, sizeof(reply.attr));
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, 0, "reply does not inspect attr content");
		}

		/* Checks replaced and replaced_nlink rules for RENAME vs all other kinds. */
		if (kind == USERFS_RENAME) {
			fill_valid_reply(&reply, kind);
			reply.replaced = 0U;
			reply.replaced_nlink = 0U;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, 0, "reply RENAME no replacement");

			fill_valid_reply(&reply, kind);
			reply.replaced = 0U;
			reply.replaced_nlink = 1U;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, EINVAL, "reply RENAME replaced 0 nlink 1");

			fill_valid_reply(&reply, kind);
			reply.replaced = 0U;
			reply.replaced_nlink = UINT32_MAX;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, EINVAL, "reply RENAME replaced 0 nlink max");

			fill_valid_reply(&reply, kind);
			reply.replaced = 55U;
			reply.replaced_nlink = 0U;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, 0, "reply RENAME replaced nonzero nlink 0");

			fill_valid_reply(&reply, kind);
			reply.replaced = 55U;
			reply.replaced_nlink = 3U;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, 0, "reply RENAME replaced nonzero nlink 3");
		} else {
			fill_valid_reply(&reply, kind);
			reply.replaced = 1U;
			reply.replaced_nlink = 0U;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, EINVAL, "reply non-RENAME replaced nonzero");

			fill_valid_reply(&reply, kind);
			reply.replaced = 0U;
			reply.replaced_nlink = 1U;
			result = userfs_check_reply(&reply, sizeof(reply), kind);
			check_int(result, EINVAL, "reply non-RENAME replaced_nlink nonzero");
		}
	}
}

/* Exercises every boundary and alignment check of userfs_check_entry(). */
static void
test_check_entry(void)
{
	uint64_t storage_words[40];
	unsigned char *storage;
	unsigned char *exact;
	char long_name[260];
	struct userfs_entry *mutable_header;
	const struct userfs_entry *out_entry;
	const char *out_name;
	size_t lengths[7];
	size_t i;
	size_t pad;
	uint32_t expected_size;
	int result;

	/* Uses an 8-byte-aligned backing buffer for in-place entry tests. */
	storage = (unsigned char *)storage_words;

	/* Rejects NULL and misaligned record buffers without altering outputs. */
	out_entry = (const struct userfs_entry *)storage;
	out_name = (const char *)storage;
	result = userfs_check_entry(NULL, 64U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry NULL");
	check_ptr(out_entry, storage, "entry error keeps out_entry");
	check_ptr(out_name, storage, "entry error keeps out_name");

	fill_valid_entry(storage, sizeof(storage_words), 0U, 2U, S_IFREG, "ab", 2U);
	memmove(storage + 1U, storage, 40U);
	result = userfs_check_entry(storage + 1U, 40U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry misaligned");

	/* Rejects buffers shorter than the 32-byte header using exact heap buffers. */
	exact = (unsigned char *)malloc(31U);
	check_true(exact != NULL, "malloc 31");
	if (exact != NULL) {
		memset(exact, 0, 31U);
		result = userfs_check_entry(exact, 31U, 0U, &out_entry, &out_name);
		check_int(result, EIO, "entry available 31");
		free(exact);
	}

	result = userfs_check_entry(storage, 0U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry available 0");

	/* Rejects a valid-looking header whose size exceeds available bytes on an exact heap buffer. */
	exact = (unsigned char *)malloc(39U);
	check_true(exact != NULL, "malloc 39");
	if (exact != NULL) {
		fill_valid_entry(storage, sizeof(storage_words), 0U, 10U, S_IFREG, "abcd", 4U);
		memcpy(exact, storage, 39U);
		result = userfs_check_entry(exact, 39U, 0U, &out_entry, &out_name);
		check_int(result, EIO, "entry size 40 > available 39");
		free(exact);
	}

	/* Exercises boundary name lengths including exact 8-byte multiples and 255. */
	lengths[0] = 1U;
	lengths[1] = 7U;
	lengths[2] = 8U;
	lengths[3] = 9U;
	lengths[4] = 16U;
	lengths[5] = 248U;
	lengths[6] = 255U;
	memset(long_name, 'k', sizeof(long_name));

	for (i = 0U; i < 7U; i++) {
		expected_size = (32U + (uint32_t)lengths[i] + 7U) & ~7U;
		exact = (unsigned char *)malloc(expected_size);
		check_true(exact != NULL, "malloc exact entry");
		if (exact != NULL) {
			fill_valid_entry(exact,
					 expected_size,
					 (uint64_t)i * 64U,
					 100U + (uint64_t)i,
					 (i & 1U) == 0U ? S_IFREG : S_IFDIR,
					 long_name,
					 lengths[i]);
			out_entry = NULL;
			out_name = NULL;
			result = userfs_check_entry(exact,
						    expected_size,
						    (uint64_t)i * 64U,
						    &out_entry,
						    &out_name);
			check_int(result, 0, "entry valid boundary length");
			check_ptr(out_entry, exact, "entry output pointer");
			check_ptr(out_name, exact + 32U, "entry name pointer");
			free(exact);
		}
	}

	/* Accepts available larger than record size and optional NULL output pointers. */
	fill_valid_entry(storage, sizeof(storage_words), 40U, 7U, S_IFDIR, "dir", 3U);
	result = userfs_check_entry(storage, 296U, 40U, NULL, NULL);
	check_int(result, 0, "entry available > size with NULL outputs");

	/* Rejects bad size values: smaller than 32, unaligned, too small, too large. */
	fill_valid_entry(storage, sizeof(storage_words), 0U, 2U, S_IFREG, "a", 1U);
	mutable_header = (struct userfs_entry *)storage;
	mutable_header->size = 24U;
	result = userfs_check_entry(storage, 64U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry size < 32");

	fill_valid_entry(storage, sizeof(storage_words), 0U, 2U, S_IFREG, "a", 1U);
	mutable_header->size = 36U;
	result = userfs_check_entry(storage, 64U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry size not multiple of 8");

	fill_valid_entry(storage, sizeof(storage_words), 0U, 2U, S_IFREG, "a", 1U);
	mutable_header->size = 48U;
	result = userfs_check_entry(storage, 64U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry size larger than rounded name end");

	fill_valid_entry(storage, sizeof(storage_words), 0U, 2U, S_IFREG, "123456789", 9U);
	mutable_header->size = 40U;
	result = userfs_check_entry(storage, 64U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry size smaller than rounded name end");

	/* Rejects wrong name_offset, name_length 0 and name_length 256. */
	fill_valid_entry(storage, sizeof(storage_words), 0U, 2U, S_IFREG, "a", 1U);
	mutable_header->name_offset = 40U;
	mutable_header->size = 48U;
	result = userfs_check_entry(storage, 64U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry name_offset 40");

	fill_valid_entry(storage, sizeof(storage_words), 0U, 2U, S_IFREG, "a", 1U);
	mutable_header->name_length = 0U;
	mutable_header->size = 32U;
	result = userfs_check_entry(storage, 64U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry name_length 0");

	fill_valid_entry(storage, sizeof(storage_words), 0U, 2U, S_IFREG, long_name, 255U);
	mutable_header->name_length = 256U;
	mutable_header->size = 288U;
	result = userfs_check_entry(storage, 320U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry name_length 256");

	/* Rejects mismatched position, node 0 and disallowed types. */
	fill_valid_entry(storage, sizeof(storage_words), 80U, 2U, S_IFREG, "a", 1U);
	result = userfs_check_entry(storage, 64U, 88U, &out_entry, &out_name);
	check_int(result, EIO, "entry position mismatch");

	fill_valid_entry(storage, sizeof(storage_words), 0U, 0U, S_IFREG, "a", 1U);
	result = userfs_check_entry(storage, 64U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry node 0");

	fill_valid_entry(storage, sizeof(storage_words), 0U, 2U, S_IFLNK, "a", 1U);
	result = userfs_check_entry(storage, 64U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry type S_IFLNK");

	fill_valid_entry(storage, sizeof(storage_words), 0U, 2U, S_IFREG | 0644U, "a", 1U);
	result = userfs_check_entry(storage, 64U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry type with permission bits");

	/* Rejects disallowed names inside entries. */
	fill_valid_entry(storage, sizeof(storage_words), 0U, 2U, S_IFDIR, ".", 1U);
	result = userfs_check_entry(storage, 64U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry name dot");

	fill_valid_entry(storage, sizeof(storage_words), 0U, 2U, S_IFDIR, "..", 2U);
	result = userfs_check_entry(storage, 64U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry name dotdot");

	fill_valid_entry(storage, sizeof(storage_words), 0U, 2U, S_IFREG, "a/b", 3U);
	result = userfs_check_entry(storage, 64U, 0U, &out_entry, &out_name);
	check_int(result, EIO, "entry name slash");

	/* Rejects any nonzero padding byte between the name end and record end. */
	for (pad = 33U; pad < 40U; pad++) {
		fill_valid_entry(storage, sizeof(storage_words), 0U, 2U, S_IFREG, "a", 1U);
		storage[pad] = 0x01U;
		result = userfs_check_entry(storage, 40U, 0U, &out_entry, &out_name);
		check_int(result, EIO, "entry nonzero padding byte");
	}
}

/* Exercises userfs_check_buffer() for RECEIVE, REPLY, reserved and 32-bit addresses. */
static void
test_check_buffer(void)
{
	struct userfs_buffer buf;
	int result;

	/* Rejects NULL buffer pointer. */
	result = userfs_check_buffer(NULL, 1);
	check_int(result, EINVAL, "buffer NULL receive");

	result = userfs_check_buffer(NULL, 0);
	check_int(result, EINVAL, "buffer NULL reply");

	/* Checks RECEIVE length bounds and reserved field. */
	buf.address = 0x1000U;
	buf.length = USERFS_MESSAGE_MAX;
	buf.reserved = 0U;
	result = userfs_check_buffer(&buf, 1);
	check_int(result, 0, "buffer receive exact min");

	buf.length = USERFS_MESSAGE_MAX + 1U;
	result = userfs_check_buffer(&buf, 1);
	check_int(result, 0, "buffer receive above min");

	buf.length = USERFS_MESSAGE_MAX - 1U;
	result = userfs_check_buffer(&buf, 1);
	check_int(result, EINVAL, "buffer receive below min");

	buf.length = USERFS_MESSAGE_MAX;
	buf.reserved = 1U;
	result = userfs_check_buffer(&buf, 1);
	check_int(result, EINVAL, "buffer receive reserved nonzero");

	/* Checks REPLY exact length requirement and reserved field. */
	buf.address = 0x1000U;
	buf.length = (uint32_t)sizeof(struct userfs_reply);
	buf.reserved = 0U;
	result = userfs_check_buffer(&buf, 0);
	check_int(result, 0, "buffer reply exact 128");

	buf.length = (uint32_t)sizeof(struct userfs_reply) - 1U;
	result = userfs_check_buffer(&buf, 0);
	check_int(result, EINVAL, "buffer reply 127");

	buf.length = (uint32_t)sizeof(struct userfs_reply) + 1U;
	result = userfs_check_buffer(&buf, 0);
	check_int(result, EINVAL, "buffer reply 129");

	buf.length = (uint32_t)sizeof(struct userfs_reply);
	buf.reserved = 0x80000000U;
	result = userfs_check_buffer(&buf, 0);
	check_int(result, EINVAL, "buffer reply reserved nonzero");

	/* Checks address boundary at UINTPTR_MAX on both 32-bit and 64-bit hosts. */
	buf.reserved = 0U;
	buf.length = USERFS_MESSAGE_MAX;
	buf.address = (uint64_t)UINTPTR_MAX;
	result = userfs_check_buffer(&buf, 1);
	check_int(result, 0, "buffer receive address UINTPTR_MAX");

	buf.length = (uint32_t)sizeof(struct userfs_reply);
	buf.address = (uint64_t)UINTPTR_MAX;
	result = userfs_check_buffer(&buf, 0);
	check_int(result, 0, "buffer reply address UINTPTR_MAX");

	/* On 32-bit platforms, addresses above UINTPTR_MAX must return EFAULT. */
	if ((uint64_t)UINTPTR_MAX < UINT64_MAX) {
		buf.reserved = 0U;
		buf.length = USERFS_MESSAGE_MAX;
		buf.address = (uint64_t)UINTPTR_MAX + 1U;
		result = userfs_check_buffer(&buf, 1);
		check_int(result, EFAULT, "buffer 32-bit receive address > UINTPTR_MAX");

		buf.address = UINT64_MAX;
		result = userfs_check_buffer(&buf, 1);
		check_int(result, EFAULT, "buffer 32-bit receive address UINT64_MAX");

		buf.length = (uint32_t)sizeof(struct userfs_reply);
		buf.address = (uint64_t)UINTPTR_MAX + 1U;
		result = userfs_check_buffer(&buf, 0);
		check_int(result, EFAULT, "buffer 32-bit reply address > UINTPTR_MAX");

		/* Reserved and length errors are reported before EFAULT. */
		buf.reserved = 1U;
		result = userfs_check_buffer(&buf, 0);
		check_int(result, EINVAL, "buffer 32-bit reserved checked before address");
	}
}

/* Exercises userfs_check_fill() and userfs_check_present() across all boundaries. */
static void
test_check_fill_and_present(void)
{
	uint64_t end;
	uint64_t big_size;
	int result;

	/* Rejects length 0 and empty files. */
	end = 999U;
	result = userfs_check_fill(0U, 0U, USERFS_UNIT, &end);
	check_int(result, EINVAL, "fill length 0");
	check_u64(end, 999U, "fill error leaves end unchanged");

	result = userfs_check_present(0U, 0U, USERFS_UNIT, &end);
	check_int(result, EINVAL, "present length 0");

	result = userfs_check_fill(0U, 1U, 0U, &end);
	check_int(result, EINVAL, "fill size 0");

	result = userfs_check_present(0U, 1U, 0U, &end);
	check_int(result, EINVAL, "present size 0");

	/* Checks USERFS_FILL_MAX boundary: fill caps at 4 MiB while present does not. */
	big_size = (uint64_t)USERFS_FILL_MAX * 4U;
	result = userfs_check_fill(0U, USERFS_FILL_MAX - USERFS_UNIT, big_size, &end);
	check_int(result, 0, "fill below max");
	check_u64(end, USERFS_FILL_MAX - USERFS_UNIT, "fill below max end");

	result = userfs_check_fill(0U, USERFS_FILL_MAX, big_size, &end);
	check_int(result, 0, "fill exact max");
	check_u64(end, USERFS_FILL_MAX, "fill exact max end");

	result = userfs_check_fill(0U, USERFS_FILL_MAX + 1U, big_size, &end);
	check_int(result, EINVAL, "fill max + 1");

	result = userfs_check_fill(0U, USERFS_FILL_MAX + USERFS_UNIT, big_size, &end);
	check_int(result, EINVAL, "fill max + unit rejected");

	result = userfs_check_present(0U, USERFS_FILL_MAX + USERFS_UNIT, big_size, &end);
	check_int(result, 0, "present max + unit allowed");
	check_u64(end, USERFS_FILL_MAX + USERFS_UNIT, "present max + unit end");

	result = userfs_check_present(0U, big_size, big_size, &end);
	check_int(result, 0, "present whole large file");
	check_u64(end, big_size, "present whole large file end");

	result = userfs_check_fill(0U, USERFS_FILL_MAX + 1U, USERFS_FILL_MAX + 1U, &end);
	check_int(result, EINVAL, "fill max + 1 at EOF rejected");

	result = userfs_check_present(0U, USERFS_FILL_MAX + 1U, USERFS_FILL_MAX + 1U, &end);
	check_int(result, 0, "present max + 1 at EOF allowed");
	check_u64(end, USERFS_FILL_MAX + 1U, "present max + 1 EOF end");

	/* Checks unit boundary +/- 1 for offset and end, and short final unit at EOF. */
	result = userfs_check_fill(1U, USERFS_UNIT, 200000U, &end);
	check_int(result, EINVAL, "fill offset 1");

	result = userfs_check_fill(USERFS_UNIT - 1U, USERFS_UNIT, 200000U, &end);
	check_int(result, EINVAL, "fill offset unit - 1");

	result = userfs_check_fill(USERFS_UNIT + 1U, USERFS_UNIT, 200000U, &end);
	check_int(result, EINVAL, "fill offset unit + 1");

	result = userfs_check_fill(0U, USERFS_UNIT - 1U, 100000U, &end);
	check_int(result, EINVAL, "fill end unit - 1 before EOF");

	result = userfs_check_fill(0U, USERFS_UNIT, 100000U, &end);
	check_int(result, 0, "fill first unit");
	check_u64(end, USERFS_UNIT, "fill first unit end");

	result = userfs_check_fill(0U, USERFS_UNIT + 1U, 100000U, &end);
	check_int(result, EINVAL, "fill end unit + 1 before EOF");

	result = userfs_check_fill(USERFS_UNIT, 100000U - USERFS_UNIT - 1U, 100000U, &end);
	check_int(result, EINVAL, "fill short of EOF by 1");

	result = userfs_check_fill(USERFS_UNIT, 100000U - USERFS_UNIT, 100000U, &end);
	check_int(result, 0, "fill short final unit to EOF");
	check_u64(end, 100000U, "fill short final unit end");

	result = userfs_check_fill(USERFS_UNIT, 100000U - USERFS_UNIT + 1U, 100000U, &end);
	check_int(result, EINVAL, "fill past EOF by 1");

	result = userfs_check_fill(USERFS_UNIT, USERFS_UNIT, 100000U, &end);
	check_int(result, EINVAL, "fill whole unit extending past EOF");

	result = userfs_check_fill(USERFS_UNIT, USERFS_UNIT, USERFS_UNIT, &end);
	check_int(result, EINVAL, "fill offset == size");

	result = userfs_check_fill(USERFS_UNIT * 2U, USERFS_UNIT, 100000U, &end);
	check_int(result, EINVAL, "fill offset > size");

	/* Allows a 1-byte file filled from offset 0 with length 1 and NULL end pointer. */
	result = userfs_check_fill(0U, 1U, 1U, NULL);
	check_int(result, 0, "fill 1-byte file with NULL end");

	/* Rejects uint64_t addition overflow whose wrapped sum would otherwise look valid. */
	result = userfs_check_fill(0xffffffffffff0000ULL, USERFS_UNIT, UINT64_MAX, &end);
	check_int(result, EINVAL, "fill offset + length wrap to 0");

	result = userfs_check_fill(0xffffffffffff0000ULL, (uint64_t)USERFS_UNIT * 2U, UINT64_MAX, &end);
	check_int(result, EINVAL, "fill offset + length wrap to unit");

	result = userfs_check_present(0xffffffffffff0000ULL, USERFS_UNIT, UINT64_MAX, &end);
	check_int(result, EINVAL, "present offset + length wrap to 0");

	result = userfs_check_present((uint64_t)USERFS_UNIT * 2U,
				      0xffffffffffff0000ULL,
				      (uint64_t)USERFS_UNIT * 3U,
				      &end);
	check_int(result, EINVAL, "present offset + length wrap below size");
}

/* Exercises every field and name-byte boundary of userfs_check_mount(). */
static void
test_check_mount(void)
{
	struct userfs_mount mount;
	size_t i;
	int result;

	/* Rejects NULL mount pointer. */
	result = userfs_check_mount(NULL);
	check_int(result, EINVAL, "mount NULL");

	/* Checks version before flags, reserved and name. */
	memset(&mount, 0xff, sizeof(mount));
	mount.version = 0U;
	result = userfs_check_mount(&mount);
	check_int(result, EPROTONOSUPPORT, "mount version 0 checked first");

	mount.version = USERFS_VERSION + 1U;
	result = userfs_check_mount(&mount);
	check_int(result, EPROTONOSUPPORT, "mount version 2 checked first");

	/* Verifies valid combinations of flags, features and directory values. */
	fill_valid_mount(&mount);
	result = userfs_check_mount(&mount);
	check_int(result, 0, "mount valid baseline");

	fill_valid_mount(&mount);
	mount.flags = USERFS_MOUNT_READONLY | USERFS_MOUNT_NOEXEC;
	mount.features = UINT64_MAX;
	mount.directory = -1;
	result = userfs_check_mount(&mount);
	check_int(result, 0, "mount valid flags features directory");

	/* Rejects unknown flags and nonzero reserved fields. */
	fill_valid_mount(&mount);
	mount.flags = 0x00000004U;
	result = userfs_check_mount(&mount);
	check_int(result, EINVAL, "mount unknown flag");

	fill_valid_mount(&mount);
	mount.reserved = 1U;
	result = userfs_check_mount(&mount);
	check_int(result, EINVAL, "mount reserved nonzero");

	for (i = 0U; i < 5U; i++) {
		fill_valid_mount(&mount);
		mount.reserved2[i] = 1U;
		result = userfs_check_mount(&mount);
		check_int(result, EINVAL, "mount reserved2 nonzero");
	}

	/* Checks mount.name boundaries: empty, leading '/', byte values and length 31/32. */
	fill_valid_mount(&mount);
	mount.name[0] = '\0';
	result = userfs_check_mount(&mount);
	check_int(result, EINVAL, "mount name empty");

	fill_valid_mount(&mount);
	memcpy(mount.name, "/", 2U);
	result = userfs_check_mount(&mount);
	check_int(result, EINVAL, "mount name slash");

	fill_valid_mount(&mount);
	memcpy(mount.name, "/dev/fake", 10U);
	result = userfs_check_mount(&mount);
	check_int(result, EINVAL, "mount name leading slash");

	fill_valid_mount(&mount);
	memcpy(mount.name, "cloud/work", 11U);
	result = userfs_check_mount(&mount);
	check_int(result, 0, "mount name interior slash allowed");

	fill_valid_mount(&mount);
	mount.name[0] = (char)0x20;
	mount.name[1] = '\0';
	result = userfs_check_mount(&mount);
	check_int(result, EINVAL, "mount name 0x20 rejected");

	fill_valid_mount(&mount);
	memcpy(mount.name, "a b", 4U);
	result = userfs_check_mount(&mount);
	check_int(result, EINVAL, "mount name interior space rejected");

	fill_valid_mount(&mount);
	mount.name[0] = (char)0x1f;
	mount.name[1] = '\0';
	result = userfs_check_mount(&mount);
	check_int(result, EINVAL, "mount name 0x1f rejected");

	fill_valid_mount(&mount);
	mount.name[0] = (char)0x01;
	mount.name[1] = '\0';
	result = userfs_check_mount(&mount);
	check_int(result, EINVAL, "mount name 0x01 rejected");

	fill_valid_mount(&mount);
	mount.name[0] = (char)0x21;
	mount.name[1] = '\0';
	result = userfs_check_mount(&mount);
	check_int(result, 0, "mount name 0x21 allowed");

	fill_valid_mount(&mount);
	mount.name[0] = (char)0x7e;
	mount.name[1] = '\0';
	result = userfs_check_mount(&mount);
	check_int(result, 0, "mount name 0x7e allowed");

	fill_valid_mount(&mount);
	mount.name[0] = (char)0x7f;
	mount.name[1] = '\0';
	result = userfs_check_mount(&mount);
	check_int(result, EINVAL, "mount name 0x7f rejected");

	fill_valid_mount(&mount);
	mount.name[0] = (char)0x80;
	mount.name[1] = '\0';
	result = userfs_check_mount(&mount);
	check_int(result, EINVAL, "mount name 0x80 rejected");

	fill_valid_mount(&mount);
	mount.name[0] = (char)0xff;
	mount.name[1] = '\0';
	result = userfs_check_mount(&mount);
	check_int(result, EINVAL, "mount name 0xff rejected");

	fill_valid_mount(&mount);
	memset(mount.name, 'a', 31U);
	mount.name[31] = '\0';
	result = userfs_check_mount(&mount);
	check_int(result, 0, "mount name 31 bytes with NUL");

	fill_valid_mount(&mount);
	memset(mount.name, 'a', 32U);
	result = userfs_check_mount(&mount);
	check_int(result, EINVAL, "mount name 32 bytes without NUL");

	/* Ignores bytes after the first NUL terminator in name. */
	fill_valid_mount(&mount);
	memset(mount.name, 0xff, sizeof(mount.name));
	memcpy(mount.name, "ok", 3U);
	result = userfs_check_mount(&mount);
	check_int(result, 0, "mount name trailing bytes after NUL ignored");
}

/* Exercises every boundary and overflow condition of userfs_check_space(). */
static void
test_check_space(void)
{
	struct userfs_space space;
	uint64_t block_size;
	uint64_t max_blocks;
	int result;

	/* Rejects NULL space pointer. */
	result = userfs_check_space(NULL);
	check_int(result, EINVAL, "space NULL");

	/* Accepts every power of two from 512 through 1048576. */
	for (block_size = 512U; block_size <= 1048576U; block_size <<= 1) {
		fill_valid_space(&space);
		space.block_size = block_size;
		max_blocks = (uint64_t)INT64_MAX / block_size;
		space.blocks = max_blocks;
		space.blocks_free = max_blocks;
		result = userfs_check_space(&space);
		check_int(result, 0, "space valid block_size at max blocks");

		space.blocks = max_blocks + 1U;
		space.blocks_free = 0U;
		result = userfs_check_space(&space);
		check_int(result, EINVAL, "space blocks * block_size > INT64_MAX");
	}

	/* Rejects block sizes out of range or not a power of two. */
	fill_valid_space(&space);
	space.block_size = 0U;
	result = userfs_check_space(&space);
	check_int(result, EINVAL, "space block_size 0");

	fill_valid_space(&space);
	space.block_size = 256U;
	result = userfs_check_space(&space);
	check_int(result, EINVAL, "space block_size 256");

	fill_valid_space(&space);
	space.block_size = 511U;
	result = userfs_check_space(&space);
	check_int(result, EINVAL, "space block_size 511");

	fill_valid_space(&space);
	space.block_size = 513U;
	result = userfs_check_space(&space);
	check_int(result, EINVAL, "space block_size 513");

	fill_valid_space(&space);
	space.block_size = 768U;
	result = userfs_check_space(&space);
	check_int(result, EINVAL, "space block_size 768");

	fill_valid_space(&space);
	space.block_size = 1048575U;
	result = userfs_check_space(&space);
	check_int(result, EINVAL, "space block_size 1048575");

	fill_valid_space(&space);
	space.block_size = 2097152U;
	result = userfs_check_space(&space);
	check_int(result, EINVAL, "space block_size 2097152");

	/* Rejects multiplication overflow that would wrap modulo 2^64 to zero. */
	fill_valid_space(&space);
	space.block_size = 512U;
	space.blocks = 1ULL << 55;
	space.blocks_free = 0U;
	result = userfs_check_space(&space);
	check_int(result, EINVAL, "space blocks * 512 wraps to 0");

	fill_valid_space(&space);
	space.block_size = 1048576U;
	space.blocks = 1ULL << 44;
	space.blocks_free = 0U;
	result = userfs_check_space(&space);
	check_int(result, EINVAL, "space blocks * 1048576 wraps to 0");

	fill_valid_space(&space);
	space.block_size = 4096U;
	space.blocks = UINT64_MAX;
	space.blocks_free = 0U;
	result = userfs_check_space(&space);
	check_int(result, EINVAL, "space blocks UINT64_MAX");

	/* Checks blocks_free <= blocks and nodes_free <= nodes boundaries. */
	fill_valid_space(&space);
	space.blocks = 0U;
	space.blocks_free = 0U;
	space.nodes = 0U;
	space.nodes_free = 0U;
	result = userfs_check_space(&space);
	check_int(result, 0, "space all counts zero");

	fill_valid_space(&space);
	space.blocks_free = space.blocks + 1U;
	result = userfs_check_space(&space);
	check_int(result, EINVAL, "space blocks_free > blocks");

	fill_valid_space(&space);
	space.nodes_free = space.nodes + 1U;
	result = userfs_check_space(&space);
	check_int(result, EINVAL, "space nodes_free > nodes");

	fill_valid_space(&space);
	space.nodes = UINT64_MAX;
	space.nodes_free = UINT64_MAX;
	result = userfs_check_space(&space);
	check_int(result, 0, "space nodes UINT64_MAX");
}

/* Feeds one million deterministic random bytes into entry and reply checkers. */
static void
test_fuzz_entry_and_reply(void)
{
	unsigned char *pool;
	unsigned char *entry_buffers[FUZZ_ENTRY_MAX_LEN + 1U];
	unsigned char *reply_buffer;
	unsigned char *small_reply_buffers[128];
	unsigned char *fresh;
	struct userfs_entry *entry_header;
	struct userfs_reply *reply_record;
	const struct userfs_entry *out_entry;
	const char *out_name;
	uint64_t word;
	uint64_t position;
	size_t i;
	size_t offset;
	size_t length;
	uint32_t kind;
	uint32_t name_length;
	int result;

	/* Allocates and fills a deterministic 1 MiB pool of random bytes. */
	pool = (unsigned char *)malloc(FUZZ_POOL_BYTES);
	check_true(pool != NULL, "fuzz pool alloc");
	if (pool == NULL)
		return;

	for (i = 0U; i < FUZZ_POOL_BYTES; i += 8U) {
		word = prng_next();
		memcpy(pool + i, &word, 8U);
	}

	/* Allocates exact-sized heap buffers for every entry length 1..320. */
	entry_buffers[0] = NULL;
	for (i = 1U; i <= FUZZ_ENTRY_MAX_LEN; i++) {
		entry_buffers[i] = (unsigned char *)malloc(i);
		check_true(entry_buffers[i] != NULL, "fuzz entry buffer alloc");
	}

	/* Allocates exact-sized heap buffers for reply length 128 and short lengths 1..127. */
	reply_buffer = (unsigned char *)malloc(sizeof(struct userfs_reply));
	check_true(reply_buffer != NULL, "fuzz reply buffer alloc");
	small_reply_buffers[0] = NULL;
	for (i = 1U; i < sizeof(struct userfs_reply); i++) {
		small_reply_buffers[i] = (unsigned char *)malloc(i);
		check_true(small_reply_buffers[i] != NULL, "fuzz short reply buffer alloc");
	}

	/* Runs 500,000 fuzz checks on userfs_check_entry() with exact-sized buffers. */
	offset = 0U;
	for (i = 0U; i < FUZZ_ENTRY_TRIALS; i++) {
		length = (size_t)(prng_next() % (FUZZ_ENTRY_MAX_LEN + 1U));
		if (offset + length > FUZZ_POOL_BYTES)
			offset = 0U;

		if (length == 0U) {
			result = userfs_check_entry(entry_buffers[1], 0U, 0U, &out_entry, &out_name);
			check_int(result, EIO, "fuzz entry length 0");
			continue;
		}

		if (entry_buffers[length] == NULL)
			continue;

		memcpy(entry_buffers[length], pool + offset, length);
		offset += length;

		/* Half the time shapes header fields so fuzzing reaches deep name and padding checks. */
		position = prng_next() & ~7ULL;
		if ((i & 1U) == 0U && length >= sizeof(struct userfs_entry)) {
			entry_header = (struct userfs_entry *)entry_buffers[length];
			name_length = (uint32_t)(entry_header->name_length % 257U);
			entry_header->position = position;
			entry_header->name_offset = (uint32_t)sizeof(struct userfs_entry);
			entry_header->name_length = name_length;
			entry_header->size = ((uint32_t)sizeof(struct userfs_entry) + name_length + 7U) & ~7U;
			if ((i & 3U) == 0U)
				entry_header->type = (i & 4U) == 0U ? S_IFREG : S_IFDIR;
		}

		/* Verifies either accepted invariants or rejection with EIO. */
		out_entry = NULL;
		out_name = NULL;
		result = userfs_check_entry(entry_buffers[length],
					    length,
					    position,
					    &out_entry,
					    &out_name);
		if (result == 0) {
			check_ptr(out_entry, entry_buffers[length], "fuzz entry out_entry");
			check_ptr(out_name, entry_buffers[length] + 32U, "fuzz entry out_name");
			check_u64(out_entry->position, position, "fuzz entry position");
			if ((size_t)out_entry->size > length || out_entry->node == 0U)
				check_true(0, "fuzz entry size and node invariants");
		} else {
			check_int(result, EIO, "fuzz entry rejected with EIO");
		}
	}

	/* Runs 500,000 fuzz checks on userfs_check_reply() with exact-sized buffers. */
	offset = 0U;
	for (i = 0U; i < FUZZ_REPLY_TRIALS; i++) {
		kind = (uint32_t)(prng_next() % 16U);
		if (kind == 15U)
			kind = USERFS_RELEASE;

		/* Periodically tests short exact-sized heap buffers with given < 128. */
		if ((i & 63U) == 63U) {
			length = (size_t)(1U + (prng_next() % (sizeof(struct userfs_reply) - 1U)));
			if (offset + length > FUZZ_POOL_BYTES)
				offset = 0U;

			/* Checks short exact-sized buffers without reading past given length. */
			if (small_reply_buffers[length] != NULL) {
				memcpy(small_reply_buffers[length], pool + offset, length);
				offset += length;
				result = userfs_check_reply((const struct userfs_reply *)small_reply_buffers[length],
							    length,
							    kind);
				check_int(result, EINVAL, "fuzz short reply buffer rejected");
			}

			continue;
		}

		/* Skips full-length trials only if allocation failed earlier. */
		if (reply_buffer == NULL)
			continue;

		/* Wraps the pool cursor when fewer than 128 bytes remain. */
		if (offset + sizeof(struct userfs_reply) > FUZZ_POOL_BYTES)
			offset = 0U;

		/* Copies 128 bytes into the exact-sized reply heap buffer. */
		memcpy(reply_buffer, pool + offset, sizeof(struct userfs_reply));
		offset += sizeof(struct userfs_reply);

		/* Half the time sets size and zero error so fuzzing reaches every field check. */
		if ((i & 1U) == 0U) {
			reply_record = (struct userfs_reply *)reply_buffer;
			reply_record->size = (uint32_t)sizeof(struct userfs_reply);
			if ((i & 2U) == 0U)
				reply_record->error = 0U;
		}

		/* Accepts only 0 or EINVAL from reply structure validation. */
		result = userfs_check_reply((const struct userfs_reply *)reply_buffer,
					    sizeof(struct userfs_reply),
					    kind);
		if (result != 0)
			check_int(result, EINVAL, "fuzz reply rejected with EINVAL");
		else
			check_int(result, 0, "fuzz reply accepted");
	}

	/* Exercises fresh per-call exact heap allocations to catch stale-buffer assumptions. */
	for (i = 0U; i < FUZZ_FRESH_TRIALS; i++) {
		length = 1U + (i % FUZZ_ENTRY_MAX_LEN);
		fresh = (unsigned char *)malloc(length);
		check_true(fresh != NULL, "fuzz fresh alloc");
		if (fresh != NULL) {
			memcpy(fresh, pool + (i * 17U) % (FUZZ_POOL_BYTES - length), length);
			result = userfs_check_entry(fresh, length, 0U, &out_entry, &out_name);
			if (result != 0)
				check_int(result, EIO, "fuzz fresh entry rejected with EIO");
			else
				check_int(result, 0, "fuzz fresh entry accepted");
			free(fresh);
		}
	}

	/* Releases every heap allocation made for the fuzz suite. */
	for (i = 1U; i < sizeof(struct userfs_reply); i++)
		free(small_reply_buffers[i]);

	free(reply_buffer);

	for (i = 1U; i <= FUZZ_ENTRY_MAX_LEN; i++)
		free(entry_buffers[i]);

	free(pool);
}
