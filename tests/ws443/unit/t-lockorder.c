/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A test of the fake kernel's lock order check.
 *
 * The driver's locks share one rank, which the kernel does not check, so the
 * fake knows them by name and holds them to the order of the design's lock
 * table: ctl_mutex, amp_mutex, codec_mutex, spi_mutex, sdw_mutex, irq_lock,
 * and after the last the audio framework's device lock.  A lock outside the
 * table follows the rank rule.  A lock taken twice is a failure whatever its
 * place.
 */

#include "check.h"
#include "fake-kern.h"

#define NAMES 7U

static struct mutex ctl;
static struct mutex amp;
static struct mutex codec;
static struct mutex spi;
static struct mutex sdw;
static struct spinlock irq;
static struct spinlock device;

/* Makes the seven locks, all at the one rank the driver uses. */
static void
locks_init(void)
{
	mutex_init(&ctl, LOCK_RANK_DEVICE, "ctl_mutex");
	mutex_init(&amp, LOCK_RANK_DEVICE, "amp_mutex");
	mutex_init(&codec, LOCK_RANK_DEVICE, "codec_mutex");
	mutex_init(&spi, LOCK_RANK_DEVICE, "spi_mutex");
	mutex_init(&sdw, LOCK_RANK_DEVICE, "sdw_mutex");
	spin_init(&irq, LOCK_RANK_DEVICE, "irq_lock");
	spin_init(&device, LOCK_RANK_DEVICE, "audio-device");
}

/* Every lock taken from the first to the last of the table is allowed. */
static void
test_table_order_passes(void)
{
	unsigned long flags;
	unsigned long device_flags;

	locks_init();
	mutex_lock(&ctl);
	mutex_lock(&amp);
	mutex_lock(&codec);
	mutex_lock(&spi);
	mutex_lock(&sdw);
	flags = spin_lock_irqsave(&irq);
	device_flags = spin_lock_irqsave(&device);
	spin_unlock_irqrestore(&device, device_flags);
	spin_unlock_irqrestore(&irq, flags);
	mutex_unlock(&sdw);
	mutex_unlock(&spi);
	mutex_unlock(&codec);
	mutex_unlock(&amp);
	mutex_unlock(&ctl);
	CHECK_EQ_INT(fake_failures(), 0);
}

/* Skipping locks is allowed as long as the order holds. */
static void
test_skipping_passes(void)
{
	unsigned long flags;

	locks_init();
	mutex_lock(&ctl);
	mutex_lock(&sdw);
	flags = spin_lock_irqsave(&irq);
	spin_unlock_irqrestore(&irq, flags);
	mutex_unlock(&sdw);
	mutex_unlock(&ctl);
	CHECK_EQ_INT(fake_failures(), 0);
}

/* A lock that comes earlier in the table, taken later, is a failure. */
static void
test_reversed_fails(void)
{
	locks_init();
	fake_expect_begin();
	mutex_lock(&sdw);
	mutex_lock(&codec);
	mutex_unlock(&codec);
	mutex_unlock(&sdw);
	CHECK_EQ_INT(fake_expect_end(), 1);

	/* The first and the last of the mutexes. */
	fake_expect_begin();
	mutex_lock(&amp);
	mutex_lock(&ctl);
	mutex_unlock(&ctl);
	mutex_unlock(&amp);
	CHECK_EQ_INT(fake_expect_end(), 1);

	/* A mutex taken under the spinlock is the spinlock rule's failure. */
	fake_expect_begin();
	spin_lock(&irq);
	mutex_lock(&spi);
	mutex_unlock(&spi);
	spin_unlock(&irq);
	CHECK(fake_expect_end() >= 1);
}

/* The framework's lock is after the interrupt lock, never before it. */
static void
test_framework_lock_last(void)
{
	locks_init();
	fake_expect_begin();
	spin_lock(&device);
	spin_lock(&irq);
	spin_unlock(&irq);
	spin_unlock(&device);
	CHECK_EQ_INT(fake_expect_end(), 1);
}

/* Taking a lock twice is a failure. */
static void
test_double_take_fails(void)
{
	locks_init();
	fake_expect_begin();
	mutex_lock(&codec);
	mutex_lock(&codec);
	mutex_unlock(&codec);
	CHECK_EQ_INT(fake_expect_end(), 1);
}

/* A lock outside the table is held to the rank rule, in both directions. */
static void
test_other_locks_use_rank(void)
{
	static struct mutex low;
	static struct mutex high;

	locks_init();
	mutex_init(&low, 10, "other-low");
	mutex_init(&high, 20, "other-high");

	mutex_lock(&low);
	mutex_lock(&high);
	mutex_unlock(&high);
	mutex_unlock(&low);
	CHECK_EQ_INT(fake_failures(), 0);

	fake_expect_begin();
	mutex_lock(&high);
	mutex_lock(&low);
	mutex_unlock(&low);
	mutex_unlock(&high);
	CHECK_EQ_INT(fake_expect_end(), 1);

	/* Against a lock of the table the rank rule still applies. */
	fake_expect_begin();
	mutex_lock(&ctl);
	mutex_lock(&low);
	mutex_unlock(&low);
	mutex_unlock(&ctl);
	CHECK_EQ_INT(fake_expect_end(), 1);
}

int
main(void)
{
	fake_kern_reset();
	test_table_order_passes();
	test_skipping_passes();
	test_reversed_fails();
	test_framework_lock_last();
	test_double_take_fails();
	test_other_locks_use_rank();
	return fake_kern_finish() != 0;
}
