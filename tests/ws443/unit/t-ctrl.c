/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A test of the controller control: the reset, the link power, the stream
 * ownership bits of a link and the interrupt enables.
 *
 * The driver runs against the fake BAR0 and the fake PCI configuration
 * space.  The BAR0 model is given the width of every register the driver
 * touches (a wrong-width access is a failure), and LCTL and INTCTL are
 * registered as shared, so a write outside the shared update is a failure.
 * The reset bit and the link power-ready bits follow a request after a
 * delay the test chooses, which is what the deadlines are measured against.
 *
 * The expected values are worked out by hand.  The reset sequence is the
 * sequence of the design: the transfer class select and the clock gating bit
 * in the PCI configuration, then the reset bit entered and left, then the
 * status registers.  With GCAP 0x5611 the stream counts are input 6, output
 * 5 and bidirectional 2, thirteen streams; the status byte of stream i is at
 * 0x80 + 0x20 * i + 3.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <uapi/errno.h>

#include "ace-ctrl.h"
#include "ace-regs.h"
#include "check.h"
#include "fake-kern.h"
#include "fake-pci.h"
#include "regmodel.h"

#define NEVER (~(uint64_t)0)

/* Where the fixture puts the link whose power and ids are tested. */
#define LINK_BASE 0x780U
#define LCTL (LINK_BASE + 0x04U)
#define LOSIDV (LINK_BASE + 0x08U)

/* The registers whose widths the fixture registers. */
#define GCAP 0x00U
#define GCTL 0x08U
#define WAKEEN 0x0CU
#define STATESTS 0x0EU
#define INTCTL 0x20U
#define INTSTS 0x24U
#define STS(index) (0x83U + 0x20U * (index))

#define PENDING_MAX 16U
#define STREAMS_FIXTURE 31U

struct pending {
	uint32_t offset;
	uint32_t mask;
	uint32_t value;
	uint64_t apply_at;
};

/*
 * The fake controller: the register model, the delayed effects of a write,
 * and the locks the driver is called with.
 */
struct fixture {
	struct regmodel model;
	const struct drv_ace_io *base;
	struct drv_ace_io io;
	struct spinlock irq;
	struct mutex ctl;
	struct pending pending[PENDING_MAX];
	unsigned pending_count;
	/* How long a reset-bit write takes to show, entering and leaving. */
	uint64_t crst_enter_us;
	uint64_t crst_exit_us;
	/* How long the power-ready bits take to follow the request. */
	uint64_t cpa_us;
	/* The reset bit as the register shows it now. */
	uint32_t crst;
	/* How many configuration accesses had happened at each GCTL write. */
	size_t config_at_gctl[4];
	unsigned gctl_writes;
};

static struct fixture fx;

/* Applies every delayed effect that is due. */
static void
fixture_apply(void)
{
	unsigned index;
	uint32_t current;
	struct pending *item;

	for (index = 0; index < fx.pending_count; index++) {
		item = &fx.pending[index];
		if (item->apply_at == NEVER || item->apply_at > fake_clock_us())
			continue;
		current = regmodel_peek(&fx.model, item->offset, 4);
		current = (current & ~item->mask) | item->value;
		regmodel_poke(&fx.model, item->offset, 4, current);
		if (item->offset == GCTL)
			fx.crst = current & ACE_GCTL_CRST;
		item->apply_at = NEVER;
	}
}

/* Schedules an effect after a delay; a delay of NEVER is never applied. */
static void
fixture_later(
	uint32_t offset,
	uint32_t mask,
	uint32_t value,
	uint64_t delay_us)
{
	struct pending *item;
	unsigned index;

	/* A newer effect on the same bits replaces the older one. */
	item = NULL;
	for (index = 0; index < fx.pending_count; index++) {
		if (fx.pending[index].offset == offset &&
		    fx.pending[index].mask == mask)
			item = &fx.pending[index];
	}
	if (item == NULL) {
		if (fx.pending_count == PENDING_MAX) {
			fake_fail(__FILE__, __LINE__, "too many delayed "
				  "effects");
			return;
		}
		item = &fx.pending[fx.pending_count++];
	}
	item->offset = offset;
	item->mask = mask;
	item->value = value;
	item->apply_at = delay_us == NEVER ? NEVER :
	    fake_clock_us() + delay_us;
}

/* The write of the reset bit shows after a delay; other bits at once. */
static void
gctl_written(
	struct regmodel *model,
	uint32_t offset,
	uint32_t value,
	void *context)
{
	(void)model;
	(void)offset;
	(void)context;
	if (fx.gctl_writes < 4)
		fx.config_at_gctl[fx.gctl_writes] = fake_pci_config_count();
	fx.gctl_writes++;
	regmodel_poke(&fx.model, GCTL, 4,
		      (value & ~(uint32_t)ACE_GCTL_CRST) | fx.crst);
	fixture_later(GCTL, ACE_GCTL_CRST, value & ACE_GCTL_CRST,
		      (value & ACE_GCTL_CRST) != 0 ? fx.crst_exit_us :
		      fx.crst_enter_us);
}

/* The power-ready bit of each sublink follows its power-request bit. */
static void
lctl_written(
	struct regmodel *model,
	uint32_t offset,
	uint32_t value,
	void *context)
{
	unsigned sublink;
	uint32_t ready;

	(void)model;
	(void)offset;
	(void)context;
	for (sublink = 0; sublink < 7; sublink++) {
		ready = (uint32_t)1U << (23 + sublink);
		fixture_later(LCTL, ready,
			      ((value >> (16 + sublink)) & 1U) != 0 ? ready : 0,
			      fx.cpa_us);
	}
}

static uint32_t
io_read32(
	void *context,
	uint32_t offset)
{
	(void)context;
	fixture_apply();
	return fx.base->read32(fx.base->context, offset);
}

/* The real hardware port takes the interrupt lock for the update. */
static void
io_update_shared32(
	void *context,
	uint32_t offset,
	uint32_t mask,
	uint32_t value)
{
	unsigned long flags;

	(void)context;
	fixture_apply();
	flags = spin_lock_irqsave(&fx.irq);
	fx.base->update_shared32(fx.base->context, offset, mask, value);
	spin_unlock_irqrestore(&fx.irq, flags);
}

static void
rule_add(
	uint32_t offset,
	unsigned width,
	int shared,
	regmodel_write_rule_t on_write)
{
	struct regmodel_rule rule;

	memset(&rule, 0, sizeof(rule));
	rule.offset = offset;
	rule.width = width;
	rule.shared = shared;
	rule.on_write = on_write;
	regmodel_register(&fx.model, &rule);
}

/*
 * Builds the fixture: GCAP as given, the reset bit set, the delays zero.
 */
static void
fixture_init(
	uint16_t gcap)
{
	unsigned index;

	memset(&fx, 0, sizeof(fx));
	fake_pci_config_reset();
	spin_init(&fx.irq, 130, "irq");
	mutex_init(&fx.ctl, LOCK_RANK_DEVICE, "ctl");
	regmodel_init(&fx.model, &fx.irq);
	regmodel_range(&fx.model, 0, 0x1000U);
	fx.base = regmodel_io(&fx.model);
	fx.io = *fx.base;
	fx.io.read32 = io_read32;
	fx.io.update_shared32 = io_update_shared32;
	rule_add(GCAP, 2, 0, NULL);
	rule_add(GCTL, 4, 0, gctl_written);
	rule_add(WAKEEN, 2, 0, NULL);
	rule_add(STATESTS, 2, 0, NULL);
	rule_add(INTCTL, 4, 1, NULL);
	rule_add(INTSTS, 4, 0, NULL);
	for (index = 0; index < STREAMS_FIXTURE; index++)
		rule_add(STS(index), 1, 0, NULL);
	rule_add(LCTL, 4, 1, lctl_written);
	rule_add(LOSIDV, 2, 0, NULL);
	regmodel_poke(&fx.model, GCAP, 2, gcap);
	regmodel_poke(&fx.model, GCTL, 4, 0x101U);
	fx.crst = ACE_GCTL_CRST;
	mutex_lock(&fx.ctl);
}

static void
fixture_done(void)
{
	mutex_unlock(&fx.ctl);
	regmodel_free(&fx.model);
}

/* Checks one entry of the register trace. */
static void
expect_trace(
	size_t index,
	unsigned write,
	unsigned width,
	uint32_t offset,
	uint32_t value)
{
	const struct regmodel_trace *entry;

	entry = regmodel_trace_at(&fx.model, index);
	if (entry == NULL) {
		fake_fail(__FILE__, __LINE__, "no trace entry %u",
			  (unsigned)index);
		return;
	}
	if (entry->write != write || entry->width != width ||
	    entry->offset != offset || entry->value != value)
		fake_fail(__FILE__, __LINE__, "trace %u: %s%u 0x%x 0x%x, want "
			  "%s%u 0x%x 0x%x", (unsigned)index,
			  entry->write ? "W" : "R", entry->width * 8,
			  (unsigned)entry->offset, (unsigned)entry->value,
			  write ? "W" : "R", width * 8, (unsigned)offset,
			  (unsigned)value);
}

/* Checks one entry of the configuration trace. */
static void
expect_config(
	size_t index,
	unsigned write,
	unsigned offset,
	uint32_t value)
{
	const struct fake_pci_config_access *entry;

	entry = fake_pci_config_at(index);
	if (entry == NULL) {
		fake_fail(__FILE__, __LINE__, "no configuration access %u",
			  (unsigned)index);
		return;
	}
	if (entry->write != write || entry->width != 4 ||
	    entry->offset != offset || entry->value != value)
		fake_fail(__FILE__, __LINE__, "config %u: %s 0x%x 0x%x, want "
			  "%s 0x%x 0x%x", (unsigned)index,
			  entry->write ? "W" : "R", entry->offset, entry->value,
			  write ? "W" : "R", offset, (unsigned)value);
}

/* The PCI function the driver is given; the fake never looks inside it. */
static struct drv_pci_device *
pci_function(void)
{
	static char function;

	return (struct drv_pci_device *)&function;
}

/* The count of writes to the reset bit that set it, in the trace. */
static unsigned
count_crst_sets(void)
{
	size_t index;
	unsigned count;
	const struct regmodel_trace *entry;

	count = 0;
	for (index = 0; index < regmodel_trace_count(&fx.model); index++) {
		entry = regmodel_trace_at(&fx.model, index);
		if (entry->write && entry->offset == GCTL &&
		    (entry->value & ACE_GCTL_CRST) != 0)
			count++;
	}
	return count;
}

/* The count of writes to a stream status byte, in the trace. */
static unsigned
count_status_writes(void)
{
	size_t index;
	unsigned count;
	const struct regmodel_trace *entry;

	count = 0;
	for (index = 0; index < regmodel_trace_count(&fx.model); index++) {
		entry = regmodel_trace_at(&fx.model, index);
		if (entry->write && entry->width == 1)
			count++;
	}
	return count;
}

/*
 * The whole reset, in the order of the design.
 *
 * The transfer class select is 0xAABBCC07 and becomes 0xAABBCC00.  The
 * gating register is 0x00001140 and loses bit 6 (0x00001100), then gets it
 * back.  GCTL is 0x101 (reset bit and the unsolicited bit): 0x100 enters
 * reset, 0x101 leaves it, and the other bit is kept.
 */
static void
test_reset_sequence(void)
{
	int error;

	fixture_init(0x5611U);
	fake_pci_config_set32(0x44U, 0xAABBCC07U);
	fake_pci_config_set32(0x48U, 0x00001140U);

	error = ace_ctrl_reset(&fx.io, pci_function());
	CHECK_EQ_INT(error, 0);

	/* The configuration accesses: select, gating off, then gating on. */
	CHECK_EQ_INT(fake_pci_config_count(), 6);
	expect_config(0, 0, 0x44U, 0xAABBCC07U);
	expect_config(1, 1, 0x44U, 0xAABBCC00U);
	expect_config(2, 0, 0x48U, 0x00001140U);
	expect_config(3, 1, 0x48U, 0x00001100U);
	expect_config(4, 0, 0x48U, 0x00001100U);
	expect_config(5, 1, 0x48U, 0x00001140U);
	CHECK_EQ_U32(fake_pci_config_get32(0x44U), 0xAABBCC00U);
	CHECK_EQ_U32(fake_pci_config_get32(0x48U), 0x00001140U);

	/* The gating was off while the reset bit was cycled. */
	CHECK_EQ_INT(fx.gctl_writes, 2);
	CHECK_EQ_INT(fx.config_at_gctl[0], 4);
	CHECK_EQ_INT(fx.config_at_gctl[1], 4);

	/* The register accesses, the polls each costing one read. */
	CHECK_EQ_INT(regmodel_trace_count(&fx.model), 9 + 13 + 1);
	expect_trace(0, 0, 4, GCTL, 0x101U);
	expect_trace(1, 1, 4, GCTL, 0x100U);
	expect_trace(2, 0, 4, GCTL, 0x100U);
	expect_trace(3, 0, 4, GCTL, 0x100U);
	expect_trace(4, 1, 4, GCTL, 0x101U);
	expect_trace(5, 0, 4, GCTL, 0x101U);
	expect_trace(6, 0, 2, GCAP, 0x5611U);
	expect_trace(7, 1, 2, WAKEEN, 0);
	expect_trace(8, 1, 2, STATESTS, 0x7FFFU);
	expect_trace(9, 1, 1, STS(0), 0x1CU);
	expect_trace(15, 1, 1, STS(6), 0x1CU);
	expect_trace(21, 1, 1, STS(12), 0x1CU);
	expect_trace(22, 1, 4, INTSTS, 0x7FFFFFFFU);
	CHECK_EQ_INT(count_status_writes(), 13);

	/* The stream counts are logged once, from the capability word. */
	CHECK_EQ_INT(fake_log_count("ace: gcap 0x5611 iss 6 oss 5 bss 2"), 1);

	/* The time spent: the hold (1000) and the settle (1200) only. */
	CHECK_EQ_U64(fake_clock_us(), 2200U);

	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/*
 * The deadline of the reset bit is 100 ms, polled every 0.5 ms: a bit that
 * shows at exactly 100 ms is seen by the read at the deadline, one that shows
 * a microsecond later is a timeout.  A failed reset leaves the bit cleared
 * and the gating restored, and clears nothing.  Each variant is its own case,
 * because a case starts from a fresh fake kernel.
 */
static void
test_reset_deadlines(
	unsigned variant)
{
	int error;

	fixture_init(0x5611U);
	fake_pci_config_set32(0x48U, 0x00000040U);
	switch (variant) {
	case 0:
		/* Leaving and entering reset after exactly 100 ms succeeds. */
		fx.crst_enter_us = 100000U;
		fx.crst_exit_us = 100000U;
		error = ace_ctrl_reset(&fx.io, pci_function());
		CHECK_EQ_INT(error, 0);
		CHECK_EQ_INT(count_status_writes(), 13);
		break;
	case 1:
		/* Entering reset 1 us after the deadline fails. */
		fx.crst_enter_us = 100001U;
		error = ace_ctrl_reset(&fx.io, pci_function());
		CHECK_EQ_INT(error, ETIMEDOUT);
		CHECK_EQ_INT(count_crst_sets(), 0);
		CHECK_EQ_INT(count_status_writes(), 0);
		CHECK_EQ_U32(fake_pci_config_get32(0x48U), 0x00000040U);
		CHECK_EQ_U64(fake_clock_us(), 100000U);
		CHECK_EQ_INT(fake_log_count("ace: gcap"), 0);
		break;
	case 2:
		/* Leaving reset 1 us after the deadline fails, clears nothing. */
		fx.crst_exit_us = 100001U;
		error = ace_ctrl_reset(&fx.io, pci_function());
		CHECK_EQ_INT(error, ETIMEDOUT);
		CHECK_EQ_INT(count_crst_sets(), 1);
		CHECK_EQ_INT(count_status_writes(), 0);
		CHECK_EQ_U32(fake_pci_config_get32(0x48U), 0x00000040U);
		CHECK_EQ_U32(regmodel_peek(&fx.model, GCTL, 4) & ACE_GCTL_CRST,
			     0);
		CHECK_EQ_INT(fake_log_count("ace: gcap"), 0);
		break;
	case 4:
		/*
		 * Entering reset after 2 ms is seen by the fifth read, at
		 * 0, 0.5, 1, 1.5 and 2 ms: four reads more than the 23 of a
		 * reset that answers at once, and the time is the two
		 * waits (hold 1 ms, settle 1.2 ms) and the 2 ms.
		 */
		fx.crst_enter_us = 2000U;
		error = ace_ctrl_reset(&fx.io, pci_function());
		CHECK_EQ_INT(error, 0);
		CHECK_EQ_INT(regmodel_trace_count(&fx.model), 23 + 4);
		CHECK_EQ_U64(fake_clock_us(), 2000U + 1000U + 1200U);
		break;
	default:
		/* A controller that never answers is the same failure. */
		fx.crst_enter_us = NEVER;
		error = ace_ctrl_reset(&fx.io, pci_function());
		CHECK_EQ_INT(error, ETIMEDOUT);
		CHECK_EQ_INT(count_crst_sets(), 0);
		break;
	}
	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/*
 * A failing PCI configuration access ends the reset with its error.  The
 * accesses in order are: 1 read of the select, 2 its write, 3 read of the
 * gating, 4 its write, then after the register work 5 read of the gating and
 * 6 its write.
 */
static void
test_reset_pci_errors(
	unsigned nth)
{
	int error;

	fixture_init(0x5611U);
	fake_pci_config_set32(0x48U, 0x00000040U);
	fake_pci_config_fail_nth(nth, EIO);
	error = ace_ctrl_reset(&fx.io, pci_function());
	CHECK_EQ_INT(error, EIO);

	/* Before the fifth access no register was touched. */
	if (nth <= 4)
		CHECK_EQ_INT(regmodel_trace_count(&fx.model), 0);
	else
		CHECK_EQ_INT(regmodel_trace_count(&fx.model), 23);
	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/*
 * A GCAP that reads all ones (a device that went away after the reset bit
 * showed) clears no more than thirty streams, the number of stream bits of
 * the interrupt status.
 */
static void
test_reset_stream_limit(
	unsigned variant)
{
	int error;

	if (variant == 0) {
		fixture_init(0xFFFFU);
		error = ace_ctrl_reset(&fx.io, pci_function());
		CHECK_EQ_INT(error, 0);
		CHECK_EQ_INT(count_status_writes(), 30);
		CHECK_EQ_INT(fake_log_count("ace: gcap 0xffff iss 15 oss 15 "
					    "bss 31"), 1);
	} else {
		/* A controller with no streams clears no stream status. */
		fixture_init(0x0001U);
		error = ace_ctrl_reset(&fx.io, pci_function());
		CHECK_EQ_INT(error, 0);
		CHECK_EQ_INT(count_status_writes(), 0);
		CHECK_EQ_INT(fake_log_count("ace: gcap 0x0001 iss 0 oss 0 "
					    "bss 0"), 1);
	}
	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/* A call without what it needs is refused before anything is touched. */
static void
test_reset_bad(void)
{
	struct drv_ace_io broken;
	int error;

	fixture_init(0x5611U);
	CHECK_EQ_INT(ace_ctrl_reset(NULL, pci_function()), EINVAL);
	CHECK_EQ_INT(ace_ctrl_reset(&fx.io, NULL), EINVAL);
	broken = fx.io;
	broken.read8 = NULL;
	error = ace_ctrl_reset(&broken, pci_function());
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_INT(ace_ctrl_link_power(&broken, LINK_BASE, 0, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_losidv_set(&broken, LINK_BASE, 1, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_irq_enable(&broken, 1), EINVAL);
	broken = fx.io;
	broken.write8 = NULL;
	error = ace_ctrl_reset(&broken, pci_function());
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_INT(ace_ctrl_link_power(&broken, LINK_BASE, 0, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_losidv_set(&broken, LINK_BASE, 1, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_irq_enable(&broken, 1), EINVAL);
	broken = fx.io;
	broken.read16 = NULL;
	error = ace_ctrl_reset(&broken, pci_function());
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_INT(ace_ctrl_link_power(&broken, LINK_BASE, 0, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_losidv_set(&broken, LINK_BASE, 1, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_irq_enable(&broken, 1), EINVAL);
	broken = fx.io;
	broken.write16 = NULL;
	error = ace_ctrl_reset(&broken, pci_function());
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_INT(ace_ctrl_link_power(&broken, LINK_BASE, 0, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_losidv_set(&broken, LINK_BASE, 1, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_irq_enable(&broken, 1), EINVAL);
	broken = fx.io;
	broken.read32 = NULL;
	error = ace_ctrl_reset(&broken, pci_function());
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_INT(ace_ctrl_link_power(&broken, LINK_BASE, 0, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_losidv_set(&broken, LINK_BASE, 1, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_irq_enable(&broken, 1), EINVAL);
	broken = fx.io;
	broken.write32 = NULL;
	error = ace_ctrl_reset(&broken, pci_function());
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_INT(ace_ctrl_link_power(&broken, LINK_BASE, 0, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_losidv_set(&broken, LINK_BASE, 1, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_irq_enable(&broken, 1), EINVAL);
	broken = fx.io;
	broken.update_shared32 = NULL;
	error = ace_ctrl_reset(&broken, pci_function());
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_INT(ace_ctrl_link_power(&broken, LINK_BASE, 0, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_losidv_set(&broken, LINK_BASE, 1, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_irq_enable(&broken, 1), EINVAL);
	broken = fx.io;
	broken.spin_us = NULL;
	error = ace_ctrl_reset(&broken, pci_function());
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_INT(ace_ctrl_link_power(&broken, LINK_BASE, 0, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_losidv_set(&broken, LINK_BASE, 1, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_irq_enable(&broken, 1), EINVAL);
	broken = fx.io;
	broken.sleep_us = NULL;
	error = ace_ctrl_reset(&broken, pci_function());
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_INT(ace_ctrl_link_power(&broken, LINK_BASE, 0, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_losidv_set(&broken, LINK_BASE, 1, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_irq_enable(&broken, 1), EINVAL);
	broken = fx.io;
	broken.now_us = NULL;
	error = ace_ctrl_reset(&broken, pci_function());
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_INT(ace_ctrl_link_power(&broken, LINK_BASE, 0, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_losidv_set(&broken, LINK_BASE, 1, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_irq_enable(&broken, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_link_power(NULL, LINK_BASE, 0, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_losidv_set(NULL, LINK_BASE, 1, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_irq_enable(NULL, 1), EINVAL);
	CHECK_EQ_INT(regmodel_trace_count(&fx.model), 0);
	CHECK_EQ_INT(fake_pci_config_count(), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/*
 * Link power: the request bit of the sublink goes through the shared update
 * under the interrupt lock and leaves the other bits alone, and the
 * power-ready bit is polled until it follows.
 *
 * LCTL starts at 0x20 (the interrupt enable).  Sublink 0 on: bit 16 set,
 * 0x00010020, and the ready bit 23 follows, 0x00810020.  Sublink 3 on adds
 * bit 19 and later bit 26.  Off clears the request and waits for the ready
 * bit to clear.
 */
static void
test_link_power(void)
{
	const struct regmodel_trace *entry;
	int error;

	fixture_init(0x5611U);
	regmodel_poke(&fx.model, LCTL, 4, 0x20U);

	error = ace_ctrl_link_power(&fx.io, LINK_BASE, 0, 1);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_INT(regmodel_trace_count(&fx.model), 2);
	expect_trace(0, 1, 4, LCTL, 0x00010020U);
	expect_trace(1, 0, 4, LCTL, 0x00810020U);
	entry = regmodel_trace_at(&fx.model, 0);
	CHECK_EQ_INT(entry->shared, 1);
	CHECK_EQ_INT(entry->under_irq_lock, 1);
	CHECK_EQ_U64(fake_clock_us(), 10U);

	/* A second sublink is independent of the first. */
	regmodel_trace_clear(&fx.model);
	error = ace_ctrl_link_power(&fx.io, LINK_BASE, 3, 1);
	CHECK_EQ_INT(error, 0);
	expect_trace(0, 1, 4, LCTL, 0x00890020U);
	CHECK_EQ_U32(regmodel_peek(&fx.model, LCTL, 4), 0x04890020U);

	/* Off: the request goes and the ready bit follows. */
	regmodel_trace_clear(&fx.model);
	error = ace_ctrl_link_power(&fx.io, LINK_BASE, 0, 0);
	CHECK_EQ_INT(error, 0);
	expect_trace(0, 1, 4, LCTL, 0x04880020U);
	CHECK_EQ_U32(regmodel_peek(&fx.model, LCTL, 4), 0x04080020U);
	error = ace_ctrl_link_power(&fx.io, LINK_BASE, 3, 0);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(regmodel_peek(&fx.model, LCTL, 4), 0x00000020U);

	/* The highest sublink works, the next one is refused. */
	regmodel_trace_clear(&fx.model);
	error = ace_ctrl_link_power(&fx.io, LINK_BASE, 6, 1);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(regmodel_peek(&fx.model, LCTL, 4), 0x20400020U);
	regmodel_trace_clear(&fx.model);
	CHECK_EQ_INT(ace_ctrl_link_power(&fx.io, LINK_BASE, 7, 1), EINVAL);
	CHECK_EQ_INT(regmodel_trace_count(&fx.model), 0);
	CHECK_EQ_INT(ace_ctrl_link_power(&fx.io, 0xFFFFFFF0U, 0, 1), EINVAL);
	CHECK_EQ_INT(regmodel_trace_count(&fx.model), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/*
 * The power wait is 1 ms in steps of 10 us after a first step of 10 us.  A
 * ready bit that follows 1010 us after the request is seen by the read at
 * the deadline (reads at 10, 20, ... 1010 us); one that follows 1011 us
 * after is a timeout, with the final extra read.
 */
static void
test_link_power_deadlines(
	unsigned variant)
{
	int error;

	fixture_init(0x5611U);
	switch (variant) {
	case 0:
		/* Immediately: one read after the first step. */
		fx.cpa_us = 0;
		error = ace_ctrl_link_power(&fx.io, LINK_BASE, 0, 1);
		CHECK_EQ_INT(error, 0);
		CHECK_EQ_INT(regmodel_trace_count(&fx.model), 2);
		break;
	case 1:
		/* After exactly 1010 us: the read at the deadline sees it. */
		fx.cpa_us = 1010U;
		error = ace_ctrl_link_power(&fx.io, LINK_BASE, 0, 1);
		CHECK_EQ_INT(error, 0);
		CHECK_EQ_INT(regmodel_trace_count(&fx.model), 1 + 101);
		CHECK_EQ_U64(fake_clock_us(), 1010U);
		break;
	case 2:
		/* One microsecond later it is a timeout, after one more read. */
		fx.cpa_us = 1011U;
		error = ace_ctrl_link_power(&fx.io, LINK_BASE, 0, 1);
		CHECK_EQ_INT(error, ETIMEDOUT);
		CHECK_EQ_INT(regmodel_trace_count(&fx.model), 1 + 102);
		break;
	case 3:
		/* The same for the way off. */
		regmodel_poke(&fx.model, LCTL, 4, 0x00810000U);
		fx.cpa_us = 1011U;
		error = ace_ctrl_link_power(&fx.io, LINK_BASE, 0, 0);
		CHECK_EQ_INT(error, ETIMEDOUT);
		break;
	case 4:
		regmodel_poke(&fx.model, LCTL, 4, 0x00810000U);
		fx.cpa_us = 1010U;
		error = ace_ctrl_link_power(&fx.io, LINK_BASE, 0, 0);
		CHECK_EQ_INT(error, 0);
		break;
	default:
		/* A link that never answers is a timeout, never a hang. */
		fx.cpa_us = NEVER;
		error = ace_ctrl_link_power(&fx.io, LINK_BASE, 2, 1);
		CHECK_EQ_INT(error, ETIMEDOUT);
		break;
	}
	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/*
 * The stream ownership bits of a link: a 16-bit register changed bit by bit
 * with plain accesses.  Tag 1 is bit 1 (0x0002), tag 15 is bit 15 (0x8000).
 */
static void
test_losidv(void)
{
	int error;

	fixture_init(0x5611U);

	error = ace_ctrl_losidv_set(&fx.io, LINK_BASE, 1, 1);
	CHECK_EQ_INT(error, 0);
	expect_trace(0, 0, 2, LOSIDV, 0x0000U);
	expect_trace(1, 1, 2, LOSIDV, 0x0002U);

	error = ace_ctrl_losidv_set(&fx.io, LINK_BASE, 15, 1);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(regmodel_peek(&fx.model, LOSIDV, 2), 0x8002U);

	error = ace_ctrl_losidv_set(&fx.io, LINK_BASE, 1, 0);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(regmodel_peek(&fx.model, LOSIDV, 2), 0x8000U);

	/* Clearing a bit that is not set changes nothing. */
	error = ace_ctrl_losidv_set(&fx.io, LINK_BASE, 7, 0);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(regmodel_peek(&fx.model, LOSIDV, 2), 0x8000U);

	/* Tags 0 and 16 name no bit of the register and touch nothing. */
	regmodel_trace_clear(&fx.model);
	CHECK_EQ_INT(ace_ctrl_losidv_set(&fx.io, LINK_BASE, 0, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_losidv_set(&fx.io, LINK_BASE, 16, 1), EINVAL);
	CHECK_EQ_INT(ace_ctrl_losidv_set(&fx.io, 0xFFFFFFF0U, 1, 1), EINVAL);
	CHECK_EQ_INT(regmodel_trace_count(&fx.model), 0);

	/* The register is not shared: it is not written under the lock. */
	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/*
 * The interrupt enables: bits 30 and 31 of INTCTL go through the shared
 * update, the stream bits stay.  INTCTL starts at 0x0000000C.
 */
static void
test_irq_enable(void)
{
	const struct regmodel_trace *entry;
	int error;

	fixture_init(0x5611U);
	regmodel_poke(&fx.model, INTCTL, 4, 0x0000000CU);

	error = ace_ctrl_irq_enable(&fx.io, 1);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_INT(regmodel_trace_count(&fx.model), 1);
	expect_trace(0, 1, 4, INTCTL, 0xC000000CU);
	entry = regmodel_trace_at(&fx.model, 0);
	CHECK_EQ_INT(entry->shared, 1);
	CHECK_EQ_INT(entry->under_irq_lock, 1);

	error = ace_ctrl_irq_enable(&fx.io, 0);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(regmodel_peek(&fx.model, INTCTL, 4), 0x0000000CU);

	/* Any nonzero value enables. */
	error = ace_ctrl_irq_enable(&fx.io, 5);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(regmodel_peek(&fx.model, INTCTL, 4), 0xC000000CU);
	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/* One case of the table: a test function and the variant it is given. */
struct test_case {
	void (*run)(unsigned variant);
	unsigned variant;
};

#define CASE(function, variant) { function, variant }

/* Adapters for the cases that take no variant. */
static void case_sequence(unsigned v) { (void)v; test_reset_sequence(); }
static void case_bad(unsigned v) { (void)v; test_reset_bad(); }
static void case_link_power(unsigned v) { (void)v; test_link_power(); }
static void case_losidv(unsigned v) { (void)v; test_losidv(); }
static void case_irq_enable(unsigned v) { (void)v; test_irq_enable(); }

int
main(void)
{
	static const struct test_case cases[] = {
		CASE(case_sequence, 0),
		CASE(test_reset_deadlines, 0),
		CASE(test_reset_deadlines, 1),
		CASE(test_reset_deadlines, 2),
		CASE(test_reset_deadlines, 3),
		CASE(test_reset_deadlines, 4),
		CASE(test_reset_pci_errors, 1),
		CASE(test_reset_pci_errors, 2),
		CASE(test_reset_pci_errors, 3),
		CASE(test_reset_pci_errors, 4),
		CASE(test_reset_pci_errors, 5),
		CASE(test_reset_pci_errors, 6),
		CASE(test_reset_stream_limit, 0),
		CASE(test_reset_stream_limit, 1),
		CASE(case_bad, 0),
		CASE(case_link_power, 0),
		CASE(test_link_power_deadlines, 0),
		CASE(test_link_power_deadlines, 1),
		CASE(test_link_power_deadlines, 2),
		CASE(test_link_power_deadlines, 3),
		CASE(test_link_power_deadlines, 4),
		CASE(test_link_power_deadlines, 5),
		CASE(case_losidv, 0),
		CASE(case_irq_enable, 0)
	};
	unsigned index;
	int failed;

	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		cases[index].run(cases[index].variant);
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-ctrl: case %u failed\n", index);
			failed = 1;
		}
	}
	return failed;
}
