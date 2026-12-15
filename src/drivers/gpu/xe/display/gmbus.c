/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display's I2C controller for the DDC (see gmbus.h).
 *
 * A transfer selects the pin at 100 kHz, then runs its cycles: an
 * optional write of the EDID segment, then the main cycle, which may
 * carry a one-byte index (the offset) before its data; each cycle waits
 * until the controller is in its wait phase.  A stop cycle ends the
 * transfer and the controller is waited for idle and deselected.  The
 * data moves through one 32-bit register, the first byte in the low
 * byte, each four bytes when the controller says it is ready.
 *
 * A device that does not acknowledge sets the controller's error flag:
 * the controller is waited for idle and reset, and the transfer is tried
 * once more when it was the first cycle (some adapters refuse the first
 * probe).  The controller's own timeouts are not used for a fallback to
 * driving the lines by hand: a transfer that times out fails.
 */

#include "gmbus.h"
#include "power-well.h"
#include <kern/kcrt.h>

#include <kern/klog.h>

#include <uapi/errno.h>

/*
 * The GMBUS registers, after the south display's base 0xc0000: the pin
 * select with the rate (100 kHz 0), the command (software clear, software
 * ready, the wait, index and stop cycles, the byte count in bits 24:16,
 * the index in bits 15:8, the address in bits 7:1, read in bit 0), the
 * status (wait phase, hardware ready, error, active), the data, the
 * interrupt mask.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_gmbus_regs.h (GMBUS0 to GMBUS4,
 * GMBUS_RATE_100KHZ, GMBUS_SW_CLR_INT, GMBUS_SW_RDY, GMBUS_CYCLE_WAIT,
 * GMBUS_CYCLE_INDEX, GMBUS_CYCLE_STOP, GMBUS_BYTE_COUNT_SHIFT,
 * GEN9_GMBUS_BYTE_COUNT_MAX, GMBUS_SLAVE_INDEX_SHIFT,
 * GMBUS_SLAVE_ADDR_SHIFT, GMBUS_SLAVE_READ, GMBUS_HW_WAIT_PHASE,
 * GMBUS_HW_RDY, GMBUS_SATOER, GMBUS_ACTIVE), Linux 6.8.12
 * drivers/gpu/drm/i915/i915_reg.h (PCH_DISPLAY_BASE) and Linux 6.18.67
 * intel_gmbus.c (intel_gmbus_setup(): the pin with GMBUS_RATE_100KHZ).
 */
#define XE_GMBUS_SELECT			0xc5100U
#define XE_GMBUS_COMMAND		0xc5104U
#define XE_GMBUS_STATUS			0xc5108U
#define XE_GMBUS_DATA			0xc510cU
#define XE_GMBUS_MASK			0xc5110U
#define XE_GMBUS_RATE_100KHZ		0x00000000U
#define XE_GMBUS_CLEAR			0x80000000U
#define XE_GMBUS_GO			0x40000000U
#define XE_GMBUS_CYCLE_WAIT		0x02000000U
#define XE_GMBUS_CYCLE_INDEX		0x04000000U
#define XE_GMBUS_CYCLE_STOP		0x08000000U
#define XE_GMBUS_COUNT_SHIFT		16U
#define XE_GMBUS_INDEX_SHIFT		8U
#define XE_GMBUS_ADDRESS_SHIFT		1U
#define XE_GMBUS_READ			0x00000001U
#define XE_GMBUS_WAIT_PHASE		0x00004000U
#define XE_GMBUS_READY			0x00000800U
#define XE_GMBUS_ERROR			0x00000400U
#define XE_GMBUS_ACTIVE			0x00000200U

/*
 * The waits: a cycle's progress up to 50 ms, the controller idle up to
 * 10 ms.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_gmbus.c (gmbus_wait(): 50 ms,
 * gmbus_wait_idle(): 10 ms).
 */
#define XE_GMBUS_WAIT_US		50000U
#define XE_GMBUS_IDLE_US		10000U

static int xe_gmbus_transfer(struct xe_de *de, unsigned pin, unsigned segment, unsigned address, int indexed, unsigned offset, int read, uint8_t *data, unsigned count);
static int xe_gmbus_once(struct xe_de *de, unsigned pin, unsigned segment, unsigned address, int indexed, unsigned offset, int read, uint8_t *data, unsigned count, int *first);
static int xe_gmbus_wait(struct xe_de *de, uint32_t status);
static int xe_gmbus_write_cycle(struct xe_de *de, unsigned address, const uint8_t *data, unsigned count);
static int xe_gmbus_read_cycle(struct xe_de *de, unsigned address, uint32_t index, uint8_t *data, unsigned count);

/*
 * Writes an offset, then reads.
 */
int
drv_xe_gmbus_read(
	struct xe_de *de,
	unsigned pin,
	unsigned segment,
	unsigned address,
	unsigned offset,
	uint8_t *data,
	unsigned count)
{
	int error;

	/* The transfer with its index cycle. */
	error = xe_gmbus_transfer(de, pin, segment, address, 1, offset, 1, data, count);
	if (error != 0)
		return error;

	/* Succeeded: the bytes are read. */
	return 0;
}

/*
 * Writes bytes.
 */
int
drv_xe_gmbus_write(
	struct xe_de *de,
	unsigned pin,
	unsigned address,
	const uint8_t *data,
	unsigned count)
{
	uint8_t copy[XE_GMBUS_MAX];
	int error;

	/* At most one transfer's bytes. */
	if (count == 0U || count > XE_GMBUS_MAX)
		return EINVAL;
	kern_memcpy(copy, data, count);

	/* The transfer. */
	error = xe_gmbus_transfer(de, pin, XE_GMBUS_NO_SEGMENT, address, 0, 0U, 0, copy, count);
	if (error != 0)
		return error;

	/* Succeeded: the bytes are written. */
	return 0;
}

/*
 * Reads one EDID block: the segment for blocks past the first two, the
 * offset within the segment as the index, the bytes.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/drm_edid.c
 * (drm_do_probe_ddc_edid(): the segment, offset and read messages).
 */
int
drv_xe_gmbus_edid_block(
	struct xe_de *de,
	unsigned pin,
	unsigned block,
	uint8_t *bytes)
{
	unsigned segment;
	int error;

	/* The segment of a block past the first two. */
	segment = XE_GMBUS_NO_SEGMENT;
	if (block >= 2U)
		segment = block / 2U;

	/* The block. */
	error = drv_xe_gmbus_read(de, pin, segment, XE_GMBUS_EDID, (block & 1U) * XE_GMBUS_EDID_BLOCK, bytes, XE_GMBUS_EDID_BLOCK);
	if (error != 0)
		return error;

	/* Succeeded: the block. */
	return 0;
}

/*
 * Runs a transfer, once more when the device refused its first cycle.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_gmbus.c (do_gmbus_xfer(): the retry
 * on a NAK of the first message).
 */
static int
xe_gmbus_transfer(
	struct xe_de *de,
	unsigned pin,
	unsigned segment,
	unsigned address,
	int indexed,
	unsigned offset,
	int read,
	uint8_t *data,
	unsigned count)
{
	struct mutex *gate;
	int first;
	int error;

	/* A count the controller cannot move. */
	if (count == 0U || count > XE_GMBUS_MAX || pin == 0U)
		return EINVAL;

	/* The transfer, under the display gate for its one run (the gate is let go before a retry). */
	first = 0;
	gate = drv_xe_de_gate(de);
	if (gate != NULL)
		mutex_lock(gate);
	error = xe_gmbus_once(de, pin, segment, address, indexed, offset, read, data, count, &first);
	if (gate != NULL)
		mutex_unlock(gate);

	/* Once more, with the gate taken again, when the first cycle was refused. */
	if (error == ENXIO && first) {
		if (gate != NULL)
			mutex_lock(gate);
		error = xe_gmbus_once(de, pin, segment, address, indexed, offset, read, data, count, &first);
		if (gate != NULL)
			mutex_unlock(gate);
	}

	/* Reports a transfer that failed twice, or once with another error. */
	if (error != 0)
		return error;

	/* Succeeded: the transfer is done. */
	return 0;
}

/*
 * Runs one transfer: the pin, the segment cycle, the main cycle, the
 * stop, the idle.  Stores in *first whether a refusal came in the first
 * cycle.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_gmbus.c (do_gmbus_xfer(),
 * gmbus_index_xfer(), gmbus_wait_idle(): the stop cycle, the reset after
 * a NAK).
 */
static int
xe_gmbus_once(
	struct xe_de *de,
	unsigned pin,
	unsigned segment,
	unsigned address,
	int indexed,
	unsigned offset,
	int read,
	uint8_t *data,
	unsigned count,
	int *first)
{
	uint8_t byte;
	uint32_t index;
	uint32_t last;
	int idle;
	int error;

	/* The pin. */
	drv_xe_de_write(de, XE_GMBUS_SELECT, (pin & 0xffU) | XE_GMBUS_RATE_100KHZ);

	/* The segment, a cycle of its own. */
	*first = 1;
	error = 0;
	if (segment != XE_GMBUS_NO_SEGMENT) {
		byte = (uint8_t)segment;
		error = xe_gmbus_write_cycle(de, XE_GMBUS_SEGMENT, &byte, 1U);
		if (error == 0)
			error = xe_gmbus_wait(de, XE_GMBUS_WAIT_PHASE);
		if (error == 0)
			*first = 0;
	}

	/* The main cycle, with its offset as the index. */
	if (error == 0) {
		index = 0U;
		if (indexed)
			index = XE_GMBUS_CYCLE_INDEX | ((offset & 0xffU) << XE_GMBUS_INDEX_SHIFT);
		if (read) {
			error = xe_gmbus_read_cycle(de, address, index, data, count);
		} else {
			error = xe_gmbus_write_cycle(de, address, data, count);
		}
		if (error == 0)
			error = xe_gmbus_wait(de, XE_GMBUS_WAIT_PHASE);
	}

	/* A refusal: idle, the controller reset, deselected. */
	if (error == ENXIO) {
		idle = drv_xe_de_wait(de, XE_GMBUS_STATUS, XE_GMBUS_ACTIVE, 0U, XE_GMBUS_IDLE_US, &last);
		if (idle != 0)
			error = ETIMEDOUT;
		drv_xe_de_write(de, XE_GMBUS_COMMAND, XE_GMBUS_CLEAR);
		drv_xe_de_write(de, XE_GMBUS_COMMAND, 0U);
		drv_xe_de_write(de, XE_GMBUS_SELECT, 0U);
		return error;
	}

	/* A controller that did not finish: deselected. */
	if (error != 0) {
		drv_xe_de_write(de, XE_GMBUS_SELECT, 0U);
		kern_logf("xe: gmbus: pin %u, address 0x%02x: the controller did not finish\n", pin, address);
		return error;
	}

	/* The stop, the idle, deselected. */
	drv_xe_de_write(de, XE_GMBUS_COMMAND, XE_GMBUS_CYCLE_STOP | XE_GMBUS_GO);
	error = drv_xe_de_wait(de, XE_GMBUS_STATUS, XE_GMBUS_ACTIVE, 0U, XE_GMBUS_IDLE_US, &last);
	drv_xe_de_write(de, XE_GMBUS_SELECT, 0U);
	if (error != 0)
		return ETIMEDOUT;

	/* Succeeded: the transfer is done. */
	return 0;
}

/*
 * Waits for a status bit, or the error flag (a refusal).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_gmbus.c (gmbus_wait()).
 */
static int
xe_gmbus_wait(
	struct xe_de *de,
	uint32_t status)
{
	uint32_t last;
	int error;

	/* Polls without the interrupt; either bit ends the wait. */
	drv_xe_de_write(de, XE_GMBUS_MASK, 0U);
	error = drv_xe_de_wait(de, XE_GMBUS_STATUS, status, status, XE_GMBUS_WAIT_US, &last);
	if ((last & XE_GMBUS_ERROR) != 0U)
		return ENXIO;
	if (error != 0) {
		last = drv_xe_de_read(de, XE_GMBUS_STATUS);
		if ((last & XE_GMBUS_ERROR) != 0U)
			return ENXIO;
		return ETIMEDOUT;
	}

	/* Succeeded: the bit came. */
	return 0;
}

/*
 * Runs a write cycle: the first four bytes in the data register, the
 * command, then each further four once the controller is ready.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_gmbus.c (gmbus_xfer_write_chunk()).
 */
static int
xe_gmbus_write_cycle(
	struct xe_de *de,
	unsigned address,
	const uint8_t *data,
	unsigned count)
{
	uint32_t word;
	unsigned done;
	unsigned shift;
	int error;

	/* The first four bytes, the low byte first. */
	word = 0U;
	for (done = 0U, shift = 0U; done < count && shift < 32U; done++, shift += 8U)
		word |= (uint32_t)data[done] << shift;
	drv_xe_de_write(de, XE_GMBUS_DATA, word);

	/* The command. */
	drv_xe_de_write(de,
	    XE_GMBUS_COMMAND,
	    XE_GMBUS_CYCLE_WAIT | (count << XE_GMBUS_COUNT_SHIFT) | ((address & 0x7fU) << XE_GMBUS_ADDRESS_SHIFT) | XE_GMBUS_GO);

	/* Each further four bytes once the controller took the last. */
	while (done < count) {
		word = 0U;
		for (shift = 0U; done < count && shift < 32U; done++, shift += 8U)
			word |= (uint32_t)data[done] << shift;
		drv_xe_de_write(de, XE_GMBUS_DATA, word);
		error = xe_gmbus_wait(de, XE_GMBUS_READY);
		if (error != 0)
			return error;
	}

	/* Succeeded: the bytes went out. */
	return 0;
}

/*
 * Runs a read cycle: the command (with the index cycle when given), then
 * four bytes at a time once the controller has them.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_gmbus.c (gmbus_xfer_read_chunk()).
 */
static int
xe_gmbus_read_cycle(
	struct xe_de *de,
	unsigned address,
	uint32_t index,
	uint8_t *data,
	unsigned count)
{
	uint32_t word;
	unsigned done;
	unsigned taken;
	int error;

	/* The command. */
	drv_xe_de_write(de,
	    XE_GMBUS_COMMAND,
	    index | XE_GMBUS_CYCLE_WAIT | (count << XE_GMBUS_COUNT_SHIFT) | ((address & 0x7fU) << XE_GMBUS_ADDRESS_SHIFT) | XE_GMBUS_READ | XE_GMBUS_GO);

	/* Four bytes at a time, the low byte first. */
	for (done = 0U; done < count;) {
		error = xe_gmbus_wait(de, XE_GMBUS_READY);
		if (error != 0)
			return error;
		word = drv_xe_de_read(de, XE_GMBUS_DATA);
		for (taken = 0U; taken < 4U && done < count; taken++, done++) {
			data[done] = (uint8_t)word;
			word >>= 8;
		}
	}

	/* Succeeded: the bytes came in. */
	return 0;
}
