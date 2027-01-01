/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's shutdown preparation on the host while a mounted medium
 * is gone.
 *
 * The kernel sources src/kern/shutdown.c, src/kern/vfs/mount.c,
 * src/kern/block/writeback.c and src/kern/block/io.c are built as they are
 * and linked with this file, and disk_media_status() is cut out of
 * src/kern/block/disk.c.  The disks and the file system are stubs: a sync
 * reports ENXIO once the medium of its disk is gone, as a disk flush does,
 * or the error a scenario chooses.
 *
 * Each scenario is one run of the program, since a finished preparation
 * cannot be started again.  Without an argument the names are listed.
 *
 *   healthy          every volume is there
 *   lost             a mounted stick was pulled out while a file is open
 *   lost-dirty       the same, with written pages the medium never took
 *   lost-writeback   the same, on a volume the background writer serves
 *   lost-partition   the mounted disk is a partition of the lost one
 *   lost-loop        a loop disk whose file is on the lost medium
 *   lost-root        the medium of the root itself
 *   lost-and-failing a lost stick, and a volume that is there and fails
 *   failing          a volume that is there and fails
 *   closed           the file is closed later, and the forced unmount passes
 *   lost-in-sync     the medium goes while its volume is being written out
 *   lost-silent      a lost volume whose sync answers success
 *   failing-once     the shutdown's write of the pages fails once on a volume that is there
 *   kept-dirty       a volume that is there keeps dirty pages: the kernel stops
 *   lost-layered     a volume without a disk, as an overlay, over the lost one
 *   failing-layered  the same over a medium that is there and fails
 *   disposed         the writer of a healthy volume is retired
 *   disposed-lost    the writer of a lost volume is kept, a healthy one retired
 *
 * Build and run it with tests/shutdown-lost-media-host-test.sh.  The last
 * line of a scenario that passes is "NAME: PASS".
 */

#include <hal/hal.h>
#include <kern/cache-memory.h>
#include <kern/clock.h>
#include <kern/disk.h>
#include <kern/file.h>
#include <kern/inode.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/loop.h>
#include <kern/mount.h>
#include <kern/namecache.h>
#include <kern/namei.h>
#include <kern/page.h>
#include <kern/path-buffer.h>
#include <kern/readahead.h>
#include <kern/sched.h>
#include <kern/system-device.h>
#include <kern/thread.h>
#include <kern/vfs.h>
#include <kern/vm-object.h>
#include <kern/vm-phys.h>
#include <kern/writeback.h>
#include <uapi/errno.h>
#include <uapi/unmount.h>
#include <stdio.h>

void abort(void);
void _Exit(int);
char *strstr(const char *, const char *);
void *calloc(size_t, size_t);
void free(void *);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* How often init's loop is played before a shutdown is called endless. */
#define TEST_TRIES	20U

/* The disks a scenario may use. */
enum test_disk {
	TEST_ROOT,
	TEST_STICK,
	TEST_PART,
	TEST_LOOP,
	TEST_OTHER,
	TEST_DISKS
};

/* One name a scenario is asked for by, and the function that runs it. */
struct scenario {
	const char *name;
	void (*run)(void);
};

/* The disks, the root inode of each one's volume, and what its sync answers while the medium is there. */
static struct disk disks[TEST_DISKS];
static struct inode roots[TEST_DISKS];
static int sync_error[TEST_DISKS];

/* How often a volume was written out with success, and whether its page cache holds written pages. */
static unsigned synced[TEST_DISKS];
static int dirty[TEST_DISKS];

/* The background writer's budget a dirty page is charged to, NULL for a volume without the writer. */
static struct writeback_budget *charged[TEST_DISKS];

/* The files open on the stick, and whether the background writer serves the volumes mounted from now on. */
static unsigned open_files;
static int with_writer;

/*
 * The faults a scenario arms: the disk whose medium goes while its volume is
 * being written out (-1 for none), the disk whose volume answers a sync with
 * success although its medium is gone, how often a write of the pages fails,
 * a write that says it wrote and did not, and whether the kernel's stop for
 * dirty pages left behind is the expected end.
 */
static int pull_in_sync = -1;
static int silent_disk = -1;
static unsigned write_failures;
static int write_lies;
static int fatal_expected;

/* How often the kernel said in the log that a medium is gone. */
static unsigned gone_logged;

/* The path buffer the mount code borrows. */
static char path_buffer[KERN_PATH_BUFFER_BYTES];

static void scenario_healthy(void);
static void scenario_lost(void);
static void scenario_lost_dirty(void);
static void scenario_lost_writeback(void);
static void scenario_lost_partition(void);
static void scenario_lost_loop(void);
static void scenario_lost_root(void);
static void scenario_lost_and_failing(void);
static void scenario_failing(void);
static void scenario_closed(void);
static void scenario_lost_in_sync(void);
static void scenario_lost_silent(void);
static void scenario_failing_once(void);
static void scenario_kept_dirty(void);
static void scenario_lost_layered(void);
static void scenario_failing_layered(void);
static void scenario_disposed(void);
static void scenario_disposed_lost(void);
static unsigned devices(void);
static void setup(void);
static void add(enum test_disk disk, const char *name);
static void add_layered(enum test_disk disk);
static void store(enum test_disk disk);
static void settle(unsigned number);
static void pull(enum test_disk disk);
static unsigned shut_down(void);
static unsigned disk_number(const struct mount *mountp);
static int volume_mount(struct mount *mountp);
static int volume_sync(struct mount *mountp);
static int volume_lost(struct mount *mountp);
static void volume_drop(struct mount *mountp);
static int volume_writeback(struct file *file, off_t offset, size_t length);
static int volume_wants_writer(struct mount *mountp);
static int layered_mount(struct mount *mountp);
static int layered_sync(struct mount *mountp);
static struct disk *layered_storage(struct mount *mountp);

/* The file system of every volume here. */
static const struct filesystem_type volume_type = {
	.fs_name = "volume",
	.mount = volume_mount,
	.sync = volume_sync,
	.prepare_unmount_revoked = volume_lost,
	.commit_unmount_revoked = volume_drop,
	.writeback_range = volume_writeback,
	.writeback_default = volume_wants_writer
};

/* A file system that has no disk of its own and keeps its files on another volume's. */
static const struct filesystem_type layered_type = {
	.fs_name = "layered",
	.fs_flags = FILESYSTEM_NODEV,
	.mount = layered_mount,
	.sync = layered_sync,
	.storage = layered_storage
};

/* The disk below the layered volume, and its root. */
static struct disk *layered_disk;
static struct inode layered_root;

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "healthy", scenario_healthy },
	{ "lost", scenario_lost },
	{ "lost-dirty", scenario_lost_dirty },
	{ "lost-writeback", scenario_lost_writeback },
	{ "lost-partition", scenario_lost_partition },
	{ "lost-loop", scenario_lost_loop },
	{ "lost-root", scenario_lost_root },
	{ "lost-and-failing", scenario_lost_and_failing },
	{ "failing", scenario_failing },
	{ "closed", scenario_closed },
	{ "lost-in-sync", scenario_lost_in_sync },
	{ "lost-silent", scenario_lost_silent },
	{ "failing-once", scenario_failing_once },
	{ "kept-dirty", scenario_kept_dirty },
	{ "lost-layered", scenario_lost_layered },
	{ "failing-layered", scenario_failing_layered },
	{ "disposed", scenario_disposed },
	{ "disposed-lost", scenario_disposed_lost }
};

/* The kernel's own test of a medium. */
#include "disk-media-status.inc"

/*
 * Runs the scenario its argument names.
 */
int
main(
	int argc,
	char **argv)
{
	unsigned index;

	/* Runs the one that was asked for, and lists them all without a name. */
	for (index = 0; index < sizeof(scenarios) / sizeof(scenarios[0]); index++) {
		if (argc < 2) {
			printf("%s\n", scenarios[index].name);
			continue;
		}
		if (kern_strcmp(argv[1], scenarios[index].name) != 0)
			continue;
		setup();
		scenarios[index].run();
		printf("%s: PASS\n", argv[1]);
		return 0;
	}

	/* A name there is no scenario for is a mistake. */
	if (argc >= 2)
		return 2;

	/* Succeeded: the names are listed. */
	return 0;
}

/* A machine whose volumes are all there goes down at the first try. */
static void
scenario_healthy(void)
{
	add(TEST_STICK, "stick");
	CHECK(mount_sync_all() == 0);
	CHECK(shut_down() == 1);
	CHECK(synced[TEST_ROOT] >= 2);
	CHECK(synced[TEST_STICK] >= 2);
}

/* A stick that was pulled out does not hold the machine, and sync(2) still says what was lost. */
static void
scenario_lost(void)
{
	unsigned before;

	add(TEST_STICK, "stick");
	open_files = 1;
	pull(TEST_STICK);

	/* The daemon's one forced unmount meets the open file. */
	CHECK(unmount("/stick", MNT_FORCE) == EBUSY);
	CHECK(mount_sync_all() == ENXIO);

	/* The root is written out before the machine goes. */
	before = synced[TEST_ROOT];
	CHECK(shut_down() == 1);
	CHECK(synced[TEST_ROOT] > before);
}

/* The same, with pages the medium never took. */
static void
scenario_lost_dirty(void)
{
	add(TEST_STICK, "stick");
	store(TEST_STICK);
	pull(TEST_STICK);
	CHECK(mount_sync_all() == ENXIO);
	CHECK(shut_down() == 1);
}

/* The same, on a volume the background writer serves. */
static void
scenario_lost_writeback(void)
{
	with_writer = 1;
	add(TEST_STICK, "stick");
	store(TEST_STICK);
	pull(TEST_STICK);
	CHECK(shut_down() == 1);
	CHECK(synced[TEST_ROOT] != 0);
}

/* The mounted disk is a partition of the one that went. */
static void
scenario_lost_partition(void)
{
	disks[TEST_PART].d_parent = &disks[TEST_STICK];
	add(TEST_PART, "part");
	pull(TEST_STICK);
	CHECK(mount_sync_all() == ENXIO);
	CHECK(shut_down() == 1);
}

/* A volume in a file of the medium that went is lost with it. */
static void
scenario_lost_loop(void)
{
	disks[TEST_LOOP].d_media_backing = &disks[TEST_STICK];
	add(TEST_STICK, "stick");
	add(TEST_LOOP, "image");
	pull(TEST_STICK);
	CHECK(shut_down() == 1);
}

/* A machine whose own medium is gone has nothing to wait for. */
static void
scenario_lost_root(void)
{
	pull(TEST_ROOT);
	CHECK(shut_down() == 1);
}

/* A lost stick does not hide a volume that is there and could not be written out. */
static void
scenario_lost_and_failing(void)
{
	add(TEST_STICK, "stick");
	add(TEST_OTHER, "other");
	pull(TEST_STICK);
	sync_error[TEST_OTHER] = EIO;
	CHECK(system_shutdown_prepare() != 0);
	CHECK(system_shutdown_prepare() != 0);

	/* The volume comes back within the retries, and everything it holds is written. */
	sync_error[TEST_OTHER] = 0;
	CHECK(shut_down() <= 2);
	CHECK(synced[TEST_OTHER] != 0);
}

/* A volume that is there and fails holds the machine, as before. */
static void
scenario_failing(void)
{
	add(TEST_OTHER, "other");
	sync_error[TEST_OTHER] = EIO;
	CHECK(shut_down() == TEST_TRIES + 1U);
}

/* Once the file is closed the forced unmount passes, and nothing is left to report. */
static void
scenario_closed(void)
{
	with_writer = 1;
	add(TEST_STICK, "stick");
	store(TEST_STICK);
	open_files = 1;
	pull(TEST_STICK);
	CHECK(unmount("/stick", MNT_FORCE) == EBUSY);
	CHECK(unmount("/stick", MNT_FORCE) == EBUSY);
	open_files = 0;
	CHECK(unmount("/stick", MNT_FORCE) == 0);
	CHECK(unmount("/stick", MNT_FORCE) == ENOENT);
	CHECK(mount_sync_all() == 0);
	CHECK(shut_down() == 1);
}

/* A medium that goes during the last sync does not hold the machine. */
static void
scenario_lost_in_sync(void)
{
	add(TEST_STICK, "stick");
	pull_in_sync = TEST_STICK;
	CHECK(system_shutdown_prepare() == 0);
}

/* A volume that answers success for a lost medium is still named in the log. */
static void
scenario_lost_silent(void)
{
	add(TEST_STICK, "stick");
	silent_disk = TEST_STICK;
	pull(TEST_STICK);

	/* The ordinary sync says nothing about the medium. */
	CHECK(mount_sync_all() == 0);
	CHECK(gone_logged == 0);

	/* The last one does. */
	CHECK(system_shutdown_prepare() == 0);
	CHECK(gone_logged != 0);
}

/* A write that fails once on a volume that is there is retried, and writes it. */
static void
scenario_failing_once(void)
{
	with_writer = 1;
	add(TEST_OTHER, "other");
	store(TEST_OTHER);
	write_failures = 1;
	CHECK(system_shutdown_prepare() == EIO);
	CHECK(system_shutdown_prepare() == 0);
	CHECK(dirty[TEST_OTHER] == 0);
}

/* Dirty pages left on a volume that is there stop the shutdown dead. */
static void
scenario_kept_dirty(void)
{
	with_writer = 1;
	add(TEST_OTHER, "other");
	store(TEST_OTHER);
	write_lies = 1;
	fatal_expected = 1;
	(void)system_shutdown_prepare();
	CHECK(!"a volume that is there kept dirty pages and nothing stopped the shutdown");
}

/* A volume without a disk is lost with the medium that holds its files. */
static void
scenario_lost_layered(void)
{
	add(TEST_STICK, "stick");
	add_layered(TEST_STICK);
	pull(TEST_STICK);
	CHECK(mount_sync_all() == ENXIO);
	CHECK(shut_down() == 1);
}

/* One whose medium is there and fails holds the machine, as any other. */
static void
scenario_failing_layered(void)
{
	add(TEST_OTHER, "other");
	add_layered(TEST_OTHER);
	sync_error[TEST_OTHER] = EIO;
	CHECK(system_shutdown_prepare() != 0);

	/* The medium takes its writes again. */
	sync_error[TEST_OTHER] = 0;
	CHECK(shut_down() == 1);
}

/* The writer of a healthy volume gives its budget back. */
static void
scenario_disposed(void)
{
	with_writer = 1;
	add(TEST_OTHER, "other");
	store(TEST_OTHER);
	CHECK(devices() == 1);
	CHECK(system_shutdown_prepare() == 0);
	CHECK(devices() == 0);
}

/* Only the writer of the lost medium keeps its budget. */
static void
scenario_disposed_lost(void)
{
	with_writer = 1;
	add(TEST_OTHER, "other");
	add(TEST_STICK, "stick");
	store(TEST_OTHER);
	store(TEST_STICK);
	pull(TEST_STICK);
	CHECK(devices() == 2);
	CHECK(system_shutdown_prepare() == 0);
	CHECK(devices() == 1);
	CHECK(dirty[TEST_OTHER] == 0);
}

/* The devices the writer's budgets are charged to now. */
static unsigned
devices(void)
{
	struct writeback_budget_stats stats;

	writeback_budget_snapshot(&stats);
	return (unsigned)stats.devices;
}

/* Lays the disks out and mounts the root. */
static void
setup(void)
{
	static const char *const names[TEST_DISKS] = { "root0", "sda", "sda1", "loop0", "nvme0" };
	struct fat_mount_args args;
	unsigned index;

	/* Every disk is live and has one reference of its own. */
	for (index = 0; index < TEST_DISKS; index++) {
		kern_strcpy(disks[index].d_name, names[index]);
		disks[index].d_block_size = 512;
		disks[index].d_block_count = 2048;
		refcount_init(&disks[index].d_refs, 1);
		roots[index].i_type = INODE_DIR;
		roots[index].i_ino = 2;
		refcount_init(&roots[index].i_refs, 1);
	}

	/* The root volume. */
	mount_reset();
	CHECK(filesystem_register(&volume_type) == 0);
	kern_memset(&args, 0, sizeof(args));
	args.fspec = names[TEST_ROOT];
	CHECK(mount_root_create("volume", 0, &args, NULL) == 0);
}

/* Mounts a disk's volume on a directory of the root. */
static void
add(
	enum test_disk disk,
	const char *name)
{
	struct fat_mount_args args;
	struct path directory;

	kern_memset(&args, 0, sizeof(args));
	args.fspec = disks[disk].d_name;
	path_set(&directory, mount_root_get_ref(), &roots[TEST_ROOT]);
	mount_release(directory.p_mount);
	CHECK(mount_at("volume", &directory, name, 0, &args, NULL) == 0);
	path_release(&directory);
}

/* Mounts a volume without a disk, whose files are on the one given. */
static void
add_layered(
	enum test_disk disk)
{
	struct path directory;
	int error;

	/* Its root, which no disk has. */
	layered_disk = &disks[disk];
	layered_root.i_type = INODE_DIR;
	layered_root.i_ino = 2;
	refcount_init(&layered_root.i_refs, 1);

	/* Shows it in the root. */
	error = filesystem_register(&layered_type);
	CHECK(error == 0);
	path_set(&directory, mount_root_get_ref(), &roots[TEST_ROOT]);
	mount_release(directory.p_mount);
	error = mount_at("layered", &directory, "layered", 0, NULL, NULL);
	CHECK(error == 0);
	path_release(&directory);
}

/* Leaves one written page in the page cache, charged as a write charges it. */
static void
store(
	enum test_disk disk)
{
	struct writeback_ticket ticket;
	int error;

	/* The background writer holds a credit for the page; without the writer there is none. */
	kern_memset(&ticket, 0, sizeof(ticket));
	error = writeback_mount_admit(roots[disk].i_mount, &ticket);
	if (error == 0) {
		charged[disk] = ticket.budget;
		writeback_ticket_commit(&ticket, KERN_PAGE_SIZE);
		writeback_ticket_release(&ticket);
	}
	CHECK((error == 0) == (with_writer != 0));
	dirty[disk] = 1;
}

/* Ends a dirty page, written or given up, and gives its credit back. */
static void
settle(
	unsigned number)
{
	if (dirty[number] && charged[number] != NULL)
		writeback_budget_clean(charged[number], KERN_PAGE_SIZE);
	charged[number] = NULL;
	dirty[number] = 0;
}

/* Takes a disk's medium away for good. */
static void
pull(
	enum test_disk disk)
{
	disks[disk].d_media_revoked = 1;
}

/*
 * Plays init's loop: a sync, and the system action until the kernel takes
 * it.  Reports the try that was taken, or one more than are made.
 */
static unsigned
shut_down(void)
{
	unsigned tries;
	int error;

	/* Tries as often as init would within its quick retries and beyond. */
	for (tries = 1; tries <= TEST_TRIES; tries++) {
		(void)mount_sync_all();
		error = system_shutdown_prepare();
		if (error == 0)
			break;
	}

	/* Reports how many it took. */
	printf("the shutdown took %u of %u tries\n", tries, TEST_TRIES);
	return tries;
}

/* Finds which of the disks a mount is on. */
static unsigned
disk_number(
	const struct mount *mountp)
{
	CHECK(mountp->m_disk >= disks && mountp->m_disk < disks + TEST_DISKS);
	return (unsigned)(mountp->m_disk - disks);
}

/* Gives a mount the root inode of its disk's volume. */
static int
volume_mount(
	struct mount *mountp)
{
	unsigned number;

	number = disk_number(mountp);
	mountp->m_root = &roots[number];
	inode_ref(mountp->m_root);
	mountp->m_root->i_mount = mountp;
	return 0;
}

/* Gives a layered mount its root. */
static int
layered_mount(
	struct mount *mountp)
{
	mountp->m_root = &layered_root;
	inode_ref(mountp->m_root);
	mountp->m_root->i_mount = mountp;
	return 0;
}

/* Writes a layered volume out to the disk below it. */
static int
layered_sync(
	struct mount *mountp)
{
	int error;

	(void)mountp;
	error = disk_media_status(layered_disk);
	if (error == 0)
		error = sync_error[layered_disk - disks];
	return error;
}

/* Names the disk below a layered volume. */
static struct disk *
layered_storage(
	struct mount *mountp)
{
	(void)mountp;
	return layered_disk;
}

/* Writes a volume out, or says why it could not be. */
static int
volume_sync(
	struct mount *mountp)
{
	unsigned number;
	int error;

	/* A flush meets the medium first. */
	number = disk_number(mountp);
	if (pull_in_sync == (int)number)
		disks[number].d_media_revoked = 1;
	if (silent_disk == (int)number)
		return 0;
	error = disk_media_status(mountp->m_disk);
	if (error == 0)
		error = sync_error[number];
	if (error == 0)
		synced[number]++;
	return error;
}

/* Lets a forced unmount go on only when the medium is gone. */
static int
volume_lost(
	struct mount *mountp)
{
	return disk_media_status(mountp->m_disk) != 0 ? 0 : EINVAL;
}

/* The point of a forced unmount from which nothing is refused. */
static void
volume_drop(
	struct mount *mountp)
{
	CHECK(volume_lost(mountp) == 0);
}

/* Says that the volume's pages may be delayed. */
static int
volume_writeback(
	struct file *file,
	off_t offset,
	size_t length)
{
	(void)file;
	(void)offset;
	(void)length;
	return 0;
}

/* Asks for the background writer when the scenario wants it. */
static int
volume_wants_writer(
	struct mount *mountp)
{
	(void)mountp;
	return with_writer;
}

/* The page cache: written pages stay while the medium is gone. */
int
vm_object_sync_mount_buffer(
	struct mount *mountp,
	void *scratch,
	size_t capacity)
{
	unsigned number;
	int error;

	(void)scratch;
	(void)capacity;

	/* A volume without a disk has no pages of its own. */
	if (mountp->m_disk == NULL)
		return 0;
	number = disk_number(mountp);
	if (!dirty[number] || write_lies)
		return 0;

	/* A write that a scenario makes fail keeps the page. */
	if (write_failures != 0) {
		write_failures--;
		return EIO;
	}
	error = disk_media_status(mountp->m_disk);
	if (error != 0)
		return error;
	settle(number);
	return 0;
}

int
vm_object_writeback_mount(
	struct mount *mountp,
	void *scratch,
	size_t capacity)
{
	return vm_object_sync_mount_buffer(mountp, scratch, capacity);
}

int
vm_object_discard_mount_refs(
	struct mount *mountp,
	struct inode *inode,
	unsigned *references)
{
	(void)mountp;
	(void)inode;
	*references = 0;
	return 0;
}

int
vm_object_discard_mount(
	struct mount *mountp,
	uint64_t *bytes)
{
	*bytes = dirty[disk_number(mountp)] ? KERN_PAGE_SIZE : 0;
	settle(disk_number(mountp));
	return 0;
}

/* The inode cache: a file open on the volume keeps it. */
int
inode_cache_mount_revoked_check(
	struct mount *mountp)
{
	(void)mountp;
	return open_files != 0 ? EBUSY : 0;
}

/* The disks' references and lookups. */
struct disk *
disk_find(
	const char *name)
{
	unsigned index;

	for (index = 0; index < TEST_DISKS; index++) {
		if (kern_strcmp(disks[index].d_name, name) == 0) {
			disk_ref(&disks[index]);
			return &disks[index];
		}
	}
	return NULL;
}

int
disk_cache_acquire(
	struct disk *disk,
	struct disk **token)
{
	int error;

	error = disk_media_status(disk);
	if (error != 0)
		return error;
	disk_ref(disk);
	*token = disk;
	return 0;
}

struct disk *
disk_cache_leaf(
	struct disk *token)
{
	while (token->d_parent != NULL)
		token = token->d_parent;
	return token;
}

int
disk_resolve_range(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	struct disk **leaf,
	uint64_t *mapped)
{
	(void)count;
	*leaf = disk_cache_leaf(disk);
	*mapped = block;
	return 0;
}

struct disk *
disk_at(
	unsigned index)
{
	if (index >= TEST_DISKS)
		return NULL;
	disk_ref(&disks[index]);
	return &disks[index];
}

unsigned
disk_snapshot(
	struct disk **out,
	unsigned capacity)
{
	unsigned index;
	unsigned count;

	if (out == NULL || capacity == 0U)
		return 0U;
	count = 0U;
	for (index = 0; index < TEST_DISKS && count < capacity; index++) {
		disk_ref(&disks[index]);
		out[count++] = &disks[index];
	}
	return count;
}

/* Memory for the writer's scratch. */
int
hal_pmem_alloc(
	size_t size,
	size_t align,
	hal_physaddr_t *paddr)
{
	(void)align;
	*paddr = (hal_physaddr_t)(uintptr_t)calloc(1, size);
	return *paddr != 0 ? HAL_OK : -1;
}

int
hal_pmem_free(
	hal_physaddr_t *paddr,
	size_t size)
{
	(void)size;
	free((void *)(uintptr_t)*paddr);
	return HAL_OK;
}

void
hal_fatal(
	const char *file,
	int line,
	const char *text)
{
	/* The stop one scenario waits for is its success. */
	if (fatal_expected && kern_strcmp(text, "writeback disposal retained dirty owners") == 0) {
		printf("kept-dirty: PASS\n");
		fflush(NULL);
		_Exit(0);
	}
	printf("FAIL: hal_fatal %s:%d: %s\n", file, line, text);
	fflush(NULL);
	abort();
	for (;;)
		;
}

void
kern_logf(
	const char *format,
	...)
{
	__builtin_va_list arguments;

	/* A lost medium is what some scenarios wait to read in the log. */
	if (strstr(format, "is gone") != NULL)
		gone_logged++;

	__builtin_va_start(arguments, format);
	(void)vprintf(format, arguments);
	__builtin_va_end(arguments);
}

int
fs_getcwd(
	const struct cwdinfo *context,
	char *buffer,
	size_t size)
{
	(void)context;
	(void)size;
	kern_strcpy(buffer, "/");
	return 0;
}

int
inode_lookup(
	struct inode *directory,
	const struct componentname *component,
	struct inode **result)
{
	(void)directory;
	(void)component;
	*result = NULL;
	return ENOENT;
}

/* The background writer's thread, and a shutdown's, are made and never run. */
int
kthread_create(
	void (*entry)(void *),
	void *argument,
	int priority,
	struct thread **result)
{
	static struct thread writer;

	(void)entry;
	(void)argument;
	(void)priority;
	*result = &writer;
	return 0;
}

void
cache_memory_get_stats(
	struct cache_memory_stats *stats)
{
	kern_memset(stats, 0, sizeof(*stats));
	stats->target_bytes = 256U * 1024U * 1024U;
}

/* The small services of the kernel, which do nothing here. */
void disk_ref(struct disk *disk) { if (disk != NULL) refcount_get(&disk->d_refs); }
void disk_release(struct disk *disk) { if (disk != NULL) (void)refcount_put_not_last(&disk->d_refs); }
void disk_cache_release(struct disk *token) { disk_release(token); }
int disk_open(struct disk *disk) { disk->d_open_count++; return 0; }
unsigned disk_flush_lost(struct disk *disk) { (void)disk; return 0; }
void disk_close(struct disk *disk) { CHECK(disk->d_open_count != 0); disk->d_open_count--; }
int buf_sync(struct disk *disk) { (void)disk; return 0; }
int bio_flush(struct disk *disk) { return disk_media_status(disk); }
int loop_backing_disk_ref(struct disk *disk, struct disk **backing) { (void)disk; (void)backing; return EOPNOTSUPP; }
int backing_claim_check_mount(struct disk *disk, unsigned flags) { (void)disk; (void)flags; return 0; }
int backing_mutation_begin_disk(struct disk *disk, uint64_t block, uint64_t count, const struct backing_claim *claim, struct backing_mutation_guard *guard) { (void)disk; (void)block; (void)count; (void)claim; (void)guard; return 0; }
void backing_mutation_end(struct backing_mutation_guard *guard) { (void)guard; }
int readahead_boundary_begin(struct readahead_boundary *boundary, struct mount *mountp) { (void)boundary; (void)mountp; return 0; }
void readahead_boundary_end(struct readahead_boundary *boundary) { (void)boundary; }
int cache_memory_reserve(enum cache_memory_kind kind, size_t bytes, int optional) { (void)kind; (void)bytes; (void)optional; return 0; }
void cache_memory_commit(enum cache_memory_kind kind, size_t bytes) { (void)kind; (void)bytes; }
void cache_memory_release(enum cache_memory_kind kind, size_t bytes) { (void)kind; (void)bytes; }
void inode_ref(struct inode *inode) { refcount_get(&inode->i_refs); }
void inode_release(struct inode *inode) { (void)refcount_put_not_last(&inode->i_refs); }
void inode_dir_changed(struct inode *inode) { (void)inode; }
void inode_cache_reset(void) { }
void inode_cache_purge_mount(struct mount *mountp) { (void)mountp; }
void inode_cache_retire_namespace(struct mount *mountp) { (void)mountp; }
unsigned inode_cache_discard_mount_dirty(struct mount *mountp) { (void)mountp; return 0; }
void namecache_reset(void) { }
void namecache_purge_mount(struct mount *mountp) { (void)mountp; }
char *kern_path_buffer_get(void) { return path_buffer; }
void kern_path_buffer_put(char *buffer) { (void)buffer; }
uint64_t clock_ticks(void) { return 1; }
uint64_t kern_ms_to_ticks(uint64_t milliseconds) { return milliseconds; }
uint64_t kern_ticks_to_ms(uint64_t ticks) { return ticks; }
struct thread *thread_current(void) { return NULL; }
void thread_start(struct thread *thread) { (void)thread; }
void kern_thread_start_detached(struct thread *thread) { (void)thread; }
void kern_thread_sleep_until(uint64_t deadline) { (void)deadline; CHECK(!"a thread slept"); }
void kern_text_reveal(void) { CHECK(!"the screen was taken back"); }
void sched_yield(void) { }
void spin_init(struct spinlock *lock, enum lock_rank rank, const char *name) { (void)lock; (void)rank; (void)name; }
unsigned long spin_lock_irqsave(struct spinlock *lock) { (void)lock; return 0; }
void spin_unlock_irqrestore(struct spinlock *lock, unsigned long enabled) { (void)lock; (void)enabled; }
int mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name) { (void)mutex; (void)rank; (void)name; return 0; }
int mutex_owned(struct mutex *mutex) { (void)mutex; return 0; }
void mutex_lock(struct mutex *mutex) { (void)mutex; }
int mutex_trylock(struct mutex *mutex) { (void)mutex; return 1; }
void mutex_unlock(struct mutex *mutex) { (void)mutex; }
void waitq_init(struct wait_queue *queue, const char *name) { (void)queue; (void)name; }
uint64_t waitq_sequence(const struct wait_queue *queue) { (void)queue; return 0; }
void waitq_wake_all(struct wait_queue *queue) { (void)queue; }
bool hal_irq_disable(void) { return false; }
void hal_irq_enable(void) { }
void *hal_pmem_to_kernel(hal_physaddr_t paddr) { return (void *)(uintptr_t)paddr; }
size_t hal_space_get_page_size(int level) { (void)level; return KERN_PAGE_SIZE; }
int vm_phys_kernel_take(size_t pages) { (void)pages; return 0; }
void vm_phys_kernel_settle(size_t pages) { (void)pages; }
void vm_phys_kernel_cancel(size_t pages) { (void)pages; }
void vm_phys_kernel_freed(size_t pages) { (void)pages; }
int inode_cache_mount_busy(struct mount *mountp) { (void)mountp; return 0; }

/* Nothing here waits: a sleep would never end. */
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)queue;
	(void)lock;
	(void)observed;
	(void)deadline;
	(void)flags;
	CHECK(!"a wait with nobody to end it");
	return EIO;
}
