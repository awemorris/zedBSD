/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the speaker route: the amplifiers that the set-up brings to
 * the ready state, the route that adds the speaker to the headphone, the
 * play and pause that follow the stream, the level that follows the volume,
 * the protection check, the suspend and the shutdown, against the models of
 * the controller, the SoundWire manager with the codec and the two
 * amplifiers behind it, and the audio framework's fake.
 *
 * The world is that of the audio test (see there for the registers of the
 * playback stream).  The amplifiers run firmware 3.4.4, so a start finds
 * them awake and they are ready once their files, if any, are written.  The
 * level of an amplifier is the codec's speaker step doubled, in quarter
 * decibels, and the amplifier's register holds the quarter decibels times 64:
 * 50 percent is 15 dB down, which is step -30, 0.25 dB units -60 and the
 * register value 0x10000 - 3840 = 0xF100; 25 percent is 30 dB down, step
 * -60, units -120 and 0xE200.  100 percent is 0 dB, and the speaker
 * path is not given more than 0 dB, so 0.
 */

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <drivers/audio/pci-ace.h>
#include <kern/clock.h>

#include "ace-fw.h"
#include "ace-internal.h"
#include "ace-regs.h"
#include "acpimodel.h"
#include "ampmodel.h"
#include "check.h"
#include "fake-audio.h"
#include "fake-dma.h"
#include "fake-kern.h"
#include "fake-pci.h"
#include "sdwmodel.h"

/* The controller's window and the places inside it. */
/* The registers of the amplifiers that the test reads or sets. */
#define A_EINT_1	0x0000E010U
#define A_ASP_EN1	0x00004800U
#define A_ALG_LIST	0x02800000U
#define A_VOLUME	0x0340002CU
#define A_PS		0x03400150U

#define BAR_SIZE	0x40000U
#define ML_BASE		0x700U
#define LINK0		0x740U
#define LINK1		0x780U
#define LCTL		(LINK1 + 0x04U)
#define LOSIDV		(LINK1 + 0x08U)
#define LSYNC		(LINK1 + 0x1CU)
#define LEPTR		(LINK1 + 0x20U)
#define SDW_BASE	0x30000U
#define SDW_END		0x38000U
#define CDNS_BASE	0x30100U
#define CDNS_BASE_END	0x30180U
#define CDNS_INTSTAT	0x44U
#define CDNS_IP		0x34100U
#define CDNS_IP_END	0x341A8U

#define SPA		0x00010000U
#define LCTL_INTEN	0x00000020U
#define LCTL_INTSTS	0x80000000U
#define SYNCPU		0x00100000U

/* The playback stream and its registers. */
#define PLAY_INDEX	2U
#define PLAY_TAG	1U
#define STREAM_BASE	(0x80U + 0x20U * PLAY_INDEX)
#define STREAM_CTL	STREAM_BASE
#define STREAM_STS	(STREAM_BASE + 0x03U)
#define STREAM_CBL	(STREAM_BASE + 0x08U)
#define STREAM_LVI	(STREAM_BASE + 0x0CU)
#define STREAM_BDLPL	(STREAM_BASE + 0x18U)
#define STREAM_BDLPU	(STREAM_BASE + 0x1CU)
#define STREAM_DPIB	(0x1084U + 0x20U * PLAY_INDEX)
#define PCMSYCM		(SDW_BASE + 0x1EU)
#define CTL_SRST	0x01U
#define CTL_RUN		0x02U
#define STS_BCIS	0x04U

#define FRAGMENT	FAKE_AUDIO_FRAGMENT_BYTES
#define FRAGMENTS	FAKE_AUDIO_FRAGMENT_COUNT
#define RING_BYTES	FAKE_AUDIO_RING_BYTES

/* The states of the data port mirror. */
#define PORT_IDLE	0U
#define PORT_PREPARED	1U
#define PORT_ENABLED	2U

#define A_GET(x)	__atomic_load_n(&(x), __ATOMIC_SEQ_CST)
#define A_SET(x, v)	__atomic_store_n(&(x), (v), __ATOMIC_SEQ_CST)
#define A_ADD(x, v)	((void)__atomic_fetch_add(&(x), (unsigned)(v), __ATOMIC_SEQ_CST))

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
static struct ampspi amp_spi;
static uint8_t regs[BAR_SIZE];
static pthread_mutex_t world_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_t main_thread;

static unsigned link_pending;
static unsigned link_seen;	/* the manager's causes were read while the interrupt was raised; under world_mutex */
static uint32_t intsts_value;
static unsigned sdw_accesses_without_power;
static unsigned lock_violations;
static unsigned accesses;

/* What the stream model and the codec model do, and what they saw. */
struct sim {
	unsigned hold_run;	/* a request to stop the DMA is ignored */
	unsigned srst_holds;	/* a stream reset does not stop the DMA either */
	unsigned pll_silent;	/* the codec's clock never reports ready */
	unsigned nak_after_chen;/* after a channel enable the codec stops answering */
	unsigned crst_stuck;	/* how many times the controller's reset is not left */
	unsigned last_hp;
	unsigned last_spk;
	unsigned spk_silent;	/* the tweeter amplifiers never report their start or stop */
	unsigned run_rises;	/* how many times the DMA was started */
	uint64_t entry0;	/* the first entry of the list at the last start */
	unsigned lvi;		/* the last valid index at the last start */
	unsigned cbl;		/* the ring length at the last start */
	unsigned stale_reads;	/* reads of the position while the DMA does not run */
	unsigned bad_starts;
	unsigned hs_silent;	/* the headset type detect never reports its end */
};
static struct sim sim;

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

static int
in_cadence(
	uint32_t offset)
{
	if (offset >= CDNS_BASE && offset < CDNS_BASE_END)
		return 1;
	if (offset >= CDNS_IP && offset < CDNS_IP_END)
		return 1;
	return 0;
}

/* The codec's reactions to what the driver wrote.  The world mutex is held. */
static void
codec_react(void)
{
	uint32_t word;
	unsigned pll_on;
	unsigned hp;
	unsigned spk;

	/* The clock enable is answered by the ready bit, and its disable clears it. */
	word = sdwmodel_peripheral_get_word(&manager, 0, 0x14000);
	if ((word & 1U) != 0U && sim.pll_silent == 0U)
		sdwmodel_peripheral_set_word(&manager, 0, 0x1B30C, 1);
	if ((word & 1U) == 0U)
		sdwmodel_peripheral_set_word(&manager, 0, 0x1B30C, 0);

	/* The amplifiers only complete their start-up while the PLL feeds MCLK. */
	pll_on = 0;
	if ((word & 1U) != 0U && sdwmodel_peripheral_get_word(&manager, 0, 0x7004) == 1U)
		pll_on = 1;

	/* The amplifier enable and disable are answered by the start and stop bits. */
	hp = sdwmodel_peripheral_get_word(&manager, 0, 0x1011C) & 1U;
	if (hp != sim.last_hp) {
		sim.last_hp = hp;
		if (hp == 0U) {
			sdwmodel_peripheral_set_word(&manager, 0, 0x1B318, 0x400U);
		} else if (pll_on != 0U) {
			sdwmodel_peripheral_set_word(&manager, 0, 0x1B318, 0x800U);
		} else {
			sdwmodel_peripheral_set_word(&manager, 0, 0x1B318, 0);
		}
	}

	/* The tweeter amplifiers' enable and disable are answered by their start and stop bits. */
	spk = sdwmodel_peripheral_get_word(&manager, 0, 0x10124) & 3U;
	if (spk != sim.last_spk) {
		sim.last_spk = spk;
		if (sim.spk_silent == 0U) {
			if (spk == 0U) {
				sdwmodel_peripheral_set_word(&manager, 0, 0x1B330, 0x300U);
			} else if (pll_on != 0U) {
				sdwmodel_peripheral_set_word(&manager, 0, 0x1B330, 0xC0U);
			} else {
				sdwmodel_peripheral_set_word(&manager, 0, 0x1B330, 0);
			}
		}
	}

	/* The type detect reports its end as soon as its mode is selected. */
	if (sim.hs_silent == 0U && (sdwmodel_peripheral_get_word(&manager, 0, 0x10040) & 0x18000U) == 0x18000U)
		sdwmodel_peripheral_set_word(&manager, 0, 0x1B318,
					     sdwmodel_peripheral_get_word(&manager, 0, 0x1B318) | 0x200U);

	/* After the first channel enable, the codec leaves the next command unanswered. */
	if (sim.nak_after_chen != 0U &&
	    (sdwmodel_peripheral_get_byte(&manager, 0, 0x520) != 0U ||
	     sdwmodel_peripheral_get_byte(&manager, 0, 0x530) != 0U)) {
		sim.nak_after_chen = 0;
		manager.peripheral[0].nak_count = 1;
	}
}

/* Checks what a start of the playback DMA needs and remembers the list. */
static void
start_check(void)
{
	uint64_t bdl;
	uint64_t entry;
	uint32_t bit;

	bit = (uint32_t)1U << PLAY_INDEX;
	if ((mem_get(ACE_REG_INTCTL, 4) & bit) == 0U) {
		fake_fail(__FILE__, __LINE__, "DMA started with the stream's interrupt masked");
		sim.bad_starts++;
	}
	if (mem_get(STREAM_BDLPL, 4) == 0U && mem_get(STREAM_BDLPU, 4) == 0U) {
		fake_fail(__FILE__, __LINE__, "DMA started without a list");
		sim.bad_starts++;
	}
	if (mem_get(STREAM_CBL, 4) == 0U) {
		fake_fail(__FILE__, __LINE__, "DMA started without a ring length");
		sim.bad_starts++;
	}
	if (((mem_get(PCMSYCM, 2) & 0x3F00U) >> 8) != PLAY_TAG) {
		fake_fail(__FILE__, __LINE__, "DMA started without the tag in the stream map");
		sim.bad_starts++;
	}
	if ((mem_get(LOSIDV, 2) & (1U << PLAY_TAG)) == 0U) {
		fake_fail(__FILE__, __LINE__, "DMA started without the link owning the tag");
		sim.bad_starts++;
	}
	bdl = ((uint64_t)mem_get(STREAM_BDLPU, 4) << 32) | mem_get(STREAM_BDLPL, 4);
	entry = 0;
	if (fake_audio_bdl_reader(NULL, bdl, &entry) != 0)
		fake_fail(__FILE__, __LINE__, "the list is not readable");
	sim.entry0 = entry;
	sim.lvi = mem_get(STREAM_LVI, 2);
	sim.cbl = mem_get(STREAM_CBL, 4);
	sim.run_rises++;
}

static void
controller_reset_regs(void)
{
	unsigned index;

	/* The streams, the stream map and the link's ownership go back to 0. */
	memset(regs + 0x80, 0, 0x20U * 6U);
	for (index = 0; index < 6U; index++)
		mem_put(0x1084U + 0x20U * index, 4, 0);
	mem_put(PCMSYCM, 2, 0);
	mem_put(LOSIDV, 2, 0);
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

	(void)context;
	ctl = controller();

	/* The test's own thread is counted alone, so the worker's turns do not disturb a measurement. */
	if (pthread_equal(pthread_self(), main_thread))
		A_ADD(accesses, 1);

	/* The manager's own registers are the manager model's. */
	if (in_cadence(offset)) {
		pthread_mutex_lock(&world_mutex);
		if ((mem_get(LCTL, 4) & SPA) == 0)
			A_ADD(sdw_accesses_without_power, 1);
		real = sdwmodel_io(&manager);
		if (width != 4)
			fake_fail(__FILE__, __LINE__, "manager access of width %u", width);
		if (write) {
			real->write32(real->context, offset, value);
			result = 0;
		} else {
			result = real->read32(real->context, offset);
			if (offset == CDNS_BASE + CDNS_INTSTAT)
				link_seen = A_GET(link_pending);
		}
		codec_react();
		pthread_mutex_unlock(&world_mutex);
		return result;
	}

	pthread_mutex_lock(&world_mutex);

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
		if (offset == STREAM_DPIB && (mem_get(STREAM_CTL, 1) & CTL_RUN) == 0U)
			sim.stale_reads++;
		pthread_mutex_unlock(&world_mutex);
		return result;
	}

	old = mem_get(offset, width);
	if (offset == ACE_REG_GCTL && width == 4) {
		/* A reset that is not left: the attempt to leave it is ignored. */
		if (sim.crst_stuck != 0U && (value & ACE_GCTL_CRST) != 0U && (old & ACE_GCTL_CRST) == 0U) {
			sim.crst_stuck--;
			value &= ~ACE_GCTL_CRST;
		}
		if ((value & ACE_GCTL_CRST) == 0) {
			mem_put(ACE_REG_INTCTL, 4, 0);
			mem_put(ACE_REG_STATESTS, 2, 0);
			A_SET(intsts_value, 0);
			controller_reset_regs();
		}
	} else if (offset == LCTL && width == 4) {
		/* The power-ready bits follow the power requests. */
		value &= ~LCTL_INTSTS;
		value &= ~0x3F800000U;
		value |= (value & 0x007F0000U) << 7;

		/*
		 * The interrupt is a level: it falls only when the worker has
		 * served the manager since it was raised.  One raised after
		 * the worker read the causes stays up over the enable.
		 */
		if ((value & LCTL_INTEN) != 0 && link_seen != 0) {
			link_seen = 0;
			A_SET(link_pending, 0);
		}
	} else if (offset == LSYNC && width == 4) {
		value &= ~SYNCPU;
	} else if (offset == ACE_REG_STATESTS && width == 2) {
		value = old & ~value;
	} else if (offset >= 0x83U && offset < 0x83U + 0x20U * 30U &&
		   ((offset - 0x83U) % 0x20U) == 0 && width == 1) {
		value = old & ~value;
	} else if (offset == STREAM_CTL && width == 1) {
		/* A stream reset stops the DMA, unless the test says the DMA is stuck. */
		if ((value & CTL_SRST) != 0U && sim.srst_holds == 0U)
			value &= ~CTL_RUN;
		else if ((old & CTL_RUN) != 0U && (value & CTL_RUN) == 0U && sim.hold_run != 0U)
			value |= CTL_RUN;
		if ((old & CTL_SRST) != 0U && (value & CTL_SRST) == 0U)
			mem_put(STREAM_DPIB, 4, 0);
		if ((old & CTL_RUN) == 0U && (value & CTL_RUN) != 0U) {
			mem_put(offset, width, value);
			start_check();
		}
	}
	mem_put(offset, width, value);
	pthread_mutex_unlock(&world_mutex);
	return 0;
}

/*
 * Puts the two speaker amplifiers behind the codec's SPI master: awake, booted
 * and running firmware 3.4.4, so that a start finds only their tuning to write.
 */
static void
amps_install(void)
{
	struct ampspi_amp_config config;
	unsigned index;

	memset(&config, 0, sizeof(config));
	config.devid = 0x00035A56U;
	config.revid = 0x000000B2U;
	config.otpid = 0x00000005U;
	config.protection_before = 0;
	config.protection_after = 0;
	config.fw_ver_before = 0x00030404U;
	config.fw_ver_after = 0x00030404U;
	config.halo_before = 5;
	config.halo_after = 3;
	config.mbox_delay_us = 20000;
	config.boot_delay_us = 60000;
	config.cmd_delay_us = 500;
	config.ps_delay_us = 2000;
	ampspi_init(&amp_spi, &manager, 0);
	for (index = 0; index < 2U; index++) {
		config.otp[0] = (uint8_t)(1U + index);
		ampspi_amp_setup(&amp_spi, index, &config);
	}
}

/* Builds the world: registers, manager, firmware properties, the function. */
static void
world(void)
{
	fake_log_clear();
	fake_pci_reset();
	fake_audio_reset();
	acpimodel_reset();
	acpimodel_load_x9();
	acpimodel_add_table("NHLT", nhlt_table, sizeof(nhlt_table));

	pthread_mutex_lock(&world_mutex);
	A_SET(link_pending, 0);
	link_seen = 0;
	A_SET(intsts_value, 0);
	A_SET(sdw_accesses_without_power, 0);
	A_SET(lock_violations, 0);
	A_SET(accesses, 0);
	memset(&sim, 0, sizeof(sim));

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
	sdwmodel_attach(&manager, 0, codec_id);
	sdwmodel_peripheral_set_word(&manager, 0, 0x3000, 0x00042A43U);
	sdwmodel_peripheral_set_word(&manager, 0, 0x3004, 0x00000007U);
	sdwmodel_peripheral_set_word(&manager, 0, 0xB02C, 0x00000003U);
	sdwmodel_peripheral_set_word(&manager, 0, 0x114000, 0x00000512U);
	sdwmodel_peripheral_set_word(&manager, 0, 0x11401C, 0x00000004U);
	sdwmodel_peripheral_set_word(&manager, 0, 0x101000, 0x00000000U);
	amps_install();
	pthread_mutex_unlock(&world_mutex);

	fake_pci_device_init(&pci, BAR_SIZE);
	fake_mmio_set(world_io, NULL);
	CHECK_EQ_INT(drv_pci_ace_driver_register(), 0);
}

static void
world_free(void)
{
	pthread_mutex_lock(&world_mutex);
	sdwmodel_free(&manager);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_INT(drv_pci_driver_unregister((struct drv_pci_driver *)fake_pci_driver()), 0);
}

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

/* Attaches the controller and waits for the device node to be published. */
static void
up(void)
{
	world();
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	CHECK(wait_log("ace: setup done in", 5000));
	CHECK(wait_state(ACE_STATE_READY, 5000));
	CHECK(wait_jack(5000));
}

/* Detaches and checks what must hold at the end of every test. */
static void
down(void)
{
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK_EQ_INT(fake_audio_registered(), 0);
	CHECK_EQ_U32(fake_dma_live(), 0);
	CHECK_EQ_INT(A_GET(sdw_accesses_without_power), 0);
	CHECK_EQ_INT(A_GET(lock_violations), 0);
	CHECK_EQ_INT(sim.bad_starts, 0);
	world_free();
}

/* ------------------------------------------------------------------ */

/* The amplifier bits that the driver says can play, read under the mutex. */
static unsigned
amps_ready_now(void)
{
	struct ace_controller *ctl;
	unsigned value;

	ctl = controller();
	mutex_lock(&ctl->ctl_mutex);
	value = ctl->amp_ready;
	mutex_unlock(&ctl->ctl_mutex);
	return value;
}

/* The amplifiers a protection event paused. */
static unsigned
amps_held_now(void)
{
	struct ace_controller *ctl;
	unsigned value;

	ctl = controller();
	mutex_lock(&ctl->ctl_mutex);
	value = ctl->amp_held;
	mutex_unlock(&ctl->ctl_mutex);
	return value;
}

/* The output the codec holds. */
static enum ace_out
route_now(void)
{
	struct ace_controller *ctl;
	enum ace_out value;

	ctl = controller();
	mutex_lock(&ctl->ctl_mutex);
	value = ctl->route_out;
	mutex_unlock(&ctl->ctl_mutex);
	return value;
}

static int
wait_amps(
	unsigned mask,
	unsigned ms)
{
	unsigned waited;

	for (waited = 0; waited < ms; waited++) {
		if (amps_ready_now() == mask)
			return 1;
		usleep(1000);
	}
	return amps_ready_now() == mask;
}

static int
wait_route(
	enum ace_out out,
	unsigned ms)
{
	unsigned waited;

	for (waited = 0; waited < ms; waited++) {
		if (route_now() == out)
			return 1;
		usleep(1000);
	}
	return route_now() == out;
}

/* The state of an amplifier, read while nothing else runs on it. */
static enum cs35l56_state
amp_state(
	unsigned index)
{
	struct ace_controller *ctl;
	enum cs35l56_state state;

	ctl = controller();
	mutex_lock(&ctl->amp_mutex);
	state = ctl->amp_fn[index].amp.state;
	mutex_unlock(&ctl->amp_mutex);
	return state;
}

static int
wait_amp_state(
	unsigned index,
	enum cs35l56_state state,
	unsigned ms)
{
	unsigned waited;

	for (waited = 0; waited < ms; waited++) {
		if (amp_state(index) == state)
			return 1;
		usleep(1000);
	}
	return amp_state(index) == state;
}

/* A register of an amplifier. */
static uint32_t
amp_reg(
	unsigned index,
	uint32_t address)
{
	uint32_t value;

	pthread_mutex_lock(&world_mutex);
	value = ampspi_amp_value(&amp_spi, index, address);
	pthread_mutex_unlock(&world_mutex);
	return value;
}

/* How many plays and pauses an amplifier took. */
static unsigned
chip_plays(
	unsigned index)
{
	unsigned value;

	pthread_mutex_lock(&world_mutex);
	value = amp_spi.chip[index].plays;
	pthread_mutex_unlock(&world_mutex);
	return value;
}

static unsigned
chip_pauses(
	unsigned index)
{
	unsigned value;

	pthread_mutex_lock(&world_mutex);
	value = amp_spi.chip[index].pauses;
	pthread_mutex_unlock(&world_mutex);
	return value;
}

/* The set-up runs to the end and the speaker joins the route. */
static void
up_speaker(void)
{
	up();
	CHECK(wait_amps(3U, 5000));
	CHECK(wait_route(ACE_OUT_SPEAKER, 5000));
}

static void
volume_percent(
	unsigned left,
	unsigned right)
{
	struct audio_volume volume;

	volume.left = left;
	volume.right = right;
	volume.muted = 0;
	volume.reserved = 0;
	CHECK_EQ_INT(fake_audio_volume_set(&volume), 0);
}

/*
 * The set-up brings both amplifiers to the ready state, names what it found
 * and the route holds the speaker, as nothing is plugged into the jack.
 */
static void
test_ready_route(void)
{
	struct ace_controller *ctl;

	up_speaker();
	ctl = controller();
	CHECK_EQ_INT(amp_state(0), CS35L56_READY);
	CHECK_EQ_INT(amp_state(1), CS35L56_READY);
	CHECK_EQ_U32(amps_held_now(), 0);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 uid 0x"), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 1 uid 0x"), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 firmware reinit file none\n"), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 1 firmware reinit file none\n"), 1);

	/* Nothing plays before the stream runs. */
	CHECK_EQ_U32(chip_plays(0), 0);
	CHECK_EQ_U32(chip_plays(1), 0);
	CHECK_EQ_U32(amp_reg(0, A_ASP_EN1), 0);
	(void)ctl;
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	down();
}

/*
 * The amplifiers play while the stream runs and rest when it stops; each
 * takes the level of its own channel.
 */
static void
test_play_volume(void)
{
	up_speaker();

	/* A level set while idle is kept and reaches the amplifier at the play. */
	volume_percent(50, 25);
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK_EQ_INT(amp_state(0), CS35L56_PLAYING);
	CHECK_EQ_INT(amp_state(1), CS35L56_PLAYING);
	CHECK_EQ_U32(chip_plays(0), 1);
	CHECK_EQ_U32(chip_plays(1), 1);
	CHECK_EQ_U32(amp_reg(0, A_VOLUME), 0xF100U);
	CHECK_EQ_U32(amp_reg(1, A_VOLUME), 0xE200U);
	CHECK_EQ_U32(amp_reg(0, A_ASP_EN1), 0x30001U);
	CHECK_EQ_U32(amp_reg(1, A_ASP_EN1), 0x30002U);

	/* A level set while playing is written at once. */
	volume_percent(100, 50);
	CHECK_EQ_U32(amp_reg(0, A_VOLUME), 0);
	CHECK_EQ_U32(amp_reg(1, A_VOLUME), 0xF100U);
	CHECK_EQ_U32(chip_plays(0), 1);

	/* The stop pauses them. */
	fake_audio_close(0);
	CHECK_EQ_INT(amp_state(0), CS35L56_READY);
	CHECK_EQ_INT(amp_state(1), CS35L56_READY);
	CHECK_EQ_U32(chip_pauses(0), 1);
	CHECK_EQ_U32(chip_pauses(1), 1);
	CHECK_EQ_U32(amp_reg(0, A_ASP_EN1), 0);
	CHECK_EQ_U32(amp_reg(1, A_ASP_EN1), 0);
	CHECK_EQ_U32(amps_ready_now(), 3);

	/* The next start plays again, with the level that was set. */
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK_EQ_U32(chip_plays(0), 2);
	CHECK_EQ_U32(chip_plays(1), 2);
	CHECK_EQ_U32(amp_reg(1, A_VOLUME), 0xF100U);
	fake_audio_close(0);
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	down();
}

/*
 * A protection event pauses the amplifier that raised it, leaves the other
 * playing, and the amplifier plays again at the next start.
 */
static void
test_protection(void)
{
	up_speaker();
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK_EQ_INT(amp_state(1), CS35L56_PLAYING);

	/* The short-circuit latch of the right amplifier. */
	pthread_mutex_lock(&world_mutex);
	ampmodel_set(&amp_spi.amp[1], A_EINT_1, 0x80000000U);
	pthread_mutex_unlock(&world_mutex);

	/* The worker looks once a second of the clock. */
	CHECK(wait_log("cs35l56: amp 1 protection event 0x1\n", 8000));
	CHECK(wait_amp_state(1, CS35L56_READY, 2000));
	CHECK_EQ_U32(amps_held_now(), 2);
	CHECK_EQ_INT(amp_state(0), CS35L56_PLAYING);
	CHECK_EQ_U32(chip_pauses(1), 1);
	CHECK_EQ_U32(amp_reg(1, A_ASP_EN1), 0);

	/* It stays paused while the stream runs: no new play follows. */
	usleep(50000);
	CHECK_EQ_U32(chip_plays(1), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 protection event"), 0);

	/* The stop pauses the other one; the start plays both again. */
	fake_audio_close(0);
	CHECK_EQ_INT(amp_state(0), CS35L56_READY);
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK_EQ_U32(amps_held_now(), 0);
	CHECK_EQ_INT(amp_state(0), CS35L56_PLAYING);
	CHECK_EQ_INT(amp_state(1), CS35L56_PLAYING);
	CHECK_EQ_U32(chip_plays(1), 2);
	fake_audio_close(0);
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	down();
}

/*
 * An amplifier whose firmware does not reach the playing power state is
 * left out; the stream and the other amplifier are not harmed.
 */
static void
test_play_failure(void)
{
	up_speaker();
	pthread_mutex_lock(&world_mutex);
	amp_spi.chip[0].config.ps_stuck = 1;
	pthread_mutex_unlock(&world_mutex);

	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK_EQ_INT(amp_state(0), CS35L56_FAILED);
	CHECK_EQ_INT(amp_state(1), CS35L56_PLAYING);
	CHECK_EQ_U32(amps_ready_now(), 2);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 did not reach power state 0"), 1);
	CHECK_EQ_INT(fake_log_count("ace: amp 0 play failed"), 1);

	/* The route still holds the speaker, for the amplifier that plays. */
	CHECK_EQ_INT(route_now(), ACE_OUT_SPEAKER);
	fake_audio_close(0);
	CHECK_EQ_INT(amp_state(1), CS35L56_READY);
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	down();
}

/* ------------------------------------------------------------------ */

/* The test images, as the amplifier test builds them. */
#define IMAGE_MAX	4096U

struct image {
	uint8_t bytes[IMAGE_MAX];
	size_t length;
};

static struct image reinit_wmfw;
static struct image tuning;

static void
put_le(
	uint8_t *bytes,
	uint32_t value,
	unsigned width)
{
	unsigned index;

	for (index = 0; index < width; index++)
		bytes[index] = (uint8_t)(value >> (8 * index));
}

static void
put_be(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}

static void
wmfw_begin(
	struct image *image)
{
	memset(image, 0, sizeof(*image));
	memcpy(image->bytes, "WMFW", 4);
	put_le(image->bytes + 4, 40, 4);
	image->bytes[8] = 1;
	image->bytes[10] = 4;
	image->bytes[11] = 3;
	image->length = 40;
}

static void
wmfw_region(
	struct image *image,
	uint32_t offset,
	uint8_t type,
	const uint8_t *data,
	uint32_t length)
{
	uint8_t *at;

	at = image->bytes + image->length;
	put_le(at, offset, 3);
	at[3] = type;
	put_le(at + 4, length, 4);
	memcpy(at + 8, data, length);
	image->length += 8U + length;
}

static void
bin_begin(
	struct image *image)
{
	memset(image, 0, sizeof(*image));
	memcpy(image->bytes, "WMDR", 4);
	put_le(image->bytes + 4, 16, 4);
	image->bytes[11] = 1;
	image->length = 16;
}

static void
bin_block(
	struct image *image,
	uint32_t offset16,
	uint32_t type,
	uint32_t algorithm,
	const uint8_t *data,
	uint32_t length)
{
	uint8_t *at;

	at = image->bytes + image->length;
	put_le(at, offset16, 2);
	put_le(at + 2, type, 2);
	put_le(at + 4, algorithm, 4);
	put_le(at + 8, 1, 4);
	put_le(at + 12, 0, 4);
	put_le(at + 16, length, 4);
	memcpy(at + 20, data, length);
	image->length += 20U + ((length + 3U) & ~3U);
}

/* The 92 bytes of the algorithm list a running firmware keeps in its memory. */
static void
alg_list_bytes(
	uint8_t *list)
{
	memset(list, 0, 92);
	put_be(list + 12, 0xFAFAU);
	put_be(list + 16, 0x00030404U);
	put_be(list + 20, 0x100U);
	put_be(list + 28, 0x200U);
	put_be(list + 36, 2U);
	put_be(list + 40, 0xAAA1U);
	put_be(list + 48, 0x300U);
	put_be(list + 56, 0x400U);
	put_be(list + 64, 0xBBB2U);
	put_be(list + 72, 0x500U);
	put_be(list + 80, 0x600U);
	put_be(list + 88, 0x00BEDEADU);
}

static void
images_build(void)
{
	uint8_t eight[8];
	uint8_t four[4];
	unsigned index;

	for (index = 0; index < 8U; index++)
		eight[index] = (uint8_t)(0x80U + index);
	for (index = 0; index < 4U; index++)
		four[index] = (uint8_t)(0xC1U + index);

	wmfw_begin(&reinit_wmfw);
	wmfw_region(&reinit_wmfw, 0x100, 5, eight, 8);
	wmfw_region(&reinit_wmfw, 0, 0xFE, eight, 4);

	bin_begin(&tuning);
	bin_block(&tuning, 8, 5, 0xAAA1, four, 4);
	bin_block(&tuning, 0, 6, 0xBBB2, eight, 8);
	bin_block(&tuning, 0, 0x12, 0xAAA1, four, 4);
}

/* Puts the algorithm list into both amplifiers' memory, as a running firmware has it. */
static void
preload_alg_lists(void)
{
	uint8_t list[92];
	unsigned word;
	unsigned index;
	uint32_t value;

	alg_list_bytes(list);
	pthread_mutex_lock(&world_mutex);
	for (index = 0; index < 2U; index++) {
		for (word = 0; word < 23U; word++) {
			value = ((uint32_t)list[4U * word] << 24) | ((uint32_t)list[4U * word + 1U] << 16) |
				((uint32_t)list[4U * word + 2U] << 8) | (uint32_t)list[4U * word + 3U];
			CHECK_EQ_INT(ampmodel_write(&amp_spi.amp[index], A_ALG_LIST + 4U * word, value), 0);
		}
	}
	pthread_mutex_unlock(&world_mutex);
}

/* The four file names the driver tries for an amplifier of this machine. */
static void
names_of(
	unsigned side,
	char names[][ACE_FW_NAME_MAX])
{
	struct cs35l56_fw_key key;
	unsigned count;

	memset(&key, 0, sizeof(key));
	key.ssid = 0x17AA233BU;
	key.rev = 0xB2U;
	key.secured = 0;
	key.reinit = 1;
	key.fw_version = 0x030404U;
	key.speaker_id = 0;
	key.side = side;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 4U, &count), 0);
	CHECK_EQ_U32(count, 4);
}

static void
attach_with_files(void)
{
	world();
	preload_alg_lists();
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	CHECK(wait_log("ace: setup done in", 5000));
	CHECK(wait_state(ACE_STATE_READY, 5000));
}

/*
 * The files an amplifier finds: the left one has files of its side, the
 * right one the shared files; the program image and the tuning are written
 * and each is logged with its name.
 */
static void
test_files(void)
{
	static char left[4][ACE_FW_NAME_MAX];
	static char right[4][ACE_FW_NAME_MAX];
	char line[ACE_FW_NAME_MAX + 64];
	unsigned reinits0;
	unsigned reinits1;

	images_build();
	fake_firmware_clear();
	names_of(0, left);
	names_of(1, right);

	/* The left amplifier has both of its side's files and also a shared tuning that must not be used. */
	fake_firmware_add(left[0], reinit_wmfw.bytes, reinit_wmfw.length);
	fake_firmware_add(left[2], tuning.bytes, tuning.length);
	fake_firmware_add(left[3], tuning.bytes, tuning.length);

	/* The right amplifier has only the shared files. */
	fake_firmware_add(right[1], reinit_wmfw.bytes, reinit_wmfw.length);
	fake_firmware_add(right[3], tuning.bytes, tuning.length);

	attach_with_files();
	CHECK(wait_amps(3U, 5000));

	snprintf(line, sizeof(line), "cs35l56: amp 0 firmware reinit file %s\n", left[0]);
	CHECK_EQ_INT(fake_log_count(line), 1);
	snprintf(line, sizeof(line), "cs35l56: amp 0 firmware reinit file %s\n", left[2]);
	CHECK_EQ_INT(fake_log_count(line), 1);
	snprintf(line, sizeof(line), "cs35l56: amp 0 firmware reinit file %s\n", left[3]);
	CHECK_EQ_INT(fake_log_count(line), 0);
	snprintf(line, sizeof(line), "cs35l56: amp 1 firmware reinit file %s\n", right[1]);
	CHECK_EQ_INT(fake_log_count(line), 1);
	snprintf(line, sizeof(line), "cs35l56: amp 1 firmware reinit file %s\n", right[3]);
	CHECK_EQ_INT(fake_log_count(line), 1);
	CHECK_EQ_INT(amp_state(0), CS35L56_READY);
	CHECK_EQ_INT(amp_state(1), CS35L56_READY);

	/* Each amplifier took its program image once. */
	pthread_mutex_lock(&world_mutex);
	reinits0 = amp_spi.chip[0].reinits;
	reinits1 = amp_spi.chip[1].reinits;
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_U32(reinits0, 1);
	CHECK_EQ_U32(reinits1, 1);
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	down();
	fake_firmware_clear();
}

/*
 * A program image of an amplifier's own side without the tuning of that
 * side is not used alone: the amplifier runs the firmware it has.
 */
static void
test_files_partial(void)
{
	static char left[4][ACE_FW_NAME_MAX];
	char line[ACE_FW_NAME_MAX + 64];

	images_build();
	fake_firmware_clear();
	names_of(0, left);
	fake_firmware_add(left[0], reinit_wmfw.bytes, reinit_wmfw.length);
	fake_firmware_add(left[3], tuning.bytes, tuning.length);

	attach_with_files();
	CHECK(wait_amps(3U, 5000));
	snprintf(line, sizeof(line), "cs35l56: amp 0 tuning for %s is missing\n", left[0]);
	CHECK_EQ_INT(fake_log_count(line), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 firmware reinit file none\n"), 1);
	CHECK_EQ_INT(amp_state(0), CS35L56_READY);
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	down();
	fake_firmware_clear();
}

/* ------------------------------------------------------------------ */

/*
 * A suspend leaves no amplifier ready and the amplifiers asleep; the
 * resume's rebuild brings them back and the speaker rejoins the route.
 */
static void
test_suspend_resume(void)
{
	up_speaker();

	/* A stream that runs is paused by the suspend's park. */
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK_EQ_INT(amp_state(0), CS35L56_PLAYING);
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	CHECK_EQ_U32(amps_ready_now(), 0);
	CHECK_EQ_U32(amps_held_now(), 0);
	CHECK_EQ_INT(amp_state(0), CS35L56_SUSPENDED);
	CHECK_EQ_INT(amp_state(1), CS35L56_SUSPENDED);
	CHECK_EQ_U32(chip_pauses(0), 1);
	CHECK_EQ_U32(amp_reg(0, A_PS), 3);

	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_amps(3U, 8000));
	CHECK(wait_state(ACE_STATE_READY, 8000));
	CHECK(wait_route(ACE_OUT_SPEAKER, 5000));

	/* The framework restarts the stream that the suspend put aside, and the amplifiers play again. */
	CHECK(wait_amp_state(0, CS35L56_PLAYING, 5000));
	CHECK(wait_amp_state(1, CS35L56_PLAYING, 5000));
	CHECK_EQ_U32(chip_plays(0), 2);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 uid 0x"), 1);

	fake_audio_close(0);
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	down();
}

/* The shutdown pauses a playing amplifier without waiting for anything. */
static void
test_shutdown(void)
{
	const struct drv_pci_driver *driver;

	up_speaker();
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK_EQ_INT(amp_state(0), CS35L56_PLAYING);

	driver = fake_pci_driver();
	CHECK(driver != NULL);
	CHECK(driver->shutdown != NULL);
	driver->shutdown(&pci);
	CHECK_EQ_INT(amp_state(0), CS35L56_READY);
	CHECK_EQ_INT(amp_state(1), CS35L56_READY);
	CHECK_EQ_U32(amp_reg(0, A_ASP_EN1), 0);
	CHECK_EQ_U32(amp_reg(1, A_ASP_EN1), 0);

	fake_audio_close(0);
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	down();
}

/* Raises the link's interrupt and waits until the worker has served it. */
static void
link_kick(void)
{
	unsigned waited;

	A_SET(link_pending, 1);
	A_SET(intsts_value, ACE_INTSTS_GIS);
	(void)fake_pci_irq_fire(&pci);
	A_SET(intsts_value, 0);
	for (waited = 0; waited < 5000 && A_GET(link_pending) != 0; waited++)
		usleep(1000);
	CHECK_EQ_INT(A_GET(link_pending), 0);
}

/*
 * The codec reports a jack interrupt: tip 1 is a plug, type is what the
 * detect reports, cause is the codec's own status.  Waits for the report to
 * be acknowledged and lets the peripheral stop asking.
 */
static void
jack_event(
	unsigned tip,
	unsigned type,
	uint32_t cause)
{
	unsigned waited;
	unsigned left;

	pthread_mutex_lock(&world_mutex);
	sdwmodel_peripheral_set_word(&manager, 0, 0x10028, tip != 0U ? 0x0CU : 0U);
	sdwmodel_peripheral_set_word(&manager, 0, 0x10048, type);
	sdwmodel_peripheral_set_word(&manager, 0, 0x1B018, cause);
	sdwmodel_peripheral_set_byte(&manager, 0, 0x40, 0x04);
	manager.peripheral[0].alert = 1;
	pthread_mutex_unlock(&world_mutex);

	link_kick();
	for (waited = 0; waited < 5000; waited++) {
		pthread_mutex_lock(&world_mutex);
		left = sdwmodel_peripheral_get_byte(&manager, 0, 0x40);
		pthread_mutex_unlock(&world_mutex);
		if (left == 0U)
			break;
		usleep(1000);
	}
	CHECK_EQ_U32(left, 0);

	pthread_mutex_lock(&world_mutex);
	manager.peripheral[0].alert = 0;
	sdwmodel_peripheral_set_word(&manager, 0, 0x1B018, 0);
	pthread_mutex_unlock(&world_mutex);
	link_kick();
}

/*
 * A plug takes the output from the speaker, and the amplifiers that play
 * stop; the plug taken out gives the speaker back and they play again.  The
 * stream runs through both.  A jack that cannot be read leaves the speaker
 * and the headphone together.
 */
static void
test_jack_switch(void)
{
	struct ace_controller *ctl;
	unsigned waited;

	up_speaker();
	ctl = controller();

	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK_EQ_INT(amp_state(0), CS35L56_PLAYING);
	CHECK_EQ_INT(amp_state(1), CS35L56_PLAYING);
	CHECK_EQ_U32(chip_plays(0), 1);

	/* A headphone: the amplifiers pause before the data goes, the stream goes on. */
	jack_event(1, 2, 0x4);
	CHECK(wait_route(ACE_OUT_HEADPHONE, 5000));
	CHECK(wait_amp_state(0, CS35L56_READY, 5000));
	CHECK(wait_amp_state(1, CS35L56_READY, 5000));
	CHECK_EQ_U32(chip_pauses(0), 1);
	CHECK_EQ_U32(chip_pauses(1), 1);
	CHECK_EQ_U32(amp_reg(0, A_ASP_EN1), 0);
	CHECK_EQ_U32(amps_ready_now(), 3);
	CHECK_EQ_U32(ctl->dir[0].state, ACE_STREAM_RUNNING);
	CHECK_EQ_U32(ctl->codec_fn.codec.muted, 0);

	/* Taken out: the speaker plays again at once, without a new start. */
	jack_event(0, 0, 0x8);
	CHECK(wait_route(ACE_OUT_SPEAKER, 5000));
	CHECK(wait_amp_state(0, CS35L56_PLAYING, 5000));
	CHECK(wait_amp_state(1, CS35L56_PLAYING, 5000));
	CHECK_EQ_U32(chip_plays(0), 2);
	CHECK_EQ_U32(chip_plays(1), 2);
	CHECK_EQ_U32(amp_reg(0, A_ASP_EN1), 0x30001U);
	CHECK_EQ_U32(ctl->dir[0].state, ACE_STREAM_RUNNING);

	/* A headset takes the output the same way. */
	jack_event(1, 4, 0x4);
	CHECK(wait_route(ACE_OUT_HEADPHONE, 5000));
	CHECK(wait_amp_state(0, CS35L56_READY, 5000));
	CHECK_EQ_U32(chip_pauses(0), 2);

	/* The stream stops with the plug in, and starts again: the speaker stays silent. */
	fake_audio_close(0);
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK_EQ_INT(amp_state(0), CS35L56_READY);
	CHECK_EQ_INT(amp_state(1), CS35L56_READY);
	CHECK_EQ_U32(chip_plays(0), 2);
	fake_audio_close(0);

	/* A jack that cannot be read: both play. */
	jack_event(0, 0, 0x8);
	CHECK(wait_route(ACE_OUT_SPEAKER, 5000));
	sim.hs_silent = 1;
	jack_event(1, 4, 0x4);
	for (waited = 0; waited < 5000 && fake_log_count("ace: jack read failed: ") == 0; waited++)
		usleep(1000);
	CHECK_EQ_INT(fake_log_count("ace: jack read failed: "), 1);
	CHECK(wait_route(ACE_OUT_BOTH, 5000));
	sim.hs_silent = 0;
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	down();
}

int
main(void)
{
	main_thread = pthread_self();
	fake_kern_reset();
	test_ready_route();
	test_jack_switch();
	test_play_volume();
	test_protection();
	test_play_failure();
	test_files();
	test_files_partial();
	test_suspend_resume();
	test_shutdown();
	return fake_kern_finish() != 0;
}
