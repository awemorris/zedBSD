/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SoundWire manager of the Intel ACE audio driver.
 *
 * The manager's registers lie in two spaces.  The base space starts at the
 * window the manager was bound to; the IP space starts above it.  Each space
 * has its own pair of access helpers, and every register constant (in
 * ace-regs.h) is named for the space it belongs to, so a register can not be
 * reached through the wrong one by accident.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "ace-internal.h"
#include "ace-regs.h"

/*
 * The frame this manager supports and the numbers derived from it.
 *
 * Value(s) referenced: Linux 7.1 drivers/soundwire/stream.c (the row and
 * column index tables: 50 rows is index 1 and the columns 2, 4, ... 16 are
 * indices 0 to 7), drivers/soundwire/cadence_master.c (the frame shape
 * register fields: rows in bits 7:3, columns in bits 2:0, and the 4 kHz
 * stream sync rate).
 */
#define SDW_CDNS_ROWS			50U
#define SDW_CDNS_ROW_INDEX		1U
#define SDW_CDNS_COLUMNS_MAX		16U
#define SDW_CDNS_SYNC_HZ		4000U

/*
 * The bits of INTMASK and the slave masks that start-up enables.
 *
 * Every peripheral status change is enabled, and so are the bus error
 * causes.  The response watermark cause is left off on purpose: a command is
 * completed by polling the FIFO status, because a worker that issues a
 * command from inside the interrupt service would wait for itself.
 */
#define SDW_CDNS_SLAVE_INTMASK0_ALL	0xFFFFFFFFUL
#define SDW_CDNS_SLAVE_INTMASK1_ALL	0x0000FFFFUL

/*
 * The timing of the waits.
 *
 * A configuration update is polled every 50 microseconds for 10 tries, and a
 * hardware reset that has been released is polled every millisecond for 10
 * tries.  A command batch waits 10 ms in all; the first 400 microseconds
 * are a busy wait with a read every 2 microseconds, which is longer than
 * the 250 microsecond interval of the stream sync point, and the rest is a
 * sleep of 100 microseconds.
 */
#define SDW_CDNS_UPDATE_INTERVAL_US	50U
#define SDW_CDNS_UPDATE_TIMEOUT_US	500U
#define SDW_CDNS_RESET_INTERVAL_US	1000U
#define SDW_CDNS_RESET_TIMEOUT_US	10000U
#define SDW_CDNS_BATCH_TIMEOUT_US	10000U
#define SDW_CDNS_BATCH_SPIN_STEP_US	2U
#define SDW_CDNS_BATCH_SLEEP_STEP_US	100U

/*
 * The most response words that can be waiting in the FIFO.
 *
 * The FIFO holds one batch, and the status can run two words past it.
 */
#define SDW_CDNS_RESPONSES_MAX		(SDW_CDNS_BATCH_MAX + 2U)

/*
 * How many batches after the first start are logged for diagnosis.
 */
#define SDW_CDNS_BATCH_LOG_MAX		8U

/*
 * The limits of what the data port registers can hold.
 *
 * A data port or interface number is 14 at most, as it is in the SoundWire
 * peripheral.  The channel mask has eight bits, the word length field holds a
 * length of 32 bits at most, the sample interval is stored as the interval
 * minus one in 16 bits, a column number has four bits and the offset has two
 * bytes.
 */
#define SDW_CDNS_PORT_MAX		14U
#define SDW_CDNS_CHANNELS_MAX		8U
#define SDW_CDNS_WORD_LENGTH_MAX	32U
#define SDW_CDNS_SAMPLE_INTERVAL_MAX	0x10000U
#define SDW_CDNS_COLUMN_MAX		15U
#define SDW_CDNS_OFFSET_MAX		0xFFFFU

/* Forward declarations of the static functions. */
static uint32_t cdns_base_read(struct sdw_cdns *cdns, uint32_t offset);
static void cdns_base_write(struct sdw_cdns *cdns, uint32_t offset, uint32_t value);
static void cdns_base_update(struct sdw_cdns *cdns, uint32_t offset, uint32_t clear, uint32_t set);
static uint32_t cdns_ip_read(struct sdw_cdns *cdns, uint32_t offset);
static void cdns_ip_write(struct sdw_cdns *cdns, uint32_t offset, uint32_t value);
static void cdns_ip_update(struct sdw_cdns *cdns, uint32_t offset, uint32_t clear, uint32_t set);
static int cdns_wait(struct sdw_cdns *cdns, uint32_t offset, uint32_t mask, uint32_t want, int at_least, unsigned spin_budget_us, unsigned spin_step_us, unsigned sleep_step_us, unsigned timeout_us, uint32_t *observed);
static int cdns_commit(struct sdw_cdns *cdns);
static int cdns_shape_derive(const struct sdw_bus_shape *shape, uint32_t *divider, uint32_t *frame_shape, uint32_t *ssp_interval);
static void cdns_check_self_clearing(struct sdw_cdns *cdns);
static unsigned cdns_discard(struct sdw_cdns *cdns, unsigned avail);
static int cdns_log_this(unsigned count);

/*
 * Binds a manager to its register window and to the lock that guards it.
 *
 * Nothing is read or written, so the manager can be bound before the link is
 * powered.
 */
void
sdw_cdns_bind(
	struct sdw_cdns *cdns,
	const struct drv_ace_io *io,
	uint32_t base,
	struct mutex *bus_lock)
{
	/* Remembers where the registers are and which lock guards them. */
	cdns->io = io;
	cdns->base = base;
	cdns->bus_lock = bus_lock;
	cdns->link = 0;

	/* Starts every count at zero; the FIFO level is read at start-up. */
	cdns->fifo_level = 0;
	cdns->batches = 0;
	cdns->stale_responses = 0;
	cdns->timeouts = 0;
	cdns->parity_errors = 0;
	cdns->ctrl_clashes = 0;
	cdns->data_clashes = 0;
}

/*
 * Starts the manager and brings the link out of reset.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/intel_bus_common.c
 * (intel_start_bus) and drivers/soundwire/cadence_master.c
 * (sdw_cdns_soft_reset, sdw_cdns_init, cdns_init_clock_ctrl,
 * sdw_cdns_enable_interrupt, sdw_cdns_exit_reset, cdns_config_update,
 * sdw_cdns_check_self_clearing_bits).  The order of the steps is the one the
 * design fixes; the interrupt for the response watermark is left off.
 */
int
sdw_cdns_setup(
	struct sdw_cdns *cdns,
	const struct sdw_bus_shape *shape)
{
	uint32_t divider;
	uint32_t frame_shape;
	uint32_t ssp_interval;
	uint32_t control;
	uint32_t observed;
	uint32_t intstat;
	int error;

	/* Refuses a missing argument. */
	if (cdns == NULL || shape == NULL)
		return EINVAL;

	/* The caller must hold the bus lock. */
	ACE_ASSERT_HELD(cdns->bus_lock);

	/* Derives the register values from the frame and refuses an odd one. */
	error = cdns_shape_derive(shape, &divider, &frame_shape, &ssp_interval);
	if (error != 0)
		return error;

	/* Step 1: resets the manager's own state and waits for it to finish. */
	cdns_base_update(cdns, SDW_CDNS_B_CONTROL, 0, SDW_CDNS_B_CONTROL_SOFT_RST);
	error = cdns_commit(cdns);
	if (error != 0) {
		kern_logf("sdw: link %u soft reset not committed\n", cdns->link);
		return error;
	}

	/* The soft reset bit clears by itself once the reset has run. */
	error = cdns_wait(cdns, SDW_CDNS_B_CONTROL, SDW_CDNS_B_CONTROL_SOFT_RST, 0, 0,
			  0, 0, SDW_CDNS_UPDATE_INTERVAL_US, SDW_CDNS_UPDATE_TIMEOUT_US,
			  &observed);
	if (error != 0) {
		kern_logf("sdw: link %u soft reset did not finish\n", cdns->link);
		return error;
	}

	/* Step 2: programs the clock divider, the frame shape and the sync period. */
	cdns_base_update(cdns, SDW_CDNS_B_CLK_CTRL0, SDW_CDNS_CLK_MCLKD_MASK, divider);
	cdns_base_update(cdns, SDW_CDNS_B_CLK_CTRL1, SDW_CDNS_CLK_MCLKD_MASK, divider);
	cdns_base_write(cdns, SDW_CDNS_B_FRAME_SHAPE_INIT, frame_shape);
	cdns_base_write(cdns, SDW_CDNS_B_SSP_CTRL0, ssp_interval);
	cdns_base_write(cdns, SDW_CDNS_B_SSP_CTRL1, ssp_interval);

	/* Step 3: checks that the bits that clear themselves did. */
	cdns_check_self_clearing(cdns);

	/* Remembers the FIFO level the hardware starts with. */
	cdns->fifo_level = cdns_base_read(cdns, SDW_CDNS_B_FIFOLEVEL);

	/* Step 4: empties the command FIFO. */
	cdns_base_update(cdns, SDW_CDNS_B_CONTROL, 0, SDW_CDNS_B_CONTROL_CMD_RST);

	/* Step 5: lets the manager accept commands. */
	cdns_ip_update(cdns, SDW_CDNS_IP_CONTROL, 0, SDW_CDNS_IP_CONTROL_CMD_ACCEPT);

	/* Step 6: stops blocking the wake-up of the bus. */
	cdns_ip_update(cdns, SDW_CDNS_IP_CONTROL, SDW_CDNS_IP_CONTROL_BLOCK_WAKE, 0);

	/* Step 7: keeps the bus from being released automatically. */
	cdns_base_update(cdns, SDW_CDNS_B_CONFIG, SDW_CDNS_B_CONFIG_BUS_REL, 0);

	/*
	 * Step 8: selects normal operation, the command mode and no sniffer,
	 * and a manager that is not one of several on a shared link.
	 */
	cdns_ip_update(cdns, SDW_CDNS_IP_CONFIG,
		       SDW_CDNS_IP_CONFIG_OP_MASK | SDW_CDNS_IP_CONFIG_CMD |
		       SDW_CDNS_IP_CONFIG_SNIFFER | SDW_CDNS_IP_CONFIG_MMASTER,
		       0);

	/* Step 9: commits the changes made so far. */
	error = cdns_commit(cdns);
	if (error != 0) {
		kern_logf("sdw: link %u configuration not committed\n", cdns->link);
		return error;
	}

	/* Step 10: clears the stale peripheral status before it is enabled. */
	intstat = cdns_base_read(cdns, SDW_CDNS_B_SLAVE_INTSTAT0);
	cdns_base_write(cdns, SDW_CDNS_B_SLAVE_INTSTAT0, intstat);
	intstat = cdns_base_read(cdns, SDW_CDNS_B_SLAVE_INTSTAT1);
	cdns_base_write(cdns, SDW_CDNS_B_SLAVE_INTSTAT1, intstat);

	/* Enables the peripheral status changes and then the manager causes. */
	cdns_base_write(cdns, SDW_CDNS_B_SLAVE_INTMASK0, SDW_CDNS_SLAVE_INTMASK0_ALL);
	cdns_base_write(cdns, SDW_CDNS_B_SLAVE_INTMASK1, SDW_CDNS_SLAVE_INTMASK1_ALL);
	cdns_base_write(cdns, SDW_CDNS_B_INTMASK,
			SDW_CDNS_INT_IRQ | SDW_CDNS_INT_SLAVE_MASK |
			SDW_CDNS_INT_CTRL_CLASH | SDW_CDNS_INT_DATA_CLASH |
			SDW_CDNS_INT_PARITY);

	/* Step 11: releases the hardware reset and commits it. */
	cdns_base_update(cdns, SDW_CDNS_B_CONTROL, 0, SDW_CDNS_B_CONTROL_HW_RST);
	error = cdns_commit(cdns);
	if (error != 0) {
		kern_logf("sdw: link %u reset release not committed\n", cdns->link);
		return error;
	}

	/*
	 * Step 12: waits for the hardware reset bit to clear.  A bit that
	 * stays set is only reported, because the link may still work.
	 */
	error = cdns_wait(cdns, SDW_CDNS_B_CONTROL, SDW_CDNS_B_CONTROL_HW_RST, 0, 0,
			  0, 0, SDW_CDNS_RESET_INTERVAL_US, SDW_CDNS_RESET_TIMEOUT_US,
			  &control);
	if (error != 0)
		kern_logf("sdw: link %u reset bits %#x\n", cdns->link, (unsigned)control);

	/* Reports the frame the link runs with. */
	kern_logf_debug(KERN_LOG_CLASS_AUDIO, "sdw: link %u up mclk %u bus %u row %u col %u\n",
		  cdns->link, shape->mclk_hz, shape->clock_hz, shape->rows, shape->columns);

	/* Succeeded: the manager runs. */
	return 0;
}

/*
 * Masks every manager interrupt.
 */
void
sdw_cdns_stop(
	struct sdw_cdns *cdns)
{
	/* Refuses a missing manager. */
	if (cdns == NULL)
		return;

	/* The caller must hold the bus lock. */
	ACE_ASSERT_HELD_VOID(cdns->bus_lock);

	/* Masks the manager causes and then the peripheral status changes. */
	cdns_base_write(cdns, SDW_CDNS_B_INTMASK, 0);
	cdns_base_write(cdns, SDW_CDNS_B_SLAVE_INTMASK0, 0);
	cdns_base_write(cdns, SDW_CDNS_B_SLAVE_INTMASK1, 0);
}

/*
 * Sends one batch of commands and collects the responses.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/cadence_master.c
 * (_cdns_xfer_msg, cdns_xfer_msg, cdns_read_response).  Linux waits for a
 * completion raised by an interrupt; this function polls the FIFO status
 * instead, with the same order as the polls of the hardware port helpers:
 * read, accept a match, and only when the deadline has passed read once more
 * before giving up.
 */
int
sdw_cdns_xfer(
	struct sdw_cdns *cdns,
	const uint32_t *words,
	unsigned count,
	uint32_t *responses)
{
	uint32_t status;
	uint32_t control;
	uint64_t started;
	uint64_t finished;
	unsigned avail;
	unsigned index;
	unsigned discarded;
	int error;

	/* Refuses a missing argument or a count that does not fit the FIFO. */
	if (cdns == NULL || words == NULL || responses == NULL ||
	    count == 0U || count > SDW_CDNS_BATCH_MAX)
		return EINVAL;

	/* The caller must hold the bus lock. */
	ACE_ASSERT_HELD(cdns->bus_lock);

	/*
	 * A response that is still waiting belongs to an earlier batch that
	 * timed out; it is read and thrown away so this batch does not take
	 * it for its own.
	 */
	status = cdns_base_read(cdns, SDW_CDNS_B_FIFOSTAT);
	avail = (unsigned)(status & SDW_CDNS_FIFOSTAT_AVAIL_MASK);
	if (avail != 0U) {
		discarded = cdns_discard(cdns, avail);
		cdns->stale_responses++;
		if (cdns_log_this(cdns->stale_responses) != 0)
			kern_logf("sdw: stale %u responses\n", discarded);
	}

	/*
	 * The watermark follows the batch length; it is written only when
	 * the length changes.
	 */
	if (cdns->fifo_level != count) {
		cdns_base_write(cdns, SDW_CDNS_B_FIFOLEVEL, count);
		cdns->fifo_level = count;
	}

	/* Writes the command words into the FIFO and starts the clock. */
	started = cdns->io->now_us(cdns->io->context);
	for (index = 0; index < count; index++)
		cdns_ip_write(cdns, SDW_CDNS_IP_FIFO(index), words[index]);

	/* Waits until a response has arrived for every command. */
	error = cdns_wait(cdns, SDW_CDNS_B_FIFOSTAT, SDW_CDNS_FIFOSTAT_AVAIL_MASK, count, 1,
			  ACE_IO_SPIN_BUDGET_DEFAULT_US, SDW_CDNS_BATCH_SPIN_STEP_US,
			  SDW_CDNS_BATCH_SLEEP_STEP_US, SDW_CDNS_BATCH_TIMEOUT_US,
			  &status);

	/*
	 * On a timeout the late responses are drained and both FIFOs are
	 * emptied, so nothing of this batch is read by the next one.
	 */
	if (error != 0) {
		avail = (unsigned)(status & SDW_CDNS_FIFOSTAT_AVAIL_MASK);
		(void)cdns_discard(cdns, avail);
		cdns->timeouts++;
		control = cdns_base_read(cdns, SDW_CDNS_B_CONTROL);
		cdns_base_write(cdns, SDW_CDNS_B_CONTROL,
				control | SDW_CDNS_B_CONTROL_CMD_RST);
		(void)cdns_commit(cdns);
		return ETIMEDOUT;
	}

	/* Reads the response of every command, in the order they were sent. */
	avail = (unsigned)(status & SDW_CDNS_FIFOSTAT_AVAIL_MASK);
	for (index = 0; index < count; index++)
		responses[index] = cdns_ip_read(cdns, SDW_CDNS_IP_FIFO(index));

	/* The status can run past the batch; the extra words are thrown away. */
	if (avail > count)
		(void)cdns_discard(cdns, avail - count);

	/* Logs the timing of the first batches, which tells how the status counts. */
	if (cdns->batches < SDW_CDNS_BATCH_LOG_MAX) {
		finished = cdns->io->now_us(cdns->io->context);
		kern_logf_debug(KERN_LOG_CLASS_AUDIO, "sdw: cmd batch %u words %u avail %u in %u us\n",
			  cdns->batches, count, avail,
			  (unsigned)(finished - started));
	}
	cdns->batches++;

	/* Succeeded: every command has its response. */
	return 0;
}

/*
 * Reads the status of every peripheral.
 */
uint32_t
sdw_cdns_slave_status(
	struct sdw_cdns *cdns)
{
	uint32_t status;

	/* Reports an empty status for a missing manager. */
	if (cdns == NULL)
		return 0;

	/* The caller must hold the bus lock. */
	if (mutex_owned(cdns->bus_lock) == 0) {
		kern_logf("ace: assert: lock not held at %s:%d\n", __FILE__, __LINE__);
		return 0;
	}

	/* Reads the two bits of state of every peripheral. */
	status = cdns_base_read(cdns, SDW_CDNS_B_SLAVE_STAT);

	/* Succeeded: the raw status word. */
	return status;
}

/*
 * Services the manager's interrupt causes.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/cadence_master.c
 * (sdw_cdns_irq, cdns_update_slave_status_work).  The status that is handed
 * on is the state read after the causes were cleared, not the events, so a
 * peripheral that went away and came back is seen as it is now.
 */
int
sdw_cdns_service(
	struct sdw_cdns *cdns,
	struct sdw_cdns_events *events)
{
	uint32_t intstat;
	uint32_t slave;
	uint32_t remaining;

	/* Refuses a missing argument. */
	if (cdns == NULL || events == NULL)
		return EINVAL;

	/* The caller must hold the bus lock. */
	ACE_ASSERT_HELD(cdns->bus_lock);

	/* Starts a report with nothing seen. */
	events->reserved = 0;
	events->intstat = 0;
	events->slave_status = 0;
	events->slave_event = 0;
	events->parity = 0;
	events->ctrl_clash = 0;
	events->data_clash = 0;

	/* Reads the causes; nothing pending ends the service. */
	intstat = cdns_base_read(cdns, SDW_CDNS_B_INTSTAT);
	events->intstat = intstat;
	if (intstat == 0U)
		return 0;

	/* Counts a parity error and logs the first of each run. */
	if ((intstat & SDW_CDNS_INT_PARITY) != 0U) {
		events->parity = 1;
		cdns->parity_errors++;
		if (cdns_log_this(cdns->parity_errors) != 0)
			kern_logf("sdw: parity error %u\n", cdns->parity_errors);
	}

	/* Counts a clash of the control word and logs the first of each run. */
	if ((intstat & SDW_CDNS_INT_CTRL_CLASH) != 0U) {
		events->ctrl_clash = 1;
		cdns->ctrl_clashes++;
		if (cdns_log_this(cdns->ctrl_clashes) != 0)
			kern_logf("sdw: control clash %u\n", cdns->ctrl_clashes);
	}

	/* Counts a clash of the data and logs the first of each run. */
	if ((intstat & SDW_CDNS_INT_DATA_CLASH) != 0U) {
		events->data_clash = 1;
		cdns->data_clashes++;
		if (cdns_log_this(cdns->data_clashes) != 0)
			kern_logf("sdw: data clash %u\n", cdns->data_clashes);
	}

	/*
	 * A peripheral status change: its cause is cleared first, then the
	 * per-peripheral causes, and only then is the status read, so a change
	 * that happens after the read raises the cause again.
	 */
	remaining = intstat;
	if ((intstat & SDW_CDNS_INT_SLAVE_MASK) != 0U) {
		cdns_base_write(cdns, SDW_CDNS_B_INTSTAT,
				intstat & SDW_CDNS_INT_SLAVE_MASK);

		slave = cdns_base_read(cdns, SDW_CDNS_B_SLAVE_INTSTAT0);
		cdns_base_write(cdns, SDW_CDNS_B_SLAVE_INTSTAT0, slave);
		slave = cdns_base_read(cdns, SDW_CDNS_B_SLAVE_INTSTAT1);
		cdns_base_write(cdns, SDW_CDNS_B_SLAVE_INTSTAT1, slave);

		events->slave_status = cdns_base_read(cdns, SDW_CDNS_B_SLAVE_STAT);
		events->slave_event = 1;

		/* The status cause is already cleared; it is not cleared twice. */
		remaining = intstat & ~SDW_CDNS_INT_SLAVE_MASK;
	}

	/* Clears the remaining causes, which need no action. */
	if (remaining != 0U)
		cdns_base_write(cdns, SDW_CDNS_B_INTSTAT, remaining);

	/* Succeeded: the causes are cleared and described. */
	return 0;
}

/*
 * Configures a manager data interface.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/cadence_master.c
 * (sdw_cdns_config_stream): the direction bit of the port control register is
 * changed alone, and the interface configuration register is written whole
 * with the soft reset bit, the channel mask and the port number.  The manager
 * port number is the interface number.
 */
int
sdw_cdns_pdi_config(
	struct sdw_cdns *cdns,
	unsigned pdi,
	unsigned channels,
	int capture)
{
	uint32_t direction;
	uint32_t mask;
	uint32_t value;

	/* Refuses a missing manager. */
	if (cdns == NULL)
		return EINVAL;

	/* The caller must hold the bus lock. */
	ACE_ASSERT_HELD(cdns->bus_lock);

	/* Refuses an interface the manager does not have. */
	if (pdi > SDW_CDNS_PORT_MAX)
		return EINVAL;

	/* Refuses a channel count the eight-bit channel mask cannot hold. */
	if (channels < 1U || channels > SDW_CDNS_CHANNELS_MAX)
		return EINVAL;

	/* Sets the direction of the interface: recording is data into the host. */
	direction = 0U;
	if (capture != 0)
		direction = SDW_CDNS_PORTCTRL_DIRN;
	cdns_base_update(cdns, SDW_CDNS_B_PORTCTRL(pdi), SDW_CDNS_PORTCTRL_DIRN, direction);

	/* Resets the interface and gives it its channels and its port. */
	mask = (uint32_t)((1U << channels) - 1U);
	value = SDW_CDNS_PDI_SOFT_RESET;
	value |= mask << SDW_CDNS_PDI_CHANNEL_SHIFT;
	value |= pdi;
	cdns_base_write(cdns, SDW_CDNS_B_PDI_CONFIG(pdi), value);

	/* Succeeded: the interface is configured. */
	return 0;
}

/*
 * Writes the transport parameters of a manager data port into one bank.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/cadence_master.c
 * (cdns_transport_params, cdns_port_params): the port's configuration word is
 * changed field by field, with the word length, the isochronous flow mode,
 * the normal data mode, one block group and one block per port; the sample
 * interval is written as the interval minus one; the offset register holds
 * the low byte of the offset and then the next byte; and the horizontal
 * control register holds the first column in the high nibble and the last
 * column in the low one.
 */
int
sdw_cdns_port_write(
	struct sdw_cdns *cdns,
	unsigned port,
	const struct sdw_dp_layout *layout,
	unsigned bank)
{
	uint32_t clear;
	uint32_t config;
	uint32_t offsets;
	uint32_t columns;

	/* Refuses a missing manager. */
	if (cdns == NULL)
		return EINVAL;

	/* The caller must hold the bus lock. */
	ACE_ASSERT_HELD(cdns->bus_lock);

	/* Refuses a port or a bank the manager does not have, and a missing layout. */
	if (port > SDW_CDNS_PORT_MAX)
		return EINVAL;
	if (bank > 1U)
		return EINVAL;
	if (layout == NULL)
		return EINVAL;

	/* Refuses a layout whose fields do not fit their registers. */
	if (layout->bits < 1U || layout->bits > SDW_CDNS_WORD_LENGTH_MAX)
		return EINVAL;
	if (layout->sample_interval < 1U || layout->sample_interval > SDW_CDNS_SAMPLE_INTERVAL_MAX)
		return EINVAL;
	if (layout->hstart > SDW_CDNS_COLUMN_MAX || layout->hstop > SDW_CDNS_COLUMN_MAX)
		return EINVAL;
	if (layout->hstart > layout->hstop)
		return EINVAL;
	if (layout->offset > SDW_CDNS_OFFSET_MAX)
		return EINVAL;

	/*
	 * Sets the word length, isochronous flow, normal data mode, one block
	 * group and one block per port, and keeps every other bit of the word.
	 */
	clear = SDW_CDNS_DP_CONFIG_FLOW_MASK | SDW_CDNS_DP_CONFIG_DAT_MASK;
	clear |= SDW_CDNS_DP_CONFIG_WL_MASK | SDW_CDNS_DP_CONFIG_BGC_MASK;
	clear |= SDW_CDNS_DP_CONFIG_BPM;
	config = (layout->bits - 1U) << SDW_CDNS_DP_CONFIG_WL_SHIFT;
	cdns_base_update(cdns, SDW_CDNS_B_DP_CONFIG(port, bank), clear, config);

	/* Sets how many bit slots lie between two samples. */
	cdns_base_write(cdns, SDW_CDNS_B_DP_SAMPLE_CTRL(port, bank), layout->sample_interval - 1U);

	/* Sets where in the block the port's first bit lies. */
	offsets = layout->offset & SDW_CDNS_DP_OFFSET1_MASK;
	offsets |= layout->offset & SDW_CDNS_DP_OFFSET2_MASK;
	cdns_base_write(cdns, SDW_CDNS_B_DP_OFFSET_CTRL(port, bank), offsets);

	/* Sets the first and the last column of the block. */
	columns = layout->hstart << SDW_CDNS_DP_HCTRL_START_SHIFT;
	columns |= layout->hstop;
	cdns_base_write(cdns, SDW_CDNS_B_DP_HCTRL(port, bank), columns);

	/* Succeeded: the bank holds the port's transport parameters. */
	return 0;
}

/*
 * Writes the channel enable mask of a manager data port into one bank.
 */
void
sdw_cdns_channel_enable(
	struct sdw_cdns *cdns,
	unsigned port,
	unsigned bank,
	uint8_t channel_mask)
{
	/* Refuses a missing manager. */
	if (cdns == NULL)
		return;

	/* The caller must hold the bus lock. */
	ACE_ASSERT_HELD_VOID(cdns->bus_lock);

	/* Ignores a port or a bank the manager does not have. */
	if (port > SDW_CDNS_PORT_MAX)
		return;
	if (bank > 1U)
		return;

	/* Writes the channels that carry data; zero turns the port off. */
	cdns_base_write(cdns, SDW_CDNS_B_DP_CH_EN(port, bank), channel_mask);
}

/*
 * Reads which register bank is active.
 */
unsigned
sdw_cdns_active_bank(
	struct sdw_cdns *cdns)
{
	uint32_t status;

	/* Reports bank 0 for a missing manager. */
	if (cdns == NULL)
		return 0;

	/* The caller must hold the bus lock. */
	if (mutex_owned(cdns->bus_lock) == 0) {
		kern_logf("ace: assert: lock not held at %s:%d\n", __FILE__, __LINE__);
		return 0;
	}

	/* Reads the manager's status, which carries the active bank. */
	status = cdns_base_read(cdns, SDW_CDNS_B_STAT);

	/* Reports bank 1 when the bank bit is set. */
	if ((status & SDW_CDNS_STAT_ACTIVE_BANK) != 0U)
		return 1;

	/* Reports bank 0 when the bank bit is clear. */
	return 0;
}

/*
 * Reads a register of the base space.
 */
static uint32_t
cdns_base_read(
	struct sdw_cdns *cdns,
	uint32_t offset)
{
	uint32_t value;

	/* Reads the register at its place in the window. */
	value = cdns->io->read32(cdns->io->context, cdns->base + offset);

	/* Reports the register's value. */
	return value;
}

/*
 * Writes a register of the base space.
 */
static void
cdns_base_write(
	struct sdw_cdns *cdns,
	uint32_t offset,
	uint32_t value)
{
	/* Writes the register at its place in the window. */
	cdns->io->write32(cdns->io->context, cdns->base + offset, value);
}

/*
 * Clears and then sets bits of a register of the base space, keeping the rest.
 */
static void
cdns_base_update(
	struct sdw_cdns *cdns,
	uint32_t offset,
	uint32_t clear,
	uint32_t set)
{
	uint32_t value;

	/* Reads the register, changes only the requested bits, writes it back. */
	value = cdns_base_read(cdns, offset);
	value &= ~clear;
	value |= set;
	cdns_base_write(cdns, offset, value);
}

/*
 * Reads a register of the IP space.
 */
static uint32_t
cdns_ip_read(
	struct sdw_cdns *cdns,
	uint32_t offset)
{
	uint32_t value;

	/* Reads the register at its place in the IP space. */
	value = cdns->io->read32(cdns->io->context,
				 cdns->base + SDW_CDNS_IP_BASE + offset);

	/* Reports the register's value. */
	return value;
}

/*
 * Writes a register of the IP space.
 */
static void
cdns_ip_write(
	struct sdw_cdns *cdns,
	uint32_t offset,
	uint32_t value)
{
	/* Writes the register at its place in the IP space. */
	cdns->io->write32(cdns->io->context,
			  cdns->base + SDW_CDNS_IP_BASE + offset, value);
}

/*
 * Clears and then sets bits of a register of the IP space, keeping the rest.
 */
static void
cdns_ip_update(
	struct sdw_cdns *cdns,
	uint32_t offset,
	uint32_t clear,
	uint32_t set)
{
	uint32_t value;

	/* Reads the register, changes only the requested bits, writes it back. */
	value = cdns_ip_read(cdns, offset);
	value &= ~clear;
	value |= set;
	cdns_ip_write(cdns, offset, value);
}

/*
 * Waits until a register of the base space reaches the wanted value.
 *
 * The order is the one the ace_io polls use: read the register, accept a
 * match, and only when the deadline has passed read once more and accept a
 * match before reporting a timeout.  This one is private because the batch
 * wait compares with "at least" where the ace_io polls compare for equality.  A sleep can step far past a
 * short deadline, so checking the clock before the read would report a
 * timeout for a condition that was already satisfied.  The wait is a busy
 * wait in steps of spin_step_us while less than spin_budget_us has passed
 * and a sleep of sleep_step_us after that.  When at_least is nonzero the
 * masked value matches when it is not below want, otherwise when it equals
 * want.  The last masked value read is stored in observed.
 */
static int
cdns_wait(
	struct sdw_cdns *cdns,
	uint32_t offset,
	uint32_t mask,
	uint32_t want,
	int at_least,
	unsigned spin_budget_us,
	unsigned spin_step_us,
	unsigned sleep_step_us,
	unsigned timeout_us,
	uint32_t *observed)
{
	uint64_t started;
	uint64_t elapsed;
	uint32_t value;
	int matched;

	/* Remembers when the wait started. */
	started = cdns->io->now_us(cdns->io->context);

	/* Reads until the value matches or the deadline has passed. */
	for (;;) {
		value = cdns_base_read(cdns, offset) & mask;
		*observed = value;

		/* A match ends the wait at once. */
		matched = 0;
		if (at_least != 0 && value >= want)
			matched = 1;
		if (at_least == 0 && value == want)
			matched = 1;
		if (matched != 0)
			return 0;

		/*
		 * Once the deadline has passed the register is read one more
		 * time, because the time that passed during the last sleep may
		 * have been the time the condition needed.
		 */
		elapsed = cdns->io->now_us(cdns->io->context) - started;
		if (elapsed >= timeout_us) {
			value = cdns_base_read(cdns, offset) & mask;
			*observed = value;
			if (at_least != 0 && value >= want)
				return 0;
			if (at_least == 0 && value == want)
				return 0;

			/* The condition did not come in time. */
			return ETIMEDOUT;
		}

		/* Waits a little before reading again. */
		if (elapsed < spin_budget_us)
			cdns->io->spin_us(cdns->io->context, spin_step_us);
		else
			cdns->io->sleep_us(cdns->io->context, sleep_step_us);
	}
}

/*
 * Commits the configuration written so far and waits for the commit to end.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/cadence_master.c
 * (cdns_config_update): the update bit is written and then reads back as 0
 * when the manager has taken the new configuration.
 */
static int
cdns_commit(
	struct sdw_cdns *cdns)
{
	uint32_t observed;
	int error;

	/* Asks the manager to take the configuration. */
	cdns_base_write(cdns, SDW_CDNS_B_CONFIG_UPDATE, SDW_CDNS_CONFIG_UPDATE_GO);

	/* Waits for the update bit to clear by itself. */
	error = cdns_wait(cdns, SDW_CDNS_B_CONFIG_UPDATE, SDW_CDNS_CONFIG_UPDATE_GO, 0, 0,
			  0, 0, SDW_CDNS_UPDATE_INTERVAL_US, SDW_CDNS_UPDATE_TIMEOUT_US,
			  &observed);
	if (error != 0)
		return error;

	/* Succeeded: the manager took the configuration. */
	return 0;
}

/*
 * Derives the register values of a frame shape, or refuses the shape.
 *
 * The divider is the bus clock source over the clock the frame needs, less
 * one; the frame shape register holds the row and column indices; the sync
 * period is the number of frames between two sync points.
 */
static int
cdns_shape_derive(
	const struct sdw_bus_shape *shape,
	uint32_t *divider,
	uint32_t *frame_shape,
	uint32_t *ssp_interval)
{
	uint64_t source;
	uint64_t frame_bits;
	unsigned column_index;

	/* Refuses a frame with a row count the table has no index for. */
	if (shape->rows != SDW_CDNS_ROWS)
		return EINVAL;

	/* Refuses a column count that is odd, zero or beyond the table. */
	if (shape->columns == 0U || shape->columns > SDW_CDNS_COLUMNS_MAX)
		return EINVAL;
	if ((shape->columns & 1U) != 0U)
		return EINVAL;

	/* Refuses a frame rate that is not a whole number of sync periods. */
	if (shape->frame_rate_hz == 0U)
		return EINVAL;
	if ((shape->frame_rate_hz % SDW_CDNS_SYNC_HZ) != 0U)
		return EINVAL;

	/* Refuses a bus clock that is not what the frame needs. */
	frame_bits = (uint64_t)shape->rows * shape->columns * shape->frame_rate_hz;
	if (frame_bits != (uint64_t)shape->clock_hz)
		return EINVAL;

	/* Refuses a clock source that does not divide into the bus clock. */
	if (shape->mclk_hz == 0U)
		return EINVAL;
	source = (uint64_t)shape->mclk_hz * 2U;
	if (source < (uint64_t)shape->clock_hz)
		return EINVAL;
	if ((source % shape->clock_hz) != 0U)
		return EINVAL;
	if ((source / shape->clock_hz) - 1U > SDW_CDNS_CLK_MCLKD_MASK)
		return EINVAL;

	/* Computes the divider, the frame shape and the sync period. */
	column_index = shape->columns / 2U - 1U;
	*divider = (uint32_t)(source / shape->clock_hz) - 1U;
	*frame_shape = (SDW_CDNS_ROW_INDEX << SDW_CDNS_FRAME_ROW_SHIFT) | column_index;
	*ssp_interval = shape->frame_rate_hz / SDW_CDNS_SYNC_HZ;

	/* Succeeded: the shape is supported. */
	return 0;
}

/*
 * Checks that the bits that clear themselves have done so.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/cadence_master.c
 * (sdw_cdns_check_self_clearing_bits).  A bit that stayed set is reported in
 * one word: the bits of the control register keep their places, the soft
 * reset bit of the IP control register is reported as 0x20 (a bit the base
 * control register does not use) and the update bit as 0x01 (likewise).
 */
static void
cdns_check_self_clearing(
	struct sdw_cdns *cdns)
{
	uint32_t ip_control;
	uint32_t control;
	uint32_t update;
	uint32_t stuck;

	/* Reads the three registers whose bits clear themselves. */
	ip_control = cdns_ip_read(cdns, SDW_CDNS_IP_CONTROL);
	control = cdns_base_read(cdns, SDW_CDNS_B_CONTROL);
	update = cdns_base_read(cdns, SDW_CDNS_B_CONFIG_UPDATE);

	/* Collects the bits that are still set. */
	stuck = 0;
	if ((ip_control & SDW_CDNS_IP_CONTROL_SW_RST) != 0U)
		stuck |= SDW_CDNS_IP_CONTROL_SW_RST;
	stuck |= control & (SDW_CDNS_B_CONTROL_CMD_RST |
			    SDW_CDNS_B_CONTROL_SOFT_RST |
			    SDW_CDNS_B_CONTROL_CLK_STOP_CLR);
	if ((update & SDW_CDNS_CONFIG_UPDATE_GO) != 0U)
		stuck |= SDW_CDNS_CONFIG_UPDATE_GO;

	/* Reports what stayed set. */
	if (stuck != 0U)
		kern_logf("sdw: link %u reset bits %#x\n", cdns->link, (unsigned)stuck);
}

/*
 * Reads and throws away response words that are waiting in the FIFO.
 *
 * At most the most the FIFO can hold are read, however large the status was.
 * Returns how many words were read.
 */
static unsigned
cdns_discard(
	struct sdw_cdns *cdns,
	unsigned avail)
{
	unsigned index;
	unsigned total;

	/* Bounds the work by what the FIFO can hold. */
	total = avail;
	if (total > SDW_CDNS_RESPONSES_MAX)
		total = SDW_CDNS_RESPONSES_MAX;

	/* Reads each waiting word and drops it. */
	for (index = 0; index < total; index++)
		(void)cdns_ip_read(cdns, SDW_CDNS_IP_FIFO(index));

	/* Reports how many words were thrown away. */
	return total;
}

/*
 * Tells whether the nth event of a kind is to be logged.
 *
 * Only the first, second, fourth, eighth and so on are, so a storm of one
 * kind fills the log with a few lines.
 */
static int
cdns_log_this(
	unsigned count)
{
	/* The count is a power of two exactly when clearing its low bit gives 0. */
	if (count == 0U)
		return 0;
	if ((count & (count - 1U)) == 0U)
		return 1;

	/* Not logged. */
	return 0;
}
