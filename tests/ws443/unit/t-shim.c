/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A test of the SoundWire block control (start, stop, the stream map, the
 * interface count and the activity-timing value), run against the fake
 * register window.
 *
 * Every expected number is worked out by hand and written out here, apart
 * from the driver:
 *   - the link control register has the sublink power request in bit 16 (plus
 *     the sublink number), the power-ready bit in bit 23 (plus the sublink
 *     number) and the interrupt enable in bit 5, so a started link 0 reads
 *     0x00810020;
 *   - the synchronisation period is the 38.4 MHz crystal over four, less one,
 *     which is 0x257F, written together with the update bit 20 as 0x0010257F;
 *   - the clock source is cleared in bits 29:27 of the vendor register, so
 *     all ones becomes 0xC7FFFFFF;
 *   - the stream map holds the lowest channel in bits 3:0, the highest in bits
 *     7:4, the tag in bits 13:8 and the direction in bit 15, so a playback
 *     stream with tag 1 and two channels is 0x0110 and a recording stream with
 *     tag 2 and two channels is 0x8210;
 *   - the activity timing of the platform is the queue bit 0, the idle select
 *     bit 1 = 1, the interface select bits 4:3 = 3 and the interface enable
 *     bit 5 = 1, which is 0x003B.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "ace-sdwshim.h"
#include "check.h"
#include "fake-kern.h"
#include "regmodel.h"

/* The link's block in the multiple-link capability and its registers. */
#define LINK		0x1040U
#define LCTL		0x1044U
#define LSYNC		0x105CU

/* The extended link and the two sublink blocks of the SoundWire registers. */
#define POINTER		0x30000U
#define SUBLINK1	0x8000U
#define SHIM_CAP	0x10U
#define SHIM_MAP2	0x1EU
#define SHIM_MAP3	0x22U
#define VS_CLOCK	0x6004U
#define VS_ACT		0x600EU

#define SPA0		0x00010000U
#define SPA1		0x00020000U
#define CPA0		0x00800000U
#define CPA1		0x01000000U
#define INTEN		0x00000020U
#define SYNCPU		0x00100000U

/* How the model's power-ready bit and update bit answer. */
enum mode {
	MODE_FAST,
	MODE_DELAYED,
	MODE_NEVER
};

static struct spinlock irq_lock;
static struct regmodel model;
static struct drv_ace_io wrapped;

static enum mode cpa_mode;
static unsigned cpa_delay_us;
static enum mode syncpu_mode;
static unsigned syncpu_delay_us;
static int cpa_sticks;

/* The time of the power request, the first read after it, the timing write. */
static int power_asked;
static uint64_t power_asked_at;
static uint64_t first_read_delay;
static int first_read_seen;
static uint64_t timing_written_at;
static unsigned spin_min;
static unsigned spin_max;
static unsigned spin_count;

/* A change a register makes some time after the write that caused it. */
struct pending {
	int armed;
	uint64_t due;
	uint32_t offset;
	uint32_t mask;
	uint32_t value;
};

static struct pending pend_cpa;
static struct pending pend_sync;

static void
pending_set(
	struct pending *pend,
	uint64_t delay,
	uint32_t offset,
	uint32_t mask,
	uint32_t value)
{
	pend->armed = 1;
	pend->due = fake_clock_us() + delay;
	pend->offset = offset;
	pend->mask = mask;
	pend->value = value;
}

static void
pending_apply(
	struct pending *pend)
{
	uint32_t current;

	if (!pend->armed || fake_clock_us() < pend->due)
		return;
	pend->armed = 0;
	current = regmodel_peek(&model, pend->offset, 4);
	current = (current & ~pend->mask) | (pend->value & pend->mask);
	regmodel_poke(&model, pend->offset, 4, current);
}

/*
 * The power-ready bits follow the power requests: bit 23 + n follows bit
 * 16 + n.
 */
static void
on_lctl(
	struct regmodel *m,
	uint32_t offset,
	uint32_t value,
	void *context)
{
	uint32_t want;

	(void)m;
	(void)context;
	if ((value & 0x007F0000U) != 0 && !first_read_seen) {
		power_asked = 1;
		power_asked_at = fake_clock_us();
		first_read_delay = 0;
	}
	if (cpa_mode == MODE_NEVER)
		return;
	if (cpa_sticks && (value & 0x007F0000U) == 0)
		return;
	want = (value & 0x007F0000U) << 7;
	if (cpa_mode == MODE_FAST) {
		regmodel_poke(&model, offset, 4,
			      (value & ~0x3F800000U) | want);
		return;
	}
	pending_set(&pend_cpa, cpa_delay_us, offset, 0x3F800000U, want);
}

/* The update bit clears itself when the link is active. */
static void
on_lsync(
	struct regmodel *m,
	uint32_t offset,
	uint32_t value,
	void *context)
{
	(void)m;
	(void)context;
	if (syncpu_mode == MODE_NEVER)
		return;
	if (syncpu_mode == MODE_FAST) {
		regmodel_poke(&model, offset, 4, value & ~SYNCPU);
		return;
	}
	pending_set(&pend_sync, syncpu_delay_us, offset, SYNCPU, 0);
}

static void
on_timing(
	struct regmodel *m,
	uint32_t offset,
	uint32_t value,
	void *context)
{
	(void)m;
	(void)offset;
	(void)value;
	(void)context;
	timing_written_at = fake_clock_us();
}

static void
w_spin(
	void *context,
	unsigned microseconds)
{
	if (spin_count == 0 || microseconds < spin_min)
		spin_min = microseconds;
	if (spin_count == 0 || microseconds > spin_max)
		spin_max = microseconds;
	spin_count++;
	regmodel_io(&model)->spin_us(context, microseconds);
}

static uint32_t
w_read32(
	void *context,
	uint32_t offset)
{
	if (offset == LCTL && power_asked && !first_read_seen) {
		first_read_seen = 1;
		first_read_delay = fake_clock_us() - power_asked_at;
	}
	pending_apply(&pend_cpa);
	pending_apply(&pend_sync);
	return regmodel_io(&model)->read32(context, offset);
}

/*
 * The shared update the controller's own code does: the same register
 * update under the interrupt lock.
 */
static void
w_update(
	void *context,
	uint32_t offset,
	uint32_t mask,
	uint32_t value)
{
	unsigned long saved;

	saved = spin_lock_irqsave(&irq_lock);
	regmodel_io(&model)->update_shared32(context, offset, mask, value);
	spin_unlock_irqrestore(&irq_lock, saved);
}

static void
add_rule(
	uint32_t offset,
	unsigned width,
	int shared,
	regmodel_write_rule_t rule)
{
	struct regmodel_rule entry;

	memset(&entry, 0, sizeof(entry));
	entry.offset = offset;
	entry.width = width;
	entry.shared = shared;
	entry.on_write = rule;
	regmodel_register(&model, &entry);
}

/*
 * Builds the model for the registers of one sublink and starts from the
 * given contents.
 */
static void
setup(
	unsigned sublink,
	uint32_t lvsctl,
	uint32_t lsync,
	uint16_t actmctl)
{
	struct regmodel_window window;
	uint32_t shim;

	memset(&pend_cpa, 0, sizeof(pend_cpa));
	memset(&pend_sync, 0, sizeof(pend_sync));
	cpa_mode = MODE_FAST;
	syncpu_mode = MODE_FAST;
	cpa_delay_us = 0;
	syncpu_delay_us = 0;
	cpa_sticks = 0;
	power_asked = 0;
	power_asked_at = 0;
	first_read_delay = 0;
	first_read_seen = 0;
	timing_written_at = 0;
	spin_min = 0;
	spin_max = 0;
	spin_count = 0;
	spin_init(&irq_lock, 200, "irq");
	regmodel_init(&model, &irq_lock);
	shim = POINTER + sublink * SUBLINK1;

	/* Only the registers the block may touch are reachable. */
	regmodel_range(&model, LCTL, LCTL + 4U);
	regmodel_range(&model, LSYNC, LSYNC + 4U);
	regmodel_range(&model, shim + SHIM_CAP, shim + SHIM_CAP + 2U);
	regmodel_range(&model, shim + SHIM_MAP2, shim + SHIM_MAP3 + 2U);
	regmodel_range(&model, shim + VS_CLOCK, shim + VS_CLOCK + 4U);
	regmodel_range(&model, shim + VS_ACT, shim + VS_ACT + 2U);
	add_rule(LCTL, 4, 1, on_lctl);
	add_rule(LSYNC, 4, 0, on_lsync);
	add_rule(shim + SHIM_CAP, 2, 0, NULL);
	add_rule(shim + SHIM_MAP2, 2, 0, NULL);
	add_rule(shim + SHIM_MAP3, 2, 0, NULL);
	add_rule(shim + VS_CLOCK, 4, 0, NULL);
	add_rule(shim + VS_ACT, 2, 0, on_timing);

	/* The SoundWire registers are reachable only while the link is on. */
	memset(&window, 0, sizeof(window));
	window.start = shim;
	window.end = shim + SUBLINK1;
	window.spa_offset = LCTL;
	window.spa_mask = SPA0 << sublink;
	regmodel_add_window(&model, &window);

	regmodel_poke(&model, shim + VS_CLOCK, 4, lvsctl);
	regmodel_poke(&model, LSYNC, 4, lsync);
	regmodel_poke(&model, shim + VS_ACT, 2, actmctl);

	/* The table the driver gets: the model's, with the lock around updates. */
	wrapped = *regmodel_io(&model);
	wrapped.read32 = w_read32;
	wrapped.spin_us = w_spin;
	wrapped.update_shared32 = w_update;
}

static void
finish(void)
{
	regmodel_free(&model);
}

/* The link as the driver is given it. */
static void
link_set(
	struct ace_sdw_link *link,
	unsigned sublink)
{
	memset(link, 0, sizeof(*link));
	link->link_offset = LINK;
	link->ext_pointer = POINTER;
	link->sublink = sublink;

	/* The first sublink owns the synchronisation period, as the driver gives it to the first link in use. */
	link->sync_owner = (sublink == 0U) ? 1U : 0U;
}

/* The properties of the platform: only the two interface fields. */
static void
acpi_x9(
	struct ace_acpi_link *acpi)
{
	memset(acpi, 0, sizeof(*acpi));
	acpi->present = ACE_ACPI_LINK_HAS_DOAIS | ACE_ACPI_LINK_HAS_DODS;
	acpi->doais = 3;
	acpi->dods = 1;
}

/* Finds the first traced write to an offset at or after an index. */
static int
find_write(
	size_t from,
	uint32_t offset,
	int use_value,
	uint32_t value)
{
	size_t index;
	const struct regmodel_trace *entry;

	for (index = from; index < regmodel_trace_count(&model); index++) {
		entry = regmodel_trace_at(&model, index);
		if (entry->write && entry->offset == offset &&
		    (!use_value || entry->value == value))
			return (int)index;
	}
	return -1;
}

static unsigned
count_writes(
	uint32_t offset)
{
	size_t index;
	unsigned count;
	const struct regmodel_trace *entry;

	count = 0;
	for (index = 0; index < regmodel_trace_count(&model); index++) {
		entry = regmodel_trace_at(&model, index);
		if (entry->write && entry->offset == offset)
			count++;
	}
	return count;
}

/* The values of the activity-timing register, all fields worked by hand. */
static void
test_actmctl_value(void)
{
	struct ace_acpi_link acpi;

	/* A call without properties gives 0. */
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(NULL), 0);

	/* The platform provides the two interface fields only. */
	acpi_x9(&acpi);
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0x003B);

	/* Nothing provided: the defaults give the same value. */
	memset(&acpi, 0, sizeof(acpi));
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0x003B);

	/* Values that were not provided are ignored, whatever they hold. */
	acpi.clde = 1;
	acpi.doaise2 = 1;
	acpi.dodse2 = 3;
	acpi.clds = 0x1F;
	acpi.clss = 1;
	acpi.doaise = 0;
	acpi.doais = 0;
	acpi.dodse = 1;
	acpi.dods = 0;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0x003B);

	/*
	 * Everything provided and set: bit 15 (0x8000), bit 14 (0x4000),
	 * bits 13:12 = 3 (0x3000), bits 11:7 = 0x1F (0x0F80), bit 6 (0x40),
	 * bit 5 = 0, bits 4:3 = 0, bit 2 (0x04), bit 1 = 0 and bit 0.  The sum
	 * is 0x8000 + 0x4000 + 0x3000 + 0x0F80 + 0x40 + 0x04 + 0x01 = 0xFFC5.
	 */
	acpi.present = 0x3FFFU;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0xFFC5);

	/* Everything provided and zero: the queue bit alone. */
	memset(&acpi, 0, sizeof(acpi));
	acpi.present = 0x3FFFU;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0x0001);

	/*
	 * Every field 1: bit 15, bit 14, bits 13:12 = 1 (0x1000), bits 11:7 =
	 * 1 (0x0080), bit 6, bit 5, bits 4:3 = 1 (0x08), bit 2, bit 1, bit 0:
	 * 0x8000 + 0x4000 + 0x1000 + 0x0080 + 0x40 + 0x20 + 0x08 + 0x04 +
	 * 0x02 + 0x01 = 0xD0EF.
	 */
	acpi.clde = 1;
	acpi.doaise2 = 1;
	acpi.dodse2 = 1;
	acpi.clds = 1;
	acpi.clss = 1;
	acpi.doaise = 1;
	acpi.doais = 1;
	acpi.dodse = 1;
	acpi.dods = 1;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0xD0EF);

	/*
	 * A value wider than its field is cut: 3 in a one-bit field is 1
	 * (0x8000), 2 in a one-bit field is 0, 7 in the two-bit field is 3
	 * (0x3000), 0x20 in the five-bit field is 0 and 4 in the two-bit
	 * field is 0.  The sum with the queue bit is 0xB001.
	 */
	memset(&acpi, 0, sizeof(acpi));
	acpi.present = 0x3FFFU;
	acpi.clde = 3;
	acpi.doaise2 = 2;
	acpi.dodse2 = 7;
	acpi.clds = 0x20;
	acpi.doais = 4;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0xB001);

	/*
	 * A value of 2 in a one-bit field is cut to 0, so with the other
	 * fields 0 only the queue bit is left.
	 */
	memset(&acpi, 0, sizeof(acpi));
	acpi.present = 0x3FFFU;
	acpi.clde = 2;
	acpi.doaise2 = 2;
	acpi.clss = 2;
	acpi.doaise = 2;
	acpi.dodse = 2;
	acpi.dods = 2;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0x0001);

	/*
	 * A value of 0x3F in the five-bit field is cut to 0x1F: 0x1F << 7 is
	 * 0x0F80, and the queue bit makes 0x0F81.
	 */
	memset(&acpi, 0, sizeof(acpi));
	acpi.present = 0x3FFFU;
	acpi.clds = 0x3F;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0x0F81);

	/*
	 * One field provided at a time over the defaults (0x003B): clds = 5
	 * adds 5 << 7 = 0x280; doaise = 0 removes 0x20; dods = 0 removes 0x02;
	 * doais = 1 turns bits 4:3 from 3 to 1, removing 0x10; clss = 1 adds
	 * 0x40; dodse = 1 adds 0x04; dodse2 = 2 adds 0x2000; doaise2 = 1 adds
	 * 0x4000; clde = 1 adds 0x8000.
	 */
	memset(&acpi, 0, sizeof(acpi));
	acpi.present = ACE_ACPI_LINK_HAS_CLDS;
	acpi.clds = 5;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0x003B + 0x0280);
	memset(&acpi, 0, sizeof(acpi));
	acpi.present = ACE_ACPI_LINK_HAS_DOAISE;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0x001B);
	memset(&acpi, 0, sizeof(acpi));
	acpi.present = ACE_ACPI_LINK_HAS_DODS;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0x0039);
	memset(&acpi, 0, sizeof(acpi));
	acpi.present = ACE_ACPI_LINK_HAS_DOAIS;
	acpi.doais = 1;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0x002B);
	memset(&acpi, 0, sizeof(acpi));
	acpi.present = ACE_ACPI_LINK_HAS_CLSS;
	acpi.clss = 1;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0x007B);
	memset(&acpi, 0, sizeof(acpi));
	acpi.present = ACE_ACPI_LINK_HAS_DODSE;
	acpi.dodse = 1;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0x003F);
	memset(&acpi, 0, sizeof(acpi));
	acpi.present = ACE_ACPI_LINK_HAS_DODSE2;
	acpi.dodse2 = 2;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0x203B);
	memset(&acpi, 0, sizeof(acpi));
	acpi.present = ACE_ACPI_LINK_HAS_DOAISE2;
	acpi.doaise2 = 1;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0x403B);
	memset(&acpi, 0, sizeof(acpi));
	acpi.present = ACE_ACPI_LINK_HAS_CLDE;
	acpi.clde = 1;
	CHECK_EQ_U32(ace_sdwshim_actmctl_value(&acpi), 0x803B);
}

/* A whole start, a map and unmap of each direction, and a stop. */
static void
test_start_map_stop(void)
{
	struct ace_sdw_link link;
	struct ace_acpi_link acpi;
	struct ace_pdi_caps caps;
	const struct regmodel_trace *entry;
	size_t index;
	int spa;
	int clock;
	int sync;
	int inten;
	int timing;
	int off_inten;
	int off_spa;

	/* The clock-source register starts as all ones, the timing as junk. */
	setup(0, 0xFFFFFFFFU, 0xAB012345U, 0xFFFF);
	link_set(&link, 0);
	acpi_x9(&acpi);
	regmodel_poke(&model, POINTER + SHIM_CAP, 2, 0x0321);

	/* Starts the link. */
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), 0);
	CHECK_EQ_U32(fake_failures(), 0);

	/* The final register contents, by hand. */
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4), 0x00810020);
	CHECK_EQ_U32(regmodel_peek(&model, POINTER + VS_CLOCK, 4),
		     0xC7FFFFFF);
	CHECK_EQ_U32(regmodel_peek(&model, LSYNC, 4), 0xAB00257F);
	CHECK_EQ_U32(regmodel_peek(&model, POINTER + VS_ACT, 2), 0x003B);

	/* The ready bit is first looked at 10 to 15 microseconds after the
	 * request, the timing register is followed by 10 to 15 microseconds
	 * of waiting, and every busy wait is 10 to 15 microseconds. */
	CHECK(first_read_delay >= 10);
	CHECK(first_read_delay <= 15);
	CHECK(fake_clock_us() - timing_written_at >= 10);
	CHECK(fake_clock_us() - timing_written_at <= 15);
	CHECK(spin_count > 0);
	CHECK(spin_min >= 10);
	CHECK(spin_max <= 15);

	/* The synchronisation register was written once, with the update bit. */
	CHECK_EQ_U32(count_writes(LSYNC), 1);
	CHECK(find_write(0, LSYNC, 1, 0xAB10257FU) >= 0);

	/* The timing register was written once, as 16 bits. */
	CHECK_EQ_U32(count_writes(POINTER + VS_ACT), 1);
	CHECK_EQ_U32(count_writes(POINTER + VS_CLOCK), 1);

	/* The steps come in the order: power, clock, sync, interrupt, timing. */
	spa = find_write(0, LCTL, 1, SPA0 | 0);
	clock = find_write(0, POINTER + VS_CLOCK, 0, 0);
	sync = find_write(0, LSYNC, 0, 0);
	inten = find_write(0, LCTL, 1, 0x00810020U);
	timing = find_write(0, POINTER + VS_ACT, 0, 0);
	CHECK(spa >= 0);
	CHECK(clock > spa);
	CHECK(sync > clock);
	CHECK(inten > sync);
	CHECK(timing > inten);

	/* Every write to the shared register is made under the lock. */
	for (index = 0; index < regmodel_trace_count(&model); index++) {
		entry = regmodel_trace_at(&model, index);
		if (entry->write && entry->offset == LCTL) {
			CHECK(entry->shared);
			CHECK(entry->under_irq_lock);
		}
	}

	/* The block has bidirectional, input and output interfaces. */
	memset(&caps, 0xFF, sizeof(caps));
	CHECK_EQ_INT(ace_sdwshim_pdi_caps(&wrapped, &link, &caps), 0);
	CHECK_EQ_U32(caps.input, 1);
	CHECK_EQ_U32(caps.output, 2);
	CHECK_EQ_U32(caps.bidirectional, 3);

	/* Maps playback interface 2: lowest 0, highest 1, tag 1, direction 0. */
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, &link, 2, 1, 2, 0), 0);
	CHECK_EQ_U32(regmodel_peek(&model, POINTER + SHIM_MAP2, 2), 0x0110);

	/* Maps recording interface 3: tag 2, two channels, direction bit 15. */
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, &link, 3, 2, 2, 1), 0);
	CHECK_EQ_U32(regmodel_peek(&model, POINTER + SHIM_MAP3, 2), 0x8210);

	/* The widest tag and channel count: tag 63 (0x3F00), highest 15. */
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, &link, 2, 63, 16, 0), 0);
	CHECK_EQ_U32(regmodel_peek(&model, POINTER + SHIM_MAP2, 2), 0x3FF0);

	/* One channel: highest 0, with tag 5 and direction 1. */
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, &link, 3, 5, 1, 1), 0);
	CHECK_EQ_U32(regmodel_peek(&model, POINTER + SHIM_MAP3, 2), 0x8500);

	/* Removes both maps: tag 0 writes all zero, whatever the rest. */
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, &link, 2, 0, 0, 0), 0);
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, &link, 3, 0, 99, 1), 0);
	CHECK_EQ_U32(regmodel_peek(&model, POINTER + SHIM_MAP2, 2), 0);
	CHECK_EQ_U32(regmodel_peek(&model, POINTER + SHIM_MAP3, 2), 0);

	/* Stops the link: the interrupt goes off first, then the power. */
	regmodel_trace_clear(&model);
	CHECK_EQ_INT(ace_sdwshim_stop(&wrapped, &link, &acpi), 0);
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4), 0);
	off_inten = find_write(0, LCTL, 1, SPA0 | CPA0);
	off_spa = find_write(off_inten + 1, LCTL, 1, CPA0);
	CHECK(off_inten >= 0);
	CHECK(off_spa > off_inten);
	CHECK_EQ_U32(fake_failures(), 0);
	finish();
}

/* The second sublink uses its own block and leaves the sync alone. */
static void
test_second_sublink(void)
{
	struct ace_sdw_link link;
	struct ace_acpi_link acpi;

	setup(1, 0, 0x12345678U, 0);
	link_set(&link, 1);
	acpi_x9(&acpi);

	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), 0);

	/* Power request bit 17, ready bit 24, interrupt enable bit 5. */
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4), 0x01020020);
	CHECK_EQ_U32(regmodel_peek(&model, POINTER + SUBLINK1 + VS_ACT, 2),
		     0x003B);
	CHECK_EQ_U32(regmodel_peek(&model, POINTER + SUBLINK1 + VS_CLOCK, 4),
		     0);

	/* The synchronisation register belongs to the first sublink. */
	CHECK_EQ_U32(count_writes(LSYNC), 0);
	CHECK_EQ_U32(regmodel_peek(&model, LSYNC, 4), 0x12345678);

	/* The map lands in the block of the sublink. */
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, &link, 2, 1, 2, 0), 0);
	CHECK_EQ_U32(regmodel_peek(&model, POINTER + SUBLINK1 + SHIM_MAP2, 2),
		     0x0110);
	CHECK_EQ_INT(ace_sdwshim_stop(&wrapped, &link, &acpi), 0);
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	finish();
}

/* The synchronisation period is written by the link that owns it, whichever sublink that is. */
static void
test_sync_owner_second(void)
{
	struct ace_sdw_link link;
	struct ace_acpi_link acpi;

	setup(1, 0, 0, 0);
	link_set(&link, 1);
	link.sync_owner = 1;
	acpi_x9(&acpi);

	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), 0);

	/* The period is written once, with the update bit, and the hardware cleared that bit. */
	CHECK_EQ_U32(count_writes(LSYNC), 1);
	CHECK(find_write(0, LSYNC, 1, 0x0010257FU) >= 0);
	CHECK_EQ_U32(regmodel_peek(&model, LSYNC, 4), 0x0000257F);
	CHECK_EQ_INT(ace_sdwshim_stop(&wrapped, &link, &acpi), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	finish();
}

/* A link that was never started can be stopped: the power it never had is already gone. */
static void
test_stop_unstarted(void)
{
	struct ace_sdw_link link;
	struct ace_acpi_link acpi;

	setup(1, 0, 0, 0);
	link_set(&link, 1);
	acpi_x9(&acpi);

	CHECK_EQ_INT(ace_sdwshim_stop(&wrapped, &link, &acpi), 0);
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	finish();
}

/* The last sublink the power bits can hold uses bits 22 and 29. */
static void
test_last_sublink(void)
{
	struct ace_sdw_link link;
	struct ace_acpi_link acpi;

	setup(6, 0, 0, 0);
	link_set(&link, 6);
	acpi_x9(&acpi);
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), 0);

	/* Power request 1 << 22 = 0x400000, ready 1 << 29, interrupt 0x20. */
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4), 0x20400020);
	CHECK_EQ_U32(regmodel_peek(&model, POINTER + 6U * SUBLINK1 + VS_ACT, 2),
		     0x003B);
	CHECK_EQ_INT(ace_sdwshim_stop(&wrapped, &link, &acpi), 0);
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	finish();
}

/* A pointer other than the supported one is refused before any access. */
static void
test_pointer(void)
{
	struct ace_sdw_link link;
	struct ace_acpi_link acpi;
	struct ace_pdi_caps caps;

	setup(0, 0, 0, 0);
	link_set(&link, 0);
	acpi_x9(&acpi);

	/* One block further on is refused, and so is 0. */
	link.ext_pointer = POINTER + 0x1000U;
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), ENODEV);
	CHECK_EQ_U32(regmodel_trace_count(&model), 0);
	CHECK_EQ_U32(fake_log_count("ace: sdw extended pointer 0x31000, "
				    "expected 0x30000"), 1);
	link.ext_pointer = 0;
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), ENODEV);
	CHECK_EQ_U32(regmodel_trace_count(&model), 0);

	/* A stop does not depend on the pointer: it only needs the power bits. */
	link.ext_pointer = POINTER;
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), 0);
	link.ext_pointer = 0;
	CHECK_EQ_INT(ace_sdwshim_stop(&wrapped, &link, &acpi), 0);
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4), 0);
	regmodel_trace_clear(&model);

	/* The other calls refuse such a link without touching a register. */
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, &link, 2, 1, 2, 0), EINVAL);
	CHECK_EQ_INT(ace_sdwshim_pdi_caps(&wrapped, &link, &caps), EINVAL);
	CHECK_EQ_U32(regmodel_trace_count(&model), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	finish();
}

/* The number of interfaces: four are needed, in any direction. */
static void
test_pdi_caps(void)
{
	struct ace_sdw_link link;
	struct ace_pdi_caps caps;

	setup(0, 0, 0, 0);
	link_set(&link, 0);
	regmodel_poke(&model, POINTER + SHIM_CAP, 2, 0x0000);
	regmodel_poke(&model, LCTL, 4, SPA0 | CPA0);

	/* Three in total is too few; the counts are stored all the same. */
	regmodel_poke(&model, POINTER + SHIM_CAP, 2, 0x0102);
	memset(&caps, 0xFF, sizeof(caps));
	CHECK_EQ_INT(ace_sdwshim_pdi_caps(&wrapped, &link, &caps), ENODEV);
	CHECK_EQ_U32(caps.input, 2);
	CHECK_EQ_U32(caps.output, 0);
	CHECK_EQ_U32(caps.bidirectional, 1);

	/* Four in total is enough: 2 input, 1 output, 1 bidirectional. */
	regmodel_poke(&model, POINTER + SHIM_CAP, 2, 0x0112);
	CHECK_EQ_INT(ace_sdwshim_pdi_caps(&wrapped, &link, &caps), 0);
	CHECK_EQ_U32(caps.input, 2);
	CHECK_EQ_U32(caps.output, 1);
	CHECK_EQ_U32(caps.bidirectional, 1);

	/* Four bidirectional ones are enough too. */
	regmodel_poke(&model, POINTER + SHIM_CAP, 2, 0x0400);
	CHECK_EQ_INT(ace_sdwshim_pdi_caps(&wrapped, &link, &caps), 0);
	CHECK_EQ_U32(caps.input, 0);
	CHECK_EQ_U32(caps.output, 0);
	CHECK_EQ_U32(caps.bidirectional, 4);

	/* None at all. */
	regmodel_poke(&model, POINTER + SHIM_CAP, 2, 0x0000);
	CHECK_EQ_INT(ace_sdwshim_pdi_caps(&wrapped, &link, &caps), ENODEV);

	/* The widest counts: 15 input, 15 output, 31 bidirectional. */
	regmodel_poke(&model, POINTER + SHIM_CAP, 2, 0x1FFF);
	CHECK_EQ_INT(ace_sdwshim_pdi_caps(&wrapped, &link, &caps), 0);
	CHECK_EQ_U32(caps.input, 15);
	CHECK_EQ_U32(caps.output, 15);
	CHECK_EQ_U32(caps.bidirectional, 31);
	CHECK_EQ_U32(fake_failures(), 0);
	finish();
}

/* Bad arguments are refused before any register is touched. */
static void
test_arguments(void)
{
	struct ace_sdw_link link;
	struct ace_acpi_link acpi;
	struct ace_pdi_caps caps;
	struct drv_ace_io bare;

	setup(0, 0, 0, 0);
	link_set(&link, 0);
	acpi_x9(&acpi);
	regmodel_poke(&model, LCTL, 4, SPA0 | CPA0);
	regmodel_range(&model, POINTER + 0x16U + 4U * 63U, POINTER + 0x18U + 4U * 63U);

	/* The interface number: 0 and 1 are reserved, 64 and more do not fit. */
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, &link, 0, 1, 2, 0), EINVAL);
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, &link, 1, 1, 2, 0), EINVAL);
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, &link, 64, 1, 2, 0),
		     EINVAL);

	/* The tag: 64 does not fit in 6 bits. */
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, &link, 2, 64, 2, 0), EINVAL);

	/* The channel count: 0 and 17 are out of range for a real tag. */
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, &link, 2, 1, 0, 0), EINVAL);
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, &link, 2, 1, 17, 0), EINVAL);

	/* Nothing was written. */
	CHECK_EQ_U32(regmodel_trace_count(&model), 0);

	/* The last interface that fits is accepted. */
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, &link, 63, 1, 2, 0), 0);

	/* Missing arguments. */
	CHECK_EQ_INT(ace_sdwshim_start(NULL, &link, &acpi), EINVAL);
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, NULL, &acpi), EINVAL);
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, NULL), EINVAL);
	CHECK_EQ_INT(ace_sdwshim_stop(NULL, &link, &acpi), EINVAL);
	CHECK_EQ_INT(ace_sdwshim_stop(&wrapped, NULL, &acpi), EINVAL);
	CHECK_EQ_INT(ace_sdwshim_stop(&wrapped, &link, NULL), EINVAL);
	CHECK_EQ_INT(ace_sdwshim_pdi_map(NULL, &link, 2, 1, 2, 0), EINVAL);
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&wrapped, NULL, 2, 1, 2, 0), EINVAL);
	CHECK_EQ_INT(ace_sdwshim_pdi_caps(NULL, &link, &caps), EINVAL);
	CHECK_EQ_INT(ace_sdwshim_pdi_caps(&wrapped, NULL, &caps), EINVAL);
	CHECK_EQ_INT(ace_sdwshim_pdi_caps(&wrapped, &link, NULL), EINVAL);

	/* A sublink number the power bits cannot hold. */
	link.sublink = 7;
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), EINVAL);
	CHECK_EQ_INT(ace_sdwshim_stop(&wrapped, &link, &acpi), EINVAL);
	link.sublink = 0;

	/* A table that lacks the shared update is refused. */
	bare = wrapped;
	bare.update_shared32 = NULL;
	CHECK_EQ_INT(ace_sdwshim_start(&bare, &link, &acpi), EINVAL);
	bare = wrapped;
	bare.now_us = NULL;
	CHECK_EQ_INT(ace_sdwshim_start(&bare, &link, &acpi), EINVAL);
	bare = wrapped;
	bare.write16 = NULL;
	CHECK_EQ_INT(ace_sdwshim_pdi_map(&bare, &link, 2, 1, 2, 0), EINVAL);
	CHECK_EQ_U32(fake_failures(), 0);
	finish();
}

/* A power-ready bit that comes late, or never. */
static void
test_power_wait(void)
{
	struct ace_sdw_link link;
	struct ace_acpi_link acpi;
	uint64_t before;
	uint64_t elapsed;

	link_set(&link, 0);
	acpi_x9(&acpi);

	/* Ready after 1 ms: inside the wait of about 1.2 ms. */
	setup(0, 0, 0, 0);
	cpa_mode = MODE_DELAYED;
	cpa_delay_us = 1000;
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), 0);
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4) & CPA0, CPA0);
	finish();

	/* Ready after 5 ms: too late.  The link is powered down again. */
	setup(0, 0, 0, 0);
	cpa_mode = MODE_DELAYED;
	cpa_delay_us = 5000;
	before = fake_clock_us();
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), ETIMEDOUT);
	elapsed = fake_clock_us() - before;
	CHECK(elapsed >= 1200);
	CHECK(elapsed < 1500);
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4) & (SPA0 | INTEN), 0);

	/* Nothing past the power request was programmed. */
	CHECK_EQ_U32(count_writes(LSYNC), 0);
	CHECK_EQ_U32(count_writes(POINTER + VS_ACT), 0);
	CHECK_EQ_U32(count_writes(POINTER + VS_CLOCK), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	finish();

	/* Never ready. */
	setup(0, 0, 0, 0);
	cpa_mode = MODE_NEVER;
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), ETIMEDOUT);
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4) & (SPA0 | INTEN), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	finish();
}

/* A synchronisation bit that stays set. */
static void
test_sync_wait(void)
{
	struct ace_sdw_link link;
	struct ace_acpi_link acpi;
	uint64_t before;
	uint64_t elapsed;

	link_set(&link, 0);
	acpi_x9(&acpi);

	/* The bit falls after 1 ms: the start succeeds. */
	setup(0, 0, 0, 0);
	syncpu_mode = MODE_DELAYED;
	syncpu_delay_us = 1000;
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), 0);
	CHECK_EQ_U32(regmodel_peek(&model, LSYNC, 4), 0x257F);
	finish();

	/* The bit never falls: the start fails and the link is powered down. */
	setup(0, 0, 0, 0);
	syncpu_mode = MODE_NEVER;
	before = fake_clock_us();
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), ETIMEDOUT);
	elapsed = fake_clock_us() - before;
	CHECK(elapsed >= 1200);
	CHECK(elapsed < 1500);
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4), 0);

	/* The interrupt and the timing were not reached. */
	CHECK_EQ_U32(count_writes(POINTER + VS_ACT), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	finish();
}

/* A stop whose ready bit stays up still switches the link off. */
static void
test_stop_stuck(void)
{
	struct ace_sdw_link link;
	struct ace_acpi_link acpi;

	link_set(&link, 0);
	acpi_x9(&acpi);
	setup(0, 0, 0, 0);
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), 0);
	cpa_sticks = 1;
	CHECK_EQ_INT(ace_sdwshim_stop(&wrapped, &link, &acpi), ETIMEDOUT);

	/* The requests are off even though the ready bit did not fall. */
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4) & (SPA0 | INTEN), 0);
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4) & CPA0, CPA0);
	CHECK_EQ_U32(fake_failures(), 0);
	finish();
}

/* A restart after a stop gives the same state as the first start. */
static void
test_restart(void)
{
	struct ace_sdw_link link;
	struct ace_acpi_link acpi;

	link_set(&link, 0);
	acpi_x9(&acpi);
	setup(0, 0xFFFFFFFFU, 0, 0xFFFF);
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), 0);
	CHECK_EQ_INT(ace_sdwshim_stop(&wrapped, &link, &acpi), 0);

	/* The block's registers lose their content with the power. */
	regmodel_poke(&model, POINTER + VS_ACT, 2, 0);
	CHECK_EQ_INT(ace_sdwshim_start(&wrapped, &link, &acpi), 0);
	CHECK_EQ_U32(regmodel_peek(&model, LCTL, 4), 0x00810020);
	CHECK_EQ_U32(regmodel_peek(&model, POINTER + VS_ACT, 2), 0x003B);
	CHECK_EQ_U32(fake_failures(), 0);
	finish();
}

int
main(void)
{
	static void (*const cases[])(void) = {
		test_actmctl_value,
		test_start_map_stop,
		test_second_sublink,
		test_sync_owner_second,
		test_stop_unstarted,
		test_last_sublink,
		test_pointer,
		test_pdi_caps,
		test_arguments,
		test_power_wait,
		test_sync_wait,
		test_stop_stuck,
		test_restart
	};
	unsigned index;
	int failed;

	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		cases[index]();
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-shim: case %u failed\n", index);
			failed = 1;
		}
	}
	if (!failed)
		printf("t-shim: all passed\n");
	return failed;
}
