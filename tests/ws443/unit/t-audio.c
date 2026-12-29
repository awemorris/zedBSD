/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the audio side of the driver: the ready rule and the wait that
 * uses it, the node's publish and withdraw, and the playback stream's
 * prepare, start, stop, position, volume, park and unpark, against a model
 * of the controller, the SoundWire manager with the codec behind it, and the
 * audio framework's fake.
 *
 * The controller is attached as in the attach test and its set-up runs to
 * the published state.  The register model of the world adds what the audio
 * code depends on, worked out by hand from the High Definition Audio
 * Specification 1.0a and the controller's register map: with GCAP 0x4201
 * there are 2 input streams and 4 output streams, so the playback stream is
 * index 2, its registers start at 0x80 + 0x20 * 2 = 0xC0 and its
 * position-in-buffer register is at 0x1084 + 0x20 * 2 = 0x10C4.  Its tag is
 * 1, so its bit in the link ownership register is 0x0002 and its bit in the
 * interrupt control register is 0x4.  The stream map register of the data
 * interface 2 is at 0x30000 + 0x16 + 4 * 2 = 0x3001E and holds the highest
 * channel (2 channels, so 1) in bits 7:4 and the tag in bits 13:8, that is
 * 0x0110 for playback.  The model refuses a start of the DMA unless the
 * interrupt bit is set, the list and the ring are programmed, the map holds
 * the tag and the link owns it, remembers the first entry of the list, and
 * counts a read of the position register while the DMA is not running.  The
 * ring is 32 KiB as 8 fragments of 4096 bytes.  The codec's reactions are
 * those of its register map: the clock enable is answered by the ready bit
 * and the amplifier enable by its start or stop bit.
 */

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <drivers/audio/pci-ace.h>
#include <kern/clock.h>
#include <kern/thread.h>

#include "ace-internal.h"
#include "ace-test.h"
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

/*
 * What the endpoint table the world serves holds for a digital microphone:
 * 0 none (the first endpoint is a serial port), 1 a capture endpoint on the
 * PDM link, as the X9's table does, 2 a PDM endpoint that plays.  A test
 * sets it before up().
 */
static unsigned nhlt_dmic;

/* The offset of the first endpoint's link type, and the link type of a serial port. */
#define NHLT_EP0_LINK_TYPE	41U
#define NHLT_LINK_SSP		3U

/* The offset of the first endpoint's direction, and the direction of a render one. */
#define NHLT_EP0_DIRECTION	54U
#define NHLT_DIR_RENDER		0U

/* The table the world serves, a copy of nhlt_table that world() adjusts. */
static uint8_t nhlt_work[sizeof(nhlt_table)];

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
	unsigned last_chen;
	unsigned spk_silent;	/* the tweeter amplifiers never report their start or stop */
	unsigned run_rises;	/* how many times the DMA was started */
	uint64_t entry0;	/* the first entry of the list at the last start */
	unsigned lvi;		/* the last valid index at the last start */
	unsigned cbl;		/* the ring length at the last start */
	unsigned stale_reads;	/* reads of the position while the DMA does not run */
	unsigned bad_starts;
	unsigned hs_silent;	/* the headset type detect never reports its end */
	unsigned nak_after_cap_chen;	/* after the recording port's channel enable the codec stops answering */
	unsigned vanish_in_frame;	/* the codec leaves the bus for 300 ms once an amplifier read is half sent */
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

static uint32_t
reg32(
	uint32_t offset)
{
	uint32_t value;

	pthread_mutex_lock(&world_mutex);
	value = mem_get(offset, 4);
	pthread_mutex_unlock(&world_mutex);
	return value;
}

static uint32_t
reg16(
	uint32_t offset)
{
	uint32_t value;

	pthread_mutex_lock(&world_mutex);
	value = mem_get(offset, 2);
	pthread_mutex_unlock(&world_mutex);
	return value;
}

static uint32_t
reg8(
	uint32_t offset)
{
	uint32_t value;

	pthread_mutex_lock(&world_mutex);
	value = mem_get(offset, 1);
	pthread_mutex_unlock(&world_mutex);
	return value;
}

static uint32_t
codec_word(
	uint32_t address)
{
	uint32_t value;

	pthread_mutex_lock(&world_mutex);
	value = sdwmodel_peripheral_get_word(&manager, 0, address);
	pthread_mutex_unlock(&world_mutex);
	return value;
}

static unsigned
command_count(void)
{
	unsigned count;

	pthread_mutex_lock(&world_mutex);
	count = sdwmodel_command_count(&manager);
	pthread_mutex_unlock(&world_mutex);
	return count;
}

/* The codec's reactions to what the driver wrote.  The world mutex is held. */
static void
codec_react(void)
{
	uint32_t word;
	unsigned pll_on;
	unsigned hp;
	unsigned spk;
	unsigned chen;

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

	/* After the channel enable rises, the codec leaves the next command unanswered. */
	chen = 0;
	if (sdwmodel_peripheral_get_byte(&manager, 0, 0x520) != 0U ||
	    sdwmodel_peripheral_get_byte(&manager, 0, 0x530) != 0U)
		chen = 1;
	if (chen != 0U && sim.last_chen == 0U && sim.nak_after_chen != 0U) {
		sim.nak_after_chen--;
		manager.peripheral[0].nak_count = 1;
	}
	sim.last_chen = chen;
	if (sim.nak_after_cap_chen != 0U &&
	    (sdwmodel_peripheral_get_byte(&manager, 0, 0x120) != 0U ||
	     sdwmodel_peripheral_get_byte(&manager, 0, 0x130) != 0U)) {
		sim.nak_after_cap_chen = 0;
		manager.peripheral[0].nak_count = 1;
	}
}

/* The codec leaves the bus between the two phases of an amplifier read.  The world mutex is held. */
static void
vanish_react(void)
{
	if (sim.vanish_in_frame == 0U)
		return;
	if (amp_spi.selected < 0 || amp_spi.frame_len != 6U || (amp_spi.frame[0] & 0x80U) == 0U || amp_spi.frame_read != 0)
		return;
	sim.vanish_in_frame = 0;
	manager.peripheral[0].reset_pending = 1;
	manager.peripheral[0].reset_gone_at_us = fake_clock_us();
	manager.peripheral[0].reset_back_at_us = fake_clock_us() + 300000U;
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
		vanish_react();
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
	} else if (offset >= 0x80U && offset < 0x80U + 0x20U * 6U && ((offset - 0x80U) % 0x20U) == 0 && width == 1) {
		/* A stream reset stops the DMA, unless the test says the DMA is stuck. */
		if ((value & CTL_SRST) != 0U && sim.srst_holds == 0U)
			value &= ~CTL_RUN;
		else if ((old & CTL_RUN) != 0U && (value & CTL_RUN) == 0U && sim.hold_run != 0U)
			value |= CTL_RUN;
		if ((old & CTL_SRST) != 0U && (value & CTL_SRST) == 0U)
			mem_put(0x1084U + 0x20U * ((offset - 0x80U) / 0x20U), 4, 0);
		if ((old & CTL_RUN) == 0U && (value & CTL_RUN) != 0U && offset == STREAM_CTL) {
			mem_put(offset, width, value);
			start_check();
		}
	}
	mem_put(offset, width, value);
	pthread_mutex_unlock(&world_mutex);
	return 0;
}

/* Puts the two speaker amplifiers behind the codec's SPI master. */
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

/* Builds the world: registers, manager, firmware properties, the function. */
static void
world(void)
{
	fake_log_clear();
	fake_pci_reset();
	fake_audio_reset();
	acpimodel_reset();
	acpimodel_load_x9();
	memcpy(nhlt_work, nhlt_table, sizeof(nhlt_work));
	if (nhlt_dmic == 0U)
		nhlt_work[NHLT_EP0_LINK_TYPE] = NHLT_LINK_SSP;
	else if (nhlt_dmic == 2U)
		nhlt_work[NHLT_EP0_DIRECTION] = NHLT_DIR_RENDER;
	acpimodel_add_table("NHLT", nhlt_work, sizeof(nhlt_work));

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

/* Waits until the worker has applied the initial route after reading the jack. */
static int
wait_route_ready(
	unsigned ms)
{
	struct ace_controller *ctl;
	enum ace_out out;
	unsigned waited;

	ctl = controller();
	out = ACE_OUT_NONE;
	for (waited = 0; waited < ms; waited++) {
		mutex_lock(&ctl->ctl_mutex);
		out = ctl->route_out;
		mutex_unlock(&ctl->ctl_mutex);
		if (out != ACE_OUT_NONE)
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
	CHECK(wait_route_ready(5000));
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

/* What the driver holds for the playback stream, read under its mutex. */
struct snapshot {
	enum ace_stream_state state;
	unsigned pll_held;
	unsigned pll_refs;
	unsigned irq_running;
	unsigned irq_frag_done;
	const void *ring;
	unsigned port_state;
	enum ace_ctl_state ctl_state;
};

static void
snap(
	struct snapshot *out)
{
	struct ace_controller *ctl;
	unsigned long flags;

	ctl = controller();
	mutex_lock(&ctl->ctl_mutex);
	out->state = ctl->dir[0].state;
	out->pll_held = ctl->dir[0].pll_held;
	out->pll_refs = ctl->codec_fn.codec.pll_refs;
	out->ring = ctl->dir[0].ring;
	out->ctl_state = ctl->state;
	mutex_unlock(&ctl->ctl_mutex);
	mutex_lock(&ace_test_bus(ctl)->lock);
	out->port_state = ace_test_ports(ctl)->state[0];
	mutex_unlock(&ace_test_bus(ctl)->lock);
	flags = spin_lock_irqsave(&ctl->irq_lock);
	out->irq_running = ctl->irq_running[0];
	out->irq_frag_done = ctl->irq_frag_done[0];
	spin_unlock_irqrestore(&ctl->irq_lock, flags);
}

/* Checks that nothing of a stream's preparation is left in the hardware or the driver. */
static void
check_idle_hw(void)
{
	struct snapshot s;

	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_IDLE);
	CHECK_EQ_U32(s.pll_held, 0);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK_EQ_U32(s.irq_running, 0);
	CHECK(s.ring == NULL);
	CHECK_EQ_U32(s.port_state, PORT_IDLE);
	CHECK_EQ_U32(reg8(STREAM_CTL) & CTL_RUN, 0);
	CHECK_EQ_U32(reg32(ACE_REG_INTCTL) & (1U << PLAY_INDEX), 0);
	CHECK_EQ_U32(reg16(LOSIDV) & (1U << PLAY_TAG), 0);
	CHECK_EQ_U32(reg16(PCMSYCM), 0);
	CHECK_EQ_U32(codec_word(0x14000) & 1U, 0);
}

static void
park(
	enum ace_park_reason why)
{
	struct ace_controller *ctl;

	ctl = controller();
	mutex_lock(&ctl->ctl_mutex);
	ace_audio_park(ctl, why);
	mutex_unlock(&ctl->ctl_mutex);
}

static int
unpark(void)
{
	struct ace_controller *ctl;
	int error;

	ctl = controller();
	mutex_lock(&ctl->ctl_mutex);
	error = ace_audio_unpark(ctl);
	mutex_unlock(&ctl->ctl_mutex);
	return error;
}

/* The hardware completes one fragment: the position moves on and the interrupt comes. */
static void
hw_fragment(void)
{
	pthread_mutex_lock(&world_mutex);
	mem_put(STREAM_DPIB, 4, (mem_get(STREAM_DPIB, 4) + FRAGMENT) % RING_BYTES);
	mem_put(STREAM_STS, 1, mem_get(STREAM_STS, 1) | STS_BCIS);
	A_SET(intsts_value, 1U << PLAY_INDEX);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_INT(fake_pci_irq_fire(&pci), 1);
	A_SET(intsts_value, 0);
}

static unsigned
byte_codec_chen(void)
{
	unsigned value;

	pthread_mutex_lock(&world_mutex);
	value = sdwmodel_peripheral_get_byte(&manager, 0, 0x520) | sdwmodel_peripheral_get_byte(&manager, 0, 0x530);
	pthread_mutex_unlock(&world_mutex);
	return value;
}

static void
nak_off(void)
{
	pthread_mutex_lock(&world_mutex);
	manager.peripheral[0].nak_count = 0;
	pthread_mutex_unlock(&world_mutex);
}

/* ------------------------------------------------------------------ */

/*
 * The ready rule for every state and every pair of markers: detach first,
 * then suspend, then the state.
 */
static void
test_ready_rule(void)
{
	/* In the order of the states: no, the node is up (go), or wait. */
	static const int plain[25] = {
		ACE_READY_FAIL, ACE_READY_FAIL, ACE_READY_FAIL, ACE_READY_FAIL, ACE_READY_FAIL,
		ACE_READY_FAIL, ACE_READY_FAIL, ACE_READY_FAIL, ACE_READY_FAIL, ACE_READY_FAIL,
		ACE_READY_FAIL, ACE_READY_FAIL, ACE_READY_FAIL,
		ACE_READY_NOW, ACE_READY_NOW, ACE_READY_NOW,
		ACE_READY_FAIL,
		ACE_READY_WAIT, ACE_READY_WAIT, ACE_READY_WAIT,
		ACE_READY_FAIL,
		ACE_READY_WAIT,
		ACE_READY_FAIL, ACE_READY_FAIL, ACE_READY_FAIL
	};
	unsigned state;
	unsigned other;

	CHECK_EQ_INT(ACE_STATE_DETACH_FAILED, 24);
	CHECK_EQ_INT(ACE_STATE_PUBLISHED, 13);
	CHECK_EQ_INT(ACE_STATE_SUSPENDED, 21);
	for (state = 0; state < 25U; state++) {
		CHECK_EQ_INT(ace_setup_ready_rule((enum ace_ctl_state)state, 0), plain[state]);
		CHECK_EQ_INT(ace_setup_ready_rule((enum ace_ctl_state)state, ACE_FLAG_SUSPENDING), ACE_READY_WAIT);
		CHECK_EQ_INT(ace_setup_ready_rule((enum ace_ctl_state)state, ACE_FLAG_DETACHING), ACE_READY_FAIL);
		CHECK_EQ_INT(ace_setup_ready_rule((enum ace_ctl_state)state,
						  ACE_FLAG_DETACHING | ACE_FLAG_SUSPENDING), ACE_READY_FAIL);

		/* The other markers do not matter. */
		other = ACE_FLAG_LINK_ON | ACE_FLAG_CTRL_UP | ACE_FLAG_QUIESCENT | ACE_FLAG_POLL_LCTL;
		CHECK_EQ_INT(ace_setup_ready_rule((enum ace_ctl_state)state, other), plain[state]);
		CHECK_EQ_INT(ace_setup_ready_rule((enum ace_ctl_state)state, other | ACE_FLAG_SUSPENDING), ACE_READY_WAIT);
		CHECK_EQ_INT(ace_setup_ready_rule((enum ace_ctl_state)state, other | ACE_FLAG_DETACHING), ACE_READY_FAIL);
	}

	/* A value that is no state cannot serve audio. */
	CHECK_EQ_INT(ace_setup_ready_rule((enum ace_ctl_state)99, 0), ACE_READY_FAIL);

	/* A broken controller that is suspended waits for the resume to try again. */
	CHECK_EQ_INT(ace_setup_ready_rule(ACE_STATE_BROKEN, ACE_FLAG_SUSPENDING), ACE_READY_WAIT);
}

/* ------------------------------------------------------------------ */

/* A controller with no hardware, for the wait: its states and markers are set by the test. */
static struct ace_controller lc;

static void
light_init(void)
{
	memset(&lc, 0, sizeof(lc));
	(void)mutex_init(&lc.ctl_mutex, LOCK_RANK_DEVICE, "ctl_mutex");
	(void)mutex_init(&lc.amp_mutex, LOCK_RANK_DEVICE, "amp_mutex");
	spin_init(&lc.irq_lock, LOCK_RANK_DEVICE, "irq_lock");
	waitq_init(&lc.worker_wq, "ace worker");
	waitq_init(&lc.quiesce_wq, "ace quiesce");
	waitq_init(&lc.ready_wq, "ace ready");
	ACE_WAITQ_BIND(&lc.worker_wq, &lc.irq_lock);
	ACE_WAITQ_BIND(&lc.quiesce_wq, &lc.irq_lock);
	ACE_WAITQ_BIND(&lc.ready_wq, &lc.ctl_mutex);
	lc.state = ACE_STATE_REBUILDING;
}

static void
light_state(
	enum ace_ctl_state state)
{
	mutex_lock(&lc.ctl_mutex);
	ace_setup_set_state(&lc, state);
	mutex_unlock(&lc.ctl_mutex);
}

/* Changes the markers the way suspend and detach do: under the mutex, then wakes the waiters. */
static void
light_flags(
	unsigned set,
	unsigned clear)
{
	mutex_lock(&lc.ctl_mutex);
	ace_pci_flags_update(&lc, set, clear);
	waitq_wake_all(&lc.ready_wq);
	mutex_unlock(&lc.ctl_mutex);
}

struct waiter {
	enum ace_ready_op op;
	unsigned timeout_ms;
	int result;
	unsigned done;
};

static void *
waiter_main(
	void *argument)
{
	struct waiter *waiter;
	int result;

	waiter = argument;
	mutex_lock(&lc.ctl_mutex);
	result = ace_setup_wait_ready(&lc, 0, waiter->op, waiter->timeout_ms);
	mutex_unlock(&lc.ctl_mutex);
	A_SET(waiter->result, result);
	A_SET(waiter->done, 1);
	return NULL;
}

static void
waiter_start(
	pthread_t *thread,
	struct waiter *waiter,
	enum ace_ready_op op)
{
	memset(waiter, 0, sizeof(*waiter));
	waiter->op = op;
	waiter->timeout_ms = 15000;
	CHECK_EQ_INT(pthread_create(thread, NULL, waiter_main, waiter), 0);

	/* Gives it time to reach its sleep. */
	usleep(30000);
}

/* Waits in real time for the waiter to finish. */
static int
waiter_finished(
	struct waiter *waiter,
	unsigned ms)
{
	unsigned waited;

	for (waited = 0; waited < ms; waited++) {
		if (A_GET(waiter->done) != 0)
			return 1;
		usleep(1000);
	}
	return A_GET(waiter->done) != 0;
}

static void
waiter_ends(
	pthread_t thread,
	struct waiter *waiter,
	int want)
{
	CHECK(waiter_finished(waiter, 5000));
	CHECK_EQ_INT(pthread_join(thread, NULL), 0);
	CHECK_EQ_INT(waiter->result, want);
}

static void
test_wait_ready_table(void)
{
	/* With the controller serving, only the stream's state decides, and nothing waits. */
	static const struct {
		enum ace_ready_op op;
		enum ace_stream_state stream;
		int want;
	} rows[8] = {
		{ ACE_READY_PREPARE, ACE_STREAM_IDLE, 0 },
		{ ACE_READY_PREPARE, ACE_STREAM_PREPARED, 0 },
		{ ACE_READY_PREPARE, ACE_STREAM_RUNNING, EBUSY },
		{ ACE_READY_PREPARE, ACE_STREAM_STALLED, EBUSY },
		{ ACE_READY_START, ACE_STREAM_IDLE, EIO },
		{ ACE_READY_START, ACE_STREAM_PREPARED, 0 },
		{ ACE_READY_START, ACE_STREAM_RUNNING, EBUSY },
		{ ACE_READY_START, ACE_STREAM_STALLED, EBUSY }
	};
	static const enum ace_ctl_state serving[3] = { ACE_STATE_PUBLISHED, ACE_STATE_AMPS, ACE_STATE_READY };
	unsigned row;
	unsigned which;
	uint64_t before;
	int result;

	light_init();
	for (which = 0; which < 3U; which++) {
		light_state(serving[which]);
		for (row = 0; row < 8U; row++) {
			mutex_lock(&lc.ctl_mutex);
			lc.dir[0].state = rows[row].stream;
			before = fake_clock_us();
			result = ace_setup_wait_ready(&lc, 0, rows[row].op, 15000);
			mutex_unlock(&lc.ctl_mutex);
			CHECK_EQ_INT(result, rows[row].want);
			CHECK(fake_clock_us() - before < 1000);
		}
	}

	/* A state that cannot serve fails at once, with no wait. */
	light_state(ACE_STATE_BROKEN);
	mutex_lock(&lc.ctl_mutex);
	lc.dir[0].state = ACE_STREAM_PREPARED;
	before = fake_clock_us();
	CHECK_EQ_INT(ace_setup_wait_ready(&lc, 0, ACE_READY_PREPARE, 15000), EIO);
	CHECK(fake_clock_us() - before < 1000);
	mutex_unlock(&lc.ctl_mutex);
}

/* A change into a state that will not serve ends the wait at once, long before the deadline. */
static void
test_wait_ready_fail_wake(void)
{
	static const enum ace_ctl_state failing[3] = { ACE_STATE_BROKEN, ACE_STATE_SETUP_FAILED, ACE_STATE_STOPPING };
	pthread_t thread;
	struct waiter waiter;
	unsigned which;
	uint64_t before;

	for (which = 0; which < 4U; which++) {
		light_init();
		light_state(ACE_STATE_RESTARTING);
		before = fake_clock_us();
		waiter_start(&thread, &waiter, ACE_READY_PREPARE);
		CHECK_EQ_INT(A_GET(waiter.done), 0);
		if (which < 3U)
			light_state(failing[which]);
		else
			light_flags(ACE_FLAG_DETACHING, 0);
		waiter_ends(thread, &waiter, EIO);
		CHECK(fake_clock_us() - before < 2000000U);
	}

	/* A change into a serving state lets the same wait through. */
	light_init();
	light_state(ACE_STATE_REBUILDING);
	waiter_start(&thread, &waiter, ACE_READY_PREPARE);
	light_state(ACE_STATE_PUBLISHED);
	waiter_ends(thread, &waiter, 0);
}

static void
test_wait_ready_deadline(void)
{
	pthread_t thread;
	struct waiter waiter;

	/* A wait that sees no change ends at the deadline. */
	light_init();
	light_state(ACE_STATE_REBUILDING);
	waiter_start(&thread, &waiter, ACE_READY_PREPARE);
	fake_clock_advance_us(14000000U);
	usleep(30000);
	CHECK_EQ_INT(A_GET(waiter.done), 0);
	fake_clock_advance_us(2000000U);
	waiter_ends(thread, &waiter, ETIMEDOUT);

	/* Every change of the state gives a new full deadline: 4 seconds then 12 do not time out. */
	light_init();
	light_state(ACE_STATE_RESTARTING);
	waiter_start(&thread, &waiter, ACE_READY_PREPARE);
	fake_clock_advance_us(4000000U);
	usleep(30000);
	light_state(ACE_STATE_REBUILDING);
	usleep(30000);
	fake_clock_advance_us(12000000U);
	usleep(30000);
	CHECK_EQ_INT(A_GET(waiter.done), 0);
	light_state(ACE_STATE_PUBLISHED);
	waiter_ends(thread, &waiter, 0);

	/* The deadline counts from the last change: 14 seconds, a change, then 14 more. */
	light_init();
	light_state(ACE_STATE_REBUILDING);
	waiter_start(&thread, &waiter, ACE_READY_PREPARE);
	fake_clock_advance_us(14000000U);
	usleep(30000);
	light_state(ACE_STATE_RECOVERING);
	usleep(30000);
	fake_clock_advance_us(14000000U);
	usleep(30000);
	CHECK_EQ_INT(A_GET(waiter.done), 0);
	fake_clock_advance_us(2000000U);
	waiter_ends(thread, &waiter, ETIMEDOUT);
}

/* The time spent suspended is not counted, however long. */
static void
test_wait_ready_suspending(void)
{
	pthread_t thread;
	struct waiter waiter;

	light_init();
	light_state(ACE_STATE_PUBLISHED);
	light_flags(ACE_FLAG_SUSPENDING, 0);
	light_state(ACE_STATE_SUSPENDED);
	waiter_start(&thread, &waiter, ACE_READY_PREPARE);
	fake_clock_advance_us(20000000U);
	usleep(30000);
	CHECK_EQ_INT(A_GET(waiter.done), 0);
	fake_clock_advance_us(20000000U);
	usleep(30000);
	CHECK_EQ_INT(A_GET(waiter.done), 0);

	/* The resume ends the marker; the state still has to come back within a deadline. */
	light_flags(0, ACE_FLAG_SUSPENDING);
	usleep(30000);
	fake_clock_advance_us(14000000U);
	usleep(30000);
	CHECK_EQ_INT(A_GET(waiter.done), 0);
	light_state(ACE_STATE_PUBLISHED);
	waiter_ends(thread, &waiter, 0);
}

/* ------------------------------------------------------------------ */

static void
test_lifecycle(void)
{
	struct ace_controller *ctl;
	struct audio_volume volume;
	struct audio_volume got;
	struct snapshot s;
	unsigned count;
	unsigned stale;

	up();
	ctl = controller();

	/* The set-up published the node, took the stream and left the default volume. */
	CHECK_EQ_INT(fake_audio_registered(), 1);
	CHECK_EQ_U32(fake_audio_register_count(), 1);
	CHECK(ctl->dir[0].hda != NULL);
	CHECK_EQ_U32(ctl->dir[0].hda->index, PLAY_INDEX);
	CHECK_EQ_U32(ctl->dir[0].hda->tag, PLAY_TAG);
	CHECK_EQ_U32(ctl->irq_index[0], PLAY_INDEX);
	CHECK_EQ_U32(ctl->volume[0].left, 100);
	CHECK_EQ_U32(ctl->volume[0].right, 100);
	CHECK_EQ_U32(ctl->volume[0].muted, 0);
	check_idle_hw();

	/* Open: prepare then start. */
	CHECK_EQ_INT(fake_audio_open(0), 0);
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_RUNNING);
	CHECK_EQ_U32(s.pll_held, 1);
	CHECK_EQ_U32(s.pll_refs, 1);
	CHECK_EQ_U32(s.irq_running, 1);
	CHECK_EQ_U32(s.port_state, PORT_ENABLED);
	CHECK_EQ_U32(reg8(STREAM_CTL) & CTL_RUN, CTL_RUN);
	CHECK_EQ_U32(reg32(ACE_REG_INTCTL) & (1U << PLAY_INDEX), 1U << PLAY_INDEX);
	CHECK_EQ_U32(reg16(LOSIDV) & (1U << PLAY_TAG), 1U << PLAY_TAG);
	CHECK_EQ_U32(reg16(PCMSYCM), 0x0110);
	CHECK_EQ_U32(reg32(STREAM_CBL), RING_BYTES);
	CHECK_EQ_U32(sim.cbl, RING_BYTES);
	CHECK_EQ_U32(sim.lvi, FRAGMENTS - 1U);
	CHECK_EQ_U32(sim.run_rises, 1);
	CHECK(sim.entry0 == fake_audio_ring_bus(0));
	CHECK_EQ_U32(byte_codec_chen(), 3);
	CHECK_EQ_U32(codec_word(0x14000) & 1U, 1);
	CHECK_EQ_U32(ctl->codec_fn.codec.muted, 0);

	/* Fragments complete: the handler counts them for the framework and the position follows. */
	CHECK_EQ_U32(ace_stream_position(ctl->dir[0].hda), 0);
	for (count = 1; count <= 10U; count++) {
		hw_fragment();
		CHECK_EQ_U32(fake_audio_interrupts(0), count);
		CHECK_EQ_U32(reg8(STREAM_STS) & STS_BCIS, 0);
		fake_audio_check_position(0);
		CHECK_EQ_U32(ace_stream_position(ctl->dir[0].hda), (count * FRAGMENT) % RING_BYTES);
	}
	snap(&s);
	CHECK_EQ_U32(s.irq_frag_done, 10U % FRAGMENTS);

	/* The volume reaches the codec and is kept: 50 percent is 15 dB down, step -30, 0x1E2. */
	volume.left = 50;
	volume.right = 50;
	volume.muted = 0;
	volume.reserved = 0;
	CHECK_EQ_INT(fake_audio_volume_set(&volume), 0);
	CHECK_EQ_INT(fake_audio_volume_get(&got), 0);
	CHECK_EQ_U32(got.left, 50);
	CHECK_EQ_U32(got.right, 50);
	CHECK_EQ_U32(got.muted, 0);
	CHECK_EQ_U32(ctl->codec_fn.codec.volume_left, 0x1E2);
	CHECK_EQ_U32(ctl->codec_fn.codec.volume_right, 0x1E2);

	/* A value out of range is refused and changes nothing. */
	volume.muted = 2;
	CHECK_EQ_INT(fake_audio_volume_set(&volume), EINVAL);
	CHECK_EQ_INT(fake_audio_volume_get(&got), 0);
	CHECK_EQ_U32(got.muted, 0);
	CHECK_EQ_U32(got.left, 50);

	/* Stop through close: everything the prepare and the start did is undone. */
	stale = sim.stale_reads;
	fake_audio_close(0);
	check_idle_hw();
	CHECK_EQ_U32(ace_stream_position(ctl->dir[0].hda), 0);
	CHECK_EQ_U32(sim.stale_reads, stale);
	CHECK_EQ_U32(ctl->codec_fn.codec.muted, 1);
	CHECK_EQ_U32(byte_codec_chen(), 0);

	/* Opened again, it starts from the beginning of the ring. */
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK_EQ_U32(sim.run_rises, 2);
	CHECK(sim.entry0 == fake_audio_ring_bus(0));
	fake_audio_close(0);
	check_idle_hw();

	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	down();
}

/* A prepare that is called again, as the framework does before every start, takes nothing more. */
static void
test_prepare_reentrant(void)
{
	struct snapshot s;

	up();
	CHECK_EQ_INT(fake_audio_prepare(0), 0);
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_PREPARED);
	CHECK_EQ_U32(s.pll_held, 1);
	CHECK_EQ_U32(s.pll_refs, 1);
	CHECK_EQ_U32(s.port_state, PORT_PREPARED);
	CHECK_EQ_INT(fake_audio_reprepare(0), 0);
	CHECK_EQ_INT(fake_audio_reprepare(0), 0);
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_PREPARED);
	CHECK_EQ_U32(s.pll_held, 1);
	CHECK_EQ_U32(s.pll_refs, 1);
	CHECK_EQ_U32(s.port_state, PORT_PREPARED);
	CHECK_EQ_U32(sim.run_rises, 0);
	CHECK_EQ_INT(fake_audio_start(0), 0);
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_RUNNING);
	CHECK_EQ_U32(s.pll_refs, 1);

	/* A prepare of a stream that runs is refused and changes nothing. */
	CHECK_EQ_INT(fake_audio_reprepare(0), EBUSY);
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_RUNNING);
	CHECK_EQ_U32(s.pll_refs, 1);
	fake_audio_close(0);
	check_idle_hw();
	down();
}

/* A prepare that fails in its last step undoes every step before it. */
static void
test_prepare_failure(void)
{
	up();

	/* The clock never reports ready. */
	sim.pll_silent = 1;
	CHECK(fake_audio_prepare(0) != 0);
	check_idle_hw();
	sim.pll_silent = 0;

	/* The codec answers nothing at all: the first data port step fails. */
	pthread_mutex_lock(&world_mutex);
	manager.peripheral[0].nak_count = 1000;
	pthread_mutex_unlock(&world_mutex);
	CHECK(fake_audio_prepare(0) != 0);
	nak_off();
	check_idle_hw();

	/* After both failures the stream opens and runs. */
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK_EQ_U32(byte_codec_chen(), 3);
	fake_audio_close(0);
	check_idle_hw();
	down();
}

/* A start that fails puts back the start and the prepare, twice in a row. */
static void
test_start_failure(void)
{
	unsigned round;

	up();
	for (round = 0; round < 2U; round++) {
		CHECK_EQ_INT(fake_audio_prepare(0), 0);
		sim.nak_after_chen = 1;
		CHECK(fake_audio_start(0) != 0);
		nak_off();
		sim.nak_after_chen = 0;
		check_idle_hw();
		CHECK_EQ_U32(sim.run_rises, round + 1U);
	}

	/* Then a start goes through. */
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK_EQ_U32(sim.run_rises, 3);
	CHECK_EQ_U32(byte_codec_chen(), 3);
	fake_audio_close(0);
	check_idle_hw();
	down();
}

/* A prepared stream put aside by a park is void: its start fails without touching the hardware. */
static void
test_voided_start(void)
{
	static const enum ace_park_reason reasons[3] = { ACE_PARK_SUSPEND, ACE_PARK_LOST, ACE_PARK_BUS_RESET };
	static const char *const names[3] = { "suspend", "lost", "bus reset" };
	char line[64];
	unsigned which;
	unsigned before;
	unsigned commands;
	unsigned run_rises;

	up();
	for (which = 0; which < 3U; which++) {
		CHECK_EQ_INT(fake_audio_prepare(0), 0);
		park(reasons[which]);
		snprintf(line, sizeof(line), "ace: stream %u voided by %s\n", PLAY_INDEX, names[which]);
		CHECK_EQ_INT(fake_log_count(line), 1);
		check_idle_hw();
		before = A_GET(accesses);
		commands = command_count();
		run_rises = sim.run_rises;
		CHECK_EQ_INT(fake_audio_start(0), EIO);
		CHECK_EQ_U32(A_GET(accesses), before);
		CHECK_EQ_U32(command_count(), commands);
		CHECK_EQ_U32(sim.run_rises, run_rises);
		check_idle_hw();
	}
	down();
}

static int start_result;
static unsigned start_done;

static void *
start_main(
	void *argument)
{
	(void)argument;
	A_SET(start_result, fake_audio_start(0));
	A_SET(start_done, 1);
	return NULL;
}

/* A start that waited and was told no leaves the stream idle with no clock and no ring. */
static void
test_start_after_wait_error(void)
{
	struct ace_controller *ctl;
	struct snapshot s;
	pthread_t thread;
	unsigned waited;

	up();
	ctl = controller();

	/* A broken controller: the wait ends in EIO. */
	CHECK_EQ_INT(fake_audio_prepare(0), 0);
	mutex_lock(&ctl->ctl_mutex);
	ace_setup_set_state(ctl, ACE_STATE_BROKEN);
	mutex_unlock(&ctl->ctl_mutex);
	CHECK_EQ_INT(fake_audio_start(0), EIO);
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_IDLE);
	CHECK_EQ_U32(s.pll_held, 0);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK(s.ring == NULL);
	CHECK_EQ_U32(s.port_state, PORT_IDLE);
	mutex_lock(&ctl->ctl_mutex);
	ace_setup_set_state(ctl, ACE_STATE_PUBLISHED);
	mutex_unlock(&ctl->ctl_mutex);
	check_idle_hw();

	/* A detach that begins during the wait gives EIO as well. */
	CHECK_EQ_INT(fake_audio_prepare(0), 0);
	mutex_lock(&ctl->ctl_mutex);
	ace_pci_flags_update(ctl, ACE_FLAG_DETACHING, 0);
	mutex_unlock(&ctl->ctl_mutex);
	CHECK_EQ_INT(fake_audio_start(0), EIO);
	mutex_lock(&ctl->ctl_mutex);
	ace_pci_flags_update(ctl, 0, ACE_FLAG_DETACHING);
	mutex_unlock(&ctl->ctl_mutex);
	check_idle_hw();

	/* A state that does not change within the deadline gives ETIMEDOUT. */
	CHECK_EQ_INT(fake_audio_prepare(0), 0);
	mutex_lock(&ctl->ctl_mutex);
	ace_setup_set_state(ctl, ACE_STATE_SUSPENDED);
	mutex_unlock(&ctl->ctl_mutex);
	start_result = -1;
	A_SET(start_done, 0);
	CHECK_EQ_INT(pthread_create(&thread, NULL, start_main, NULL), 0);
	usleep(30000);
	fake_clock_advance_us(16000000U);
	for (waited = 0; waited < 5000U && A_GET(start_done) == 0; waited++)
		usleep(1000);
	CHECK_EQ_INT(A_GET(start_done), 1);
	CHECK_EQ_INT(pthread_join(thread, NULL), 0);
	CHECK_EQ_INT(start_result, ETIMEDOUT);
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_IDLE);
	CHECK_EQ_U32(s.pll_held, 0);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK(s.ring == NULL);
	mutex_lock(&ctl->ctl_mutex);
	ace_setup_set_state(ctl, ACE_STATE_PUBLISHED);
	mutex_unlock(&ctl->ctl_mutex);
	check_idle_hw();
	down();
}

static int prepare_result;
static unsigned prepare_done;
static unsigned prepare_again;

static void *
prepare_main(
	void *argument)
{
	int result;

	(void)argument;
	if (prepare_again != 0U)
		result = fake_audio_reprepare(0);
	else
		result = fake_audio_prepare(0);
	A_SET(prepare_result, result);
	A_SET(prepare_done, 1);
	return NULL;
}

static void
set_ctl_state(
	enum ace_ctl_state state)
{
	struct ace_controller *ctl;

	ctl = controller();
	mutex_lock(&ctl->ctl_mutex);
	ace_setup_set_state(ctl, state);
	mutex_unlock(&ctl->ctl_mutex);
}

/* A prepare that arrives while the controller is not serving waits, and goes on or fails with the state. */
static void
test_prepare_waits(void)
{
	pthread_t thread;
	struct snapshot s;
	unsigned waited;

	up();

	/* The controller serves again: the prepare waited and succeeds. */
	set_ctl_state(ACE_STATE_SUSPENDED);
	A_SET(prepare_done, 0);
	prepare_again = 0;
	CHECK_EQ_INT(pthread_create(&thread, NULL, prepare_main, NULL), 0);
	usleep(50000);
	CHECK_EQ_INT(A_GET(prepare_done), 0);
	set_ctl_state(ACE_STATE_PUBLISHED);
	for (waited = 0; waited < 5000U && A_GET(prepare_done) == 0; waited++)
		usleep(1000);
	CHECK_EQ_INT(pthread_join(thread, NULL), 0);
	CHECK_EQ_INT(prepare_result, 0);
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_PREPARED);
	CHECK_EQ_U32(s.pll_refs, 1);
	CHECK_EQ_INT(fake_log_count("ace: wait ready "), 1);

	/* The start goes on in the state that serves. */
	CHECK_EQ_INT(fake_audio_start(0), 0);
	fake_audio_close(0);
	check_idle_hw();

	/* A prepare that waits and then finds the controller broken fails, and leaves nothing prepared. */
	CHECK_EQ_INT(fake_audio_prepare(0), 0);
	set_ctl_state(ACE_STATE_SUSPENDED);
	A_SET(prepare_done, 0);
	prepare_again = 1;
	CHECK_EQ_INT(pthread_create(&thread, NULL, prepare_main, NULL), 0);
	usleep(50000);
	CHECK_EQ_INT(A_GET(prepare_done), 0);
	set_ctl_state(ACE_STATE_BROKEN);
	for (waited = 0; waited < 5000U && A_GET(prepare_done) == 0; waited++)
		usleep(1000);
	CHECK_EQ_INT(pthread_join(thread, NULL), 0);
	CHECK_EQ_INT(prepare_result, EIO);
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_IDLE);
	CHECK_EQ_U32(s.pll_held, 0);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK(s.ring == NULL);
	CHECK_EQ_U32(s.port_state, PORT_IDLE);
	fake_audio_close(0);
	set_ctl_state(ACE_STATE_PUBLISHED);
	check_idle_hw();
	down();
}

/* A stalled stream's stop touches no hardware and forgets its ring. */
static void
test_stalled_stop(void)
{
	struct ace_controller *ctl;
	struct snapshot s;
	unsigned before;
	unsigned commands;
	unsigned stale;

	up();
	ctl = controller();
	CHECK_EQ_INT(fake_audio_open(0), 0);
	hw_fragment();
	hw_fragment();
	hw_fragment();

	stale = sim.stale_reads;
	park(ACE_PARK_SUSPEND);
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_STALLED);
	CHECK_EQ_U32(s.pll_held, 0);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK_EQ_U32(s.irq_running, 0);
	CHECK_EQ_U32(s.port_state, PORT_IDLE);
	CHECK_EQ_U32(s.irq_frag_done, 3);
	CHECK(s.ring != NULL);
	CHECK_EQ_U32(reg8(STREAM_CTL) & CTL_RUN, 0);
	CHECK_EQ_U32(reg32(ACE_REG_INTCTL) & (1U << PLAY_INDEX), 0);
	CHECK_EQ_U32(reg16(LOSIDV) & (1U << PLAY_TAG), 0);
	CHECK_EQ_U32(reg16(PCMSYCM), 0);
	CHECK_EQ_U32(codec_word(0x14000) & 1U, 0);

	/* The position of a parked stream is the frozen one and does not read the hardware. */
	CHECK_EQ_U32(ace_stream_position(ctl->dir[0].hda), 3U * FRAGMENT);
	fake_audio_check_position(0);
	CHECK_EQ_U32(sim.stale_reads, stale);

	/* An interrupt of a stream that does not run is not counted. */
	pthread_mutex_lock(&world_mutex);
	mem_put(STREAM_STS, 1, STS_BCIS);
	A_SET(intsts_value, 1U << PLAY_INDEX);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_INT(fake_pci_irq_fire(&pci), 1);
	A_SET(intsts_value, 0);
	CHECK_EQ_U32(fake_audio_interrupts(0), 3);
	snap(&s);
	CHECK_EQ_U32(s.irq_frag_done, 3);

	/* The data ports, as the mirror says idle, are not touched by calls that have nothing to do. */
	commands = command_count();
	CHECK_EQ_INT(sdw_port_enable(ace_test_ports(ctl), 0), EIO);
	CHECK_EQ_INT(sdw_port_disable(ace_test_ports(ctl), 0), 0);
	CHECK_EQ_INT(sdw_port_deprepare(ace_test_ports(ctl), 0), 0);
	CHECK_EQ_U32(command_count(), commands);
	snap(&s);
	CHECK_EQ_U32(s.port_state, PORT_IDLE);

	/* Stop: no register, no command; the ring is forgotten and the position is frozen at 0. */
	before = A_GET(accesses);
	commands = command_count();
	fake_audio_close(0);
	CHECK_EQ_U32(A_GET(accesses), before);
	CHECK_EQ_U32(command_count(), commands);
	check_idle_hw();
	CHECK_EQ_U32(ace_stream_position(ctl->dir[0].hda), 0);
	CHECK_EQ_U32(sim.stale_reads, stale);
	down();
}

/*
 * A stream put aside after N fragments restarts from fragment N modulo the
 * ring: the list's first entry, the position and the framework's count agree.
 */
static void
test_restart_rotation(void)
{
	struct ace_controller *ctl;
	struct snapshot s;
	unsigned count;
	unsigned runs;
	unsigned stale;

	up();
	ctl = controller();
	for (count = 1; count <= 13U; count++) {
		unsigned index;

		CHECK_EQ_INT(fake_audio_open(0), 0);
		for (index = 0; index < count; index++)
			hw_fragment();
		CHECK_EQ_U32(fake_audio_interrupts(0), count);

		stale = sim.stale_reads;
		park(ACE_PARK_SUSPEND);
		snap(&s);
		CHECK_EQ_INT(s.state, ACE_STREAM_STALLED);
		CHECK_EQ_U32(s.irq_frag_done, count % FRAGMENTS);
		fake_audio_check_position(0);
		CHECK_EQ_U32(sim.stale_reads, stale);

		/* The worker is rebuilding while the stream restarts: the restart does not wait for it. */
		runs = sim.run_rises;
		mutex_lock(&ctl->ctl_mutex);
		ace_setup_set_state(ctl, ACE_STATE_REBUILDING);
		CHECK_EQ_INT(ace_audio_unpark(ctl), 0);
		ace_setup_set_state(ctl, ACE_STATE_PUBLISHED);
		mutex_unlock(&ctl->ctl_mutex);
		snap(&s);
		CHECK_EQ_INT(s.state, ACE_STREAM_RUNNING);
		CHECK_EQ_U32(s.pll_held, 1);
		CHECK_EQ_U32(s.pll_refs, 1);
		CHECK_EQ_U32(s.irq_running, 1);
		CHECK_EQ_U32(sim.run_rises, runs + 1U);
		CHECK(sim.entry0 == fake_audio_ring_bus(0) + (uint64_t)(count % FRAGMENTS) * FRAGMENT);
		fake_audio_check_position(0);

		/* The next fragment moves both on together. */
		hw_fragment();
		CHECK_EQ_U32(fake_audio_interrupts(0), count + 1U);
		fake_audio_check_position(0);

		fake_audio_close(0);
		check_idle_hw();
		CHECK_EQ_INT(fake_log_count("ace: wait ready"), 0);
	}
	down();
}

/* An unpark that fails leaves the stream stalled with nothing held, and works the next time. */
static void
test_unpark_failure(void)
{
	struct snapshot s;
	unsigned count;

	up();
	CHECK_EQ_INT(fake_audio_open(0), 0);
	for (count = 0; count < 3U; count++)
		hw_fragment();
	park(ACE_PARK_BUS_RESET);

	/* The data ports fail to enable after the DMA started. */
	sim.nak_after_chen = 1;
	CHECK(unpark() != 0);
	nak_off();
	sim.nak_after_chen = 0;
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_STALLED);
	CHECK_EQ_U32(s.pll_held, 0);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK_EQ_U32(s.irq_running, 0);
	CHECK_EQ_U32(s.port_state, PORT_IDLE);
	CHECK_EQ_U32(s.irq_frag_done, 3);
	CHECK(s.ring != NULL);
	CHECK_EQ_U32(reg8(STREAM_CTL) & CTL_RUN, 0);
	CHECK_EQ_U32(reg32(ACE_REG_INTCTL) & (1U << PLAY_INDEX), 0);
	CHECK_EQ_U32(reg16(LOSIDV) & (1U << PLAY_TAG), 0);
	CHECK_EQ_U32(reg16(PCMSYCM), 0);

	/* The failure at the clock, the first step, leaves the same. */
	sim.pll_silent = 1;
	CHECK(unpark() != 0);
	sim.pll_silent = 0;
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_STALLED);
	CHECK_EQ_U32(s.pll_held, 0);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK_EQ_U32(s.irq_frag_done, 3);

	/* And then it restarts from where it was. */
	CHECK_EQ_INT(unpark(), 0);
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_RUNNING);
	CHECK(sim.entry0 == fake_audio_ring_bus(0) + 3U * FRAGMENT);
	fake_audio_check_position(0);
	fake_audio_close(0);
	check_idle_hw();
	down();
}

/* The volume is kept while the hardware cannot take it, and the hardware is not touched. */
static void
test_volume_unusable(void)
{
	static const enum ace_ctl_state states[4] = {
		ACE_STATE_REBUILDING, ACE_STATE_RECOVERING, ACE_STATE_RESTARTING, ACE_STATE_SUSPENDED
	};
	struct ace_controller *ctl;
	struct audio_volume volume;
	struct audio_volume got;
	unsigned which;
	unsigned before;
	unsigned commands;

	up();
	ctl = controller();

	/*
	 * Ends the worker before the states are made up, so it neither wakes
	 * to requeue a job nor writes the codec; the detach collects it.
	 */
	ace_setup_request(ctl, ACE_REQ_STOP);
	CHECK_EQ_INT(kern_thread_wait_exit_until(ctl->worker, clock_ticks() + kern_ms_to_ticks(5000U)), 0);
	for (which = 0; which < 5U; which++) {
		mutex_lock(&ctl->ctl_mutex);
		if (which < 4U)
			ace_setup_set_state(ctl, states[which]);
		else
			ace_setup_set_state(ctl, ACE_STATE_BROKEN);
		mutex_unlock(&ctl->ctl_mutex);
		volume.left = 10U + which;
		volume.right = 20U + which;
		volume.muted = which & 1U;
		volume.reserved = 0;
		before = A_GET(accesses);
		commands = command_count();
		CHECK_EQ_INT(fake_audio_volume_set(&volume), 0);
		CHECK_EQ_INT(fake_audio_volume_get(&got), 0);
		CHECK_EQ_U32(A_GET(accesses), before);
		CHECK_EQ_U32(command_count(), commands);
		CHECK_EQ_U32(got.left, 10U + which);
		CHECK_EQ_U32(got.right, 20U + which);
		CHECK_EQ_U32(got.muted, which & 1U);
	}

	/* Suspend under way: the same. */
	mutex_lock(&ctl->ctl_mutex);
	ace_setup_set_state(ctl, ACE_STATE_PUBLISHED);
	ace_pci_flags_update(ctl, ACE_FLAG_SUSPENDING, 0);
	mutex_unlock(&ctl->ctl_mutex);
	before = A_GET(accesses);
	CHECK_EQ_INT(fake_audio_volume_set(&volume), 0);
	CHECK_EQ_U32(A_GET(accesses), before);
	mutex_lock(&ctl->ctl_mutex);
	ace_pci_flags_update(ctl, 0, ACE_FLAG_SUSPENDING);
	mutex_unlock(&ctl->ctl_mutex);

	/* Serving again: the value reaches the codec: 25 percent is 30 dB down, step -60, 0x1C4. */
	volume.left = 25;
	volume.right = 25;
	volume.muted = 0;
	CHECK_EQ_INT(fake_audio_volume_set(&volume), 0);
	CHECK_EQ_U32(ctl->codec_fn.codec.volume_left, 0x1C4);
	CHECK_EQ_U32(ctl->codec_fn.codec.volume_right, 0x1C4);
	down();
}

/* The node is published once, not after a detach has begun, and withdrawn once. */
static void
test_publish_withdraw(void)
{
	struct ace_controller *ctl;
	unsigned count;

	up();
	ctl = controller();
	count = fake_audio_register_count();
	CHECK_EQ_U32(count, 1);

	mutex_lock(&ctl->ctl_mutex);

	/* A node that exists is not registered again. */
	CHECK_EQ_INT(ace_audio_publish(ctl), 0);
	CHECK_EQ_U32(fake_audio_register_count(), count);

	/* A withdraw that is refused leaves the node and the handler's copy. */
	fake_audio_busy_unregisters(1);
	CHECK_EQ_INT(ace_audio_withdraw(ctl), EBUSY);
	CHECK_EQ_U32(ctl->published, 1);
	CHECK(ctl->audio != NULL);
	CHECK(ctl->irq_audio == ctl->audio);
	CHECK_EQ_INT(fake_audio_registered(), 1);

	/* The next withdraw goes through once; a third finds nothing to do. */
	CHECK_EQ_INT(ace_audio_withdraw(ctl), 0);
	CHECK_EQ_U32(ctl->published, 0);
	CHECK(ctl->audio == NULL);
	CHECK(ctl->irq_audio == NULL);
	CHECK_EQ_INT(fake_audio_registered(), 0);
	CHECK_EQ_INT(ace_audio_withdraw(ctl), 0);

	/* After a detach has begun no node is created. */
	ace_pci_flags_update(ctl, ACE_FLAG_DETACHING, 0);
	CHECK_EQ_INT(ace_audio_publish(ctl), ECANCELED);
	CHECK_EQ_U32(ctl->published, 0);
	CHECK_EQ_INT(fake_audio_registered(), 0);
	ace_pci_flags_update(ctl, 0, ACE_FLAG_DETACHING);

	/* Before it, the node is created again. */
	CHECK_EQ_INT(ace_audio_publish(ctl), 0);
	CHECK_EQ_U32(ctl->published, 1);
	CHECK(ctl->irq_audio == ctl->audio);
	CHECK_EQ_U32(fake_audio_register_count(), count + 1U);
	mutex_unlock(&ctl->ctl_mutex);

	/* A detach while the node is open is refused, restores the markers, and succeeds when it is closed. */
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), EBUSY);
	CHECK_EQ_INT(fake_log_count("ace: detach busy: unregister\n"), 1);
	CHECK_EQ_U32(ace_pci_flags(ctl) & ACE_FLAG_DETACHING, 0);
	CHECK_EQ_INT(state_now(), ACE_STATE_READY);
	CHECK(ctl->irq_audio != NULL);
	hw_fragment();
	CHECK_EQ_U32(fake_audio_interrupts(0), 1);
	fake_audio_close(0);
	down();
}

/* A DMA that does not stop is stopped by the stream's own reset when that works. */
static void
test_stop_by_reset(void)
{
	struct snapshot s;

	up();
	CHECK_EQ_INT(fake_audio_open(0), 0);
	sim.hold_run = 1;
	fake_audio_close(0);
	sim.hold_run = 0;
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_IDLE);
	CHECK_EQ_INT(s.ctl_state, ACE_STATE_READY);
	CHECK_EQ_U32(reg8(STREAM_CTL) & CTL_RUN, 0);
	CHECK_EQ_INT(fake_log_count("stuck"), 0);
	check_idle_hw();
	down();
}

/* A DMA that cannot be stopped at all holds the controller in reset and breaks it. */
static void
test_stuck(void)
{
	struct ace_controller *ctl;
	struct snapshot s;

	up();
	ctl = controller();
	CHECK_EQ_INT(fake_audio_open(0), 0);
	sim.hold_run = 1;
	sim.srst_holds = 1;
	fake_audio_close(0);
	sim.hold_run = 0;
	sim.srst_holds = 0;

	CHECK_EQ_INT(fake_log_count("ace: stream 2 stuck, controller held in reset\n"), 1);
	snap(&s);
	CHECK_EQ_INT(s.ctl_state, ACE_STATE_BROKEN);
	CHECK_EQ_INT(s.state, ACE_STREAM_IDLE);
	CHECK_EQ_U32(s.pll_held, 0);
	CHECK_EQ_U32(s.irq_running, 0);
	CHECK_EQ_U32(ace_pci_flags(ctl) & (ACE_FLAG_LINK_ON | ACE_FLAG_CTRL_UP), 0);
	CHECK_EQ_U32(reg32(ACE_REG_GCTL) & ACE_GCTL_CRST, 0);
	CHECK_EQ_U32(reg8(STREAM_CTL) & CTL_RUN, 0);

	/* A prepare on the broken controller fails at once. */
	CHECK_EQ_INT(fake_audio_prepare(0), EIO);

	/* The controller still detaches. */
	down();
}

/* The shutdown hook quiets a running stream and the link, and a detach after it still works. */
static void
test_shutdown(void)
{
	struct ace_controller *ctl;
	const struct drv_pci_driver *driver;

	up();
	ctl = controller();
	CHECK_EQ_INT(fake_audio_open(0), 0);
	hw_fragment();

	driver = fake_pci_driver();
	CHECK(driver != NULL);
	CHECK(driver->shutdown != NULL);
	driver->shutdown(&pci);

	/* The stream's DMA is down and the stream is put aside to wait for a restart that will not come. */
	CHECK_EQ_U32(reg8(STREAM_CTL) & CTL_RUN, 0);
	CHECK_EQ_U32(reg32(ACE_REG_INTCTL) & (1U << PLAY_INDEX), 0);
	CHECK_EQ_U32(reg32(ACE_REG_INTCTL) & (ACE_INT_GIE | ACE_INT_CIE), 0);
	CHECK_EQ_U32(codec_word(0x14000) & 1U, 0);
	CHECK_EQ_U32(ctl->codec_fn.codec.muted, 1);
	CHECK_EQ_U32(ace_pci_flags(ctl) & ACE_FLAG_LINK_ON, 0);
	CHECK_EQ_U32(reg32(LCTL) & (LCTL_INTEN | SPA), 0);
	CHECK_EQ_U32(byte_codec_chen(), 0);

	/* The framework closes the stream: nothing is left to touch. */
	fake_audio_close(0);
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	down();
}

int
main(void)
{
	main_thread = pthread_self();
	fake_kern_reset();
	test_ready_rule();
	test_wait_ready_table();
	test_wait_ready_fail_wake();
	test_wait_ready_deadline();
	test_wait_ready_suspending();
	test_lifecycle();
	test_prepare_reentrant();
	test_prepare_failure();
	test_start_failure();
	test_voided_start();
	test_start_after_wait_error();
	test_prepare_waits();
	test_stalled_stop();
	test_restart_rotation();
	test_unpark_failure();
	test_volume_unusable();
	test_publish_withdraw();
	test_stop_by_reset();
	test_stuck();
	test_shutdown();
	(void)main_thread;
	return fake_kern_finish() != 0;
}
