/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Fatal error reporting.
 *
 * A driver states a condition it cannot continue from. The kernel
 * records the site and stops the machine; it never returns.
 *
 * The panic policy (what the machine does after a panic, and the small
 * decisions the panic path takes) is read from the boot parameters
 * panic.action=, panic.wait= and panic.test=.  Its pure functions read only
 * their arguments, so the panic path may call them with interrupts
 * disabled and a host test may include the source.
 */

#ifndef KERN_PANIC_H
#define KERN_PANIC_H

#include <stddef.h>
#include <stdint.h>

/* What the machine does after a panic. */
enum kern_panic_action {
	KERN_PANIC_ACTION_UNSET = 0,	/* no policy read yet: the machine halts */
	KERN_PANIC_ACTION_REBOOT,	/* report, wait, then reset (the default) */
	KERN_PANIC_ACTION_HALT		/* report and stay stopped */
};

/* What panic.test= does once its time has come. */
enum kern_panic_test_kind {
	KERN_PANIC_TEST_NONE = 0,	/* no test panic */
	KERN_PANIC_TEST_FATAL,		/* KERN_FATAL() from a kernel thread */
	KERN_PANIC_TEST_FAULT,		/* a load from an unmapped address in a kernel thread */
	KERN_PANIC_TEST_HAL		/* hal_fatal() called directly from a kernel thread */
};

/* The parameters whose value kern_panic_value_check() knows. */
enum kern_panic_parameter {
	KERN_PANIC_PARAMETER_ACTION,	/* panic.action= */
	KERN_PANIC_PARAMETER_WAIT,	/* panic.wait= */
	KERN_PANIC_PARAMETER_TEST	/* panic.test= */
};

/* The wait before the reset when panic.wait= is absent, in seconds. */
#define KERN_PANIC_WAIT_DEFAULT_SECONDS	10U

/* The longest wait panic.wait= gives, in seconds (an hour). */
#define KERN_PANIC_WAIT_MAX_SECONDS	3600U

/* The longest delay panic.test= gives, in seconds (a day, as watchdog.stop=). */
#define KERN_PANIC_TEST_MAX_SECONDS	86400U

/* The address the fault test loads from: unmapped for a kernel thread, and not 0. */
#define KERN_PANIC_TEST_FAULT_ADDRESS	((uintptr_t)0x10U)

/* How many times the panic path may be entered on its own CPU before it only halts. */
#define KERN_PANIC_REENTRY_MAX		4U

/*
 * Bits of kern_panic_policy_read()'s result, one for each parameter that
 * was not used as written.  The parameter keeps its default unless the
 * bit says otherwise.
 */
#define KERN_PANIC_POLICY_BAD_ACTION	0x1U	/* panic.action= malformed or given twice */
#define KERN_PANIC_POLICY_BAD_WAIT	0x2U	/* panic.wait= malformed or given twice */
#define KERN_PANIC_POLICY_CLAMPED_WAIT	0x4U	/* panic.wait= above the maximum: the maximum is used */
#define KERN_PANIC_POLICY_BAD_TEST	0x8U	/* panic.test= malformed, 0, above the maximum or given twice */

/* The policy; every field is set by kern_panic_policy_read(). */
struct kern_panic_policy {
	enum kern_panic_action action;		/* REBOOT or HALT once read */
	uint32_t wait_seconds;			/* 0 .. KERN_PANIC_WAIT_MAX_SECONDS */
	enum kern_panic_test_kind test_kind;	/* NONE unless panic.test= is valid */
	uint32_t test_seconds;			/* 1 .. KERN_PANIC_TEST_MAX_SECONDS, 0 with NONE */
};

/* Where the panic path is, as its own CPU records it. */
enum kern_panic_stage {
	KERN_PANIC_STAGE_NONE = 0,	/* not panicking */
	KERN_PANIC_STAGE_REPORT,	/* recording and printing the report */
	KERN_PANIC_STAGE_HANDED,	/* the HAL prints the report and gives the stop back */
	KERN_PANIC_STAGE_STOP,		/* asking the other CPUs to stop */
	KERN_PANIC_STAGE_WAIT,		/* waiting before the reset */
	KERN_PANIC_STAGE_RESET,		/* inside the platform's reset */
	KERN_PANIC_STAGE_HALTING	/* gone to the halt (panic.action=halt or no reset) */
};

/* What a second entry into the panic path on the panicking CPU does. */
enum kern_panic_reentry {
	KERN_PANIC_REENTRY_CONTINUE_QUIET,	/* print nothing more; stop the others, wait, reset */
	KERN_PANIC_REENTRY_RESET,		/* reset at once */
	KERN_PANIC_REENTRY_HALT,		/* halt this CPU for good */
	KERN_PANIC_REENTRY_TAKE_BACK		/* the HAL's stop goes on as the owner's; any other entry as CONTINUE_QUIET */
};

/*
 * Applies the panic policy: reports a fatal kernel condition, then either
 * waits and resets the machine or stops it, as panic.action= says.
 * Before a console is published a reset is handed to the HAL, which prints
 * the report where its early console shows it and gives the stop to
 * kernel_fatal_handler(), which waits and resets.
 */
__attribute__((noreturn))
void kern_fatal(const char *file, int line, const char *message);

/* States a condition the caller cannot continue from. */
#define KERN_FATAL(message) kern_fatal(__FILE__, __LINE__, (message))

/*
 * Reads the panic policy from the loader's line and keeps it for the
 * kernel's life.
 *
 * Called once by kernel_entry() on the boot CPU, after kern_log_init()
 * and the kmsg=quiet check (so its lines obey a quiet console), and
 * before any other CPU runs.  line is the loader's line or NULL; at most
 * KERN_BOOT_PARAMETERS_STORAGE_SIZE bytes of it are read.
 * Writes one line to the log saying what a panic will do, and one more
 * for each parameter that was not used as written.  Before this call a
 * panic halts the machine.
 */
void
kern_panic_init(
	const char *line);

/*
 * Starts the thread that panics on purpose when panic.test= asks for one.
 *
 * Called once on the boot thread once kernel threads can run.  Returns 0
 * also when no test is asked for, or the error of kthread_create().  The
 * thread is made by the kernel's entry, which can name the thread type; the
 * policy and the thread's body are kept here.
 */
int
kern_panic_test_start(void);

/*
 * Reports whether panic.test= asked for a test panic: 1 or 0.
 */
int
kern_panic_test_pending(void);

/*
 * The body of the thread that panics on purpose: sleeps until the time
 * panic.test= gave, then panics as it asked.  argument is not used.
 * Never returns.
 */
void
kern_panic_test_main(
	void *argument);

/*
 * Stops the machine for an unresolved supervisor fault, or tells the
 * caller to leave the stop to the HAL.
 *
 * vector, pc, address, error_code: as kernel_sys_fault_handler() received
 * them.  Called first thing by kernel_sys_fault_handler(), with
 * interrupts disabled.  This takes the panic path's entry first, and only
 * then composes the line "fatal: supervisor fault vector=%lu pc=0x%lx
 * address=0x%lx error=0x%lx", keeps it in the log's ring and shows the
 * console, so that a fault inside that work is a nested panic.
 * When the policy reboots and the platform can reset, it prints the line,
 * stops the other CPUs, waits and resets, and does not return; before a
 * console is published it instead sets the stage to HANDED and returns, and
 * the caller returns HAL_TRAP_RET_FAILED so that the HAL prints its
 * registers and gives the stop to kernel_fatal_handler(), which resets.
 * With panic.action=halt (or no reset, or no counter) it asks the other
 * CPUs to stop and returns, and the caller returns HAL_TRAP_RET_FAILED so
 * that the HAL prints its registers and halts.  A CPU that enters while another
 * CPU is panicking keeps one line in the ring and parks; a nested entry on
 * the panicking CPU goes on as kern_panic_reentry_step() says.  Neither
 * returns.
 */
void
kern_panic_fault(
	uintptr_t vector,
	uintptr_t pc,
	uintptr_t address,
	uintptr_t error_code);

/*
 * Parks the calling CPU when a panic on another CPU has asked every other
 * CPU to stop; returns at once otherwise.
 *
 * Called from the kernel's timer and notification interrupt handlers,
 * after their EOI, with interrupts disabled, and first thing in
 * kernel_secondary_entry() (a CPU started while a panic is stopping the
 * others).  One atomic load when no panic is under way.
 */
void
kern_panic_check_stop(void);

/*
 * Reports whether a panic has an owner: 1 once a CPU has entered the panic
 * path first, else 0.
 *
 * Once it is 1 it stays 1.  Takes no lock and allocates nothing, so any
 * context (an interrupt, a CPU about to stop) may call it.
 */
int
kern_panic_started(void);

/*
 * Fills a policy with the defaults: REBOOT, KERN_PANIC_WAIT_DEFAULT_SECONDS,
 * no test.
 *
 * policy: written in full; must not be NULL.
 *
 * Pure: takes no lock and allocates nothing.
 */
void
kern_panic_policy_default(
	struct kern_panic_policy *policy);

/*
 * Reads panic.action=, panic.wait= and panic.test= from a boot parameter line.
 *
 * line: the loader's line, terminated within capacity bytes, or NULL
 * (then only the defaults are set).  Tokens are separated by space, tab,
 * CR or LF, as the common parser separates them; a parameter is a token
 * that starts with its name and '=' (so rootpart=PARTLABEL=panic.action=halt
 * is not panic.action=).  Bytes past capacity are never read; a line without a
 * terminator within capacity is read up to capacity.
 * policy: written in full; must not be NULL.
 *
 * Returns 0 when every given parameter was used as written, else the OR
 * of the KERN_PANIC_POLICY_* bits.  A parameter whose value is refused
 * keeps its default.  A parameter given twice is refused (both
 * occurrences), as the common parser refuses it.
 *
 * Pure: takes no lock and allocates nothing.
 */
unsigned
kern_panic_policy_read(
	const char *line,
	size_t capacity,
	struct kern_panic_policy *policy);

/*
 * Reports whether a value has the form its parameter takes, for the
 * common boot parameter parser: panic.action= reboot or halt; panic.wait= one to
 * six decimal digits; panic.test= one to six decimal digits, optionally
 * followed by ",fatal", ",fault" or ",hal".  The range is not checked here.
 *
 * value: length bytes, not necessarily terminated; NULL only with length 0.
 * Returns 1 when the form is right, 0 otherwise (also for an unknown
 * parameter).
 *
 * Pure: takes no lock and allocates nothing.
 */
int
kern_panic_value_check(
	enum kern_panic_parameter parameter,
	const char *value,
	size_t length);

/*
 * Reports whether a wait of seconds has passed between two counter
 * samples: 1 when now - start, in counts (unsigned, so a counter that
 * wraps once is still right), is at least seconds * frequency_hz, else 0.
 * A frequency of 0 reports 1 (the caller cannot wait without a counter).
 * The product is computed without overflow for any seconds up to
 * KERN_PANIC_WAIT_MAX_SECONDS and any 64-bit frequency (saturating).
 *
 * Pure: takes no lock and allocates nothing.
 */
int
kern_panic_wait_over(
	uint64_t start,
	uint64_t now,
	uint64_t frequency_hz,
	uint32_t seconds);

/*
 * The whole seconds left of a wait, rounded up, for the countdown:
 * seconds when no time has passed, 0 once kern_panic_wait_over() is 1.
 * The elapsed counts are turned into whole seconds by quotient and
 * remainder (never by a product that may overflow), and the result is
 * never above seconds, also when the elapsed time is near 2^64 counts.
 * A frequency of 0 gives 0.
 *
 * Pure: takes no lock and allocates nothing.
 */
uint32_t
kern_panic_seconds_left(
	uint64_t start,
	uint64_t now,
	uint64_t frequency_hz,
	uint32_t seconds);

/*
 * Decides what an entry into the panic path does when its own CPU is
 * already panicking.
 *
 * stage: the stage the CPU had reached; depth: how many entries there
 * have been on this CPU, this one included (2 for the first nested one).
 * Returns CONTINUE_QUIET for REPORT, TAKE_BACK for HANDED, RESET for STOP
 * and WAIT, and HALT for RESET, HALTING, NONE or any unknown value, and
 * HALT whenever depth is above KERN_PANIC_REENTRY_MAX.
 *
 * Pure: takes no lock and allocates nothing.
 */
enum kern_panic_reentry
kern_panic_reentry_step(
	enum kern_panic_stage stage,
	unsigned depth);

#endif
