/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A journalled volume that is mounted for writing never refuses a change for
 * want of memory: the lines its journal needs are reserved at the mount, and
 * the contents of a file go to the disk a line at a time when no line can be
 * made.  The scenarios take the memory of the buffer cache's lines, the heap,
 * or both away:
 *
 *   chmods    twelve threads change modes at once with the heap refused
 *   mixed     eight threads create, write, rename, truncate and unlink with
 *             no line to be made
 *   commit4k  a commit on a volume of 4096-byte blocks with all memory
 *             refused, read again from what reached the disk
 *   mount     each allocation of a mount refused in turn: the mount either
 *             serves with its journal or fails, and the next mount recovers
 *   writes    writes of every size and place with all memory refused
 *   storm     writes from eight threads while the volume is being synced,
 *             with all memory refused
 *   pageout   a page written back with all memory refused
 *   indirect-short  on 4096-byte sectors, reads and writes past the direct
 *             blocks whose pointers are only in memory, with the heap or
 *             all memory refused: the right bytes or ENOMEM, never stale
 *             ones
 *   neighbour  on a volume that does not begin on a line, a write with no
 *             line to be made while another thread writes a block that
 *             shares a line with it
 *   cache-own    the cache's reserved lines alone: taken only when a line is
 *                refused and only by a marked thread, back as soon as idle
 *   cache-lru    reserved lines that stay pinned at the tail of the LRU do not
 *                keep the cache from taking over or freeing other lines
 *   cache-wait   a waiter for a reserved line wakes when it returns, also
 *                when it returned after the count and before the sleep
 *   begin-lines  an operation that finds the reserve's lines away with the
 *                transaction empty sleeps for them, and wakes when they
 *                return, when the volume stops and when its gate closes
 *
 * Each scenario runs what it does in a process of its own, so that the
 * flusher and the journal's worker start in each of them.
 *
 * With RESERVE_PLENTY set nothing is refused, which checks the scenarios
 * themselves.
 *
 * Build and run it with tests/ufs-journal-reserve-host-test.sh.
 */

#define HARNESS_THREADS
/* The page write-back's own try of a mutex, below. */
#define HARNESS_OWN_TRYLOCK
#include "volume-host-harness.inc"

extern char *getenv(const char *);
extern int system(const char *);
extern int snprintf(char *, size_t, const char *, ...);
extern long write(int, const void *, unsigned long);
extern int close(int);
extern int fork(void);
extern int waitpid(int, int *, int);
extern void _exit(int);
extern unsigned alarm(unsigned);
extern int usleep(unsigned);

/* The cache calls the scenarios watch, wrapped by the linker. */
int __real_buf_reserve_open(struct disk *disk, unsigned operation, unsigned commit, struct buf_reserve **result);
int __wrap_buf_reserve_open(struct disk *disk, unsigned operation, unsigned commit, struct buf_reserve **result);
void __real_buf_reserve_sleep(struct buf_reserve *reserve, uint64_t observed, uint64_t deadline);
void __wrap_buf_reserve_sleep(struct buf_reserve *reserve, uint64_t observed, uint64_t deadline);
void __real_buf_reserve_wake(struct buf_reserve *reserve);
void __wrap_buf_reserve_wake(struct buf_reserve *reserve);

/* The most reserved lines the begin-lines scenario holds. */
#define HELD_MAX	256U

/* The bytes the longest write of the scenarios moves. */
#define WRITE_MAX	(2U * 1024U * 1024U)

/* The most a file of the writes holds: past the second indirect level of an 8 KiB volume. */
#define SHADOW_MAX	(12U * 1024U * 1024U)

/* How long a scenario that must not hang may run, in seconds. */
#define LIMIT		60U

/* The threads that change modes, and those that write at once. */
#define CHMODDERS	12U
#define WRITERS		8U

/* How many times each thread changes the mode of its file. */
#define CHMOD_ROUNDS	40U

/* How many times each mixing thread goes round. */
#define MIX_ROUNDS	12U

/* The exit code of a process of the mount scenario that reached no more allocations. */
#define CHILD_DONE	2

/* What a case of the writes starts from. */
enum place {
	PLACE_NEW,
	PLACE_APPEND,
	PLACE_HOLE,
	PLACE_INDIRECT,
	PLACE_DOUBLE,
	PLACES
};

/* What one thread of a scenario does, and the file of its own it was given. */
struct writer {
	unsigned long thread;
	struct inode *file;
	unsigned index;
	int failed;
	volatile int done;
};

/* What the thread that holds a reserved line does. */
struct holder {
	struct buf_reserve *reserve;
	uint64_t block;
	volatile int holding;
	volatile int release;
	unsigned long thread;
};

/* The block size of the volume's file system. */
static uint32_t volume_block = 8192U;

/* The bytes written, the bytes a file holds, and a buffer read into. */
static uint8_t data[WRITE_MAX];
static uint8_t shadow[SHADOW_MAX];
static uint8_t read_back[65536];

/* Whether the thread that syncs is to stop. */
static volatile int syncer_stop;

static void mount_volume(void);
static void unmount_volume(void);
static void componentname_of(struct componentname *component, const char *name);
static struct inode *make_file(struct inode *directory, const char *name);
static struct inode *find_file(struct inode *directory, const char *name);
static ssize_t write_to(struct inode *file, off_t offset, const void *bytes, size_t length);
static void write_shadow(struct inode *file, off_t offset, size_t length, uint8_t seed);
static void verify_file(struct inode *file);
static void refuse_memory(void);
static void starve(int lines, int heap);
static void allow_memory(void);
static void dump_image(const char *path);
static void load_image(const char *path);
static void check_dump(const char *path);
static void in_child(void (*run)(void *), void *argument);
static int run_child(void (*run)(void *), void *argument);
static void work_path(char *path, size_t size, const char *name);
static void scenario_chmods(void);
static void scenario_mixed(void);
static void scenario_commit4k(void);
static void scenario_mount(void);
static void scenario_writes(void);
static void scenario_storm(void);
static void scenario_pageout(void);
static void scenario_indirect_short(void);
static void scenario_neighbour(void);
static void indirect_short_run(void *argument);
static void neighbour_run(void *argument);
static void neighbour_hook(void);
static void *neighbour_writer(void *argument);
static void read_all(struct inode *file, uint8_t value);
static void scenario_cache_own(void);
static void scenario_cache_lru(void);
static void scenario_cache_wait(void);
static void scenario_begin_lines(void);
static void hold_lines(unsigned wanted);
static void release_held(void);
static void stop_volume(void);
static void close_gate(void);
static void *closer_run(void *argument);
static void *chmod_once(void *argument);
static void drop_cache(void);
static void *holder_run(void *argument);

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
		{ "chmods", scenario_chmods },
		{ "mixed", scenario_mixed },
		{ "commit4k", scenario_commit4k },
		{ "mount", scenario_mount },
		{ "writes", scenario_writes },
		{ "storm", scenario_storm },
		{ "pageout", scenario_pageout },
		{ "indirect-short", scenario_indirect_short },
		{ "neighbour", scenario_neighbour },
		{ "cache-own", scenario_cache_own },
		{ "cache-lru", scenario_cache_lru },
		{ "cache-wait", scenario_cache_wait },
		{ "begin-lines", scenario_begin_lines },
	};
	const char *kind;
	int status;

	/* The volume of 4096-byte sectors and 32 KiB blocks. */
	kind = getenv("RESERVE_VOLUME");
	if (kind != NULL && kern_strcmp(kind, "4kn") == 0) {
		disk_sector_size = 4096U;
		volume_block = 32768U;
	}

	/* The neighbour scenario's volume begins 7 sectors into its disk. */
	if (argc > 1 && kern_strcmp(argv[1], "neighbour") == 0)
		partition_shift = 7;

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

/* The services of the kernel the page write-back reaches. */
int
mutex_trylock(
	struct mutex *mutex)
{
	if (__atomic_exchange_n(&mutex->locked, 1U, __ATOMIC_ACQUIRE) != 0U)
		return 0;
	mutex->owner = &harness_thread;
	return 1;
}

int
backing_mutation_begin_inode_claimed(
	struct inode *inode,
	const struct backing_claim *owner,
	struct backing_mutation_guard *guard)
{
	(void)inode;
	(void)owner;
	(void)guard;
	return 0;
}

int
vfs_clear_setid_on_writeback(
	struct inode *inode)
{
	(void)inode;
	return 0;
}

/* Mounts the volume for writing, with its journal. */
static void
mount_volume(void)
{
	struct fat_mount_args args;
	struct path directory;

	kern_memset(&args, 0, sizeof(args));
	args.fspec = partition_shift != 0 ? "sda1" : "sda";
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

/* Names one component of a path. */
static void
componentname_of(
	struct componentname *component,
	const char *name)
{
	component->cn_nameptr = name;
	component->cn_namelen = kern_strlen(name);
	component->cn_flags = 0;
}

/* Makes an empty file. */
static struct inode *
make_file(
	struct inode *directory,
	const char *name)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *made;

	componentname_of(&component, name);
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	CHECK(inode_create(directory, &component, &request, &made) == 0);
	return made;
}

/* Finds a file that is there. */
static struct inode *
find_file(
	struct inode *directory,
	const char *name)
{
	struct componentname component;
	struct inode *found;

	componentname_of(&component, name);
	found = NULL;
	CHECK(inode_lookup(directory, &component, &found) == 0);
	return found;
}

/* Writes bytes into a file at an offset, and answers what the write did. */
static ssize_t
write_to(
	struct inode *file,
	off_t offset,
	const void *bytes,
	size_t length)
{
	struct file open_file;

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	return open_file.f_ops->pwrite(&open_file, bytes, length, offset);
}

/* Writes a pattern at an offset, all of it, and notes it in the shadow. */
static void
write_shadow(
	struct inode *file,
	off_t offset,
	size_t length,
	uint8_t seed)
{
	ssize_t answer;
	size_t n;

	CHECK(length <= sizeof(data));
	CHECK((size_t)offset + length <= sizeof(shadow));
	for (n = 0; n < length; n++)
		data[n] = (uint8_t)(seed + n * 7U + (n >> 9));

	answer = write_to(file, offset, data, length);
	if (answer != (ssize_t)length) {
		printf("a write of %llu at %lld answered %lld\n", (unsigned long long)length, (long long)offset,
		    (long long)answer);
		CHECK(answer == (ssize_t)length);
	}
	kern_memcpy(shadow + offset, data, length);
}

/* Checks every byte of a file against the shadow. */
static void
verify_file(
	struct inode *file)
{
	struct file open_file;
	off_t at;
	size_t amount;

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	for (at = 0; at < file->i_size; at += (off_t)amount) {
		amount = sizeof(read_back);
		if ((off_t)amount > file->i_size - at)
			amount = (size_t)(file->i_size - at);
		CHECK(open_file.f_ops->pread(&open_file, read_back, amount, at) == (ssize_t)amount);
		if (kern_memcmp(read_back, shadow + at, amount) != 0) {
			printf("the file differs at %lld\n", (long long)at);
			CHECK(0);
		}
	}
}

/* Writes back and drops the cache, then refuses every line and all the heap. */
static void
refuse_memory(void)
{
	CHECK(buf_sync(volume_disk) == 0);
	(void)buf_reclaim((size_t)1U << 30, 0);
	starve(1, 1);
}

/* Refuses the lines of the cache, the heap, or both, unless memory is to be plenty. */
static void
starve(
	int lines,
	int heap)
{
	if (getenv("RESERVE_PLENTY") != NULL)
		return;
	line_refuse = lines;
	heap_refuse = heap;
}

/* Gives memory back. */
static void
allow_memory(void)
{
	line_refuse = 0;
	heap_refuse = 0;
}

/* Writes the image of the volume to a file of the work directory. */
static void
dump_image(
	const char *path)
{
	size_t done;
	size_t amount;
	int fd;

	fd = open(path, 0x241, 0644);
	CHECK(fd >= 0);
	for (done = 0; done < image_bytes; done += amount) {
		amount = image_bytes - done > 65536U ? 65536U : image_bytes - done;
		CHECK(write(fd, image + done, amount) == (long)amount);
	}
	CHECK(close(fd) == 0);
}

/* Puts an image written by dump_image() back into the volume. */
static void
load_image(
	const char *path)
{
	size_t done;
	long count;
	int fd;

	fd = open(path, 0);
	CHECK(fd >= 0);
	for (done = 0; done < image_bytes; done += (size_t)count) {
		count = read(fd, image + done, image_bytes - done);
		CHECK(count > 0);
	}
	CHECK(close(fd) == 0);
}

/* Has fsck read an image written by dump_image(); it must find nothing. */
static void
check_dump(
	const char *path)
{
	char command[1024];
	const char *fsck;

	fsck = getenv("RESERVE_FSCK");
	CHECK(fsck != NULL);
	CHECK(snprintf(command, sizeof(command), "%s -n %s", fsck, path) < (int)sizeof(command));
	CHECK(system(command) == 0);
}

/* Names a file of the work directory. */
static void
work_path(
	char *path,
	size_t size,
	const char *name)
{
	const char *work;

	work = getenv("RESERVE_WORK");
	CHECK(work != NULL);
	CHECK(snprintf(path, size, "%s/%s", work, name) < (int)size);
}

/* Runs a function in a process of its own, and answers how it ended. */
static int
run_child(
	void (*run)(void *),
	void *argument)
{
	int child;
	int status;

	(void)fflush(NULL);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		(void)alarm(LIMIT);
		run(argument);
		(void)fflush(NULL);
		_exit(0);
	}
	CHECK(waitpid(child, &status, 0) == child);

	/* A process that was killed by a signal answers 128 and the signal. */
	if ((status & 0x7f) != 0)
		return 128 + (status & 0x7f);
	return (status >> 8) & 0xff;
}

/* Runs a function in a process of its own, which has to end well. */
static void
in_child(
	void (*run)(void *),
	void *argument)
{
	int status;

	status = run_child(run, argument);
	if (status != 0) {
		printf("a process of the scenario ended with %d\n", status);
		CHECK(status == 0);
	}
}

/* Changes the mode of its own file over and over. */
static void *
chmodder(
	void *argument)
{
	struct writer *self;
	struct stat status;
	struct inode *file;
	unsigned round;

	self = argument;
	file = self->file;
	for (round = 0; round < CHMOD_ROUNDS; round++) {
		kern_memset(&status, 0, sizeof(status));
		status.st_mode = (file->i_mode & 0170000) | (round % 2U != 0 ? 0600U : 0644U);
		if (file->i_op->setattr(file, &status, INODE_ATTR_MODE) != 0)
			self->failed = 1;
	}
	return NULL;
}

/* Twelve threads change modes at once with the heap refused. */
static void
chmods_run(
	void *argument)
{
	struct writer threads[CHMODDERS];
	char name[8];
	unsigned n;

	(void)argument;
	mount_volume();
	for (n = 0; n < CHMODDERS; n++) {
		CHECK(snprintf(name, sizeof(name), "f%u", n) < (int)sizeof(name));
		threads[n].file = make_file(volume->m_root, name);
		threads[n].index = n;
		threads[n].failed = 0;
	}
	CHECK(mount_sync_all() == 0);
	starve(0, 1);
	for (n = 0; n < CHMODDERS; n++)
		CHECK(pthread_create(&threads[n].thread, NULL, chmodder, &threads[n]) == 0);
	for (n = 0; n < CHMODDERS; n++)
		CHECK(pthread_join(threads[n].thread, NULL) == 0);
	CHECK(mount_sync_all() == 0);
	allow_memory();
	for (n = 0; n < CHMODDERS; n++) {
		inode_release(threads[n].file);
		CHECK(threads[n].failed == 0);
	}
	CHECK(stops_said == 0U);
	unmount_volume();
}

static void
scenario_chmods(void)
{
	in_child(chmods_run, NULL);
}

/* Creates, writes, renames, truncates and unlinks its own names. */
static void *
mixer(
	void *argument)
{
	static __thread uint8_t bytes[300000];
	struct writer *self;
	struct inode_creation_request request;
	struct componentname from;
	struct componentname to;
	struct inode *file;
	struct stat status;
	char name[16];
	char renamed[16];
	unsigned round;

	self = argument;
	kern_memset(bytes, (int)('a' + self->index), sizeof(bytes));
	CHECK(snprintf(name, sizeof(name), "m%u", self->index) < (int)sizeof(name));
	CHECK(snprintf(renamed, sizeof(renamed), "r%u", self->index) < (int)sizeof(renamed));
	for (round = 0; round < MIX_ROUNDS; round++) {
		componentname_of(&from, name);
		file = NULL;
		if (inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) != 0 ||
		    inode_create(volume->m_root, &from, &request, &file) != 0) {
			self->failed = 1;
			continue;
		}
		if (write_to(file, 0, bytes, sizeof(bytes)) != (ssize_t)sizeof(bytes))
			self->failed = 1;
		componentname_of(&from, name);
		componentname_of(&to, renamed);
		if (inode_rename(volume->m_root, &from, volume->m_root, &to, 0) != 0)
			self->failed = 1;
		kern_memset(&status, 0, sizeof(status));
		status.st_size = 1000;
		if (file->i_op->setattr(file, &status, INODE_ATTR_SIZE) != 0)
			self->failed = 1;
		inode_release(file);
		componentname_of(&to, renamed);
		if (inode_unlink(volume->m_root, &to) != 0)
			self->failed = 1;
	}
	return NULL;
}

/* Eight threads mix the operations with no line to be made. */
static void
mixed_run(
	void *argument)
{
	struct writer threads[WRITERS];
	struct inode *file;
	unsigned n;

	(void)argument;
	mount_volume();
	file = make_file(volume->m_root, "first");
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	CHECK(buf_sync(volume_disk) == 0);
	(void)buf_reclaim((size_t)1U << 30, 0);
	starve(1, 0);
	for (n = 0; n < WRITERS; n++) {
		threads[n].index = n;
		threads[n].failed = 0;
		CHECK(pthread_create(&threads[n].thread, NULL, mixer, &threads[n]) == 0);
	}
	for (n = 0; n < WRITERS; n++)
		CHECK(pthread_join(threads[n].thread, NULL) == 0);
	CHECK(mount_sync_all() == 0);
	allow_memory();
	for (n = 0; n < WRITERS; n++)
		CHECK(threads[n].failed == 0);
	CHECK(stops_said == 0U);
	unmount_volume();
}

static void
scenario_mixed(void)
{
	in_child(mixed_run, NULL);
}

/* A commit with all memory refused, and what it put on the disk. */
static void
commit4k_run(
	void *argument)
{
	struct inode *file;
	uint8_t *reached;

	(void)argument;
	mount_volume();
	file = make_file(volume->m_root, "c");
	kern_memset(shadow, 0, 100000);
	write_shadow(file, 0, 100000, 9);
	inode_release(file);

	/* The change is in the running transaction; the commit has no memory. */
	starve(1, 1);
	CHECK(mount_sync_all() == 0);
	allow_memory();
	CHECK(stops_said == 0U);

	/* What the disk holds now, as after a power cut, mounts and replays. */
	reached = malloc(image_bytes);
	CHECK(reached != NULL);
	kern_memcpy(reached, image, image_bytes);
	unmount_volume();
	(void)buf_reclaim((size_t)1U << 30, 0);
	kern_memcpy(image, reached, image_bytes);
	mount_volume();
	file = find_file(volume->m_root, "c");
	CHECK(file->i_size == 100000);
	verify_file(file);
	inode_release(file);
	unmount_volume();
	free(reached);
}

static void
scenario_commit4k(void)
{
	in_child(commit4k_run, NULL);
}

/* Makes the journal of the volume, and writes the clean volume out. */
static void
prepare_clean(
	void *argument)
{
	char path[512];
	struct inode *file;

	(void)argument;
	mount_volume();
	file = make_file(volume->m_root, "kept");
	kern_memset(shadow, 0, 20000);
	write_shadow(file, 0, 20000, 3);
	inode_release(file);
	unmount_volume();
	work_path(path, sizeof(path), "mount-clean.img");
	dump_image(path);
}

/* Writes a volume out as it is with an unlinked file still held open. */
static void
prepare_orphan(
	void *argument)
{
	char path[512];
	struct componentname component;
	struct inode *file;

	(void)argument;
	work_path(path, sizeof(path), "mount-clean.img");
	load_image(path);
	mount_volume();
	file = make_file(volume->m_root, "orphan");
	kern_memset(shadow, 0, 200000);
	write_shadow(file, 0, 200000, 5);
	CHECK(mount_sync_all() == 0);
	componentname_of(&component, "orphan");
	CHECK(inode_unlink(volume->m_root, &component) == 0);
	CHECK(mount_sync_all() == 0);
	work_path(path, sizeof(path), "mount-orphan.img");
	dump_image(path);

	/* The process ends with the volume mounted. */
}

/* A mount with one of its allocations refused. */
struct mount_case {
	const char *start;
	int k;
};

static void
mount_place(
	void *argument)
{
	const struct mount_case *which;
	struct fat_mount_args args;
	struct path directory;
	struct mount *mounted;
	struct inode *file;
	uint8_t *start;
	char path[512];
	int reached;
	int error;

	which = argument;
	work_path(path, sizeof(path), which->start);
	load_image(path);
	start = malloc(image_bytes);
	CHECK(start != NULL);
	kern_memcpy(start, image, image_bytes);

	kern_memset(&args, 0, sizeof(args));
	args.fspec = "sda";
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	pmem_too = 1;
	malloc_only = getenv("RESERVE_PLENTY") != NULL ? -1 : which->k + 1;
	mounted = NULL;
	error = mount_at("ufs", &directory, "vol", 0U, &args, &mounted);
	reached = malloc_refusals != 0U;
	malloc_only = -1;
	pmem_too = 0;
	path_release(&directory);

	if (error == 0) {
		/* A mount that serves has its journal: it is never writing through. */
		volume = mounted;
		if ((volume_disk->d_flags & DISK_WRITE_CACHED) == 0 || writing_through_said != 0U) {
			printf("k %d of %s: mounted for writing without its journal\n", which->k, which->start);
			CHECK(0);
		}
	} else {
		CHECK(error == ENOMEM);
		if (kern_memcmp(image, start, image_bytes) != 0)
			printf("k %d of %s: the failed mount wrote to the volume\n", which->k, which->start);
		mount_volume();
	}

	/* The volume is as whole as a mount makes it, and fsck finds nothing. */
	if (kern_strcmp(which->start, "plain.img") != 0) {
		file = find_file(volume->m_root, "kept");
		CHECK(file->i_size == 20000);
		inode_release(file);
	}
	unmount_volume();
	work_path(path, sizeof(path), "mount-place.img");
	dump_image(path);
	check_dump(path);

	free(start);
	if (!reached) {
		(void)fflush(NULL);
		_exit(CHILD_DONE);
	}
}

/*
 * Each allocation of a mount refused in turn, on a clean volume, on one
 * with an orphan, and on one as mkfs leaves it, whose first mount makes
 * the journal.
 */
static void
scenario_mount(void)
{
	static const char *const starts[] = { "mount-clean.img", "mount-orphan.img", "plain.img" };
	struct mount_case which;
	unsigned start;
	unsigned bad;
	int status;

	char path[512];

	work_path(path, sizeof(path), "plain.img");
	dump_image(path);
	in_child(prepare_clean, NULL);
	in_child(prepare_orphan, NULL);
	bad = 0;
	for (start = 0; start < 3U; start++) {
		which.start = starts[start];
		for (which.k = 0; which.k < 2000; which.k++) {
			status = run_child(mount_place, &which);
			if (status == CHILD_DONE)
				break;
			if (status != 0) {
				printf("k %d of %s failed with %d\n", which.k, which.start, status);
				bad++;
			}
		}
		printf("%s: %d allocations tried\n", which.start, which.k);
		CHECK(which.k < 2000);
	}
	CHECK(bad == 0U);
}

/* Puts what a case starts from into the file, and answers where its write goes. */
static off_t
case_offset(
	struct inode *file,
	enum place place)
{
	switch (place) {
	case PLACE_APPEND:
		write_shadow(file, 0, 10000, 1);
		return 10000;
	case PLACE_HOLE:
		write_shadow(file, 4 * 1024 * 1024, 8192, 2);
		return 100;
	case PLACE_INDIRECT:
		return (off_t)12 * volume_block + 100;
	case PLACE_DOUBLE:
		return (off_t)(12U + 1024U) * volume_block + 100;
	default:
		return 0;
	}
}

/* One write of one size at one place with all memory refused. */
struct write_case {
	enum place place;
	size_t length;
};

static void
write_place(
	void *argument)
{
	const struct write_case *which;
	struct inode *file;
	char path[512];
	off_t offset;

	which = argument;
	mount_volume();
	file = make_file(volume->m_root, "w");
	kern_memset(shadow, 0, sizeof(shadow));
	offset = case_offset(file, which->place);
	CHECK(mount_sync_all() == 0);

	refuse_memory();
	write_shadow(file, offset, which->length, 11);
	allow_memory();

	CHECK(stops_said == 0U);
	inode_release(file);
	unmount_volume();
	(void)buf_reclaim((size_t)1U << 30, 0);
	mount_volume();
	file = find_file(volume->m_root, "w");
	verify_file(file);
	inode_release(file);
	unmount_volume();
	work_path(path, sizeof(path), "writes-place.img");
	dump_image(path);
	check_dump(path);
}

static void
scenario_writes(void)
{
	static const size_t lengths[] = { 1U, 3000U, 8192U, 300000U, WRITE_MAX };
	struct write_case which;
	unsigned place;
	unsigned n;
	unsigned bad;
	int status;

	bad = 0;
	for (place = 0; place < PLACES; place++) {
		for (n = 0; n < sizeof(lengths) / sizeof(lengths[0]); n++) {
			which.place = (enum place)place;
			which.length = lengths[n];

			/* The double indirect level of the big volume is past its end. */
			if (place == PLACE_DOUBLE && volume_block > 8192U)
				continue;
			status = run_child(write_place, &which);
			if (status != 0) {
				printf("place %u length %llu failed with %d\n", place,
				    (unsigned long long)lengths[n], status);
				bad++;
			}
		}
	}
	CHECK(bad == 0U);
}

/* Syncs the volume again and again until told to stop. */
static void *
syncer(
	void *argument)
{
	int *failed;

	failed = argument;
	while (!syncer_stop) {
		if (mount_sync_all() != 0)
			*failed = 1;
		(void)usleep(2000U);
	}
	return NULL;
}

/* Writes its own file at every size, some in holes and past the direct blocks. */
static void *
stormer(
	void *argument)
{
	static const size_t lengths[] = { 1U, 3000U, 8192U, 300000U };
	static const off_t offsets[] = { 0, 9000, 100000, 130000, 600000 };
	static __thread uint8_t bytes[300000];
	struct writer *self;
	size_t length;
	unsigned round;

	self = argument;
	kern_memset(bytes, (int)('A' + self->index), sizeof(bytes));
	for (round = 0; round < 20U; round++) {
		length = lengths[round % 4U];
		if (write_to(self->file, offsets[round % 5U], bytes, length) != (ssize_t)length)
			self->failed = 1;
	}
	return NULL;
}

static void
storm_run(
	void *argument)
{
	struct writer threads[WRITERS];
	unsigned long sync_thread;
	char name[8];
	unsigned n;
	int sync_failed;

	(void)argument;
	mount_volume();
	for (n = 0; n < WRITERS; n++) {
		CHECK(snprintf(name, sizeof(name), "s%u", n) < (int)sizeof(name));
		threads[n].file = make_file(volume->m_root, name);
	}
	CHECK(mount_sync_all() == 0);

	refuse_memory();
	sync_failed = 0;
	CHECK(pthread_create(&sync_thread, NULL, syncer, &sync_failed) == 0);
	for (n = 0; n < WRITERS; n++) {
		threads[n].index = n;
		threads[n].failed = 0;
		CHECK(pthread_create(&threads[n].thread, NULL, stormer, &threads[n]) == 0);
	}
	for (n = 0; n < WRITERS; n++)
		CHECK(pthread_join(threads[n].thread, NULL) == 0);
	syncer_stop = 1;
	CHECK(pthread_join(sync_thread, NULL) == 0);
	allow_memory();
	CHECK(sync_failed == 0);
	for (n = 0; n < WRITERS; n++) {
		inode_release(threads[n].file);
		CHECK(threads[n].failed == 0);
	}
	CHECK(stops_said == 0U);
	unmount_volume();
}

static void
scenario_storm(void)
{
	in_child(storm_run, NULL);
}

/* A page of a file written back the way the page cache writes it, with all memory refused. */
static void
pageout_run(
	void *argument)
{
	static uint8_t page[KERN_PAGE_SIZE];
	struct file open_file;
	struct file_io io;
	struct inode *file;
	char path[512];
	ssize_t count;
	int error;

	(void)argument;
	mount_volume();
	file = make_file(volume->m_root, "p");
	kern_memset(shadow, 0, 65536);
	write_shadow(file, 0, 65536, 4);
	CHECK(mount_sync_all() == 0);

	kern_memset(page, 0x6b, sizeof(page));
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	open_file.f_vm_inode = file;
	open_file.f_flags.value = O_RDWR;
	refuse_memory();
	error = file_io_begin(&open_file, FILE_IO_PWRITE, 8192,
	    FILE_IO_VM_OBJECT | FILE_IO_CONTENT_CHANGE | FILE_IO_DRAIN, &io);
	if (error != 0)
		printf("the page write could not begin: error %d\n", error);
	CHECK(error == 0);
	count = file_io_transfer(&io, page, sizeof(page));
	file_io_end(&io);
	allow_memory();
	if (count != (ssize_t)sizeof(page)) {
		printf("the page write answered %lld\n", (long long)count);
		CHECK(count == (ssize_t)sizeof(page));
	}
	kern_memcpy(shadow + 8192, page, sizeof(page));
	CHECK(stops_said == 0U);
	inode_release(file);
	unmount_volume();
	(void)buf_reclaim((size_t)1U << 30, 0);
	mount_volume();
	file = find_file(volume->m_root, "p");
	verify_file(file);
	inode_release(file);
	unmount_volume();
	work_path(path, sizeof(path), "pageout.img");
	dump_image(path);
	check_dump(path);
}

static void
scenario_pageout(void)
{
	in_child(pageout_run, NULL);
}

/* Writes back and drops every line nothing holds. */
static void
drop_cache(void)
{
	CHECK(buf_sync(volume_disk) == 0);
	(void)buf_reclaim((size_t)1U << 30, 0);
}

/*
 * Pins count lines, which end at the tail of the LRU, with the reserve's
 * lines when reserved is set, and then reads 64 clean ones.  The blocks lie
 * away from the volume's own structures.
 */
static uint64_t
fill_lru(
	unsigned count,
	int reserved)
{
	static uint8_t got[KERN_PAGE_SIZE];
	struct buf_reserve *reserve;
	struct buf_reserve_use use;
	uint32_t per_line;
	uint64_t block;
	unsigned n;

	per_line = KERN_PAGE_SIZE / volume_disk->d_block_size;
	block = volume_disk->d_block_count / 2U;
	block -= block % per_line;
	kern_memset(data, 0x33, KERN_PAGE_SIZE);
	CHECK(buf_sync(volume_disk) == 0);
	(void)buf_reclaim((size_t)1U << 30, 0);

	reserve = NULL;
	if (reserved) {
		CHECK(buf_reserve_open(volume_disk, count, 1U, &reserve) == 0);
		buf_reserve_enter(&use, reserve, BUF_RESERVE_OPERATION);
		line_refuse = 1;
	}
	for (n = 0; n < count; n++)
		CHECK(buf_write_pinned(volume_disk, block + (uint64_t)n * per_line, per_line, data, 7U) == 0);
	if (reserved) {
		line_refuse = 0;
		buf_reserve_leave(&use);
		CHECK(buf_reserve_busy(reserve, BUF_RESERVE_OPERATION) == count);
	}
	for (n = 0; n < 64U; n++)
		CHECK(buf_read(volume_disk, block + (uint64_t)(count + n) * per_line, per_line, got) == 0);

	/* The first block past the clean ones. */
	return block + (uint64_t)(count + 64U) * per_line;
}

/* A new block is read with no memory for a line, past lines pinned at the tail. */
static void
recycle_past_pins(
	void *argument)
{
	static uint8_t got[KERN_PAGE_SIZE];
	uint64_t next;
	int error;

	next = fill_lru(10U, *(int *)argument);
	line_refuse = 1;
	error = buf_read(volume_disk, next, KERN_PAGE_SIZE / volume_disk->d_block_size, got);
	line_refuse = 0;
	CHECK(error == 0);
}

/*
 * The clean lines are freed past more pinned lines than one walk looks at:
 * the first call may only move them out of the way.
 */
static void
reclaim_past_pins(
	void *argument)
{
	size_t freed;
	unsigned n;

	(void)fill_lru(300U, *(int *)argument);
	for (n = 0; n < 6U; n++) {
		freed = buf_reclaim(KERN_PAGE_SIZE, 0);
		if (n != 0)
			CHECK(freed >= KERN_PAGE_SIZE);
	}
}

static void
scenario_cache_lru(void)
{
	static int ordinary;
	static int reserved = 1;

	in_child(recycle_past_pins, &ordinary);
	in_child(recycle_past_pins, &reserved);
	in_child(reclaim_past_pins, &ordinary);
	in_child(reclaim_past_pins, &reserved);
}

/*
 * The reserved lines of the cache alone, on blocks of the disk away from
 * the volume's own structures (the image is read as a plain disk here).
 */
static void
scenario_cache_own(void)
{
	struct buf_reserve *reserve;
	struct buf_reserve_use operation;
	struct buf_reserve_use commit;
	struct buf_reserve_use none;
	struct buf *line;
	struct buf_view view;
	uint32_t per_line;
	uint32_t per_eight;
	uint64_t block;
	unsigned long before;
	unsigned long held;
	unsigned n;

	per_line = KERN_PAGE_SIZE / volume_disk->d_block_size;
	per_eight = per_line * 8U;
	CHECK(per_eight * volume_disk->d_block_size <= sizeof(read_back));
	block = volume_disk->d_block_count / 2U;
	block -= block % per_line;
	kern_memset(data, 0x5a, per_eight * volume_disk->d_block_size);

	CHECK(buf_reserve_open(volume_disk, 4U, 2U, &reserve) == 0);
	buf_reserve_enter(&operation, reserve, BUF_RESERVE_OPERATION);

	/* With memory to be had no reserved line is taken. */
	CHECK(buf_write(volume_disk, block, per_eight, data) == 0);
	CHECK(buf_read(volume_disk, block + per_eight, per_eight, read_back) == 0);
	CHECK(operation.taken == 0U);

	/* With no line to be had and nothing idle, the reads and writes take them and give them back. */
	drop_cache();
	line_refuse = 1;
	CHECK(buf_read(volume_disk, block, per_eight, read_back) == 0);
	CHECK(kern_memcmp(read_back, data, per_eight * volume_disk->d_block_size) == 0);
	CHECK(buf_write(volume_disk, block + 4U * per_eight, per_line, data) == 0);
	CHECK(operation.taken != 0U);
	CHECK(buf_reserve_busy(reserve, BUF_RESERVE_OPERATION) == 0U);

	/* A line held by a caller is away until it is released. */
	CHECK(buf_get(volume_disk, block + 2U * per_eight, &line) == 0);
	CHECK(line->b_reserve == reserve);
	CHECK(buf_reserve_busy(reserve, BUF_RESERVE_OPERATION) == 1U);
	buf_release(line);
	CHECK(buf_reserve_busy(reserve, BUF_RESERVE_OPERATION) == 0U);

	/* A pinned line stays through a sync; unpinned and written, it returns. */
	kern_memset(data, 0xa5, per_line * volume_disk->d_block_size);
	CHECK(buf_write_pinned(volume_disk, block + 3U * per_eight, per_line, data, 7U) == 0);
	CHECK(buf_reserve_busy(reserve, BUF_RESERVE_OPERATION) == 1U);
	CHECK(buf_sync(volume_disk) == 0);
	CHECK(buf_reserve_busy(reserve, BUF_RESERVE_OPERATION) == 1U);
	CHECK(buf_unpin(volume_disk, block + 3U * per_eight, per_line, 7U, NULL) == 0);
	CHECK(buf_sync(volume_disk) == 0);
	CHECK(buf_reserve_busy(reserve, BUF_RESERVE_OPERATION) == 0U);
	CHECK(kern_memcmp(image + (block + 3U * per_eight) * volume_disk->d_block_size, data,
	    per_line * volume_disk->d_block_size) == 0);

	/* A use of the other share takes from that share, and no use takes none. */
	buf_reserve_enter(&commit, reserve, BUF_RESERVE_COMMIT);
	CHECK(buf_get(volume_disk, block + 5U * per_eight, &line) == 0);
	CHECK(buf_reserve_busy(reserve, BUF_RESERVE_COMMIT) == 1U);
	CHECK(buf_reserve_busy(reserve, BUF_RESERVE_OPERATION) == 0U);
	buf_release(line);
	buf_reserve_enter(&none, NULL, BUF_RESERVE_OPERATION);
	CHECK(buf_get(volume_disk, block + 6U * per_eight, &line) == ENOMEM);
	buf_reserve_leave(&none);
	buf_reserve_leave(&commit);
	CHECK(curthread->buf_reserve_use == &operation);
	buf_reserve_leave(&operation);
	CHECK(curthread->buf_reserve_use == NULL);
	CHECK(buf_get(volume_disk, block + 6U * per_eight, &line) == ENOMEM);

	/* Lines of views are only copied, so none stays away. */
	kern_memset(&view, 0, sizeof(view));
	buf_reserve_enter(&operation, reserve, BUF_RESERVE_OPERATION);
	CHECK(buf_read_view(volume_disk, block + 7U * per_eight, per_line, read_back, &view) == 0);
	CHECK(buf_reserve_busy(reserve, BUF_RESERVE_OPERATION) == 0U);
	buf_view_release(&view);
	buf_reserve_leave(&operation);

	/* Closed with a line away, the reserve is freed when the line returns. */
	line_refuse = 0;
	drop_cache();
	line_refuse = 1;
	buf_reserve_enter(&operation, reserve, BUF_RESERVE_OPERATION);
	CHECK(buf_get(volume_disk, block + 8U * per_eight, &line) == 0);
	buf_reserve_leave(&operation);
	held = pmem_live_count;
	buf_reserve_close(reserve);
	before = pmem_live_count;
	CHECK(before == held);
	buf_release(line);
	CHECK(pmem_live_count == held - 6U);
	line_refuse = 0;
	for (n = 0; n < 4U; n++)
		drop_cache();
}

/* Takes a reserved line, holds it until told, and releases it. */
static void *
holder_run(
	void *argument)
{
	struct holder *self;
	struct buf_reserve_use use;
	struct buf *line;

	self = argument;
	buf_reserve_enter(&use, self->reserve, BUF_RESERVE_OPERATION);
	CHECK(buf_get(volume_disk, self->block, &line) == 0);
	self->holding = 1;
	while (!self->release)
		(void)usleep(1000);
	(void)usleep(50000);
	buf_release(line);
	buf_reserve_leave(&use);
	return NULL;
}

/* A waiter for a reserved line wakes by the return, not by its deadline. */
static void
scenario_cache_wait(void)
{
	struct holder holder;
	uint64_t sequence;
	uint64_t began;
	uint64_t limit;
	uint32_t per_line;

	per_line = KERN_PAGE_SIZE / volume_disk->d_block_size;
	holder.block = volume_disk->d_block_count / 2U;
	holder.block -= holder.block % per_line;
	holder.holding = 0;
	holder.release = 0;
	CHECK(buf_reserve_open(volume_disk, 1U, 1U, &holder.reserve) == 0);
	drop_cache();
	line_refuse = 1;
	limit = kern_ms_to_ticks(20000U);

	/* The waiter counts, finds the line away and sleeps; the release wakes it. */
	CHECK(pthread_create(&holder.thread, NULL, holder_run, &holder) == 0);
	while (!holder.holding)
		(void)usleep(1000);
	sequence = buf_reserve_sequence(holder.reserve);
	CHECK(buf_reserve_busy(holder.reserve, BUF_RESERVE_OPERATION) == 1U);
	began = clock_ticks();
	holder.release = 1;
	buf_reserve_sleep(holder.reserve, sequence, began + limit);
	CHECK(clock_ticks() - began < limit / 2U);
	CHECK(pthread_join(holder.thread, NULL) == 0);
	CHECK(buf_reserve_busy(holder.reserve, BUF_RESERVE_OPERATION) == 0U);

	/* A return after the count and before the sleep refuses the sleep. */
	holder.holding = 0;
	holder.release = 0;
	CHECK(pthread_create(&holder.thread, NULL, holder_run, &holder) == 0);
	while (!holder.holding)
		(void)usleep(1000);
	sequence = buf_reserve_sequence(holder.reserve);
	holder.release = 1;
	CHECK(pthread_join(holder.thread, NULL) == 0);
	began = clock_ticks();
	buf_reserve_sleep(holder.reserve, sequence, began + limit);
	CHECK(clock_ticks() - began < limit / 2U);

	/* So does a wake of another cause. */
	sequence = buf_reserve_sequence(holder.reserve);
	buf_reserve_wake(holder.reserve);
	began = clock_ticks();
	buf_reserve_sleep(holder.reserve, sequence, began + limit);
	CHECK(clock_ticks() - began < limit / 2U);

	line_refuse = 0;
	buf_reserve_close(holder.reserve);
}

/* The reserve the last mount opened, the sleeps and wakes on it, and what the next sleep does first. */
static struct buf_reserve *mounted_reserve;
static volatile unsigned reserve_sleeps;
static volatile unsigned reserve_wakes;
static void (*volatile before_sleep)(void);
static volatile uint64_t hooked_slept;
static struct buf *held[HELD_MAX];
static unsigned held_count;
static uint32_t held_block;
static unsigned long closer_thread;

int
__wrap_buf_reserve_open(
	struct disk *disk,
	unsigned operation,
	unsigned commit,
	struct buf_reserve **result)
{
	int error;

	error = __real_buf_reserve_open(disk, operation, commit, result);
	if (error == 0)
		mounted_reserve = *result;
	return error;
}

/*
 * Counts a sleep.  A sleep with something to do first does it after the
 * waiter counted and before it sleeps, and sleeps with a deadline far away,
 * so that only a wake ends it in time.
 */
void
__wrap_buf_reserve_sleep(
	struct buf_reserve *reserve,
	uint64_t observed,
	uint64_t deadline)
{
	void (*hook)(void);
	uint64_t began;

	reserve_sleeps++;
	hook = before_sleep;
	if (hook == NULL) {
		__real_buf_reserve_sleep(reserve, observed, deadline);
		return;
	}
	before_sleep = NULL;
	hook();
	began = clock_ticks();
	__real_buf_reserve_sleep(reserve, observed, began + kern_ms_to_ticks(20000U));
	hooked_slept = clock_ticks() - began;
}

void
__wrap_buf_reserve_wake(
	struct buf_reserve *reserve)
{
	__real_buf_reserve_wake(reserve);
	reserve_wakes++;
}

/*
 * Holds lines of the mounted volume's operation share, on blocks away from
 * its structures, until as many are away as wanted.  No line is to be had
 * while it holds them.
 */
static void
hold_lines(
	unsigned wanted)
{
	struct buf_reserve_use use;
	uint32_t per_line;
	unsigned busy;

	per_line = KERN_PAGE_SIZE / volume_disk->d_block_size;
	drop_cache();
	line_refuse = 1;
	buf_reserve_enter(&use, mounted_reserve, BUF_RESERVE_OPERATION);
	busy = buf_reserve_busy(mounted_reserve, BUF_RESERVE_OPERATION);
	while (busy < wanted) {
		CHECK(held_count < HELD_MAX);
		CHECK(buf_get(volume_disk, held_block, &held[held_count]) == 0);
		held_count++;
		held_block += per_line;
		busy = buf_reserve_busy(mounted_reserve, BUF_RESERVE_OPERATION);
	}
	buf_reserve_leave(&use);
}

/* Releases every held line. */
static void
release_held(void)
{
	while (held_count != 0U) {
		held_count--;
		buf_release(held[held_count]);
	}
}

/* Stops the volume, as the shutdown that runs out of time does. */
static void
stop_volume(void)
{
	volume->m_type->stop(volume, "the test stops the volume", EIO);
}

static void *
closer_run(
	void *argument)
{
	(void)argument;
	CHECK(volume->m_type->prepare_unmount(volume) == 0);
	return NULL;
}

/* Closes the journal and its gate from another thread, while the waiter is about to sleep. */
static void
close_gate(void)
{
	unsigned wakes;

	line_refuse = 0;
	wakes = reserve_wakes;
	CHECK(pthread_create(&closer_thread, NULL, closer_run, NULL) == 0);
	while (reserve_wakes == wakes)
		(void)usleep(1000);
	(void)usleep(200000);
}

/* Changes one file's mode once. */
static void *
chmod_once(
	void *argument)
{
	struct writer *self;
	struct stat status;
	struct inode *file;

	self = argument;
	file = self->file;
	kern_memset(&status, 0, sizeof(status));
	status.st_mode = (file->i_mode & 0170000) | (self->index % 2U != 0 ? 0600U : 0644U);
	self->failed = 0;
	if (file->i_op->setattr(file, &status, INODE_ATTR_MODE) != 0)
		self->failed = 1;
	self->done = 1;
	return NULL;
}

/*
 * The transaction is empty, nothing is in flight and more lines are away
 * than a change of mode leaves: its begin sleeps for them.  It wakes when
 * they return, also when they return after it counted, when the volume
 * stops, and when the gate closes.
 */
static void
begin_lines_run(
	void *argument)
{
	struct writer changer;
	uint64_t began;
	uint64_t passed;
	unsigned slept;

	(void)argument;
	mount_volume();
	CHECK(mounted_reserve != NULL);
	held_block = (uint32_t)(volume_disk->d_block_count / 2U);
	held_block -= held_block % (KERN_PAGE_SIZE / volume_disk->d_block_size);
	changer.file = make_file(volume->m_root, "a");
	changer.index = 1;
	CHECK(mount_sync_all() == 0);

	/* It sleeps rather than go round: once a poll of 100 ms at most. */
	hold_lines(212U);
	changer.done = 0;
	reserve_sleeps = 0;
	began = clock_ticks();
	CHECK(pthread_create(&changer.thread, NULL, chmod_once, &changer) == 0);
	(void)usleep(150000);
	slept = reserve_sleeps;
	passed = clock_ticks() - began;
	CHECK(!changer.done);
	CHECK(slept >= 1U);
	CHECK(slept <= passed / kern_ms_to_ticks(100U) + 1U);
	release_held();
	CHECK(pthread_join(changer.thread, NULL) == 0);
	CHECK(changer.failed == 0);
	line_refuse = 0;
	CHECK(mount_sync_all() == 0);

	/* Lines returned after it counted and before it sleeps wake it. */
	hold_lines(212U);
	changer.index = 0;
	before_sleep = release_held;
	hooked_slept = ~0ULL;
	CHECK(pthread_create(&changer.thread, NULL, chmod_once, &changer) == 0);
	CHECK(pthread_join(changer.thread, NULL) == 0);
	CHECK(changer.failed == 0);
	CHECK(hooked_slept < kern_ms_to_ticks(10000U));
	line_refuse = 0;
	CHECK(mount_sync_all() == 0);

	/* A gate that closes wakes it, and it goes on uncharged. */
	hold_lines(212U);
	changer.index = 1;
	before_sleep = close_gate;
	hooked_slept = ~0ULL;
	CHECK(pthread_create(&changer.thread, NULL, chmod_once, &changer) == 0);
	CHECK(pthread_join(changer.thread, NULL) == 0);
	CHECK(pthread_join(closer_thread, NULL) == 0);
	CHECK(changer.failed == 0);
	CHECK(hooked_slept < kern_ms_to_ticks(10000U));
	release_held();
	CHECK(stops_said == 0U);
	inode_release(changer.file);
	unmount_volume();

	/* A volume that stops wakes it, and it is refused. */
	mount_volume();
	changer.file = find_file(volume->m_root, "a");
	CHECK(mount_sync_all() == 0);
	hold_lines(212U);
	changer.index = 0;
	before_sleep = stop_volume;
	hooked_slept = ~0ULL;
	CHECK(pthread_create(&changer.thread, NULL, chmod_once, &changer) == 0);
	CHECK(pthread_join(changer.thread, NULL) == 0);
	CHECK(changer.failed == 1);
	CHECK(hooked_slept < kern_ms_to_ticks(10000U));
	CHECK(stops_said != 0U);
	release_held();
	line_refuse = 0;
	inode_release(changer.file);
}

static void
scenario_begin_lines(void)
{
	in_child(begin_lines_run, NULL);
}

/*
 * A block past the direct ones, written but not yet committed, so that its
 * pointer is only in the memory of the indirect block: a read answers it or
 * ENOMEM, a write into it changes it or changes nothing.
 */
static void
indirect_short_run(
	void *argument)
{
	struct inode *file;
	struct file open_file;
	off_t at;
	ssize_t got;
	int lines;

	lines = *(const int *)argument;
	mount_volume();
	CHECK(mounted_reserve != NULL);
	file = make_file(volume->m_root, "i");
	at = (off_t)12 * volume_block;
	write_shadow(file, 0, (size_t)at + volume_block, 0x11U);
	CHECK(mount_sync_all() == 0);
	write_shadow(file, at + volume_block, volume_block, 0x22U);

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	heap_refuse = 1;
	line_refuse = lines;
	got = open_file.f_ops->pread(&open_file, read_back, volume_block, at + volume_block);
	printf("lines %d: a read answered %lld\n", lines, (long long)got);
	CHECK(got == -ENOMEM || got == (ssize_t)volume_block);
	if (got > 0)
		CHECK(kern_memcmp(read_back, shadow + at + volume_block, volume_block) == 0);

	kern_memset(data, 0x33, 100U);
	got = write_to(file, at + volume_block + 1000, data, 100U);
	printf("lines %d: a write answered %lld\n", lines, (long long)got);
	CHECK(got == 100 || got == -ENOMEM);
	if (got == 100)
		kern_memset(shadow + at + volume_block + 1000, 0x33, 100U);
	heap_refuse = 0;
	line_refuse = 0;

	verify_file(file);
	CHECK(mount_sync_all() == 0);
	inode_release(file);
	unmount_volume();
	mount_volume();
	file = find_file(volume->m_root, "i");
	verify_file(file);
	inode_release(file);
	unmount_volume();
}

static void
scenario_indirect_short(void)
{
	int lines;

	CHECK(volume_block > 8192U);
	for (lines = 0; lines < 2; lines++)
		in_child(indirect_short_run, &lines);
}

/* The files of the neighbour scenario, and the thread its hook starts. */
static struct inode *neighbours[8];
static unsigned neighbour_left;
static unsigned long neighbour_thread;
static int neighbour_started;

/* At the neighbour_left-th write of the disk, lets the others write. */
static void
neighbour_hook(void)
{
	if (--neighbour_left > 0U) {
		during_write = neighbour_hook;
		return;
	}
	line_refuse = 0;
	neighbour_started = 1;
	CHECK(pthread_create(&neighbour_thread, NULL, neighbour_writer, NULL) == 0);

	/* Long enough for a writer that need not wait for this write. */
	(void)usleep(300000);
}

/* Writes the seven other files. */
static void *
neighbour_writer(
	void *argument)
{
	static uint8_t others[8192];
	unsigned n;

	(void)argument;
	kern_memset(others, 0x77, sizeof(others));
	for (n = 0; n < 8U; n++) {
		if (n != 3U)
			CHECK(write_to(neighbours[n], 0, others, sizeof(others)) == (ssize_t)sizeof(others));
	}
	return NULL;
}

/* The first 8192 bytes of a file are all value. */
static void
read_all(
	struct inode *file,
	uint8_t value)
{
	struct file open_file;
	unsigned n;

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	CHECK(open_file.f_ops->pread(&open_file, read_back, 8192U, 0) == 8192);
	for (n = 0; n < 8192U; n++) {
		if (read_back[n] != value) {
			printf("byte %u is %02x, not %02x\n", n, read_back[n], value);
			CHECK(0);
		}
	}
}

/*
 * The write of one file goes to the disk a part at a time; in the middle of
 * it the other files, whose blocks share lines with it, are written.  Every
 * file then holds its own bytes, in the cache and on the disk.
 */
static void
neighbour_run(
	void *argument)
{
	char name[3] = "n0";
	unsigned n;

	mount_volume();
	kern_memset(data, 0x11, 8192U);
	for (n = 0; n < 8U; n++) {
		name[1] = (char)('0' + n);
		neighbours[n] = make_file(volume->m_root, name);
		CHECK(write_to(neighbours[n], 0, data, 8192U) == 8192);
	}
	CHECK(mount_sync_all() == 0);
	(void)buf_reclaim((size_t)1U << 30, 0);

	kern_memset(data, 0x22, 8192U);
	neighbour_left = *(const unsigned *)argument;
	neighbour_started = 0;
	during_write = neighbour_hook;
	line_refuse = 1;
	CHECK(write_to(neighbours[3], 0, data, 8192U) == 8192);
	line_refuse = 0;
	during_write = NULL;
	if (neighbour_started)
		CHECK(pthread_join(neighbour_thread, NULL) == 0);
	else
		printf("the write reached the disk fewer than %u times\n", *(const unsigned *)argument);

	read_all(neighbours[3], 0x22U);
	for (n = 0; n < 8U; n++) {
		if (n != 3U)
			read_all(neighbours[n], neighbour_started ? 0x77U : 0x11U);
		inode_release(neighbours[n]);
	}
	unmount_volume();

	mount_volume();
	for (n = 0; n < 8U; n++) {
		name[1] = (char)('0' + n);
		neighbours[n] = find_file(volume->m_root, name);
		read_all(neighbours[n], n == 3U ? 0x22U : (neighbour_started ? 0x77U : 0x11U));
		inode_release(neighbours[n]);
	}
	unmount_volume();
}

static void
scenario_neighbour(void)
{
	static unsigned at[] = { 1U, 2U, 3U };
	unsigned n;

	for (n = 0; n < 3U; n++)
		in_child(neighbour_run, &at[n]);
}
