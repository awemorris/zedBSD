/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the controller's attach, detach, suspend and resume and of the
 * worker's first job, against a model of the controller's registers, the
 * SoundWire manager and one peripheral, with the PCI core and the kernel
 * replaced by fakes.
 *
 * The expected log lines are written out here from the log format, the
 * controller's layout (the multiple-link capability at 0x700 with a plain
 * link 0 and the SoundWire link 1 at 0x780, whose extended pointer is
 * 0x30000), the endpoint table of the unit test of the table parser and the
 * platform's properties of the ACPI model.
 *
 * The register model is the world's one function, world_io.  The registers
 * it knows are stored as plain bytes with these behaviours:
 *   - the reset bit of the global control register follows the write
 *     unless the test sticks it;
 *   - the power-ready bits of the link control register follow the power
 *     request bits seven places higher unless the test stops them, and the
 *     link's interrupt status bit shows while the test says so;
 *   - the update bit of the link sync register clears itself;
 *   - the status registers clear the bits written as ones.
 * The link control register and the interrupt control register may be
 * written only with the interrupt lock held.  The SoundWire registers (the
 * block of the link and the manager) may be touched only while the link's
 * power request is set.
 */

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <drivers/audio/pci-ace.h>
#include <kern/clock.h>

#include "ace-internal.h"
#include "ace-setup.h"
#include "ace-test.h"
#include "ace-regs.h"
#include "acpimodel.h"
#include "ampmodel.h"
#include "check.h"
#include "fake-kern.h"
#include "fake-pci.h"
#include "sdwmodel.h"

/* The controller's window and the places inside it. */
#define BAR_SIZE	0x40000U
#define ML_BASE		0x700U
#define LINK0		0x740U
#define LINK1		0x780U
#define LCTL		(LINK1 + 0x04U)
#define LSYNC		(LINK1 + 0x1CU)
#define LEPTR		(LINK1 + 0x20U)
#define SDW_BASE	0x30000U
#define SDW_END		0x38000U
#define CDNS_BASE	0x30100U
#define CDNS_BASE_END	0x30180U
#define CDNS_IP		0x34100U
#define CDNS_IP_END	0x341A8U

/* The second sublink's manager, one instance stride above the first's. */
#define CDNS1_BASE	0x38100U
#define CDNS1_BASE_END	0x38180U
#define CDNS1_IP	0x3C100U
#define CDNS1_IP_END	0x3C1A8U

#define SPA		0x00010000U
#define CPA		0x00800000U
#define LCTL_INTEN	0x00000020U
#define LCTL_INTSTS	0x80000000U
#define SYNCPU		0x00100000U

/* The test's flags are touched by the worker and the test: access them atomically. */
#define A_GET(x)	__atomic_load_n(&(x), __ATOMIC_SEQ_CST)
#define A_SET(x, v)	__atomic_store_n(&(x), (v), __ATOMIC_SEQ_CST)
#define A_ADD(x, v)	((void)__atomic_fetch_add(&(x), (unsigned)(v), __ATOMIC_SEQ_CST))

/* The device's identity as the firmware describes it, and as it answers. */
static const uint8_t codec_id[6] = { 0x30, 0x01, 0xFA, 0x42, 0x43, 0x01 };

/* The endpoint table of the parser's test: a microphone and a serial port. */
static const uint8_t nhlt_table[89] = {
	'N', 'H', 'L', 'T', 0x59, 0x00, 0x00, 0x00,
	0x00, 0x00, 'Z', 'E', 'D', 'B', 'S', 'D',
	'T', 'E', 'S', 'T', 'T', 'B', 'L', 0x00,
	0x01, 0x00, 0x00, 0x00, 'T', 'E', 'S', 'T',
	0x01, 0x00, 0x00, 0x00,
	0x02,
	0x1C, 0x00, 0x00, 0x00, 0x02, 0x00, 0x86, 0x80,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x01, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0xAA,
	0xBB, 0xCC, 0xDD, 0x00,
	0x18, 0x00, 0x00, 0x00, 0x03, 0x00, 0x86, 0x80,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00
};

/* The world: the function, the registers and the manager. */
static struct drv_pci_device pci;
static struct sdwmodel manager;
static struct sdwmodel manager1;
static struct ampspi amp_spi;
static uint8_t regs[BAR_SIZE];
static pthread_mutex_t world_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t world_cond = PTHREAD_COND_INITIALIZER;
static pthread_t main_thread;

/* What the test changes while the world runs. */
static unsigned crst_stuck;
static unsigned cpa_stuck;
static unsigned link_pending;
static uint32_t intsts_value;
static unsigned sdw_accesses_without_power;
static unsigned lock_violations;
static unsigned cadence_accesses;

/* The worker's stall: it blocks inside its next access to the manager. */
static unsigned stall_armed;
static unsigned stalled;
static unsigned stall_released;
static unsigned stall_in_sleep;

/* What the registers held at the moment the link's power or the controller's reset went away. */
static unsigned intctl_at_hold;
static unsigned intmask_at_power_off;

/* A detach made from inside the worker, at its next poll of the link. */
static unsigned self_detach_armed;
static int self_detach_result;
static unsigned self_detach_done;

/* What the interrupt handler's removal saw. */
static unsigned removal_seen;
static unsigned removal_threads;
static uint32_t removal_lctl;
static uint32_t removal_intctl;

static uint32_t
mem_get(
	uint32_t offset,
	unsigned width)
{
	uint32_t value;

	value = 0;
	memcpy(&value, regs + offset, width);
	return value;
}

static void
mem_put(
	uint32_t offset,
	unsigned width,
	uint32_t value)
{
	memcpy(regs + offset, &value, width);
}

static struct ace_controller *
controller(void)
{
	return pci.driver_data;
}

/* Tells which manager a register belongs to: 1 for the first sublink's, 2 for the second's, 0 for none. */
static int
in_cadence(
	uint32_t offset)
{
	if (offset >= CDNS_BASE && offset < CDNS_BASE_END)
		return 1;
	if (offset >= CDNS_IP && offset < CDNS_IP_END)
		return 1;
	if (offset >= CDNS1_BASE && offset < CDNS1_BASE_END)
		return 2;
	if (offset >= CDNS1_IP && offset < CDNS1_IP_END)
		return 2;
	return 0;
}

/*
 * Blocks the worker in its next access to the manager when the test asked
 * for it, until the test lets it go.
 */
static void
stall_point(void)
{
	pthread_mutex_lock(&world_mutex);
	if (A_GET(stall_armed) != 0 && !pthread_equal(pthread_self(), main_thread)) {
		A_SET(stall_armed, 0);
		A_SET(stalled, 1);
		pthread_cond_broadcast(&world_cond);
		while (A_GET(stall_released) == 0)
			pthread_cond_wait(&world_cond, &world_mutex);
		A_SET(stalled, 0);
		pthread_cond_broadcast(&world_cond);
	}
	pthread_mutex_unlock(&world_mutex);
}

/* Holds the worker inside its next sleep when a test asked for that. */
static void
sleep_hook(void)
{
	if (A_GET(stall_in_sleep) != 0)
		stall_point();
}

static uint32_t
world_io(
	void *context,
	int write,
	unsigned width,
	uint32_t offset,
	uint32_t value)
{
	const struct drv_ace_io *real;
	struct ace_controller *ctl;
	uint32_t old;
	uint32_t result;
	unsigned detach_now;
	int which;

	(void)context;
	ctl = controller();

	/* The manager's own registers are the manager model's. */
	which = in_cadence(offset);
	if (which != 0) {
		stall_point();
		pthread_mutex_lock(&world_mutex);
		A_ADD(cadence_accesses, 1);
		if ((mem_get(LCTL, 4) & (SPA << (which - 1))) == 0)
			A_ADD(sdw_accesses_without_power, 1);
		real = sdwmodel_io(which == 1 ? &manager : &manager1);
		if (width != 4)
			fake_fail(__FILE__, __LINE__, "manager access of width %u", width);
		if (write) {
			real->write32(real->context, offset, value);
			result = 0;
		} else {
			result = real->read32(real->context, offset);
		}
		pthread_mutex_unlock(&world_mutex);
		return result;
	}

	/*
	 * A read of the link's control register from the worker may start a
	 * detach, but not from inside the interrupt lock: a detach started there
	 * would take the lock again.
	 */
	detach_now = 0;
	if (!write && offset == LCTL && !pthread_equal(pthread_self(), main_thread) &&
	    (ctl == NULL || !fake_lock_held_by_me(&ctl->irq_lock))) {
		pthread_mutex_lock(&world_mutex);
		if (A_GET(self_detach_armed) != 0) {
			A_SET(self_detach_armed, 0);
			detach_now = 1;
		}
		pthread_mutex_unlock(&world_mutex);
	}
	if (detach_now != 0) {
		A_SET(self_detach_result, fake_pci_detach(&pci, 0));
		pthread_mutex_lock(&world_mutex);
		A_SET(self_detach_done, 1);
		pthread_cond_broadcast(&world_cond);
		pthread_mutex_unlock(&world_mutex);
	}

	pthread_mutex_lock(&world_mutex);

	/* The block of the SoundWire link needs the link's power request. */
	if (offset >= SDW_BASE && offset < SDW_END && (mem_get(LCTL, 4) & SPA) == 0)
		A_ADD(sdw_accesses_without_power, 1);

	/* The interrupt-shared registers are written under the interrupt lock. */
	if (write && ctl != NULL && (offset == LCTL || offset == ACE_REG_INTCTL) &&
	    !fake_lock_held_by_me(&ctl->irq_lock))
		A_ADD(lock_violations, 1);

	if (!write) {
		result = mem_get(offset, width);
		if (offset == ACE_REG_INTSTS)
			result = A_GET(intsts_value);
		if (offset == LCTL && A_GET(link_pending) != 0)
			result |= LCTL_INTSTS;
		pthread_mutex_unlock(&world_mutex);
		return result;
	}

	old = mem_get(offset, width);
	if (offset == ACE_REG_GCTL && width == 4) {
		if (A_GET(crst_stuck) != 0 && (value & ACE_GCTL_CRST) != 0 &&
		    (old & ACE_GCTL_CRST) == 0) {
			/* The next A_GET(crst_stuck) attempts to leave reset are ignored. */
			A_ADD(crst_stuck, -1);
			value &= ~ACE_GCTL_CRST;
		}
		if ((value & ACE_GCTL_CRST) == 0) {
			A_SET(intctl_at_hold, mem_get(ACE_REG_INTCTL, 4));
			mem_put(ACE_REG_INTCTL, 4, 0);
			mem_put(ACE_REG_STATESTS, 2, 0);
			A_SET(intsts_value, 0);
		}
	} else if (offset == LCTL && width == 4) {
		/* The power-ready bits follow the power requests. */
		value &= ~LCTL_INTSTS;
		value &= ~0x3F800000U;
		if ((old & SPA) != 0 && (value & SPA) == 0)
			A_SET(intmask_at_power_off, sdwmodel_peek(&manager, SDWMODEL_SPACE_BASE, SDW_CDNS_B_INTMASK));
		if (A_GET(cpa_stuck) == 0)
			value |= (value & 0x007F0000U) << 7;
		if ((value & LCTL_INTEN) != 0 && (old & LCTL_INTEN) == 0)
			A_SET(link_pending, 0);
	} else if (offset == LSYNC && width == 4) {
		value &= ~SYNCPU;
	} else if (offset == ACE_REG_STATESTS && width == 2) {
		value = old & ~value;
	} else if (offset >= 0x83U && offset < 0x83U + 0x20U * 30U &&
		   ((offset - 0x83U) % 0x20U) == 0 && width == 1) {
		value = old & ~value;
	}
	mem_put(offset, width, value);
	pthread_mutex_unlock(&world_mutex);
	return 0;
}

static void
on_removal(
	void *context)
{
	(void)context;
	pthread_mutex_lock(&world_mutex);
	A_ADD(removal_seen, 1);
	A_SET(removal_threads, fake_threads_live());
	A_SET(removal_lctl, mem_get(LCTL, 4));
	A_SET(removal_intctl, mem_get(ACE_REG_INTCTL, 4));
	pthread_mutex_unlock(&world_mutex);
}

/*
 * Builds the world: registers, manager, firmware properties, the function.
 * peripheral says whether the codec answers on the link.
 */
/*
 * Puts the two speaker amplifiers behind the codec's SPI master: the later
 * revision of the supported part, with no firmware before a reset and
 * firmware 3.4.4 after it.
 */
static void
amps_install(void)
{
	struct ampspi_amp_config config;

	memset(&config, 0, sizeof(config));
	config.devid = 0x00035A56U;
	config.revid = 0x000000B2U;
	config.otpid = 0x00000005U;
	config.protection_before = 0x00000001U;
	config.fw_ver_after = 0x00030404U;
	config.halo_before = 5;
	config.halo_after = 3;
	config.mbox_delay_us = 20000;
	config.boot_delay_us = 60000;
	ampspi_init(&amp_spi, &manager, 0);
	ampspi_amp_setup(&amp_spi, 0, &config);
	ampspi_amp_setup(&amp_spi, 1, &config);
}

/* Puts the codec behind a manager, with the registers the set-up reads. */
static void
codec_install(
	struct sdwmodel *model)
{
	sdwmodel_attach(model, 0, codec_id);
	sdwmodel_peripheral_set_word(model, 0, 0x3000, 0x00042A43U);
	sdwmodel_peripheral_set_word(model, 0, 0x3004, 0x00000007U);
	sdwmodel_peripheral_set_word(model, 0, 0xB02C, 0x00000003U);
	sdwmodel_peripheral_set_word(model, 0, 0x114000, 0x00000512U);
	sdwmodel_peripheral_set_word(model, 0, 0x11401C, 0x00000004U);
	sdwmodel_peripheral_set_word(model, 0, 0x101000, 0x00000000U);
}

static void
world(
	unsigned peripheral)
{
	fake_log_clear();
	fake_pci_reset();
	fake_usleep_hook = sleep_hook;
	acpimodel_reset();
	acpimodel_load_x9();
	acpimodel_add_table("NHLT", nhlt_table, sizeof(nhlt_table));

	pthread_mutex_lock(&world_mutex);
	A_SET(crst_stuck, 0);
	A_SET(cpa_stuck, 0);
	A_SET(link_pending, 0);
	A_SET(intsts_value, 0);
	A_SET(sdw_accesses_without_power, 0);
	A_SET(lock_violations, 0);
	A_SET(cadence_accesses, 0);
	A_SET(stall_armed, 0);
	A_SET(stalled, 0);
	A_SET(stall_released, 0);
	A_SET(stall_in_sleep, 0);
	A_SET(intctl_at_hold, 0xFFFFFFFFU);
	A_SET(intmask_at_power_off, 0xFFFFFFFFU);
	A_SET(self_detach_armed, 0);
	A_SET(self_detach_done, 0);
	A_SET(self_detach_result, 0);
	A_SET(removal_seen, 0);
	A_SET(removal_threads, 99);
	A_SET(removal_lctl, 0);
	A_SET(removal_intctl, 0);

	memset(regs, 0, sizeof(regs));
	mem_put(ACE_REG_GCAP, 2, 0x4201U);
	mem_put(ACE_REG_LLCH, 4, ML_BASE);
	mem_put(ML_BASE, 4, 0x10020000U);
	mem_put(ML_BASE + 4U, 4, 2);
	mem_put(LINK0, 4, 0x00000003U);
	mem_put(LINK1, 4, 0x18300000U);
	mem_put(LEPTR, 4, 0x00030000U);

	sdwmodel_init(&manager);
	sdwmodel_cadence_init(&manager, CDNS_BASE);
	sdwmodel_init(&manager1);
	sdwmodel_cadence_init(&manager1, CDNS1_BASE);
	if (peripheral != 0) {
		codec_install(&manager);
		amps_install();
	}
	pthread_mutex_unlock(&world_mutex);

	fake_pci_device_init(&pci, BAR_SIZE);
	fake_mmio_set(world_io, NULL);
	fake_pci_set_disestablish_hook(on_removal, NULL);
	CHECK_EQ_INT(drv_pci_ace_driver_register(), 0);
}

static void
world_free(void)
{
	pthread_mutex_lock(&world_mutex);
	sdwmodel_free(&manager);
	sdwmodel_free(&manager1);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_INT(drv_pci_driver_unregister((struct drv_pci_driver *)fake_pci_driver()), 0);
}

/*
 * Waits, in real time, for a log line to appear.  Returns 1 when it did.
 */
static int
wait_log(
	const char *text,
	unsigned ms)
{
	unsigned waited;

	for (waited = 0; waited < ms; waited++) {
		if (fake_log_count(text) != 0)
			return 1;
		usleep(1000);
	}
	return fake_log_count(text) != 0;
}

static enum ace_ctl_state
state_now(void)
{
	struct ace_controller *ctl;
	enum ace_ctl_state state;

	ctl = controller();
	mutex_lock(&ctl->ctl_mutex);
	state = ctl->state;
	mutex_unlock(&ctl->ctl_mutex);
	return state;
}

static int
wait_state(
	enum ace_ctl_state state,
	unsigned ms)
{
	unsigned waited;

	for (waited = 0; waited < ms; waited++) {
		if (state_now() == state)
			return 1;
		usleep(1000);
	}
	return state_now() == state;
}

static unsigned
flags_now(void)
{
	return ace_pci_flags(controller());
}

/* Waits until the worker has read what is plugged into the jack. */
static int
wait_jack(
	unsigned ms)
{
	struct ace_controller *ctl;
	enum ace_jack jack;
	unsigned waited;

	ctl = controller();
	jack = ACE_JACK_UNKNOWN;
	for (waited = 0; waited < ms; waited++) {
		mutex_lock(&ctl->ctl_mutex);
		jack = ctl->jack;
		mutex_unlock(&ctl->ctl_mutex);
		if (jack != ACE_JACK_UNKNOWN)
			return 1;
		usleep(1000);
	}
	return 0;
}

/* Waits for the first job to finish on a world with a peripheral. */
static void
settle(void)
{
	CHECK(wait_log("ace: setup done in", 5000));
	CHECK(wait_state(ACE_STATE_READY, 5000));
	CHECK(wait_jack(5000));
}

/* Waits until nothing is asked of the worker and it sleeps. */
static int
wait_idle(
	unsigned ms)
{
	struct ace_controller *ctl;
	unsigned long irq_flags;
	unsigned requests;
	unsigned waited;

	ctl = controller();
	for (waited = 0; waited < ms; waited++) {
		irq_flags = spin_lock_irqsave(&ctl->irq_lock);
		requests = ctl->requests;
		spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);
		if (requests == 0U && fake_waitq_sleepers(&ctl->worker_wq) == 1U)
			return 1;
		usleep(1000);
	}
	return 0;
}

/*
 * Waits for a resumed controller whose device node exists: the worker runs
 * the rebuild, which finds the codec again, boots it and ends in the
 * published state.
 */
static void
settle_rebuild(void)
{
	CHECK(wait_log("ace: rebuild done in", 5000));
	CHECK(wait_state(ACE_STATE_READY, 5000));
	CHECK(wait_jack(5000));
}

static void
test_attach_full(void)
{
	unsigned alloc;

	world(1);
	alloc = fake_alloc_count();

	/* Every stream tag is claimed by every link before the attach. */
	mem_put(LINK0 + 0x08U, 2, 0xFFFFU);
	mem_put(LINK1 + 0x08U, 2, 0xFFFFU);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	settle();

	/* The attach takes tags 1 to 15 away from every link, leaving bit 0 alone. */
	CHECK_EQ_U32(mem_get(LINK0 + 0x08U, 2), 0x0001);
	CHECK_EQ_U32(mem_get(LINK1 + 0x08U, 2), 0x0001);

	/* The attach's log lines, in the order of the steps. */
	CHECK_EQ_INT(fake_log_count("ace: 0000:00:1f.3 8086:a828 class 040100 bar0 0x6000000000 size 0x40000 bar4 no\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: caps pp - ml 0x700 spb - drsm - gts -\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: ml link 0 id 0 alt 0 cap 0x00000003 sublinks 1 leptr 0\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: ml link 1 id 0 alt 1 cap 0x18300000 sublinks 4 leptr 0x30000\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: nhlt 2 endpoints\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: nhlt ep 0 link 2 dev 1 dir 1 vbus 0\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: nhlt ep 1 link 3 dev 4 dir 0 vbus 1\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: internal mic is a PCH DMIC; not supported without the DSP\n"), 1);
	CHECK_EQ_INT(fake_log_count("sdw: link 1 left off (quirk 0x2)\n"), 1);
	CHECK_EQ_INT(fake_log_count("sdw: link 2 left off (quirk 0x2)\n"), 1);
	CHECK_EQ_INT(fake_log_count("sdw: link 3 left off (quirk 0x2)\n"), 1);
	CHECK_EQ_INT(fake_log_count("sdw: link 0 up mclk 19200000 bus 19200000 row 50 col 8\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: attach done in "), 1);
	CHECK_EQ_INT(fake_log_count("sdw: dev1 attached id 01fa:4243 version 3"), 1);
	CHECK_EQ_INT(fake_log_count("cs42l43: devid 0x42a43 rev 0x7 mcu patched fw 0x2105 bios 0 lock no\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: irq gis 0 cis 0 sdw 0\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: setup done in "), 1);

	/* The two amplifiers were read before and after a reset, the firmware's list giving each its select. */
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 acpi type 0x3556 spi mask 0x100\n"), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 1 acpi type 0x3556 spi mask 0x80000000\n"), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 cs gpio devid 0x35a56 rev 0xb2 otp 0x5 secured no fw 0 missing 1\n"), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 1 cs native devid 0x35a56 rev 0xb2 otp 0x5 secured no fw 0 missing 1\n"), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 after reset fw 0x30404 missing 0 secured no state identified\n"), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 1 after reset fw 0x30404 missing 0 secured no state identified\n"), 1);
	CHECK_EQ_INT(fake_log_count("probe failed"), 0);

	/* No interrupt arrived, so the worker watches the link itself. */
	CHECK_EQ_INT(fake_log_count("ace: no link interrupt seen, polling the link\n"), 1);
	CHECK((flags_now() & ACE_FLAG_POLL_LCTL) != 0U);
	CHECK((flags_now() & (ACE_FLAG_LINK_ON | ACE_FLAG_CTRL_UP)) == (ACE_FLAG_LINK_ON | ACE_FLAG_CTRL_UP));
	CHECK_EQ_INT(ace_test_codec_dev(controller()), 1);

	/* The hardware is as the steps left it. */
	pthread_mutex_lock(&world_mutex);
	CHECK_EQ_U32(mem_get(LCTL, 4) & (SPA | CPA | LCTL_INTEN), SPA | CPA | LCTL_INTEN);
	CHECK_EQ_U32(mem_get(ACE_REG_INTCTL, 4) & (ACE_INT_GIE | ACE_INT_CIE),
		     ACE_INT_GIE | ACE_INT_CIE);
	CHECK_EQ_U32(mem_get(ACE_REG_GCTL, 4) & ACE_GCTL_CRST, ACE_GCTL_CRST);
	pthread_mutex_unlock(&world_mutex);

	/* The controller holds what it acquired. */
	CHECK(fake_pci_device_held(&pci) != 0U);
	CHECK_EQ_INT(pci.dma_bits, 64);
	CHECK_EQ_INT(pci.bus_master, 1);

	/* Detach: the worker is gone before the handler goes, and the link is still on. */
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_INT(A_GET(removal_seen), 1);
	CHECK_EQ_INT(A_GET(removal_threads), 0);
	CHECK_EQ_U32(A_GET(removal_lctl) & SPA, SPA);
	CHECK_EQ_U32(A_GET(removal_intctl) & (ACE_INT_GIE | ACE_INT_CIE), 0);

	/* The manager's interrupts were masked before the link lost its power, and the controller's before its reset. */
	CHECK_EQ_U32(A_GET(intmask_at_power_off), 0);
	CHECK_EQ_U32(A_GET(intctl_at_hold) & (ACE_INT_GIE | ACE_INT_CIE), 0);

	/* Everything is given back, and the hardware is left powered down in reset. */
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK(pci.driver_data == NULL);
	CHECK_EQ_INT(fake_alloc_count(), alloc);
	CHECK_EQ_INT(fake_threads_live(), 0);
	CHECK_EQ_U32(mem_get(LCTL, 4) & (SPA | CPA), 0);
	CHECK_EQ_U32(mem_get(ACE_REG_GCTL, 4) & ACE_GCTL_CRST, 0);
	CHECK_EQ_INT(A_GET(sdw_accesses_without_power), 0);
	CHECK_EQ_INT(A_GET(lock_violations), 0);
	world_free();
}


/*
 * Attaches with one counted PCI call made to fail, for each call in turn,
 * and checks that the attach reports it, names the step and gives back
 * everything.
 */
static void
test_attach_failures(void)
{
	static const char *const stage[] = {
		"enable-state", "enable-memory", "bar0", "bar0", "map-bar0",
		"bus-master", "dma", NULL, "irq-allocate", "irq-establish"
	};
	char line[80];
	unsigned nth;
	unsigned alloc;
	unsigned failures;
	int error;

	failures = 0;
	for (nth = 1; nth <= 12; nth++) {
		world(1);
		alloc = fake_alloc_count();
		fake_pci_fail_nth(nth, EIO);
		error = fake_pci_attach(&pci, 0);
		if (nth <= 10 && stage[nth - 1] != NULL) {
			/* The call that failed stops the attach with its step named. */
			CHECK_EQ_INT(error, EIO);
			snprintf(line, sizeof(line), "ace: attach stopped at %s: 5\n", stage[nth - 1]);
			CHECK_EQ_INT(fake_log_count(line), 1);
			CHECK_EQ_INT(fake_log_count("ace: attach done"), 0);
			CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
			CHECK(pci.driver_data == NULL);
			CHECK_EQ_INT(fake_alloc_count(), alloc);
			CHECK_EQ_INT(fake_threads_live(), 0);
			failures++;
		} else {
			/* The identity log's look at the fourth BAR may fail without harm. */
			CHECK_EQ_INT(error, 0);
			CHECK(wait_log("ace: setup done in", 5000));
			CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
			CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
			CHECK_EQ_INT(fake_alloc_count(), alloc);
		}
		world_free();
	}
	CHECK_EQ_INT(failures, 9);
}

/*
 * Attach failures that come from the hardware or the firmware's tables, each
 * with a step named and everything given back.
 */
static void
check_failed_attach(
	const char *line,
	int expect,
	unsigned alloc)
{
	CHECK_EQ_INT(fake_log_count(line), 1);
	CHECK_EQ_INT(fake_log_count("ace: attach done"), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK(pci.driver_data == NULL);
	CHECK_EQ_INT(fake_alloc_count(), alloc);
	CHECK_EQ_INT(fake_threads_live(), 0);
	if (A_GET(sdw_accesses_without_power) != 0)
		fprintf(stderr, "%s: %u link accesses without power\n", line, A_GET(sdw_accesses_without_power));
	CHECK_EQ_INT(A_GET(sdw_accesses_without_power), 0);
	CHECK_EQ_INT(A_GET(lock_violations), 0);
	(void)expect;
}

static void
test_attach_hardware_failures(void)
{
	unsigned alloc;
	int error;

	/* The reset bit never comes back. */
	world(1);
	alloc = fake_alloc_count();
	A_SET(crst_stuck, 1);
	mem_put(ACE_REG_GCTL, 4, 0);
	error = fake_pci_attach(&pci, 0);
	CHECK_EQ_INT(error, ETIMEDOUT);
	check_failed_attach("ace: attach stopped at controller-reset: 110\n", ETIMEDOUT, alloc);
	world_free();

	/* No capability list. */
	world(1);
	alloc = fake_alloc_count();
	mem_put(ACE_REG_LLCH, 4, 0);
	error = fake_pci_attach(&pci, 0);
	CHECK_EQ_INT(error, ENODEV);
	check_failed_attach("ace: attach stopped at ml: 19\n", ENODEV, alloc);
	world_free();

	/* A window too small to hold the SoundWire registers. */
	world(1);
	alloc = fake_alloc_count();
	pci.bars[0].size = 0x37000U;
	error = fake_pci_attach(&pci, 0);
	CHECK_EQ_INT(error, ENODEV);
	check_failed_attach("ace: attach stopped at sdw-window: 19\n", ENODEV, alloc);
	world_free();

	/* The firmware's tables are missing. */
	world(1);
	alloc = fake_alloc_count();
	acpimodel_reset();
	error = fake_pci_attach(&pci, 0);
	CHECK(error != 0);
	CHECK_EQ_INT(fake_log_count("ace: attach stopped at acpi: "), 1);
	CHECK_EQ_INT(fake_log_count("ace: attach done"), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK_EQ_INT(fake_alloc_count(), alloc);
	world_free();

	/* The link's power-ready bit never shows: the worker is stopped again. */
	world(1);
	alloc = fake_alloc_count();
	A_SET(cpa_stuck, 1);
	error = fake_pci_attach(&pci, 0);
	CHECK_EQ_INT(error, ETIMEDOUT);
	check_failed_attach("ace: attach stopped at link-power: 110\n", ETIMEDOUT, alloc);
	CHECK_EQ_U32(mem_get(LCTL, 4) & (SPA | CPA | LCTL_INTEN), 0);
	CHECK_EQ_U32(mem_get(ACE_REG_GCTL, 4) & ACE_GCTL_CRST, 0);
	world_free();

	/* A memory failure for the controller's own state. */
	world(1);
	alloc = fake_alloc_count();
	fake_alloc_fail_nth(1);
	error = fake_pci_attach(&pci, 0);
	CHECK_EQ_INT(error, ENOMEM);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK_EQ_INT(fake_alloc_count(), alloc);
	fake_alloc_fail_nth(0);
	world_free();
}

/*
 * The SoundWire link has no peripheral: the set-up stops, the hardware is
 * stopped and the detach touches no register of the link.
 */
static void
test_no_peripheral(void)
{
	unsigned alloc;

	world(0);
	alloc = fake_alloc_count();
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	CHECK(wait_log("ace: setup stopped at enumerate: ", 5000));
	CHECK(wait_state(ACE_STATE_SETUP_FAILED, 5000));
	CHECK_EQ_INT(fake_log_count("sdw: no peripheral on link 0\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: setup done"), 0);

	/* The link and the controller are stopped. */
	CHECK_EQ_U32(flags_now() & (ACE_FLAG_LINK_ON | ACE_FLAG_CTRL_UP), 0);
	pthread_mutex_lock(&world_mutex);
	CHECK_EQ_U32(mem_get(LCTL, 4) & (SPA | CPA | LCTL_INTEN), 0);
	CHECK_EQ_U32(mem_get(ACE_REG_GCTL, 4) & ACE_GCTL_CRST, 0);
	pthread_mutex_unlock(&world_mutex);

	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK_EQ_INT(fake_alloc_count(), alloc);
	CHECK_EQ_INT(A_GET(sdw_accesses_without_power), 0);
	CHECK_EQ_INT(A_GET(lock_violations), 0);
	world_free();
}

/*
 * The peripheral is not the supported codec.
 */
static void
test_wrong_codec(void)
{
	world(1);
	sdwmodel_peripheral_set_word(&manager, 0, 0x3000, 0x12345678U);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	CHECK(wait_log("ace: setup stopped at identify: 19\n", 5000));
	CHECK(wait_state(ACE_STATE_SETUP_FAILED, 5000));
	CHECK_EQ_INT(fake_log_count("cs42l43: unrecognised devid 0x12345678\n"), 1);
	CHECK_EQ_U32(flags_now() & (ACE_FLAG_LINK_ON | ACE_FLAG_CTRL_UP), 0);
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	world_free();

	world(1);
	sdwmodel_peripheral_set_word(&manager, 0, 0x3000, 0x0042A43BU);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	CHECK(wait_log("ace: setup stopped at identify: 95\n", 5000));
	CHECK(wait_state(ACE_STATE_SETUP_FAILED, 5000));
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	world_free();
}

/*
 * What the firmware lists for the SoundWire links decides whether the driver
 * binds.  A machine whose links hold no peripheral the driver has a driver
 * for stops the attach before the link is started; a peripheral without a
 * driver is left out, and a sidecar amplifier of a type without a driver
 * leaves its slot empty, while the attach goes on.
 */
#define UNSUP_UUID_PROPS "Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01"
#define UNSUP_LINK_PATH "\\_SB_.PC00.HDAS.IDA_.SNDW"
#define UNSUP_PERIPHERAL_PATH "\\_SB_.PC00.HDAS.IDA_.SNDW.SWD6"
#define UNSUP_FUNCTION_PATH "\\_SB_.PC00.HDAS.IDA_.SNDW.SWD6.AF01"
#define UNSUP_NOT_BINDING "ace: no SoundWire peripheral with a driver, not binding\n"

static struct drv_acpi_node *
unsup_node(
	const char *path)
{
	struct drv_acpi_node *node;

	node = NULL;
	CHECK_EQ_INT(drv_acpi_lookup(NULL, path, &node), 0);
	CHECK(node != NULL);
	return node;
}

static void
unsup_set(
	const char *path,
	const char *name,
	const char *text)
{
	int error;

	error = acpimodel_replace_value(unsup_node(path), name, acpimodel_parse_object(text));
	CHECK_EQ_INT(error, 0);
}

/* The attach stops with the reason logged and the link never started. */
static void
check_unsupported_attach(
	const char *line,
	unsigned alloc)
{
	CHECK_EQ_INT(fake_log_count(line), 1);
	CHECK_EQ_INT(fake_log_count("ace: attach stopped at acpi: 19\n"), 1);
	check_failed_attach(line, ENODEV, alloc);
	pthread_mutex_lock(&world_mutex);
	CHECK_EQ_U32(mem_get(LCTL, 4) & (SPA | CPA | LCTL_INTEN), 0);
	CHECK_EQ_U32(mem_get(ACE_REG_GCTL, 4) & ACE_GCTL_CRST, 0);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_INT(fake_log_count("sdw: link 0 up"), 0);
	CHECK_EQ_INT(fake_log_count("sdw: no peripheral on link 0\n"), 0);
}

/* The attach goes on past the choice of the links and the drivers are made. */
static void
check_bound_attach(
	unsigned alloc)
{
	CHECK_EQ_INT(fake_log_count("ace: attach stopped at acpi"), 0);
	CHECK_EQ_INT(fake_log_count("not binding"), 0);
	CHECK(wait_log("ace: setup done in", 5000));
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK_EQ_INT(fake_alloc_count(), alloc);
}

static void
test_unsupported_machine(void)
{
	struct ace_controller *ctl;
	unsigned alloc;

	/* Another codec: the address of a Realtek peripheral. */
	world(1);
	alloc = fake_alloc_count();
	unsup_set(UNSUP_PERIPHERAL_PATH, "_ADR", "Integer 0x30025D071301");
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), ENODEV);
	CHECK_EQ_INT(fake_log_count("ace: link 0: SoundWire peripheral 025d:0713 has no driver, ignored\n"), 1);
	check_unsupported_attach(UNSUP_NOT_BINDING, alloc);
	world_free();

	/* No peripheral on the link. */
	world(1);
	alloc = fake_alloc_count();
	acpimodel_remove_node(unsup_node(UNSUP_PERIPHERAL_PATH));
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), ENODEV);
	CHECK_EQ_INT(fake_log_count("ace: no SoundWire peripheral listed for link 0\n"), 1);
	CHECK_EQ_INT(fake_log_count("has no driver, ignored"), 0);
	check_unsupported_attach(UNSUP_NOT_BINDING, alloc);
	world_free();

	/* Another type of sidecar amplifier: the codec binds and the amplifier's slot stays empty. */
	world(1);
	alloc = fake_alloc_count();
	unsup_set(UNSUP_FUNCTION_PATH, "EXT0",
		  "Package [2] { " UNSUP_UUID_PROPS ", Package [3] { "
		  "Package [2] { String \"01fa-sidecar-instances\", Integer 0x1 }, "
		  "Package [2] { String \"01fa-sidecar-0-sidecar-type\", Integer 0x3557 }, "
		  "Package [2] { String \"01fa-sidecar-0-spi-ss-gpio-mask\", Integer 0x100 } } }");
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	ctl = controller();
	CHECK_EQ_INT(fake_log_count("ace: sidecar 0 type 0x3557 has no driver, ignored\n"), 1);
	CHECK_EQ_U32(ctl->fn_count, 1);
	CHECK_EQ_U32(ctl->fn[0].child_count, 1);
	CHECK(ctl->amps[0].ops == NULL);
	CHECK_EQ_U32(ctl->amp_slots, 0);
	CHECK_EQ_U32(ctl->link_mask, 1);
	check_bound_attach(alloc);
	world_free();

	/* The second of two amplifiers is of another type: only its slot stays empty. */
	world(1);
	alloc = fake_alloc_count();
	unsup_set(UNSUP_FUNCTION_PATH, "EXT0",
		  "Package [2] { " UNSUP_UUID_PROPS ", Package [5] { "
		  "Package [2] { String \"01fa-sidecar-instances\", Integer 0x2 }, "
		  "Package [2] { String \"01fa-sidecar-0-sidecar-type\", Integer 0x3556 }, "
		  "Package [2] { String \"01fa-sidecar-0-spi-ss-gpio-mask\", Integer 0x100 }, "
		  "Package [2] { String \"01fa-sidecar-1-sidecar-type\", Integer 0x3557 }, "
		  "Package [2] { String \"01fa-sidecar-1-spi-ss-gpio-mask\", Integer 0x80000000 } } }");
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	ctl = controller();
	CHECK_EQ_INT(fake_log_count("ace: sidecar 1 type 0x3557 has no driver, ignored\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: sidecar 0 "), 0);
	CHECK_EQ_U32(ctl->fn[0].child_count, 2);
	CHECK(ctl->amps[0].ops != NULL);
	CHECK(ctl->amps[1].ops == NULL);
	CHECK_EQ_U32(ctl->amp_slots, 1);
	check_bound_attach(alloc);
	world_free();

	/* No sidecar amplifier at all: the attach goes past the choice. */
	world(1);
	alloc = fake_alloc_count();
	unsup_set(UNSUP_FUNCTION_PATH, "EXT0", "Package [0] { }");
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	CHECK(wait_log("ace: attach done in", 5000) || fake_log_count("ace: attach stopped") != 0);
	CHECK_EQ_INT(fake_log_count("not binding"), 0);
	CHECK_EQ_INT(fake_log_count("ace: attach stopped at acpi"), 0);
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK_EQ_INT(fake_alloc_count(), alloc);
	world_free();
}

/*
 * Loads one of the machines of the fixtures into a world that has no
 * firmware tables of the controller's own yet.
 */
static void
world_fixture(
	enum acpimodel_fixture fixture)
{
	world(1);
	acpimodel_load_fixture(fixture);
	acpimodel_add_table("NHLT", nhlt_table, sizeof(nhlt_table));
}

/* The codec's address on link 2 (the codec 01fa:4243 with link number 2). */
#define SELECT_CODEC_L2_ADR "Integer 0x00023201FA424301"

/*
 * Which links the driver uses: those of the manager's list that the quirk mask
 * does not disable, that the controller has a sublink and a window for, and
 * that have a peripheral with a driver.  A peripheral without a driver is
 * left out with a line.
 */
static void
test_link_selection(void)
{
	struct ace_controller *ctl;
	unsigned alloc;

	/* The codec on link 0 and an amplifier without a driver on each of links 2 and 3. */
	world_fixture(ACPIMODEL_FIXTURE_L0_AMPS_L23);
	alloc = fake_alloc_count();
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	ctl = controller();
	CHECK_EQ_U32(ctl->link_mask, 1);
	CHECK_EQ_U32(ctl->fn_count, 1);
	CHECK_EQ_U32(ctl->fn[0].link, 0);
	CHECK_EQ_U32(ctl->fn[0].acpi_index, 0);
	CHECK_EQ_INT(fake_log_count("ace: link 2: SoundWire peripheral 01fa:3556 has no driver, ignored\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: link 3: SoundWire peripheral 01fa:3556 has no driver, ignored\n"), 1);
	CHECK_EQ_INT(fake_log_count("has no driver, ignored"), 2);
	CHECK_EQ_INT(fake_log_count("sdw: link 1 left off (quirk 0x2)\n"), 1);
	CHECK_EQ_INT(fake_log_count("sdw: link 2 left off (quirk 0)\n"), 1);
	CHECK_EQ_INT(fake_log_count("sdw: link 3 left off (quirk 0)\n"), 1);
	check_bound_attach(alloc);
	world_free();

	/* A second peripheral of another manufacturer on link 0 is left out; the codec is used. */
	world_fixture(ACPIMODEL_FIXTURE_SECOND_UNKNOWN);
	alloc = fake_alloc_count();
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	ctl = controller();
	CHECK_EQ_U32(ctl->link_mask, 1);
	CHECK_EQ_U32(ctl->fn_count, 1);
	CHECK_EQ_U64(ctl->acpi.links[0].peripheral[ctl->fn[0].acpi_index].adr, 0x3001FA424301ULL);
	CHECK_EQ_INT(fake_log_count("ace: link 0: SoundWire peripheral 025d:0713 has no driver, ignored\n"), 1);
	check_bound_attach(alloc);
	world_free();

	/* The quirk mask of the only link disables it: nothing is left to drive. */
	world_fixture(ACPIMODEL_FIXTURE_X9);
	alloc = fake_alloc_count();
	unsup_set(UNSUP_LINK_PATH, "LNK0",
		  "Package [2] { " UNSUP_UUID_PROPS ", Package [2] { "
		  "Package [2] { String \"intel-quirk-mask\", Integer 0x2 }, "
		  "Package [2] { String \"intel-sdw-ip-clock\", Integer 0x249F000 } } }");
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), ENODEV);
	CHECK_EQ_INT(fake_log_count("has no driver, ignored"), 0);
	check_unsupported_attach(UNSUP_NOT_BINDING, alloc);
	world_free();

	/* A codec on link 2 whose registers lie beyond the controller's window is not used; link 0's is. */
	world_fixture(ACPIMODEL_FIXTURE_L0_AMPS_L23);
	alloc = fake_alloc_count();
	unsup_set(UNSUP_LINK_PATH ".SWD2", "_ADR", SELECT_CODEC_L2_ADR);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	ctl = controller();
	CHECK_EQ_U32(ctl->link_mask, 1);
	CHECK_EQ_U32(ctl->fn_count, 1);
	CHECK_EQ_INT(fake_log_count("ace: link 2: the SoundWire registers lie beyond the controller's window, not used\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: link 2: SoundWire peripheral"), 0);
	check_bound_attach(alloc);
	world_free();

	/* The only codec is on link 1: its own manager enumerates it, and link 0 is never started. */
	world_fixture(ACPIMODEL_FIXTURE_UNKNOWN_ONLY);
	alloc = fake_alloc_count();
	unsup_set(UNSUP_LINK_PATH, "LNK1",
		  "Package [2] { " UNSUP_UUID_PROPS ", Package [4] { "
		  "Package [2] { String \"intel-quirk-mask\", Integer 0x0 }, "
		  "Package [2] { String \"intel-sdw-ip-clock\", Integer 0x249F000 }, "
		  "Package [2] { String \"mipi-sdw-default-frame-rate\", Integer 0xBB80 }, "
		  "Package [2] { String \"mipi-sdw-default-frame-row-size\", Integer 0x32 } } }");
	{
		struct drv_acpi_node *node;

		node = acpimodel_add_path(UNSUP_LINK_PATH ".SWD2", DRV_ACPI_TYPE_DEVICE);
		CHECK(node != NULL);
		CHECK_EQ_INT(acpimodel_set_value(node, "_ADR", drv_acpi_object_integer_new(0x00013201FA424301ULL)), 0);
	}
	pthread_mutex_lock(&world_mutex);
	codec_install(&manager1);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	ctl = controller();
	CHECK_EQ_U32(ctl->link_mask, 2);
	CHECK_EQ_U32(ctl->fn_count, 1);
	CHECK_EQ_U32(ctl->fn[0].link, 1);
	CHECK(wait_log("sdw: dev1 attached id 01fa:4243 version 3 unique 0 class 1 gen 1", 5000));
	CHECK(wait_state(ACE_STATE_READY, 5000));
	CHECK_EQ_INT(fake_log_count("sdw: link 1 up"), 1);
	CHECK_EQ_INT(fake_log_count("sdw: link 0 up"), 0);
	CHECK_EQ_INT(fake_log_count("not driven yet"), 0);

	/* The manager of link 1 numbered the codec, the sublink was powered alone and owns the sync. */
	CHECK_EQ_U32(ctl->links[1].shim.sublink, 1);
	CHECK_EQ_U32(ctl->links[1].shim.sync_owner, 1);
	CHECK_EQ_U32(ctl->links[1].bus.link, 1);
	CHECK_EQ_U32(ctl->links[1].cdns.link, 1);
	pthread_mutex_lock(&world_mutex);
	CHECK_EQ_INT(manager1.peripheral[0].device_number, 1);
	CHECK_EQ_INT(sdwmodel_trace_count(&manager), 0);
	CHECK_EQ_U32(mem_get(LCTL, 4) & SPA, 0);
	CHECK_EQ_U32(mem_get(LCTL, 4) & (SPA << 1), SPA << 1);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK_EQ_INT(fake_alloc_count(), alloc);
	CHECK_EQ_U32(mem_get(LCTL, 4) & (SPA << 1), 0);
	world_free();

	/* A controller with two sublinks has none for link 2, whatever the window. */
	world_fixture(ACPIMODEL_FIXTURE_L0_AMPS_L23);
	alloc = fake_alloc_count();
	pthread_mutex_lock(&world_mutex);
	mem_put(LINK1, 4, 0x18100000U);
	pthread_mutex_unlock(&world_mutex);
	unsup_set(UNSUP_LINK_PATH ".SWD2", "_ADR", SELECT_CODEC_L2_ADR);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	ctl = controller();
	CHECK_EQ_U32(ctl->link_mask, 1);
	CHECK_EQ_INT(fake_log_count("ace: link 2 is beyond the 2 sublinks of the controller, not used\n"), 1);
	CHECK_EQ_INT(fake_log_count("registers lie beyond"), 0);
	/* Link 3 has no driver either way; the sublink rule does not report a peripheral without a driver. */
	CHECK_EQ_INT(fake_log_count("ace: link 3: SoundWire peripheral"), 0);
	check_bound_attach(alloc);
	world_free();
}

/*
 * The hard interrupt handler: what it counts, acknowledges and wakes.
 */
static void
test_hard_irq(void)
{
	struct ace_controller *ctl;
	unsigned long saved;
	unsigned sdw;
	unsigned gis;
	unsigned cis;
	unsigned waited;
	uint32_t lctl;

	world(1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	settle();
	ctl = controller();

	/* A status of zero or of all ones is not the controller's. */
	A_SET(intsts_value, 0);
	CHECK_EQ_INT(fake_pci_irq_fire(&pci), 0);
	A_SET(intsts_value, 0xFFFFFFFFU);
	CHECK_EQ_INT(fake_pci_irq_fire(&pci), 0);
	saved = spin_lock_irqsave(&ctl->irq_lock);
	CHECK_EQ_INT(ctl->counters.gis, 0);
	CHECK_EQ_INT(ctl->counters.cis, 0);
	CHECK_EQ_INT(ctl->counters.sdw, 0);
	spin_unlock_irqrestore(&ctl->irq_lock, saved);

	/* The codec status bit is acknowledged and counted. */
	pthread_mutex_lock(&world_mutex);
	mem_put(ACE_REG_STATESTS, 2, 0x0005U);
	pthread_mutex_unlock(&world_mutex);
	A_SET(intsts_value, ACE_INTSTS_CIS);
	CHECK_EQ_INT(fake_pci_irq_fire(&pci), 1);
	pthread_mutex_lock(&world_mutex);
	CHECK_EQ_U32(mem_get(ACE_REG_STATESTS, 2), 0);
	pthread_mutex_unlock(&world_mutex);
	A_SET(intsts_value, 0);
	saved = spin_lock_irqsave(&ctl->irq_lock);
	cis = ctl->counters.cis;
	spin_unlock_irqrestore(&ctl->irq_lock, saved);
	CHECK_EQ_INT(cis, 1);

	/*
	 * The link's interrupt: counted, the link's enable bit dropped so the
	 * level goes quiet, and the worker woken to serve it.  The poll is
	 * switched off, so only the wake-up can bring the worker.
	 */
	ace_pci_flags_update(ctl, 0, ACE_FLAG_POLL_LCTL);
	for (waited = 0; waited < 50; waited++)
		usleep(1000);
	A_SET(link_pending, 1);
	A_SET(intsts_value, ACE_INTSTS_GIS);
	CHECK_EQ_INT(fake_pci_irq_fire(&pci), 1);
	saved = spin_lock_irqsave(&ctl->irq_lock);
	gis = ctl->counters.gis;
	sdw = ctl->counters.sdw;
	spin_unlock_irqrestore(&ctl->irq_lock, saved);
	CHECK_EQ_INT(gis, 1);
	CHECK_EQ_INT(sdw, 1);

	/* The worker serves it and switches the enable bit on again. */
	A_SET(intsts_value, 0);
	for (waited = 0; waited < 5000; waited++) {
		pthread_mutex_lock(&world_mutex);
		lctl = mem_get(LCTL, 4);
		pthread_mutex_unlock(&world_mutex);
		if ((lctl & LCTL_INTEN) != 0U && A_GET(link_pending) == 0)
			break;
		usleep(1000);
	}
	CHECK_EQ_U32(lctl & LCTL_INTEN, LCTL_INTEN);
	CHECK_EQ_INT(A_GET(link_pending), 0);

	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_INT(A_GET(lock_violations), 0);
	world_free();
}

/*
 * With no link interrupt the worker reads the link's control register every
 * few milliseconds and serves what it finds.
 */
static void
test_poll_path(void)
{
	unsigned before;
	unsigned waited;

	world(1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	settle();
	CHECK((flags_now() & ACE_FLAG_POLL_LCTL) != 0U);

	/* A link interrupt status in the register is served without any handler call. */
	pthread_mutex_lock(&world_mutex);
	before = A_GET(cadence_accesses);
	A_SET(link_pending, 1);
	pthread_mutex_unlock(&world_mutex);
	for (waited = 0; waited < 5000; waited++) {
		pthread_mutex_lock(&world_mutex);
		if (A_GET(cadence_accesses) != before) {
			pthread_mutex_unlock(&world_mutex);
			break;
		}
		pthread_mutex_unlock(&world_mutex);
		usleep(1000);
	}
	pthread_mutex_lock(&world_mutex);
	CHECK(A_GET(cadence_accesses) != before);
	A_SET(link_pending, 0);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_INT(controller()->counters.sdw, 0);

	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	world_free();
}

/*
 * Suspend powers everything down; resume brings it up and the set-up runs
 * again from its first step.
 */
static void
test_suspend_resume(void)
{
	world(1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	settle();

	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	CHECK_EQ_INT(state_now(), ACE_STATE_SUSPENDED);
	CHECK_EQ_U32(flags_now() & (ACE_FLAG_LINK_ON | ACE_FLAG_CTRL_UP |
				    ACE_FLAG_SUSPENDING | ACE_FLAG_QUIESCENT), ACE_FLAG_SUSPENDING | ACE_FLAG_QUIESCENT);
	pthread_mutex_lock(&world_mutex);
	CHECK_EQ_U32(mem_get(LCTL, 4) & (SPA | CPA | LCTL_INTEN), 0);
	CHECK_EQ_U32(mem_get(ACE_REG_GCTL, 4) & ACE_GCTL_CRST, 0);
	CHECK_EQ_U32(mem_get(ACE_REG_INTCTL, 4) & (ACE_INT_GIE | ACE_INT_CIE), 0);
	CHECK_EQ_U32(A_GET(intmask_at_power_off), 0);
	CHECK_EQ_U32(A_GET(intctl_at_hold) & (ACE_INT_GIE | ACE_INT_CIE), 0);
	pthread_mutex_unlock(&world_mutex);

	/* The state of the first job is forgotten and the log shows the set-up again. */
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	settle_rebuild();
	CHECK_EQ_INT(fake_log_count("sdw: link 0 up mclk 19200000 bus 19200000 row 50 col 8\n"), 1);
	CHECK_EQ_INT(fake_log_count("sdw: dev1 attached id 01fa:4243 version 3"), 1);
	CHECK_EQ_INT(fake_log_count("cs42l43: devid 0x42a43 rev 0x7 mcu patched fw 0x2105 bios 0 lock no\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: setup done in"), 0);
	CHECK_EQ_INT(fake_log_count("ace: resume deferred"), 0);
	CHECK_EQ_U32(flags_now() & (ACE_FLAG_LINK_ON | ACE_FLAG_CTRL_UP |
				    ACE_FLAG_SUSPENDING | ACE_FLAG_QUIESCENT), ACE_FLAG_LINK_ON | ACE_FLAG_CTRL_UP);
	pthread_mutex_lock(&world_mutex);
	CHECK_EQ_U32(mem_get(LCTL, 4) & (SPA | CPA), SPA | CPA);
	CHECK_EQ_U32(mem_get(ACE_REG_GCTL, 4) & ACE_GCTL_CRST, ACE_GCTL_CRST);
	pthread_mutex_unlock(&world_mutex);

	/* A second round works the same way. */
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	settle_rebuild();

	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK_EQ_INT(A_GET(sdw_accesses_without_power), 0);
	CHECK_EQ_INT(A_GET(lock_violations), 0);
	world_free();
}

/*
 * A suspend that finds the worker unable to stop in time reports EBUSY,
 * leaves the controller as it was, and the interrupted set-up finishes.
 */
static void
test_suspend_busy(void)
{
	unsigned waited;

	world(1);
	A_SET(stall_armed, 1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	for (waited = 0; waited < 5000 && A_GET(stalled) == 0; waited++)
		usleep(1000);
	CHECK_EQ_INT(A_GET(stalled), 1);

	CHECK_EQ_INT(fake_pci_suspend(&pci), EBUSY);
	CHECK_EQ_INT(fake_log_count("ace: suspend busy at enumerating\n"), 1);

	/* Nothing was stopped: the markers are gone and the hardware still runs. */
	CHECK_EQ_U32(flags_now() & (ACE_FLAG_SUSPENDING | ACE_FLAG_QUIESCENT), 0);
	CHECK_EQ_U32(flags_now() & (ACE_FLAG_LINK_ON | ACE_FLAG_CTRL_UP), ACE_FLAG_LINK_ON | ACE_FLAG_CTRL_UP);
	CHECK(state_now() != ACE_STATE_SUSPENDED);

	/* The worker is let go; the cancelled job is taken up again and finishes. */
	pthread_mutex_lock(&world_mutex);
	A_SET(stall_released, 1);
	pthread_cond_broadcast(&world_cond);
	pthread_mutex_unlock(&world_mutex);
	CHECK(wait_log("ace: setup done in", 5000));
	CHECK(wait_state(ACE_STATE_READY, 5000));

	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	world_free();
}

/*
 * A worker that does not stop in time makes detach fail with EBUSY and
 * return nothing; a second detach after the worker has stopped works.
 */
static void
test_detach_busy(void)
{
	struct ace_controller *ctl;
	unsigned waited;
	unsigned alloc;

	world(1);
	alloc = fake_alloc_count();
	A_SET(stall_armed, 1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	for (waited = 0; waited < 5000 && A_GET(stalled) == 0; waited++)
		usleep(1000);
	CHECK_EQ_INT(A_GET(stalled), 1);
	ctl = controller();

	CHECK_EQ_INT(fake_pci_detach(&pci, 0), EBUSY);
	CHECK_EQ_INT(fake_log_count("ace: detach busy: worker\n"), 1);

	/* The controller is still bound, with everything it holds. */
	CHECK(pci.driver_data == ctl);
	CHECK(fake_pci_device_held(&pci) != 0U);
	CHECK_EQ_INT(state_now(), ACE_STATE_DETACH_FAILED);
	CHECK_EQ_U32(flags_now() & ACE_FLAG_DETACHING, 0);
	CHECK_EQ_INT(A_GET(removal_seen), 0);

	/* A suspend of a bound controller that failed to detach is not blocked by the marker. */
	pthread_mutex_lock(&world_mutex);
	A_SET(stall_released, 1);
	pthread_cond_broadcast(&world_cond);
	pthread_mutex_unlock(&world_mutex);
	for (waited = 0; waited < 5000 && fake_threads_live() != 0U; waited++)
		usleep(1000);

	/* The second detach finds the worker stopped and finishes the job. */
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_INT(A_GET(removal_seen), 1);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK(pci.driver_data == NULL);
	CHECK_EQ_INT(fake_alloc_count(), alloc);
	CHECK_EQ_INT(fake_threads_live(), 0);
	world_free();
}

/*
 * A handler that will not go makes detach fail with EBUSY; the worker is
 * already stopped, and the second detach finishes.
 */
static void
test_detach_handler_busy(void)
{
	world(1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	settle();

	fake_pci_busy_disestablish(1);
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), EBUSY);
	CHECK_EQ_INT(fake_log_count("ace: detach busy: interrupt\n"), 1);
	CHECK(pci.driver_data != NULL);
	CHECK_EQ_INT(fake_threads_live(), 0);
	CHECK_EQ_U32(pci.irq_established, 1);
	CHECK_EQ_U32(pci.mapped, 1);

	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	world_free();
}

/*
 * A detach asked for by the worker itself cannot join itself: EBUSY, and
 * the controller stays as it was.
 */
static void
test_detach_from_worker(void)
{
	unsigned waited;

	world(1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	settle();

	pthread_mutex_lock(&world_mutex);
	A_SET(self_detach_armed, 1);
	for (waited = 0; waited < 5000 && A_GET(self_detach_done) == 0; waited++) {
		pthread_mutex_unlock(&world_mutex);
		usleep(1000);
		pthread_mutex_lock(&world_mutex);
	}
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_INT(A_GET(self_detach_done), 1);
	CHECK_EQ_INT(A_GET(self_detach_result), EBUSY);
	CHECK_EQ_INT(fake_log_count("ace: detach busy: worker\n"), 1);
	CHECK(pci.driver_data != NULL);

	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK_EQ_INT(fake_threads_live(), 0);
	world_free();
}

/*
 * A resume whose controller does not come out of reset returns 0, goes to
 * RESTARTING and lets the worker retry: after the first failure the retry
 * works and the set-up runs; with three failures the controller is BROKEN.
 */
static void
test_resume_failure(void)
{
	unsigned long saved;
	unsigned waited;

	/* One failed attempt, then the hardware answers. */
	world(1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	settle();
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	fake_log_clear();
	A_SET(crst_stuck, 2);
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK_EQ_INT(fake_log_count("ace: resume deferred at controller-reset: 110\n"), 1);
	CHECK(wait_log("ace: restart attempt 1: 110\n", 5000));
	CHECK(wait_log("ace: restart attempt 2: 0\n", 5000));
	settle_rebuild();
	CHECK_EQ_INT(fake_log_count("ace: restart failed"), 0);
	CHECK_EQ_INT(fake_log_count("sdw: dev1 attached id 01fa:4243 version 3"), 1);
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	world_free();

	/* Three failures give BROKEN with the hardware stopped. */
	world(1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	settle();
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	fake_log_clear();
	A_SET(crst_stuck, 100);

	/* A link event that was asked for before the sleep must not reach a stopped link. */
	saved = spin_lock_irqsave(&controller()->irq_lock);
	controller()->requests |= ACE_REQ_EVENT;
	spin_unlock_irqrestore(&controller()->irq_lock, saved);
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_state(ACE_STATE_BROKEN, 10000));
	CHECK_EQ_INT(fake_log_count("ace: restart attempt 1: 110\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: restart attempt 2: 110\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: restart attempt 3: 110\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: restart attempt 4"), 0);
	CHECK_EQ_INT(fake_log_count("ace: restart failed at controller-reset: 110\n"), 1);
	CHECK_EQ_U32(flags_now() & (ACE_FLAG_LINK_ON | ACE_FLAG_CTRL_UP), 0);
	for (waited = 0; waited < 100; waited++)
		usleep(1000);
	CHECK_EQ_INT(state_now(), ACE_STATE_BROKEN);

	/* A broken controller can still be detached, touching no link register. */
	A_SET(crst_stuck, 0);
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK_EQ_INT(A_GET(sdw_accesses_without_power), 0);
	world_free();
}


/*
 * The window must hold the SoundWire registers exactly: 0x30000 + 0x8000.
 */
static void
test_window_boundary(void)
{
	world(1);
	pci.bars[0].size = 0x38000U;
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	CHECK(wait_log("ace: setup done in", 5000));
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	world_free();

	world(1);
	pci.bars[0].size = 0x37FFFU;
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), ENODEV);
	CHECK_EQ_INT(fake_log_count("ace: attach stopped at sdw-window: 19\n"), 1);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	world_free();
}

/*
 * Without the firmware's clock property the manager's clock falls back to the
 * platform's 19.2 MHz.
 */
static void
test_clock_fallback(void)
{
	struct drv_acpi_node *node;
	char text[1200];

	world(1);
	node = NULL;
	CHECK_EQ_INT(drv_acpi_lookup(NULL, "\\_SB_.PC00.HDAS.IDA_.SNDW", &node), 0);
	strcpy(text, "Package [2] { Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01, Package [8] { ");
	strcat(text, "Package [2] { String \"intel-quirk-mask\", Integer 0x0 }, Package [2] { String ");
	strcat(text, "\"intel-sdw-doais\", Integer 0x3 }, Package [2] { String \"intel-sdw-dods\", Integer 0x1 }, ");
	strcat(text, "Package [2] { String \"mipi-sdw-clock-frequencies-supported\", Package [1] { Integer 0x927C00 } }, ");
	strcat(text, "Package [2] { String \"mipi-sdw-default-frame-rate\", Integer 0xBB80 }, ");
	strcat(text, "Package [2] { String \"mipi-sdw-default-frame-row-size\", Integer 0x32 }, ");
	strcat(text, "Package [2] { String \"mipi-sdw-default-frame-col-size\", Integer 0x4 }, ");
	strcat(text, "Package [2] { String \"mipi-sdw-dynamic-frame-shape\", Integer 0x1 } } }");
	CHECK_EQ_INT(acpimodel_replace_value(node, "LNK0", acpimodel_parse_object(text)), 0);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	CHECK(wait_log("ace: attach done in", 5000) || fake_log_count("ace: attach stopped") != 0);
	CHECK_EQ_INT(fake_log_count("sdw: link 0 up mclk 19200000 bus 19200000 row 50 col 8\n"), 1);
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	world_free();
}

/*
 * A failed attach whose handler will not go keeps the controller, so a
 * later detach can finish the job.
 */
static void
test_attach_cleanup_retained(void)
{
	world(1);
	A_SET(cpa_stuck, 1);
	fake_pci_busy_disestablish(1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	CHECK_EQ_INT(fake_log_count("ace: attach stopped at link-power: 110\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: attach cleanup retained: interrupt\n"), 1);
	CHECK(pci.driver_data != NULL);
	CHECK_EQ_U32(pci.irq_established, 1);
	CHECK_EQ_INT(fake_threads_live(), 0);

	/* With no worker to answer, a suspend does not wait for one. */
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);

	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK(pci.driver_data == NULL);
	world_free();
}

/*
 * An interrupt whose status is zero or all ones is not the controller's even
 * when the link register would say otherwise: the handler touches nothing.
 */
static void
test_irq_not_ours(void)
{
	struct ace_controller *ctl;
	unsigned long saved;
	unsigned sdw;

	world(1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	settle();
	ctl = controller();

	A_SET(link_pending, 1);
	A_SET(intsts_value, 0);
	CHECK_EQ_INT(fake_pci_irq_fire(&pci), 0);
	A_SET(intsts_value, 0xFFFFFFFFU);
	CHECK_EQ_INT(fake_pci_irq_fire(&pci), 0);
	A_SET(intsts_value, 0);
	saved = spin_lock_irqsave(&ctl->irq_lock);
	sdw = ctl->counters.sdw;
	spin_unlock_irqrestore(&ctl->irq_lock, saved);
	CHECK_EQ_INT(sdw, 0);
	pthread_mutex_lock(&world_mutex);
	CHECK_EQ_U32(mem_get(LCTL, 4) & LCTL_INTEN, LCTL_INTEN);
	pthread_mutex_unlock(&world_mutex);
	A_SET(link_pending, 0);

	/* A powered-down link is not read at all: no manager register is touched. */
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	A_SET(intsts_value, ACE_INTSTS_GIS);
	A_SET(link_pending, 1);
	CHECK_EQ_INT(fake_pci_irq_fire(&pci), 0);
	saved = spin_lock_irqsave(&ctl->irq_lock);
	sdw = ctl->counters.sdw;
	spin_unlock_irqrestore(&ctl->irq_lock, saved);
	CHECK_EQ_INT(sdw, 0);
	A_SET(intsts_value, 0);
	A_SET(link_pending, 0);
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_log("ace: setup done in", 5000));
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_INT(A_GET(sdw_accesses_without_power), 0);
	world_free();
}

static void *
detach_thread(
	void *argument)
{
	int *result;

	result = argument;
	*result = fake_pci_detach(&pci, 0);
	return NULL;
}

/*
 * A suspend that arrives while a detach is under way is refused.
 */
static void
test_suspend_during_detach(void)
{
	pthread_t thread;
	int result;
	unsigned waited;

	world(1);
	A_SET(stall_armed, 1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	for (waited = 0; waited < 5000 && A_GET(stalled) == 0; waited++)
		usleep(1000);
	CHECK_EQ_INT(A_GET(stalled), 1);

	/* The detach waits for the stalled worker with its marker set. */
	result = -1;
	CHECK_EQ_INT(pthread_create(&thread, NULL, detach_thread, &result), 0);
	for (waited = 0; waited < 5000 && (flags_now() & ACE_FLAG_DETACHING) == 0U; waited++)
		usleep(1000);
	CHECK((flags_now() & ACE_FLAG_DETACHING) != 0U);

	CHECK_EQ_INT(fake_pci_suspend(&pci), EBUSY);
	CHECK_EQ_INT(fake_log_count("ace: suspend busy at detach\n"), 1);

	/* The worker is let go in time and the detach finishes. */
	pthread_mutex_lock(&world_mutex);
	A_SET(stall_released, 1);
	pthread_cond_broadcast(&world_cond);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_INT(pthread_join(thread, NULL), 0);
	CHECK_EQ_INT(result, 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	world_free();
}

/*
 * Each resume gets all its restart attempts: after a restart that needed two
 * tries the next failing resume still tries three times.
 */
static void
test_restart_attempts_per_resume(void)
{
	world(1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	settle();

	/* A first resume that needs a second attempt. */
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	fake_log_clear();
	A_SET(crst_stuck, 2);
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_log("ace: restart attempt 2: 0\n", 5000));
	settle_rebuild();

	/* The next resume fails until it gives up: attempts 1, 2 and 3 are all made. */
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	fake_log_clear();
	A_SET(crst_stuck, 100);
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_state(ACE_STATE_BROKEN, 10000));
	CHECK_EQ_INT(fake_log_count("ace: restart attempt 1: 110\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: restart attempt 2: 110\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: restart attempt 3: 110\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: restart failed at controller-reset: 110\n"), 1);

	/* A broken controller can be suspended and resumed: the resume builds it again. */
	A_SET(crst_stuck, 0);
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	settle_rebuild();
	CHECK_EQ_INT(fake_log_count("sdw: dev1 attached id 01fa:4243 version 3"), 1);
	CHECK_EQ_INT(fake_log_count("cs42l43: devid 0x42a43 rev 0x7 mcu patched fw 0x2105 bios 0 lock no\n"), 1);

	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	world_free();
}

/*
 * The enable bit of the link's interrupt is given back only when the
 * controller is neither going to sleep nor being detached and the link is on.
 */
static void
test_interrupt_restore(void)
{
	struct ace_controller *ctl;
	uint32_t lctl;

	world(1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	settle();
	ctl = controller();

	/* The worker gives the enable bit back itself at the end of its turn. */
	CHECK(wait_idle(5000));

	/* The enable bit, once off, comes back by the call and by nothing else. */
	pthread_mutex_lock(&world_mutex);
	mem_put(LCTL, 4, mem_get(LCTL, 4) & ~LCTL_INTEN);
	pthread_mutex_unlock(&world_mutex);

	ace_pci_flags_update(ctl, ACE_FLAG_SUSPENDING, 0);
	ace_pci_link_interrupt_restore(ctl);
	pthread_mutex_lock(&world_mutex);
	lctl = mem_get(LCTL, 4);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_U32(lctl & LCTL_INTEN, 0);
	ace_pci_flags_update(ctl, 0, ACE_FLAG_SUSPENDING);

	ace_pci_flags_update(ctl, ACE_FLAG_DETACHING, 0);
	ace_pci_link_interrupt_restore(ctl);
	pthread_mutex_lock(&world_mutex);
	lctl = mem_get(LCTL, 4);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_U32(lctl & LCTL_INTEN, 0);
	ace_pci_flags_update(ctl, 0, ACE_FLAG_DETACHING);

	ace_pci_flags_update(ctl, 0, ACE_FLAG_LINK_ON);
	ace_pci_link_interrupt_restore(ctl);
	pthread_mutex_lock(&world_mutex);
	lctl = mem_get(LCTL, 4);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_U32(lctl & LCTL_INTEN, 0);
	ace_pci_flags_update(ctl, ACE_FLAG_LINK_ON, 0);

	ace_pci_link_interrupt_restore(ctl);
	pthread_mutex_lock(&world_mutex);
	lctl = mem_get(LCTL, 4);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_U32(lctl & LCTL_INTEN, LCTL_INTEN);

	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	world_free();
}

static void *
suspend_thread(
	void *argument)
{
	int *result;

	result = argument;
	*result = fake_pci_suspend(&pci);
	return NULL;
}

/*
 * A suspend that comes while the set-up is sleeping makes the job give up:
 * it does not finish before the sleep, and runs from its start after the
 * resume.
 */
static void
test_suspend_cancels_job(void)
{
	pthread_t thread;
	int result;
	unsigned waited;

	world(1);
	A_SET(stall_in_sleep, 1);
	A_SET(stall_armed, 1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	for (waited = 0; waited < 5000 && A_GET(stalled) == 0; waited++)
		usleep(1000);
	CHECK_EQ_INT(A_GET(stalled), 1);

	result = -1;
	CHECK_EQ_INT(pthread_create(&thread, NULL, suspend_thread, &result), 0);
	for (waited = 0; waited < 5000 && (flags_now() & ACE_FLAG_SUSPENDING) == 0U; waited++)
		usleep(1000);
	CHECK((flags_now() & ACE_FLAG_SUSPENDING) != 0U);

	/* The worker is let go within the time the suspend waits. */
	pthread_mutex_lock(&world_mutex);
	A_SET(stall_released, 1);
	pthread_cond_broadcast(&world_cond);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_INT(pthread_join(thread, NULL), 0);
	CHECK_EQ_INT(result, 0);
	CHECK_EQ_INT(state_now(), ACE_STATE_SUSPENDED);
	CHECK_EQ_INT(fake_log_count("ace: setup done in"), 0);

	A_SET(stall_in_sleep, 0);
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_log("ace: setup done in", 5000));
	CHECK(wait_state(ACE_STATE_READY, 5000));
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	world_free();
}

/*
 * A second detach while one waits for the worker is refused at once, and
 * does not disturb the first.
 */
static void
test_second_detach(void)
{
	struct ace_controller *ctl;
	pthread_t thread;
	int result;
	int second;
	unsigned waited;
	unsigned joining;
	unsigned long saved;
	uint64_t began;
	uint64_t took;

	world(1);
	A_SET(stall_armed, 1);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	for (waited = 0; waited < 5000 && A_GET(stalled) == 0; waited++)
		usleep(1000);
	CHECK_EQ_INT(A_GET(stalled), 1);
	ctl = controller();

	result = -1;
	CHECK_EQ_INT(pthread_create(&thread, NULL, detach_thread, &result), 0);
	joining = 0;
	for (waited = 0; waited < 5000 && joining == 0; waited++) {
		saved = spin_lock_irqsave(&ctl->irq_lock);
		joining = ctl->joining;
		spin_unlock_irqrestore(&ctl->irq_lock, saved);
		if (joining == 0)
			usleep(1000);
	}
	CHECK_EQ_INT(joining, 1);

	began = clock_ticks();
	second = fake_pci_detach(&pci, 0);
	took = clock_ticks() - began;
	CHECK_EQ_INT(second, EBUSY);
	CHECK(took < 50);
	CHECK_EQ_INT(fake_log_count("ace: detach busy: worker\n"), 1);

	/* The first detach goes on and finishes when the worker is let go. */
	pthread_mutex_lock(&world_mutex);
	A_SET(stall_released, 1);
	pthread_cond_broadcast(&world_cond);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_INT(pthread_join(thread, NULL), 0);
	CHECK_EQ_INT(result, 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	world_free();
}

/* The identities the binding test flows through the PCI core's rule. */
struct pci_case {
	uint16_t device;
	unsigned generation;
	const char *identity_tail;
};

static const struct pci_case pci_cases[] = {
	{ 0xA828U, 2U, "bar4 no\n" },
	{ 0xE428U, 3U, "bar4 no ace3\n" },
	{ 0xE328U, 3U, "bar4 no ace3\n" },
	{ 0x4D28U, 3U, "bar4 no ace3\n" },
	{ 0x7E28U, 1U, NULL },
	{ 0x7728U, 1U, NULL },
	{ 0x7F50U, 1U, NULL }
};

static const uint32_t pci_classes[] = { 0x040100U, 0x040101U, 0x040300U, 0x040380U };

static unsigned mmio_touched;

static uint32_t
count_io(
	void *context,
	int write,
	unsigned width,
	uint32_t offset,
	uint32_t value)
{
	(void)context;
	(void)write;
	(void)width;
	(void)offset;
	(void)value;
	A_ADD(mmio_touched, 1);
	return 0;
}

/*
 * The PCI core's binding of the driver: which functions match, and what the
 * generations do.  Every function of the table with the DSP's class (0x040100)
 * binds; the HDA classes and 0x040101 do not.  The first generation stops
 * before it allocates or touches anything, with one line.
 */
static void
test_pci_binding(void)
{
	char line[160];
	unsigned c;
	unsigned k;
	unsigned alloc;
	unsigned calls;
	size_t config;
	int attach_error;
	int score;

	/* The table: 7 rows, the Lunar Lake controller first, the DSP class in each. */
	world(1);
	CHECK_EQ_INT((int)fake_pci_driver()->id_count, 7);
	for (c = 0; c < 7U; c++) {
		CHECK_EQ_U32(fake_pci_driver()->ids[c].vendor, 0x8086U);
		CHECK_EQ_U32(fake_pci_driver()->ids[c].device, pci_cases[c].device);
		CHECK_EQ_U32(fake_pci_driver()->ids[c].class_code, 0x040100U);
		CHECK_EQ_U32(fake_pci_driver()->ids[c].class_mask, 0xFFFFFFU);
		CHECK_EQ_U32((unsigned)fake_pci_driver()->ids[c].driver_data, pci_cases[c].generation);
	}
	world_free();

	for (c = 0; c < 7U; c++) {
		/* The classes that are not the DSP's are refused whatever the device is. */
		world(1);
		alloc = fake_alloc_count();
		pci.product = pci_cases[c].device;
		for (k = 1; k < 4U; k++) {
			pci.class_code = pci_classes[k];
			score = fake_pci_probe(&pci, &attach_error);
			CHECK_EQ_INT(score, DRV_PCI_MATCH_NONE);
			CHECK_EQ_INT(attach_error, 0);
		}
		CHECK_EQ_INT(fake_log_count("ace:"), 0);
		CHECK_EQ_INT(fake_alloc_count(), alloc);
		CHECK_EQ_INT(pci.driver_data == NULL, 1);
		world_free();

		/* A product that is not in the table does not match in the DSP's class either. */
		if (c == 0U) {
			world(1);
			pci.product = 0x1234U;
			pci.class_code = 0x040100U;
			score = fake_pci_probe(&pci, &attach_error);
			CHECK_EQ_INT(score, DRV_PCI_MATCH_NONE);
			CHECK_EQ_INT(attach_error, 0);
			world_free();
		}

		/* The DSP's class. */
		world(1);
		alloc = fake_alloc_count();
		pci.product = pci_cases[c].device;
		pci.class_code = 0x040100U;
		if (pci_cases[c].generation == 1U) {
			/* No allocation, no PCI call, no register access, one line. */
			fake_mmio_set(count_io, NULL);
			A_SET(mmio_touched, 0);
			calls = fake_pci_calls();
			config = fake_pci_config_count();
			score = fake_pci_probe(&pci, &attach_error);
			CHECK_EQ_INT(score, DRV_PCI_MATCH_EXACT);
			CHECK_EQ_INT(attach_error, ENODEV);
			(void)snprintf(line, sizeof(line),
				       "ace: 8086:%04x is an ACE 1.x controller; its SoundWire audio needs the DSP firmware, not binding\n",
				       (unsigned)pci_cases[c].device);
			CHECK_EQ_INT(fake_log_count(line), 1);
			CHECK_EQ_INT(fake_log_count("ace:"), 1);
			CHECK_EQ_INT(fake_alloc_count(), alloc);
			CHECK_EQ_U32(A_GET(mmio_touched), 0);
			CHECK_EQ_U32(fake_pci_calls(), calls);
			CHECK_EQ_INT((int)fake_pci_config_count() == (int)config, 1);
			CHECK_EQ_INT(pci.driver_data == NULL, 1);
			CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
			CHECK_EQ_INT(fake_threads_live(), 0);
		} else {
			/* Binds, and the identity line carries the third generation's mark. */
			score = fake_pci_probe(&pci, &attach_error);
			CHECK_EQ_INT(score, DRV_PCI_MATCH_EXACT);
			CHECK_EQ_INT(attach_error, 0);
			settle();
			CHECK_EQ_INT((int)controller()->gen, (int)pci_cases[c].generation);
			(void)snprintf(line, sizeof(line),
				       "ace: 0000:00:1f.3 8086:%04x class 040100 bar0 0x6000000000 size 0x40000 %s",
				       (unsigned)pci_cases[c].device, pci_cases[c].identity_tail);
			CHECK_EQ_INT(fake_log_count(line), 1);
			CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
			CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
			CHECK_EQ_INT(fake_alloc_count(), alloc);
		}
		world_free();
	}
}

/* The attach's unlock that publishes the link wakes the worker and waits for its set-up. */
static unsigned early_wake_armed;
static unsigned early_wake_in_hook;

static void
early_wake_hook(
	struct mutex *mutex)
{
	struct ace_controller *ctl;

	if (!pthread_equal(pthread_self(), main_thread) || early_wake_in_hook != 0 || early_wake_armed == 0)
		return;
	ctl = controller();
	if (ctl == NULL || mutex != &ctl->ctl_mutex)
		return;

	early_wake_in_hook = 1;
	if (state_now() >= ACE_STATE_LINK_UP) {
		early_wake_armed = 0;

		/* Wakes the worker with nothing new asked, as any event would. */
		ace_setup_request(ctl, 0);
		CHECK(wait_state(ACE_STATE_READY, 5000));
	}
	early_wake_in_hook = 0;
}

/* A worker that wakes as soon as the attach gives back the state runs the set-up once. */
static void
test_attach_early_wake(void)
{
	world(1);
	early_wake_armed = 1;
	__atomic_store_n(&fake_mutex_unlock_hook, early_wake_hook, __ATOMIC_RELEASE);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	__atomic_store_n(&fake_mutex_unlock_hook, NULL, __ATOMIC_RELEASE);
	CHECK_EQ_U32(early_wake_armed, 0);
	CHECK(wait_idle(5000));
	CHECK_EQ_INT(fake_log_count("ace: setup done in "), 1);
	CHECK_EQ_INT(fake_log_count("ace: setup stopped"), 0);
	CHECK_EQ_INT(state_now(), ACE_STATE_READY);
	CHECK((flags_now() & ACE_FLAG_LINK_ON) != 0U);
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	world_free();
}

int
main(void)
{
	main_thread = pthread_self();
	fake_kern_reset();
	test_attach_full();
	test_attach_early_wake();
	test_attach_failures();
	test_attach_hardware_failures();
	test_no_peripheral();
	test_wrong_codec();
	test_unsupported_machine();
	test_link_selection();
	test_hard_irq();
	test_poll_path();
	test_suspend_resume();
	test_suspend_busy();
	test_detach_busy();
	test_detach_handler_busy();
	test_detach_from_worker();
	test_resume_failure();
	test_window_boundary();
	test_clock_fallback();
	test_attach_cleanup_retained();
	test_irq_not_ours();
	test_suspend_during_detach();
	test_restart_attempts_per_resume();
	test_interrupt_restore();
	test_suspend_cancels_job();
	test_second_detach();
	test_pci_binding();
	return fake_kern_finish() != 0;
}
