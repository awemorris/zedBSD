/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for the armv7 HAL's handler table: hal_irq_register() and
 * hal_irq_unregister() in src/hal/armv7/irq.c.
 *
 * The expected values follow from the HAL contract.  A line holds at most
 * one handler, so a second registration, with the same pair or another,
 * fails with HAL_ERR_BUSY and leaves the first handler in place.  An
 * unregistration that names a pair other than the installed one fails with
 * HAL_ERR_INVALID and leaves the handler in place; one that names the
 * installed pair masks the line and empties the slot, after which the line
 * can be registered again.
 *
 * The file under test is included whole.  The headers that hold processor
 * assembly are replaced, by defining their include guards first, with the
 * few definitions below: a lock that needs no atomics, a record of the
 * calls made on the interrupt controller, and the processor's record.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/armv7-irq-register-host-test.c \
 *     -o build/armv7-irq-register-host-test && \
 *     ./build/armv7-irq-register-host-test
 *
 * The last line is "PASS" or "FAIL".
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <hal/hal.h>

/* Keeps the processor assembly headers out of the file under test. */
#define KERN_HAL_ARMV7_ASM_H
#define KERN_HAL_ARMV7_SPIN_H
#define KERN_HAL_ARMV7_CLOCK_H
#define KERN_HAL_ARMV7_GIC_H
#define KERN_HAL_ARMV7_IRQ_H
#define KERN_HAL_ARMV7_PERCPU_H

#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#define ARMV7_GIC_INTID_MASK 0x3ffU

/* The processor's record: only the acknowledgement the dispatch keeps. */
struct armv7_percpu {
	hal_irq_ack_t active_ack;
};

/* The number of lines the interrupt controller has. */
#define GIC_LINES 128U

/* How many times each line was masked. */
static unsigned gic_mask_calls[GIC_LINES];

/* The value the next acknowledge returns, then spurious. */
static uint32_t gic_ack_next = 1023U;

/* The processor's record. */
static struct armv7_percpu cpu_record;

/* How many times each of the two test handlers ran. */
static unsigned handler_a_calls;
static unsigned handler_b_calls;

/* How many checks failed. */
static unsigned failures;

static bool
armv7_irq_save(void)
{
	return true;
}

static bool
armv7_spin_lock(volatile unsigned *lock)
{
	*lock = 1U;
	return true;
}

static void
armv7_spin_unlock(volatile unsigned *lock, bool enabled)
{
	(void)enabled;
	*lock = 0U;
}

static void
armv7_gic_init(void)
{
}

static uint32_t
armv7_gic_ack(void)
{
	uint32_t value;

	value = gic_ack_next;
	gic_ack_next = 1023U;
	return value;
}

static void
armv7_gic_eoi(uint32_t value)
{
	(void)value;
}

static uint32_t
armv7_gic_line_count(void)
{
	return GIC_LINES;
}

static void
armv7_gic_mask(uint32_t intid)
{
	gic_mask_calls[intid]++;
}

static void
armv7_gic_unmask(uint32_t intid)
{
	(void)intid;
}

static int
armv7_gic_set_trigger(uint32_t intid, int trigger)
{
	(void)intid;
	(void)trigger;
	return HAL_OK;
}

static uint32_t
armv7_clock_tick_irq(void)
{
	return 0xffffffffU;
}

static void
armv7_clock_interrupt(hal_irq_ack_t acknowledge)
{
	(void)acknowledge;
}

static void
armv7_smp_take_ipi(uint32_t sgi, hal_irq_ack_t acknowledge)
{
	(void)sgi;
	(void)acknowledge;
}

static struct armv7_percpu *
armv7_percpu_current(void)
{
	return &cpu_record;
}

void
hal_fatal(const char *file, int line, const char *s)
{
	fprintf(stderr, "hal_fatal %s:%d %s\n", file, line, s);
	abort();
}

int
hal_printf(const char *format, ...)
{
	(void)format;
	return 0;
}

/* Turns the one inline assembly statement of the file under test into an empty statement. */
#define __asm__
#define volatile(...)
#include "../src/hal/armv7/irq.c"
#undef volatile
#undef __asm__

/* A handler that counts itself and ends its interrupt. */
static void
handler_a(int irq, hal_irq_ack_t acknowledge, void *argument)
{
	(void)irq;
	(void)argument;
	handler_a_calls++;
	hal_irq_send_eoi(acknowledge);
}

/* A second handler, distinguishable from the first. */
static void
handler_b(int irq, hal_irq_ack_t acknowledge, void *argument)
{
	(void)irq;
	(void)argument;
	handler_b_calls++;
	hal_irq_send_eoi(acknowledge);
}

/* Reports a failed check with its name and the two values. */
static void
check(const char *name, long got, long expected)
{
	if (got != expected) {
		printf("FAIL: %s: got %ld, expected %ld\n", name, got, expected);
		failures++;
	}
}

/* Raises the line once and returns which handler ran: 1 for a, 2 for b, 0 for none. */
static int
raise_line(uint32_t line)
{
	unsigned a_before;
	unsigned b_before;

	a_before = handler_a_calls;
	b_before = handler_b_calls;
	gic_ack_next = line;
	armv7_irq_take();
	if (handler_a_calls != a_before)
		return 1;
	if (handler_b_calls != b_before)
		return 2;
	return 0;
}

int
main(void)
{
	int argument_a;
	int argument_b;
	unsigned masks_before;

	/* A line with no handler: the first registration succeeds. */
	check("register first", hal_irq_register(40, handler_a, &argument_a), HAL_OK);
	check("first handler runs", raise_line(40), 1);

	/* A second registration with another handler is refused and the first stays. */
	check("register other handler", hal_irq_register(40, handler_b, &argument_b), HAL_ERR_BUSY);
	check("first handler kept", raise_line(40), 1);

	/* A second registration of the very same pair is refused too. */
	check("register same pair", hal_irq_register(40, handler_a, &argument_a), HAL_ERR_BUSY);

	/* Another line is independent. */
	check("register other line", hal_irq_register(41, handler_b, &argument_b), HAL_OK);
	check("other line runs b", raise_line(41), 2);

	/* An unregistration with a wrong handler or argument fails and the handler stays. */
	check("unregister wrong handler", hal_irq_unregister(40, handler_b, &argument_a), HAL_ERR_INVALID);
	check("unregister wrong argument", hal_irq_unregister(40, handler_a, &argument_b), HAL_ERR_INVALID);
	check("handler kept on mismatch", raise_line(40), 1);

	/* A request that is not a plausible registration fails. */
	check("unregister null handler", hal_irq_unregister(40, NULL, &argument_a), HAL_ERR_INVALID);
	check("unregister line past the end", hal_irq_unregister(IRQ_MAX, handler_a, &argument_a), HAL_ERR_INVALID);
	check("register line past the end", hal_irq_register(IRQ_MAX, handler_a, &argument_a), HAL_ERR_INVALID);
	check("register null handler", hal_irq_register(42, NULL, &argument_a), HAL_ERR_INVALID);

	/* The installed pair masks the line and empties the slot. */
	masks_before = gic_mask_calls[40];
	check("unregister installed pair", hal_irq_unregister(40, handler_a, &argument_a), HAL_OK);
	check("line masked", (long)(gic_mask_calls[40] - masks_before), 1);
	check("slot empty", slots[40].handler == NULL, 1);

	/* A second unregistration finds nothing to remove. */
	check("unregister twice", hal_irq_unregister(40, handler_a, &argument_a), HAL_ERR_INVALID);

	/* The emptied line can take a new handler. */
	check("register again", hal_irq_register(40, handler_b, &argument_b), HAL_OK);
	check("new handler runs", raise_line(40), 2);

	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}
