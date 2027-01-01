/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the SD slot watcher on the host against fake slots, disks and a fake
 * clock of one tick per millisecond, calling mmc_slot_step() directly.
 *
 * It checks that only the card's own answer revokes a disk, that a disk in
 * use waits, that a new card is a new disk, that the empty slot is tried at
 * its interval without filling the log, that a slot registered empty gets a
 * disk for a card put in later, that the partition table of a new disk is
 * read once, and that the watcher's thread sleeps until each look.
 *
 * The build copies the watcher with its include lines removed, and this file
 * includes that copy after the header and the kernel types and functions it
 * uses.
 */

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <drivers/mmc/mmc-slot.h>
#include <kern/klog.h>

/* The priority the watcher's thread is made with. */
#define SCHED_PRIORITY_DEFAULT 8

/* The most disks one test publishes. */
#define DISK_MAX 64U

/* A disk as the watcher sees it, with what the test keeps about it. */
struct disk {
	char d_name[16];
	int revoked;
	int destroyed;
	int has_partition;
};

/* A published partition. */
struct partition {
	struct disk *p_parent;
};

/* The thread the watcher makes; the test runs its entry itself. */
struct thread {
	int started;
};

/* One fake slot: what its unit answers, and what was asked of it. */
struct fake_unit {
	int check_result;
	int attach_result;
	int line;
	int line_error;
	unsigned checks;
	unsigned attaches;
};

static struct fake_unit units[MMC_SLOT_MAX + 1U];
static struct disk disks[DISK_MAX];
static unsigned disk_count;
static struct partition partition_record;
static struct thread worker;
static void (*worker_entry)(void *);
static jmp_buf worker_left;
static uint64_t worker_deadlines[4];
static unsigned worker_sleeps;
static uint64_t now_ticks;
static int root_mounted;
static int mounted_busy;
static int held_open;
static int thread_fails;
static int threads_made;
static int open_result;
static int reload_result;
static unsigned reloads;
static unsigned retires;
static unsigned destroys;
static unsigned gone_posts;
static unsigned log_lines;
static int failures;

/* Counts a line of the log. */
void
kern_logf(
	const char *format,
	...)
{
	(void)format;
	log_lines++;
}

void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	/* A card's going and coming are diagnostics, counted with the rest. */
	(void)log_class;
	(void)format;
	log_lines++;
}

/* The fake clock, one tick per millisecond. */
static uint64_t
clock_ticks(
	void)
{
	return now_ticks;
}

static uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

static int
kern_root_mounted(
	void)
{
	return root_mounted;
}

static unsigned
atomic_raw_load_acquire(
	const unsigned *value)
{
	return *value;
}

static void
atomic_raw_store_release(
	unsigned *value,
	unsigned next)
{
	*value = next;
}

static int
disk_media_status(
	const struct disk *disk)
{
	return disk->revoked ? ENXIO : 0;
}

static void
disk_media_gone(
	struct disk *disk)
{
	disk->revoked = 1;
	gone_posts++;
}

static int
disk_open(
	struct disk *disk)
{
	(void)disk;
	return open_result;
}

static void
disk_close(
	struct disk *disk)
{
	(void)disk;
}

static int
disk_destroy(
	struct disk *disk)
{
	if (held_open)
		return EBUSY;
	disk->destroyed = 1;
	destroys++;
	return 0;
}

static const struct partition *
partition_at(
	unsigned index)
{
	if (index != 0U || partition_record.p_parent == NULL)
		return NULL;
	return &partition_record;
}

static int
partition_reload(
	struct disk *disk)
{
	(void)disk;
	reloads++;
	return reload_result;
}

static int
partition_retire_media(
	struct disk *disk)
{
	(void)disk;
	retires++;
	return mounted_busy ? EBUSY : 0;
}

static int
kthread_create(
	void (*entry)(void *),
	void *argument,
	int priority,
	struct thread **result)
{
	(void)argument;
	(void)priority;
	if (thread_fails)
		return ENOMEM;
	threads_made++;
	worker_entry = entry;
	*result = &worker;
	return 0;
}

static void
kern_thread_start_detached(
	struct thread *thread)
{
	thread->started = 1;
}

static void
kern_thread_sleep_until(
	uint64_t deadline)
{
	/* The clock goes on to the deadline, and the endless loop is left after a few sleeps. */
	worker_deadlines[worker_sleeps++] = deadline;
	now_ticks = deadline;
	if (worker_sleeps == 4U)
		longjmp(worker_left, 1);
}

#include "mmc-slot-under-test.c"

/* Records a check. */
static void
check(
	int condition,
	const char *what)
{
	if (condition)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/* A new fake disk named like the card's. */
static struct disk *
new_disk(
	void)
{
	struct disk *disk;

	disk = &disks[disk_count++];
	memset(disk, 0, sizeof(*disk));
	strcpy(disk->d_name, "mmcblk0");
	return disk;
}

static int
unit_check(
	unsigned unit)
{
	units[unit].checks++;
	return units[unit].check_result;
}

static int
unit_attach(
	unsigned unit,
	struct disk **disk)
{
	units[unit].attaches++;
	if (units[unit].attach_result != 0)
		return units[unit].attach_result;
	*disk = new_disk();
	return 0;
}

static int
unit_line(
	void *context,
	int *present)
{
	struct fake_unit *unit = context;

	if (unit->line_error != 0)
		return unit->line_error;
	*present = unit->line;
	return 0;
}

/* Puts everything back as at the start of the system. */
static void
reset(
	void)
{
	memset(mmc_slots, 0, sizeof(mmc_slots));
	mmc_slot_count = 0;
	mmc_slot_worker_started = 0;
	memset(units, 0, sizeof(units));
	disk_count = 0;
	partition_record.p_parent = NULL;
	now_ticks = 1000;
	root_mounted = 1;
	mounted_busy = 0;
	held_open = 0;
	thread_fails = 0;
	threads_made = 0;
	open_result = 0;
	reload_result = 0;
	reloads = 0;
	retires = 0;
	destroys = 0;
	gone_posts = 0;
	log_lines = 0;
}

/* Registers slot 0 with a card, with or without a detect line. */
static struct disk *
register_slot(
	int has_line)
{
	struct mmc_slot_config config;
	struct disk *disk;

	memset(&config, 0, sizeof(config));
	config.unit = 0;
	config.check = unit_check;
	config.attach = unit_attach;
	if (has_line) {
		config.card_present = unit_line;
		config.context = &units[0];
	}
	disk = new_disk();
	check(mmc_slot_register(&config, disk) == 0, "register: a slot is taken");
	return disk;
}

/* Lets some milliseconds pass and looks once. */
static uint64_t
step_after(
	uint64_t milliseconds)
{
	now_ticks += milliseconds;
	return mmc_slot_step();
}

/* A card that answers keeps its disk; the answer is asked every five seconds. */
static void
test_card_stays(
	void)
{
	struct disk *disk;
	unsigned i;
	uint64_t wake;

	reset();
	disk = register_slot(0);
	for (i = 0; i < 20U; i++) {
		wake = step_after(1000);
		check(wake == 5000U, "stays: a slot without a line is due in five seconds");
	}
	check(units[0].checks == 4U, "stays: the card is asked once in five seconds");
	check(!disk->revoked && gone_posts == 0 && retires == 0, "stays: the disk stays");
	check(log_lines == 0, "stays: nothing is logged");
}

/* Another card revokes the disk, which is retired and destroyed, and a new card is a new disk. */
static void
test_card_goes(
	void)
{
	struct disk *disk;
	uint64_t wake;

	reset();
	disk = register_slot(0);
	units[0].check_result = ENXIO;
	wake = step_after(5000);
	check(disk->revoked && gone_posts == 1U, "goes: the card's answer revokes the disk");
	check(disk->destroyed && retires == 1U && destroys == 1U, "goes: the disk is retired and destroyed");
	check(wake == 5000U, "goes: the empty slot is due in five seconds");
	check(log_lines == 1U, "goes: the going is logged once");

	units[0].check_result = 0;
	step_after(0);
	check(units[0].attaches == 1U && disk_count == 2U, "goes: the new card is brought up");
	check(mmc_slots[0].disk == &disks[1], "goes: the card is a new disk");
	check(log_lines == 2U, "goes: the coming is logged once");
	check(reloads == 1U, "goes: the partitions of the new disk are read at once");
	step_after(5000);
	check(reloads == 1U, "goes: and once only");
}

/* A disk in use waits, at five seconds at a time, and nothing is brought up meanwhile. */
static void
test_busy_disk(
	void)
{
	unsigned i;

	reset();
	register_slot(0);
	mounted_busy = 1;
	units[0].check_result = ENXIO;
	check(step_after(5000) == 5000U, "busy: a busy disk is due in five seconds");
	check(retires == 1U && destroys == 0, "busy: the retirement is refused");
	step_after(1000);
	step_after(1000);
	check(retires == 1U, "busy: it is not tried again at once");
	for (i = 0; i < 20U; i++)
		check(step_after(5000) == 5000U, "busy: the root's disk stays due in five seconds");
	check(retires == 21U && destroys == 0 && units[0].attaches == 0, "busy: nothing is brought up");
	check(gone_posts == 1U && log_lines == 1U, "busy: the going is said once");

	mounted_busy = 0;
	step_after(5000);
	check(destroys == 1U, "busy: the released disk is destroyed");
	step_after(0);
	check(units[0].attaches == 1U && mmc_slots[0].disk != NULL, "busy: then the card is brought up");

	/* Once retired, a disk that is held open is only destroyed again. */
	reset();
	register_slot(0);
	held_open = 1;
	units[0].check_result = ENXIO;
	step_after(5000);
	step_after(5000);
	step_after(5000);
	check(retires == 1U && destroys == 0, "held: the media is retired once");
	held_open = 0;
	step_after(5000);
	check(destroys == 1U && retires == 1U, "held: the disk is destroyed when let go");
}

/* Nothing is touched before the root is mounted. */
static void
test_before_root(
	void)
{
	struct disk *disk;
	unsigned i;

	reset();
	disk = register_slot(0);
	root_mounted = 0;
	units[0].check_result = ENXIO;
	for (i = 0; i < 20U; i++)
		check(step_after(5000) == 1000U, "root: the watcher waits a second at a time");
	check(units[0].checks == 0 && !disk->revoked && retires == 0, "root: nothing is asked");
	root_mounted = 1;
	step_after(0);
	check(disk->revoked, "root: the card is asked once the root is mounted");
}

/* A line that read empty at the registration is not believed. */
static void
test_untrusted_line(
	void)
{
	struct disk *disk;
	unsigned i;

	reset();
	disk = register_slot(1);
	for (i = 0; i < 20U; i++)
		check(step_after(1000) == 5000U, "untrusted: the slot is due in five seconds");
	check(units[0].checks == 4U && !disk->revoked, "untrusted: the line is ignored");
}

/* A believed line asks the card at once, and the card decides. */
static void
test_trusted_line(
	void)
{
	struct disk *disk;

	reset();
	units[0].line = 1;
	disk = register_slot(1);
	check(step_after(1000) == 1000U, "trusted: a line is read every second");
	step_after(10000);
	check(units[0].checks == 0, "trusted: a present card is not asked");

	units[0].line = 0;
	check(step_after(1000) == 1000U, "trusted: still due in a second");
	step_after(1000);
	check(units[0].checks == 2U && !disk->revoked && gone_posts == 0,
	      "trusted: an empty reading asks the card, and only its answer revokes");

	units[0].check_result = ENXIO;
	step_after(1000);
	check(disk->revoked && disk->destroyed, "trusted: the card that is gone revokes the disk");
	step_after(10000);
	check(units[0].attaches == 0, "trusted: an empty slot is not tried");
	units[0].line = 1;
	step_after(0);
	check(units[0].attaches == 1U, "trusted: a card put in is brought up at once");
}

/* A believed line that cannot be read is not absent; the card is asked from time to time. */
static void
test_line_error(
	void)
{
	struct disk *disk;

	reset();
	units[0].line = 1;
	disk = register_slot(1);
	units[0].line_error = EIO;
	step_after(1000);
	check(units[0].checks == 0, "line error: not asked at once");
	step_after(5000);
	check(units[0].checks == 1U && !disk->revoked, "line error: asked after five seconds");
}

/* A new card whose line reads empty is not believed. */
static void
test_line_believed_again(
	void)
{
	reset();
	units[0].line = 1;
	register_slot(1);
	units[0].check_result = ENXIO;
	units[0].line = 0;
	step_after(1000);
	units[0].line = 1;
	units[0].check_result = 0;
	step_after(5000);
	check(mmc_slots[0].disk != NULL && mmc_slots[0].detect_trusted, "believed: the line of the new card is believed");

	reset();
	register_slot(1);
	units[0].check_result = ENXIO;
	step_after(5000);
	units[0].check_result = 0;
	step_after(5000);
	check(mmc_slots[0].disk != NULL && !mmc_slots[0].detect_trusted, "believed: a line that reads empty is not");
}

/* An empty slot is tried every five seconds and only the going is logged. */
static void
test_empty_slot(
	void)
{
	unsigned i;

	reset();
	register_slot(0);
	units[0].check_result = ENXIO;
	units[0].attach_result = ENODEV;
	step_after(5000);
	for (i = 0; i < 100U; i++)
		step_after(5000);
	check(units[0].attaches == 100U, "empty: the slot is tried every five seconds");
	check(log_lines == 1U, "empty: only the going is logged");

	for (i = 0; i < 4U; i++)
		step_after(1000);
	check(units[0].attaches == 100U, "empty: nothing is tried within five seconds");
	step_after(1000);
	check(units[0].attaches == 101U, "empty: then it is tried again");
}

/* A slot registered without a disk is tried for a card once the root is mounted. */
static void
test_boot_empty(
	void)
{
	struct mmc_slot_config config;
	unsigned i;

	/* The line reads present, but no card has worked, so it is not believed. */
	reset();
	units[0].line = 1;
	units[0].attach_result = ENODEV;
	memset(&config, 0, sizeof(config));
	config.unit = 0;
	config.check = unit_check;
	config.attach = unit_attach;
	config.card_present = unit_line;
	config.context = &units[0];
	check(mmc_slot_register(&config, NULL) == 0, "boot empty: a slot without a disk is taken");
	check(threads_made == 1, "boot empty: the watcher is started");
	check(!mmc_slots[0].detect_trusted, "boot empty: the line is not believed");

	/* Nothing is brought up before the root is mounted. */
	root_mounted = 0;
	for (i = 0; i < 20U; i++)
		step_after(5000);
	check(units[0].attaches == 0, "boot empty: nothing is tried before the root");

	/* Then the slot is tried once in five seconds, and nothing is logged. */
	root_mounted = 1;
	check(step_after(0) == 5000U, "boot empty: the empty slot is due in five seconds");
	check(units[0].attaches == 1U, "boot empty: it is tried once the root is mounted");
	for (i = 0; i < 4U; i++)
		step_after(1000);
	check(units[0].attaches == 1U, "boot empty: nothing is tried within five seconds");
	step_after(1000);
	check(units[0].attaches == 2U, "boot empty: then it is tried again");
	check(log_lines == 0, "boot empty: nothing is logged");

	/* A card put in is a disk whose partitions are read. */
	units[0].attach_result = 0;
	step_after(5000);
	check(mmc_slots[0].disk == &disks[0] && disk_count == 1U, "boot empty: the card is published");
	check(reloads == 1U, "boot empty: its partitions are read");
	check(mmc_slots[0].detect_trusted, "boot empty: the line is believed once the card works");
}

/* The partition table of a new disk is read once, or again after a busy disk. */
static void
test_partitions(
	void)
{
	unsigned i;

	/* A card without a table. */
	reset();
	register_slot(0);
	units[0].check_result = ENXIO;
	step_after(5000);
	units[0].check_result = 0;
	reload_result = EINVAL;
	for (i = 0; i < 20U; i++)
		step_after(5000);
	check(reloads == 1U, "partitions: a card without a table is read once");

	/* A busy disk is read on a later look. */
	reset();
	register_slot(0);
	units[0].check_result = ENXIO;
	step_after(5000);
	units[0].check_result = 0;
	open_result = EBUSY;
	step_after(5000);
	step_after(5000);
	check(reloads == 0, "partitions: a disk that is held is not read");
	open_result = 0;
	reload_result = EBUSY;
	step_after(5000);
	check(reloads == 1U, "partitions: the busy read is tried");
	reload_result = 0;
	step_after(5000);
	step_after(5000);
	step_after(5000);
	check(reloads == 2U, "partitions: and then once more only");

	/* A table the card gives an error for is tried three times. */
	reset();
	register_slot(0);
	units[0].check_result = ENXIO;
	step_after(5000);
	units[0].check_result = 0;
	reload_result = EIO;
	for (i = 0; i < 20U; i++)
		step_after(5000);
	check(reloads == 3U, "partitions: a table that cannot be read is given up");
	check(mmc_slots[0].disk != NULL, "partitions: the disk without its table stays");

	/* The next card's table is tried afresh. */
	units[0].check_result = ENXIO;
	step_after(5000);
	units[0].check_result = 0;
	reload_result = 0;
	reloads = 0;
	step_after(5000);
	step_after(5000);
	check(reloads == 1U, "partitions: the next card's table is read");

	/* A table already published is left alone. */
	reset();
	register_slot(0);
	units[0].check_result = ENXIO;
	step_after(5000);
	units[0].check_result = 0;
	partition_record.p_parent = &disks[1];
	step_after(0);
	step_after(5000);
	check(mmc_slots[0].disk == &disks[1] && reloads == 0, "partitions: a published table is not read again");
}

/* The table and the thread. */
static void
test_register(
	void)
{
	struct mmc_slot_config config;
	struct disk *disk;
	unsigned i;

	reset();
	memset(&config, 0, sizeof(config));
	disk = new_disk();
	check(mmc_slot_register(&config, disk) == EINVAL, "register: a slot without functions is refused");
	config.check = unit_check;
	config.attach = unit_attach;
	check(mmc_slot_register(NULL, disk) == EINVAL, "register: nothing is refused");

	thread_fails = 1;
	check(mmc_slot_register(&config, disk) == 0, "register: a slot is kept without a thread");
	check(threads_made == 0 && log_lines == 1U, "register: the missing thread is logged");
	thread_fails = 0;
	for (i = 1; i < MMC_SLOT_MAX; i++)
		check(mmc_slot_register(&config, disk) == 0, "register: more slots");
	check(threads_made == 1 && worker.started, "register: one thread serves them all");
	check(mmc_slot_register(&config, disk) == ENOSPC, "register: a full table is refused");
}

/* The watcher's thread sleeps until each look is due, and looks again. */
static void
test_worker(
	void)
{
	/* Before the root the loop looks once a second and asks nothing. */
	reset();
	units[0].line = 1;
	register_slot(1);
	root_mounted = 0;
	worker_sleeps = 0;
	if (setjmp(worker_left) == 0)
		worker_entry(NULL);
	check(worker_deadlines[0] == 2000U && worker_deadlines[3] == 5000U, "worker: a look a second before the root");
	check(units[0].checks == 0, "worker: nothing is asked before the root");

	/* A slot without a line is looked at every five seconds, and asked from the second look on. */
	reset();
	register_slot(0);
	worker_sleeps = 0;
	if (setjmp(worker_left) == 0)
		worker_entry(NULL);
	check(worker_deadlines[0] == 6000U && worker_deadlines[3] == 21000U, "worker: a look every five seconds without a line");
	check(units[0].checks == 3U, "worker: the card is asked at each");
}

int
main(
	void)
{
	test_card_stays();
	test_card_goes();
	test_busy_disk();
	test_before_root();
	test_untrusted_line();
	test_trusted_line();
	test_line_error();
	test_line_believed_again();
	test_empty_slot();
	test_boot_empty();
	test_partitions();
	test_register();
	test_worker();

	if (failures != 0) {
		printf("mmc-slot-host-test: %d failure(s)\n", failures);
		return 1;
	}
	printf("mmc-slot-host-test: PASS\n");
	return 0;
}
