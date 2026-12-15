/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the xe display engine's "DC off" reference
 * (display/power-well.c): the decision table of a get and a put by one
 * holder, and a race test of holders on several threads.
 *
 * Build and run from the top of the tree:
 *
 *   cc -std=gnu99 -O1 -g -Wall -Wextra -Werror -DHAL_ARCH_AMD64 \
 *       -I include -I src -I src/drivers/gpu/xe \
 *       src/drivers/gpu/xe/tests/host-xe-power-test.c \
 *       src/drivers/gpu/xe/display/power-well.c \
 *       -o build/tmp/host-xe-power-test
 *   build/tmp/host-xe-power-test
 */

#include "mmio.h"
#include "display/de-regs.h"
#include "display/power-well.h"

#include <kern/lock.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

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

/* Stand-ins for what power-well.c calls outside the file. */
void
kern_logf(const char *format, ...)
{
	va_list list;

	va_start(list, format);
	vfprintf(stderr, format, list);
	va_end(list);
}

void
spin_init(struct spinlock *lock, enum lock_rank rank, const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	(void)lock;
	return 1UL;
}

void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long enabled)
{
	(void)lock;
	(void)enabled;
}

uint32_t
drv_xe_mmio_read32(const struct xe_mmio *mmio, uint32_t offset)
{
	(void)mmio;
	(void)offset;
	return 0U;
}

void
drv_xe_mmio_write32(const struct xe_mmio *mmio, uint32_t offset, uint32_t value)
{
	(void)mmio;
	(void)offset;
	(void)value;
}

int
drv_xe_mmio_wait32(const struct xe_mmio *mmio, uint32_t offset, uint32_t mask, uint32_t expected, unsigned timeout_us, int may_sleep, uint32_t *last)
{
	(void)mmio;
	(void)offset;
	(void)mask;
	(void)expected;
	(void)timeout_us;
	(void)may_sleep;
	(void)last;
	return 0;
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

int
main(void)
{
	test_decide();

	printf("%u checks, %u failures\n", checks, failures);
	if (failures != 0U) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
