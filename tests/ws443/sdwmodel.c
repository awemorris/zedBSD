/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake SoundWire manager and peripherals.  See sdwmodel.h.
 */

#include <stdlib.h>
#include <string.h>

#include "fake-kern.h"
#include "sdwmodel.h"

void
sdwmodel_init(
	struct sdwmodel *model)
{
	memset(model, 0, sizeof(*model));
}

void
sdwmodel_free(
	struct sdwmodel *model)
{
	unsigned slot;

	for (slot = 0; slot < SDWMODEL_PERIPHERALS; slot++) {
		free(model->peripheral[slot].regs);
		model->peripheral[slot].regs = NULL;
		free(model->peripheral[slot].paged);
		model->peripheral[slot].paged = NULL;
		model->peripheral[slot].paged_count = 0;
		model->peripheral[slot].paged_capacity = 0;
	}
	free(model->trace);
	model->trace = NULL;
	model->trace_count = 0;
	model->trace_capacity = 0;
}

void
sdwmodel_allow(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t start,
	uint32_t end)
{
	unsigned count;

	count = model->range_count[space];
	if (count == SDWMODEL_RANGES_MAX) {
		fake_fail(__FILE__, __LINE__, "too many ranges");
		return;
	}
	model->range_start[space][count] = start;
	model->range_end[space][count] = end;
	model->range_count[space]++;
}

static void
trace_add(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	unsigned write,
	uint32_t offset,
	uint32_t value)
{
	struct sdwmodel_access *grown;
	size_t capacity;

	if (model->trace_count == model->trace_capacity) {
		capacity = model->trace_capacity == 0 ? 256 :
		    model->trace_capacity * 2;
		grown = realloc(model->trace, capacity * sizeof(*grown));
		if (grown == NULL) {
			fake_fail(__FILE__, __LINE__, "trace out of memory");
			return;
		}
		model->trace = grown;
		model->trace_capacity = capacity;
	}
	grown = &model->trace[model->trace_count++];
	grown->space = space;
	grown->write = write;
	grown->offset = offset;
	grown->value = value;
	grown->time_us = fake_clock_us();
}

static int
allowed(
	const struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset)
{
	unsigned index;

	for (index = 0; index < model->range_count[space]; index++) {
		if (offset >= model->range_start[space][index] &&
		    offset + 4U <= model->range_end[space][index])
			return 1;
	}
	return 0;
}

static void peripherals_progress(struct sdwmodel *model);
static void peripherals_bus_reset(struct sdwmodel *model);

/*
 * The manager's registers as the model knows them.  The values are written
 * out here once, apart from the driver's constants on purpose, so that a
 * wrong constant in the driver shows up as a failure in the test.
 */
#define M_B_CONFIG		0x00U
#define M_B_CONFIG_BUS_REL	0x00000040U
#define M_B_CONTROL		0x04U
#define M_B_CONTROL_CMD_RST	0x00000080U
#define M_B_CONTROL_SOFT_RST	0x00000040U
#define M_B_CONTROL_HW_RST	0x00000010U
#define M_B_SHAPE_INIT		0x14U
#define M_B_UPDATE		0x18U
#define M_B_SSP0		0x20U
#define M_B_SSP1		0x28U
#define M_B_CLK0		0x30U
#define M_B_CLK1		0x38U
#define M_B_STAT		0x40U
#define M_B_STAT_ACTIVE_BANK	0x00100000U
#define M_B_INTSTAT		0x44U
#define M_B_INTMASK		0x48U
#define M_B_INT_RX_WL		0x00000004U
#define M_B_INT_DPINT		0x00000800U
#define M_B_SLAVE_STAT		0x50U
#define M_B_SLAVE_INTSTAT0	0x54U
#define M_B_SLAVE_INTSTAT1	0x58U
#define M_B_SLAVE_INTMASK0	0x5CU
#define M_B_SLAVE_INTMASK1	0x60U
#define M_B_FIFOLEVEL		0x78U
#define M_B_FIFOSTAT		0x7CU
#define M_IP_CONFIG		0x00U
#define M_IP_CONFIG_MMASTER	0x00000080U
#define M_IP_CONTROL		0x04U
#define M_IP_CONTROL_CMD_ACCEPT	0x00000002U
#define M_IP_CONTROL_WAKE_BLOCK	0x00000001U
#define M_IP_FIFO		0x80U
#define M_IP_FIFO_END		0xA8U

/* The peripheral's control port registers, written out apart from the driver. */
#define P_INT1			0x40U
#define P_DEVNUMBER		0x46U
#define P_PAGE1			0x48U
#define P_PAGE2			0x49U
#define P_FRAMECTRL_B0		0x60U
#define P_FRAMECTRL_B1		0x70U
#define P_INTMASK1		0x41U
#define P_WIRE_PAGED		0x8000U
#define P_WIRE_MASK		0x7FFFU

#define STEP_SOFT		1U
#define STEP_CLOCK		2U
#define STEP_CMD_RST		4U
#define STEP_ACCEPT		5U
#define STEP_WAKE		6U
#define STEP_BUS_REL		7U
#define STEP_IP_CONFIG		8U
#define STEP_COMMIT		9U
#define STEP_INTERRUPTS		10U
#define STEP_HW_RST		11U
#define STEP_COMMIT_HW		12U

#define BIT(n)			(1U << (n))
#define STEPS_UPTO(n)		((BIT((n) + 1U) - 1U) & ~BIT(3) & ~BIT(0))

static uint32_t
reg_get(
	const struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset)
{
	uint32_t value;

	memcpy(&value, &model->space[space][offset], 4);
	return value;
}

static void
reg_set(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset,
	uint32_t value)
{
	memcpy(&model->space[space][offset], &value, 4);
}

/*
 * Takes a start-up step: it must not come before a step already taken, and
 * the steps it needs must have been seen.  Once the manager runs, steps are
 * not tracked.
 */
static void
startup_step(
	struct sdwmodel *model,
	unsigned step,
	unsigned need)
{
	if (model->running)
		return;
	if (step < model->startup_stage) {
		fake_fail(__FILE__, __LINE__, "start-up step %u after step %u",
			  step, model->startup_stage);
		return;
	}
	if ((model->startup_seen & need) != need) {
		fake_fail(__FILE__, __LINE__, "start-up step %u before steps "
			  "0x%x were seen (seen 0x%x)", step, need,
			  model->startup_seen);
		return;
	}
	model->startup_stage = step;
	model->startup_seen |= BIT(step);
}

static void
rx_flush(
	struct sdwmodel *model)
{
	unsigned index;
	unsigned kept;

	kept = 0;
	for (index = 0; index < model->rx_count; index++) {
		if (model->rx[index].survives)
			model->rx[kept++] = model->rx[index];
	}
	model->rx_count = kept;
	model->flushes++;
}

static void
rx_push(
	struct sdwmodel *model,
	uint32_t word,
	uint64_t ready_us,
	int survives)
{
	if (model->rx_count == SDWMODEL_RX_MAX) {
		fake_fail(__FILE__, __LINE__, "response FIFO overflow");
		return;
	}
	model->rx[model->rx_count].word = word;
	model->rx[model->rx_count].ready_us = ready_us;
	model->rx[model->rx_count].survives = survives;
	model->rx_count++;
}

unsigned
sdwmodel_rx_ready(
	struct sdwmodel *model)
{
	unsigned index;
	unsigned ready;
	uint64_t now;

	now = fake_clock_us();
	ready = 0;
	for (index = 0; index < model->rx_count; index++) {
		if (model->rx[index].ready_us <= now)
			ready++;
	}
	return ready;
}

static uint32_t
rx_pop(
	struct sdwmodel *model)
{
	unsigned index;
	uint32_t word;
	uint64_t now;

	now = fake_clock_us();
	for (index = 0; index < model->rx_count; index++) {
		if (model->rx[index].ready_us > now)
			continue;
		word = model->rx[index].word;
		memmove(&model->rx[index], &model->rx[index + 1U],
			(model->rx_count - index - 1U) * sizeof(model->rx[0]));
		model->rx_count--;
		return word;
	}
	fake_fail(__FILE__, __LINE__, "read of the response FIFO with no "
		  "response ready");
	return 0;
}

/*
 * What a finished soft reset does to the registers: the configuration goes
 * back to its reset value and the interrupt masks are cleared.  A bit that
 * is stuck in the IP control register stays stuck.
 */
static void
soft_reset_registers(
	struct sdwmodel *model)
{
	uint32_t stuck;

	stuck = reg_get(model, SDWMODEL_SPACE_IP, M_IP_CONTROL) & 0x20U;
	reg_set(model, SDWMODEL_SPACE_BASE, M_B_CONFIG, M_B_CONFIG_BUS_REL | 0x00000100U);
	reg_set(model, SDWMODEL_SPACE_BASE, M_B_INTMASK, 0);
	reg_set(model, SDWMODEL_SPACE_BASE, M_B_SLAVE_INTMASK0, 0);
	reg_set(model, SDWMODEL_SPACE_BASE, M_B_SLAVE_INTMASK1, 0);
	reg_set(model, SDWMODEL_SPACE_IP, M_IP_CONFIG, 0x001F00A8U);
	reg_set(model, SDWMODEL_SPACE_IP, M_IP_CONTROL, 0x00000101U | stuck);
}

/*
 * Lets time pass for the bits that clear themselves.
 */
static void
progress(
	struct sdwmodel *model)
{
	uint64_t now;
	uint32_t control;

	peripherals_progress(model);
	now = fake_clock_us();
	if (model->update_pending && !model->update_stuck &&
	    now >= model->update_done_us) {
		model->update_pending = 0;
		reg_set(model, SDWMODEL_SPACE_BASE, M_B_UPDATE, 0);
		control = reg_get(model, SDWMODEL_SPACE_BASE, M_B_CONTROL);
		if (control & M_B_CONTROL_SOFT_RST) {
			control &= ~M_B_CONTROL_SOFT_RST;
			soft_reset_registers(model);
		}
		if ((control & M_B_CONTROL_HW_RST) && !model->hw_reset_pending) {
			model->hw_reset_pending = 1;
			model->hw_reset_done_us = now + model->hw_reset_delay_us;
		}
		reg_set(model, SDWMODEL_SPACE_BASE, M_B_CONTROL, control);
	}
	if (model->hw_reset_pending && !model->hw_reset_stuck &&
	    now >= model->hw_reset_done_us) {
		model->hw_reset_pending = 0;
		control = reg_get(model, SDWMODEL_SPACE_BASE, M_B_CONTROL);
		control &= ~M_B_CONTROL_HW_RST;
		reg_set(model, SDWMODEL_SPACE_BASE, M_B_CONTROL, control);
	}
}

/*
 * The per-peripheral status register: two bits per device number, 1 for
 * attached and 2 for alert.
 */
static uint32_t
slave_status(
	const struct sdwmodel *model)
{
	unsigned slot;
	uint32_t value;
	unsigned number;

	value = 0;
	for (slot = 0; slot < SDWMODEL_PERIPHERALS; slot++) {
		if (!model->peripheral[slot].present)
			continue;
		number = model->peripheral[slot].device_number;
		if (number > 11U)
			continue;
		value |= (uint32_t)(model->peripheral[slot].alert ? 2U : 1U) << (2U * number);
	}
	return value | model->status_or;
}

/*
 * The logical address a wire address stands for on a peripheral, given the
 * page registers it holds now.
 */
static uint32_t
logical_address(
	const struct sdwmodel_peripheral *peripheral,
	unsigned wire)
{
	if ((wire & P_WIRE_PAGED) == 0U)
		return wire;
	return ((uint32_t)peripheral->page1 << 23) |
	       ((uint32_t)peripheral->page2 << 15) | (wire & P_WIRE_MASK);
}

static uint8_t
byte_get(
	const struct sdwmodel_peripheral *peripheral,
	uint32_t address)
{
	size_t index;

	if (address < P_WIRE_PAGED)
		return peripheral->regs[address];
	for (index = 0; index < peripheral->paged_count; index++) {
		if (peripheral->paged[index].address == address)
			return peripheral->paged[index].value;
	}
	return 0;
}

static void
byte_put(
	struct sdwmodel_peripheral *peripheral,
	uint32_t address,
	uint8_t value)
{
	struct sdwmodel_byte *grown;
	size_t index;
	size_t capacity;

	if (address < P_WIRE_PAGED) {
		peripheral->regs[address] = value;
		return;
	}
	for (index = 0; index < peripheral->paged_count; index++) {
		if (peripheral->paged[index].address == address) {
			peripheral->paged[index].value = value;
			return;
		}
	}
	if (peripheral->paged_count == peripheral->paged_capacity) {
		capacity = peripheral->paged_capacity == 0 ? 64 :
		    peripheral->paged_capacity * 2;
		grown = realloc(peripheral->paged, capacity * sizeof(*grown));
		if (grown == NULL) {
			fake_fail(__FILE__, __LINE__, "paged space out of memory");
			return;
		}
		peripheral->paged = grown;
		peripheral->paged_capacity = capacity;
	}
	peripheral->paged[peripheral->paged_count].address = address;
	peripheral->paged[peripheral->paged_count].value = value;
	peripheral->paged_count++;
}

/*
 * What a bus reset does to a peripheral: it is at the default device number
 * with its page registers at 0, bank 0 and the control port registers at
 * their reset values.  The paged address space is kept.
 */
static void
peripheral_reset_state(
	struct sdwmodel_peripheral *peripheral)
{
	peripheral->device_number = 0;
	peripheral->page1 = 0;
	peripheral->page2 = 0;
	peripheral->bank = 0;
	if (peripheral->regs == NULL)
		return;
	peripheral->regs[P_INT1] = 0;
	peripheral->regs[P_INTMASK1] = 0;
	peripheral->regs[P_DEVNUMBER] = 0;
	peripheral->regs[P_PAGE1] = 0;
	peripheral->regs[P_PAGE2] = 0;
}

/*
 * Lets time pass for the peripherals that were told to reset.
 */
static void
peripherals_progress(
	struct sdwmodel *model)
{
	struct sdwmodel_peripheral *peripheral;
	unsigned slot;
	uint64_t now;

	now = fake_clock_us();
	for (slot = 0; slot < SDWMODEL_PERIPHERALS; slot++) {
		peripheral = &model->peripheral[slot];
		if (!peripheral->reset_pending)
			continue;
		if (now >= peripheral->reset_back_at_us) {
			peripheral->reset_pending = 0;
			peripheral->present = 1;
			peripheral_reset_state(peripheral);
		} else if (now >= peripheral->reset_gone_at_us) {
			peripheral->present = 0;
		}
	}
}

/*
 * A link reset puts every peripheral back to the default device number.
 */
static void
peripherals_bus_reset(
	struct sdwmodel *model)
{
	unsigned slot;

	model->mgr_bank = 0;
	for (slot = 0; slot < SDWMODEL_PERIPHERALS; slot++) {
		if (model->peripheral[slot].present)
			peripheral_reset_state(&model->peripheral[slot]);
	}
}

/*
 * Runs one command on one peripheral.  Returns the response word, with
 * *answered 0 when the peripheral gives no response at all.
 */
static uint32_t
peripheral_command(
	struct sdwmodel *model,
	struct sdwmodel_peripheral *peripheral,
	unsigned op,
	unsigned dev,
	unsigned wire,
	uint8_t data,
	int *answered)
{
	uint32_t logical;
	uint8_t value;

	*answered = 1;
	if (peripheral->fail_skip != 0U) {
		peripheral->fail_skip--;
	} else if (peripheral->nak_count != 0U) {
		peripheral->nak_count--;
		return 2U;
	} else if (peripheral->silent_count != 0U) {
		peripheral->silent_count--;
		*answered = 0;
		return 0;
	}

	logical = logical_address(peripheral, wire);
	if (op == 2U) {
		peripheral->reads++;
		value = byte_get(peripheral, logical);
		if (peripheral->hook != NULL)
			peripheral->hook(peripheral->hook_context, 0, logical, &value);
		return 1U | ((uint32_t)value << 8);
	}

	peripheral->writes++;
	if (logical == P_DEVNUMBER && dev == 0U) {
		if (!peripheral->ignore_number)
			peripheral->device_number = data;
		byte_put(peripheral, logical, data);
	} else if (logical == P_INT1) {
		/* The status bits clear when written with one. */
		peripheral->regs[P_INT1] = (uint8_t)((peripheral->regs[P_INT1] & ~data) |
						     peripheral->int1_sticky);
	} else if (logical == P_PAGE1 || logical == P_PAGE2) {
		peripheral->page_writes++;
		if (logical == P_PAGE1)
			peripheral->page1 = data;
		else
			peripheral->page2 = data;
		byte_put(peripheral, logical, data);
	} else {
		if (!model->bank_no_switch &&
		    wire == (peripheral->bank ? P_FRAMECTRL_B0 : P_FRAMECTRL_B1))
			peripheral->bank ^= 1U;
		byte_put(peripheral, logical, data);
	}
	if (peripheral->hook != NULL)
		peripheral->hook(peripheral->hook_context, 1, logical, &data);
	if (peripheral->reset_armed && logical == peripheral->reset_address) {
		peripheral->reset_pending = 1;
		peripheral->reset_gone_at_us = fake_clock_us() + peripheral->reset_gone_us;
		peripheral->reset_back_at_us = fake_clock_us() + peripheral->reset_back_us;
	}
	return 1U;
}

/*
 * Runs one command word on the peripherals and queues the response.
 */
static void
execute(
	struct sdwmodel *model,
	uint32_t word)
{
	struct sdwmodel_peripheral *peripheral;
	unsigned slot;
	unsigned op;
	unsigned dev;
	unsigned address;
	uint8_t data;
	uint32_t response;
	uint32_t peripheral_response;
	uint64_t ready;
	uint64_t now;
	int matched;
	int answered;

	if (!model->running)
		fake_fail(__FILE__, __LINE__, "command word before the manager "
			  "was started");
	if ((reg_get(model, SDWMODEL_SPACE_IP, M_IP_CONTROL) &
	     M_IP_CONTROL_CMD_ACCEPT) == 0)
		fake_fail(__FILE__, __LINE__, "command word before CMD_ACCEPT");

	op = (word >> 28) & 7U;
	dev = (word >> 24) & 15U;
	address = (word >> 8) & 0xFFFFU;
	data = (uint8_t)(word & 0xFFU);
	if (op != 2U && op != 3U)
		fake_fail(__FILE__, __LINE__, "command word with operation %u", op);

	if (model->command_count < SDWMODEL_COMMANDS_MAX)
		model->command_words[model->command_count] = word;
	model->command_count++;
	model->words_written++;

	/* A broadcast write of the idle bank's frame control switches the manager. */
	if (dev == 15U && op == 3U && !model->bank_no_switch &&
	    address == (model->mgr_bank ? P_FRAMECTRL_B0 : P_FRAMECTRL_B1)) {
		model->mgr_bank ^= 1U;
		model->bank_switches++;
	}

	response = 0;
	matched = 0;
	for (slot = 0; slot < SDWMODEL_PERIPHERALS; slot++) {
		peripheral = &model->peripheral[slot];
		if (!peripheral->present || peripheral->regs == NULL)
			continue;
		if (dev == 15U) {
			if (peripheral->device_number == 0U)
				continue;
		} else if (peripheral->device_number != dev) {
			continue;
		}
		matched = 1;
		peripheral_response = peripheral_command(model, peripheral, op, dev,
							 address, data, &answered);
		if (answered)
			response = peripheral_response;
	}
	if (dev == 15U) {
		/* A broadcast is acknowledged by no one unless the test says so. */
		if (model->broadcast_ack && matched)
			response = 1U;
		else
			response = 0;
	}

	if (model->drop_responses)
		return;

	now = fake_clock_us();
	ready = now + model->latency_us;
	if (model->last_ready_us > ready)
		ready = model->last_ready_us;
	ready += model->per_word_us;
	model->last_ready_us = ready;
	rx_push(model, response, ready, 0);

	if (model->extra_count != 0U) {
		if (model->extra_after_words > 0U)
			model->extra_after_words--;
		if (model->extra_after_words == 0U) {
			unsigned padding;

			for (padding = 0; padding < model->extra_count; padding++)
				rx_push(model, 0xDEADBE00U | padding, ready, 0);
			model->extra_count = 0;
		}
	}
}

static uint32_t
cadence_read(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset)
{
	progress(model);
	if (space == SDWMODEL_SPACE_BASE) {
		if (offset == M_B_SLAVE_STAT)
			return slave_status(model);
		if (offset == M_B_STAT) {
			/* The active bank follows the bank switches of the manager. */
			return (reg_get(model, space, offset) & ~M_B_STAT_ACTIVE_BANK) |
			       (model->mgr_bank ? M_B_STAT_ACTIVE_BANK : 0U);
		}
		if (offset == M_B_FIFOSTAT) {
			/*
			 * With ready_on_read set, the status shows no response
			 * until that many reads of it were made, whatever the
			 * time: a response that arrives with the last read.
			 */
			model->fifostat_reads++;
			if (model->ready_on_read != 0U &&
			    model->fifostat_reads < model->ready_on_read)
				return 0;
			return sdwmodel_rx_ready(model) & 0x3FU;
		}
		return reg_get(model, space, offset);
	}
	if (offset >= M_IP_FIFO)
		return rx_pop(model);
	return reg_get(model, space, offset);
}

static void
write_base(
	struct sdwmodel *model,
	uint32_t offset,
	uint32_t value)
{
	uint32_t old;
	uint32_t need;

	old = reg_get(model, SDWMODEL_SPACE_BASE, offset);
	switch (offset) {
	case M_B_CONTROL:
		if (value & M_B_CONTROL_SOFT_RST) {
			/* A soft reset starts the sequence over. */
			model->running = 0;
			model->startup_stage = STEP_SOFT;
			model->startup_seen = BIT(STEP_SOFT);
		}
		if (value & M_B_CONTROL_CMD_RST) {
			startup_step(model, STEP_CMD_RST, BIT(STEP_SOFT) | BIT(STEP_CLOCK));
			rx_flush(model);
		}
		if (value & M_B_CONTROL_HW_RST)
			startup_step(model, STEP_HW_RST, STEPS_UPTO(STEP_INTERRUPTS));
		reg_set(model, SDWMODEL_SPACE_BASE, offset,
			value & ~M_B_CONTROL_CMD_RST);
		break;
	case M_B_UPDATE:
		if ((value & 1U) == 0U)
			break;
		old = reg_get(model, SDWMODEL_SPACE_BASE, M_B_CONTROL);
		if (old & M_B_CONTROL_SOFT_RST) {
			/* The commit of the soft reset itself. */
		} else if (old & M_B_CONTROL_HW_RST) {
			startup_step(model, STEP_COMMIT_HW, STEPS_UPTO(STEP_HW_RST));
			model->running = 1;
			/* The link comes up from a reset: the peripherals start over. */
			peripherals_bus_reset(model);
		} else {
			startup_step(model, STEP_COMMIT, BIT(STEP_SOFT) | BIT(STEP_CLOCK) |
				     BIT(STEP_CMD_RST) | BIT(STEP_ACCEPT) |
				     BIT(STEP_WAKE) | BIT(STEP_BUS_REL) |
				     BIT(STEP_IP_CONFIG));
		}
		model->update_pending = 1;
		model->update_done_us = fake_clock_us() + model->update_delay_us;
		reg_set(model, SDWMODEL_SPACE_BASE, offset, 1U);
		break;
	case M_B_SHAPE_INIT:
	case M_B_SSP0:
	case M_B_SSP1:
	case M_B_CLK0:
	case M_B_CLK1:
		startup_step(model, STEP_CLOCK, BIT(STEP_SOFT));
		reg_set(model, SDWMODEL_SPACE_BASE, offset, value);
		break;
	case M_B_CONFIG:
		if ((value & M_B_CONFIG_BUS_REL) == 0U)
			startup_step(model, STEP_BUS_REL, BIT(STEP_SOFT));
		reg_set(model, SDWMODEL_SPACE_BASE, offset, value);
		break;
	case M_B_INTMASK:
	case M_B_SLAVE_INTMASK0:
	case M_B_SLAVE_INTMASK1:
		if (offset == M_B_INTMASK &&
		    (value & (M_B_INT_RX_WL | M_B_INT_DPINT)) != 0U)
			fake_fail(__FILE__, __LINE__, "INTMASK 0x%x enables the "
				  "response watermark or the port cause", value);
		if (value != 0U) {
			need = STEPS_UPTO(STEP_COMMIT);
			startup_step(model, STEP_INTERRUPTS, need);
		}
		reg_set(model, SDWMODEL_SPACE_BASE, offset, value);
		break;
	case M_B_INTSTAT:
	case M_B_SLAVE_INTSTAT0:
	case M_B_SLAVE_INTSTAT1:
		/* Write one to clear. */
		reg_set(model, SDWMODEL_SPACE_BASE, offset, old & ~value);
		break;
	case M_B_SLAVE_STAT:
	case M_B_FIFOSTAT:
		fake_fail(__FILE__, __LINE__, "write of the read-only register "
			  "0x%x", offset);
		break;
	default:
		reg_set(model, SDWMODEL_SPACE_BASE, offset, value);
		break;
	}
}

static void
write_ip(
	struct sdwmodel *model,
	uint32_t offset,
	uint32_t value)
{
	uint32_t old;

	if (offset >= M_IP_FIFO) {
		execute(model, value);
		return;
	}
	old = reg_get(model, SDWMODEL_SPACE_IP, offset);
	if (offset == M_IP_CONFIG) {
		startup_step(model, STEP_IP_CONFIG, BIT(STEP_SOFT));
		if (value & M_IP_CONFIG_MMASTER)
			fake_fail(__FILE__, __LINE__, "IP_MCP_CONFIG sets MMASTER");
		reg_set(model, SDWMODEL_SPACE_IP, offset, value);
		return;
	}
	if (offset == M_IP_CONTROL) {
		if ((old & M_IP_CONTROL_CMD_ACCEPT) == 0U &&
		    (value & M_IP_CONTROL_CMD_ACCEPT) != 0U)
			startup_step(model, STEP_ACCEPT, BIT(STEP_SOFT));
		if ((old & M_IP_CONTROL_WAKE_BLOCK) != 0U &&
		    (value & M_IP_CONTROL_WAKE_BLOCK) == 0U)
			startup_step(model, STEP_WAKE, BIT(STEP_SOFT) | BIT(STEP_ACCEPT));
		/* The software reset bit clears at once and is not kept. */
		reg_set(model, SDWMODEL_SPACE_IP, offset, value & ~0x20U);
		return;
	}
	reg_set(model, SDWMODEL_SPACE_IP, offset, value);
}

static void
cadence_write(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset,
	uint32_t value)
{
	progress(model);
	if (space == SDWMODEL_SPACE_BASE)
		write_base(model, offset, value);
	else
		write_ip(model, offset, value);
	progress(model);
}

void
sdwmodel_cadence_init(
	struct sdwmodel *model,
	uint32_t window)
{
	static const uint32_t base_ranges[][2] = {
		{ 0x00U, 0x08U }, { 0x10U, 0x1CU }, { 0x20U, 0x24U },
		{ 0x28U, 0x2CU }, { 0x30U, 0x34U }, { 0x38U, 0x3CU },
		{ 0x40U, 0x4CU }, { 0x50U, 0x64U }, { 0x78U, 0x80U }
	};
	unsigned index;

	model->cadence = 1;
	model->window = window;
	model->per_word_us = 21U;
	model->running = 0;
	model->startup_stage = 0;
	model->startup_seen = 0;
	for (index = 0; index < sizeof(base_ranges) / sizeof(base_ranges[0]); index++)
		sdwmodel_allow(model, SDWMODEL_SPACE_BASE, base_ranges[index][0],
			       base_ranges[index][1]);
	sdwmodel_allow(model, SDWMODEL_SPACE_IP, 0x00U, 0x08U);
	sdwmodel_allow(model, SDWMODEL_SPACE_IP, M_IP_FIFO, M_IP_FIFO_END);

	/* Reset values chosen so that a read-modify-write is visible. */
	reg_set(model, SDWMODEL_SPACE_BASE, M_B_CONFIG, M_B_CONFIG_BUS_REL | 0x00000100U);
	reg_set(model, SDWMODEL_SPACE_BASE, M_B_CLK0, 0x00000F05U);
	reg_set(model, SDWMODEL_SPACE_BASE, M_B_CLK1, 0x00000F05U);
	reg_set(model, SDWMODEL_SPACE_BASE, M_B_FIFOLEVEL, 2U);
	reg_set(model, SDWMODEL_SPACE_IP, M_IP_CONFIG, 0x001F00A8U);
	reg_set(model, SDWMODEL_SPACE_IP, M_IP_CONTROL, 0x00000101U);
}

static int
map_offset(
	struct sdwmodel *model,
	uint32_t offset,
	enum sdwmodel_space *space,
	uint32_t *relative)
{
	uint32_t rel;

	if (offset < model->window) {
		fake_fail(__FILE__, __LINE__, "access at 0x%x below the "
			  "manager's window", (unsigned)offset);
		return 0;
	}
	rel = offset - model->window;
	if (rel < 0x4000U) {
		*space = SDWMODEL_SPACE_BASE;
		*relative = rel;
		return 1;
	}
	if (rel < 0x8000U) {
		*space = SDWMODEL_SPACE_IP;
		*relative = rel - 0x4000U;
		return 1;
	}
	fake_fail(__FILE__, __LINE__, "access at 0x%x above the manager's "
		  "window", (unsigned)offset);
	return 0;
}

static uint32_t
io_read32(
	void *context,
	uint32_t offset)
{
	struct sdwmodel *model;
	enum sdwmodel_space space;
	uint32_t rel;

	model = context;
	if (!map_offset(model, offset, &space, &rel))
		return 0;
	return sdwmodel_read32(model, space, rel);
}

static void
io_write32(
	void *context,
	uint32_t offset,
	uint32_t value)
{
	struct sdwmodel *model;
	enum sdwmodel_space space;
	uint32_t rel;

	model = context;
	if (!map_offset(model, offset, &space, &rel))
		return;
	sdwmodel_write32(model, space, rel, value);
}

static uint8_t
io_read8(void *context, uint32_t offset)
{
	(void)context;
	fake_fail(__FILE__, __LINE__, "8-bit read at 0x%x of a 32-bit space",
		  (unsigned)offset);
	return 0xFFU;
}

static void
io_write8(void *context, uint32_t offset, uint8_t value)
{
	(void)context;
	(void)value;
	fake_fail(__FILE__, __LINE__, "8-bit write at 0x%x of a 32-bit space",
		  (unsigned)offset);
}

static uint16_t
io_read16(void *context, uint32_t offset)
{
	(void)context;
	fake_fail(__FILE__, __LINE__, "16-bit read at 0x%x of a 32-bit space",
		  (unsigned)offset);
	return 0xFFFFU;
}

static void
io_write16(void *context, uint32_t offset, uint16_t value)
{
	(void)context;
	(void)value;
	fake_fail(__FILE__, __LINE__, "16-bit write at 0x%x of a 32-bit space",
		  (unsigned)offset);
}

static void
io_update_shared32(void *context, uint32_t offset, uint32_t mask, uint32_t value)
{
	(void)context;
	(void)mask;
	(void)value;
	fake_fail(__FILE__, __LINE__, "shared update at 0x%x of the manager's "
		  "window", (unsigned)offset);
}

static void
io_spin_us(void *context, unsigned microseconds)
{
	((struct sdwmodel *)context)->spin_calls++;
	if (microseconds > ACE_IO_SPIN_MAX_US)
		fake_fail(__FILE__, __LINE__, "spin of %u us", microseconds);
	fake_clock_advance_us(microseconds);
}

static void
io_sleep_us(void *context, unsigned microseconds)
{
	((struct sdwmodel *)context)->sleep_calls++;
	if (fake_spinlocks_held() != 0)
		fake_fail(__FILE__, __LINE__, "sleep_us with a spinlock held");
	if (((struct sdwmodel *)context)->sleep_log_count < 256U)
		((struct sdwmodel *)context)->sleep_log[((struct sdwmodel *)context)->sleep_log_count] = microseconds;
	((struct sdwmodel *)context)->sleep_log_count++;
	if (((struct sdwmodel *)context)->sleep_hook != NULL)
		((struct sdwmodel *)context)->sleep_hook(((struct sdwmodel *)context)->sleep_hook_context);
	fake_clock_advance_us(microseconds);
}

static uint64_t
io_now_us(void *context)
{
	(void)context;
	return fake_clock_us();
}

const struct drv_ace_io *
sdwmodel_io(
	struct sdwmodel *model)
{
	model->io.context = model;
	model->io.read8 = io_read8;
	model->io.write8 = io_write8;
	model->io.read16 = io_read16;
	model->io.write16 = io_write16;
	model->io.read32 = io_read32;
	model->io.write32 = io_write32;
	model->io.update_shared32 = io_update_shared32;
	model->io.spin_us = io_spin_us;
	model->io.sleep_us = io_sleep_us;
	model->io.now_us = io_now_us;
	return &model->io;
}

void
sdwmodel_poke(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset,
	uint32_t value)
{
	reg_set(model, space, offset, value);
}

uint32_t
sdwmodel_peek(
	const struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset)
{
	return reg_get(model, space, offset);
}

void
sdwmodel_raise(
	struct sdwmodel *model,
	uint32_t intstat_bits)
{
	reg_set(model, SDWMODEL_SPACE_BASE, M_B_INTSTAT,
		reg_get(model, SDWMODEL_SPACE_BASE, M_B_INTSTAT) | intstat_bits);
}

void
sdwmodel_raise_slave(
	struct sdwmodel *model,
	unsigned which,
	uint32_t bits)
{
	uint32_t offset;

	offset = which == 0U ? M_B_SLAVE_INTSTAT0 : M_B_SLAVE_INTSTAT1;
	reg_set(model, SDWMODEL_SPACE_BASE, offset,
		reg_get(model, SDWMODEL_SPACE_BASE, offset) | bits);
}

void
sdwmodel_inject_response(
	struct sdwmodel *model,
	uint32_t word,
	unsigned delay_us,
	int survives)
{
	rx_push(model, word, fake_clock_us() + delay_us, survives);
}

void
sdwmodel_pad_after(
	struct sdwmodel *model,
	unsigned words,
	unsigned count)
{
	model->extra_after_words = words;
	model->extra_count = count;
}

unsigned
sdwmodel_command_count(
	const struct sdwmodel *model)
{
	return model->command_count;
}

uint32_t
sdwmodel_command_word(
	const struct sdwmodel *model,
	unsigned index)
{
	return index < SDWMODEL_COMMANDS_MAX ? model->command_words[index] : 0;
}

uint32_t
sdwmodel_read32(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset)
{
	uint32_t value;

	if (!allowed(model, space, offset)) {
		fake_fail(__FILE__, __LINE__, "read of offset 0x%x outside "
			  "the %s space", (unsigned)offset,
			  space == SDWMODEL_SPACE_IP ? "IP" : "base");
		return 0;
	}
	if (model->cadence)
		value = cadence_read(model, space, offset);
	else
		memcpy(&value, &model->space[space][offset], 4);
	trace_add(model, space, 0, offset, value);
	return value;
}

void
sdwmodel_write32(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset,
	uint32_t value)
{
	if (!allowed(model, space, offset)) {
		fake_fail(__FILE__, __LINE__, "write of offset 0x%x outside "
			  "the %s space", (unsigned)offset,
			  space == SDWMODEL_SPACE_IP ? "IP" : "base");
		return;
	}
	trace_add(model, space, 1, offset, value);
	if (model->cadence)
		cadence_write(model, space, offset, value);
	else
		memcpy(&model->space[space][offset], &value, 4);
}

void
sdwmodel_attach(
	struct sdwmodel *model,
	unsigned slot,
	const uint8_t device_id[6])
{
	if (slot >= SDWMODEL_PERIPHERALS) {
		fake_fail(__FILE__, __LINE__, "no peripheral slot %u", slot);
		return;
	}
	free(model->peripheral[slot].regs);
	free(model->peripheral[slot].paged);
	memset(&model->peripheral[slot], 0, sizeof(model->peripheral[slot]));
	model->peripheral[slot].present = 1;
	memcpy(model->peripheral[slot].device_id, device_id, 6);
	model->peripheral[slot].interrupt_mask = 0x07;
	model->peripheral[slot].regs = calloc(SDWMODEL_REGS_SIZE, 1);
	if (model->peripheral[slot].regs == NULL) {
		fake_fail(__FILE__, __LINE__, "peripheral registers out of memory");
		return;
	}
	/* The six identification registers start at wire address 0x50. */
	memcpy(model->peripheral[slot].regs + 0x50, device_id, 6);
}

size_t
sdwmodel_trace_count(
	const struct sdwmodel *model)
{
	return model->trace_count;
}

const struct sdwmodel_access *
sdwmodel_trace_at(
	const struct sdwmodel *model,
	size_t index)
{
	return index < model->trace_count ? &model->trace[index] : NULL;
}

void
sdwmodel_peripheral_set_byte(
	struct sdwmodel *model,
	unsigned slot,
	uint32_t address,
	uint8_t value)
{
	if (slot >= SDWMODEL_PERIPHERALS || model->peripheral[slot].regs == NULL) {
		fake_fail(__FILE__, __LINE__, "no peripheral in slot %u", slot);
		return;
	}
	byte_put(&model->peripheral[slot], address, value);
	if (address == P_PAGE1)
		model->peripheral[slot].page1 = value;
	if (address == P_PAGE2)
		model->peripheral[slot].page2 = value;
}

uint8_t
sdwmodel_peripheral_get_byte(
	const struct sdwmodel *model,
	unsigned slot,
	uint32_t address)
{
	if (slot >= SDWMODEL_PERIPHERALS || model->peripheral[slot].regs == NULL) {
		fake_fail(__FILE__, __LINE__, "no peripheral in slot %u", slot);
		return 0;
	}
	return byte_get(&model->peripheral[slot], address);
}

void
sdwmodel_peripheral_set_word(
	struct sdwmodel *model,
	unsigned slot,
	uint32_t address,
	uint32_t value)
{
	unsigned index;

	for (index = 0; index < 4U; index++)
		sdwmodel_peripheral_set_byte(model, slot, address + index,
					     (uint8_t)((value >> (8U * index)) & 0xFFU));
}

uint32_t
sdwmodel_peripheral_get_word(
	const struct sdwmodel *model,
	unsigned slot,
	uint32_t address)
{
	uint32_t value;
	unsigned index;

	value = 0;
	for (index = 0; index < 4U; index++)
		value |= (uint32_t)sdwmodel_peripheral_get_byte(model, slot,
								address + index) << (8U * index);
	return value;
}

void
sdwmodel_peripheral_reset(
	struct sdwmodel *model,
	unsigned slot)
{
	if (slot >= SDWMODEL_PERIPHERALS || model->peripheral[slot].regs == NULL) {
		fake_fail(__FILE__, __LINE__, "no peripheral in slot %u", slot);
		return;
	}
	peripheral_reset_state(&model->peripheral[slot]);
}

void
sdwmodel_peripheral_arm_reset(
	struct sdwmodel *model,
	unsigned slot,
	uint32_t address,
	unsigned gone_us,
	unsigned back_us)
{
	if (slot >= SDWMODEL_PERIPHERALS || model->peripheral[slot].regs == NULL) {
		fake_fail(__FILE__, __LINE__, "no peripheral in slot %u", slot);
		return;
	}
	model->peripheral[slot].reset_armed = 1;
	model->peripheral[slot].reset_address = address;
	model->peripheral[slot].reset_gone_us = gone_us;
	model->peripheral[slot].reset_back_us = back_us;
}

void
sdwmodel_set_sleep_hook(
	struct sdwmodel *model,
	void (*hook)(void *context),
	void *context)
{
	model->sleep_hook = hook;
	model->sleep_hook_context = context;
}

void
sdwmodel_peripheral_set_hook(
	struct sdwmodel *model,
	unsigned slot,
	sdwmodel_hook_fn hook,
	void *context)
{
	if (slot >= SDWMODEL_PERIPHERALS || model->peripheral[slot].regs == NULL) {
		fake_fail(__FILE__, __LINE__, "no peripheral in slot %u", slot);
		return;
	}
	model->peripheral[slot].hook = hook;
	model->peripheral[slot].hook_context = context;
}

unsigned
sdwmodel_peripheral_page_writes(
	const struct sdwmodel *model,
	unsigned slot)
{
	return slot < SDWMODEL_PERIPHERALS ? model->peripheral[slot].page_writes : 0;
}
