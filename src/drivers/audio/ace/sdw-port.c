/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SoundWire data ports of the Intel ACE audio driver.
 *
 * The module keeps a mirror of what the driver wants each pair of ports to be
 * doing and writes it to the hardware through a bank switch: the registers of
 * the inactive bank are written first, then one broadcast write of the frame
 * control register makes that bank the active one on the manager and on every
 * peripheral at the same moment.  Every operation holds the bus lock, uses
 * only the lock-held entry points of the bus and never rolls the mirror back
 * when a write fails: a port that was asked to stop must stay stopped.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "ace-internal.h"
#include "ace-regs.h"
#include "sdw-bus-locked.h"

/*
 * The states of one pair of ports in the mirror.
 */
#define SDW_PORT_IDLE			0U
#define SDW_PORT_PREPARED		1U
#define SDW_PORT_ENABLED		2U

/*
 * The device number of the one peripheral on the bus.
 */
#define SDW_PORT_PERIPHERAL		1U

/*
 * The registers of the data ports of a peripheral.  The block of port n
 * starts at 0x100 times n; the registers of the second bank lie 0x10 above
 * those of the first.
 *
 * Value(s) referenced: Linux 7.1 include/linux/soundwire/sdw_registers.h
 * (SDW_DPN_SIZE, SDW_DPN_PORTCTRL, SDW_DPN_BLOCKCTRL1, SDW_DPN_PREPARESTATUS,
 * SDW_DPN_PREPARECTRL, SDW_DPN_PORTCTRL_FLOWMODE, SDW_DPN_PORTCTRL_DATAMODE,
 * SDW_DPN_CHANNELEN_B0, SDW_DPN_CHANNELEN_B1, SDW_DPN_SAMPLECTRL1_B0,
 * SDW_DPN_SAMPLECTRL1_B1, SDW_DPN_SAMPLECTRL2_B0, SDW_DPN_SAMPLECTRL2_B1,
 * SDW_DPN_OFFSETCTRL1_B0, SDW_DPN_OFFSETCTRL1_B1, SDW_DPN_OFFSETCTRL2_B0,
 * SDW_DPN_OFFSETCTRL2_B1, SDW_DPN_HCTRL_B0, SDW_DPN_HCTRL_B1,
 * SDW_DPN_BLOCKCTRL3_B0, SDW_DPN_BLOCKCTRL3_B1).
 */
#define SDW_PORT_BLOCK_SIZE		0x100U
#define SDW_PORT_BANK_STRIDE		0x10U
#define SDW_PORT_REG_PORTCTRL		0x02U
#define SDW_PORT_REG_BLOCKCTRL1		0x03U
#define SDW_PORT_REG_PREPARESTATUS	0x04U
#define SDW_PORT_REG_PREPARECTRL	0x05U
#define SDW_PORT_REG_CHANNELEN		0x20U
#define SDW_PORT_REG_SAMPLECTRL1	0x22U
#define SDW_PORT_REG_SAMPLECTRL2	0x23U
#define SDW_PORT_REG_OFFSETCTRL1	0x24U
#define SDW_PORT_REG_OFFSETCTRL2	0x25U
#define SDW_PORT_REG_HCTRL		0x26U
#define SDW_PORT_REG_BLOCKCTRL3		0x27U
#define SDW_PORT_PORTCTRL_MODES		0x0FU
#define SDW_PORT_HCTRL_START_SHIFT	4U

/*
 * The address of a register of port n in bank b of a peripheral.
 *
 * The registers that exist once, not once per bank, are given bank 0.
 */
#define SDW_PORT_REGISTER(port, reg, bank)				\
	(SDW_PORT_BLOCK_SIZE * (port) + (reg) + SDW_PORT_BANK_STRIDE * (bank))

/*
 * How the channel preparation is awaited: the status is read every
 * millisecond for 100 ms, and then once more.
 */
#define SDW_PORT_PREPARE_STEP_US	1000U
#define SDW_PORT_PREPARE_TIMEOUT_US	100000U

/*
 * How the bank switch is confirmed: the active bank of the manager is read
 * up to 21 times, 50 microseconds apart, which takes about a millisecond.
 */
#define SDW_PORT_BANK_STEP_US		50U
#define SDW_PORT_BANK_POLLS		20U

/*
 * What a bank switch writes into the frame control register: the index of
 * the 50-row frame in the row table, in bits 7:3, and the index of the column
 * count in bits 2:0, which is the number of columns divided by two, minus one.
 *
 * Value(s) referenced: Linux 7.1 drivers/soundwire/stream.c (the row table
 * sdw_rows, which has 50 rows at index 1, and sdw_bank_switch, which writes
 * the row index in bits 7:3 and the column index in bits 2:0).
 */
#define SDW_PORT_ROW_INDEX		1U
#define SDW_PORT_ROW_SHIFT		3U
#define SDW_PORT_ROWS			50U
#define SDW_PORT_COLUMNS_MAX		16U

/*
 * The limits of the layouts the module accepts, so that every field fits the
 * registers it is written to.
 */
#define SDW_PORT_NUMBER_MAX		14U
#define SDW_PORT_CHANNELS_MAX		8U
#define SDW_PORT_BITS_MAX		32U
#define SDW_PORT_COLUMN_MAX		15U
#define SDW_PORT_OFFSET_MAX		0xFFFFU
#define SDW_PORT_INTERVAL_MAX		0x10000U

/* Forward declarations of the static functions. */
static unsigned port_index(int capture);
static int port_layout_sound(const struct sdw_dp_layout *layout);
static int port_started(const struct sdw_ports *ports);
static int port_peripheral_usable(struct sdw_ports *ports);
static uint8_t port_channel_mask(const struct sdw_dp_layout *layout);
static int port_clock_scale(const struct sdw_bus_shape *shape, uint8_t *scale);
static int port_frame_value(const struct sdw_bus_shape *shape, uint8_t *value);
static int port_sync(struct sdw_ports *ports, int align);
static int port_write_peripheral_fixed(struct sdw_ports *ports, const struct sdw_dp_layout *layout);
static int port_write_peripheral_bank(struct sdw_ports *ports, const struct sdw_dp_layout *layout, unsigned bank);
static int port_write_bank(struct sdw_ports *ports, unsigned bank);
static int port_program_next(struct sdw_ports *ports);
static int port_zero_stream(struct sdw_ports *ports, unsigned index, unsigned bank);
static void port_confirm_bank(struct sdw_ports *ports, unsigned old_bank);
static int port_switch(struct sdw_ports *ports, int *switched);
static int port_channel_prepare(struct sdw_ports *ports, const struct sdw_dp_layout *layout, int prepare);
static int port_prepare_steps(struct sdw_ports *ports, unsigned index);
static int port_prepare_locked(struct sdw_ports *ports, unsigned index);
static int port_enable_locked(struct sdw_ports *ports, unsigned index);
static int port_disable_locked(struct sdw_ports *ports, unsigned index);
static int port_deprepare_locked(struct sdw_ports *ports, unsigned index);
static int port_realign_locked(struct sdw_ports *ports);

/*
 * Initialises the mirror with the fixed layouts.
 */
int
sdw_port_init(
	struct sdw_ports *ports,
	struct sdw_bus *bus,
	const struct sdw_dp_layout *play,
	const struct sdw_dp_layout *capture)
{
	int sound;

	/* Refuses a missing argument. */
	if (ports == NULL || bus == NULL || play == NULL || capture == NULL)
		return EINVAL;

	/* Refuses layouts that are not what each direction needs. */
	if (play->capture != 0)
		return EINVAL;
	if (capture->capture == 0)
		return EINVAL;

	/* Refuses a layout whose fields do not fit the registers. */
	sound = port_layout_sound(play);
	if (sound != 0)
		return sound;
	sound = port_layout_sound(capture);
	if (sound != 0)
		return sound;

	/* Refuses two layouts that use the same data port on either side. */
	if (play->manager_port == capture->manager_port)
		return EINVAL;
	if (play->peripheral_port == capture->peripheral_port)
		return EINVAL;

	/*
	 * Remembers the layouts and starts with both pairs idle.  Bank 0 is
	 * where the manager and the peripheral start; the epoch of zero is
	 * older than any epoch of a started bus, so the first operation
	 * brings the banks into step.
	 */
	ports->bus = bus;
	ports->layout[0] = *play;
	ports->layout[1] = *capture;
	ports->state[0] = SDW_PORT_IDLE;
	ports->state[1] = SDW_PORT_IDLE;
	ports->curr = 0;
	ports->epoch = 0;

	/* Succeeded: the mirror is ready. */
	return 0;
}

/*
 * Prepares the ports of one direction.
 */
int
sdw_port_prepare(
	struct sdw_ports *ports,
	int capture)
{
	int error;

	/* Refuses a missing mirror. */
	if (ports == NULL)
		return EINVAL;

	/* Prepares the pair under the bus lock. */
	sdw_bus_lock(ports->bus);

	error = port_prepare_locked(ports, port_index(capture));

	sdw_bus_unlock(ports->bus);

	/* Reports why the pair could not be prepared. */
	if (error != 0)
		return error;

	/* Succeeded: the pair is prepared. */
	return 0;
}

/*
 * Enables the ports of one direction.
 */
int
sdw_port_enable(
	struct sdw_ports *ports,
	int capture)
{
	int error;

	/* Refuses a missing mirror. */
	if (ports == NULL)
		return EINVAL;

	/* Enables the pair under the bus lock. */
	sdw_bus_lock(ports->bus);

	error = port_enable_locked(ports, port_index(capture));

	sdw_bus_unlock(ports->bus);

	/* Reports why the pair could not be enabled. */
	if (error != 0)
		return error;

	/* Succeeded: the pair is enabled. */
	return 0;
}

/*
 * Disables the ports of one direction, as far as the hardware allows.
 */
int
sdw_port_disable(
	struct sdw_ports *ports,
	int capture)
{
	int error;

	/* Refuses a missing mirror. */
	if (ports == NULL)
		return EINVAL;

	/* Disables the pair under the bus lock. */
	sdw_bus_lock(ports->bus);

	error = port_disable_locked(ports, port_index(capture));

	sdw_bus_unlock(ports->bus);

	/* Reports the first error the hardware gave, which the caller only logs. */
	if (error != 0)
		return error;

	/* Succeeded: the pair is disabled in the mirror and on the hardware. */
	return 0;
}

/*
 * Releases the ports of one direction, as far as the hardware allows.
 */
int
sdw_port_deprepare(
	struct sdw_ports *ports,
	int capture)
{
	int error;

	/* Refuses a missing mirror. */
	if (ports == NULL)
		return EINVAL;

	/* Releases the pair under the bus lock. */
	sdw_bus_lock(ports->bus);

	error = port_deprepare_locked(ports, port_index(capture));

	sdw_bus_unlock(ports->bus);

	/* Reports the first error the hardware gave, which the caller only logs. */
	if (error != 0)
		return error;

	/* Succeeded: the pair is idle in the mirror and on the hardware. */
	return 0;
}

/*
 * Brings the banks of the manager and the peripheral back into step.
 */
int
sdw_port_realign(
	struct sdw_ports *ports)
{
	int error;

	/* Refuses a missing mirror. */
	if (ports == NULL)
		return EINVAL;

	/* Realigns the banks under the bus lock. */
	sdw_bus_lock(ports->bus);

	error = port_started(ports);
	if (error == 0)
		error = port_realign_locked(ports);

	sdw_bus_unlock(ports->bus);

	/* Reports why the banks could not be brought into step. */
	if (error != 0)
		return error;

	/* Succeeded: both sides are on bank 0 and every channel is off. */
	return 0;
}

/*
 * Chooses the pair of one direction: 0 for playback, 1 for recording.
 */
static unsigned
port_index(
	int capture)
{
	/* A nonzero direction is the recording pair. */
	if (capture != 0)
		return 1;

	/* Anything else is the playback pair. */
	return 0;
}

/*
 * Tells whether the fields of a layout fit the registers they are written to.
 */
static int
port_layout_sound(
	const struct sdw_dp_layout *layout)
{
	/* Refuses data port numbers that the ports do not have. */
	if (layout->manager_port < 1U || layout->manager_port > SDW_PORT_NUMBER_MAX)
		return EINVAL;
	if (layout->peripheral_port < 1U || layout->peripheral_port > SDW_PORT_NUMBER_MAX)
		return EINVAL;

	/* Refuses a sample that the channel mask or the word length cannot hold. */
	if (layout->channels < 1U || layout->channels > SDW_PORT_CHANNELS_MAX)
		return EINVAL;
	if (layout->bits < 1U || layout->bits > SDW_PORT_BITS_MAX)
		return EINVAL;

	/* Refuses columns, an offset or an interval that do not fit. */
	if (layout->hstart < 1U || layout->hstart > layout->hstop)
		return EINVAL;
	if (layout->hstop > SDW_PORT_COLUMN_MAX)
		return EINVAL;
	if (layout->offset < 1U || layout->offset > SDW_PORT_OFFSET_MAX)
		return EINVAL;
	if (layout->sample_interval < 1U || layout->sample_interval > SDW_PORT_INTERVAL_MAX)
		return EINVAL;

	/* Succeeded: every field fits. */
	return 0;
}

/*
 * Refuses to touch a manager that is not running.
 */
static int
port_started(
	const struct sdw_ports *ports)
{
	/* A stopped manager is not talked to. */
	if (ports->bus->started == 0)
		return EINVAL;

	/* Succeeded: the manager runs. */
	return 0;
}

/*
 * Tells whether the peripheral is attached and initialised.
 *
 * Procedure referenced: Linux 7.2 drivers/soundwire/stream.c
 * (sdw_program_params): a peripheral that is not attached is left out of the
 * programming of a bank switch.  A peripheral that is asking for service is
 * attached and initialised, so it is written to as well.
 */
static int
port_peripheral_usable(
	struct sdw_ports *ports)
{
	enum sdw_dev_state state;

	/* Reads what the bus knows of the peripheral. */
	state = sdw_bus_dev_state_locked(ports->bus, SDW_PORT_PERIPHERAL);

	/* An initialised peripheral takes the writes. */
	if (state == SDW_DEV_INITIALIZED)
		return 1;
	if (state == SDW_DEV_ALERT)
		return 1;

	/* A peripheral that is not initialised is left out. */
	return 0;
}

/*
 * The mask with one bit for each channel of the layout.
 */
static uint8_t
port_channel_mask(
	const struct sdw_dp_layout *layout)
{
	uint32_t mask;

	/* One bit for each channel, which is at most eight. */
	mask = (1U << layout->channels) - 1U;

	/* Reports the mask. */
	return (uint8_t)mask;
}

/*
 * Works out the clock scale the peripheral keeps for each bank.
 *
 * It is the value the enumeration wrote to both banks: the standard source
 * clock that the controller's clock divides, over the bus clock, which is half
 * the bit rate of the frame, as a power of two up to 64 written as its
 * exponent plus one.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/bus.c
 * (sdw_slave_get_scale_index).
 */
static int
port_clock_scale(
	const struct sdw_bus_shape *shape,
	uint8_t *scale)
{
	uint32_t source;
	uint32_t clock;
	uint32_t ratio;
	unsigned index;

	/* A controller clock of zero has no source. */
	if (shape->mclk_hz == 0U)
		return EINVAL;

	/* Picks the standard source clock that the controller's clock divides. */
	if ((19200000U % shape->mclk_hz) == 0U) {
		source = 19200000U;
	} else if ((22579200U % shape->mclk_hz) == 0U) {
		source = 22579200U;
	} else if ((24576000U % shape->mclk_hz) == 0U) {
		source = 24576000U;
	} else if ((32000000U % shape->mclk_hz) == 0U) {
		source = 32000000U;
	} else if ((96000000U % shape->mclk_hz) == 0U) {
		source = 24000000U;
	} else {
		return EINVAL;
	}

	/* The clock on the wire is half the bit rate of the frame. */
	clock = shape->clock_hz / 2U;
	if (clock == 0U)
		return EINVAL;

	/* The source must be a whole number of bus clocks. */
	if ((source % clock) != 0U)
		return EINVAL;
	ratio = source / clock;

	/* The scale is the exponent plus one of a power of two up to 64. */
	for (index = 0;
	     index <= SDW_PR_SCALE_INDEX_MAX;
	     index++) {
		if (ratio == (1U << index)) {
			*scale = (uint8_t)(index + 1U);
			return 0;
		}
	}

	/* A ratio that is not a power of two up to 64 has no register value. */
	return EINVAL;
}

/*
 * Works out the value of the frame control register that a bank switch writes.
 */
static int
port_frame_value(
	const struct sdw_bus_shape *shape,
	uint8_t *value)
{
	unsigned column_index;

	/* Only the 50-row frame has a row index here. */
	if (shape->rows != SDW_PORT_ROWS)
		return EINVAL;

	/* Refuses a column count that has no index. */
	if (shape->columns < 2U || shape->columns > SDW_PORT_COLUMNS_MAX)
		return EINVAL;
	if ((shape->columns & 1U) != 0U)
		return EINVAL;

	/* The column index is the number of columns over two, minus one. */
	column_index = shape->columns / 2U - 1U;
	*value = (uint8_t)((SDW_PORT_ROW_INDEX << SDW_PORT_ROW_SHIFT) | column_index);

	/* Succeeded: the value is worked out. */
	return 0;
}

/*
 * Forgets the mirror when the bus says it is stale, and optionally brings the
 * banks back into step.
 *
 * A change of the bus epoch means a peripheral came or went or the manager
 * restarted, so no pair is known to be prepared any more.  With align set the
 * banks are put right at once; without it only the mirror is reset and the
 * epoch stays unseen, so the next operation that aligns does the work.
 */
static int
port_sync(
	struct sdw_ports *ports,
	int align)
{
	unsigned epoch;
	int error;

	/* Reads the epoch the bus is at now. */
	epoch = sdw_bus_epoch_locked(ports->bus);

	/* Nothing changed since the mirror was last aligned. */
	if (epoch == ports->epoch)
		return 0;

	/* Forgets which pairs were prepared or enabled. */
	ports->state[0] = SDW_PORT_IDLE;
	ports->state[1] = SDW_PORT_IDLE;

	/* An operation that cannot use a realignment leaves it for the next one. */
	if (align == 0)
		return 0;

	/* Puts both sides on bank 0 with every channel off. */
	error = port_realign_locked(ports);
	if (error != 0)
		return error;

	/* Succeeded: the mirror matches the hardware again. */
	return 0;
}

/*
 * Writes the registers of a peripheral port that do not belong to a bank.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/stream.c
 * (sdw_program_slave_port_params): the data mode and the flow mode of the port
 * control register are changed alone, and the block control register holds
 * the word length minus one.
 */
static int
port_write_peripheral_fixed(
	struct sdw_ports *ports,
	const struct sdw_dp_layout *layout)
{
	uint8_t control;
	int error;

	/* Reads the port control register to keep the bits that are not modes. */
	error = sdw_bus_read8_locked(ports->bus, SDW_PORT_PERIPHERAL,
				     SDW_PORT_REGISTER(layout->peripheral_port, SDW_PORT_REG_PORTCTRL, 0U),
				     &control);
	if (error != 0)
		return error;

	/* Selects the isochronous flow and the normal data mode. */
	control = (uint8_t)(control & ~SDW_PORT_PORTCTRL_MODES);
	error = sdw_bus_write8_locked(ports->bus, SDW_PORT_PERIPHERAL,
				      SDW_PORT_REGISTER(layout->peripheral_port, SDW_PORT_REG_PORTCTRL, 0U),
				      control);
	if (error != 0)
		return error;

	/* Sets the length of a sample word. */
	error = sdw_bus_write8_locked(ports->bus, SDW_PORT_PERIPHERAL,
				      SDW_PORT_REGISTER(layout->peripheral_port, SDW_PORT_REG_BLOCKCTRL1, 0U),
				      (uint8_t)(layout->bits - 1U));
	if (error != 0)
		return error;

	/* Succeeded: the port's fixed registers are written. */
	return 0;
}

/*
 * Writes the transport parameters of a peripheral port into one bank.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/stream.c
 * (_sdw_program_slave_port_params, sdw_program_slave_port_params): the sample
 * interval minus one in two bytes, the offset in two bytes, the first and last
 * column in one byte and the block packing mode.  The lane control and the
 * second block control registers are not written, because the peripheral has
 * no lane control and no block group.
 */
static int
port_write_peripheral_bank(
	struct sdw_ports *ports,
	const struct sdw_dp_layout *layout,
	unsigned bank)
{
	unsigned port;
	unsigned interval;
	unsigned columns;
	int error;

	/* The registers of the port in this bank are in the port's block. */
	port = layout->peripheral_port;
	interval = layout->sample_interval - 1U;
	columns = (layout->hstart << SDW_PORT_HCTRL_START_SHIFT) | layout->hstop;

	/* Sets the low byte of the sample interval. */
	error = sdw_bus_write8_locked(ports->bus, SDW_PORT_PERIPHERAL,
				      SDW_PORT_REGISTER(port, SDW_PORT_REG_SAMPLECTRL1, bank),
				      (uint8_t)(interval & 0xFFU));
	if (error != 0)
		return error;

	/* Sets the high byte of the sample interval. */
	error = sdw_bus_write8_locked(ports->bus, SDW_PORT_PERIPHERAL,
				      SDW_PORT_REGISTER(port, SDW_PORT_REG_SAMPLECTRL2, bank),
				      (uint8_t)((interval >> 8) & 0xFFU));
	if (error != 0)
		return error;

	/* Sets the low byte of the offset of the port's first bit. */
	error = sdw_bus_write8_locked(ports->bus, SDW_PORT_PERIPHERAL,
				      SDW_PORT_REGISTER(port, SDW_PORT_REG_OFFSETCTRL1, bank),
				      (uint8_t)(layout->offset & 0xFFU));
	if (error != 0)
		return error;

	/* Sets the high byte of the offset. */
	error = sdw_bus_write8_locked(ports->bus, SDW_PORT_PERIPHERAL,
				      SDW_PORT_REGISTER(port, SDW_PORT_REG_OFFSETCTRL2, bank),
				      (uint8_t)((layout->offset >> 8) & 0xFFU));
	if (error != 0)
		return error;

	/* Sets the first and the last column of the block. */
	error = sdw_bus_write8_locked(ports->bus, SDW_PORT_PERIPHERAL,
				      SDW_PORT_REGISTER(port, SDW_PORT_REG_HCTRL, bank),
				      (uint8_t)columns);
	if (error != 0)
		return error;

	/* Sets one block per port. */
	error = sdw_bus_write8_locked(ports->bus, SDW_PORT_PERIPHERAL,
				      SDW_PORT_REGISTER(port, SDW_PORT_REG_BLOCKCTRL3, bank),
				      0U);
	if (error != 0)
		return error;

	/* Succeeded: the peripheral port's bank holds the transport parameters. */
	return 0;
}

/*
 * Writes everything the mirror says into one bank of the manager and of the
 * peripheral.
 *
 * For a pair that is prepared or enabled that is the transport parameters.
 * For every known port, whatever the pair's state, it is the channel enable:
 * the channel mask when the pair is enabled and zero when it is not, so a
 * port that was stopped cannot come back from an old bank.  The clock scale of
 * the peripheral goes into the bank as well.  The peripheral is left out when
 * it is not attached and initialised.  The first failed write stops the work.
 */
static int
port_write_bank(
	struct sdw_ports *ports,
	unsigned bank)
{
	const struct sdw_dp_layout *layout;
	struct sdw_cdns *cdns;
	uint32_t address;
	uint8_t mask;
	uint8_t scale;
	unsigned index;
	int usable;
	int error;

	/* Borrows the manager and asks whether the peripheral is written to. */
	cdns = sdw_bus_cdns_locked(ports->bus);
	usable = port_peripheral_usable(ports);

	/* Writes both pairs, the playback pair and then the recording pair. */
	for (index = 0;
	     index < 2U;
	     index++) {
		layout = &ports->layout[index];

		/* A pair that is not idle needs its transport parameters. */
		if (ports->state[index] != SDW_PORT_IDLE) {
			error = sdw_cdns_port_write(cdns, layout->manager_port, layout, bank);
			if (error != 0)
				return error;

			if (usable != 0) {
				error = port_write_peripheral_bank(ports, layout, bank);
				if (error != 0)
					return error;
			}
		}

		/* The channels are on only for a pair that is enabled. */
		mask = 0U;
		if (ports->state[index] == SDW_PORT_ENABLED)
			mask = port_channel_mask(layout);

		/* Writes the channel enable of the manager's port. */
		sdw_cdns_channel_enable(cdns, layout->manager_port, bank, mask);

		/* Writes the channel enable of the peripheral's port. */
		if (usable != 0) {
			error = sdw_bus_write8_locked(ports->bus, SDW_PORT_PERIPHERAL,
						      SDW_PORT_REGISTER(layout->peripheral_port,
									SDW_PORT_REG_CHANNELEN, bank),
						      mask);
			if (error != 0)
				return error;
		}
	}

	/* Writes the clock scale of the bank the peripheral switches to. */
	if (usable != 0) {
		error = port_clock_scale(&ports->bus->shape, &scale);
		if (error != 0)
			return error;

		address = SDW_PR_CLOCK_SCALE_B0;
		if (bank != 0U)
			address = SDW_PR_CLOCK_SCALE_B1;

		error = sdw_bus_write8_locked(ports->bus, SDW_PORT_PERIPHERAL, address, scale);
		if (error != 0)
			return error;
	}

	/* Succeeded: the bank holds what the mirror says. */
	return 0;
}

/*
 * Writes the inactive bank, ready for the next bank switch.
 */
static int
port_program_next(
	struct sdw_ports *ports)
{
	int error;

	/* Writes the bank that is not active. */
	error = port_write_bank(ports, 1U - ports->curr);
	if (error != 0)
		return error;

	/* Succeeded: the inactive bank is ready. */
	return 0;
}

/*
 * Turns off the channels of one pair in one bank, whatever the mirror says.
 *
 * The work goes on past a failed write so that as much as possible is turned
 * off; the first failure is reported.
 */
static int
port_zero_stream(
	struct sdw_ports *ports,
	unsigned index,
	unsigned bank)
{
	const struct sdw_dp_layout *layout;
	struct sdw_cdns *cdns;
	int first;
	int error;

	/* Borrows the manager. */
	cdns = sdw_bus_cdns_locked(ports->bus);
	layout = &ports->layout[index];
	first = 0;

	/* Turns the manager's port off. */
	sdw_cdns_channel_enable(cdns, layout->manager_port, bank, 0U);

	/* Turns the peripheral's port off when the peripheral can be written to. */
	if (port_peripheral_usable(ports) != 0) {
		error = sdw_bus_write8_locked(ports->bus, SDW_PORT_PERIPHERAL,
					      SDW_PORT_REGISTER(layout->peripheral_port,
								SDW_PORT_REG_CHANNELEN, bank),
					      0U);
		if (error != 0)
			first = error;
	}

	/* Reports the first failure, if there was one. */
	if (first != 0)
		return first;

	/* Succeeded: the pair is off in the bank. */
	return 0;
}

/*
 * Checks that the manager's active bank followed a bank switch.
 *
 * The check changes nothing: a switch is taken as made once the frame control
 * write was accepted.  When the manager does not show the new bank within a
 * millisecond the line says so, which is the sign that the bank switch of
 * this kind of link does not work as expected.
 */
static void
port_confirm_bank(
	struct sdw_ports *ports,
	unsigned old_bank)
{
	const struct drv_ace_io *io;
	struct sdw_cdns *cdns;
	unsigned active;
	unsigned status;
	unsigned step;

	/* Borrows the manager and the clock the bus runs on. */
	cdns = sdw_bus_cdns_locked(ports->bus);
	io = ports->bus->io;
	active = ports->curr;

	/* Reads the manager's bank until it is the new one or the time is up. */
	for (step = 0;
	     step <= SDW_PORT_BANK_POLLS;
	     step++) {
		active = sdw_cdns_active_bank(cdns);
		if (active == ports->curr)
			return;

		if (step < SDW_PORT_BANK_POLLS)
			io->spin_us(io->context, SDW_PORT_BANK_STEP_US);
	}

	/*
	 * Reports the switch that did not show.  Only the bank bit of the
	 * manager's status is known here, so the status is shown with that
	 * bit alone.
	 */
	status = 0U;
	if (active != 0U)
		status = SDW_CDNS_STAT_ACTIVE_BANK;
	kern_logf("sdw: bank %u -> %u stat %#x\n", old_bank, ports->curr, status);
}

/*
 * Makes the inactive bank the active one.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/stream.c (sdw_bank_switch,
 * which writes the frame control register of the other bank and treats a
 * missing answer as success).
 *
 * The write is a broadcast with the stream sync tag.  An answer or no answer
 * means the bank switched.  A refusal means it did not.  A timeout leaves it
 * unknown, so the manager's active bank decides.  *switched tells whether the
 * active bank changed, whatever the result.
 */
static int
port_switch(
	struct sdw_ports *ports,
	int *switched)
{
	struct sdw_cdns *cdns;
	uint8_t frame;
	uint32_t address;
	unsigned next;
	unsigned old_bank;
	unsigned hardware;
	int error;

	/* Nothing has changed until the write is accepted. */
	*switched = 0;

	/* Works out what the frame control register is to hold. */
	error = port_frame_value(&ports->bus->shape, &frame);
	if (error != 0)
		return error;

	/* The register of the bank that is not active is the one that is written. */
	next = 1U - ports->curr;
	address = SDW_PR_FRAMECTRL_B0;
	if (next != 0U)
		address = SDW_PR_FRAMECTRL_B1;

	/* Sends the switch to every peripheral and the manager at the stream sync point. */
	error = sdw_bus_broadcast_locked(ports->bus, address, frame, 1);

	/* A broadcast that nobody acknowledged is the ordinary answer. */
	if (error == 0 || error == ENODATA) {
		old_bank = ports->curr;
		ports->curr = next;
		*switched = 1;
		port_confirm_bank(ports, old_bank);

		/* Succeeded: the other bank is active. */
		return 0;
	}

	/* A timeout does not say whether the bank switched, so the hardware is asked. */
	if (error == ETIMEDOUT) {
		cdns = sdw_bus_cdns_locked(ports->bus);
		hardware = sdw_cdns_active_bank(cdns);
		if (hardware != ports->curr) {
			ports->curr = hardware;
			*switched = 1;
		}

		/* Reports the timeout; the bank is whichever the manager showed. */
		return error;
	}

	/* A refusal or any other error means the bank did not switch. */
	return error;
}

/*
 * Prepares or releases one channel set of a peripheral port and waits for it.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/stream.c
 * (sdw_prep_deprep_slave_ports, sdw_do_port_prep): the channel mask is
 * written to the prepare control register, and the status register is read
 * until none of the channels is still preparing.  Releasing writes zero and
 * waits the same way.  The wait here is bounded at 100 ms.
 */
static int
port_channel_prepare(
	struct sdw_ports *ports,
	const struct sdw_dp_layout *layout,
	int prepare)
{
	const struct drv_ace_io *io;
	uint8_t mask;
	uint8_t value;
	uint8_t status;
	uint64_t started;
	uint64_t now;
	int expired;
	int waiting;
	int error;

	/* The channels the pair uses, and what to write for the request. */
	mask = port_channel_mask(layout);
	value = 0U;
	if (prepare != 0)
		value = mask;

	/* Asks the peripheral to prepare or to release its channels. */
	error = sdw_bus_write8_locked(ports->bus, SDW_PORT_PERIPHERAL,
				      SDW_PORT_REGISTER(layout->peripheral_port,
							SDW_PORT_REG_PREPARECTRL, 0U),
				      value);
	if (error != 0)
		return error;

	/* Notes when the wait began. */
	io = ports->bus->io;
	started = io->now_us(io->context);
	expired = 0;
	waiting = 1;
	error = 0;

	/*
	 * Reads the status until the channels are ready.  Once the deadline has
	 * passed the status is read one more time before giving up, so a
	 * channel that became ready during a long sleep is not lost.
	 */
	while (waiting != 0) {
		error = sdw_bus_read8_locked(ports->bus, SDW_PORT_PERIPHERAL,
					     SDW_PORT_REGISTER(layout->peripheral_port,
							       SDW_PORT_REG_PREPARESTATUS, 0U),
					     &status);
		if (error != 0) {
			waiting = 0;
		} else if ((status & mask) == 0U) {
			waiting = 0;
		} else if (expired != 0) {
			error = ETIMEDOUT;
			waiting = 0;
		} else {
			now = io->now_us(io->context);
			if (now - started >= SDW_PORT_PREPARE_TIMEOUT_US)
				expired = 1;
			else
				io->sleep_us(io->context, SDW_PORT_PREPARE_STEP_US);
		}
	}

	/* Reports why the channels did not become ready. */
	if (error != 0)
		return error;

	/* Succeeded: the channels are ready. */
	return 0;
}

/*
 * Does the hardware work of preparing a pair, once the mirror says prepared.
 */
static int
port_prepare_steps(
	struct sdw_ports *ports,
	unsigned index)
{
	const struct sdw_dp_layout *layout;
	int usable;
	int switched;
	int error;

	/* Asks whether the peripheral can be written to. */
	layout = &ports->layout[index];
	usable = port_peripheral_usable(ports);

	/* Writes the registers of the peripheral's port that have no bank. */
	if (usable != 0) {
		error = port_write_peripheral_fixed(ports, layout);
		if (error != 0)
			return error;
	}

	/* Writes the inactive bank. */
	error = port_program_next(ports);
	if (error != 0)
		return error;

	/* Switches to the bank that was just written. */
	error = port_switch(ports, &switched);
	if (error != 0)
		return error;

	/* Prepares the peripheral's channels and waits until they are ready. */
	if (usable != 0) {
		error = port_channel_prepare(ports, layout, 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the pair is prepared. */
	return 0;
}

/*
 * Prepares one pair with the bus lock held.
 */
static int
port_prepare_locked(
	struct sdw_ports *ports,
	unsigned index)
{
	int error;

	/* Refuses to touch a manager that is not running. */
	error = port_started(ports);
	if (error != 0)
		return error;

	/* Forgets a mirror that the bus has made stale. */
	error = port_sync(ports, 1);
	if (error != 0)
		return error;

	/* A pair that is enabled is not prepared again under the hardware. */
	if (ports->state[index] == SDW_PORT_ENABLED)
		return EBUSY;

	/* The mirror records the wish at once, before any write can fail. */
	ports->state[index] = SDW_PORT_PREPARED;

	/* Writes the hardware; a failure puts the pair back to idle. */
	error = port_prepare_steps(ports, index);
	if (error != 0) {
		ports->state[index] = SDW_PORT_IDLE;
		return error;
	}

	/* Succeeded: the pair is prepared. */
	return 0;
}

/*
 * Enables one pair with the bus lock held.
 */
static int
port_enable_locked(
	struct sdw_ports *ports,
	unsigned index)
{
	int switched;
	int error;

	/* Refuses to touch a manager that is not running. */
	error = port_started(ports);
	if (error != 0)
		return error;

	/* Forgets a mirror that the bus has made stale. */
	error = port_sync(ports, 1);
	if (error != 0)
		return error;

	/* A pair that was never prepared is not switched on. */
	if (ports->state[index] == SDW_PORT_IDLE)
		return EIO;

	/* A pair that is already enabled has nothing to do. */
	if (ports->state[index] == SDW_PORT_ENABLED)
		return 0;

	/* The mirror records the wish at once, before any write can fail. */
	ports->state[index] = SDW_PORT_ENABLED;

	/* Writes the inactive bank and switches to it. */
	switched = 0;
	error = port_program_next(ports);
	if (error == 0)
		error = port_switch(ports, &switched);

	/*
	 * A failure puts the pair back to prepared.  When the bank switched in
	 * spite of the failure, the channels are on in the active bank and the
	 * mirror no longer says so, so they are turned off there directly.
	 */
	if (error != 0) {
		ports->state[index] = SDW_PORT_PREPARED;
		if (switched != 0)
			(void)port_zero_stream(ports, index, ports->curr);

		return error;
	}

	/* Succeeded: the pair is enabled. */
	return 0;
}

/*
 * Disables one pair with the bus lock held, as far as the hardware allows.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/stream.c
 * (_sdw_disable_stream), which also turns the channels off in the bank that
 * the switch made inactive.
 */
static int
port_disable_locked(
	struct sdw_ports *ports,
	unsigned index)
{
	int first;
	int switched;
	int error;

	/* Forgets a mirror that the bus made stale, without touching the banks. */
	(void)port_sync(ports, 0);

	/* A pair that is not enabled has nothing to turn off. */
	if (ports->state[index] != SDW_PORT_ENABLED)
		return 0;

	/* The mirror records the wish first, so that a failure cannot undo it. */
	ports->state[index] = SDW_PORT_PREPARED;

	/* A manager that is not running has no port to turn off. */
	error = port_started(ports);
	if (error != 0)
		return error;

	/* Writes the inactive bank with the pair off, and switches to it. */
	first = 0;
	switched = 0;
	error = port_program_next(ports);
	if (error == 0)
		error = port_switch(ports, &switched);
	if (error != 0)
		first = error;

	/*
	 * Turns the pair off in the bank that is not active now when the bank
	 * switched, so a later switch cannot bring it back; when the bank did
	 * not switch, turns it off in the active bank directly, which takes
	 * effect at once.
	 */
	if (switched != 0)
		error = port_zero_stream(ports, index, 1U - ports->curr);
	else
		error = port_zero_stream(ports, index, ports->curr);
	if (error != 0 && first == 0)
		first = error;

	/* Reports the first failure, which the caller only logs. */
	if (first != 0)
		return first;

	/* Succeeded: the pair is off on both banks. */
	return 0;
}

/*
 * Releases one pair with the bus lock held, as far as the hardware allows.
 */
static int
port_deprepare_locked(
	struct sdw_ports *ports,
	unsigned index)
{
	int first;
	int error;

	/* Forgets a mirror that the bus made stale, without touching the banks. */
	(void)port_sync(ports, 0);

	/* A pair that is idle has nothing to release. */
	if (ports->state[index] == SDW_PORT_IDLE)
		return 0;

	/* A pair that is enabled is turned off first. */
	first = 0;
	if (ports->state[index] == SDW_PORT_ENABLED)
		first = port_disable_locked(ports, index);

	/* The mirror records the wish before any write can fail. */
	ports->state[index] = SDW_PORT_IDLE;

	/* A manager that is not running has nothing to release. */
	error = port_started(ports);
	if (error != 0) {
		if (first == 0)
			first = error;
		return first;
	}

	/* Releases the peripheral's channels when the peripheral can be written to. */
	if (port_peripheral_usable(ports) != 0) {
		error = port_channel_prepare(ports, &ports->layout[index], 0);
		if (error != 0 && first == 0)
			first = error;
	}

	/* Reports the first failure, which the caller only logs. */
	if (first != 0)
		return first;

	/* Succeeded: the pair is idle on the hardware. */
	return 0;
}

/*
 * Puts both sides on bank 0 with every channel off, with the bus lock held.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/bus.c (the note in
 * sdw_initialize_slave that a peripheral starts on bank 0).
 *
 * The peripheral may be on either bank, whatever the manager says, so the
 * work does not rely on which bank the manager reports.  A manager on bank 0
 * is switched to bank 1 first; then bank 1 is switched back to bank 0.  A
 * peripheral on the other bank than the manager sees one of the two writes
 * as the switch it needs and the other as a write to the bank it is on.
 * Both banks have their channel enables written to zero on the way.
 */
static int
port_realign_locked(
	struct sdw_ports *ports)
{
	struct sdw_cdns *cdns;
	unsigned epoch;
	unsigned active;
	int switched;
	int error;

	/* Remembers the epoch this alignment answers to. */
	epoch = sdw_bus_epoch_locked(ports->bus);

	/* Nothing is prepared or enabled after the banks are put right. */
	ports->state[0] = SDW_PORT_IDLE;
	ports->state[1] = SDW_PORT_IDLE;

	/* Starts from the bank the manager reports. */
	cdns = sdw_bus_cdns_locked(ports->bus);
	active = sdw_cdns_active_bank(cdns);
	ports->curr = active;

	/* A manager on bank 0 is moved to bank 1 so that the next write is a switch. */
	if (active == 0U) {
		error = port_program_next(ports);
		if (error != 0)
			return error;

		error = port_switch(ports, &switched);
		if (error != 0)
			return error;
	}

	/* Moves to bank 0 with its channels off. */
	error = port_program_next(ports);
	if (error != 0)
		return error;

	error = port_switch(ports, &switched);
	if (error != 0)
		return error;

	/* Turns the channels off in the bank that was active before. */
	if (active != 0U) {
		error = port_program_next(ports);
		if (error != 0)
			return error;
	}

	/* Remembers that the mirror and the banks answer to this epoch. */
	ports->epoch = epoch;

	/* Succeeded: both sides are on bank 0 and every channel is off. */
	return 0;
}
