/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's sleep to idle and shutdown preparation on the host and
 * looks at the order in which they call the security chips' class.
 *
 * The kernel sources src/kern/power/sleep.c and src/kern/shutdown.c are
 * built as they are and linked with this file.  Every call they make out of
 * themselves is a fake that adds its name to a list; a scenario looks at the
 * order and the number of the names.  The CPUs' suspend-to-idle is played by
 * the coordinator's own wait, which calls the idle loop's hook.
 *
 * Each scenario is one run of the program, since a finished shutdown cannot
 * be started again.  Without an argument the names are listed.  Built with
 * -DWITHOUT_CHIPS there is no drv_security_*_all(), as in a kernel without a
 * chip's driver, and only sleep, sleep-spurious, sleep-watch and shutdown are
 * listed.
 *
 *   sleep              one sleep and one wake
 *   sleep-spurious     a spurious wake before the real one
 *   sleep-watch        devices that take long, in steps the watch is told of
 *   sleep-fail-pci     a device refuses to suspend
 *   sleep-fail-lps0    the firmware refuses the low-power entry
 *   sleep-fail-events  the ACPI events cannot be left alone
 *   sleep-fail-irq     the interrupts cannot be held
 *   shutdown           a shutdown
 *   shutdown-retry     a volume fails once and the shutdown is tried again
 *   shutdown-network   the network does not stop
 *
 * Build and run it with tests/security-power-host-test.sh.  The last line of
 * a scenario that passes is "NAME: PASS".
 */

#include <hal/hal.h>
#include <kern/buf.h>
#include <kern/clock.h>
#include <kern/disk.h>
#include <kern/freeze.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/lock.h>
#include <kern/mount.h>
#include <kern/net.h>
#include <kern/platform.h>
#include <kern/sched.h>
#include <kern/shutdown-limit.h>
#include <kern/sleep.h>
#include <kern/system-device.h>
#include <kern/system-event.h>
#include <kern/text-display.h>
#include <kern/waitq.h>
#include <drivers/acpi/acpi.h>
#include <drivers/generic/security.h>
#include <drivers/pci/pci.h>
#include <uapi/errno.h>
#include <stdio.h>

void abort(void);

/* The layers below, as sleep.c and shutdown.c declare them for themselves. */
void drv_usb_shutdown(void);
void drv_pci_shutdown(void);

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
#define CALLS_MAX	512U

/* How often the class is to be called: not at all when it is left out. */
#ifdef WITHOUT_CHIPS
#define CHIP_CALLS	0U
#else
#define CHIP_CALLS	1U
#endif

/* One name a scenario is asked for by, and the function that runs it. */
struct scenario {
	const char *name;
	void (*run)(void);
};

/* The names of the calls, in the order they were made. */
static const char *calls[CALLS_MAX];
static unsigned call_count;

/* What a scenario arms: the errors the steps report, and whether the first wake is spurious. */
static int pci_suspend_error;
static int lps0_enter_error;
static int events_begin_error;
static int irq_suspend_error;
static int spurious_first;
static int sync_failures;
static int network_error;

/* The fake clock, one tick per millisecond. */
static uint64_t fake_ticks = 1000U;

/* How long a device takes for one step of its suspend or resume, 0 for no time. */
static uint64_t step_ticks;

/* The suspends made, and the one disk the flush visits. */
static unsigned suspends;
static struct disk fake_disk;

static void called(const char *name);
static unsigned count_of(const char *name);
static unsigned first_of(const char *name);
static void scenario_sleep(void);
static void scenario_sleep_spurious(void);
static void scenario_sleep_watch(void);
static void device_steps(void);
static void scenario_shutdown(void);
#ifndef WITHOUT_CHIPS
static void scenario_sleep_fail_pci(void);
static void scenario_sleep_fail_lps0(void);
static void scenario_sleep_fail_events(void);
static void scenario_sleep_fail_irq(void);
static void scenario_shutdown_retry(void);
static void scenario_shutdown_network(void);
#endif
static void sleep_once(struct kern_sleep_outcome *outcome);
static void check_sleep_order(void);
#ifndef WITHOUT_CHIPS
static void sleep_fails(const char *device);
#endif

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "sleep", scenario_sleep },
	{ "sleep-spurious", scenario_sleep_spurious },
	{ "sleep-watch", scenario_sleep_watch },
	{ "shutdown", scenario_shutdown },
#ifndef WITHOUT_CHIPS
	{ "sleep-fail-pci", scenario_sleep_fail_pci },
	{ "sleep-fail-lps0", scenario_sleep_fail_lps0 },
	{ "sleep-fail-events", scenario_sleep_fail_events },
	{ "sleep-fail-irq", scenario_sleep_fail_irq },
	{ "shutdown-retry", scenario_shutdown_retry },
	{ "shutdown-network", scenario_shutdown_network },
#endif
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

/*
 * A device whose steps each stay within the watch's minute is not overdue,
 * however long all of them take; a step that goes on is, until the sleep ends.
 */
static void
scenario_sleep_watch(void)
{
	struct kern_sleep_outcome outcome;

	/* Nothing is overdue before, and a step outside a sleep starts nothing. */
	kern_sleep_progress();
	CHECK(!kern_sleep_overdue(fake_ticks + 1000000U));

	/* The suspend and the resume each take two steps of 50 seconds. */
	step_ticks = 50000U;
	sleep_once(&outcome);
	CHECK(outcome.result == 0 && outcome.resume_result == 0);
	CHECK(!kern_sleep_overdue(fake_ticks + 1000000U));
}

/* Takes the time of two steps, and looks at the watch after each. */
static void
device_steps(void)
{
	/* A scenario that is not about the time. */
	if (step_ticks == 0U)
		return;

	/* The first step begins where the device's turn does. */
	kern_sleep_progress();
	fake_ticks += step_ticks;
	CHECK(!kern_sleep_overdue(fake_ticks));

	/* The second has a minute of its own, and no more. */
	kern_sleep_progress();
	fake_ticks += step_ticks;
	CHECK(!kern_sleep_overdue(fake_ticks));
	CHECK(kern_sleep_overdue(fake_ticks + 20000U));
}

/* Adds one call to the list. */
static void
called(
	const char *name)
{
	CHECK(call_count < CALLS_MAX);
	calls[call_count++] = name;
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

/* Sleeps once. */
static void
sleep_once(
	struct kern_sleep_outcome *outcome)
{
	kern_sleep_s0idle(outcome);
}

/* The chips are stopped before the devices and started after them, once each. */
static void
check_sleep_order(void)
{
	CHECK(count_of("drv_security_suspend_all") == CHIP_CALLS);
	CHECK(count_of("drv_security_resume_all") == CHIP_CALLS);
	CHECK(count_of("drv_pci_suspend_all") == 1U);
	CHECK(count_of("drv_pci_resume_all") == 1U);
	CHECK(first_of("sched_lockup_pause") < first_of("drv_pci_suspend_all"));
	CHECK(first_of("drv_pci_resume_all") < first_of("sched_lockup_resume"));

	if (CHIP_CALLS != 0U) {
		CHECK(first_of("sched_lockup_pause") < first_of("drv_security_suspend_all"));
		CHECK(first_of("drv_security_suspend_all") < first_of("drv_pci_suspend_all"));
		CHECK(first_of("drv_pci_resume_all") < first_of("drv_security_resume_all"));
		CHECK(first_of("drv_security_resume_all") < first_of("sched_lockup_resume"));
	}
}

/* The chips are stopped and started around one sleep. */
static void
scenario_sleep(void)
{
	struct kern_sleep_outcome outcome;

	sleep_once(&outcome);
	CHECK(outcome.result == 0 && outcome.resume_result == 0);
	CHECK(outcome.wake == KERN_SLEEP_WAKE_POWER_BUTTON);
	CHECK(suspends == 1U);
	check_sleep_order();
}

/* A spurious wake sends the machine back to sleep without touching the chips. */
static void
scenario_sleep_spurious(void)
{
	struct kern_sleep_outcome outcome;

	spurious_first = 1;
	sleep_once(&outcome);
	CHECK(outcome.result == 0);
	CHECK(outcome.wake == KERN_SLEEP_WAKE_POWER_BUTTON);
	CHECK(suspends == 2U);
	check_sleep_order();
}

#ifndef WITHOUT_CHIPS
/* A sleep that did not happen: the chips are started once, after every other step was undone. */
static void
sleep_fails(
	const char *device)
{
	struct kern_sleep_outcome outcome;
	unsigned resumed;

	sleep_once(&outcome);
	CHECK(outcome.result != 0);
	CHECK(suspends == 0U);
	CHECK(kern_strcmp(outcome.device, device) == 0);
	CHECK(count_of("drv_security_suspend_all") == 1U);
	CHECK(count_of("drv_security_resume_all") == 1U);
	CHECK(first_of("drv_security_suspend_all") < first_of("drv_pci_suspend_all"));

	resumed = first_of("drv_security_resume_all");
	CHECK(first_of("drv_pci_suspend_all") < resumed);
	CHECK(resumed < first_of("sched_lockup_resume"));
	if (count_of("drv_pci_resume_all") != 0U)
		CHECK(first_of("drv_pci_resume_all") < resumed);
	if (count_of("drv_acpi_lps0_exit") != 0U)
		CHECK(first_of("drv_acpi_lps0_exit") < resumed);
	if (count_of("drv_acpi_events_sleep_end") != 0U)
		CHECK(first_of("drv_acpi_events_sleep_end") < resumed);
}

/* A device that refuses to suspend. */
static void
scenario_sleep_fail_pci(void)
{
	pci_suspend_error = EBUSY;
	sleep_fails("");
}

/* A firmware that refuses the low-power entry. */
static void
scenario_sleep_fail_lps0(void)
{
	lps0_enter_error = EIO;
	sleep_fails("lps0");
	CHECK(count_of("drv_pci_resume_all") == 1U);
}

/* ACPI events that cannot be left alone. */
static void
scenario_sleep_fail_events(void)
{
	events_begin_error = EIO;
	sleep_fails("acpi events");
	CHECK(count_of("drv_pci_resume_all") == 1U);
	CHECK(count_of("drv_acpi_lps0_exit") == 1U);
}

/* Interrupts that cannot be held. */
static void
scenario_sleep_fail_irq(void)
{
	irq_suspend_error = HAL_ERR_INVALID;
	sleep_fails("interrupts");
	CHECK(count_of("drv_pci_resume_all") == 1U);
	CHECK(count_of("drv_acpi_events_sleep_end") == 1U);
}
#endif

/* The chips are told after the disks were flushed and before the network and the devices stop. */
static void
scenario_shutdown(void)
{
	CHECK(system_shutdown_prepare() == 0);
	CHECK(count_of("drv_security_shutdown_all") == CHIP_CALLS);
	CHECK(first_of("bio_flush") < first_of("kern_platform_shutdown_prepare"));
	CHECK(first_of("kern_platform_shutdown_prepare") < first_of("net_shutdown_for_boot"));
	if (CHIP_CALLS != 0U) {
		CHECK(first_of("bio_flush") < first_of("drv_security_shutdown_all"));
		CHECK(first_of("shutdown_limit_end") < first_of("drv_security_shutdown_all"));
		CHECK(first_of("drv_security_shutdown_all") < first_of("kern_platform_shutdown_prepare"));
		CHECK(first_of("drv_security_shutdown_all") < first_of("drv_pci_shutdown"));
	}
}

#ifndef WITHOUT_CHIPS
/* A failed preparation does not tell the chips: the devices stay up for a retry. */
static void
scenario_shutdown_retry(void)
{
	sync_failures = 1;
	CHECK(system_shutdown_prepare() == EIO);
	CHECK(count_of("drv_security_shutdown_all") == 0U);
	CHECK(system_shutdown_prepare() == 0);
	CHECK(count_of("drv_security_shutdown_all") == 1U);
}

/* A network that does not stop keeps USB and PCI up, and the chips were told already. */
static void
scenario_shutdown_network(void)
{
	network_error = EBUSY;
	CHECK(system_shutdown_prepare() == 0);
	CHECK(count_of("drv_security_shutdown_all") == 1U);
	CHECK(count_of("drv_pci_shutdown") == 0U && count_of("drv_usb_shutdown") == 0U);
	CHECK(first_of("drv_security_shutdown_all") < first_of("net_shutdown_for_boot"));
}
#endif

/* The fake HAL. */
hal_cpu_id_t
hal_cpu_current(void)
{
	return 0U;
}

void
hal_cpu_ready_mask(
	struct hal_cpu_mask *result)
{
	kern_memset(result, 0, sizeof(*result));
	result->bits[0] = 3U;
}

int
hal_cpu_notify_mask(
	const struct hal_cpu_mask *targets)
{
	(void)targets;
	return HAL_OK;
}

void
hal_cpu_idle(void)
{
}

int
hal_cpu_idle_suspend_supported(void)
{
	return HAL_OK;
}

/* A real wake leaves a note; a spurious one leaves none. */
int
hal_cpu_idle_suspend(void)
{
	suspends++;
	called("hal_cpu_idle_suspend");
	if (!spurious_first || suspends != 1U)
		kern_sleep_note_wake(KERN_SLEEP_WAKE_POWER_BUTTON);
	return HAL_OK;
}

int
hal_irq_suspend(void)
{
	called("hal_irq_suspend");
	return irq_suspend_error;
}

int
hal_irq_resume(void)
{
	called("hal_irq_resume");
	return HAL_OK;
}

bool
hal_rtc_read_counter(
	uint64_t *count,
	uint64_t *frequency_hz)
{
	*count = fake_ticks;
	*frequency_hz = 1000U;
	return true;
}

/* The fake kernel. */
bool
kern_clock_read_rtc(
	uint64_t *unix_seconds)
{
	*unix_seconds = fake_ticks / 1000U;
	return true;
}

void
kern_freeze_user(void)
{
	called("kern_freeze_user");
}

void
kern_thaw_user(void)
{
	called("kern_thaw_user");
}

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	(void)log_class;
	(void)format;
}

void
kern_text_reveal(void)
{
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

void
kern_system_event_post(
	uint32_t class_bit,
	uint32_t action,
	int32_t value,
	const char *subject,
	const char *detail)
{
	(void)class_bit;
	(void)action;
	(void)value;
	(void)subject;
	(void)detail;
}

void
sched_lockup_pause(void)
{
	called("sched_lockup_pause");
}

void
sched_lockup_resume(void)
{
	called("sched_lockup_resume");
}

void
sched_sleep(
	uint64_t deadline)
{
	fake_ticks = deadline;
}

uint64_t
sched_ticks(void)
{
	return fake_ticks;
}

void
sched_yield(void)
{
}

void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0UL;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
}

void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	(void)queue;
	(void)name;
}

uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	(void)queue;
	return 0U;
}

/* The CPU that waits goes idle, which plays the suspend-to-idle and its end. */
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *condition_lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)queue;
	(void)condition_lock;
	(void)observed;
	(void)deadline;
	(void)flags;
	kern_sleep_idle(0U);
	return 0;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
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
	return 0;
}

int
bio_flush(
	struct disk *disk)
{
	(void)disk;
	called("bio_flush");
	return 0;
}

void
shutdown_limit_begin(
	uint64_t limit_ms)
{
	(void)limit_ms;
}

void
shutdown_limit_end(
	int failed)
{
	(void)failed;
	called("shutdown_limit_end");
}

/* The layers that are weak in sleep.c and shutdown.c. */
int
mount_sync_final(void)
{
	called("mount_sync_final");
	if (sync_failures > 0) {
		sync_failures--;
		return EIO;
	}

	return 0;
}

void
kern_platform_shutdown_prepare(void)
{
	called("kern_platform_shutdown_prepare");
}

int
net_shutdown_for_boot(void)
{
	called("net_shutdown_for_boot");
	return network_error;
}

void
drv_usb_shutdown(void)
{
	called("drv_usb_shutdown");
}

void
drv_pci_shutdown(void)
{
	called("drv_pci_shutdown");
}

int
drv_pci_suspend_all(
	struct drv_pci_device **failed)
{
	*failed = NULL;
	called("drv_pci_suspend_all");
	device_steps();
	return pci_suspend_error;
}

int
drv_pci_resume_all(void)
{
	called("drv_pci_resume_all");
	device_steps();
	return 0;
}

int
drv_acpi_lps0_enter(void)
{
	called("drv_acpi_lps0_enter");
	return lps0_enter_error;
}

int
drv_acpi_lps0_exit(void)
{
	called("drv_acpi_lps0_exit");
	return 0;
}

int
drv_acpi_events_sleep_begin(void)
{
	called("drv_acpi_events_sleep_begin");
	return events_begin_error;
}

int
drv_acpi_events_sleep_end(
	unsigned *woken)
{
	(void)woken;
	called("drv_acpi_events_sleep_end");
	return 0;
}

/* No GPE fired: a wake without a note is spurious. */
int
drv_acpi_events_sleep_woken(
	unsigned *woken)
{
	*woken = 0xffffffffU;
	return 0;
}

#ifndef WITHOUT_CHIPS
void
drv_security_suspend_all(void)
{
	called("drv_security_suspend_all");
}

void
drv_security_resume_all(void)
{
	called("drv_security_resume_all");
}

void
drv_security_shutdown_all(void)
{
	called("drv_security_shutdown_all");
}
#endif
