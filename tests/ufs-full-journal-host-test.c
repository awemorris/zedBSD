/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reproduces and checks UFS batched journal retention when nearly-full
 * volumes are unmounted and remounted.
 *
 * Scenarios:
 *   small-4m    48 MiB volume, default table (4 MiB journal), fill -> remount
 *   large-16m   160 MiB volume, default table (16 MiB journal), repeated fill -> remount
 *   mkfs-4m     48 MiB volume, mkfs-recorded 4 MiB journal, fill -> remount
 *   mkfs-16m    160 MiB volume, mkfs-recorded 16 MiB journal, repeated fill -> remount
 *   grow        160 MiB volume, a journal made while it was almost full grows only when the whole size fits
 *   file-cut    48 MiB volume, a journal whose file was cut is made again
 *   says-why    48 MiB volume, a mount without a journal says why in one line
 *   mkfs-none   48 MiB volume made without a journal
 *
 * Expected contract:
 *   - Remounting a nearly-full volume preserves the existing journal size
 *     and never drops the journal.
 *   - Whenever a mount decides to run without a journal, it emits at least
 *     one log line explaining why.
 *
 * Build and run with tests/ufs-full-journal-host-test.sh.
 */

#include "volume-host-harness.inc"
#include <uapi/statvfs.h>

/* Superblock and batched journal on-disk layout constants. */
#define TEST_SBLOCK_OFFSET	65536U
#define TEST_LOCATOR_OFFSET	1220U
#define TEST_LOCATOR_MAGIC	0x4c334a5aU
#define TEST_HEADER_MAGIC	0x334a555aU
#define TEST_J3_VERSION		2U

/* Iteration upper bounds for small and large volume loops. */
#define TEST_SMALL_ITERS	3U
#define TEST_LARGE_ITERS	10U

/* Per-file cap while filling a volume (64 MiB) and write chunk sizes. */
#define TEST_FILL_FILE_MAX	(64U * 1024U * 1024U)
#define TEST_FILL_CHUNK_LARGE	(256U * 1024U)
#define TEST_FILL_CHUNK_SMALL	4096U

/* Log lines captured during a single mount call. */
static char mount_logs[1024];
static size_t mount_logs_len;
static unsigned mount_log_count;

/* The journal's worker, which the read-ahead's threads must not take the place of. */
static void (*journal_worker)(void *);
static void *journal_worker_argument;

/* Counter for unique filler file names across remount iterations. */
static unsigned fill_file_seq;

/* Reusable zeroed write buffer for filling volumes. */
static uint8_t fill_buf[TEST_FILL_CHUNK_LARGE];

static void scenario_small_4m(void);
static void scenario_large_16m(void);
static void scenario_mkfs_4m(void);
static void scenario_mkfs_16m(void);
static void scenario_grow(void);
static void scenario_file_cut(void);
static void scenario_says_why(void);
static void scenario_mkfs_none(void);
static void volume_mount_flags(uint64_t flags);
static void pad_file(const char *name, uint64_t bytes);
static void remove_file(const char *name);
static uint64_t free_now(void);
static uint64_t journal_now(void);
static void run_full_remount(const char *tag, uint64_t expected_initial_bytes, unsigned max_iters);
static void capture_mount_log(const char *line);
static void volume_mount_logged(void);
static void volume_unmount(void);
static void fill_volume(void);
static void query_state(uint64_t *free_bytes, int *journal_present, uint64_t *journal_bytes, int *write_cached);
static uint32_t load_le32(const uint8_t *p);
static uint64_t load_le64(const uint8_t *p);
static uint32_t fnv1a_32(const uint8_t *data, size_t len);

/* Scenarios by name. */
static const struct scenario scenarios[] = {
	{ "small-4m", scenario_small_4m },
	{ "large-16m", scenario_large_16m },
	{ "mkfs-4m", scenario_mkfs_4m },
	{ "mkfs-16m", scenario_mkfs_16m },
	{ "grow", scenario_grow },
	{ "file-cut", scenario_file_cut },
	{ "says-why", scenario_says_why },
	{ "mkfs-none", scenario_mkfs_none }
};

int
main(
	int argc,
	char **argv)
{
	return run_scenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]), argc, argv);
}

static void
scenario_small_4m(void)
{
	run_full_remount("small-4m", UINT64_C(4) * 1024U * 1024U, TEST_SMALL_ITERS);
}

static void
scenario_large_16m(void)
{
	run_full_remount("large-16m", UINT64_C(16) * 1024U * 1024U, TEST_LARGE_ITERS);
}

static void
scenario_mkfs_4m(void)
{
	run_full_remount("mkfs-4m", UINT64_C(4) * 1024U * 1024U, TEST_SMALL_ITERS);
}

static void
scenario_mkfs_16m(void)
{
	run_full_remount("mkfs-16m", UINT64_C(16) * 1024U * 1024U, TEST_LARGE_ITERS);
}

/*
 * A journal made while the volume was almost full grows once the space is
 * back: not for a little more room, but when the wanted size is reached.
 */
static void
scenario_grow(void)
{
	uint64_t first;

	/* Without a journal, leaves about 44 MiB of the volume free. */
	volume_mount_flags(MOUNT_NO_JOURNAL);
	CHECK(journal_now() == 0);
	pad_file("step", UINT64_C(12) << 20);
	pad_file("pad", free_now() - (UINT64_C(44) << 20));
	volume_unmount();

	/* The journal takes an eighth of that. */
	volume_mount_logged();
	first = journal_now();
	printf("first %llu\n", (unsigned long long)first);
	CHECK(first >= (UINT64_C(4) << 20) && first < (UINT64_C(7) << 20));
	remove_file("step");
	volume_unmount();

	/* A little more room does not make it again. */
	volume_mount_logged();
	printf("more room %llu\n", (unsigned long long)journal_now());
	CHECK(journal_now() == first);
	CHECK(mount_log_count == 0);
	remove_file("pad");
	volume_unmount();

	/* Room for the whole size does. */
	volume_mount_logged();
	printf("all the room %llu\n", (unsigned long long)journal_now());
	CHECK(journal_now() == UINT64_C(16) << 20);
	volume_unmount();
}

/* A journal whose file no longer holds it is made again, never used as it is. */
static void
scenario_file_cut(void)
{
	uint64_t journal;
	uint64_t fragment;
	size_t at;
	unsigned cut;

	volume_mount_logged();
	journal = journal_now();
	CHECK(journal == UINT64_C(4) << 20);
	volume_unmount();

	/* Finds the journal's inode by its first block and its size, and cuts the size. */
	fragment = load_le64(image + TEST_SBLOCK_OFFSET + TEST_LOCATOR_OFFSET + 8U);
	cut = 0;
	for (at = 0; at + 256U <= image_bytes; at += 256U) {
		if (load_le64(image + at + 112U) != fragment || load_le64(image + at + 16U) != journal)
			continue;
		kern_memset(image + at + 16U, 0, 8);
		image[at + 17U] = 0x20;
		cut++;
	}
	CHECK(cut == 1U);
	ANSWER(buf_invalidate_disk(volume_disk, 0), 0);

	volume_mount_logged();
	CHECK(kern_strstr(mount_logs, "making the batched journal") != NULL);
	CHECK(journal_now() == journal);
	volume_unmount();
}

/* A mount that goes on without a journal says so in one line. */
static void
scenario_says_why(void)
{
	/* The mount asked for none. */
	volume_mount_flags(MOUNT_NO_JOURNAL);
	printf("nojournal: %u lines: %s\n", mount_log_count, mount_logs);
	CHECK(journal_now() == 0);
	CHECK(mount_log_count == 1U && kern_strstr(mount_logs, "journal") != NULL);
	pad_file("pad", free_now() - (UINT64_C(3) << 20));
	volume_unmount();

	/* The volume has too little room for one. */
	volume_mount_logged();
	printf("no room: %u lines: %s\n", mount_log_count, mount_logs);
	CHECK(journal_now() == 0);
	CHECK(mount_log_count == 1U && kern_strstr(mount_logs, "journal") != NULL);
	volume_unmount();
}

/* A volume made without a journal gets none, and its mount says so. */
static void
scenario_mkfs_none(void)
{
	volume_mount_logged();
	printf("mkfs-none: %u lines: %s\n", mount_log_count, mount_logs);
	CHECK(journal_now() == 0);
	CHECK(mount_log_count == 1U && kern_strstr(mount_logs, "journal") != NULL);
	volume_unmount();
}

/* Makes a file of about bytes bytes, and writes the volume out. */
static void
pad_file(
	const char *name,
	uint64_t bytes)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *inode;
	struct file file;
	uint64_t done;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	inode = NULL;
	ANSWER(inode_create(volume->m_root, &component, &request, &inode), 0);
	kern_memset(&file, 0, sizeof(file));
	file.f_inode = inode;
	file.f_ops = inode->i_fop;
	for (done = 0; done < bytes; done += TEST_FILL_CHUNK_LARGE) {
		CHECK(file.f_ops->pwrite(&file, fill_buf, TEST_FILL_CHUNK_LARGE, (off_t)done) == (ssize_t)TEST_FILL_CHUNK_LARGE);
		if (done % (4U * 1024U * 1024U) == 0)
			CHECK(mount_sync_all() == 0);
	}
	inode_release(inode);
	CHECK(mount_sync_all() == 0);
}

/* Removes a file of the volume's root. */
static void
remove_file(
	const char *name)
{
	struct componentname component;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	ANSWER(inode_unlink(volume->m_root, &component), 0);

	/* The journal's worker gives its blocks back. */
	thread_entry = journal_worker;
	thread_argument = journal_worker_argument;
	worker_pass();
	CHECK(mount_sync_all() == 0);
}

/* Reports the volume's free bytes. */
static uint64_t
free_now(void)
{
	uint64_t free_bytes;
	uint64_t journal_bytes;
	int journal_present;
	int write_cached;

	query_state(&free_bytes, &journal_present, &journal_bytes, &write_cached);
	return free_bytes;
}

/* Reports the size of the journal the volume names, or zero. */
static uint64_t
journal_now(void)
{
	uint64_t free_bytes;
	uint64_t journal_bytes;
	int journal_present;
	int write_cached;

	query_state(&free_bytes, &journal_present, &journal_bytes, &write_cached);
	return journal_bytes;
}

/*
 * Mounts the volume, records initial journal state, then loops:
 * fill to near-full -> unmount -> remount -> observe state.
 * Stops early once the journal has dropped (after recording that iteration)
 * or at max_iters, then asserts the expected retention and logging contract.
 */
static void
run_full_remount(
	const char *tag,
	uint64_t expected_initial_bytes,
	unsigned max_iters)
{
	uint64_t free_bytes;
	uint64_t journal_bytes;
	uint64_t initial_bytes;
	uint64_t shrunk_from;
	uint64_t shrunk_to;
	int journal_present;
	int write_cached;
	int shrunk;
	int dropped;
	int silent_drop;
	unsigned iter;
	unsigned shrunk_iter;
	unsigned dropped_iter;

	shrunk = 0;
	dropped = 0;
	silent_drop = 0;
	shrunk_from = 0;
	shrunk_to = 0;
	shrunk_iter = 0;
	dropped_iter = 0;

	/* Iteration 0: initial mount on the freshly formatted volume. */
	volume_mount_logged();
	query_state(&free_bytes, &journal_present, &journal_bytes, &write_cached);
	printf("ROW\t%s\t%u\t%llu\t%d\t%llu\t%d\t%u\t%s\n",
	    tag, 0U, (unsigned long long)free_bytes, journal_present,
	    (unsigned long long)journal_bytes, write_cached, mount_log_count,
	    mount_log_count != 0 ? mount_logs : "(none)");
	fflush(NULL);

	CHECK(journal_present == 1);
	CHECK(journal_bytes == expected_initial_bytes);
	CHECK(write_cached == 1);
	initial_bytes = journal_bytes;

	/* Repeatedly fill remaining space, unmount, and remount. */
	for (iter = 1U; iter <= max_iters; iter++) {
		fill_volume();
		volume_unmount();
		volume_mount_logged();
		query_state(&free_bytes, &journal_present, &journal_bytes, &write_cached);
		printf("ROW\t%s\t%u\t%llu\t%d\t%llu\t%d\t%u\t%s\n",
		    tag, iter, (unsigned long long)free_bytes, journal_present,
		    (unsigned long long)journal_bytes, write_cached, mount_log_count,
		    mount_log_count != 0 ? mount_logs : "(none)");
		fflush(NULL);

		if (journal_present && journal_bytes != initial_bytes && !shrunk) {
			shrunk = 1;
			shrunk_iter = iter;
			shrunk_from = initial_bytes;
			shrunk_to = journal_bytes;
		}
		if (!journal_present) {
			dropped = 1;
			dropped_iter = iter;
			if (mount_log_count == 0)
				silent_drop = 1;
			break;
		}
	}

	volume_unmount();

	/* Contract checks: never shrink, never drop, and never disable silently. */
	if (shrunk) {
		printf("FAIL %s: journal size changed at iter %u (%llu -> %llu bytes)\n",
		    tag, shrunk_iter, (unsigned long long)shrunk_from,
		    (unsigned long long)shrunk_to);
	}
	if (dropped) {
		printf("FAIL %s: journal dropped at iter %u (log_count=%u)\n",
		    tag, dropped_iter, mount_log_count);
	}
	if (silent_drop) {
		printf("FAIL %s: journal dropped at iter %u with 0 log lines\n",
		    tag, dropped_iter);
	}
	CHECK(!shrunk && !dropped && !silent_drop);
}

/* Appends a single kern_logf line to the current mount's capture buffer. */
static void
capture_mount_log(
	const char *line)
{
	size_t len;
	size_t avail;

	len = kern_strlen(line);
	while (len > 0 && (line[len - 1U] == '\n' || line[len - 1U] == '\r'))
		len--;
	mount_log_count++;

	if (mount_logs_len > 0 && mount_logs_len + 3U < sizeof(mount_logs)) {
		mount_logs[mount_logs_len++] = ' ';
		mount_logs[mount_logs_len++] = '|';
		mount_logs[mount_logs_len++] = ' ';
	}
	if (mount_logs_len + 1U < sizeof(mount_logs)) {
		avail = sizeof(mount_logs) - 1U - mount_logs_len;
		if (len > avail)
			len = avail;
		kern_memcpy(mount_logs + mount_logs_len, line, len);
		mount_logs_len += len;
		mount_logs[mount_logs_len] = '\0';
	}
}

/* Mounts the volume on /vol while capturing all kern_logf output. */
static void
volume_mount_logged(void)
{
	volume_mount_flags(0);
}

/* Mounts the volume on /vol with flags while capturing all kern_logf output. */
static void
volume_mount_flags(
	uint64_t flags)
{
	struct fat_mount_args args;
	struct path directory;

	mount_logs[0] = '\0';
	mount_logs_len = 0;
	mount_log_count = 0;
	during_log = capture_mount_log;

	kern_memset(&args, 0, sizeof(args));
	args.fspec = "sda";
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	ANSWER(mount_at("ufs", &directory, "vol", flags, &args, &volume), 0);
	path_release(&directory);

	during_log = NULL;

	/* Keeps the journal's worker, the last thread the mount made. */
	journal_worker = thread_entry;
	journal_worker_argument = thread_argument;
}

/* Unmounts /vol cleanly. */
static void
volume_unmount(void)
{
	thread_entry = journal_worker;
	thread_argument = journal_worker_argument;
	ANSWER(unmount("/vol", 0), 0);
	volume = NULL;
}

/* Writes files until the volume has no free blocks left for further writes. */
static void
fill_volume(void)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *inode;
	struct file file;
	char name[32];
	off_t offset;
	ssize_t wrote;
	size_t chunk;
	int error;
	int hit_full;

	hit_full = 0;
	chunk = TEST_FILL_CHUNK_LARGE;

	while (!hit_full) {
		(void)snprintf(name, sizeof(name), "fill-%05u", fill_file_seq++);
		component.cn_nameptr = name;
		component.cn_namelen = kern_strlen(name);
		component.cn_flags = 0;
		CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
		inode = NULL;
		error = inode_create(volume->m_root, &component, &request, &inode);
		if (error == ENOSPC)
			break;
		CHECK(error == 0);

		kern_memset(&file, 0, sizeof(file));
		file.f_inode = inode;
		file.f_ops = inode->i_fop;
		offset = 0;

		while (offset < (off_t)TEST_FILL_FILE_MAX) {
			wrote = file.f_ops->pwrite(&file, fill_buf, chunk, offset);
			if (wrote > 0) {
				offset += wrote;
				if ((offset % (4 * 1024 * 1024)) == 0)
					CHECK(mount_sync_all() == 0);
			}
			if (wrote != (ssize_t)chunk) {
				if (chunk > TEST_FILL_CHUNK_SMALL) {
					chunk = TEST_FILL_CHUNK_SMALL;
					continue;
				}
				hit_full = 1;
				break;
			}
		}
		inode_release(inode);
		CHECK(mount_sync_all() == 0);
	}
}

/* Reads free space, on-disk journal presence/size, and write_cached flag. */
static void
query_state(
	uint64_t *free_bytes,
	int *journal_present,
	uint64_t *journal_bytes,
	int *write_cached)
{
	struct statvfs st;
	const uint8_t *locator;
	const uint8_t *header;
	uint64_t fragment;
	uint64_t nonce;
	uint64_t header_off;
	uint64_t total_sectors;
	uint32_t magic;
	uint32_t version;
	uint32_t sum;

	kern_memset(&st, 0, sizeof(st));
	CHECK(volume->m_type->statvfs(volume, &st) == 0);
	*free_bytes = (uint64_t)st.f_bfree * (uint64_t)st.f_frsize;
	*write_cached = (volume_disk->d_flags & DISK_WRITE_CACHED) != 0 ? 1 : 0;
	*journal_present = 0;
	*journal_bytes = 0;

	/* Parse the superblock journal locator from the backing image. */
	locator = image + TEST_SBLOCK_OFFSET + TEST_LOCATOR_OFFSET;
	magic = load_le32(locator);
	version = load_le32(locator + 4U);
	sum = load_le32(locator + 24U);
	if (magic != TEST_LOCATOR_MAGIC || version != TEST_J3_VERSION ||
	    sum != fnv1a_32(locator, 24U))
		return;

	fragment = load_le64(locator + 8U);
	nonce = load_le64(locator + 16U);
	header_off = fragment * (uint64_t)st.f_frsize;
	if (header_off + 32U > image_bytes)
		return;

	header = image + header_off;
	if (load_le32(header) != TEST_HEADER_MAGIC ||
	    load_le32(header + 4U) != TEST_J3_VERSION ||
	    load_le64(header + 8U) != nonce)
		return;

	total_sectors = load_le64(header + 24U);
	*journal_present = 1;
	*journal_bytes = total_sectors * TEST_SECTOR;
}

static uint32_t
load_le32(
	const uint8_t *p)
{
	return (uint32_t)p[0] |
	    ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) |
	    ((uint32_t)p[3] << 24);
}

static uint64_t
load_le64(
	const uint8_t *p)
{
	return (uint64_t)load_le32(p) | ((uint64_t)load_le32(p + 4U) << 32);
}

static uint32_t
fnv1a_32(
	const uint8_t *data,
	size_t len)
{
	uint32_t sum;
	size_t i;

	sum = 2166136261U;
	for (i = 0; i < len; i++) {
		sum ^= data[i];
		sum *= 16777619U;
	}
	return sum;
}

/* Unreachable stubs referenced by mount_private_lookup() under gcc link. */
int
cwdinfo_init(
	struct cwdinfo *context,
	const struct path *root)
{
	(void)context;
	(void)root;
	CHECK(0);
	return 0;
}

void
cwdinfo_destroy(
	struct cwdinfo *context)
{
	(void)context;
	CHECK(0);
}

int
namei_path_at(
	struct cwdinfo *context,
	const char *path,
	struct path *result)
{
	(void)context;
	(void)path;
	(void)result;
	CHECK(0);
	return 0;
}
