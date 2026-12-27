/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 * SPDX-License-Identifier: Zlib
 */

/*
 * The batched journal's writer limits of ranges and payload, on a volume of
 * 4096-byte blocks (where the descriptor is rounded up to whole blocks and
 * the commit record is written with its whole block) and on one of 512-byte
 * blocks.  Each case writes metadata straight into the journal with the gate
 * shut off, so that a write past the limit commits what is there first,
 * commits, and takes the image as after a power cut with the homes of the
 * last commit destroyed: the next mount has to replay them.
 *
 * The limits are worked out by hand.  On the 4096-byte volume the journal
 * is 4 MiB (8192 sectors) and the header one block of 32 KiB (64 sectors), so
 * a slot is (8192 - 64) / 2 = 4064 sectors, ranges 2048 and the descriptor
 * (64 + 2048 * 16) / 512 = 64.125, so 65 sectors.  The layout's payload is
 * 4064 - 65 - 1 = 3998; a writer keeps 7 less (the record's block), 3991,
 * and 4 ranges less (the descriptor's rounding), 2044.  On the 512-byte
 * volume nothing is taken from the layout: 2048 ranges.
 *
 * The unaligned scenario, on the 4096-byte volume, makes the slots end
 * within a block: the commit record then needs memory for the disk's bounce
 * buffer, so with the heap refused a sync fails, keeping the transaction
 * and the volume writable, and goes through once the heap is back.
 *
 * The cut scenario leaves a commit's image, its homes destroyed, and the
 * list of its writes in the files LIMITS_CUT and LIMITS_CUT.list name; the
 * replay scenario mounts such an image and checks them.  Built against
 * another kernel (LIMITS_OTHER_KERNEL), the pair shows that the commits of
 * each replay under the other.
 *
 * Build and run it with tests/ufs-journal-limits-host-test.sh.  With
 * LIMITS_ANY set the limits and the commit counts are not checked, only
 * that each replay brings every write home: a kernel with other limits
 * shows with it whether its commits replay.
 */

#include "volume-host-harness.inc"
#include "ufs-journal-limits-shim.h"

extern char *getenv(const char *);
extern int snprintf(char *, size_t, const char *, ...);
extern long write(int, const void *, unsigned long);
extern int close(int);
extern void *malloc(size_t);
extern void free(void *);

/* The file whose data blocks the cases write into, and its size. */
#define TARGET_BYTES		(2U * 1024U * 1024U)

/* The sectors between the starts of two targets, the most one write covers. */
#define TARGET_STRIDE		2U

/* The sectors of the file the targets lie in. */
#define TARGET_SECTORS		(TARGET_BYTES / 512U)

/* The mark at the head of every sector of the file, to find it in the image. */
#define TARGET_MAGIC		0x54524754U

/* Where each sector of the file lies in the image, in sectors. */
static uint64_t target_at[TARGET_SECTORS];

/* A case: how many writes, how many of them of two sectors, and the commits it takes. */
struct limit_case {
	const char *name;
	unsigned writes;
	unsigned doubles;
	unsigned commits;
};

static void mount_volume(void);
static void unmount_volume(void);
static void find_targets(void);
static void run_case(const struct limit_case *which);
static void scenario_4kn(void);
static void scenario_512(void);
static void scenario_cut(void);
static void scenario_replay(void);
#ifndef LIMITS_OTHER_KERNEL
static void scenario_unaligned(void);
#endif

/* The volume of 4096-byte blocks or of 512-byte ones. */
static const char *volume_kind;

/*
 * Runs the scenario its first argument names on the image its second names;
 * without one, lists them.
 */
int
main(
	int argc,
	char **argv)
{
	static const struct scenario scenarios[] = {
		{ "4kn", scenario_4kn },
		{ "512", scenario_512 },
		{ "cut", scenario_cut },
		{ "replay", scenario_replay },
#ifndef LIMITS_OTHER_KERNEL
		{ "unaligned", scenario_unaligned },
#endif
	};
	int status;

	volume_kind = getenv("LIMITS_VOLUME");
	if (volume_kind != NULL && kern_strcmp(volume_kind, "4kn") == 0) {
		disk_sector_size = 4096U;
	}

	/* The harness runs it. */
	status = run_scenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]), argc, argv);
	return status;
}

/*
 * The truncates here carry no credential and are not a change of content the
 * set-id bits answer to, so neither of these is ever asked.
 */
int
vfs_clear_setid_on_content_change(
	struct inode *inode)
{
	(void)inode;
	CHECK(0);
	return 0;
}

int
vfs_clear_setid_on_write(
	struct inode *inode,
	const struct ucred *cred)
{
	(void)inode;
	(void)cred;
	CHECK(0);
	return 0;
}

/* Mounts the volume for writing, with its journal. */
static void
mount_volume(void)
{
	struct fat_mount_args args;
	struct path directory;

	kern_memset(&args, 0, sizeof(args));
	args.fspec = "sda";
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	CHECK(mount_at("ufs", &directory, "vol", 0U, &args, &volume) == 0);
	path_release(&directory);
}

/* Unmounts it, everything written out. */
static void
unmount_volume(void)
{
	CHECK(mount_sync_all() == 0);
	CHECK(unmount("/vol", 0) == 0);
}

/*
 * Makes the file whose sectors the cases write, each sector marked with its
 * number, and finds where each one lies in the image.
 */
static void
find_targets(void)
{
	static uint8_t chunk[32768];
	struct inode_creation_request request;
	struct componentname component;
	struct file open_file;
	struct inode *file;
	uint32_t magic;
	uint32_t number;
	size_t offset;
	size_t at;
	unsigned found;
	unsigned n;

	component.cn_nameptr = "targets";
	component.cn_namelen = 7;
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	CHECK(inode_create(volume->m_root, &component, &request, &file) == 0);
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	for (offset = 0; offset < TARGET_BYTES; offset += sizeof(chunk)) {
		for (n = 0; n < sizeof(chunk) / 512U; n++) {
			magic = TARGET_MAGIC;
			number = (uint32_t)(offset / 512U) + n;
			kern_memset(chunk + n * 512U, 0x11, 512U);
			kern_memcpy(chunk + n * 512U, &magic, sizeof(magic));
			kern_memcpy(chunk + n * 512U + 4U, &number, sizeof(number));
		}
		CHECK(open_file.f_ops->pwrite(&open_file, chunk, sizeof(chunk), (off_t)offset) == (ssize_t)sizeof(chunk));
	}
	inode_release(file);
	CHECK(mount_sync_all() == 0);

	found = 0;
	for (at = 0; at + 512U <= image_bytes; at += 512U) {
		kern_memcpy(&magic, image + at, sizeof(magic));
		if (magic != TARGET_MAGIC)
			continue;
		kern_memcpy(&number, image + at + 4U, sizeof(number));
		if (number >= TARGET_SECTORS)
			continue;
		target_at[number] = at / 512U;
		found++;
	}
	CHECK(found == TARGET_SECTORS);
}

/* The bytes the n-th write of a case puts into its two sectors at most. */
static void
pattern_of(
	unsigned n,
	uint8_t *bytes)
{
	unsigned i;

	for (i = 0; i < 2U * 512U; i++)
		bytes[i] = (uint8_t)(n * 13U + i + 1U);
}

/*
 * Runs one case on a volume that has the targets: the writes, the commit,
 * the homes of the last commit destroyed, the replay.
 */
static void
run_case(
	const struct limit_case *which)
{
	static uint8_t bytes[2U * 512U];
	static uint64_t sequences[TARGET_SECTORS / TARGET_STRIDE];
	struct test_journal_limits limits;
	uint8_t *cut;
	uint64_t first;
	uint64_t last;
	unsigned commits;
	unsigned n;
	uint32_t count;
	uint64_t at;

	CHECK(which->writes <= TARGET_SECTORS / TARGET_STRIDE);
	mount_volume();
	test_journal_gate(volume, 0);
	test_journal_limits(volume, &limits);
	first = limits.sequence;
	for (n = 0; n < which->writes; n++) {
		count = n < which->doubles ? 2U : 1U;
		pattern_of(n, bytes);
		at = target_at[n * TARGET_STRIDE];
		if (count == 2U)
			CHECK(target_at[n * TARGET_STRIDE + 1U] == at + 1U);
		CHECK(test_journal_write(volume, at, count, bytes, &sequences[n]) == 0);
	}
	last = sequences[which->writes - 1U];
	commits = (unsigned)(last - first) + 1U;
	CHECK(test_journal_commit(volume) == 0);
	CHECK(stops_said == 0U);
	if (commits != which->commits && getenv("LIMITS_ANY") == NULL) {
		printf("%s: %u commits, expected %u\n", which->name, commits, which->commits);
		CHECK(commits == which->commits);
	}

	/* The disk as after a power cut, with the last commit's homes destroyed. */
	cut = malloc(image_bytes);
	CHECK(cut != NULL);
	kern_memcpy(cut, image, image_bytes);
	for (n = 0; n < which->writes; n++) {
		if (sequences[n] != last)
			continue;
		count = n < which->doubles ? 2U : 1U;
		kern_memset(cut + target_at[n * TARGET_STRIDE] * 512U, 0xee, count * 512U);
	}
	test_journal_gate(volume, 1);
	unmount_volume();
	(void)buf_reclaim((size_t)1U << 30, 0);
	kern_memcpy(image, cut, image_bytes);
	free(cut);

	/* The mount replays the last commit, and every write is at its home. */
	mount_volume();
	CHECK(mount_sync_all() == 0);
	for (n = 0; n < which->writes; n++) {
		count = n < which->doubles ? 2U : 1U;
		pattern_of(n, bytes);
		at = target_at[n * TARGET_STRIDE];
		if (kern_memcmp(image + at * 512U, bytes, count * 512U) != 0) {
			printf("%s: write %u is not at its home after the replay\n", which->name, n);
			CHECK(0);
		}
	}
	unmount_volume();
	(void)buf_reclaim((size_t)1U << 30, 0);
	printf("%s: ok, %u commits\n", which->name, commits);
}

/* Runs the cases, each on the same volume with its targets. */
static void
run_cases(
	const struct limit_case *cases,
	unsigned count,
	uint32_t ranges_max,
	uint32_t payload_max)
{
	struct test_journal_limits limits;
	uint8_t *clean;
	unsigned n;

	mount_volume();
	find_targets();
	test_journal_limits(volume, &limits);
	printf("limits: ranges %u payload %u slot %u desc %u\n",
	       limits.ranges_max, limits.payload_max, limits.slot_sectors, limits.desc_sectors_max);
	if (getenv("LIMITS_ANY") == NULL) {
		CHECK(limits.ranges_max == ranges_max);
		if (payload_max != 0)
			CHECK(limits.payload_max == payload_max);
	}
	unmount_volume();
	(void)buf_reclaim((size_t)1U << 30, 0);

	clean = malloc(image_bytes);
	CHECK(clean != NULL);
	kern_memcpy(clean, image, image_bytes);
	for (n = 0; n < count; n++) {
		kern_memcpy(image, clean, image_bytes);
		run_case(&cases[n]);
	}
	free(clean);
}

static void
scenario_4kn(void)
{
	/*
	 * The 2045th range goes into the next commit.  2044 ranges with 3991
	 * sectors fill a commit exactly; one sector more, or 3998 (the
	 * layout's payload), needs a second one.
	 */
	static const struct limit_case cases[] = {
		{ "2044 ranges", 2044U, 0U, 1U },
		{ "2045 ranges", 2045U, 0U, 2U },
		{ "2048 ranges", 2048U, 0U, 2U },
		{ "payload 3991", 2044U, 1947U, 1U },
		{ "payload 3992", 2044U, 1948U, 2U },
		{ "payload 3998", 2044U, 1954U, 2U },
	};

	run_cases(cases, sizeof(cases) / sizeof(cases[0]), 2044U, 3991U);
}

static void
scenario_512(void)
{
	/* The layout's limits: 2048 ranges in one commit, the next one past them. */
	static const struct limit_case cases[] = {
		{ "2048 ranges", 2048U, 0U, 1U },
	};

	run_cases(cases, sizeof(cases) / sizeof(cases[0]), 2048U, 0U);
}

/* The writes of the cut scenario: enough ranges for a descriptor of several sectors. */
#define CUT_WRITES	300U

/* The open flags of the host: write only, create, truncate. */
#define HOST_WRITE_NEW		0x241

/* The files of the cut scenario, and what the replay one finds in the second. */
struct cut_write {
	uint64_t at;
	uint32_t count;
};

static void
cut_paths(
	char *image_path,
	char *list_path,
	size_t size)
{
	const char *cut;

	cut = getenv("LIMITS_CUT");
	CHECK(cut != NULL);
	CHECK(snprintf(image_path, size, "%s", cut) < (int)size);
	CHECK(snprintf(list_path, size, "%s.list", cut) < (int)size);
}

/* Commits writes of one and two sectors, and leaves the image as after a power cut. */
static void
scenario_cut(void)
{
	static struct cut_write writes[CUT_WRITES];
	static uint8_t bytes[2U * 512U];
	char image_path[512];
	char list_path[512];
	uint64_t sequence;
	uint8_t *cut;
	size_t done;
	size_t amount;
	unsigned n;
	int fd;

	mount_volume();
	find_targets();
	for (n = 0; n < CUT_WRITES; n++) {
		writes[n].count = n % 3U == 0U ? 2U : 1U;
		writes[n].at = target_at[n * TARGET_STRIDE];
		pattern_of(n, bytes);
		CHECK(test_journal_write(volume, writes[n].at, writes[n].count, bytes, &sequence) == 0);
	}
	CHECK(test_journal_commit(volume) == 0);
	CHECK(stops_said == 0U);
	cut = malloc(image_bytes);
	CHECK(cut != NULL);
	kern_memcpy(cut, image, image_bytes);
	for (n = 0; n < CUT_WRITES; n++)
		kern_memset(cut + writes[n].at * 512U, 0xee, writes[n].count * 512U);
	cut_paths(image_path, list_path, sizeof(image_path));
	fd = open(image_path, HOST_WRITE_NEW, 0644);
	CHECK(fd >= 0);
	for (done = 0; done < image_bytes; done += amount) {
		amount = image_bytes - done > 65536U ? 65536U : image_bytes - done;
		CHECK(write(fd, cut + done, amount) == (long)amount);
	}
	CHECK(close(fd) == 0);
	fd = open(list_path, HOST_WRITE_NEW, 0644);
	CHECK(fd >= 0);
	CHECK(write(fd, writes, sizeof(writes)) == (long)sizeof(writes));
	CHECK(close(fd) == 0);
	free(cut);
	unmount_volume();
}

/* Mounts the image a cut scenario left, and finds every write at its home. */
static void
scenario_replay(void)
{
	static struct cut_write writes[CUT_WRITES];
	static uint8_t bytes[2U * 512U];
	char image_path[512];
	char list_path[512];
	unsigned n;
	int fd;

	cut_paths(image_path, list_path, sizeof(image_path));
	fd = open(list_path, 0, 0);
	CHECK(fd >= 0);
	CHECK(read(fd, writes, sizeof(writes)) == (long)sizeof(writes));
	CHECK(close(fd) == 0);
	mount_volume();
	CHECK(mount_sync_all() == 0);
	for (n = 0; n < CUT_WRITES; n++) {
		pattern_of(n, bytes);
		if (kern_memcmp(image + writes[n].at * 512U, bytes, writes[n].count * 512U) != 0) {
			printf("write %u is not at its home after the replay\n", n);
			CHECK(0);
		}
	}
	unmount_volume();
}

#ifndef LIMITS_OTHER_KERNEL
/*
 * A commit of a journal whose second slot starts within a block, with the
 * heap refused: it waits for the memory without stopping the volume, and
 * goes through when the memory is back.
 */
static void
scenario_unaligned(void)
{
	static uint8_t bytes[2U * 512U];
	struct test_journal_limits limits;
	uint64_t sequence;
	unsigned round;
	unsigned n;

	mount_volume();
	find_targets();
	CHECK(mount_sync_all() == 0);
	test_journal_unalign(volume);
	test_journal_limits(volume, &limits);
	CHECK(limits.payload_max == 3998U);
	CHECK(limits.ranges_max == 2044U);

	/* Both slots, one commit each. */
	for (round = 0; round < 2U; round++) {
		for (n = 0; n < 100U; n++) {
			pattern_of(n + round * 100U, bytes);
			CHECK(test_journal_write(volume, target_at[n * TARGET_STRIDE], 1U, bytes, &sequence) == 0);
		}
		heap_refuse = 1;
		for (n = 0; n < 3U; n++)
			(void)mount_sync_all();
		heap_refuse = 0;
		CHECK(stops_said == 0U);
		CHECK(mount_sync_all() == 0);
		CHECK(stops_said == 0U);
	}
	/* Each round's commit went short of memory and went through again. */
	CHECK(short_over_said == 2U);
	unmount_volume();
	(void)buf_reclaim((size_t)1U << 30, 0);
	mount_volume();
	CHECK(mount_sync_all() == 0);
	for (n = 0; n < 100U; n++) {
		pattern_of(n + 100U, bytes);
		CHECK(kern_memcmp(image + target_at[n * TARGET_STRIDE] * 512U, bytes, 512U) == 0);
	}
	unmount_volume();
}
#endif
