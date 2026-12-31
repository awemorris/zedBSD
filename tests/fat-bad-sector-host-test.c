/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's FAT driver, buffer cache and disk layer on the host over
 * a disk with bad sectors, and looks at what reaches the disk, what the
 * writes and the syncs answer, and whether the volume goes on.
 *
 * The harness is volume-host-harness.inc.  The image is a freshly formatted
 * FAT32 volume of 63 MiB with one sector to a cluster, so that a file's
 * sectors and a directory's sit in the same eight-sector lines of the cache.
 *
 * The rules checked: a file's bytes that cannot be written are the file's
 * loss alone, and fail its writer at once; a change of the tables goes on
 * beside them; three syncs apart give them up, and each sync that could not
 * write them says so once; a sync that ran out of time with lines left is not
 * taken for a disk that holds them; nothing a former owner left on the disk is
 * readable through a file; an fsync of a directory leaves the telling of a
 * file's lost bytes to a sync of the volume; a sector of the tables is never
 * given up, even one that failed under the write of a file; a cluster that a
 * directory could not zero is passed over, and costs one failed call.
 *
 *   fat-data           a bad whole sector of a file
 *   fat-lines-thrice   a shutdown writes every line of lines that fail three times
 *   fat-files-thrice   the same for files whose pages fail three times
 *   fat-tail           a bad last, partial sector of a file
 *   fat-shared         a bad sector of a file beside a directory in one line
 *   fat-stale-through  a new file over bad sectors, with old bytes all around
 *   fat-slow           slow bad sectors that cut a table change's sync short
 *   fat-append         a bad cluster added to a file at the end of its chain
 *   fat-loop           a bad sector under a file written through its loop map
 *   fat-directory      an fsync of a directory after a file's bytes failed
 *   fat-table          a bad sector of the table met by the write of a file
 *   fat-mkdir          a bad cluster taken for a new directory
 *   fat-extend         a bad cluster taken to make a directory longer
 *   fat-meta           a bad sector of a directory's entry: the third sync stops
 *                      the volume, which then only refuses writes
 *   fat-recover        a success between failures starts the count over
 *   fat-used-up        a write that used up its tries stops the volume only if
 *                      the next sync still cannot write
 *   fat-healed         tries used up by fsyncs are forgotten once everything reached
 *                      the disk
 *   fat-many-files     400 files in 40 directories, each made, looked up and listed
 *   fat-inodes-held    with every inode slot held, a create answers ENFILE
 *   fat-healed-late    a sync that only ran out of time stops nothing after fsyncs
 *   fat-transient      errnos that pass by themselves stop nothing
 *   fat-stop-call      the file system's stop refuses the later writes
 *   fat-fsync-told     the next fsync of each open of a file tells a failed write of
 *                      it, once
 *   fat-too-long       a write past what FAT records is refused and told to no fsync
 *   fat-told           the first unmount of a stopped volume fails, and no other
 *   fat-left           the second gives up the sectors the disk did not take
 *   fat-stopped-fsync  on a stopped volume of a broken disk, an fsync tells the loss
 *                      once and then answers EROFS without asking the disk; a
 *                      volume mounted read-only answers 0
 *
 * The volume stops only for its own sectors and the flush: the scenarios with
 * bad bytes of files check that no line says that it stopped.
 *
 * Build and run it with tests/fat-bad-sector-host-test.sh.  The last line of
 * a scenario that passes is "NAME: PASS".
 */

#include <kern/fat.h>
#include <uapi/fcntl.h>

#define VOLUME_FILESYSTEM	fat_filesystem_type

#include "volume-host-harness.inc"

/* The blocks of a line of a 512-byte disk. */
#define TEST_LINE_BLOCKS	8U

/* The first sector of the first table, after the reserved ones. */
#define TEST_TABLE_SECTOR	32U

/* The sector where the data of the volume begins, past the tables. */
#define TEST_DATA_SECTOR	2018U

/* A sector far past every file of the scenarios. */
#define TEST_FREE_SECTOR	100000U

/* The directories of fat-many-files, the files of each, and the most files fat-inodes-held makes. */
#define TEST_MANY_DIRECTORIES	40U
#define TEST_MANY_FILES		10U
#define TEST_HELD_MOST		300U

/* The files of fat-files-thrice, of one page each. */
#define TEST_PAGE_FILES		40U
#define TEST_PAGE_BYTES		4096U

static void scenario_fat_data(void);
static void scenario_fat_lines_thrice(void);
static void scenario_fat_files_thrice(void);
static unsigned shutdown_until_done(void);
static void write_dirty_pages(void);
static void scenario_fat_tail(void);
static void scenario_fat_shared(void);
static void scenario_fat_stale_through(void);
static void scenario_fat_slow(void);
static void scenario_fat_append(void);
static void scenario_fat_loop(void);
static void scenario_fat_directory(void);
static void scenario_fat_table(void);
static void scenario_fat_mkdir(void);
static void scenario_fat_extend(void);
static void scenario_fat_meta(void);
static void scenario_fat_recover(void);
static void scenario_fat_used_up(void);
static void scenario_fat_healed(void);
static void scenario_fat_many_files(void);
static void scenario_fat_inodes_held(void);
static void scenario_fat_healed_late(void);
static void scenario_fat_transient(void);
static void scenario_fat_stop_call(void);
static void scenario_fat_fsync_told(void);
static void scenario_fat_too_long(void);
static void scenario_fat_stopped_fsync(void);
static void scenario_fat_told(void);
static void scenario_fat_left(void);
static void scenario_fat_flush_lost(void);
static void fsync_stopped_files(void);
static void volume_mount_flags(int flags);
static uint64_t entry_sector(void);
static void stopped_ends(void);
void __wrap_kern_logf(const char *format, ...);
static void volume_mount(void);
static struct file *fat_open(const char *name, int make);
static int fat_put(struct file *file, unsigned bytes, uint8_t value);
static void fat_done(struct file *file);
static uint64_t fat_find(uint8_t value);
static int fat_mkdir(struct inode *parent, const char *name, struct inode **result);
static void fat_make_directory(const char *name);
static int fat_has_directory(const char *name);
static void bad(uint64_t sector, int is);
static void pass_time(uint64_t ms);
static void told_until_given_up(uint64_t block);
static void bad_file(unsigned bytes, unsigned which);
static int directory_fsync(struct inode *inode);
static int create_file(struct inode *parent, const char *name);
static unsigned directory_count(struct inode *directory);
static void same_name(struct inode *parent, const char *name, const struct inode *made);

/* How many times the driver said the cache gave sectors up, and the last place it named. */
static unsigned given_up_said;
static unsigned given_up_count;
static uint64_t given_up_block;

/* How fat_open() opens a file: a read-only volume takes no writable open. */
static int open_mode = O_RDWR;

/* The files of fat-stopped-fsync, open on the stopped volume. */
#define TEST_STOPPED_FILES	5U

static struct file *stopped_files[TEST_STOPPED_FILES];

/* Whether the pass over the pages fsynced those files. */
static unsigned stopped_fsyncs_run;

/* What the page phase of a stopped volume answers, once. */
static int pages_answer;

/* The files of fat-files-thrice and whether each still has its page to write. */
static struct file *page_files[TEST_PAGE_FILES];
static unsigned char page_dirty[TEST_PAGE_FILES];

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "fat-data", scenario_fat_data },
	{ "fat-lines-thrice", scenario_fat_lines_thrice },
	{ "fat-files-thrice", scenario_fat_files_thrice },
	{ "fat-tail", scenario_fat_tail },
	{ "fat-shared", scenario_fat_shared },
	{ "fat-stale-through", scenario_fat_stale_through },
	{ "fat-slow", scenario_fat_slow },
	{ "fat-append", scenario_fat_append },
	{ "fat-loop", scenario_fat_loop },
	{ "fat-directory", scenario_fat_directory },
	{ "fat-table", scenario_fat_table },
	{ "fat-mkdir", scenario_fat_mkdir },
	{ "fat-extend", scenario_fat_extend },
	{ "fat-meta", scenario_fat_meta },
	{ "fat-recover", scenario_fat_recover },
	{ "fat-used-up", scenario_fat_used_up },
	{ "fat-healed", scenario_fat_healed },
	{ "fat-many-files", scenario_fat_many_files },
	{ "fat-inodes-held", scenario_fat_inodes_held },
	{ "fat-healed-late", scenario_fat_healed_late },
	{ "fat-transient", scenario_fat_transient },
	{ "fat-stop-call", scenario_fat_stop_call },
	{ "fat-fsync-told", scenario_fat_fsync_told },
	{ "fat-too-long", scenario_fat_too_long },
	{ "fat-flush-lost", scenario_fat_flush_lost },
	{ "fat-stopped-fsync", scenario_fat_stopped_fsync },
	{ "fat-told", scenario_fat_told },
	{ "fat-left", scenario_fat_left }
};

/*
 * Runs the scenario its first argument names on the image its second names.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* The harness runs it. */
	status = run_scenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]), argc, argv);
	return status;
}

/*
 * Prints what the kernel logs, and keeps what the driver says about sectors
 * the cache gave up.
 */
void
__wrap_kern_logf(
	const char *format,
	...)
{
	__builtin_va_list arguments;
	const char *found;

	/* Prints the line. */
	__builtin_va_start(arguments, format);
	(void)vprintf(format, arguments);
	__builtin_va_end(arguments);

	/* Notes the lines that say the volume stopped, and why. */
	found = strstr(format, "the volume refuses writes until");
	if (found != NULL) {
		stops_said++;
		__builtin_va_start(arguments, format);
		(void)__builtin_va_arg(arguments, const char *);
		stop_reason_said = __builtin_va_arg(arguments, const char *);
		__builtin_va_end(arguments);
	}

	/* Only the line about sectors given up is kept. */
	found = strstr(format, "given up");
	if (found == NULL)
		return;

	/* Reads how many sectors and where, past the name of the disk. */
	__builtin_va_start(arguments, format);
	(void)__builtin_va_arg(arguments, const char *);
	given_up_count = __builtin_va_arg(arguments, unsigned);
	given_up_block = __builtin_va_arg(arguments, unsigned long long);
	__builtin_va_end(arguments);

	given_up_said++;
}

/* Mounts the volume, at /vol. */
static void
volume_mount(void)
{
	volume_mount_flags(0);
}

/* Mounts the volume, at /vol, with the flags of the mount. */
static void
volume_mount_flags(
	int flags)
{
	struct fat_mount_args args;
	struct path directory;

	kern_memset(&args, 0, sizeof(args));
	args.fspec = "sda";
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	ANSWER(mount_at("fat", &directory, "vol", flags, &args, &volume), 0);
	path_release(&directory);
}

/* Opens a file of the volume, made first when asked. */
static struct file *
fat_open(
	const char *name,
	int make)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *inode;
	struct file *file;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	if (make) {
		CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
		CHECK(inode_create(volume->m_root, &component, &request, &inode) == 0);
	} else {
		CHECK(inode_lookup(volume->m_root, &component, &inode) == 0);
	}

	/* A descriptor of its own, as open(2) makes one. */
	file = calloc(1, sizeof(*file));
	CHECK(file != NULL);
	refcount_init(&file->f_refs, 1);
	mutex_init(&file->f_lock, LOCK_RANK_FILE, "test file");
	file->f_inode = inode;
	file->f_vm_inode = inode;
	file->f_ops = inode->i_fop;
	atomic_raw_store_release((unsigned *)&file->f_flags, (unsigned)open_mode);
	CHECK(file->f_ops->open(file) == 0);
	return file;
}

/* Writes bytes of one value over a file from its start, and answers the error. */
static int
fat_put(
	struct file *file,
	unsigned bytes,
	uint8_t value)
{
	static uint8_t data[65536];
	struct io_context context;
	ssize_t count;

	kern_memset(&context, 0, sizeof(context));
	context.flags = IO_CONTEXT_THROUGH;
	kern_memset(data, value, sizeof(data));
	count = file->f_ops->pwrite_internal(file, data, bytes, 0, 0, NULL, &context);

	/* A failed write answers the errno it gave. */
	if (count < 0)
		return (int)-count;

	/* A short one is a failure too. */
	if (count != (ssize_t)bytes)
		return EIO;

	return 0;
}

/* Closes a file and lets its inode go. */
static void
fat_done(
	struct file *file)
{
	struct inode *inode;

	inode = file->f_inode;
	(void)file->f_ops->close(file);
	inode_release(inode);
	free(file);
}

/* The first sector of the data that holds 512 bytes of one value. */
static uint64_t
fat_find(
	uint8_t value)
{
	uint64_t sector;
	unsigned n;

	for (sector = TEST_DATA_SECTOR; sector < image_bytes / TEST_SECTOR; sector++) {
		for (n = 0; n < TEST_SECTOR; n++) {
			if (image[sector * TEST_SECTOR + n] != value)
				break;
		}
		if (n == TEST_SECTOR)
			return sector;
	}
	CHECK(!"the bytes are not on the disk");
	return 0;
}

/* Makes a directory, and answers the error. */
static int
fat_mkdir(
	struct inode *parent,
	const char *name,
	struct inode **result)
{
	struct inode_creation_request request;
	struct componentname component;
	int error;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_DIR, 0755, 0, 0, 0, &request) == 0);
	error = inode_mkdir(parent, &component, &request, result);
	printf("mkdir %s: %d\n", name, error);
	return error;
}

/* Makes a directory in the volume's root that is to succeed. */
static void
fat_make_directory(
	const char *name)
{
	struct inode *made;

	CHECK(fat_mkdir(volume->m_root, name, &made) == 0);
	inode_release(made);
}

/* Tells whether the volume's root has a directory. */
static int
fat_has_directory(
	const char *name)
{
	struct componentname component;
	struct inode *found;
	int error;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	error = inode_lookup(volume->m_root, &component, &found);
	CHECK(error == 0 || error == ENOENT);
	if (error == 0)
		inode_release(found);
	return error == 0;
}

/* Marks a sector of the volume bad or good. */
static void
bad(
	uint64_t sector,
	int is)
{
	CHECK(sector < TEST_BAD_SECTORS);
	bad_sectors[sector] = (uint8_t)is;
}

/* Lets time pass, as between two syncs a user asks for. */
static void
pass_time(
	uint64_t ms)
{
	ticks += ms;
}

/*
 * Syncs, seconds apart, after a failure the cache has counted once already or
 * will count now: each of the three tells of the bytes it could not write, the
 * third gives the one bad sector up, and the next has nothing left to tell.
 */
static void
told_until_given_up(
	uint64_t block)
{
	ANSWER(mount_sync_all(), EIO);
	pass_time(5000);
	ANSWER(mount_sync_all(), EIO);
	CHECK(given_up_said == 0);
	pass_time(5000);
	ANSWER(mount_sync_all(), EIO);
	CHECK(given_up_said == 1);
	CHECK(given_up_count == 1);
	CHECK(given_up_block == block);
	pass_time(5000);
	ANSWER(mount_sync_all(), 0);
	CHECK(stops_said == 0);
}

/*
 * The volume lives on through a bad sector of one file: the whole second one
 * of six, or the last part of a shorter file.
 */
static void
bad_file(
	unsigned bytes,
	unsigned which)
{
	struct file *a, *b;
	uint8_t read_back[512];
	ssize_t count;
	uint64_t at;

	volume_mount();
	a = fat_open("a.dat", 1);
	b = fat_open("b.dat", 1);
	CHECK(fat_put(a, bytes, 0xa1) == 0);
	CHECK(fat_put(b, 3000, 0xb1) == 0);
	ANSWER(mount_sync_all(), 0);
	at = fat_find(0xa1) + which;
	printf("the bad sector is %llu, %llu in its line\n", (unsigned long long)at, (unsigned long long)(at % TEST_LINE_BLOCKS));
	bad(at, 1);

	/* The writer is told at once; the other file's bytes land. */
	CHECK(fat_put(a, bytes, 0xa2) == EIO);
	CHECK(fat_put(b, 3000, 0xb2) == 0);
	CHECK(fat_find(0xb2) != 0);

	/* A change of the tables meets the bad line, goes on, and counts the first try. */
	fat_make_directory("early");

	/* An fsync of another file does not tell what its writer heard. */
	CHECK(b->f_ops->fsync(b) == 0);
	CHECK(given_up_said == 0);

	/* The sync just after counts nothing more, the two later ones do. */
	told_until_given_up(at);
	fat_make_directory("later");
	fat_done(a);
	fat_done(b);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(buf_invalidate_disk(volume_disk, 0) == 0);

	/* What is read next comes from the disk. */
	volume_mount();
	CHECK(fat_has_directory("early"));
	CHECK(fat_has_directory("later"));
	b = fat_open("b.dat", 0);
	count = b->f_ops->pread(b, read_back, sizeof(read_back), 0);
	CHECK(count == (ssize_t)sizeof(read_back));
	CHECK(read_back[0] == 0xb2 && read_back[511] == 0xb2);
	fat_done(b);
	ANSWER(unmount("/vol", 0), 0);
}

/* Syncs a directory as fsync(2) on a descriptor of it does, and answers the error. */
static int
directory_fsync(
	struct inode *inode)
{
	struct file directory;
	int error;

	kern_memset(&directory, 0, sizeof(directory));
	directory.f_inode = inode;
	directory.f_ops = inode->i_fop;
	error = directory.f_ops->fsync(&directory);
	return error;
}

/* Makes an empty file in a directory, and answers the error. */
static int
create_file(
	struct inode *parent,
	const char *name)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *made;
	int error;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	error = inode_create(parent, &component, &request, &made);
	if (error == 0)
		inode_release(made);
	return error;
}

/* A bad whole sector in the middle of a file. */
static void
scenario_fat_data(void)
{
	bad_file(3000, 1);
}

/* A bad last sector, of which the file fills a part. */
static void
scenario_fat_tail(void)
{
	bad_file(700, 1);
}

/* A file's bad sector and a directory share one line of the cache: the directory is written. */
static void
scenario_fat_shared(void)
{
	struct file *a;
	struct inode *d, *made;
	uint64_t at;
	unsigned n;

	volume_mount();
	d = NULL;
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 512, 0xa1) == 0);
	CHECK(fat_mkdir(volume->m_root, "d", &d) == 0);
	ANSWER(mount_sync_all(), 0);

	/* The directory's first record is "."; it lies behind the file's sector in one line. */
	at = fat_find(0xa1);
	for (n = 1; n < TEST_LINE_BLOCKS - at % TEST_LINE_BLOCKS; n++) {
		if (image[(at + n) * TEST_SECTOR] == '.')
			break;
	}
	printf("the file is at %llu, the directory at %llu\n", (unsigned long long)at, (unsigned long long)(at + n));
	CHECK(at / TEST_LINE_BLOCKS == (at + n) / TEST_LINE_BLOCKS);
	CHECK(image[(at + n) * TEST_SECTOR] == '.');

	/* The third record of the directory is empty so far. */
	CHECK(image[(at + n) * TEST_SECTOR + 64] == 0);
	bad(at, 1);
	CHECK(fat_put(a, 512, 0xa2) == EIO);

	/* The new record reaches the disk at once, though the line it is in failed. */
	CHECK(fat_mkdir(d, "sub", &made) == 0);
	inode_release(made);
	CHECK(image[(at + n) * TEST_SECTOR + 64] != 0);

	inode_release(d);
	told_until_given_up(at);
	fat_make_directory("later");
	fat_done(a);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * A new file's clusters are zeroed, written and only then linked: a bad sector
 * among them leaves the file empty, and nothing old is readable.
 */
static void
scenario_fat_stale_through(void)
{
	static uint8_t data[8192];
	struct file *a, *b;
	uint64_t at, s;
	ssize_t count;
	unsigned n, old;

	volume_mount();
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 3000, 0xa1) == 0);
	ANSWER(mount_sync_all(), 0);
	at = fat_find(0xa1);

	/* Every empty sector beyond the file holds what a former owner left. */
	old = 0;
	for (s = at + 16; s < at + 512; s++) {
		for (n = 0; n < TEST_SECTOR; n++) {
			if (image[s * TEST_SECTOR + n] != 0)
				break;
		}
		if (n == TEST_SECTOR) {
			kern_memset(image + s * TEST_SECTOR, 0xaa, TEST_SECTOR);
			old++;
		}
	}
	printf("%u sectors hold old bytes\n", old);
	CHECK(old != 0);
	for (s = at + 16; s < at + 200; s++)
		bad(s, s % TEST_LINE_BLOCKS == 3);

	/* The new file's zeroes reach the first bad sector, and the write fails whole. */
	b = fat_open("b.dat", 1);
	CHECK(fat_put(b, sizeof(data), 0xb1) == EIO);
	CHECK(b->f_inode->i_size == 0);

	/* The first of these syncs is the first try: the writes of a file count none. */
	CHECK((at + 16) % TEST_LINE_BLOCKS == 3);
	told_until_given_up(at + 16);
	fat_make_directory("later");
	fat_done(a);
	fat_done(b);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(buf_invalidate_disk(volume_disk, 0) == 0);

	/* What is read next comes from the disk. */
	volume_mount();
	b = fat_open("b.dat", 0);
	CHECK(b->f_inode->i_size == 0);
	count = b->f_ops->pread(b, data, sizeof(data), 0);
	CHECK(count == 0);
	fat_done(b);
	CHECK(fat_has_directory("later"));
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * Three files' bad sectors in three lines, each request for one taking six
 * seconds: the sync before a table change runs out of its ten after the first
 * line, so the change must not go on as if the disk held everything.
 */
static void
scenario_fat_slow(void)
{
	struct file *a, *b, *c;
	struct inode *made;
	uint64_t at_a, at_b, at_c;

	volume_mount();
	a = fat_open("a.dat", 1);
	b = fat_open("b.dat", 1);
	c = fat_open("c.dat", 1);
	CHECK(fat_put(a, 4096, 0xa1) == 0);
	CHECK(fat_put(b, 4096, 0xb1) == 0);
	CHECK(fat_put(c, 4096, 0xc1) == 0);
	ANSWER(mount_sync_all(), 0);
	at_a = fat_find(0xa1) + 2;
	at_b = fat_find(0xb1) + 5;
	at_c = fat_find(0xc1) + 6;
	CHECK(at_a / TEST_LINE_BLOCKS != at_b / TEST_LINE_BLOCKS);
	CHECK(at_b / TEST_LINE_BLOCKS != at_c / TEST_LINE_BLOCKS);
	CHECK(at_a / TEST_LINE_BLOCKS != at_c / TEST_LINE_BLOCKS);
	bad(at_a, 1);
	bad(at_b, 1);
	bad(at_c, 1);
	CHECK(fat_put(a, 4096, 0xa2) == EIO);
	CHECK(fat_put(b, 4096, 0xb2) == EIO);
	CHECK(fat_put(c, 4096, 0xc2) == EIO);

	/* The change is refused, and the directory is not there. */
	fail_cost = 6000;
	CHECK(fat_mkdir(volume->m_root, "slow", &made) == EIO);
	CHECK(!fat_has_directory("slow"));

	/* The sectors heal: the failure met on the way is told once, and the volume goes on. */
	fail_cost = 0;
	bad(at_a, 0);
	bad(at_b, 0);
	bad(at_c, 0);
	pass_time(5000);
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	fat_make_directory("after");
	CHECK(stops_said == 0);
	fat_done(a);
	fat_done(b);
	fat_done(c);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * The next free cluster is bad: a file that grows into it at the end of its
 * chain is told at once, and the cluster's zeroes are given up as the file's
 * bytes, so that the volume goes on.
 */
static void
scenario_fat_append(void)
{
	static uint8_t data[512];
	struct io_context context;
	struct file *a;
	ssize_t count;
	uint64_t at;

	volume_mount();
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 512, 0xa1) == 0);
	ANSWER(mount_sync_all(), 0);
	at = fat_find(0xa1) + 1;
	bad(at, 1);
	kern_memset(&context, 0, sizeof(context));
	context.flags = IO_CONTEXT_THROUGH;
	kern_memset(data, 0xa2, sizeof(data));
	count = a->f_ops->pwrite_internal(a, data, sizeof(data), 512, 0, NULL, &context);
	CHECK(count == -EIO);

	/* The volume takes new names, and the sector is given up in the end. */
	fat_make_directory("early");
	told_until_given_up(at);
	fat_make_directory("later");
	fat_done(a);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(buf_invalidate_disk(volume_disk, 0) == 0);

	/* The file did not grow. */
	volume_mount();
	a = fat_open("a.dat", 0);
	CHECK(a->f_inode->i_size == 512);
	fat_done(a);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * A file written as a loop device writes its image, straight to the sectors of
 * its map: a bad one is the file's loss like any other of its bytes.
 */
static void
scenario_fat_loop(void)
{
	static uint8_t data[512];
	static int claim;
	struct fat_loop_extent extent;
	struct io_context context;
	struct file *a;
	ssize_t count;
	uint64_t at;
	unsigned n;

	volume_mount();
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 4096, 0xa1) == 0);
	ANSWER(mount_sync_all(), 0);
	at = fat_find(0xa1);

	/* The file's eight sectors lie in a row. */
	for (n = 0; n < 8; n++)
		CHECK(image[(at + n) * TEST_SECTOR] == 0xa1);
	a->f_backing_claim = (void *)&claim;
	extent.file_block = 0;
	extent.disk_block = at;
	extent.count = 8;
	CHECK(fat_file_set_loop_map(a, &extent, 1) == 0);

	/* The loop device's context names no file. */
	kern_memset(&context, 0, sizeof(context));
	context.flags = IO_CONTEXT_THROUGH;
	kern_memset(data, 0xa2, sizeof(data));
	count = a->f_ops->pwrite_internal(a, data, sizeof(data), 512, 0, NULL, &context);
	CHECK(count == (ssize_t)sizeof(data));
	CHECK(image[(at + 1) * TEST_SECTOR] == 0xa2);
	bad(at + 2, 1);
	count = a->f_ops->pwrite_internal(a, data, sizeof(data), 1024, 0, NULL, &context);
	CHECK(count == -EIO);
	fat_make_directory("early");
	told_until_given_up(at + 2);
	fat_make_directory("later");
	CHECK(fat_file_set_loop_map(a, NULL, 0) == 0);
	a->f_backing_claim = NULL;
	fat_done(a);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * The sync an fsync of a directory makes meets a file's bytes that cannot be
 * written: the directory is durable all the same, and the next sync of the
 * volume still tells of the bytes, though the sector is good by then.
 */
static void
scenario_fat_directory(void)
{
	struct file *a;
	uint64_t at;

	volume_mount();
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 3000, 0xa1) == 0);
	ANSWER(mount_sync_all(), 0);
	at = fat_find(0xa1) + 1;
	bad(at, 1);
	CHECK(fat_put(a, 3000, 0xa2) == EIO);

	CHECK(directory_fsync(volume->m_root) == 0);

	bad(at, 0);
	pass_time(5000);
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	CHECK(given_up_said == 0);
	CHECK(stops_said == 0);
	fat_done(a);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * A file grows while the table's sector for its new cluster is bad: the
 * sector is the volume's own, so no number of syncs gives it up.
 */
static void
scenario_fat_table(void)
{
	static uint8_t data[512];
	struct io_context context;
	struct file *a;
	ssize_t count;
	unsigned n;

	volume_mount();
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 512, 0xa1) == 0);
	ANSWER(mount_sync_all(), 0);
	bad(TEST_TABLE_SECTOR, 1);
	kern_memset(&context, 0, sizeof(context));
	context.flags = IO_CONTEXT_THROUGH;
	kern_memset(data, 0xa2, sizeof(data));
	count = a->f_ops->pwrite_internal(a, data, sizeof(data), 512, 0, NULL, &context);
	CHECK(count == -EIO);
	for (n = 0; n < 6; n++) {
		pass_time(5000);
		(void)mount_sync_all();
	}
	CHECK(given_up_said == 0);
	fat_done(a);
}

/*
 * The cluster a new directory would take is bad: the first mkdir fails, the
 * second takes the next cluster, and the zeroes left in the cache are given up
 * like a file's bytes.  Syncs of the volume tell of them until then; an fsync
 * of a directory does not.
 */
static void
scenario_fat_mkdir(void)
{
	struct inode *made;
	struct file *a;
	uint64_t at;

	volume_mount();
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 512, 0xa1) == 0);
	ANSWER(mount_sync_all(), 0);
	at = fat_find(0xa1) + 1;
	bad(at, 1);
	CHECK(fat_mkdir(volume->m_root, "d", &made) == EIO);
	CHECK(!fat_has_directory("d"));
	fat_make_directory("d");
	CHECK(directory_fsync(volume->m_root) == 0);
	told_until_given_up(at);
	CHECK(directory_fsync(volume->m_root) == 0);
	fat_done(a);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(buf_invalidate_disk(volume_disk, 0) == 0);
	volume_mount();
	CHECK(fat_has_directory("d"));
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * The cluster a full directory would grow into is bad: the one create that
 * needed it fails, and the next one takes the cluster after it.
 */
static void
scenario_fat_extend(void)
{
	char name[4];
	struct inode *d;
	uint64_t at;
	unsigned n;
	int error;

	volume_mount();
	d = NULL;
	CHECK(fat_mkdir(volume->m_root, "d", &d) == 0);
	ANSWER(mount_sync_all(), 0);

	/* The directory's cluster begins with its "." record, the next one is free. */
	for (at = TEST_DATA_SECTOR + 1U; at < TEST_DATA_SECTOR + 64U; at++) {
		if (kern_memcmp(image + at * TEST_SECTOR, ".          ", 11) == 0)
			break;
	}
	CHECK(at < TEST_DATA_SECTOR + 64U);
	at++;
	bad(at, 1);

	/* Empty files take records and no cluster, until one record too many. */
	error = 0;
	for (n = 0; n < 32U; n++) {
		name[0] = 'f';
		name[1] = (char)('a' + n / 8U);
		name[2] = (char)('a' + n % 8U);
		name[3] = 0;
		error = create_file(d, name);
		if (error != 0)
			break;
	}
	printf("create %u answered %d\n", n, error);
	CHECK(n != 0 && n < 32U);
	CHECK(error == EIO);
	CHECK(create_file(d, name) == 0);
	CHECK(directory_fsync(d) == 0);
	told_until_given_up(at);
	CHECK(directory_fsync(d) == 0);
	inode_release(d);
	ANSWER(unmount("/vol", 0), 0);
}

/* The sector of the data that holds the first root entry of a.dat. */
static uint64_t
entry_sector(void)
{
	uint64_t sector;
	unsigned offset;

	for (sector = TEST_DATA_SECTOR; sector < image_bytes / TEST_SECTOR; sector++) {
		for (offset = 0; offset < TEST_SECTOR; offset += 32U) {
			if (kern_memcmp(image + sector * TEST_SECTOR + offset, "A~1     DAT", 11) == 0)
				return sector;
		}
	}
	CHECK(!"the entry is on the disk");
	return 0;
}

/* A stopped volume takes no change, its next syncs succeed, and it can be shut down. */
static void
stopped_ends(void)
{
	struct inode *made;

	CHECK(fat_mkdir(volume->m_root, "after", &made) == EROFS);
	pass_time(5000);
	ANSWER(mount_sync_all(), 0);
	pass_time(5000);
	ANSWER(mount_sync_all(), 0);
	ANSWER(system_shutdown_prepare(), 0);
	CHECK(stops_said == 1);
}

/*
 * The sector that holds a file's entry goes bad: the sync cannot write it,
 * counts it once however soon the next one comes, and the third try apart
 * stops the volume.
 */
static void
scenario_fat_meta(void)
{
	struct file *a;
	uint64_t at;

	volume_mount();
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 100, 0xa1) == 0);
	ANSWER(mount_sync_all(), 0);
	at = entry_sector();
	printf("the entry is at %llu\n", (unsigned long long)at);
	bad(at, 1);
	CHECK(fat_put(a, 200, 0xa2) == 0);
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), EIO);
	pass_time(5000);
	ANSWER(mount_sync_all(), EIO);
	CHECK(stops_said == 0);
	pass_time(5000);
	ANSWER(mount_sync_all(), EIO);
	CHECK(stops_said == 1);
	CHECK(kern_strcmp(stop_reason_said, "the same write kept failing") == 0);
	fat_done(a);
	stopped_ends();
}

/* Two failures, a write of the sector and two more are not three; the third after the write is. */
static void
scenario_fat_recover(void)
{
	struct file *a;
	uint64_t at;
	unsigned n;

	volume_mount();
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 100, 0xa1) == 0);
	ANSWER(mount_sync_all(), 0);
	at = entry_sector();
	bad(at, 1);
	CHECK(fat_put(a, 200, 0xa2) == 0);
	for (n = 0; n < 2; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
	}
	bad(at, 0);
	pass_time(5000);
	ANSWER(mount_sync_all(), 0);
	CHECK(stops_said == 0);
	bad(at, 1);
	CHECK(fat_put(a, 300, 0xa3) == 0);
	for (n = 0; n < 2; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
	}
	CHECK(stops_said == 0);
	pass_time(5000);
	ANSWER(mount_sync_all(), EIO);
	CHECK(stops_said == 1);
	fat_done(a);
}

/*
 * Two syncs meet a flush that fails, and the third failure is met by the
 * barrier of a change of the tables: the sync that then writes everything
 * leaves the volume in service, and one that cannot stops it.
 */
static void
scenario_fat_used_up(void)
{
	struct inode *made;
	struct file *a;
	uint64_t at;
	unsigned n;

	volume_mount();
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 100, 0xa1) == 0);
	ANSWER(mount_sync_all(), 0);
	at = entry_sector();
	bad(at, 1);
	CHECK(fat_put(a, 200, 0xa2) == 0);
	for (n = 0; n < 2; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
	}
	pass_time(5000);
	CHECK(fat_mkdir(volume->m_root, "third", &made) == EIO);
	CHECK(stops_said == 0);

	/* The disk is well again before the next sync. */
	bad(at, 0);
	pass_time(5000);
	ANSWER(mount_sync_all(), 0);
	CHECK(stops_said == 0);
	fat_make_directory("after");

	/* The same again, but the next sync fails too. */
	bad(at, 1);
	CHECK(fat_put(a, 300, 0xa3) == 0);
	for (n = 0; n < 2; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), EIO);
	}
	pass_time(5000);
	CHECK(fat_mkdir(volume->m_root, "again", &made) == EIO);
	CHECK(stops_said == 0);
	pass_time(5000);
	ANSWER(mount_sync_all(), EIO);
	CHECK(stops_said == 1);
}

/*
 * Three fsyncs that fail use up the flush's tries without stopping anything:
 * once an fsync and a change of the tables have put everything on the disk, a
 * later failure of the next sync, of whatever kind, does not stop the volume.
 */
static void
scenario_fat_healed(void)
{
	static const int last[2] = { ETIMEDOUT, EIO };
	static const char *const names[2][2] = { { "one", "two" }, { "three", "four" } };
	struct file *a;
	unsigned n;
	unsigned later;

	volume_mount();
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 100, 0xa1) == 0);
	ANSWER(mount_sync_all(), 0);
	for (later = 0; later < 2; later++) {
		flush_error = EIO;
		for (n = 0; n < 3; n++) {
			pass_time(5000);
			ANSWER(file_fsync(a), EIO);
		}

		/* The disk is well again: everything reaches it. */
		flush_error = 0;
		pass_time(5000);
		ANSWER(file_fsync(a), 0);
		fat_make_directory(names[later][0]);

		pass_time(5000);
		write_error = last[later];
		ANSWER(mount_sync_all(), last[later]);
		CHECK(stops_said == 0);
		write_error = 0;
		pass_time(5000);
		ANSWER(mount_sync_all(), 0);
		fat_make_directory(names[later][1]);
	}

	fat_done(a);
}

/*
 * Far more files than the driver has inode slots are made in directories, each
 * looked up and listed: the name cache lets go of what it holds when the slots
 * run out.
 */
static void
scenario_fat_many_files(void)
{
	struct inode *directory;
	struct inode *made;
	struct componentname component;
	struct inode_creation_request request;
	char directory_name[16];
	char file_name[16];
	unsigned d;
	unsigned f;

	volume_mount();
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	for (d = 0; d < TEST_MANY_DIRECTORIES; d++) {
		(void)snprintf(directory_name, sizeof(directory_name), "d%u", d);
		CHECK(fat_mkdir(volume->m_root, directory_name, &directory) == 0);
		same_name(volume->m_root, directory_name, directory);
		for (f = 0; f < TEST_MANY_FILES; f++) {
			(void)snprintf(file_name, sizeof(file_name), "f%u", f);
			component.cn_nameptr = file_name;
			component.cn_namelen = kern_strlen(file_name);
			component.cn_flags = 0;
			ANSWER(inode_create(directory, &component, &request, &made), 0);
			same_name(directory, file_name, made);
			inode_release(made);
		}
		CHECK(directory_count(directory) == TEST_MANY_FILES);
		inode_release(directory);
	}
	CHECK(directory_count(volume->m_root) == TEST_MANY_DIRECTORIES);
	ANSWER(mount_sync_all(), 0);
	CHECK(stops_said == 0);
}

/*
 * Files are made, looked up and kept referenced until the slots are all held:
 * the next create answers ENFILE and leaves no name, and one file let go makes
 * room.
 */
static void
scenario_fat_inodes_held(void)
{
	static struct inode *held[TEST_HELD_MOST];
	struct inode *made;
	struct componentname component;
	struct inode_creation_request request;
	char name[16];
	unsigned n;
	int error;

	volume_mount();
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	error = 0;
	for (n = 0; n < TEST_HELD_MOST; n++) {
		(void)snprintf(name, sizeof(name), "f%u", n);
		component.cn_nameptr = name;
		component.cn_namelen = kern_strlen(name);
		component.cn_flags = 0;
		error = inode_create(volume->m_root, &component, &request, &held[n]);
		if (error != 0)
			break;

		/* Found by name as an open finds it, so the name cache holds it too. */
		same_name(volume->m_root, name, held[n]);
	}
	printf("held %u, then %d\n", n, error);
	CHECK(error == ENFILE);
	CHECK(n >= 250U && n < TEST_HELD_MOST);
	CHECK(stops_said == 0);

	/* One let go: its slot takes the next file, and every name is listed. */
	inode_release(held[0]);
	component.cn_nameptr = "after";
	component.cn_namelen = 5;
	component.cn_flags = 0;
	ANSWER(inode_create(volume->m_root, &component, &request, &made), 0);
	inode_release(made);
	CHECK(directory_count(volume->m_root) == n + 1U);
	ANSWER(mount_sync_all(), 0);
	CHECK(stops_said == 0);
}

/*
 * After fsyncs used up the flush's tries, a sync that only ran out of time does
 * not stop the volume; a disk that fails for real afterwards still does.
 */
static void
scenario_fat_healed_late(void)
{
	struct file *a;
	unsigned n;

	volume_mount();
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 100, 0xa1) == 0);
	ANSWER(mount_sync_all(), 0);
	flush_error = EIO;
	for (n = 0; n < 3; n++) {
		pass_time(5000);
		ANSWER(file_fsync(a), EIO);
	}

	/* The disk is well again, and the next sync only times out. */
	flush_error = ETIMEDOUT;
	pass_time(5000);
	ANSWER(mount_sync_all(), ETIMEDOUT);
	CHECK(stops_said == 0);
	flush_error = 0;
	pass_time(5000);
	fat_make_directory("after");
	ANSWER(mount_sync_all(), 0);

	/* Three fsyncs and a sync that the disk fails stop it. */
	flush_error = EIO;
	for (n = 0; n < 3; n++) {
		pass_time(5000);
		ANSWER(file_fsync(a), EIO);
	}
	pass_time(5000);
	ANSWER(mount_sync_all(), EIO);
	CHECK(stops_said == 1);
	fat_done(a);
}

/* Counts the names a directory lists but "." and "..". */
static unsigned
directory_count(
	struct inode *directory)
{
	struct file file;
	struct dirent entry;
	unsigned count;
	int eof;
	int error;
	int dot;
	int dotdot;

	kern_memset(&file, 0, sizeof(file));
	refcount_init(&file.f_refs, 1);
	mutex_init(&file.f_lock, LOCK_RANK_FILE, "test directory");
	file.f_inode = directory;
	file.f_ops = directory->i_fop;
	count = 0;
	eof = 0;
	for (;;) {
		error = file.f_ops->readdir(&file, &entry, &eof);
		CHECK(error == 0);
		if (eof)
			break;
		dot = strcmp(entry.d_name, ".");
		dotdot = strcmp(entry.d_name, "..");
		if (dot != 0 && dotdot != 0)
			count++;
	}
	return count;
}

/* Looks a name up and checks that it is the inode that was made. */
static void
same_name(
	struct inode *parent,
	const char *name,
	const struct inode *made)
{
	struct componentname component;
	struct inode *found;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	ANSWER(inode_lookup(parent, &component, &found), 0);
	CHECK(found == made);
	inode_release(found);
}

/* A sector that times out is never counted against the volume. */
static void
scenario_fat_transient(void)
{
	struct file *a;
	uint64_t at;
	unsigned n;

	volume_mount();
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 100, 0xa1) == 0);
	ANSWER(mount_sync_all(), 0);
	at = entry_sector();
	CHECK(fat_put(a, 200, 0xa2) == 0);
	bad_errno = ETIMEDOUT;
	bad(at, 1);
	for (n = 0; n < 6; n++) {
		pass_time(5000);
		ANSWER(mount_sync_all(), ETIMEDOUT);
	}
	CHECK(stops_said == 0);
	bad(at, 0);
	pass_time(5000);
	ANSWER(mount_sync_all(), 0);
	fat_done(a);
}

/* The file system's stop, which the shutdown uses, refuses the later writes and says why once. */
static void
scenario_fat_stop_call(void)
{
	struct inode *made;

	volume_mount();
	CHECK(volume->m_type->stop != NULL);
	volume->m_type->stop(volume, "a test", EIO);
	volume->m_type->stop(volume, "a test", EIO);
	CHECK(stops_said == 1);
	CHECK(fat_mkdir(volume->m_root, "after", &made) == EROFS);
}

/*
 * A write the disk refused leaves bytes in the cache that are not on the disk:
 * the writer is told at once, and the next fsync through each open of the file
 * says so once.  An fsync of another file says nothing.
 */
static void
scenario_fat_fsync_told(void)
{
	struct file *a, *other, *b;
	uint64_t at;

	volume_mount();
	a = fat_open("a.dat", 1);
	b = fat_open("b.dat", 1);
	CHECK(fat_put(a, 3000, 0xa1) == 0);
	CHECK(fat_put(b, 3000, 0xb1) == 0);
	other = fat_open("a.dat", 0);
	CHECK(other->f_inode == a->f_inode);
	ANSWER(mount_sync_all(), 0);
	ANSWER(file_fsync(a), 0);

	at = fat_find(0xa1) + 1;
	bad(at, 1);
	CHECK(fat_put(a, 3000, 0xa2) == EIO);

	ANSWER(file_fsync(b), 0);
	ANSWER(file_fsync(a), EIO);
	ANSWER(file_fsync(a), 0);
	ANSWER(file_fsync(other), EIO);
	ANSWER(file_fsync(other), 0);
	CHECK(stops_said == 0);

	bad(at, 0);
	fat_done(other);
	fat_done(a);
	fat_done(b);
}

/*
 * A write past the 32-bit size of a FAT file sends nothing to the disk: its
 * writer is told, and no fsync of the file says so later.
 */
static void
scenario_fat_too_long(void)
{
	struct io_context context;
	struct file *a, *other;
	uint8_t byte;
	unsigned before;

	volume_mount();
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 100, 0xa1) == 0);
	other = fat_open("a.dat", 0);
	ANSWER(mount_sync_all(), 0);

	kern_memset(&context, 0, sizeof(context));
	context.flags = IO_CONTEXT_THROUGH;
	byte = 0xa2;
	before = write_requests;
	CHECK(a->f_ops->pwrite_internal(a, &byte, 1, (off_t)0xffffffffU, 0, NULL, &context) == -EFBIG);
	CHECK(write_requests == before);
	ANSWER(file_fsync(a), 0);
	ANSWER(file_fsync(other), 0);

	fat_done(other);
	fat_done(a);
}

/*
 * Runs the barriers the write-back pass runs on the files of a sync: each
 * answers EROFS, and none asks the disk or takes any time.
 */
static void
fsync_stopped_files(
	void)
{
	uint64_t before;
	unsigned requests;
	unsigned flushed;
	unsigned n;

	before = ticks;
	requests = write_requests;
	flushed = flushes;
	for (n = 0; n < TEST_STOPPED_FILES; n++)
		ANSWER(stopped_files[n]->f_ops->fsync(stopped_files[n]), EROFS);
	CHECK(write_requests == requests);
	CHECK(flushes == flushed);
	CHECK(ticks == before);
	stopped_fsyncs_run++;
}

/*
 * A volume that stopped on a broken disk: each open is told of the loss once,
 * then EROFS, without a request to the disk, so that the files of a sync(2)
 * add nothing to the one sync of the volume.  A volume mounted read-only
 * answers 0.
 */
static void
scenario_fat_stopped_fsync(void)
{
	static const char *const names[TEST_STOPPED_FILES] = {
		"f0.dat", "f1.dat", "f2.dat", "f3.dat", "f4.dat"
	};
	struct file *file;
	uint64_t before;
	unsigned requests;
	unsigned n;

	/* A volume mounted read-only has nothing to give up. */
	volume_mount();
	file = fat_open("r.dat", 1);
	CHECK(fat_put(file, 100, 0xa1) == 0);
	fat_done(file);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(buf_invalidate_disk(volume_disk, 0) == 0);
	volume_mount_flags(MOUNT_READ_ONLY);
	open_mode = O_RDONLY;
	file = fat_open("r.dat", 0);
	ANSWER(file->f_ops->fsync(file), 0);
	fat_done(file);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(buf_invalidate_disk(volume_disk, 0) == 0);

	/* Files that owe their records, on a disk that then takes nothing. */
	open_mode = O_RDWR;
	volume_mount();
	for (n = 0; n < TEST_STOPPED_FILES; n++) {
		stopped_files[n] = fat_open(names[n], 1);
		CHECK(fat_put(stopped_files[n], 100, 0xa1) == 0);
	}
	ANSWER(mount_sync_all(), 0);
	for (n = 0; n < TEST_STOPPED_FILES; n++)
		CHECK(fat_put(stopped_files[n], 3000, 0xa2) == 0);
	write_error = EIO;
	flush_error = EIO;
	fail_cost = 6000;
	pass_time(5000);
	ANSWER(mount_sync_all(), EIO);
	volume->m_type->stop(volume, "a test", EIO);
	CHECK(stops_said == 1);

	/* Each open is told of the loss once, and asks the disk nothing. */
	before = ticks;
	requests = write_requests;
	for (n = 0; n < TEST_STOPPED_FILES; n++) {
		ANSWER(stopped_files[n]->f_ops->fsync(stopped_files[n]), EIO);
		ANSWER(stopped_files[n]->f_ops->fsync(stopped_files[n]), EROFS);
	}
	CHECK(write_requests == requests);
	CHECK(ticks == before);

	/* The files of a sync(2) add nothing to the sync of the volume, which asks the disk itself. */
	in_pages = fsync_stopped_files;
	pass_time(5000);
	requests = write_requests + flushes;
	ANSWER(mount_sync_all(), EIO);
	CHECK(stopped_fsyncs_run == 1);
	CHECK(write_requests + flushes > requests);

	write_error = 0;
	flush_error = 0;
	fail_cost = 0;
	for (n = 0; n < TEST_STOPPED_FILES; n++)
		fat_done(stopped_files[n]);
}

/*
 * Plays init: one preparation after another until one passes, 5 seconds apart
 * for 12, then a minute apart.  Answers how many there were.
 */
static unsigned
shutdown_until_done(void)
{
	unsigned tries;

	for (tries = 1; tries < 100; tries++) {
		if (system_shutdown_prepare() == 0)
			break;
		pass_time(kern_ms_to_ticks(tries <= 12 ? 5000 : 60000));
	}
	printf("%u preparations\n", tries);
	return tries;
}

/*
 * Lines of the cache left dirty by writes that failed, one sector of each
 * failing three times: the shutdown goes on until every line is written.
 */
static void
scenario_fat_lines_thrice(void)
{
	static uint8_t data[TEST_SECTOR];
	struct io_context context;
	uint64_t at;
	unsigned tries;
	unsigned n;

	volume_mount();
	ANSWER(mount_sync_all(), 0);
	kern_memset(data, 0x5c, sizeof(data));
	kern_memset(&context, 0, sizeof(context));
	fail_cost = kern_ms_to_ticks(6000);
	for (n = 0; n < 20U; n++) {
		at = TEST_FREE_SECTOR + (uint64_t)n * 4U * TEST_LINE_BLOCKS;
		bad(at, 4);
		ANSWER(disk_write_context(volume_disk, at, 1, data, &context), EIO);
	}

	tries = shutdown_until_done();
	CHECK(tries == 10);
	for (n = 0; n < 20U; n++)
		CHECK(image[(TEST_FREE_SECTOR + (uint64_t)n * 4U * TEST_LINE_BLOCKS) * TEST_SECTOR] == 0x5c);
	CHECK(!volume->m_shutdown.gave_up && stops_said == 0);
}

/* The pages of the volume's files still to be written. */
uint64_t
vm_object_mount_dirty_pages(
	struct mount *mount,
	uint64_t *files)
{
	uint64_t left;
	unsigned n;

	left = 0;
	*files = 0;
	if (mount != volume)
		return left;
	for (n = 0; n < TEST_PAGE_FILES; n++) {
		left += page_dirty[n];
		*files += page_dirty[n] != 0;
	}
	return left;
}

/* Writes the dirty pages of the files, as the pass over a mount's pages does. */
static void
write_dirty_pages(void)
{
	unsigned n;
	int error;
	int barrier;

	pages_error = 0;
	for (n = 0; n < TEST_PAGE_FILES; n++) {
		if (!page_dirty[n])
			continue;
		error = fat_put(page_files[n], TEST_PAGE_BYTES, 0xb2);
		if (error == 0)
			page_dirty[n] = 0;
		barrier = page_files[n]->f_ops->fsync(page_files[n]);
		if (error == 0)
			error = barrier;
		if (pages_error == 0)
			pages_error = error;
		if (shutdown_limit_file(volume, error, 0))
			return;
	}
}

/*
 * Forty files of one page, a sector of each failing three times: the shutdown
 * goes on until every page is written.
 */
static void
scenario_fat_files_thrice(void)
{
	static uint64_t at[TEST_PAGE_FILES];
	char name[16] = "f00.dat";
	unsigned tries;
	unsigned n;

	volume_mount();
	for (n = 0; n < TEST_PAGE_FILES; n++) {
		name[1] = (char)('0' + n / 10U);
		name[2] = (char)('0' + n % 10U);
		page_files[n] = fat_open(name, 1);
		CHECK(fat_put(page_files[n], TEST_PAGE_BYTES, 0xa1) == 0);
		ANSWER(mount_sync_all(), 0);
		at[n] = fat_find(0xa1) + 3U;
		CHECK(fat_put(page_files[n], TEST_PAGE_BYTES, 0xa3) == 0);
		ANSWER(mount_sync_all(), 0);
	}
	for (n = 0; n < TEST_PAGE_FILES; n++) {
		bad(at[n], 4);
		page_dirty[n] = 1;
	}
	in_pages = write_dirty_pages;
	pages_stay = 1;
	fail_cost = kern_ms_to_ticks(1000);

	tries = shutdown_until_done();
	CHECK(tries < 100);
	for (n = 0; n < TEST_PAGE_FILES; n++)
		CHECK(!page_dirty[n] && image[at[n] * TEST_SECTOR] == 0xb2);
	CHECK(!volume->m_shutdown.gave_up && stops_said == 0);
}

/* One lost flush: the volume refuses, read-only mounts read, writable mounts are refused. */
static void
scenario_fat_flush_lost(void)
{
	struct fat_mount_args args;
	struct path directory;
	struct file *a;
	int error;
	int n;

	volume_mount();
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 100, 0xa1) == 0);
	ANSWER(mount_sync_all(), 0);
	CHECK(fat_put(a, 200, 0xa2) == 0);
	CHECK(buf_sync(volume_disk) == 0);
	flush_error = EIO;
	ANSWER(bio_flush(volume_disk), EIO);
	flush_error = 0;
	ANSWER(a->f_ops->fsync(a), EROFS);
	fat_done(a);
	for (n = 0; n < 6; n++) {
		error = unmount("/vol", 0);
		printf("unmount %d\n", error);
		if (error == 0)
			break;
	}
	CHECK(error == 0);
	volume_mount_flags(MOUNT_READ_ONLY);
	open_mode = O_RDONLY;
	a = fat_open("a.dat", 0);
	ANSWER(a->f_ops->fsync(a), EROFS);
	fat_done(a);
	for (n = 0; n < 6; n++) {
		error = unmount("/vol", 0);
		printf("read-only unmount %d\n", error);
		if (error == 0)
			break;
	}
	CHECK(error == 0);
	kern_memset(&args, 0, sizeof(args));
	args.fspec = "sda";
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	ANSWER(mount_at("fat", &directory, "vol", 0, &args, &volume), EROFS);
	path_release(&directory);
}

/* A sync told of the stop: one unmount says it again, and the next one ends.  A read-only mount has not stopped. */
static void
scenario_fat_told(void)
{
	volume_mount();
	ANSWER(mount_sync_all(), 0);
	volume->m_type->stop(volume, "a test", EIO);
	(void)mount_sync_all();
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount_flags(MOUNT_READ_ONLY);
	ANSWER(unmount("/vol", 0), 0);
}

/* A page the stopped volume refuses tells of the stop, and a sector the disk does not take is given up. */
static void
scenario_fat_left(void)
{
	struct bufcache_stats before;
	struct bufcache_stats after;
	struct file *a;
	uint64_t at;

	buf_get_stats(&before);
	volume_mount();
	a = fat_open("a.dat", 1);
	CHECK(fat_put(a, 3000, 0xa1) == 0);
	ANSWER(mount_sync_all(), 0);
	at = fat_find(0xa1);
	bad(at, 1);
	CHECK(fat_put(a, 3000, 0xa2) != 0);
	fat_done(a);
	volume->m_type->stop(volume, "a test", EIO);
	pages_answer = EROFS;
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(image[at * TEST_SECTOR] == 0xa1);
	CHECK(image[(at + 1U) * TEST_SECTOR] == 0xa2);
	buf_get_stats(&after);
	CHECK(after.dirty_bytes == before.dirty_bytes);
	bad(at, 0);
	ANSWER(buf_invalidate_disk(volume_disk, 0), 0);
}

/* The page cache of a stopped volume, which answers what a scenario asked for, once. */
int
vm_object_writeback_mount(
	struct mount *mountp,
	void *buffer,
	size_t bytes)
{
	int error;

	(void)mountp;
	(void)buffer;
	(void)bytes;
	error = pages_answer;
	pages_answer = 0;
	return error;
}
