/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's writing out of the volumes without stopping the devices on
 * the host, and looks at the calls it makes and their order.
 *
 * The kernel source src/kern/shutdown.c is built as it is and linked with this
 * file.  Every call it makes out of itself is a fake that adds its name and
 * its argument to a list; a scenario looks at the order, the number and the
 * arguments of the names.
 *
 * Each scenario is one run of the program, since a finished shutdown cannot be
 * started again.  Without an argument the names are listed.
 *
 *   written        every volume is written
 *   fails-once     a volume fails once and is written at the next try
 *   fails-last     a volume fails at the last try
 *   then-prepare   the devices are stopped after the volumes were written
 *   after-prepare  nothing is done after a shutdown was prepared
 *   begin-limit    the time a failing volume may hold the writing
 *
 * Build and run it with tests/shutdown-volumes-host-test.sh.  The last line of
 * a scenario that passes is "NAME: PASS".
 */

#include <kern/buf.h>
#include <kern/disk.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/mount.h>
#include <kern/net.h>
#include <kern/platform.h>
#include <kern/readahead.h>
#include <kern/sched.h>
#include <kern/shutdown-limit.h>
#include <kern/system-device.h>
#include <kern/text-display.h>
#include <drivers/generic/security.h>
#include <drivers/pci/pci.h>
#include <uapi/errno.h>
#include <stdio.h>

void abort(void);

/* The layers below, as shutdown.c declares them for itself. */
void drv_usb_shutdown(void);
int writeback_shutdown_begin(void);
void writeback_shutdown_finish(int ended);
int mount_sync_final(void);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* How many calls are remembered. */
#define CALLS_MAX	256U

/* How often one run may yield before it is taken to wait for ever. */
#define YIELDS_MAX	1000U

/* One name a scenario is asked for by, and the function that runs it. */
struct scenario {
	const char *name;
	void (*run)(void);
};

/* The names of the calls and their arguments, in the order they were made. */
static const char *calls[CALLS_MAX];
static uint64_t values[CALLS_MAX];
static unsigned call_count;

/* How many times the sync of the mounts still reports EIO. */
static int sync_failures;

/*
 * Whether a scenario runs, the yields it made, and the one disk the flush
 * visits.  The sanitizers' own yields when the program ends are not counted.
 */
static int running;
static unsigned yields;
static struct disk fake_disk;

static void called(const char *name, uint64_t value);
static unsigned count_of(const char *name);
static unsigned first_of(const char *name);
static uint64_t value_of(const char *name, unsigned which);
static void check_devices_up(void);
static void scenario_written(void);
static void scenario_fails_once(void);
static void scenario_fails_last(void);
static void scenario_then_prepare(void);
static void scenario_after_prepare(void);
static void scenario_begin_limit(void);

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "written", scenario_written },
	{ "fails-once", scenario_fails_once },
	{ "fails-last", scenario_fails_last },
	{ "then-prepare", scenario_then_prepare },
	{ "after-prepare", scenario_after_prepare },
	{ "begin-limit", scenario_begin_limit },
};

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
		running = 1;
		scenarios[index].run();
		running = 0;
		printf("%s: PASS\n", argv[1]);
		return 0;
	}

	/* A name there is no scenario for is a mistake. */
	if (argc >= 2)
		return 2;

	/* Succeeded: the names are listed. */
	return 0;
}

/* The volumes are synced, the writeback reopened, the disk flushed and the readers let go. */
static void
scenario_written(void)
{
	CHECK(system_shutdown_volumes(0) == 0);

	CHECK(count_of("mount_sync_final") == 1U);
	CHECK(count_of("writeback_shutdown_finish") == 1U);
	CHECK(value_of("writeback_shutdown_finish", 0U) == 0U);
	CHECK(count_of("bio_flush") == 1U);
	CHECK(count_of("shutdown_limit_end") == 1U);
	CHECK(value_of("shutdown_limit_end", 0U) == 0U);
	CHECK(count_of("readahead_boundary_end") == 1U);

	CHECK(first_of("shutdown_limit_begin") < first_of("mount_sync_final"));
	CHECK(first_of("mount_sync_final") < first_of("writeback_shutdown_finish"));
	CHECK(first_of("writeback_shutdown_finish") < first_of("bio_flush"));
	CHECK(first_of("bio_flush") < first_of("shutdown_limit_end"));
	CHECK(first_of("shutdown_limit_end") < first_of("readahead_boundary_end"));

	check_devices_up();
}

/* A try that fails leaves the disk unflushed and says that another follows; the next one writes. */
static void
scenario_fails_once(void)
{
	sync_failures = 1;
	CHECK(system_shutdown_volumes(0) == EIO);

	CHECK(count_of("bio_flush") == 0U);
	CHECK(count_of("shutdown_limit_end") == 1U);
	CHECK(value_of("shutdown_limit_end", 0U) == 1U);
	CHECK(count_of("writeback_shutdown_finish") == 1U);
	CHECK(value_of("writeback_shutdown_finish", 0U) == 0U);
	CHECK(count_of("readahead_boundary_end") == 1U);
	check_devices_up();

	CHECK(system_shutdown_volumes(0) == 0);

	CHECK(count_of("mount_sync_final") == 2U);
	CHECK(count_of("bio_flush") == 1U);
	CHECK(count_of("shutdown_limit_end") == 2U);
	CHECK(value_of("shutdown_limit_end", 1U) == 0U);
	CHECK(count_of("readahead_boundary_end") == 2U);
	check_devices_up();
}

/* The last try flushes the disk though a volume failed, and says that none follows. */
static void
scenario_fails_last(void)
{
	sync_failures = 1;
	CHECK(system_shutdown_volumes(1) == EIO);

	CHECK(count_of("bio_flush") == 1U);
	CHECK(count_of("shutdown_limit_end") == 1U);
	CHECK(value_of("shutdown_limit_end", 0U) == 0U);
	CHECK(count_of("writeback_shutdown_finish") == 1U);
	CHECK(value_of("writeback_shutdown_finish", 0U) == 0U);
	CHECK(count_of("readahead_boundary_end") == 1U);
	CHECK(first_of("bio_flush") < first_of("shutdown_limit_end"));
	check_devices_up();
}

/* A shutdown prepared after the volumes were written writes them again and stops the devices. */
static void
scenario_then_prepare(void)
{
	CHECK(system_shutdown_volumes(0) == 0);
	check_devices_up();

	CHECK(system_shutdown_prepare() == 0);

	CHECK(count_of("mount_sync_final") == 2U);
	CHECK(count_of("writeback_shutdown_finish") == 2U);
	CHECK(value_of("writeback_shutdown_finish", 1U) == 1U);
	CHECK(count_of("drv_pci_shutdown") == 1U);
}

/* A prepared shutdown leaves nothing to write, and nothing is called. */
static void
scenario_after_prepare(void)
{
	unsigned before;

	CHECK(system_shutdown_prepare() == 0);
	before = call_count;

	CHECK(system_shutdown_volumes(0) == 0);
	CHECK(system_shutdown_volumes(1) == 0);

	CHECK(call_count == before);
}

/* A failing volume holds the writing as long as it holds a shutdown, a minute. */
static void
scenario_begin_limit(void)
{
	CHECK(system_shutdown_volumes(0) == 0);

	CHECK(count_of("shutdown_limit_begin") == 1U);
	CHECK(value_of("shutdown_limit_begin", 0U) == 60000U);
}

/* No device is stopped and the writeback is never ended. */
static void
check_devices_up(void)
{
	unsigned index;

	CHECK(count_of("kern_platform_shutdown_prepare") == 0U);
	CHECK(count_of("net_shutdown_for_boot") == 0U);
	CHECK(count_of("drv_usb_shutdown") == 0U);
	CHECK(count_of("drv_pci_shutdown") == 0U);
	CHECK(count_of("drv_security_shutdown_all") == 0U);

	for (index = 0; index < count_of("writeback_shutdown_finish"); index++)
		CHECK(value_of("writeback_shutdown_finish", index) == 0U);
}

/* Adds one call to the list. */
static void
called(
	const char *name,
	uint64_t value)
{
	CHECK(call_count < CALLS_MAX);
	calls[call_count] = name;
	values[call_count] = value;
	call_count++;
}

/* Counts the calls of a name. */
static unsigned
count_of(
	const char *name)
{
	unsigned index;
	unsigned count = 0;

	for (index = 0; index < call_count; index++) {
		if (kern_strcmp(calls[index], name) == 0)
			count++;
	}

	return count;
}

/* The place of a name's first call; a name that was never called is a failure. */
static unsigned
first_of(
	const char *name)
{
	unsigned index;

	for (index = 0; index < call_count; index++) {
		if (kern_strcmp(calls[index], name) == 0)
			return index;
	}

	printf("FAIL never called: %s\n", name);
	fflush(NULL);
	abort();
	return 0;
}

/* The argument of a name's call, counted from 0; a call that was never made is a failure. */
static uint64_t
value_of(
	const char *name,
	unsigned which)
{
	unsigned index;
	unsigned count = 0;

	for (index = 0; index < call_count; index++) {
		if (kern_strcmp(calls[index], name) != 0)
			continue;
		if (count == which)
			return values[index];
		count++;
	}

	printf("FAIL no such call: %s %u\n", name, which);
	fflush(NULL);
	abort();
	return 0;
}

/* The fake kernel. */
void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

void
kern_text_reveal(void)
{
}

/* A preparation that is never given back would be waited for without end. */
void
sched_yield(void)
{
	if (!running)
		return;
	yields++;
	CHECK(yields < YIELDS_MAX);
}

/* The disks: one whole writable disk. */
unsigned
disk_snapshot(
	struct disk **out,
	unsigned capacity)
{
	CHECK(capacity >= 1U);
	out[0] = &fake_disk;
	return 1U;
}

void
disk_release(
	struct disk *disk)
{
	(void)disk;
}

int
disk_media_status(
	const struct disk *disk)
{
	(void)disk;
	return 0;
}

int
buf_sync(
	struct disk *disk)
{
	(void)disk;
	called("buf_sync", 0U);
	return 0;
}

int
bio_flush(
	struct disk *disk)
{
	(void)disk;
	called("bio_flush", 0U);
	return 0;
}

void
shutdown_limit_begin(
	uint64_t limit_ms)
{
	called("shutdown_limit_begin", limit_ms);
}

void
shutdown_limit_end(
	int again)
{
	called("shutdown_limit_end", (uint64_t)again);
}

/* The layers that are weak in shutdown.c. */
int
readahead_boundary_begin(
	struct readahead_boundary *boundary,
	struct mount *mount)
{
	(void)boundary;
	(void)mount;
	called("readahead_boundary_begin", 0U);
	return 0;
}

void
readahead_boundary_end(
	struct readahead_boundary *boundary)
{
	(void)boundary;
	called("readahead_boundary_end", 0U);
}

int
readahead_trim(void)
{
	called("readahead_trim", 0U);
	return 0;
}

int
writeback_shutdown_begin(void)
{
	called("writeback_shutdown_begin", 0U);
	return 0;
}

void
writeback_shutdown_finish(
	int ended)
{
	called("writeback_shutdown_finish", (uint64_t)ended);
}

int
mount_sync_final(void)
{
	called("mount_sync_final", 0U);
	if (sync_failures > 0) {
		sync_failures--;
		return EIO;
	}

	return 0;
}

void
kern_platform_shutdown_prepare(void)
{
	called("kern_platform_shutdown_prepare", 0U);
}

int
net_shutdown_for_boot(void)
{
	called("net_shutdown_for_boot", 0U);
	return 0;
}

void
drv_usb_shutdown(void)
{
	called("drv_usb_shutdown", 0U);
}

void
drv_pci_shutdown(void)
{
	called("drv_pci_shutdown", 0U);
}

void
drv_security_shutdown_all(void)
{
	called("drv_security_shutdown_all", 0U);
}
