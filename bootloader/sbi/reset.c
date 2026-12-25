/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Restarting and powering off the machine.
 *
 * QEMU's virt machine has a finisher register that does both.  The
 * Moonphaser SoC has no reset of the whole chip, so a reboot sends every
 * hart back to the boot ROM: the other harts first, then hart 0, which alone
 * resets the SD controller and reloads the image.  Nothing resets the GPU or
 * the Ethernet, whose DMA cannot be cut safely, so those must be quiet before
 * a reboot; the machine cannot power itself off.
 */

#include "sbi.h"

/*
 * The codes of the virt machine's finisher.
 *
 * Values referenced: QEMU 10.0 hw/misc/sifive_test (the power-off and reset
 * codes of the "sifive,test0" device).
 */
#define RESET_TEST_POWEROFF		0x5555U
#define RESET_TEST_REBOOT		0x7777U

/*
 * The reset control register of the Moonphaser system registers, and the bit
 * of the SD controller in it; a clear bit holds the block in reset.
 *
 * Values referenced: Lumiere GPU repository,
 * boards/soc-mp1-xcku5p/README.md (the SysRegs reset control register).
 */
#define RESET_CONTROL_OFFSET		0x14U
#define RESET_CONTROL_SDIO		0x2U

/* How long the SD controller is held in reset and given to leave it. */
#define RESET_PULSE_US			10U

/* The longest hart 0 waits for the others to leave. */
#define RESET_WAIT_US			100000U

/*
 * The longest a failed hart 0 is waited for while it says why: with a console
 * that takes no byte, each costs 10 ms before it is dropped.
 */
#define RESET_FAILED_WAIT_US		2000000U

/*
 * Nonzero once a hart has taken charge of a reset: later callers only wait to
 * be told.  It lives in .bss, which a restart clears.
 */
static uint32_t reset_claimed;

static int first_hart_reachable(void);
static uint32_t arrived_harts(void);
static void wait_for_departures(void);

/*
 * Tells whether the machine can carry out the reset type.
 */
int
sbi_reset_supported(
	uint32_t type)
{
	/* The finisher does all three. */
	if (sbi_machine.test_base != 0)
		return 1;

	/* The boot ROM path only reboots. */
	if (sbi_machine.sysregs_base != 0 &&
	    sbi_machine.reset_vector != 0 &&
	    type != SBI_RESET_SHUTDOWN)
		return 1;

	/* The machine has no way. */
	return 0;
}

/*
 * Carries out a supported reset type and does not return.  Where the reboot
 * needs a hart 0 that is not there or has stopped for good, it says so and
 * returns the failure to report, with the machine as it was.
 */
long
sbi_reset(
	uint32_t type)
{
	volatile uint32_t *finisher;
	uint32_t code;
	uint32_t expected;
	uint32_t set;
	int claimed;
	int reachable;

	/* The finisher takes the whole machine. */
	if (sbi_machine.test_base != 0) {
		code = RESET_TEST_REBOOT;
		if (type == SBI_RESET_SHUTDOWN)
			code = RESET_TEST_POWEROFF;

		/* Writes the code to the finisher. */
		finisher = (volatile uint32_t *)(uintptr_t)sbi_machine.test_base;
		*finisher = code;

		/* Waits for the machine to go. */
		for (;;)
			__asm__ volatile("wfi" : : : "memory");
	}

	/* Hart 0 alone takes the boot ROM through the reboot. */
	reachable = first_hart_reachable();
	if (!reachable) {
		sbi_uart_puts("SBI: reset: hart 0 cannot take it; no reboot\n");

		/* No hart was asked to leave. */
		return SBI_ERR_FAILED;
	}

	/* One hart takes charge; any other waits for its turn to leave. */
	expected = 0;
	claimed = __atomic_compare_exchange_n(&reset_claimed, &expected, 1U, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
	if (claimed) {
		/* Every hart in the firmware, this one served last, is told to leave. */
		set = arrived_harts();
		sbi_hart_send(set, SBI_REQUEST_RESET);
	}

	/* The reset request takes each hart out of here. */
	for (;;) {
		sbi_hart_serve();

		/* Sleeps until the request comes. */
		__asm__ volatile("wfi" : : : "memory");
	}
}

/*
 * Leaves the firmware for the boot ROM, as each hart does on a reset
 * request.
 *
 * Hart 0 leaves last: it waits for the others, resets the SD controller
 * while no hart can touch it, and jumps.
 */
void
sbi_reset_depart(
	void)
{
	volatile uint32_t *control;
	struct sbi_hart *record;
	uint64_t hart;
	uint32_t held;

	/* Finds which hart is leaving. */
	hart = sbi_hart_current();

	/* No translation and no interrupt from here on. */
	SBI_CSR_CLEAR(SBI_CSR_MSTATUS, SBI_STATUS_MIE);
	SBI_CSR_WRITE(SBI_CSR_MIE, 0);
	SBI_CSR_WRITE(SBI_CSR_SATP, 0);
	__asm__ volatile("sfence.vma" : : : "memory");

	/* The other harts go to the boot ROM's waiting loop. */
	if (hart != 0) {
		record = sbi_hart_record(hart);
		__atomic_fetch_or(&record->flags, SBI_HART_DEPARTED, __ATOMIC_ACQ_REL);
		__asm__ volatile("fence rw, rw" : : : "memory");
		sbi_jump(sbi_machine.reset_vector);
	}

	/* Hart 0 waits for them. */
	wait_for_departures();

	/*
	 * Puts the SD controller alone through reset, as the boot ROM finds it
	 * after power on.
	 */
	control = (volatile uint32_t *)(uintptr_t)(sbi_machine.sysregs_base + RESET_CONTROL_OFFSET);
	held = *control;
	*control = held & ~RESET_CONTROL_SDIO;
	__asm__ volatile("fence iorw, iorw" : : : "memory");
	sbi_timer_wait_us(RESET_PULSE_US);
	*control = held | RESET_CONTROL_SDIO;
	__asm__ volatile("fence iorw, iorw" : : : "memory");
	sbi_timer_wait_us(RESET_PULSE_US);

	/* The boot ROM loads the image again. */
	sbi_jump(sbi_machine.reset_vector);
}

/*
 * Tells whether hart 0 can take a reset request: it must have arrived, and a
 * hart 0 that failed must come to its wait for the reset.
 */
static int
first_hart_reachable(
	void)
{
	const struct sbi_hart *record;
	struct sbi_wait wait;
	uint32_t flags;
	int over;

	/* A hart 0 that never came has nobody to take the reset. */
	record = sbi_hart_record(0);
	flags = __atomic_load_n(&record->flags, __ATOMIC_ACQUIRE);
	if ((flags & SBI_HART_ARRIVED) == 0)
		return 0;

	/* A hart 0 that has not failed answers. */
	if ((flags & SBI_HART_FAILED) == 0)
		return 1;

	/*
	 * A failed one may still be saying why, slowly on a console that is
	 * stuck.  It is waited for until it waits for a reset or has halted;
	 * when the time is up, or the counter stands still, it is taken to have
	 * halted on the way.
	 */
	sbi_timer_wait_begin(&wait, RESET_FAILED_WAIT_US);
	for (;;) {
		flags = __atomic_load_n(&record->flags, __ATOMIC_ACQUIRE);
		if ((flags & (SBI_HART_WAITS_RESET | SBI_HART_HALTED)) != 0)
			break;

		/* Gives up on it. */
		over = sbi_timer_wait_over(&wait);
		if (over)
			break;

		/* Another hart may be waiting for this one meanwhile. */
		sbi_hart_serve();
	}

	/* A hart that halted takes nothing more. */
	if ((flags & SBI_HART_HALTED) != 0)
		return 0;

	/* Nor did one that never came to its wait. */
	if ((flags & SBI_HART_WAITS_RESET) == 0)
		return 0;

	/* Succeeded: it waits for the request. */
	return 1;
}

/* Gives the harts running the firmware, a bit each. */
static uint32_t
arrived_harts(
	void)
{
	uint32_t set;
	uint32_t hart;
	uint32_t flags;

	/* Adds each hart that arrived. */
	set = 0;
	for (hart = 0; hart < SBI_HART_MAX; hart++) {
		flags = __atomic_load_n(&sbi_hart_record(hart)->flags, __ATOMIC_ACQUIRE);
		if ((flags & SBI_HART_ARRIVED) != 0)
			set |= 1U << hart;
	}

	/* Succeeded: the set. */
	return set;
}

/*
 * Waits until every other hart has said it left, and says which did not
 * after a while: an unattended machine that does not come back is worse.
 */
static void
wait_for_departures(
	void)
{
	struct sbi_wait wait;
	uint32_t others;
	uint32_t remaining;
	uint32_t hart;
	uint32_t flags;
	int over;

	/* Takes every hart but hart 0, and starts the time they are given. */
	others = arrived_harts() & ~1U;
	sbi_timer_wait_begin(&wait, RESET_WAIT_US);

	/* Polls the departed flags of the others. */
	for (;;) {
		/* Looks for a hart still here. */
		remaining = 0;
		for (hart = 0; hart < SBI_HART_MAX; hart++) {
			flags = __atomic_load_n(&sbi_hart_record(hart)->flags, __ATOMIC_ACQUIRE);
			if ((others & (1U << hart)) != 0 && (flags & SBI_HART_DEPARTED) == 0)
				remaining |= 1U << hart;
		}

		/* Every other hart has left. */
		if (remaining == 0)
			return;

		/* Gives up when the time is up, or the counter stands still. */
		over = sbi_timer_wait_over(&wait);
		if (over)
			break;
	}

	/* Names the harts still here; the reboot goes on without them. */
	sbi_uart_puts("SBI: reset: harts that did not leave ");
	sbi_uart_puthex(remaining);
	sbi_uart_puts("\n");
}
