/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the xe display engine's "DC off" reference
 * (display/power-well.c): the decision table of a get and a put by one
 * holder, the calls over a model of the registers, and a race of holders
 * on two threads (the probe and the CD clock) with the model's DC enable
 * word slowed so that a write that runs outside the DC lock is seen.
 * The race runs twice, without and with the display's wake lock; the
 * invariant while a holder holds the reference is that no DC state is
 * enabled and the wake lock is off, and at the end that the allowed
 * states are enabled, the wake lock is on and nobody holds anything.
 *
 * Build and run from the top of the tree (plan/ws295/tests/
 * run-xe-dc-off-test.sh also builds it with the address, undefined and
 * thread sanitizers and runs the mutations):
 *
 *   cc -std=gnu99 -O1 -g -Wall -Wextra -Werror -DHAL_ARCH_AMD64 \
 *       -I include -I src -I src/drivers/gpu/xe \
 *       src/drivers/gpu/xe/tests/host-xe-power-test.c \
 *       src/drivers/gpu/xe/display/power-well.c \
 *       -o build/tmp/host-xe-power-test -lpthread
 *   build/tmp/host-xe-power-test
 */

#include "mmio.h"
#include "platform.h"
#include "display/de-regs.h"
#include "display/power-well.h"

#include <kern/klog.h>
#include <kern/lock.h>

#include <uapi/errno.h>

#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The registers of the display engine the model keeps. */
#define MODEL_DC_ENABLE		0x45504U
#define MODEL_WAKE_CONFIG	0x8f1b0U
#define MODEL_WAKE_CONTROL	0x8f140U

/* How long a write of the DC enable word takes to land, to widen the window of a race, in microseconds. */
#define MODEL_DC_WRITE_US	50U

/* How many get and put pairs each thread of the race makes. */
#define RACE_ROUNDS		20000U

/* How many checks ran and how many failed. */
static unsigned checks;
static unsigned failures;

/* Reports a failed check. */
static void
check(
	int condition,
	const char *what)
{
	checks++;
	if (!condition) {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* The model of the registers: the DC enable word, the wake lock's configuration and control. */
static uint32_t model_dc;
static uint32_t model_wake_config;
static uint32_t model_wake_control;

/* How many times the DC enable word was written, and the log's messages (the first is kept). */
static unsigned model_dc_writes;
static unsigned log_count;
static char log_first[256];

/* The locks of the model: a table from a lock to the pthread mutex that stands for it. */
#define LOCK_TABLE_MAX		8U
static const void *lock_key[LOCK_TABLE_MAX];
static pthread_mutex_t lock_mutex[LOCK_TABLE_MAX];
static unsigned lock_count;

/* The unlocks of a mutex the caller did not own: misuse, ignored here. */
static unsigned unowned_unlocks;

/* Finds the pthread mutex that stands for a lock, making it at its init. */
static pthread_mutex_t *
lock_find(
	const void *key,
	int make)
{
	pthread_mutexattr_t attr;
	unsigned index;

	for (index = 0U; index < lock_count; index++) {
		if (lock_key[index] == key)
			return &lock_mutex[index];
	}
	if (!make || lock_count == LOCK_TABLE_MAX) {
		printf("FAIL a lock that was not made\n");
		exit(2);
	}
	pthread_mutexattr_init(&attr);
	pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
	pthread_mutex_init(&lock_mutex[lock_count], &attr);
	pthread_mutexattr_destroy(&attr);
	lock_key[lock_count] = key;
	lock_count++;
	return &lock_mutex[lock_count - 1U];
}

/* The current thread's identity, as the owner of a mutex. */
static struct thread *
self_thread(void)
{
	return (struct thread *)(uintptr_t)pthread_self();
}

/* Stand-ins for what power-well.c calls outside the file. */
void
kern_logf(const char *format, ...)
{
	char text[256];
	va_list list;

	va_start(list, format);
	vsnprintf(text, sizeof(text), format, list);
	va_end(list);
	if (__atomic_fetch_add(&log_count, 1U, __ATOMIC_RELAXED) == 0U)
		memcpy(log_first, text, sizeof(log_first));
}

void
kern_logf_debug(enum kern_log_class log_class, const char *format, ...)
{
	char text[256];
	va_list list;

	(void)log_class;
	va_start(list, format);
	vsnprintf(text, sizeof(text), format, list);
	va_end(list);
	if (__atomic_fetch_add(&log_count, 1U, __ATOMIC_RELAXED) == 0U)
		memcpy(log_first, text, sizeof(log_first));
}

void
spin_init(struct spinlock *lock, enum lock_rank rank, const char *name)
{
	(void)rank;
	(void)name;
	(void)lock_find(lock, 1);
}

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	pthread_mutex_lock(lock_find(lock, 0));
	return 1UL;
}

void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long enabled)
{
	(void)enabled;
	pthread_mutex_unlock(lock_find(lock, 0));
}

int
mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name)
{
	(void)rank;
	(void)name;
	(void)lock_find(mutex, 1);
	mutex->owner = NULL;
	mutex->locked = 0U;
	return 0;
}

void
mutex_lock(struct mutex *mutex)
{
	pthread_mutex_lock(lock_find(mutex, 0));
	__atomic_store_n(&mutex->owner, self_thread(), __ATOMIC_RELAXED);
}

int
mutex_owned(struct mutex *mutex)
{
	return __atomic_load_n(&mutex->owner, __ATOMIC_RELAXED) == self_thread();
}

void
mutex_unlock(struct mutex *mutex)
{
	/* Only the owner lets it go; another's unlock is counted and ignored. */
	if (!mutex_owned(mutex)) {
		__atomic_fetch_add(&unowned_unlocks, 1U, __ATOMIC_RELAXED);
		return;
	}
	__atomic_store_n(&mutex->owner, NULL, __ATOMIC_RELAXED);
	pthread_mutex_unlock(lock_find(mutex, 0));
}

/* The model's register word of an offset, or NULL for a register it does not keep. */
static uint32_t *
model_word(uint32_t offset)
{
	if (offset == MODEL_DC_ENABLE)
		return &model_dc;
	if (offset == MODEL_WAKE_CONFIG)
		return &model_wake_config;
	if (offset == MODEL_WAKE_CONTROL)
		return &model_wake_control;
	return NULL;
}

uint32_t
drv_xe_mmio_read32(const struct xe_mmio *mmio, uint32_t offset)
{
	uint32_t *word;

	(void)mmio;
	word = model_word(offset);
	if (word == NULL)
		return 0U;
	return __atomic_load_n(word, __ATOMIC_SEQ_CST);
}

void
drv_xe_mmio_write32(const struct xe_mmio *mmio, uint32_t offset, uint32_t value)
{
	uint32_t *word;

	(void)mmio;
	word = model_word(offset);
	if (word == NULL)
		return;

	/* The DC enable word takes a while to change, so a writer that runs outside the lock is overtaken. */
	if (offset == MODEL_DC_ENABLE) {
		usleep(MODEL_DC_WRITE_US);
		__atomic_fetch_add(&model_dc_writes, 1U, __ATOMIC_RELAXED);
	}

	/* The DMC acknowledges the wake lock at once. */
	if (offset == MODEL_WAKE_CONTROL) {
		if ((value & XE_DE_WAKE_REQUEST) != 0U)
			value |= XE_DE_WAKE_ACK;
		else
			value &= ~XE_DE_WAKE_ACK;
	}
	__atomic_store_n(word, value, __ATOMIC_SEQ_CST);
}

int
drv_xe_mmio_wait32(const struct xe_mmio *mmio, uint32_t offset, uint32_t mask, uint32_t expected, unsigned timeout_us, int may_sleep, uint32_t *last)
{
	uint32_t value;

	(void)timeout_us;
	(void)may_sleep;
	value = drv_xe_mmio_read32(mmio, offset);
	if (last != NULL)
		*last = value;
	if ((value & mask) == expected)
		return 0;
	return -1;
}

/* One row of the decision table. */
struct decide_row {
	const char *what;
	uint32_t holders;
	unsigned holder;
	int get;
	uint32_t allowed;
	int action;
	uint32_t next;
};

#define BIT(holder)	(1U << (holder))

static const struct decide_row decide_rows[] = {
	/* A get. */
	{ "first get writes off", 0U, XE_DC_START, 1, 0U, XE_DC_WRITE_OFF, BIT(XE_DC_START) },
	{ "first get writes off (state allowed)", 0U, XE_DC_PROBE, 1, 2U, XE_DC_WRITE_OFF, BIT(XE_DC_PROBE) },
	{ "second get writes nothing", BIT(XE_DC_START), XE_DC_PROBE, 1, 2U, XE_DC_NOTHING, BIT(XE_DC_START) | BIT(XE_DC_PROBE) },
	{ "third get writes nothing", BIT(XE_DC_START) | BIT(XE_DC_PROBE), XE_DC_CDCLK, 1, 0U, XE_DC_NOTHING, BIT(XE_DC_START) | BIT(XE_DC_PROBE) | BIT(XE_DC_CDCLK) },
	{ "last holder's get", BIT(XE_DC_LIT), XE_DC_GONE, 1, 2U, XE_DC_NOTHING, BIT(XE_DC_LIT) | BIT(XE_DC_GONE) },

	/* A put. */
	{ "last put writes allowed", BIT(XE_DC_PROBE), XE_DC_PROBE, 0, 2U, XE_DC_WRITE_ALLOWED, 0U },
	{ "last put writes allowed (DC5 and DC6)", BIT(XE_DC_LIT), XE_DC_LIT, 0, 3U, XE_DC_WRITE_ALLOWED, 0U },
	{ "last put with nothing allowed writes nothing", BIT(XE_DC_PROBE), XE_DC_PROBE, 0, 0U, XE_DC_NOTHING, 0U },
	{ "put with a holder left writes nothing", BIT(XE_DC_PROBE) | BIT(XE_DC_CDCLK), XE_DC_PROBE, 0, 2U, XE_DC_NOTHING, BIT(XE_DC_CDCLK) },
	{ "put of the other holder writes nothing", BIT(XE_DC_PROBE) | BIT(XE_DC_CDCLK), XE_DC_CDCLK, 0, 2U, XE_DC_NOTHING, BIT(XE_DC_PROBE) },
	{ "put of the gone holder's peer", BIT(XE_DC_GONE) | BIT(XE_DC_START), XE_DC_START, 0, 2U, XE_DC_NOTHING, BIT(XE_DC_GONE) },

	/* Misuse changes nothing. */
	{ "second get by one holder", BIT(XE_DC_PROBE), XE_DC_PROBE, 1, 2U, XE_DC_MISUSE, BIT(XE_DC_PROBE) },
	{ "second get by one holder among others", BIT(XE_DC_START) | BIT(XE_DC_LIT), XE_DC_LIT, 1, 0U, XE_DC_MISUSE, BIT(XE_DC_START) | BIT(XE_DC_LIT) },
	{ "put by no holder with none held", 0U, XE_DC_PROBE, 0, 2U, XE_DC_MISUSE, 0U },
	{ "put by a holder that holds nothing", BIT(XE_DC_START), XE_DC_PROBE, 0, 2U, XE_DC_MISUSE, BIT(XE_DC_START) },
	{ "second put by one holder", BIT(XE_DC_START), XE_DC_PROBE, 0, 0U, XE_DC_MISUSE, BIT(XE_DC_START) },
	{ "get by a holder out of range", 0U, XE_DC_HOLDERS, 1, 2U, XE_DC_MISUSE, 0U },
	{ "get by a holder far out of range", BIT(XE_DC_START), 32U, 1, 2U, XE_DC_MISUSE, BIT(XE_DC_START) },
	{ "put by a holder out of range", BIT(XE_DC_START), XE_DC_HOLDERS, 0, 2U, XE_DC_MISUSE, BIT(XE_DC_START) },
	{ "put by a holder out of range (all bits)", 0xffffffffU, 0xffffffffU, 0, 2U, XE_DC_MISUSE, 0xffffffffU }
};

/* Checks every row of the decision table, and each holder's get and put in turn. */
static void
test_decide(void)
{
	char what[128];
	uint32_t next;
	unsigned count;
	unsigned index;
	unsigned holder;
	int action;

	/* The rows. */
	count = (unsigned)(sizeof(decide_rows) / sizeof(decide_rows[0]));
	for (index = 0U; index < count; index++) {
		next = 0xdeadbeefU;
		action = drv_xe_de_dc_decide(decide_rows[index].holders, decide_rows[index].holder, decide_rows[index].get, decide_rows[index].allowed, &next);
		snprintf(what, sizeof(what), "decide: %s (action %d want %d)", decide_rows[index].what, action, decide_rows[index].action);
		check(action == decide_rows[index].action, what);
		snprintf(what, sizeof(what), "decide: %s (next 0x%x want 0x%x)", decide_rows[index].what, (unsigned)next, (unsigned)decide_rows[index].next);
		check(next == decide_rows[index].next, what);
	}

	/* Every holder alone: a get writes off, the same holder's second get is misuse, its put writes the allowed states, a second put is misuse. */
	for (holder = 0U; holder < XE_DC_HOLDERS; holder++) {
		action = drv_xe_de_dc_decide(0U, holder, 1, 2U, &next);
		check(action == XE_DC_WRITE_OFF && next == BIT(holder), "decide: each holder's first get");
		action = drv_xe_de_dc_decide(next, holder, 1, 2U, &next);
		check(action == XE_DC_MISUSE && next == BIT(holder), "decide: each holder's second get");
		action = drv_xe_de_dc_decide(next, holder, 0, 2U, &next);
		check(action == XE_DC_WRITE_ALLOWED && next == 0U, "decide: each holder's put");
		action = drv_xe_de_dc_decide(next, holder, 0, 2U, &next);
		check(action == XE_DC_MISUSE && next == 0U, "decide: each holder's second put");
	}

	/* All the holders at once: only the first get writes, only the last put writes. */
	next = 0U;
	for (holder = 0U; holder < XE_DC_HOLDERS; holder++) {
		action = drv_xe_de_dc_decide(next, holder, 1, 2U, &next);
		check(action == ((holder == 0U) ? XE_DC_WRITE_OFF : XE_DC_NOTHING), "decide: all holders get");
	}
	for (holder = 0U; holder < XE_DC_HOLDERS; holder++) {
		action = drv_xe_de_dc_decide(next, holder, 0, 2U, &next);
		check(action == ((holder == XE_DC_HOLDERS - 1U) ? XE_DC_WRITE_ALLOWED : XE_DC_NOTHING), "decide: all holders put");
	}
	check(next == 0U, "decide: all holders put leaves none");
}

/* The device the calls run on, shared by the threads of a run. */
static struct xe_mmio test_mmio;
static struct xe_de_power test_power;
static struct xe_de test_de;
static unsigned test_wake;

/* What the race saw: the holders that found a DC state enabled or the wake lock on, and how many samples ran. */
static unsigned violations_dc;
static unsigned violations_wake;
static unsigned samples;

/* Starts a device the way the display's attach and the native start do, ending with the allowed states enabled. */
static void
device_start(
	unsigned wake_supported)
{
	/* The firmware left DC6 enabled; the wake lock is the driver's. */
	model_dc = XE_DE_DC_UPTO_DC6;
	model_wake_config = 0U;
	model_wake_control = 0U;
	model_dc_writes = 0U;
	lock_count = 0U;
	unowned_unlocks = 0U;
	log_count = 0U;
	log_first[0] = '\0';
	violations_dc = 0U;
	violations_wake = 0U;
	samples = 0U;
	test_wake = wake_supported;

	/* The power state and its view. */
	memset(&test_power, 0, sizeof(test_power));
	drv_xe_de_power_init(&test_power, &test_mmio, wake_supported);
	drv_xe_de_init(&test_de, &test_mmio, &test_power);

	/* The start holds the states off until the DMC is loaded, then allows DC6 and lets go. */
	drv_xe_de_dc_off_get(&test_de, XE_DC_START);
	drv_xe_de_dc_allow(&test_de, XE_DE_DC_UPTO_DC6);
	drv_xe_de_dc_off_put(&test_de, XE_DC_START);
}

/* Reports whether the model's registers show the states off and the wake lock off (a holder's view). */
static void
sample_held(void)
{
	uint32_t dc;
	uint32_t config;

	dc = __atomic_load_n(&model_dc, __ATOMIC_SEQ_CST) & XE_DE_DC_MASK;
	config = __atomic_load_n(&model_wake_config, __ATOMIC_SEQ_CST) & XE_DE_WAKE_CONFIG_ENABLE;
	__atomic_fetch_add(&samples, 1U, __ATOMIC_RELAXED);
	if (dc != 0U)
		__atomic_fetch_add(&violations_dc, 1U, __ATOMIC_RELAXED);
	if (test_wake != 0U && config != 0U)
		__atomic_fetch_add(&violations_wake, 1U, __ATOMIC_RELAXED);
}

/* One thread of the race: holds the reference as one holder, over and over. */
static void *
race_thread(
	void *argument)
{
	unsigned holder;
	unsigned round;

	holder = (unsigned)(uintptr_t)argument;
	for (round = 0U; round < RACE_ROUNDS; round++) {
		/* A holder holds with the states off and the wake lock off, right after the get and a while later. */
		drv_xe_de_dc_off_get(&test_de, holder);
		sample_held();
		usleep(1U + (round % 3U));
		sample_held();
		drv_xe_de_dc_off_put(&test_de, holder);

		/* A pause that lets the other thread in at another point of the pair. */
		if ((round % 5U) == 0U)
			usleep(2U);
	}
	return NULL;
}

/* Runs the probe and the CD clock against each other, then checks the device's state at rest. */
static void
test_race(
	unsigned wake_supported)
{
	pthread_t threads[2];
	char what[400];
	uint32_t dc;
	uint32_t config;
	unsigned misuse;

	device_start(wake_supported);
	check(__atomic_load_n(&model_dc, __ATOMIC_SEQ_CST) == XE_DE_DC_UPTO_DC6, "race: the start enables DC6");
	pthread_create(&threads[0], NULL, race_thread, (void *)(uintptr_t)XE_DC_PROBE);
	pthread_create(&threads[1], NULL, race_thread, (void *)(uintptr_t)XE_DC_CDCLK);
	pthread_join(threads[0], NULL);
	pthread_join(threads[1], NULL);

	/* While a holder held: no DC state enabled, no wake lock. */
	snprintf(what, sizeof(what), "race (wake %u): a DC state enabled while held: %u of %u samples", wake_supported, violations_dc, samples);
	check(violations_dc == 0U, what);
	snprintf(what, sizeof(what), "race (wake %u): the wake lock on while held: %u of %u samples", wake_supported, violations_wake, samples);
	check(violations_wake == 0U, what);

	/* At rest: the allowed states enabled, the wake lock on where it is used, no holder, no misuse. */
	dc = __atomic_load_n(&model_dc, __ATOMIC_SEQ_CST) & XE_DE_DC_MASK;
	config = __atomic_load_n(&model_wake_config, __ATOMIC_SEQ_CST) & XE_DE_WAKE_CONFIG_ENABLE;
	snprintf(what, sizeof(what), "race (wake %u): at rest the DC bits are 0x%x, want 0x%x", wake_supported, (unsigned)dc, (unsigned)XE_DE_DC_UPTO_DC6);
	check(dc == XE_DE_DC_UPTO_DC6, what);
	check(test_power.dc_enabled == dc, "race: the recorded DC states are the register's");
	check(dc == 0U || wake_supported == 0U || config != 0U, "race: DC enabled while the wake lock is off at rest");
	if (wake_supported != 0U)
		check(config != 0U && test_power.wake_on == 1U, "race: the wake lock is on at rest");
	else
		check(config == 0U && test_power.wake_on == 0U, "race: no wake lock where it is not used");
	check(test_power.dc_holders == 0U, "race: no holder at rest");
	misuse = test_power.dc_misuse;
	snprintf(what, sizeof(what), "race (wake %u): %u calls were misuse", wake_supported, misuse);
	check(misuse == 0U, what);
	snprintf(what, sizeof(what), "race (wake %u): %u unlocks of a lock that was not held", wake_supported, unowned_unlocks);
	check(unowned_unlocks == 0U, what);
	check(test_power.wake_users == 0U && test_power.wake_taken == 0U, "race: no register access holds the wake lock at rest");
	snprintf(what, sizeof(what), "race (wake %u): a message was logged: %s", wake_supported, log_first);
	check(log_count == 0U, what);

	/* Report. */
	printf("race wake %u: %u samples, %u dc violations, %u wake violations, %u misuse, %u enable word writes\n",
	    wake_supported,
	    samples,
	    violations_dc,
	    violations_wake,
	    misuse,
	    model_dc_writes);
}

/* The calls on one thread: which of them write the enable word. */
static void
test_calls(
	unsigned wake_supported)
{
	unsigned writes;

	device_start(wake_supported);
	writes = model_dc_writes;

	/* The first holder writes the states off; the second and later write nothing. */
	drv_xe_de_dc_off_get(&test_de, XE_DC_PROBE);
	check(model_dc_writes > writes && model_dc == 0U, "calls: the first get writes the states off");
	writes = model_dc_writes;
	drv_xe_de_dc_off_get(&test_de, XE_DC_CDCLK);
	check(model_dc_writes == writes, "calls: the second get writes nothing");

	/* The put that leaves a holder writes nothing; the last writes the allowed states. */
	drv_xe_de_dc_off_put(&test_de, XE_DC_PROBE);
	check(model_dc_writes == writes && model_dc == 0U, "calls: a put with a holder left writes nothing");
	drv_xe_de_dc_off_put(&test_de, XE_DC_CDCLK);
	check(model_dc == XE_DE_DC_UPTO_DC6, "calls: the last put enables the allowed states");
	check(wake_supported == 0U || (model_wake_config & XE_DE_WAKE_CONFIG_ENABLE) != 0U, "calls: the last put switches the wake lock on");

	/* A holder that held already, one that held nothing and one out of the list change nothing and are counted. */
	writes = model_dc_writes;
	drv_xe_de_dc_off_get(&test_de, XE_DC_LIT);
	drv_xe_de_dc_off_get(&test_de, XE_DC_LIT);
	check(test_power.dc_misuse == 1U && test_power.dc_holders == (1U << XE_DC_LIT), "calls: a second get by one holder is misuse");
	drv_xe_de_dc_off_put(&test_de, XE_DC_GONE);
	drv_xe_de_dc_off_put(&test_de, XE_DC_HOLDERS);
	check(test_power.dc_misuse == 3U && test_power.dc_holders == (1U << XE_DC_LIT), "calls: a put by a holder that holds nothing is misuse");
	drv_xe_de_dc_off_put(&test_de, XE_DC_LIT);
	check(model_dc == XE_DE_DC_UPTO_DC6 && test_power.dc_holders == 0U, "calls: the holder that held lets the states back after misuse");
	check(log_count == 1U, "calls: only the first misuse is logged");
	check(unowned_unlocks == 0U, "calls: every unlock is the owner's");
}

/* The sleep's DC9 on one thread: held by the sleep alone, refused with another holder, and the holders' calls while it is entered. */
static void
test_dc9(
	unsigned wake_supported)
{
	unsigned writes;

	device_start(wake_supported);

	/* Another holder besides the sleep: DC9 is refused and nothing is written. */
	drv_xe_de_dc_off_get(&test_de, XE_DC_SLEEP);
	drv_xe_de_dc_off_get(&test_de, XE_DC_PROBE);
	writes = model_dc_writes;
	check(drv_xe_de_enter_dc9(&test_de) == EBUSY, "dc9: refused with another holder");
	check(model_dc_writes == writes && test_power.dc9 == 0U, "dc9: a refusal writes nothing");
	drv_xe_de_dc_off_put(&test_de, XE_DC_PROBE);

	/* The sleep alone: DC9 is written, the allowed states are not. */
	check(drv_xe_de_enter_dc9(&test_de) == 0, "dc9: entered by the sleep alone");
	check((model_dc & XE_DE_DC_MASK) == XE_DE_DC_DC9 && test_power.dc9 == 1U, "dc9: only DC9 is enabled");

	/* A holder's get and put while DC9 is entered are misuse and write nothing. */
	writes = model_dc_writes;
	drv_xe_de_dc_off_get(&test_de, XE_DC_CDCLK);
	drv_xe_de_dc_off_put(&test_de, XE_DC_SLEEP);
	check(test_power.dc_misuse == 2U && test_power.dc_holders == (1U << XE_DC_SLEEP), "dc9: a get and a put are misuse");
	check(model_dc_writes == writes, "dc9: misuse writes nothing");

	/* Leaving DC9 keeps the sleep; its put enables the allowed states. */
	check(drv_xe_de_leave_dc9(&test_de) == 0 && test_power.dc9 == 0U, "dc9: left");
	check((model_dc & XE_DE_DC_MASK) == 0U && test_power.dc_holders == (1U << XE_DC_SLEEP), "dc9: left with the sleep held");
	drv_xe_de_dc_off_put(&test_de, XE_DC_SLEEP);
	check((model_dc & XE_DE_DC_MASK) == XE_DE_DC_UPTO_DC6, "dc9: the put enables the allowed states");
	check(unowned_unlocks == 0U, "dc9: every unlock is the owner's");
}

/* The traits of a view: the power state's at the time the view is made, and a view without a power state's own. */
static void
test_traits(void)
{
	struct xe_de view;
	struct xe_de bare;

	/* A power state starts with no trait, and so does a view made from it. */
	device_start(0U);
	check(test_power.traits == 0U, "traits: the power state starts with none");
	check(drv_xe_de_traits(&test_de) == 0U, "traits: a view of a fresh power state has none");

	/* The traits named in the power state reach the views made after it. */
	drv_xe_de_power_traits_set(&test_power, 0x21U);
	drv_xe_de_init(&view, &test_mmio, &test_power);
	check(drv_xe_de_traits(&view) == 0x21U, "traits: a new view copies the power state's");

	/* A view without a power state has none until it is named. */
	drv_xe_de_init(&bare, &test_mmio, NULL);
	check(drv_xe_de_traits(&bare) == 0U, "traits: a view without a power state has none");
	drv_xe_de_traits_set(&bare, 0x5U);
	check(drv_xe_de_traits(&bare) == 0x5U, "traits: a view without a power state takes the traits it is given");
}

/* The PHY latch: nothing is written without the trait, and the DC states' bits are kept either way. */
static void
test_phy_hold(void)
{
	uint32_t latch;
	unsigned writes;

	latch = XE_DE_DC_HOLD_PHY | XE_DE_DC_HOLD_PHY_CLKREQ;

	/* Display 20 has no latch: nothing is written, hold or not. */
	device_start(0U);
	writes = model_dc_writes;
	drv_xe_de_phy_hold(&test_de, 1);
	check(model_dc_writes == writes && model_dc == XE_DE_DC_UPTO_DC6, "phy hold: display 20 writes nothing to hold");
	drv_xe_de_phy_hold(&test_de, 0);
	check(model_dc_writes == writes && model_dc == XE_DE_DC_UPTO_DC6, "phy hold: display 20 writes nothing to let go");

	/* A display with the trait sets both bits to hold and clears them to let go, keeping the DC state bits. */
	device_start(0U);
	drv_xe_de_traits_set(&test_de, XE_DISPLAY_HOLD_PHY);
	model_dc = 0x2U;
	drv_xe_de_phy_hold(&test_de, 1);
	check(model_dc == (0x2U | latch), "phy hold: the latch bits are set and the DC bits kept");
	check((model_dc & (1U << 20)) != 0U && (model_dc & (1U << 21)) != 0U, "phy hold: bits 20 and 21 are the latch");
	drv_xe_de_phy_hold(&test_de, 0);
	check(model_dc == 0x2U, "phy hold: the latch bits are cleared and the DC bits kept");
	check(unowned_unlocks == 0U, "phy hold: every unlock is the owner's");
}

int
main(void)
{
	memset(&test_mmio, 0, sizeof(test_mmio));

	test_decide();
	test_traits();
	test_phy_hold();
	test_calls(0U);
	test_calls(1U);
	test_dc9(0U);
	test_dc9(1U);
	test_race(0U);
	test_race(1U);

	printf("%u checks, %u failures\n", checks, failures);
	if (failures != 0U) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
