/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of kern_boot_source_context_mount() in src/kern/boot.c: which
 * boot slots stop the boot when they cannot be mounted, and which are left
 * empty.
 *
 * A slot is left empty only when its partition is absent and neither
 * overlay-root=, overlay-data= nor a swapN= takes a file from it.  A slot
 * that is used, a selector that is malformed or matches two disks, a disk
 * that cannot be read, a named partition that is not a FAT, and one
 * partition in two slots stop the boot, and leave nothing mounted and no
 * disk referenced.  A slot that was left empty behaves like one that was
 * never named in every later step.
 *
 * src/kern/boot.c and src/kern/panic.c are linked as they are built; the
 * disks, their identities and the private mounts are the fixtures below.
 * The expected results are worked out by hand from the rule above.
 *
 * tests/boot-source-mount-host-test.sh builds and runs this test and then
 * the mutation check.  The last line is "PASS" or "FAIL".
 */

#include <kern/block-identity.h>
#include <kern/boot.h>
#include <kern/disk.h>
#include <kern/fat.h>
#include <kern/klog.h>
#include <kern/mount.h>
#include <kern/namei.h>

#include <uapi/errno.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* The disks of the machine, in the order of fixtures[]. */
enum fixture_index {
	FIXTURE_ESP,
	FIXTURE_SECOND,
	FIXTURE_ROOT,
	FIXTURE_BLANK,
	FIXTURE_WHOLE,
	FIXTURE_FAT12,
	FIXTURE_SWAP,
	FIXTURE_COUNT
};

/*
 * One disk of the machine and what its contents are.
 *
 * The table lives for the whole run; a case changes only the global error
 * switches below.
 */
struct fixture {
	const char *selector;
	const char *type;
	unsigned flags;
	int probe_error;
	enum bootfat_type fat_type;
};

/* The machine's disks: two FATs, a UFS root, a blank partition, a whole disk, a FAT12 and a swap area. */
static const struct fixture fixtures[FIXTURE_COUNT] = {
	{ "UUID=1111-1111", "vfat", DISK_PARTITION, 0, KERN_FAT32 },
	{ "UUID=2222-2222", "vfat", DISK_PARTITION, 0, KERN_FAT16 },
	{ "PARTLABEL=zedBSD-root", "ufs", DISK_PARTITION, EIO, KERN_FAT32 },
	{ "PARTLABEL=blank", NULL, DISK_PARTITION, EIO, KERN_FAT32 },
	{ "/dev/ram0", "vfat", 0, 0, KERN_FAT32 },
	{ "UUID=1212-1212", "vfat", DISK_PARTITION, 0, KERN_FAT12 },
	{ "PARTLABEL=swap", "swap", DISK_PARTITION, EIO, KERN_FAT32 },
};

/* The disk records behind fixtures[], set up by main(). */
static struct disk disks[FIXTURE_COUNT];

/* The mounts handed out, one for each slot, and how many are in use. */
static struct mount mounts[KERN_BOOT_SOURCE_SLOT_COUNT];
static unsigned mount_calls;
static int mounted;

/* How many disk references boot.c holds. */
static int references;

/* When not 0, what every resolution and every identity reports. */
static int resolve_error;
static int identity_error;

/* The kernel's log since the start of the case. */
static char log_text[4096];

/* How many checks failed and how many ran. */
static int failures;
static int checks;

static void expect(int condition, const char *name, const char *what);
static int run(const char *name, const char *line, struct disk *origin, const char *origin_selector, struct kern_boot_source_context *context);
static void expect_empty(const char *name, const char *line, struct disk *origin, const char *origin_selector, const char *message);
static void expect_stop(const char *name, const char *line, struct disk *origin, const char *origin_selector, unsigned slot, enum kern_boot_source_failure_stage stage, int error);
static void test_absent(void);
static void test_used(void);
static void test_other_failures(void);
static void test_unnamed(void);
static void test_mounted(void);
static void test_later_steps(void);

int
main(void)
{
	unsigned index;

	/* Gives each disk its flags and a device number of its own. */
	for (index = 0; index < FIXTURE_COUNT; index++) {
		disks[index].d_flags = fixtures[index].flags;
		disks[index].d_dev = index + 1U;
	}

	/* Runs the cases. */
	test_absent();
	test_used();
	test_other_failures();
	test_unnamed();
	test_mounted();
	test_later_steps();

	/* Reports the result. */
	printf("%d checks, %d failed\n", checks, failures);
	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}

/* A selector that matches nothing leaves an unused slot empty, whichever slot it is. */
static void
test_absent(void)
{
	expect_empty("A1 the loader's FAT has no driver",
	    "boot0=UUID=4D50-3146 rootpart=PARTLABEL=zedBSD-root cpus=1", &disks[FIXTURE_ROOT], NULL,
	    "boot0 (UUID=4D50-3146): no disk has it; /boot/boot0 is not mounted");
	expect_empty("A2 a raw swap does not use a slot",
	    "boot0=UUID=4D50-3146 rootpart=PARTLABEL=zedBSD-root swap0=/dev/sda3", NULL, NULL,
	    "boot0 (UUID=4D50-3146): no disk has it; /boot/boot0 is not mounted");
	expect_empty("A3 the loader's selector",
	    "rootpart=PARTLABEL=zedBSD-root", NULL, "UUID=4D50-3146",
	    "boot0 (UUID=4D50-3146): no disk has it; /boot/boot0 is not mounted");
	expect_empty("A4 slots 1 to 3 as well",
	    "boot0=UUID=9 boot1=UUID=9 boot3=UUID=9 rootpart=PARTLABEL=zedBSD-root", NULL, NULL,
	    "boot3 (UUID=9): no disk has it; /boot/boot3 is not mounted");
}

/* A slot whose file a parameter takes stops the boot when it is absent. */
static void
test_used(void)
{
	expect_stop("U1 overlay root", "boot0=UUID=9 boot1=UUID=1111-1111 overlay-root=boot0:rootfs.img overlay-data=boot1:data.img",
	    NULL, NULL, 0, KERN_BOOT_SOURCE_FAILURE_RESOLVE, ENOENT);
	expect_stop("U2 overlay data", "boot0=UUID=1111-1111 boot1=UUID=9 overlay-root=boot0:rootfs.img overlay-data=boot1:data.img",
	    NULL, NULL, 1, KERN_BOOT_SOURCE_FAILURE_RESOLVE, ENOENT);
	expect_stop("U3 the first swap file", "boot0=UUID=9 rootpart=PARTLABEL=zedBSD-root swap0=boot0:swapfile",
	    NULL, NULL, 0, KERN_BOOT_SOURCE_FAILURE_RESOLVE, ENOENT);
	expect_stop("U4 the last swap file", "boot0=UUID=1111-1111 boot3=UUID=9 rootpart=PARTLABEL=zedBSD-root swap3=boot3:/swapfile",
	    NULL, NULL, 3, KERN_BOOT_SOURCE_FAILURE_RESOLVE, ENOENT);
	expect_stop("U9 the third swap file", "boot0=UUID=1111-1111 boot2=UUID=9 rootpart=PARTLABEL=zedBSD-root swap2=boot2:swapfile",
	    NULL, NULL, 2, KERN_BOOT_SOURCE_FAILURE_RESOLVE, ENOENT);
	expect_stop("U5 no origin", "overlay-root=boot0:rootfs.img overlay-data=boot0:data.img",
	    NULL, NULL, 0, KERN_BOOT_SOURCE_FAILURE_RESOLVE, ENXIO);
	expect_stop("U6 an origin that is not FAT", "rootpart=PARTLABEL=zedBSD-root swap0=boot0:swapfile",
	    &disks[FIXTURE_ROOT], NULL, 0, KERN_BOOT_SOURCE_FAILURE_FILESYSTEM, EIO);
	expect_stop("U7 the loader's selector", "rootpart=PARTLABEL=zedBSD-root swap1=boot0:swapfile",
	    NULL, "UUID=9", 0, KERN_BOOT_SOURCE_FAILURE_RESOLVE, ENOENT);

	/* The absence of an unused slot does not hide a used one after it. */
	expect_stop("U8 unused, then used", "boot0=UUID=9 boot1=UUID=8 rootpart=PARTLABEL=zedBSD-root swap0=boot1:swapfile",
	    NULL, NULL, 1, KERN_BOOT_SOURCE_FAILURE_RESOLVE, ENOENT);
}

/* Any failure but absence stops the boot, used or not. */
static void
test_other_failures(void)
{
	expect_stop("F1 a malformed selector", "boot0=UUID= rootpart=PARTLABEL=zedBSD-root",
	    NULL, NULL, 0, KERN_BOOT_SOURCE_FAILURE_SELECTOR, EINVAL);
	expect_stop("F2 a whole disk", "boot0=/dev/ram0 rootpart=PARTLABEL=zedBSD-root",
	    NULL, NULL, 0, KERN_BOOT_SOURCE_FAILURE_PARTITION, EINVAL);
	expect_stop("F3 a named partition that is not FAT", "boot0=PARTLABEL=zedBSD-root rootpart=PARTLABEL=zedBSD-root",
	    NULL, NULL, 0, KERN_BOOT_SOURCE_FAILURE_FILESYSTEM, EIO);
	expect_stop("F4 a FAT12", "boot0=UUID=1212-1212 rootpart=PARTLABEL=zedBSD-root",
	    NULL, NULL, 0, KERN_BOOT_SOURCE_FAILURE_FILESYSTEM, EOPNOTSUPP);
	expect_stop("F5 one partition twice", "boot0=UUID=1111-1111 boot2=UUID=1111-1111 rootpart=PARTLABEL=zedBSD-root",
	    NULL, NULL, 2, KERN_BOOT_SOURCE_FAILURE_DUPLICATE, EEXIST);

	/* Two matches and a disk that could not be read are not absence. */
	resolve_error = EEXIST;
	expect_stop("F6 an ambiguous selector", "boot0=UUID=1111-1111 rootpart=PARTLABEL=zedBSD-root",
	    NULL, NULL, 0, KERN_BOOT_SOURCE_FAILURE_RESOLVE, EEXIST);
	resolve_error = EIO;
	expect_stop("F7 a disk that cannot be read", "boot0=UUID=1111-1111 rootpart=PARTLABEL=zedBSD-root",
	    NULL, NULL, 0, KERN_BOOT_SOURCE_FAILURE_RESOLVE, EIO);
	resolve_error = ENXIO;
	expect_stop("F8 a disk that went away", "boot0=UUID=1111-1111 rootpart=PARTLABEL=zedBSD-root",
	    NULL, NULL, 0, KERN_BOOT_SOURCE_FAILURE_RESOLVE, ENXIO);
	resolve_error = EINVAL;
	expect_stop("F9 a disk whose contents are damaged", "boot0=UUID=1111-1111 rootpart=PARTLABEL=zedBSD-root",
	    NULL, NULL, 0, KERN_BOOT_SOURCE_FAILURE_RESOLVE, EINVAL);
	resolve_error = 0;
}

/* Without boot0= and a loader's selector, slot 0 is the loader's partition, if that is a FAT. */
static void
test_unnamed(void)
{
	expect_empty("N1 no origin", "rootpart=PARTLABEL=zedBSD-root", NULL, NULL,
	    "boot0: the loader's partition is not known; /boot/boot0 is not mounted");
	expect_empty("N2 a ramdisk's root", "rootpart=PARTLABEL=zedBSD-root cpus=1", &disks[FIXTURE_ROOT], NULL,
	    "boot0: the loader's partition holds ufs, not a FAT; /boot/boot0 is not mounted");
	expect_empty("N5 a swap area", "rootpart=PARTLABEL=zedBSD-root", &disks[FIXTURE_SWAP], NULL,
	    "boot0: the loader's partition holds swap, not a FAT; /boot/boot0 is not mounted");

	/* Contents that are not known to be another file system may be a damaged FAT. */
	expect_stop("N3 an origin of unknown contents", "rootpart=PARTLABEL=zedBSD-root", &disks[FIXTURE_BLANK], NULL,
	    0, KERN_BOOT_SOURCE_FAILURE_FILESYSTEM, EIO);
	identity_error = EIO;
	expect_stop("N4 an origin that cannot be read", "rootpart=PARTLABEL=zedBSD-root", &disks[FIXTURE_ROOT], NULL,
	    0, KERN_BOOT_SOURCE_FAILURE_FILESYSTEM, EIO);
	identity_error = 0;
}

/* What is there is mounted, used or not, and the log says nothing. */
static void
test_mounted(void)
{
	static struct kern_boot_source_context context;
	int error;

	/* The ordinary machine: the loader names the FAT and nothing uses it. */
	error = run("O1", "boot0=UUID=1111-1111 rootpart=PARTLABEL=zedBSD-root", NULL, NULL, &context);
	expect(error == 0, "O1", "succeeds");
	expect(context.slot[0].configured == 1U, "O1", "boot0 is mounted");
	expect(context.slot[0].disk == &disks[FIXTURE_ESP], "O1", "boot0 is the named FAT");
	expect(log_text[0] == '\0', "O1", "the log is silent");
	expect(references == 0 && mounted == 1, "O1", "one mount, no reference left");

	/* The unnamed slot 0 is the loader's FAT, by selector first and by disk otherwise. */
	error = run("O2", "rootpart=PARTLABEL=zedBSD-root", &disks[FIXTURE_ESP], NULL, &context);
	expect(error == 0 && context.slot[0].disk == &disks[FIXTURE_ESP], "O2", "the origin disk");
	expect(log_text[0] == '\0', "O2", "the log is silent");
	error = run("O3", "rootpart=PARTLABEL=zedBSD-root", &disks[FIXTURE_ESP], "UUID=2222-2222", &context);
	expect(error == 0 && context.slot[0].disk == &disks[FIXTURE_SECOND], "O3", "the origin selector");

	/* An identity that cannot be read leaves an origin that probes as a FAT mounted. */
	identity_error = EIO;
	error = run("O4", "rootpart=PARTLABEL=zedBSD-root", &disks[FIXTURE_ESP], NULL, &context);
	identity_error = 0;
	expect(error == 0 && context.slot[0].configured == 1U, "O4", "the origin disk is mounted");
}

/* An empty slot between two mounted ones passes through retaining, publishing and lookups. */
static void
test_later_steps(void)
{
	static struct kern_boot_source_context context;
	struct path path;
	unsigned slot;
	int error;

	/* Mounts boot0 and boot2 around the absent boot1. */
	error = run("L1", "boot0=UUID=1111-1111 boot1=UUID=9 boot2=UUID=2222-2222 rootpart=PARTLABEL=zedBSD-root", NULL, NULL, &context);
	expect(error == 0, "L1", "succeeds");
	expect(context.slot[0].configured == 1U && context.slot[2].configured == 1U, "L1", "the others are mounted");
	expect(context.slot[1].configured == 0U && context.slot[1].mount == NULL && context.slot[1].disk == NULL, "L1", "boot1 is empty");
	expect(context.failure_stage == KERN_BOOT_SOURCE_FAILURE_NONE, "L1", "no failure is recorded");
	expect(strstr(log_text, "boot1 (UUID=9)") != NULL, "L1", "the log names boot1");

	/* The steps the VFS takes next. */
	error = kern_boot_source_lookup(&context, "boot1:swapfile", &slot, &path);
	expect(error == ENOENT, "L1", "a lookup in boot1 gives ENOENT");
	error = kern_boot_source_retain_slot(&context, 1U);
	expect(error == ENOENT, "L1", "boot1 cannot be retained");
	error = kern_boot_source_retain_configured(&context);
	expect(error == 0 && context.slot[1].retained == 0U, "L1", "the mounted slots are retained");
	error = kern_boot_source_release_unused(&context);
	expect(error == 0 && mounted == 2, "L1", "nothing retained is released");
	error = kern_boot_source_publish_runtime(&context);
	expect(error == 0, "L1", "the context is published");
	error = kern_boot_source_runtime_lookup(&context, "boot1:swapfile", &path);
	expect(error == ENOENT, "L1", "a runtime lookup in boot1 gives ENOENT");

	/* A used slot does not make an absent one after it used. */
	error = run("L3", "boot0=UUID=1111-1111 boot1=UUID=9 rootpart=PARTLABEL=zedBSD-root swap0=boot0:swapfile", NULL, NULL, &context);
	expect(error == 0 && mounted == 1, "L3", "the used slot is mounted and the boot goes on");
	expect(strstr(log_text, "boot1 (UUID=9)") != NULL, "L3", "the log names boot1");

	/* The same with no slot mounted at all, and the undo of such a context. */
	error = run("L2", "boot0=UUID=9 rootpart=PARTLABEL=zedBSD-root", NULL, NULL, &context);
	expect(error == 0, "L2", "succeeds");
	error = kern_boot_source_retain_configured(&context);
	expect(error == 0, "L2", "retaining nothing succeeds");
	error = kern_boot_source_context_destroy(&context);
	expect(error == 0 && mounted == 0, "L2", "undoing nothing succeeds");
}

/* Counts one check and reports it when it fails. */
static void
expect(
	int condition,
	const char *name,
	const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s: %s\n", name, what);
	}
}

/* Parses a line and mounts its slots in a fresh context, with the counts and the log cleared. */
static int
run(
	const char *name,
	const char *line,
	struct disk *origin,
	const char *origin_selector,
	struct kern_boot_source_context *context)
{
	static struct kern_boot_parameters parameters;
	int error;

	/* Starts the machine again. */
	mount_calls = 0;
	mounted = 0;
	references = 0;
	log_text[0] = '\0';

	/* Mounts the slots of the line. */
	error = kern_boot_parameters_parse(&parameters, line, strlen(line) + 1U);
	expect(error == 0, name, "the line parses");
	kern_boot_source_context_init(context);
	error = kern_boot_source_context_mount(context, &parameters, origin, origin_selector);
	return error;
}

/* Expects a boot that goes on with no slot mounted and says why. */
static void
expect_empty(
	const char *name,
	const char *line,
	struct disk *origin,
	const char *origin_selector,
	const char *message)
{
	static struct kern_boot_source_context context;
	int error;

	error = run(name, line, origin, origin_selector, &context);
	expect(error == 0, name, "the boot goes on");
	expect(mounted == 0, name, "nothing is mounted");
	expect(references == 0, name, "no disk reference is left");
	expect(context.failure_stage == KERN_BOOT_SOURCE_FAILURE_NONE, name, "no failure is recorded");
	expect(strstr(log_text, message) != NULL, name, "the log says which slot is empty");
}

/* Expects a boot that stops at one slot and stage, with everything undone. */
static void
expect_stop(
	const char *name,
	const char *line,
	struct disk *origin,
	const char *origin_selector,
	unsigned slot,
	enum kern_boot_source_failure_stage stage,
	int error)
{
	static struct kern_boot_source_context context;
	int result;

	result = run(name, line, origin, origin_selector, &context);
	expect(result == error, name, "the error");
	expect(context.failure_slot == slot, name, "the slot");
	expect(context.failure_stage == stage, name, "the stage");
	expect(mounted == 0, name, "nothing is left mounted");
	expect(references == 0, name, "no disk reference is left");
}

/* The kernel's functions that boot.c calls, on the fixtures. */

int
block_identity_resolve(
	const char *selector,
	struct disk **result)
{
	unsigned index;

	*result = NULL;
	if (resolve_error != 0)
		return resolve_error;

	/* Finds the disk with the selector, which the caller then holds. */
	for (index = 0; index < FIXTURE_COUNT; index++) {
		if (strcmp(fixtures[index].selector, selector) == 0) {
			references++;
			*result = &disks[index];
			return 0;
		}
	}

	return ENOENT;
}

int
block_identity_get(
	struct disk *disk,
	struct block_identity *identity)
{
	const struct fixture *fixture;

	if (identity_error != 0)
		return identity_error;

	/* Every partition has a label of its table; only some have known contents. */
	fixture = &fixtures[disk - disks];
	memset(identity, 0, sizeof(*identity));
	identity->flags = KERN_BLKID_PARTLABEL;
	if (fixture->type != NULL) {
		identity->flags |= KERN_BLKID_TYPE;
		snprintf(identity->type, sizeof(identity->type), "%s", fixture->type);
	}

	return 0;
}

void
disk_ref(
	struct disk *disk)
{
	(void)disk;
	references++;
}

void
disk_release(
	struct disk *disk)
{
	if (disk != NULL)
		references--;
}

int
fat_probe_type(
	struct disk *disk,
	enum bootfat_type *type)
{
	*type = fixtures[disk - disks].fat_type;
	return fixtures[disk - disks].probe_error;
}

int
mount_private(
	const char *type_name,
	struct disk *disk,
	int flags,
	void *data,
	struct mount **result)
{
	(void)type_name;
	(void)flags;
	(void)data;
	*result = &mounts[mount_calls++];
	(*result)->m_disk = disk;
	mounted++;
	return 0;
}

int
unmount_private(
	struct mount *mountp)
{
	(void)mountp;
	mounted--;
	return 0;
}

int
mount_private_lookup(
	struct mount *mountp,
	const char *relative,
	struct path *result)
{
	(void)mountp;
	(void)relative;
	(void)result;
	return 0;
}

void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;
	size_t length;

	length = strlen(log_text);
	va_start(arguments, format);
	vsnprintf(log_text + length, sizeof(log_text) - length, format, arguments);
	va_end(arguments);
}

void
path_init(
	struct path *path)
{
	memset(path, 0, sizeof(*path));
}

/* The rest serves a slot that became the root, which no case makes. */

void
path_set(
	struct path *path,
	struct mount *mountp,
	struct inode *inode)
{
	(void)path;
	(void)mountp;
	(void)inode;
}

void
path_release(
	struct path *path)
{
	(void)path;
}

int
cwdinfo_init(
	struct cwdinfo *context,
	const struct path *root)
{
	(void)context;
	(void)root;
	return EINVAL;
}

void
cwdinfo_destroy(
	struct cwdinfo *context)
{
	(void)context;
}

int
namei_path_at(
	struct cwdinfo *context,
	const char *name,
	struct path *result)
{
	(void)context;
	(void)name;
	(void)result;
	return EINVAL;
}
