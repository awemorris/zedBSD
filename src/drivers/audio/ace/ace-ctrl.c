/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The controller control of the Intel ACE audio driver.
 *
 * The reset sequence, the status clearing and the link power sequence follow
 * the steps the Linux sound drivers take for this controller.  A register
 * that interrupt context also changes is written only through the shared
 * update operation of the hardware port.
 *
 * Procedure referenced: Linux 7.1 sound/soc/sof/intel/hda-ctrl.c
 * (hda_dsp_ctrl_link_reset, hda_dsp_ctrl_init_chip,
 * hda_dsp_ctrl_misc_clock_gating), sound/soc/sof/intel/hda.c (the transfer
 * class select update in hda_dsp_probe), sound/soc/sof/intel/hda-mlink.c
 * (check_sublink_power, hdaml_link_init, hdaml_link_shutdown,
 * hda_bus_ml_reset_losidv) and sound/hda/core/ext/controller.c
 * (snd_hdac_ext_bus_link_set_stream_id,
 * snd_hdac_ext_bus_link_clear_stream_id).
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/klog.h>
#include <drivers/pci/pci.h>
#include <uapi/errno.h>

#include "ace-ctrl.h"
#include "ace-regs.h"

/*
 * How long the controller may take to enter or leave reset, and how often
 * the reset bit is looked at, in microseconds.
 *
 * Value(s) referenced: Linux 7.1 sound/soc/sof/intel/hda.h
 * (HDA_DSP_CTRL_RESET_TIMEOUT).
 */
#define CTRL_RESET_TIMEOUT_US 100000U
#define CTRL_RESET_POLL_US 500U

/*
 * How long the controller is held in reset before it is released, and how
 * long it is left alone after the release, in microseconds.
 *
 * Value(s) referenced: Linux 7.1 sound/soc/sof/intel/hda-ctrl.c
 * (hda_dsp_ctrl_init_chip, the two sleeps around the exit from reset).
 */
#define CTRL_RESET_HOLD_US 1000U
#define CTRL_RESET_SETTLE_US 1200U

/*
 * How long a sublink may take to follow a power request, and the step of
 * its polling, in microseconds.  The wait before the first look is one step.
 *
 * Value(s) referenced: Linux 7.1 sound/soc/sof/intel/hda-mlink.c
 * (HDAML_POLL_DELAY_MIN_US, HDAML_POLL_DELAY_RETRY).
 */
#define CTRL_LINK_POLL_US 10U
#define CTRL_LINK_TIMEOUT_US 1000U

/*
 * The highest sublink number whose power bits fit in the link control
 * register: the power-request bits start at bit 16 and the power-ready bits
 * at bit 23, so a sublink number of 7 would request power on the bit that
 * reports the readiness of sublink 0.
 */
#define CTRL_SUBLINK_LAST 6U

/*
 * The most streams whose status the reset clears: the interrupt status
 * register has one bit for each of the first 30 streams.
 */
#define CTRL_STREAMS_MAX 30U

/*
 * The highest stream tag of a link.  The stream identifier register has one
 * bit for each tag, from bit 1.
 *
 * Value(s) referenced: Linux 7.1 sound/hda/core/ext/controller.c
 * (snd_hdac_ext_bus_link_set_stream_id).
 */
#define CTRL_TAG_MAX 15U

/* The value of the wake-up enable register with every wake-up disabled. */
#define CTRL_WAKEEN_OFF 0x0000U

/* Tells whether the table has every operation this file needs. */
static int ace_ctrl_io_complete(const struct drv_ace_io *io);

/* Clears the clock gating bit that must stay off while the controller resets. */
static int ace_ctrl_pci_prepare(struct drv_pci_device *pci);

/* Puts the clock gating bit back. */
static int ace_ctrl_pci_restore(struct drv_pci_device *pci);

/* Cycles the controller through reset. */
static int ace_ctrl_cycle(const struct drv_ace_io *io);

/* Clears the status registers that a reset leaves with stale bits. */
static void ace_ctrl_clear_status(const struct drv_ace_io *io, unsigned streams);

/*
 * Resets the controller and clears every pending status.
 *
 * The transfer class select is cleared first, then the miscellaneous clock
 * gating is turned off for the duration of the reset, the reset bit is
 * cycled, the stream counts are read and logged, every status that the reset
 * can leave set is cleared, and the clock gating is turned on again.  The
 * clock gating is turned on again on an error too, so a failed reset does
 * not leave it off.
 */
int
ace_ctrl_reset(
	const struct drv_ace_io *io,
	struct drv_pci_device *pci)
{
	uint32_t tcsel;
	uint16_t gcap;
	unsigned input_streams;
	unsigned output_streams;
	unsigned bidirectional_streams;
	unsigned streams;
	int error;

	/* Refuses a call that lacks a hardware port or a PCI function. */
	if (io == NULL)
		return EINVAL;
	if (pci == NULL)
		return EINVAL;
	if (ace_ctrl_io_complete(io) == 0)
		return EINVAL;

	/* Reads the transfer class select. */
	error = drv_pci_device_config_read32(pci, ACE_PCI_TCSEL, &tcsel);
	if (error != 0)
		return error;

	/* Clears the transfer class select. */
	tcsel &= ~(uint32_t)ACE_PCI_TCSEL_MASK;
	error = drv_pci_device_config_write32(pci, ACE_PCI_TCSEL, tcsel);
	if (error != 0)
		return error;

	/* Turns the miscellaneous clock gating off for the reset. */
	error = ace_ctrl_pci_prepare(pci);
	if (error != 0)
		return error;

	/* Enters and leaves the controller reset. */
	error = ace_ctrl_cycle(io);
	if (error != 0) {
		(void)ace_ctrl_pci_restore(pci);
		return error;
	}

	/* Reads how many streams the controller has. */
	gcap = io->read16(io->context, ACE_REG_GCAP);
	input_streams = ((unsigned)gcap & ACE_GCAP_ISS_MASK) >>
	    ACE_GCAP_ISS_SHIFT;
	output_streams = ((unsigned)gcap & ACE_GCAP_OSS_MASK) >>
	    ACE_GCAP_OSS_SHIFT;
	bidirectional_streams = ((unsigned)gcap & ACE_GCAP_BSS_MASK) >>
	    ACE_GCAP_BSS_SHIFT;

	/* Records the stream counts for the person who reads the log. */
	kern_logf_debug(KERN_LOG_CLASS_AUDIO, "ace: gcap %#06x iss %u oss %u bss %u\n", (unsigned)gcap,
		  input_streams, output_streams, bidirectional_streams);

	/* Counts the streams whose status the reset must clear. */
	streams = input_streams + output_streams + bidirectional_streams;
	if (streams > CTRL_STREAMS_MAX)
		streams = CTRL_STREAMS_MAX;

	/* Clears the wake-up enables and every status bit. */
	ace_ctrl_clear_status(io, streams);

	/* Turns the clock gating back on and reports whether that worked. */
	error = ace_ctrl_pci_restore(pci);
	return error;
}

/*
 * Switches the power of one sublink of a link.
 *
 * The power request bit is changed through the shared update, the first look
 * at the ready bit comes one step later, and the ready bit is then polled at
 * the same step until the time is over.
 */
int
ace_ctrl_link_power(
	const struct drv_ace_io *io,
	uint32_t link_offset,
	unsigned sublink,
	int on)
{
	uint32_t request;
	uint32_t ready;
	uint32_t control_offset;
	int error;

	/* Refuses a call that lacks a hardware port or names no sublink. */
	if (io == NULL)
		return EINVAL;
	if (ace_ctrl_io_complete(io) == 0)
		return EINVAL;
	if (sublink > CTRL_SUBLINK_LAST)
		return EINVAL;
	if (link_offset > UINT32_MAX - ACE_ML_LINK_STRIDE)
		return EINVAL;

	/* Works out the control register and the two bits of the sublink. */
	control_offset = link_offset + ACE_LINK_REG_LCTL;
	request = (uint32_t)1U << (ACE_LCTL_SPA_SHIFT + sublink);
	ready = (uint32_t)1U << (ACE_LCTL_CPA_SHIFT + sublink);

	/* Requests the new power state with the interrupt-safe update. */
	io->update_shared32(io->context, control_offset, request,
			    on != 0 ? request : 0);

	/* Gives the link one step before the first look at the ready bit. */
	io->spin_us(io->context, CTRL_LINK_POLL_US);

	/* Waits for the ready bit to follow the request. */
	error = ace_io_poll32(io, control_offset, ready, on != 0 ? ready : 0,
			      CTRL_LINK_POLL_US, CTRL_LINK_TIMEOUT_US);

	/* Reports how the wait ended. */
	return error;
}

/*
 * Sets or clears the ownership bit of a stream tag on a link.
 *
 * The stream identifier register is not written by the interrupt handler, so
 * it is changed with a plain read and write of its own width.
 */
int
ace_ctrl_losidv_set(
	const struct drv_ace_io *io,
	uint32_t link_offset,
	unsigned tag,
	int on)
{
	uint32_t register_offset;
	uint16_t value;
	uint16_t bit;

	/* Refuses a call that lacks a hardware port or names no tag. */
	if (io == NULL)
		return EINVAL;
	if (ace_ctrl_io_complete(io) == 0)
		return EINVAL;
	if (tag < 1U)
		return EINVAL;
	if (tag > CTRL_TAG_MAX)
		return EINVAL;
	if (link_offset > UINT32_MAX - ACE_ML_LINK_STRIDE)
		return EINVAL;

	/* Works out the register and the bit of the tag. */
	register_offset = link_offset + ACE_LINK_REG_LOSIDV;
	bit = (uint16_t)(1U << tag);

	/* Reads the register, changes the one bit and writes it back. */
	value = io->read16(io->context, register_offset);
	if (on != 0)
		value = (uint16_t)(value | bit);
	else
		value = (uint16_t)(value & ~bit);
	io->write16(io->context, register_offset, value);

	/* Succeeded: the register carries the bit as requested. */
	return 0;
}

/*
 * Enables or disables the controller and global interrupt bits.
 *
 * Only the two enable bits are replaced; the stream bits of the same
 * register keep their value.
 */
int
ace_ctrl_irq_enable(
	const struct drv_ace_io *io,
	int on)
{
	uint32_t mask;

	/* Refuses a call that lacks a hardware port. */
	if (io == NULL)
		return EINVAL;
	if (ace_ctrl_io_complete(io) == 0)
		return EINVAL;

	/* Names the two bits that the call owns. */
	mask = ACE_INT_CIE | ACE_INT_GIE;

	/* Replaces the two bits with the interrupt-safe update. */
	io->update_shared32(io->context, ACE_REG_INTCTL, mask,
			    on != 0 ? mask : 0);

	/* Succeeded: the enable bits follow the request. */
	return 0;
}

/*
 * Tells whether the table has every operation this file needs.
 *
 * A table that lacks one is refused before any register is touched.
 */
static int
ace_ctrl_io_complete(
	const struct drv_ace_io *io)
{
	/* Checks the register accesses of every width. */
	if (io->read8 == NULL)
		return 0;
	if (io->write8 == NULL)
		return 0;
	if (io->read16 == NULL)
		return 0;
	if (io->write16 == NULL)
		return 0;
	if (io->read32 == NULL)
		return 0;
	if (io->write32 == NULL)
		return 0;
	if (io->update_shared32 == NULL)
		return 0;

	/* Checks the waiting operations and the clock. */
	if (io->spin_us == NULL)
		return 0;
	if (io->sleep_us == NULL)
		return 0;
	if (io->now_us == NULL)
		return 0;

	/* Reports that the table is complete. */
	return 1;
}

/*
 * Clears the clock gating bit that must stay off while the controller resets.
 *
 * The register is read and written as a whole, so the other bits keep their
 * value.
 */
static int
ace_ctrl_pci_prepare(
	struct drv_pci_device *pci)
{
	uint32_t gating;
	int error;

	/* Reads the clock gating control. */
	error = drv_pci_device_config_read32(pci, ACE_PCI_CGCTL, &gating);
	if (error != 0)
		return error;

	/* Writes it back without the miscellaneous gating bit. */
	gating &= ~ACE_PCI_CGCTL_MISCBDCGE;
	error = drv_pci_device_config_write32(pci, ACE_PCI_CGCTL, gating);

	/* Reports whether the bit was cleared. */
	return error;
}

/*
 * Puts the clock gating bit back.
 *
 * The register is read and written as a whole, so the other bits keep their
 * value.
 */
static int
ace_ctrl_pci_restore(
	struct drv_pci_device *pci)
{
	uint32_t gating;
	int error;

	/* Reads the clock gating control. */
	error = drv_pci_device_config_read32(pci, ACE_PCI_CGCTL, &gating);
	if (error != 0)
		return error;

	/* Writes it back with the miscellaneous gating bit set. */
	gating |= ACE_PCI_CGCTL_MISCBDCGE;
	error = drv_pci_device_config_write32(pci, ACE_PCI_CGCTL, gating);

	/* Reports whether the bit was set. */
	return error;
}

/*
 * Cycles the controller through reset.
 *
 * The reset bit is cleared and the controller is waited for to report that
 * it is in reset, it is held there for a while, the bit is set and the
 * controller is waited for to report that it is out.  The reset bit is
 * never set again after a wait failed, so a controller that did not answer
 * stays in reset.
 */
static int
ace_ctrl_cycle(
	const struct drv_ace_io *io)
{
	uint32_t control;
	int error;

	/* Reads the global control register. */
	control = io->read32(io->context, ACE_REG_GCTL);

	/* Asks the controller to enter reset. */
	io->write32(io->context, ACE_REG_GCTL,
		    control & ~(uint32_t)ACE_GCTL_CRST);

	/* Waits for the controller to report that it is in reset. */
	error = ace_io_poll32(io, ACE_REG_GCTL, ACE_GCTL_CRST, 0,
			      CTRL_RESET_POLL_US, CTRL_RESET_TIMEOUT_US);
	if (error != 0)
		return error;

	/* Holds the controller in reset for a while. */
	io->sleep_us(io->context, CTRL_RESET_HOLD_US);

	/* Asks the controller to leave reset, keeping the other bits. */
	control = io->read32(io->context, ACE_REG_GCTL);
	io->write32(io->context, ACE_REG_GCTL, control | ACE_GCTL_CRST);

	/* Waits for the controller to report that it is out of reset. */
	error = ace_io_poll32(io, ACE_REG_GCTL, ACE_GCTL_CRST, ACE_GCTL_CRST,
			      CTRL_RESET_POLL_US, CTRL_RESET_TIMEOUT_US);
	if (error != 0)
		return error;

	/* Leaves the controller alone while its codec links come up. */
	io->sleep_us(io->context, CTRL_RESET_SETTLE_US);

	/* Succeeded: the controller is out of reset. */
	return 0;
}

/*
 * Clears the status registers that a reset leaves with stale bits.
 *
 * The wake-up enables go off first, so a pending codec event raises no
 * interrupt.  The state change status and the interrupt status are write-one
 * to clear registers, and the stream status is an 8-bit register that is
 * written alone, so the neighbouring registers of its dword stay untouched.
 */
static void
ace_ctrl_clear_status(
	const struct drv_ace_io *io,
	unsigned streams)
{
	unsigned index;
	uint32_t offset;

	/* Disables the wake-up of every codec address. */
	io->write16(io->context, ACE_REG_WAKEEN, CTRL_WAKEEN_OFF);

	/* Clears the state change status of every codec address. */
	io->write16(io->context, ACE_REG_STATESTS, ACE_STATESTS_MASK);

	/* Clears the status of every stream, at the width of the register. */
	for (index = 0; index < streams; index++) {
		offset = (uint32_t)ACE_STREAM_REG(index, ACE_SD_STS);
		io->write8(io->context, offset, ACE_SD_STS_EVENTS);
	}

	/* Clears the controller and stream bits of the interrupt status. */
	io->write32(io->context, ACE_REG_INTSTS,
		    ACE_INTSTS_CIS | ACE_INT_STREAM_MASK);
}
