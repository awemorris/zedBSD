/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for the riscv64 HAL's handler table: hal_irq_register() and
 * hal_irq_unregister() in src/hal/riscv64/irq.c.
 *
 * The expected values follow from the HAL contract.  A source holds at
 * most one handler, so a second registration, with the same pair or
 * another, fails with HAL_ERR_BUSY and leaves the first handler in place.
 * An unregistration that names a pair other than the installed one fails
 * with HAL_ERR_INVALID and touches neither the handler nor the source's
 * priority and enable bit; one that names the installed pair stops the
 * source (priority 0, enable 0) and empties the slot, after which the
 * source can be registered again.  An unregistration whose slot is taken
 * over while the hardware is being stopped fails with HAL_ERR_INVALID and
 * leaves the new registration in place.
 *
 * The file under test is included whole.  The headers that hold hart
 * assembly are replaced, by defining their include guards first, with the
 * few definitions below: a lock that needs no atomics, a record of the
 * calls made on the interrupt controller, and the hart's record.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/riscv64-irq-register-host-test.c \
 *     -o build/riscv64-irq-register-host-test && \
 *     ./build/riscv64-irq-register-host-test
 *
 * The last line is "PASS" or "FAIL".
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <hal/hal.h>

/* Keeps the hart assembly headers out of the file under test. */
#define KERN_HAL_RISCV64_ASM_H
#define KERN_HAL_RISCV64_SPIN_H
#define KERN_HAL_RISCV64_PLIC_H
#define KERN_HAL_RISCV64_PERCPU_H

#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#define RISCV64_SSTATUS_SIE 2UL

/* The hart's record: only the acknowledgement the dispatch keeps. */
struct riscv64_percpu {
	hal_irq_ack_t active_ack;
};

/* The number of sources the interrupt controller has. */
#define PLIC_SOURCES 64U

/* The last priority and enable bit written to each source, and how many writes were made. */
static uint32_t plic_priority[PLIC_SOURCES + 1U];
static int plic_enable_state[PLIC_SOURCES + 1U];
static unsigned plic_writes;

/* Called once, then cleared, from inside the next priority write. */
static void (*plic_priority_hook)(void);

/* The source the next claim returns, then zero. */
static uint32_t plic_claim_next;

/* The hart's record. */
static struct riscv64_percpu hart_record;

/* How many times each of the two test handlers ran. */
static unsigned handler_a_calls;
static unsigned handler_b_calls;

/* How many checks failed. */
static unsigned failures;

static bool
riscv64_irq_save(void)
{
	return true;
}

static void
riscv64_set_sstatus(unsigned long bits)
{
	(void)bits;
}

static bool
riscv64_spin_lock(volatile unsigned *lock)
{
	*lock = 1U;
	return true;
}

static void
riscv64_spin_unlock(volatile unsigned *lock, bool enabled)
{
	(void)enabled;
	*lock = 0U;
}

static uint32_t
riscv64_plic_sources(void)
{
	return PLIC_SOURCES;
}

static void
riscv64_plic_set_priority(uint32_t source, uint32_t priority)
{
	void (*hook)(void);

	plic_priority[source] = priority;
	plic_writes++;

	/* Lets a test act between the two stretches of the lock. */
	hook = plic_priority_hook;
	plic_priority_hook = NULL;
	if (hook != NULL)
		hook();
}

static void
riscv64_plic_enable(uint32_t source, int enable)
{
	plic_enable_state[source] = enable;
	plic_writes++;
}

static uint32_t
riscv64_plic_claim(void)
{
	uint32_t source;

	source = plic_claim_next;
	plic_claim_next = 0;
	return source;
}

static void
riscv64_plic_complete(uint32_t source)
{
	(void)source;
}

static struct riscv64_percpu *
riscv64_percpu_current(void)
{
	return &hart_record;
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

#include "../src/hal/riscv64/irq.c"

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

/* Another driver's pair, as it is when it takes the slot over. */
static int takeover_argument;

/* Puts handler b into source 10's slot, as a registration that slipped in would. */
static void
take_over_slot_10(void)
{
	slots[10].handler = handler_b;
	slots[10].argument = &takeover_argument;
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

/* Raises the source once and returns which handler ran: 1 for a, 2 for b, 0 for none. */
static int
raise_source(uint32_t source)
{
	unsigned a_before;
	unsigned b_before;

	a_before = handler_a_calls;
	b_before = handler_b_calls;
	plic_claim_next = source;
	riscv64_irq_take_external();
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
	unsigned writes_before;

	/* A source with no handler: the first registration succeeds and enables the source. */
	check("register first", hal_irq_register(5, handler_a, &argument_a), HAL_OK);
	check("enable after register", plic_enable_state[5], 1);
	check("first handler runs", raise_source(5), 1);

	/* A second registration with another handler is refused and the first stays. */
	check("register other handler", hal_irq_register(5, handler_b, &argument_b), HAL_ERR_BUSY);
	check("first handler kept", raise_source(5), 1);

	/* A second registration of the very same pair is refused too. */
	check("register same pair", hal_irq_register(5, handler_a, &argument_a), HAL_ERR_BUSY);

	/* Another source is independent. */
	check("register other source", hal_irq_register(6, handler_b, &argument_b), HAL_OK);
	check("other source runs b", raise_source(6), 2);

	/* An unregistration with a wrong handler or argument fails without touching the source. */
	plic_priority[5] = 1;
	plic_enable_state[5] = 1;
	writes_before = plic_writes;
	check("unregister wrong handler", hal_irq_unregister(5, handler_b, &argument_a), HAL_ERR_INVALID);
	check("unregister wrong argument", hal_irq_unregister(5, handler_a, &argument_b), HAL_ERR_INVALID);
	check("no controller write on mismatch", (long)(plic_writes - writes_before), 0);
	check("priority kept on mismatch", plic_priority[5], 1);
	check("enable kept on mismatch", plic_enable_state[5], 1);
	check("handler kept on mismatch", raise_source(5), 1);

	/* A request that is not a plausible registration fails. */
	check("unregister null handler", hal_irq_unregister(5, NULL, &argument_a), HAL_ERR_INVALID);
	check("unregister source 0", hal_irq_unregister(0, handler_a, &argument_a), HAL_ERR_INVALID);
	check("unregister source past the end", hal_irq_unregister((int)PLIC_SOURCES + 1, handler_a, &argument_a), HAL_ERR_INVALID);
	check("register source past the end", hal_irq_register((int)PLIC_SOURCES + 1, handler_a, &argument_a), HAL_ERR_INVALID);
	check("register null handler", hal_irq_register(7, NULL, &argument_a), HAL_ERR_INVALID);

	/* The installed pair stops the source and empties the slot. */
	check("unregister installed pair", hal_irq_unregister(5, handler_a, &argument_a), HAL_OK);
	check("priority cleared", plic_priority[5], 0);
	check("enable cleared", plic_enable_state[5], 0);
	check("slot empty", slots[5].handler == NULL, 1);

	/* A second unregistration finds nothing to remove. */
	check("unregister twice", hal_irq_unregister(5, handler_a, &argument_a), HAL_ERR_INVALID);

	/* The emptied source can take a new handler. */
	check("register again", hal_irq_register(5, handler_b, &argument_b), HAL_OK);
	check("new handler runs", raise_source(5), 2);

	/* A slot taken over while the source is being stopped is not emptied. */
	check("register source 10", hal_irq_register(10, handler_a, &argument_a), HAL_OK);
	plic_priority_hook = take_over_slot_10;
	check("unregister after takeover", hal_irq_unregister(10, handler_a, &argument_a), HAL_ERR_INVALID);
	check("takeover handler kept", slots[10].handler == handler_b, 1);
	check("takeover argument kept", slots[10].argument == &takeover_argument, 1);

	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}
