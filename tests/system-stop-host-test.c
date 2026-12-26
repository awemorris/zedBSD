/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the stop of the machine that init asks of /dev/system on the host, and
 * checks when the text console is shown again.
 *
 * The kernel source src/kern/dev/system-device.c is included into this file, so
 * system_stop() runs as it is built.  What it calls (the thermal claim, the
 * shutdown preparation, the console, the log and the platform's halt, reboot
 * and power-off) is replaced here by a function that records the call in order.
 * The platform's halt and reboot do not return, so they jump back to the test.
 * Nothing on the host is stopped; the rest of the file's symbols are left
 * unresolved, since no path run here calls them.
 *
 * Checked: a preparation that fails shows the console once, before it says
 * why, and returns the error to init; a preparation that works shows nothing;
 * a power-off the platform cannot make shows the console before it says so,
 * once, also in a thermal emergency, where the machine is halted after it;
 * and a caller that is not init is refused without touching anything.
 *
 * Build and run from the top of the tree with tests/system-stop-host-test.sh.
 * The last line is "system-stop-host-test: PASS".
 */

#ifndef SYSTEM_DEVICE_C
#define SYSTEM_DEVICE_C "../src/kern/dev/system-device.c"
#endif

#include SYSTEM_DEVICE_C

int printf(const char *, ...);
void exit(int) __attribute__((noreturn));
char *strstr(const char *, const char *);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s (case %s)\n", __FILE__,	\
			    __LINE__, #condition, case_name);		\
			exit(1);					\
		}							\
	} while (0)

/* The events the stubs record, in the order the stop makes them. */
enum event_kind {
	EVENT_CLAIM,
	EVENT_PREPARE,
	EVENT_REVEAL,
	EVENT_LOG,
	EVENT_HALT,
	EVENT_REBOOT,
	EVENT_POWEROFF
};

/* One recorded call; a log keeps its format so that it can be found again. */
struct event {
	enum event_kind kind;
	const char *text;
};

#define EVENT_MAX 32

/* The calls of the case under way; emptied by world_init(). */
static struct event events[EVENT_MAX];
static unsigned event_count;

/* What the shutdown preparation and the platform's power-off answer, and whether it is too hot. */
static int prepare_error;
static int poweroff_error;
static bool thermal_emergency;

/* The process that asks, and its one thread, which thread_current() reports. */
static struct process caller_process;
static struct thread caller_thread;

/* Where a halt or reboot returns to. */
static void *stop_jump[5];

static const char *case_name = "";

static void record(enum event_kind kind, const char *text);
static void world_init(int pid);
static unsigned count_of(enum event_kind kind);
static int index_of(enum event_kind kind);
static int index_of_log(const char *part);
static void run_stop(unsigned long request, int *result);
static void test_preparation_fails(void);
static void test_preparation_succeeds(void);
static void test_power_off_fails(void);
static void test_emergency_power_off_fails(void);
static void test_not_init(void);

/* Runs every case. */
int
main(
	void)
{
	/* Runs the cases; the first failed check ends the run. */
	test_preparation_fails();
	test_preparation_succeeds();
	test_power_off_fails();
	test_emergency_power_off_fails();
	test_not_init();

	printf("system-stop-host-test: PASS\n");

	/* Succeeded: every case held. */
	return 0;
}

/* Finds the calling thread through the stub rather than the task. */
struct thread *
thread_current(
	void)
{
	return &caller_thread;
}

/* The thermal guard does not hold the way of stopping. */
int
kern_thermal_shutdown_claim(
	void)
{
	record(EVENT_CLAIM, NULL);
	return 0;
}

/* The thermal emergency is what the case asks. */
bool
kern_thermal_emergency_active(
	void)
{
	return thermal_emergency;
}

/* The shutdown preparation answers what the case asks. */
int
system_shutdown_prepare(
	void)
{
	record(EVENT_PREPARE, NULL);
	return prepare_error;
}

/* A preparation that failed says on the screen what is left. */
void
shutdown_limit_retry(
	void)
{
}

/* The console is shown again. */
void
kern_text_reveal(
	void)
{
	record(EVENT_REVEAL, NULL);
}

/* The log keeps the format of each line. */
void
kern_logf(
	const char *format,
	...)
{
	record(EVENT_LOG, format);
}

/* The platform halts: back to the test. */
void
kern_platform_halt(
	void)
{
	record(EVENT_HALT, NULL);
	__builtin_longjmp(stop_jump, 1);
}

/* The platform reboots: back to the test. */
void
kern_platform_reboot(
	void)
{
	record(EVENT_REBOOT, NULL);
	__builtin_longjmp(stop_jump, 1);
}

/* The platform's power-off answers what the case asks. */
int
kern_platform_poweroff(
	void)
{
	record(EVENT_POWEROFF, NULL);
	return poweroff_error;
}

/* Appends one call to the record. */
static void
record(
	enum event_kind kind,
	const char *text)
{
	CHECK(event_count < EVENT_MAX);
	events[event_count].kind = kind;
	events[event_count].text = text;
	event_count++;
}

/* Sets up a caller with the given process identifier and empties the record. */
static void
world_init(
	int pid)
{
	event_count = 0;
	prepare_error = 0;
	poweroff_error = 0;
	thermal_emergency = false;
	caller_process.pid = pid;
	caller_thread.proc = &caller_process;
}

/* Counts the recorded calls of one kind. */
static unsigned
count_of(
	enum event_kind kind)
{
	unsigned index;
	unsigned count;

	/* Counts every match. */
	count = 0;
	for (index = 0; index < event_count; index++) {
		if (events[index].kind == kind)
			count++;
	}

	return count;
}

/* Gives the position of the first call of one kind, or -1. */
static int
index_of(
	enum event_kind kind)
{
	unsigned index;

	/* Looks for the first match. */
	for (index = 0; index < event_count; index++) {
		if (events[index].kind == kind)
			return (int)index;
	}

	return -1;
}

/* Gives the position of the first log line holding the text, or -1. */
static int
index_of_log(
	const char *part)
{
	unsigned index;
	const char *found;

	/* Looks for the first line that holds the text. */
	for (index = 0; index < event_count; index++) {
		if (events[index].kind != EVENT_LOG)
			continue;

		found = strstr(events[index].text, part);
		if (found != NULL)
			return (int)index;
	}

	return -1;
}

/* Runs one stop; a halt or reboot leaves *result at -1. */
static void
run_stop(
	unsigned long request,
	int *result)
{
	*result = -1;
	if (__builtin_setjmp(stop_jump) == 0)
		*result = system_stop(request);
}

/* A preparation that fails shows the console once, before it says why. */
static void
test_preparation_fails(
	void)
{
	static const unsigned long requests[] = {
		KERN_SYSTEM_HALT, KERN_SYSTEM_POWEROFF, KERN_SYSTEM_REBOOT
	};
	static const int errors[] = { EIO, ETIMEDOUT, ENOSPC };
	unsigned index;
	int result;

	case_name = "preparation fails";

	/* Runs each request with its own error. */
	for (index = 0; index < 3; index++) {
		world_init(1);
		prepare_error = errors[index];
		run_stop(requests[index], &result);

		CHECK(result == errors[index]);
		CHECK(count_of(EVENT_PREPARE) == 1);
		CHECK(count_of(EVENT_REVEAL) == 1);
		CHECK(index_of_log("was not taken") >= 0);
		CHECK(index_of(EVENT_REVEAL) < index_of_log("was not taken"));
		CHECK(count_of(EVENT_HALT) == 0);
		CHECK(count_of(EVENT_REBOOT) == 0);
		CHECK(count_of(EVENT_POWEROFF) == 0);
	}
}

/* A preparation that works goes to the platform without showing anything. */
static void
test_preparation_succeeds(
	void)
{
	int result;

	case_name = "halt";
	world_init(1);
	run_stop(KERN_SYSTEM_HALT, &result);
	CHECK(count_of(EVENT_HALT) == 1);
	CHECK(count_of(EVENT_REVEAL) == 0);

	case_name = "reboot";
	world_init(1);
	run_stop(KERN_SYSTEM_REBOOT, &result);
	CHECK(count_of(EVENT_REBOOT) == 1);
	CHECK(count_of(EVENT_REVEAL) == 0);

	case_name = "power-off";
	world_init(1);
	run_stop(KERN_SYSTEM_POWEROFF, &result);
	CHECK(result == 0);
	CHECK(count_of(EVENT_POWEROFF) == 1);
	CHECK(count_of(EVENT_REVEAL) == 0);
}

/* A power-off the platform cannot make shows the console before it says so. */
static void
test_power_off_fails(
	void)
{
	int result;

	case_name = "power-off fails";
	world_init(1);
	poweroff_error = EIO;
	run_stop(KERN_SYSTEM_POWEROFF, &result);

	CHECK(result == EOPNOTSUPP);
	CHECK(count_of(EVENT_POWEROFF) == 1);
	CHECK(count_of(EVENT_REVEAL) == 1);
	CHECK(index_of_log("halting instead") >= 0);
	CHECK(index_of(EVENT_REVEAL) < index_of_log("halting instead"));
	CHECK(index_of_log("was not taken") < 0);
}

/* In the emergency the console is shown once, then the kernel says why and halts. */
static void
test_emergency_power_off_fails(
	void)
{
	int result;

	case_name = "emergency power-off fails";
	world_init(1);
	thermal_emergency = true;
	poweroff_error = EIO;
	run_stop(KERN_SYSTEM_POWEROFF, &result);

	CHECK(count_of(EVENT_REVEAL) == 1);
	CHECK(index_of_log("power-off failed") >= 0);
	CHECK(index_of_log("halting instead") < 0);
	CHECK(count_of(EVENT_HALT) == 1);
	CHECK(index_of(EVENT_REVEAL) < index_of_log("power-off failed"));
	CHECK(index_of_log("power-off failed") < index_of(EVENT_HALT));
}

/* A caller that is not init is refused without touching anything. */
static void
test_not_init(
	void)
{
	int result;

	case_name = "not init";
	world_init(2);
	prepare_error = EIO;
	run_stop(KERN_SYSTEM_REBOOT, &result);

	CHECK(result == EPERM);
	CHECK(event_count == 0);
}
