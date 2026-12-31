/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for src/kern/block/block-table.c and the FDT helpers
 * (sysctl_fdt_sanitize, sysctl_fdt_handoff) extracted from src/kern/sysctl.c.
 *
 * Tests index walks, disappearing disks mid-walk, partition parent transport
 * inheritance, missing/present cached identities, the names of the hardware
 * and the partition table's kind, zeroed unused/padding bytes,
 * complete removal of /chosen/rng-seed and /chosen/kaslr-seed bytes, and the
 * 1 MiB sysctl_fdt() handoff and sanitize size bound.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <uapi/blkid.h>
#include <uapi/block.h>
#include <uapi/sysctl.h>
#include <uapi/system.h>

/* Suppress kernel-internal headers so host mocks supply the kernel primitives. */
#define KERN_KERN_DISK_H		1
#define KERN_KERN_BLOCK_IDENTITY_H	1
#define KERN_KERN_KCRT_H		1

/* Stub kernel constants and helpers expected by block-table.c and sysctl_fdt_sanitize. */
#define DISK_MAX		80U
#define DISK_READ_ONLY		0x00000001U
#define DISK_REMOVABLE		0x00000002U
#define DISK_PARTITION		0x00000004U
#define DISK_FILE_BACKED	0x00000010U

#define SYSCTL_FDT_HEADER_SIZE	40U
#define SYSCTL_FDT_MAGIC	0xd00dfeedU
#define SYSCTL_FDT_OLDEST_VER	17U
#define SYSCTL_FDT_MAX_DEPTH	32U
#define SYSCTL_FDT_BEGIN_NODE	1U
#define SYSCTL_FDT_END_NODE	2U
#define SYSCTL_FDT_PROP		3U
#define SYSCTL_FDT_NOP		4U
#define SYSCTL_FDT_END		9U

/* Mock disk matching the fields accessed by block-table.c. */
struct disk {
	dev_t d_dev;
	char d_name[32];
	uint32_t d_flags;
	uint32_t d_block_size;
	uint64_t d_block_count;
	struct disk *d_parent;
	uint64_t d_parent_offset;
	uint32_t d_stats_kind;
	int d_refs;
	int d_live;
	int d_has_cached_id;
	struct block_identity d_cached_id;
	char d_vendor[12];
	char d_model[48];
	char d_serial[32];
	char d_table[8];
};

#define kern_memset	memset
#define kern_memcpy	memcpy
#define kern_strcmp	strcmp
#define kern_strlen	strlen

#define MOCK_DISK_MAX	8U

static struct disk mock_disks[MOCK_DISK_MAX];
static unsigned int mock_disk_count;
static uint32_t mock_generation = 1U;
static const char *mock_handoff_key;
static uint64_t mock_handoff_values[2];
static int failures;

static struct disk *disk_at_generation(unsigned index, uint32_t *generation);
static void disk_release(struct disk *disk);
static int disk_block_info(struct disk *disk, struct kern_block_info *info);
static int block_identity_get_cached(struct disk *disk, struct block_identity *identity);
static void disk_copy_table(const struct disk *disk, char *table, size_t size);
static void test_block_names(void);
static void *hal_get_arch_handoff(const char *name);
static void check(int condition, const char *what);
static void put_be32(uint8_t *dst, uint32_t value);
static int memmem_check(const uint8_t *haystack, size_t haystack_len, const void *needle, size_t needle_len);

/* Mock disk_at_generation walking the test table. */
static struct disk *
disk_at_generation(
	unsigned index,
	uint32_t *generation)
{
	/* Samples the current generation and retains the indexed entry. */
	if (generation != NULL)
		*generation = mock_generation;
	if (index >= mock_disk_count)
		return NULL;
	mock_disks[index].d_refs++;
	return &mock_disks[index];
}

/* Mock disk_release verifying balanced references. */
static void
disk_release(
	struct disk *disk)
{
	/* Detects double-release or mismatched reference counts. */
	if (disk == NULL || disk->d_refs <= 0) {
		fprintf(stderr, "FAIL: disk_release underflow\n");
		failures++;
		return;
	}
	disk->d_refs--;
}

/* Mock disk_block_info failing with ENXIO if the disk disappeared mid-walk. */
static int
disk_block_info(
	struct disk *disk,
	struct kern_block_info *info)
{
	/* Validates the embedded header just like the real kernel helper. */
	if (info == NULL || info->version != KERN_BLOCK_VERSION ||
	    info->struct_size != sizeof(*info))
		return EINVAL;
	if (disk == NULL || disk->d_live == 0)
		return ENXIO;

	memset(info, 0, sizeof(*info));
	info->version = KERN_BLOCK_VERSION;
	info->struct_size = sizeof(*info);
	info->device = (uint32_t)disk->d_dev;
	info->parent_device = disk->d_parent != NULL ? (uint32_t)disk->d_parent->d_dev : 0U;
	info->flags = disk->d_flags & (DISK_READ_ONLY | DISK_REMOVABLE | DISK_PARTITION);
	if ((disk->d_flags & DISK_FILE_BACKED) != 0U)
		info->flags |= KERN_BLOCK_FILE_BACKED;
	info->sector_size = disk->d_block_size;
	info->sector_count = disk->d_block_count;
	info->parent_offset = disk->d_parent_offset;
	memcpy(info->name, disk->d_name, sizeof(info->name));
	return 0;
}

/* Mock block_identity_get_cached returning only pre-cached identity. */
static int
block_identity_get_cached(
	struct disk *disk,
	struct block_identity *identity)
{
	/* Simulates cache hit vs cache miss/stale without disk I/O. */
	if (disk == NULL || identity == NULL)
		return EINVAL;
	if (disk->d_has_cached_id == 0)
		return ENOENT;
	*identity = disk->d_cached_id;
	return 0;
}

/* Mock disk_copy_table giving the partition table's kind of the disk. */
static void
disk_copy_table(
	const struct disk *disk,
	char *table,
	size_t size)
{
	/* Copies the stored kind, which is always terminated here. */
	snprintf(table, size, "%s", disk->d_table);
}

/* Mock hal_get_arch_handoff returning the active test handoff entry. */
static void *
hal_get_arch_handoff(
	const char *name)
{
	/* Matches the configured handoff key when present. */
	if (mock_handoff_key != NULL && name != NULL && strcmp(name, mock_handoff_key) == 0)
		return mock_handoff_values;
	return NULL;
}

/* Pull in the real kernel block-table implementation and FDT sanitizer. */
#include "src/kern/block/block-table.c"
#include FDT_SANITIZE_SOURCE

/* Records one test assertion failure. */
static void
check(
	int condition,
	const char *what)
{
	/* Prints a diagnostic and increments failures. */
	if (condition == 0) {
		fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

/* Writes a big-endian 32-bit word. */
static void
put_be32(
	uint8_t *dst,
	uint32_t value)
{
	/* Stores MSB first. */
	dst[0] = (uint8_t)((value >> 24) & 0xffU);
	dst[1] = (uint8_t)((value >> 16) & 0xffU);
	dst[2] = (uint8_t)((value >> 8) & 0xffU);
	dst[3] = (uint8_t)(value & 0xffU);
}

/* Verifies index walk, parent transport, cache miss, gone disk, and zero bytes. */
static void
test_block_table(void)
{
	struct system_block_info req;
	struct system_block_info resp;
	size_t i;
	int error;

	/* Sets up disk 0 (nvme0n1), partition 1 (no cache), and nested child 2 (cached). */
	memset(mock_disks, 0, sizeof(mock_disks));
	mock_disk_count = 3U;
	mock_generation = 7U;

	mock_disks[0].d_dev = 10U;
	snprintf(mock_disks[0].d_name, sizeof(mock_disks[0].d_name), "nvme0n1");
	mock_disks[0].d_block_size = 512U;
	mock_disks[0].d_block_count = 2000000ULL;
	mock_disks[0].d_stats_kind = DISK_STATS_KIND_NVME;
	mock_disks[0].d_live = 1;
	mock_disks[0].d_has_cached_id = 1;
	mock_disks[0].d_cached_id.flags = KERN_BLKID_TYPE | KERN_BLKID_UUID;
	snprintf(mock_disks[0].d_cached_id.type, sizeof(mock_disks[0].d_cached_id.type), "gpt");
	snprintf(mock_disks[0].d_cached_id.uuid, sizeof(mock_disks[0].d_cached_id.uuid), "1111-2222");

	mock_disks[1].d_dev = 11U;
	snprintf(mock_disks[1].d_name, sizeof(mock_disks[1].d_name), "nvme0n1p1");
	mock_disks[1].d_flags = DISK_PARTITION;
	mock_disks[1].d_block_size = 512U;
	mock_disks[1].d_block_count = 100000ULL;
	mock_disks[1].d_parent = &mock_disks[0];
	mock_disks[1].d_parent_offset = 2048ULL;
	mock_disks[1].d_stats_kind = 0U;
	mock_disks[1].d_live = 1;
	mock_disks[1].d_has_cached_id = 0;

	mock_disks[2].d_dev = 12U;
	snprintf(mock_disks[2].d_name, sizeof(mock_disks[2].d_name), "nvme0n1p1a");
	mock_disks[2].d_flags = DISK_PARTITION;
	mock_disks[2].d_block_size = 512U;
	mock_disks[2].d_block_count = 50000ULL;
	mock_disks[2].d_parent = &mock_disks[1];
	mock_disks[2].d_parent_offset = 64ULL;
	mock_disks[2].d_stats_kind = 0U;
	mock_disks[2].d_live = 1;
	mock_disks[2].d_has_cached_id = 1;
	mock_disks[2].d_cached_id.flags = KERN_BLKID_TYPE | KERN_BLKID_LABEL;
	snprintf(mock_disks[2].d_cached_id.type, sizeof(mock_disks[2].d_cached_id.type), "ufs");
	snprintf(mock_disks[2].d_cached_id.label, sizeof(mock_disks[2].d_cached_id.label), "root");

	/* Walks indices 0..2 and checks unused/padding bytes start poisoned as 0xa5 and end 0. */
	for (i = 0U; i < 3U; i++) {
		memset(&req, 0, sizeof(req));
		req.index = (uint32_t)i;
		req.version = KERN_SYSTEM_BLOCK_VERSION;
		req.struct_size = sizeof(req);
		memset(&resp, 0xa5, sizeof(resp));

		error = block_table_describe(&req, &resp);
		check(error == 0, "block_table_describe succeeds");
		check(resp.index == (uint32_t)i, "response index matches");
		check(resp.generation == 7U, "generation matches");
		check(resp.transport == DISK_STATS_KIND_NVME, "transport inherited from parent");
		check(memcmp(resp.model, "\0\0\0\0", 4U) == 0, "model zeroed");
		check(memcmp(resp.serial, "\0\0\0\0", 4U) == 0, "serial zeroed");
		check(memcmp(resp.table, "\0\0\0\0", 4U) == 0, "table zeroed");
		check(memcmp(resp.vendor, "\0\0\0\0", 4U) == 0, "vendor zeroed");
		check(resp.reserved[0] == 0U, "reserved zeroed");
		check(resp.info.reserved[0] == 0U && resp.info.reserved[3] == 0U, "info reserved zeroed");
		check(resp.identity.reserved == 0U, "identity reserved zeroed");
	}

	/* Verifies index 1 without cache leaves identity_known == 0 and identity all zero. */
	memset(&req, 0, sizeof(req));
	req.index = 1U;
	req.version = KERN_SYSTEM_BLOCK_VERSION;
	req.struct_size = sizeof(req);
	memset(&resp, 0xa5, sizeof(resp));
	error = block_table_describe(&req, &resp);
	check(error == 0 && resp.identity_known == 0U, "uncached disk has identity_known == 0");
	for (i = 0U; i < sizeof(resp.identity); i++)
		check(((const uint8_t *)&resp.identity)[i] == 0U, "uncached identity bytes all zero");

	/* Index past end returns ENOENT. */
	req.index = 3U;
	error = block_table_describe(&req, &resp);
	check(error == ENOENT, "past-end index ENOENT");

	/* Disappearing disk mid-walk returns ENXIO, releases reference, and leaves response zeroed. */
	mock_disks[1].d_live = 0;
	req.index = 1U;
	memset(&resp, 0xa5, sizeof(resp));
	error = block_table_describe(&req, &resp);
	check(error == ENXIO, "gone disk ENXIO");
	for (i = 0U; i < sizeof(resp); i++)
		check(((const uint8_t *)&resp)[i] == 0U, "failed response zeroed");

	/* Rejects bad version, struct_size, or nonzero reserved words. */
	memset(&req, 0, sizeof(req));
	req.version = 99U;
	req.struct_size = sizeof(req);
	check(block_table_describe(&req, &resp) == EINVAL, "bad version EINVAL");

	req.version = KERN_SYSTEM_BLOCK_VERSION;
	req.struct_size = 16U;
	check(block_table_describe(&req, &resp) == EINVAL, "bad struct_size EINVAL");

	req.struct_size = sizeof(req);
	req.reserved[0] = 1U;
	check(block_table_describe(&req, &resp) == EINVAL, "nonzero reserved EINVAL");

	req.reserved[0] = 0U;
	req.vendor[sizeof(req.vendor) - 1U] = 'x';
	check(block_table_describe(&req, &resp) == EINVAL, "nonzero vendor in a request EINVAL");

	/* Ensures all disk references were returned. */
	for (i = 0U; i < 3U; i++)
		check(mock_disks[i].d_refs == 0, "no disk reference leak");
}

/*
 * Verifies the names of the hardware and the partition table's kind: blanks at
 * both ends go, inner blanks stay, a byte that cannot be printed is '?', a NUL
 * ends the name, and a partition has no name but takes its disk's table.
 */
static void
test_block_names(void)
{
	static const char serial[7] = { 'L', 0x01, 0x7f, (char)0x80, '1', 0, '2' };
	struct system_block_info req;
	struct system_block_info resp;
	struct disk *whole;
	struct disk *part;
	size_t i;
	int error;

	/* The offsets the older layout's reserved words leave. */
	check(offsetof(struct system_block_info, vendor) == 480U, "vendor offset");
	check(offsetof(struct system_block_info, reserved) == 492U, "reserved offset");
	check(sizeof(struct system_block_info) == 496U, "record size");

	/* One whole disk with names and a table, and its partition with neither. */
	memset(mock_disks, 0, sizeof(mock_disks));
	mock_disk_count = 2U;
	whole = &mock_disks[0];
	whole->d_dev = 10U;
	snprintf(whole->d_name, sizeof(whole->d_name), "sda");
	whole->d_block_size = 512U;
	whole->d_block_count = 1000ULL;
	whole->d_live = 1;
	memcpy(whole->d_vendor, " SanDisk ", 9U);
	memcpy(whole->d_model, "  Cruzer  Blade   ", 18U);
	memcpy(whole->d_serial, serial, sizeof(serial));
	snprintf(whole->d_table, sizeof(whole->d_table), "gpt");

	part = &mock_disks[1];
	part->d_dev = 11U;
	snprintf(part->d_name, sizeof(part->d_name), "sda1");
	part->d_flags = DISK_PARTITION;
	part->d_block_size = 512U;
	part->d_block_count = 100ULL;
	part->d_parent = whole;
	part->d_live = 1;

	/* The whole disk shows its cleaned names. */
	memset(&req, 0, sizeof(req));
	req.version = KERN_SYSTEM_BLOCK_VERSION;
	req.struct_size = sizeof(req);
	memset(&resp, 0xa5, sizeof(resp));
	error = block_table_describe(&req, &resp);
	check(error == 0, "named disk described");
	check(strcmp(resp.vendor, "SanDisk") == 0, "vendor trimmed");
	check(strcmp(resp.model, "Cruzer  Blade") == 0, "inner blanks of the model stay");
	check(strcmp(resp.serial, "L???1") == 0, "unprintable bytes replaced, NUL ends");
	check(strcmp(resp.table, "gpt") == 0, "table of the disk");
	for (i = strlen(resp.model); i < sizeof(resp.model); i++)
		check(resp.model[i] == '\0', "bytes after the model are zero");

	/* The partition has no names and takes its disk's table. */
	req.index = 1U;
	memset(&resp, 0xa5, sizeof(resp));
	error = block_table_describe(&req, &resp);
	check(error == 0, "partition described");
	check(resp.vendor[0] == '\0' && resp.model[0] == '\0' && resp.serial[0] == '\0', "partition has no names");
	check(strcmp(resp.table, "gpt") == 0, "partition takes its disk's table");

	/* A name of only blanks is empty, and a field filled to its end is cut. */
	req.index = 0U;
	memset(whole->d_model, ' ', sizeof(whole->d_model));
	memset(whole->d_vendor, 'A', sizeof(whole->d_vendor));
	error = block_table_describe(&req, &resp);
	check(error == 0 && resp.model[0] == '\0', "a name of blanks is empty");
	check(strcmp(resp.vendor, "AAAAAAAAAAA") == 0, "an unterminated field is cut and terminated");

	/* Ensures all disk references were returned. */
	check(mock_disks[0].d_refs == 0 && mock_disks[1].d_refs == 0, "no disk reference leak in the names case");
}

/* Helpers for assembling an FDT blob with /chosen secrets. */
struct seed_dtb {
	uint8_t blob[4096];
	uint32_t words[512];
	uint32_t word_count;
	char strings[512];
	uint32_t strings_len;
	uint32_t total_size;
};

static uint32_t
seed_add_str(
	struct seed_dtb *b,
	const char *s)
{
	uint32_t off;
	size_t len;

	/* Appends a NUL-terminated property name to the strings table. */
	len = strlen(s) + 1U;
	off = b->strings_len;
	memcpy(b->strings + off, s, len);
	b->strings_len += (uint32_t)len;
	return off;
}

static void
seed_emit_word(
	struct seed_dtb *b,
	uint32_t w)
{
	uint8_t bytes[4];
	uint32_t encoded;

	/* Stores one big-endian word in the structure stream. */
	put_be32(bytes, w);
	memcpy(&encoded, bytes, 4U);
	b->words[b->word_count++] = encoded;
}

static void
seed_begin_node(
	struct seed_dtb *b,
	const char *name)
{
	size_t len;
	size_t words;
	uint8_t *dst;

	/* Emits begin-node token and padded name. */
	seed_emit_word(b, SYSCTL_FDT_BEGIN_NODE);
	len = strlen(name) + 1U;
	words = (len + 3U) / 4U;
	dst = (uint8_t *)(b->words + b->word_count);
	memset(dst, 0, words * 4U);
	memcpy(dst, name, len);
	b->word_count += (uint32_t)words;
}

static void
seed_add_prop(
	struct seed_dtb *b,
	const char *name,
	const void *val,
	uint32_t len)
{
	uint32_t off;
	uint32_t words;
	uint8_t *dst;

	/* Emits property header and padded payload. */
	off = seed_add_str(b, name);
	seed_emit_word(b, SYSCTL_FDT_PROP);
	seed_emit_word(b, len);
	seed_emit_word(b, off);
	words = (len + 3U) / 4U;
	dst = (uint8_t *)(b->words + b->word_count);
	memset(dst, 0, words * 4U);
	if (len > 0U)
		memcpy(dst, val, len);
	b->word_count += words;
}

/* Verifies sysctl_fdt_sanitize leaves zero seed bytes anywhere in the blob. */
static void
test_fdt_seed_scrubbing(void)
{
	struct seed_dtb b;
	uint8_t rng_seed[16];
	uint8_t kaslr_seed[16];
	uint8_t mac[6];
	uint32_t off_struct;
	uint32_t size_struct;
	uint32_t off_strings;
	uint32_t total;
	size_t i;
	size_t j;
	int rng_seen;
	int kaslr_seen;
	int error;

	/* Uses distinct high-bit bytes (0x81..0xa0) absent from ASCII and headers. */
	for (i = 0U; i < sizeof(rng_seed); i++) {
		rng_seed[i] = (uint8_t)(0x81U + i);
		kaslr_seed[i] = (uint8_t)(0x91U + i);
	}
	mac[0] = 0x02U;
	mac[1] = 0x00U;
	mac[2] = 0x11U;
	mac[3] = 0x22U;
	mac[4] = 0x33U;
	mac[5] = 0x44U;

	memset(&b, 0, sizeof(b));
	seed_begin_node(&b, "");
	seed_add_prop(&b, "serial-number", "SN987654", 9U);

	seed_begin_node(&b, "chosen");
	seed_add_prop(&b, "bootargs", "console=ttyS0", 14U);
	seed_add_prop(&b, "rng-seed", rng_seed, sizeof(rng_seed));
	seed_add_prop(&b, "kaslr-seed", kaslr_seed, sizeof(kaslr_seed));
	seed_emit_word(&b, SYSCTL_FDT_END_NODE);

	seed_begin_node(&b, "ethernet");
	seed_add_prop(&b, "local-mac-address", mac, sizeof(mac));
	seed_emit_word(&b, SYSCTL_FDT_END_NODE);

	seed_emit_word(&b, SYSCTL_FDT_END_NODE);
	seed_emit_word(&b, SYSCTL_FDT_END);

	off_struct = 56U;
	size_struct = b.word_count * 4U;
	off_strings = off_struct + size_struct;
	total = off_strings + b.strings_len;
	put_be32(b.blob + 0U, SYSCTL_FDT_MAGIC);
	put_be32(b.blob + 4U, total);
	put_be32(b.blob + 8U, off_struct);
	put_be32(b.blob + 12U, off_strings);
	put_be32(b.blob + 16U, 40U);
	put_be32(b.blob + 20U, 17U);
	put_be32(b.blob + 24U, 16U);
	put_be32(b.blob + 32U, b.strings_len);
	put_be32(b.blob + 36U, size_struct);
	memcpy(b.blob + off_struct, b.words, size_struct);
	memcpy(b.blob + off_strings, b.strings, b.strings_len);

	/* Confirms the seed bytes are present before scrubbing. */
	rng_seen = 0;
	kaslr_seen = 0;
	for (i = 0U; i + sizeof(rng_seed) <= total; i++) {
		if (memcmp(b.blob + i, rng_seed, sizeof(rng_seed)) == 0)
			rng_seen = 1;
		if (memcmp(b.blob + i, kaslr_seed, sizeof(kaslr_seed)) == 0)
			kaslr_seen = 1;
	}
	check(rng_seen != 0 && kaslr_seen != 0, "seeds present before sanitize");

	/* Scrubs the copy in place. */
	error = sysctl_fdt_sanitize(b.blob, total);
	check(error == 0, "sysctl_fdt_sanitize succeeds");

	/* Verifies not a single byte of either seed remains anywhere in the blob. */
	for (i = 0U; i < total; i++) {
		for (j = 0U; j < sizeof(rng_seed); j++) {
			check(b.blob[i] != rng_seed[j], "no rng-seed byte remains");
			check(b.blob[i] != kaslr_seed[j], "no kaslr-seed byte remains");
		}
	}

	/* Verifies bootargs, serial-number, and local-mac-address remain intact. */
	check(memmem_check(b.blob, total, "console=ttyS0", 14U) != 0, "bootargs preserved");
	check(memmem_check(b.blob, total, "SN987654", 9U) != 0, "serial-number preserved");
	check(memmem_check(b.blob, total, mac, sizeof(mac)) != 0, "MAC address preserved");

	/* Rejects a truncated blob and sizes above the 1 MiB sysctl limit. */
	check(sysctl_fdt_sanitize(b.blob, total - 4U) == EINVAL, "truncated blob rejected");
	check(sysctl_fdt_sanitize(b.blob, (1U * 1024U * 1024U) + 4U) == EINVAL, "over-1MiB blob rejected");
	check(sysctl_fdt_sanitize(b.blob, 2U * 1024U * 1024U) == EINVAL, "2MiB blob rejected");
}

/* Verifies sysctl_fdt_handoff bounds all platform handoff limits to 1 MiB. */
static void
test_fdt_handoff_limit(void)
{
	uint64_t physical_address;
	size_t limit;

	/* Missing handoff returns ENOENT. */
	mock_handoff_key = NULL;
	check(sysctl_fdt_handoff(&physical_address, &limit) == ENOENT, "missing handoff ENOENT");

	/* rpi5.fdt caps limit at 1 MiB. */
	mock_handoff_key = "rpi5.fdt";
	mock_handoff_values[0] = 0x100000ULL;
	mock_handoff_values[1] = 0ULL;
	physical_address = 0ULL;
	limit = 0U;
	check(sysctl_fdt_handoff(&physical_address, &limit) == 0 &&
	    physical_address == 0x100000ULL &&
	    limit == (1U * 1024U * 1024U),
	    "rpi5 handoff limit is 1 MiB");

	/* rpi4.fdt caps limit at 1 MiB. */
	mock_handoff_key = "rpi4.fdt";
	mock_handoff_values[0] = 0x200000ULL;
	physical_address = 0ULL;
	limit = 0U;
	check(sysctl_fdt_handoff(&physical_address, &limit) == 0 &&
	    physical_address == 0x200000ULL &&
	    limit == (1U * 1024U * 1024U),
	    "rpi4 handoff limit is 1 MiB");

	/* riscv64.fdt clamps ranges larger than 1 MiB down to 1 MiB. */
	mock_handoff_key = "riscv64.fdt";
	mock_handoff_values[0] = 0x80200000ULL;
	mock_handoff_values[1] = 2U * 1024U * 1024U;
	physical_address = 0ULL;
	limit = 0U;
	check(sysctl_fdt_handoff(&physical_address, &limit) == 0 &&
	    physical_address == 0x80200000ULL &&
	    limit == (1U * 1024U * 1024U),
	    "riscv64 handoff clamps 2 MiB to 1 MiB");

	/* riscv64.fdt preserves ranges smaller than 1 MiB. */
	mock_handoff_values[1] = 65536ULL;
	physical_address = 0ULL;
	limit = 0U;
	check(sysctl_fdt_handoff(&physical_address, &limit) == 0 &&
	    physical_address == 0x80200000ULL &&
	    limit == 65536U,
	    "riscv64 handoff preserves sub-1MiB size");

	mock_handoff_key = NULL;
}

/* Searches haystack for needle without relying on GNU memmem. */
static int
memmem_check(
	const uint8_t *haystack,
	size_t haystack_len,
	const void *needle,
	size_t needle_len)
{
	size_t i;

	/* Scans every candidate offset. */
	if (needle_len == 0U || needle_len > haystack_len)
		return 0;
	for (i = 0U; i <= haystack_len - needle_len; i++) {
		if (memcmp(haystack + i, needle, needle_len) == 0)
			return 1;
	}
	return 0;
}

int
main(void)
{
	test_block_table();
	test_block_names();
	test_fdt_seed_scrubbing();
	test_fdt_handoff_limit();

	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
