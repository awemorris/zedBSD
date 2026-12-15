/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x register access.
 *
 * Declared in mt792x-hw.h.
 *
 * Every access names a logical address.  drv_mt792x_remap_translate() says
 * how to reach it: a direct or fixed address is one load or store of the
 * mapped BAR, and an address behind the L1 window first selects the window
 * through the remap register.  An address behind the L2 window also writes
 * the second register with the whole address.  The remap register and the
 * window it opens are shared by every access, so the selection and the
 * access that follows it are made under one spin lock.  A layout that
 * restores the remap register puts it back to the value it held before the
 * access, still under the lock.  An address no rule covers is not accessed.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include <drivers/kapi/atomic.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/lock.h>

#include "mt792x-hw.h"
#include "mt792x-remap.h"

/* What a read returns when the address is refused or the window fails. */
#define MT792X_MMIO_ABSENT 0xffffffffU

/* The step between two reads of a polled register, in microseconds. */
#define MT792X_MMIO_POLL_STEP_US 10U

/*
 * A poll whose timeout is longer than this sleeps between reads instead of
 * spinning, in microseconds.
 */
#define MT792X_MMIO_SLEEP_ABOVE_US 1000U

/* How often the log reports refused addresses, in milliseconds. */
#define MT792X_MMIO_REFUSAL_LOG_MS 1000U

static int mmio_plan(struct mt792x_mmio *mmio, uint32_t address, struct mt792x_remap_result *plan);
static int mmio_l1_select(struct mt792x_mmio *mmio, const struct mt792x_remap_result *plan);
static int mmio_window_open(struct mt792x_mmio *mmio, const struct mt792x_remap_result *plan, uint32_t *saved);
static int mmio_window_close(struct mt792x_mmio *mmio, const struct mt792x_remap_result *plan, uint32_t saved);
static int mmio_window_remapped(const struct mt792x_remap_result *plan);
static void mmio_restore_note(struct mt792x_mmio *mmio, int report);
static uint32_t mmio_raw_read(const struct mt792x_mmio *mmio, uint32_t bar_offset);
static void mmio_raw_write(const struct mt792x_mmio *mmio, uint32_t bar_offset, uint32_t value);
static void mmio_refusal_note(struct mt792x_mmio *mmio, uint32_t address, int error);
static uint64_t mmio_ticks_for_us(uint64_t frequency, uint32_t microseconds);
static void mmio_spin_ticks(uint64_t ticks);

/*
 * Binds the MMIO state to a mapped BAR and a layout.
 *
 * The layout's BAR size must fit the mapping, the L1 remap register must be
 * inside the BAR, and the platform must have a counter to time the polls.
 */
int
drv_mt792x_mmio_init(
	struct mt792x_mmio *mmio,
	volatile void *base,
	size_t size,
	const struct mt792x_remap_layout *layout)
{
	uint64_t counter;
	uint64_t frequency;
	int counted;

	/* Refuses a missing argument. */
	if (mmio == NULL)
		return EINVAL;
	if (base == NULL)
		return EINVAL;
	if (layout == NULL)
		return EINVAL;

	/* Refuses a mapping smaller than the registers the layout reaches. */
	if (layout->bar_size < 4U)
		return EINVAL;
	if (size < layout->bar_size)
		return EINVAL;

	/* Refuses an L1 remap register that is not inside the mapping. */
	if (layout->l1_register != 0U) {
		if (layout->l1_register > layout->bar_size - 4U)
			return EINVAL;
	}

	/* Refuses a platform whose polls could not be timed. */
	counted = kern_rtc_read_counter(&counter, &frequency);
	if (counted == 0)
		return ENOTSUP;
	if (frequency == 0U)
		return ENOTSUP;

	/* Starts with no remap selected and no refusal reported. */
	kern_memset(mmio, 0, sizeof(*mmio));
	mmio->base = (volatile uint8_t *)base;
	mmio->size = size;
	mmio->remap = layout;
	spin_init(&mmio->lock, LOCK_RANK_DEVICE, "MT792x MMIO");

	/* Succeeded: the registers are reachable. */
	return 0;
}

/*
 * Reads one 32-bit logical register.
 *
 * A refused address, or a window that cannot be selected, reads as all ones
 * like an absent device.
 */
uint32_t
drv_mt792x_mmio_read32(
	struct mt792x_mmio *mmio,
	uint32_t address)
{
	struct mt792x_remap_result plan;
	unsigned long enabled;
	uint32_t saved;
	uint32_t value;
	int report;
	int error;

	/* Works out how the address is reached; a refused one is absent. */
	error = mmio_plan(mmio, address, &plan);
	if (error != 0)
		return MT792X_MMIO_ABSENT;

	/* A direct or fixed address is one load, which needs no lock. */
	if (mmio_window_remapped(&plan) == 0) {
		value = mmio_raw_read(mmio, plan.bar_offset);
		return value;
	}

	/* Selects the window, loads from it and puts the selection back under one lock. */
	enabled = spin_lock_irqsave(&mmio->lock);

	value = MT792X_MMIO_ABSENT;
	saved = 0U;
	error = mmio_window_open(mmio, &plan, &saved);
	if (error == 0)
		value = mmio_raw_read(mmio, plan.bar_offset);
	report = mmio_window_close(mmio, &plan, saved);

	spin_unlock_irqrestore(&mmio->lock, enabled);

	/* Reports the first restored selection and a window that could not be selected. */
	mmio_restore_note(mmio, report);
	if (error != 0)
		mmio_refusal_note(mmio, address, error);

	/* Succeeded (or absent): the register's value. */
	return value;
}

/*
 * Writes one 32-bit logical register.
 *
 * A refused address, or a window that cannot be selected, is not written.
 */
void
drv_mt792x_mmio_write32(
	struct mt792x_mmio *mmio,
	uint32_t address,
	uint32_t value)
{
	struct mt792x_remap_result plan;
	unsigned long enabled;
	uint32_t saved;
	int report;
	int error;

	/* Works out how the address is reached; a refused one is not written. */
	error = mmio_plan(mmio, address, &plan);
	if (error != 0)
		return;

	/* A direct or fixed address is one store, which needs no lock. */
	if (mmio_window_remapped(&plan) == 0) {
		mmio_raw_write(mmio, plan.bar_offset, value);
		return;
	}

	/* Selects the window, stores into it and puts the selection back under one lock. */
	enabled = spin_lock_irqsave(&mmio->lock);

	saved = 0U;
	error = mmio_window_open(mmio, &plan, &saved);
	if (error == 0)
		mmio_raw_write(mmio, plan.bar_offset, value);
	report = mmio_window_close(mmio, &plan, saved);

	spin_unlock_irqrestore(&mmio->lock, enabled);

	/* Reports the first restored selection and a window that could not be selected. */
	mmio_restore_note(mmio, report);
	if (error != 0)
		mmio_refusal_note(mmio, address, error);
}

/*
 * Clears and then sets bits of one 32-bit logical register.
 *
 * The load and the store of an address behind the L1 window are made in one
 * critical section, so no other access moves the window between them.
 */
void
drv_mt792x_mmio_rmw32(
	struct mt792x_mmio *mmio,
	uint32_t address,
	uint32_t clear,
	uint32_t set)
{
	struct mt792x_remap_result plan;
	unsigned long enabled;
	uint32_t saved;
	uint32_t value;
	int report;
	int error;

	/* Works out how the address is reached; a refused one is not written. */
	error = mmio_plan(mmio, address, &plan);
	if (error != 0)
		return;

	/* A direct or fixed address needs no window. */
	if (mmio_window_remapped(&plan) == 0) {
		value = mmio_raw_read(mmio, plan.bar_offset);
		value = (value & ~clear) | set;
		mmio_raw_write(mmio, plan.bar_offset, value);
		return;
	}

	/* Selects the window, then loads, stores and puts the selection back under one lock. */
	enabled = spin_lock_irqsave(&mmio->lock);

	saved = 0U;
	error = mmio_window_open(mmio, &plan, &saved);
	if (error == 0) {
		value = mmio_raw_read(mmio, plan.bar_offset);
		value = (value & ~clear) | set;
		mmio_raw_write(mmio, plan.bar_offset, value);
	}
	report = mmio_window_close(mmio, &plan, saved);

	spin_unlock_irqrestore(&mmio->lock, enabled);

	/* Reports the first restored selection and a window that could not be selected. */
	mmio_restore_note(mmio, report);
	if (error != 0)
		mmio_refusal_note(mmio, address, error);
}

/*
 * Waits until (register & mask) == value.
 *
 * The register is read every 10 microseconds up to timeout_us.  A timeout
 * above 1000 microseconds sleeps between the reads, a shorter one spins.
 * The register is always read once, so a timeout of 0 tests it once.
 */
int
drv_mt792x_mmio_poll(
	struct mt792x_mmio *mmio,
	uint32_t address,
	uint32_t mask,
	uint32_t value,
	uint32_t timeout_us)
{
	uint64_t counter;
	uint64_t deadline;
	uint64_t frequency;
	uint64_t step_ticks;
	uint32_t current;
	int counted;
	int sleeps;

	/* Refuses a missing state. */
	if (mmio == NULL)
		return EINVAL;

	/* Tests the register before any waiting. */
	current = drv_mt792x_mmio_read32(mmio, address);
	if ((current & mask) == value)
		return 0;

	/* A zero timeout is only the one test. */
	if (timeout_us == 0U)
		return ETIMEDOUT;

	/* Starts the clock of the wait. */
	counted = kern_rtc_read_counter(&counter, &frequency);
	if (counted == 0)
		return ETIMEDOUT;
	if (frequency == 0U)
		return ETIMEDOUT;

	deadline = counter + mmio_ticks_for_us(frequency, timeout_us);
	step_ticks = mmio_ticks_for_us(frequency, MT792X_MMIO_POLL_STEP_US);
	if (step_ticks == 0U)
		step_ticks = 1U;

	sleeps = 0;
	if (timeout_us > MT792X_MMIO_SLEEP_ABOVE_US)
		sleeps = 1;

	/* Reads again every step until the register matches or time is out. */
	for (;;) {
		/* Lets the register change; a long wait gives the CPU away. */
		if (sleeps != 0)
			kern_usleep_range(MT792X_MMIO_POLL_STEP_US, MT792X_MMIO_POLL_STEP_US * 10U);
		else
			mmio_spin_ticks(step_ticks);

		current = drv_mt792x_mmio_read32(mmio, address);
		if ((current & mask) == value)
			return 0;

		counted = kern_rtc_read_counter(&counter, &frequency);
		if (counted == 0)
			return ETIMEDOUT;

		/* The deadline has passed (a wrapped counter still compares right). */
		if ((int64_t)(counter - deadline) >= 0)
			return ETIMEDOUT;
	}
}

/* Plans the access to one address, and notes a refusal. */
static int
mmio_plan(
	struct mt792x_mmio *mmio,
	uint32_t address,
	struct mt792x_remap_result *plan)
{
	int error;

	/* Refuses a state that was never bound to a mapping. */
	if (mmio == NULL)
		return EINVAL;
	if (mmio->base == NULL)
		return EINVAL;

	/* Asks the translation how the address is reached. */
	error = drv_mt792x_remap_translate(mmio->remap, address, plan);
	if (error != 0) {
		mmio_refusal_note(mmio, address, error);
		return error;
	}

	/* Succeeded: the plan says how to reach the address. */
	return 0;
}

/*
 * Selects the L1 window a plan needs.
 *
 * The remap register is written only when the cached selection differs, and
 * read back to confirm that the chip took it.  The caller holds the lock.
 */
static int
mmio_l1_select(
	struct mt792x_mmio *mmio,
	const struct mt792x_remap_result *plan)
{
	uint32_t current;
	uint32_t selected;

	/* The cached selection is already the one needed. */
	if (mmio->l1_valid != 0U) {
		if (mmio->l1_cached == plan->remap_value)
			return 0;
	}

	/* The cache no longer says what the register holds. */
	mmio->l1_valid = 0U;

	/* Writes the window's address bits into their field, keeping the rest. */
	current = mmio_raw_read(mmio, plan->remap_register);
	current = (current & ~plan->remap_mask) | plan->remap_value;
	mmio_raw_write(mmio, plan->remap_register, current);

	/* Reads the register back; the chip must have taken the field. */
	selected = mmio_raw_read(mmio, plan->remap_register);
	if ((selected & plan->remap_mask) != plan->remap_value)
		return EIO;

	/* Remembers the selection so the next access skips the write. */
	mmio->l1_cached = plan->remap_value;
	mmio->l1_valid = 1U;

	/* Succeeded: the window shows the addresses of the plan. */
	return 0;
}

/* Tells whether a plan goes through the remap window (L1 or L2). */
static int
mmio_window_remapped(
	const struct mt792x_remap_result *plan)
{
	/* Only the two remapped kinds need the window and the lock. */
	if (plan->kind == MT792X_REMAP_L1)
		return 1;
	if (plan->kind == MT792X_REMAP_L2)
		return 1;

	/* A direct or fixed address is reached by one load or store. */
	return 0;
}

/*
 * Opens the window a remapped plan needs.
 *
 * A layout that restores the remap register reads it first (saved), writes
 * the window's field, reads it back to confirm the chip took it, and caches
 * nothing; the other layouts select through the cache.  An L2 plan then
 * writes the whole address into the second register (which is never read
 * or restored) and reads the remap register to push the write out.  The
 * caller holds the lock and calls mmio_window_close() whether or not this
 * succeeded.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/pci.c (mt7925_reg_map_l1, mt7925_reg_map_l2).
 */
static int
mmio_window_open(
	struct mt792x_mmio *mmio,
	const struct mt792x_remap_result *plan,
	uint32_t *saved)
{
	uint32_t current;
	uint32_t selected;
	int error;

	/* A layout that does not restore selects through the cache. */
	if (mmio->remap->l1_restore == 0U) {
		error = mmio_l1_select(mmio, plan);
	} else {
		/* Remembers what the register held, then writes the window's field. */
		current = mmio_raw_read(mmio, plan->remap_register);
		*saved = current;
		mmio->l1_valid = 0U;

		current = (current & ~plan->remap_mask) | plan->remap_value;
		mmio_raw_write(mmio, plan->remap_register, current);

		/* Reads the register back; the chip must have taken the field. */
		selected = mmio_raw_read(mmio, plan->remap_register);
		if (mmio->restore_logged == 0U)
			mmio->restore_selected = selected;
		error = 0;
		if ((selected & plan->remap_mask) != plan->remap_value)
			error = EIO;
	}
	if (error != 0)
		return error;

	/* An L2 plan names the whole address in the second register. */
	if (plan->kind == MT792X_REMAP_L2) {
		mmio_raw_write(mmio, plan->second_register, plan->second_value);
		(void)mmio_raw_read(mmio, plan->remap_register);
		mmio->l2_accesses++;
	}

	/* Succeeded: the window shows the address of the plan. */
	return 0;
}

/*
 * Puts the remap register back to the value saved by mmio_window_open().
 *
 * Only a layout that restores does anything.  The first restore of a
 * controller reads the register once more and keeps what it saw, and the
 * return value 1 asks the caller to report it once the lock is dropped.
 */
static int
mmio_window_close(
	struct mt792x_mmio *mmio,
	const struct mt792x_remap_result *plan,
	uint32_t saved)
{
	/* The other layouts keep their selection cached. */
	if (mmio->remap->l1_restore == 0U)
		return 0;

	/* Writes the value back; the second register is not restored. */
	mmio_raw_write(mmio, plan->remap_register, saved);

	/* Keeps the first restore for the log. */
	if (mmio->restore_logged != 0U)
		return 0;

	mmio->restore_logged = 1U;
	mmio->restore_before = saved;
	mmio->restore_after = mmio_raw_read(mmio, plan->remap_register);

	/* Asks for the report. */
	return 1;
}

/* Logs the first restore of the remap register, once the lock is dropped. */
static void
mmio_restore_note(
	struct mt792x_mmio *mmio,
	int report)
{
	/* Only the access that made the first restore reports it. */
	if (report == 0)
		return;

	kern_logf("mt792x: remap register restored before 0x%08x selected 0x%08x after 0x%08x\n",
		  mmio->restore_before, mmio->restore_selected, mmio->restore_after);
}

/* Loads one 32-bit register at a BAR offset the translation validated. */
static uint32_t
mmio_raw_read(
	const struct mt792x_mmio *mmio,
	uint32_t bar_offset)
{
	uint32_t value;

	/* Loads from the mapping. */
	value = kern_mmio_read32(mmio->base + bar_offset);

	/* The register's value. */
	return value;
}

/* Stores one 32-bit register at a BAR offset the translation validated. */
static void
mmio_raw_write(
	const struct mt792x_mmio *mmio,
	uint32_t bar_offset,
	uint32_t value)
{
	/* Stores into the mapping. */
	kern_mmio_write32(mmio->base + bar_offset, value);
}

/*
 * Counts a refused address and logs it at most once a second.
 *
 * The log line names the address and how many accesses were refused so far.
 */
static void
mmio_refusal_note(
	struct mt792x_mmio *mmio,
	uint32_t address,
	int error)
{
	unsigned long enabled;
	uint64_t interval;
	uint64_t now;
	uint32_t count;
	int report;

	/* Takes the time before the lock; the clock needs none. */
	now = clock_ticks();
	interval = kern_ms_to_ticks(MT792X_MMIO_REFUSAL_LOG_MS);

	/* Counts the refusal and decides whether this one is reported. */
	enabled = spin_lock_irqsave(&mmio->lock);

	mmio->refusal_count++;
	count = mmio->refusal_count;
	report = 0;
	if (mmio->refusal_logged == 0U) {
		report = 1;
	} else if (now - mmio->refusal_log_ticks >= interval) {
		report = 1;
	}
	if (report != 0) {
		mmio->refusal_logged = 1U;
		mmio->refusal_log_ticks = now;
	}

	spin_unlock_irqrestore(&mmio->lock, enabled);

	/* Reports the refusal. */
	if (report != 0)
		kern_logf("mt792x: register 0x%08x not accessed error=%d refused=%u\n", address, error, count);
}

/* Converts microseconds to counter ticks, rounding up. */
static uint64_t
mmio_ticks_for_us(
	uint64_t frequency,
	uint32_t microseconds)
{
	uint64_t part;
	uint64_t whole;

	/* Splits off whole seconds so the product stays small. */
	whole = microseconds / 1000000U;
	part = microseconds % 1000000U;

	/* The ticks of the whole seconds plus the rounded-up rest. */
	return whole * frequency + (part * frequency + 999999U) / 1000000U;
}

/* Spins for a number of counter ticks. */
static void
mmio_spin_ticks(
	uint64_t ticks)
{
	uint64_t counter;
	uint64_t frequency;
	uint64_t start;
	int counted;

	/* Reads where the spin starts. */
	counted = kern_rtc_read_counter(&start, &frequency);
	if (counted == 0)
		return;

	/* Spins until the counter has advanced by the requested ticks. */
	for (;;) {
		atomic_spin_hint();

		counted = kern_rtc_read_counter(&counter, &frequency);
		if (counted == 0)
			return;
		if (counter - start >= ticks)
			return;
	}
}
