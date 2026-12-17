/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SoundWire block control of the Intel ACE audio driver.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/klog.h>
#include <uapi/errno.h>

#include "ace-regs.h"
#include "ace-sdwshim.h"

/*
 * The synchronisation period written to the link for the 19.2 MHz clock the
 * platform provides: the 38.4 MHz crystal divided by four, less one.
 *
 * Values referenced: Linux 7.1 drivers/soundwire/intel_ace2x.c
 * (intel_link_power_up) and include/linux/soundwire/sdw_intel.h
 * (SDW_SHIM_SYNC_SYNCPRD_VAL_38_4).
 */
#define ACE_SDWSHIM_SYNCPRD		0x257FU

/*
 * The wait the link power and the synchronisation register get.
 *
 * Each check is 12 microseconds after the last, which is inside the 10 to 15
 * microsecond step the platform asks for, and 100 checks make about 1 ms.
 *
 * Values referenced: Linux 7.1 sound/soc/sof/intel/hda-mlink.c
 * (HDAML_POLL_DELAY_MIN_US, HDAML_POLL_DELAY_SLACK_US,
 * HDAML_POLL_DELAY_RETRY).
 */
#define ACE_SDWSHIM_STEP_US		12U
#define ACE_SDWSHIM_TIMEOUT_US		1200U

/*
 * The number of sublinks a link control register can hold: the power
 * requests start at bit 16 and the power-ready bits at bit 23, so each group
 * is seven bits wide.
 */
#define ACE_SDWSHIM_SUBLINKS		7U

/*
 * The first data interface the driver may map, and the number of interfaces
 * the block must have for the two the driver uses (playback on the third,
 * recording on the fourth).  The two interfaces before the first one belong
 * to the bulk transfer path.
 *
 * Values referenced: Linux 7.1 drivers/soundwire/cadence_master.c
 * (sdw_cdns_pdi_init) for the two reserved interfaces.
 */
#define ACE_SDWSHIM_PDI_FIRST		2U
#define ACE_SDWSHIM_PDI_NEEDED		4U

/*
 * The largest interface number a register layout can hold; it keeps an
 * arbitrary number from addressing the registers of another block.
 */
#define ACE_SDWSHIM_PDI_LIMIT		64U

/*
 * The widest stream tag and channel count the stream map register can hold.
 */
#define ACE_SDWSHIM_TAG_MAX		63U
#define ACE_SDWSHIM_CHANNELS_MAX	16U

/*
 * The value of each active-management field when the firmware tables do not
 * provide it.
 *
 * Values referenced: Linux 7.1 drivers/soundwire/intel_auxdevice.c
 * (sdw_intel_read_prop).
 */
#define ACE_SDWSHIM_DEFAULT_CLDE	0U
#define ACE_SDWSHIM_DEFAULT_DOAISE2	0U
#define ACE_SDWSHIM_DEFAULT_DODSE2	0U
#define ACE_SDWSHIM_DEFAULT_CLDS	0U
#define ACE_SDWSHIM_DEFAULT_CLSS	0U
#define ACE_SDWSHIM_DEFAULT_DOAISE	1U
#define ACE_SDWSHIM_DEFAULT_DOAIS	3U
#define ACE_SDWSHIM_DEFAULT_DODSE	0U
#define ACE_SDWSHIM_DEFAULT_DODS	1U

/* Checks that the io table has every operation the block uses. */
static int ace_sdwshim_io_valid(const struct drv_ace_io *io);

/* Checks the link place and, when asked, the extended-link pointer. */
static int ace_sdwshim_link_valid(const struct ace_sdw_link *link, int pointer);

/* Gives the offset of the link control register of a link. */
static uint32_t ace_sdwshim_lctl(const struct ace_sdw_link *link);

/* Gives the offset of the generic SHIM of a link. */
static uint32_t ace_sdwshim_shim(const struct ace_sdw_link *link);

/* Gives the offset of the vendor-specific SHIM of a link. */
static uint32_t ace_sdwshim_vs(const struct ace_sdw_link *link);

/* Takes the field value the firmware provided, or the platform default. */
static unsigned ace_sdwshim_pick(const struct ace_acpi_link *acpi, unsigned bit, unsigned provided, unsigned fallback);

/* Switches the link power on and waits for the ready bit. */
static int ace_sdwshim_power_up(const struct drv_ace_io *io, const struct ace_sdw_link *link);

/* Switches the link interrupt and power off and waits for the ready bit. */
static int ace_sdwshim_power_down(const struct drv_ace_io *io, const struct ace_sdw_link *link);

/* Programs the clock, the synchronisation period and the activity timing. */
static int ace_sdwshim_program(const struct drv_ace_io *io, const struct ace_sdw_link *link, const struct ace_acpi_link *acpi);

/*
 * Starts a SoundWire link.
 *
 * The link is powered first, then its clock source, the synchronisation
 * period (for the link that owns it only), the link interrupt and the
 * active-management control register are programmed.  A failure after the
 * power was switched on powers the link down again, so the caller never has
 * to undo a half-started link.
 */
int
ace_sdwshim_start(
	const struct drv_ace_io *io,
	const struct ace_sdw_link *link,
	const struct ace_acpi_link *acpi)
{
	int error;

	/* Refuses a call that lacks the register access or the properties. */
	error = ace_sdwshim_io_valid(io);
	if (error != 0)
		return error;
	if (acpi == NULL)
		return EINVAL;

	/* Refuses a link whose registers are not where the driver expects. */
	error = ace_sdwshim_link_valid(link, 1);
	if (error == ENODEV) {
		kern_logf("ace: sdw extended pointer %#x, expected %#x\n",
			  (unsigned)link->ext_pointer,
			  (unsigned)ACE_SDW_LEPTR_EXPECTED);
		return error;
	}
	if (error != 0)
		return error;

	/* Powers the link and waits for it to report power. */
	error = ace_sdwshim_power_up(io, link);
	if (error != 0) {
		(void)ace_sdwshim_power_down(io, link);
		return error;
	}

	/* Programs the clock, the synchronisation and the timing. */
	error = ace_sdwshim_program(io, link, acpi);
	if (error != 0) {
		(void)ace_sdwshim_power_down(io, link);
		return error;
	}

	/* Succeeded: the link is powered and programmed. */
	return 0;
}

/*
 * Stops a SoundWire link.
 *
 * The interrupt and the power request are cleared before the wait, so the
 * link is switched off even when the ready bit stays set.
 */
int
ace_sdwshim_stop(
	const struct drv_ace_io *io,
	const struct ace_sdw_link *link,
	const struct ace_acpi_link *acpi)
{
	int error;

	/* Refuses a call that lacks the register access or the link. */
	error = ace_sdwshim_io_valid(io);
	if (error != 0)
		return error;
	if (acpi == NULL)
		return EINVAL;
	error = ace_sdwshim_link_valid(link, 0);
	if (error != 0)
		return error;

	/* Switches the interrupt and the power off and waits for the bit. */
	error = ace_sdwshim_power_down(io, link);
	if (error != 0)
		return error;

	/* Succeeded: the link reports no power. */
	return 0;
}

/*
 * Maps a stream tag to a data interface of the block, or removes the map.
 *
 * The map register is written whole, so the lowest channel, the highest
 * channel, the tag and the direction change together.  The lowest channel is
 * always 0: the driver gives each interface its own stream.
 */
int
ace_sdwshim_pdi_map(
	const struct drv_ace_io *io,
	const struct ace_sdw_link *link,
	unsigned pdi,
	unsigned tag,
	unsigned channels,
	int capture)
{
	uint32_t offset;
	uint16_t value;
	int error;

	/* Refuses a call that lacks the register access or a usable link. */
	error = ace_sdwshim_io_valid(io);
	if (error != 0)
		return error;
	error = ace_sdwshim_link_valid(link, 1);
	if (error != 0)
		return EINVAL;

	/* Refuses an interface the driver does not map. */
	if (pdi < ACE_SDWSHIM_PDI_FIRST)
		return EINVAL;
	if (pdi >= ACE_SDWSHIM_PDI_LIMIT)
		return EINVAL;

	/* Refuses a tag the map register cannot hold. */
	if (tag > ACE_SDWSHIM_TAG_MAX)
		return EINVAL;

	/* Builds the register value: all zero removes the map. */
	value = 0;
	if (tag != 0) {
		/* Refuses a channel count the map register cannot hold. */
		if (channels == 0)
			return EINVAL;
		if (channels > ACE_SDWSHIM_CHANNELS_MAX)
			return EINVAL;

		/* The channels are numbered from 0 up to the highest. */
		value = (uint16_t)((channels - 1U) << ACE_PCMSYCM_HIGH_SHIFT);

		/* The tag of the host stream that feeds the interface. */
		value = (uint16_t)(value | (tag << ACE_PCMSYCM_TAG_SHIFT));

		/* The direction bit is set for recording. */
		if (capture != 0)
			value = (uint16_t)(value | ACE_PCMSYCM_CAPTURE);
	}

	/* Writes the map of the interface. */
	offset = ace_sdwshim_shim(link) + ACE_SHIM_PCMSYCM(pdi);
	io->write16(io->context, offset, value);

	/* Succeeded: the interface follows the new map. */
	return 0;
}

/*
 * Reads how many data interfaces the block has.
 *
 * The counts are stored as read.  The driver fixes playback to the third
 * interface and recording to the fourth, so a block that has fewer than four
 * interfaces in total is reported as absent hardware, after the counts were
 * stored for the log.
 */
int
ace_sdwshim_pdi_caps(
	const struct drv_ace_io *io,
	const struct ace_sdw_link *link,
	struct ace_pdi_caps *caps)
{
	uint16_t value;
	unsigned total;
	int error;

	/* Refuses a call that lacks the register access or the result. */
	error = ace_sdwshim_io_valid(io);
	if (error != 0)
		return error;
	if (caps == NULL)
		return EINVAL;
	error = ace_sdwshim_link_valid(link, 1);
	if (error != 0)
		return EINVAL;

	/* Reads the capability of the block. */
	value = io->read16(io->context, ace_sdwshim_shim(link) + ACE_SHIM_REG_PCMSCAP);

	/* Stores the three counts. */
	caps->input = (unsigned)(value & ACE_SHIM_PCMSCAP_ISS_MASK);
	caps->output = (unsigned)((value & ACE_SHIM_PCMSCAP_OSS_MASK) >> ACE_SHIM_PCMSCAP_OSS_SHIFT);
	caps->bidirectional = (unsigned)((value & ACE_SHIM_PCMSCAP_BSS_MASK) >> ACE_SHIM_PCMSCAP_BSS_SHIFT);

	/* Refuses a block without the interfaces the driver uses. */
	total = caps->input + caps->output + caps->bidirectional;
	if (total < ACE_SDWSHIM_PDI_NEEDED)
		return ENODEV;

	/* Succeeded: the block has the interfaces. */
	return 0;
}

/*
 * Builds the value of the active-management control register.
 *
 * Every field is taken from the firmware tables when they provide it and
 * from the platform default when they do not, so the result does not depend
 * on what the register held before.  A provided value is cut to the width of
 * its field.
 */
uint16_t
ace_sdwshim_actmctl_value(
	const struct ace_acpi_link *acpi)
{
	unsigned value;
	unsigned field;

	/* Returns 0 for a call without properties. */
	if (acpi == NULL)
		return 0;

	/* The queue-enable bit is always set. */
	value = ACE_ACTMCTL_DACTQE;

	/* The CLDE bit. */
	field = ace_sdwshim_pick(acpi, ACE_ACPI_LINK_HAS_CLDE, acpi->clde, ACE_SDWSHIM_DEFAULT_CLDE);
	if ((field & 1U) != 0)
		value |= ACE_ACTMCTL_CLDE;

	/* The DOAISE2 bit. */
	field = ace_sdwshim_pick(acpi, ACE_ACPI_LINK_HAS_DOAISE2, acpi->doaise2, ACE_SDWSHIM_DEFAULT_DOAISE2);
	if ((field & 1U) != 0)
		value |= ACE_ACTMCTL_DOAISE2;

	/* The DODSE2 field. */
	field = ace_sdwshim_pick(acpi, ACE_ACPI_LINK_HAS_DODSE2, acpi->dodse2, ACE_SDWSHIM_DEFAULT_DODSE2);
	value |= (field << ACE_ACTMCTL_DODSE2_SHIFT) & ACE_ACTMCTL_DODSE2_MASK;

	/* The CLDS field. */
	field = ace_sdwshim_pick(acpi, ACE_ACPI_LINK_HAS_CLDS, acpi->clds, ACE_SDWSHIM_DEFAULT_CLDS);
	value |= (field << ACE_ACTMCTL_CLDS_SHIFT) & ACE_ACTMCTL_CLDS_MASK;

	/* The CLSS bit. */
	field = ace_sdwshim_pick(acpi, ACE_ACPI_LINK_HAS_CLSS, acpi->clss, ACE_SDWSHIM_DEFAULT_CLSS);
	if ((field & 1U) != 0)
		value |= ACE_ACTMCTL_CLSS;

	/* The DOAISE bit, which is 1 on the platform when not provided. */
	field = ace_sdwshim_pick(acpi, ACE_ACPI_LINK_HAS_DOAISE, acpi->doaise, ACE_SDWSHIM_DEFAULT_DOAISE);
	if ((field & 1U) != 0)
		value |= ACE_ACTMCTL_DOAISE;

	/* The DOAIS field. */
	field = ace_sdwshim_pick(acpi, ACE_ACPI_LINK_HAS_DOAIS, acpi->doais, ACE_SDWSHIM_DEFAULT_DOAIS);
	value |= (field << ACE_ACTMCTL_DOAIS_SHIFT) & ACE_ACTMCTL_DOAIS_MASK;

	/* The DODSE bit. */
	field = ace_sdwshim_pick(acpi, ACE_ACPI_LINK_HAS_DODSE, acpi->dodse, ACE_SDWSHIM_DEFAULT_DODSE);
	if ((field & 1U) != 0)
		value |= ACE_ACTMCTL_DODSE;

	/* The DODS bit. */
	field = ace_sdwshim_pick(acpi, ACE_ACPI_LINK_HAS_DODS, acpi->dods, ACE_SDWSHIM_DEFAULT_DODS);
	if ((field & 1U) != 0)
		value |= ACE_ACTMCTL_DODS;

	/* Reports the register value. */
	return (uint16_t)value;
}

/*
 * Checks that the io table has every operation the block uses.
 *
 * The block reads and writes 16-bit and 32-bit registers, updates the shared
 * link control register and busy waits.  The polls it uses need the clock.
 */
static int
ace_sdwshim_io_valid(
	const struct drv_ace_io *io)
{
	/* Refuses a missing table. */
	if (io == NULL)
		return EINVAL;

	/* Refuses a table without the 16-bit access. */
	if (io->read16 == NULL)
		return EINVAL;
	if (io->write16 == NULL)
		return EINVAL;

	/* Refuses a table without the 32-bit access. */
	if (io->read32 == NULL)
		return EINVAL;
	if (io->write32 == NULL)
		return EINVAL;
	if (io->update_shared32 == NULL)
		return EINVAL;

	/* Refuses a table without the waits and the clock. */
	if (io->spin_us == NULL)
		return EINVAL;
	if (io->now_us == NULL)
		return EINVAL;

	/* Succeeded: every operation is there. */
	return 0;
}

/*
 * Checks the link place and, when asked, the extended-link pointer.
 *
 * The pointer is the one value the register layout of the driver is built
 * for; any other value means the controller is not the one the driver
 * expects, and is reported as absent hardware.
 */
static int
ace_sdwshim_link_valid(
	const struct ace_sdw_link *link,
	int pointer)
{
	/* Refuses a missing link. */
	if (link == NULL)
		return EINVAL;

	/* Refuses a sublink number the power bits cannot hold. */
	if (link->sublink >= ACE_SDWSHIM_SUBLINKS)
		return EINVAL;

	/* Refuses a link that is not where the register layout says. */
	if (pointer != 0 && link->ext_pointer != ACE_SDW_LEPTR_EXPECTED)
		return ENODEV;

	/* Succeeded: the link can be addressed. */
	return 0;
}

/*
 * Gives the offset of the link control register of a link.
 */
static uint32_t
ace_sdwshim_lctl(
	const struct ace_sdw_link *link)
{
	/* The register is in the link's block of the multiple-link capability. */
	return link->link_offset + ACE_LINK_REG_LCTL;
}

/*
 * Gives the offset of the generic SHIM of a link.
 */
static uint32_t
ace_sdwshim_shim(
	const struct ace_sdw_link *link)
{
	/* The blocks of the sublinks follow each other at a fixed stride. */
	return link->ext_pointer + ACE_SDW_INSTANCE_STRIDE * link->sublink + ACE_SDW_SHIM_OFFSET;
}

/*
 * Gives the offset of the vendor-specific SHIM of a link.
 */
static uint32_t
ace_sdwshim_vs(
	const struct ace_sdw_link *link)
{
	/* The vendor block lies further into the sublink's block. */
	return link->ext_pointer + ACE_SDW_INSTANCE_STRIDE * link->sublink + ACE_SDW_VS_SHIM_OFFSET;
}

/*
 * Takes the field value the firmware provided, or the platform default.
 */
static unsigned
ace_sdwshim_pick(
	const struct ace_acpi_link *acpi,
	unsigned bit,
	unsigned provided,
	unsigned fallback)
{
	/* Uses the platform default for a property the tables left out. */
	if ((acpi->present & bit) == 0)
		return fallback;

	/* Succeeded: the tables provided the property. */
	return provided;
}

/*
 * Switches the link power on and waits for the ready bit.
 *
 * The request is written under the interrupt lock the controller shares with
 * its interrupt handler.  The ready bit is first looked at one step later and
 * then at every step for about a millisecond.
 */
static int
ace_sdwshim_power_up(
	const struct drv_ace_io *io,
	const struct ace_sdw_link *link)
{
	uint32_t request;
	uint32_t ready;
	int error;

	/* Requests power for the sublink. */
	request = 1U << (ACE_LCTL_SPA_SHIFT + link->sublink);
	io->update_shared32(io->context, ace_sdwshim_lctl(link), request, request);

	/* Waits for the sublink to report power. */
	ready = 1U << (ACE_LCTL_CPA_SHIFT + link->sublink);
	io->spin_us(io->context, ACE_SDWSHIM_STEP_US);
	error = ace_io_poll32(io, ace_sdwshim_lctl(link), ready, ready, ACE_SDWSHIM_STEP_US, ACE_SDWSHIM_TIMEOUT_US);
	if (error != 0)
		return error;

	/* Succeeded: the sublink reports power. */
	return 0;
}

/*
 * Switches the link interrupt and power off and waits for the ready bit.
 *
 * Both requests are withdrawn before the wait, so the link is switched off
 * even when the wait fails.
 */
static int
ace_sdwshim_power_down(
	const struct drv_ace_io *io,
	const struct ace_sdw_link *link)
{
	uint32_t request;
	uint32_t ready;
	int error;

	/* Stops the link interrupt before the link loses power. */
	io->update_shared32(io->context, ace_sdwshim_lctl(link), ACE_LCTL_INTEN, 0);

	/* Withdraws the power request of the sublink. */
	request = 1U << (ACE_LCTL_SPA_SHIFT + link->sublink);
	io->update_shared32(io->context, ace_sdwshim_lctl(link), request, 0);

	/* Waits for the sublink to report no power. */
	ready = 1U << (ACE_LCTL_CPA_SHIFT + link->sublink);
	io->spin_us(io->context, ACE_SDWSHIM_STEP_US);
	error = ace_io_poll32(io, ace_sdwshim_lctl(link), ready, 0, ACE_SDWSHIM_STEP_US, ACE_SDWSHIM_TIMEOUT_US);
	if (error != 0)
		return error;

	/* Succeeded: the sublink reports no power. */
	return 0;
}

/*
 * Programs the clock, the synchronisation period and the activity timing.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/intel_ace2x.c
 * (intel_link_power_up, intel_shim_vs_init) and sound/soc/sof/intel/
 * hda-mlink.c (hdaml_link_set_syncprd, hdaml_link_wait_syncpu).  The link
 * has one clock source and no second link to synchronise with, so the
 * multi-link synchronisation is not used.
 */
static int
ace_sdwshim_program(
	const struct drv_ace_io *io,
	const struct ace_sdw_link *link,
	const struct ace_acpi_link *acpi)
{
	uint32_t offset;
	uint32_t value;
	int error;

	/* Selects the 38.4 MHz crystal as the clock source of the link. */
	offset = ace_sdwshim_vs(link) + ACE_VS_REG_LVSCTL;
	value = io->read32(io->context, offset);
	value &= ~ACE_VS_LVSCTL_MLCS_MASK;
	value |= ACE_VS_MLCS_XTAL << ACE_VS_LVSCTL_MLCS_SHIFT;
	io->write32(io->context, offset, value);

	/*
	 * Programs the synchronisation period, which the links share, in the
	 * link that owns it; hardware clears the update bit once the link is
	 * active, and this waits for that.
	 */
	if (link->sync_owner != 0U) {
		offset = link->link_offset + ACE_LINK_REG_LSYNC;
		value = io->read32(io->context, offset);
		value &= ~ACE_LSYNC_SYNCPRD_MASK;
		value |= ACE_SDWSHIM_SYNCPRD | ACE_LSYNC_SYNCPU;
		io->write32(io->context, offset, value);

		error = ace_io_poll32(io, offset, ACE_LSYNC_SYNCPU, 0, ACE_SDWSHIM_STEP_US, ACE_SDWSHIM_TIMEOUT_US);
		if (error != 0)
			return error;
	}

	/* Enables the link interrupt. */
	io->update_shared32(io->context, ace_sdwshim_lctl(link), ACE_LCTL_INTEN, ACE_LCTL_INTEN);

	/* Writes the activity timing, with every field replaced. */
	offset = ace_sdwshim_vs(link) + ACE_VS_REG_ACTMCTL;
	io->write16(io->context, offset, ace_sdwshim_actmctl_value(acpi));
	io->spin_us(io->context, ACE_SDWSHIM_STEP_US);

	/* Succeeded: the link is programmed. */
	return 0;
}
