/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SD card slot's controller of the Moonphaser SoC v1 (mp1).
 *
 * The controller sends one command at a time and moves its data through one
 * FIFO of 128 words, 512 bytes, which the CPU fills or empties (programmed
 * I/O).  It stops the card clock while the FIFO cannot take or give a word,
 * so a transfer loses nothing however slow the CPU is.  The driver takes no
 * interrupt: it polls the status, spinning for a short time and then
 * sleeping between the looks.
 *
 * Data is read with preemption off, so that the FIFO of a running transfer is
 * not left full while another thread runs; the time preemption stays off is
 * bounded (see struct mp1_mmc_hold).  A write pushes one block at a time into
 * the empty FIFO with preemption off and sleeps between the blocks.
 *
 * The card clock the driver reports and counts its time-outs in comes from
 * the divider read back from the controller.
 *
 * The card itself is handled by the SD memory card layer (sd-card.c), which
 * calls the four operations of struct drv_sd_host_ops one at a time under its
 * own mutex; the watcher of the slots (mmc-slot.c) notices a card that is
 * taken out.
 */

#include <drivers/platform/mp1/mp1-mmc.h>

#include <drivers/mmc/mmc-slot.h>
#include <drivers/mmc/sd-card.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/cpu.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/pmem.h>
#include <uapi/errno.h>

/*
 * The controller's registers, offsets from the node's reg.  Every register is
 * 32 bits wide and is read and written whole.
 *
 * Values referenced: Lumiere GPU 370cd66a rtl/soc/mp1/sdio/mp_sdio.v
 * (the register map at its head)
 */
#define MP1_MMC_CONTROL			0x00U
#define MP1_MMC_CLOCK_DIVIDER		0x04U
#define MP1_MMC_COMMAND			0x08U
#define MP1_MMC_ARGUMENT		0x0cU
#define MP1_MMC_BLOCK_SIZE		0x10U
#define MP1_MMC_BLOCK_COUNT		0x14U
#define MP1_MMC_STATUS			0x18U
#define MP1_MMC_IRQ_STATUS		0x1cU
#define MP1_MMC_IRQ_ENABLE		0x20U
#define MP1_MMC_RESPONSE0		0x24U
#define MP1_MMC_DATA			0x34U
#define MP1_MMC_TIMEOUT			0x38U

/* The end of the registers, which the node's reg must cover. */
#define MP1_MMC_REGISTERS_END		0x3cU

/*
 * The control register's bits.  SOFT_RESET, the two FIFO clears and
 * INIT_CLOCKS act once, when written.
 *
 * Values referenced: Lumiere GPU 370cd66a rtl/soc/mp1/sdio/mp_sdio.v (CTRL)
 */
#define MP1_MMC_CONTROL_CLOCK_ENABLE	0x01U
#define MP1_MMC_CONTROL_4BIT		0x02U
#define MP1_MMC_CONTROL_SOFT_RESET	0x04U
#define MP1_MMC_CONTROL_TX_CLEAR	0x08U
#define MP1_MMC_CONTROL_RX_CLEAR	0x10U
#define MP1_MMC_CONTROL_INIT_CLOCKS	0x20U

/*
 * The command register's fields: the index, the response to take, the checks,
 * the data and the start.
 *
 * Values referenced: Lumiere GPU 370cd66a rtl/soc/mp1/sdio/mp_sdio.v (CMD)
 */
#define MP1_MMC_COMMAND_INDEX		0x003fU
#define MP1_MMC_COMMAND_SHORT		0x0040U
#define MP1_MMC_COMMAND_LONG		0x0080U
#define MP1_MMC_COMMAND_CHECK_CRC	0x0100U
#define MP1_MMC_COMMAND_CHECK_BUSY	0x0200U
#define MP1_MMC_COMMAND_DATA		0x0400U
#define MP1_MMC_COMMAND_WRITE		0x0800U
#define MP1_MMC_COMMAND_START		0x8000U

/*
 * The status register's bits and fields.  The done and error bits stay until
 * the next accepted start; START_DROPPED says a start was thrown away.
 *
 * Values referenced: Lumiere GPU 370cd66a rtl/soc/mp1/sdio/mp_sdio.v (STATUS)
 */
#define MP1_MMC_STATUS_COMMAND_BUSY	0x00000001U
#define MP1_MMC_STATUS_DATA_BUSY	0x00000002U
#define MP1_MMC_STATUS_COMMAND_DONE	0x00000008U
#define MP1_MMC_STATUS_DATA_DONE	0x00000010U
#define MP1_MMC_STATUS_COMMAND_TIMEOUT	0x00000020U
#define MP1_MMC_STATUS_COMMAND_CRC	0x00000040U
#define MP1_MMC_STATUS_DATA_TIMEOUT	0x00000080U
#define MP1_MMC_STATUS_DATA_CRC		0x00000100U
#define MP1_MMC_STATUS_WRITE_NAK	0x00000200U
#define MP1_MMC_STATUS_TX_EMPTY		0x00000400U
#define MP1_MMC_STATUS_RX_EMPTY		0x00001000U
#define MP1_MMC_STATUS_RX_FULL		0x00002000U
#define MP1_MMC_STATUS_INIT_BUSY	0x00004000U
#define MP1_MMC_STATUS_START_DROPPED	0x00008000U
#define MP1_MMC_STATUS_TX_LEVEL		0x00ff0000U
#define MP1_MMC_STATUS_RX_LEVEL_SHIFT	24U
#define MP1_MMC_STATUS_ALL_BUSY		(MP1_MMC_STATUS_COMMAND_BUSY | MP1_MMC_STATUS_DATA_BUSY | MP1_MMC_STATUS_INIT_BUSY)
#define MP1_MMC_STATUS_DATA_ERRORS	(MP1_MMC_STATUS_DATA_TIMEOUT | MP1_MMC_STATUS_DATA_CRC | MP1_MMC_STATUS_WRITE_NAK)
#define MP1_MMC_STATUS_COMMAND_ERRORS	(MP1_MMC_STATUS_COMMAND_TIMEOUT | MP1_MMC_STATUS_COMMAND_CRC)

/*
 * The interrupt status bits, which are written back to be cleared.
 *
 * Values referenced: Lumiere GPU 370cd66a rtl/soc/mp1/sdio/mp_sdio.v
 * (IRQ_STAT)
 */
#define MP1_MMC_IRQ_COMMAND_DONE	0x1U
#define MP1_MMC_IRQ_ALL			0x7U

/*
 * The data and busy time of a command that has neither, in card clocks.  The
 * controller caps the response wait at 256 clocks, four times what the SD
 * specification allows a card.
 *
 * Value referenced: Lumiere GPU 370cd66a rtl/soc/mp1/sdio/mp_sdio.v
 * (TIMEOUT)
 */
#define MP1_MMC_RESPONSE_CLOCKS		1024U

/* The clock of the peripherals when the tree names none, and the identification clock. */
#define MP1_MMC_DEFAULT_SOURCE_HZ	100000000ULL
#define MP1_MMC_IDENTIFY_HZ		400000ULL

/* The fastest card clock of the default speed, and of high speed. */
#define MP1_MMC_DEFAULT_SPEED_HZ	25000000ULL
#define MP1_MMC_HIGH_SPEED_HZ		50000000ULL

/* The fastest card clock when the tree gives no usable max-frequency: below what any board allows. */
#define MP1_MMC_SAFE_HZ			12500000ULL

/*
 * The largest divider the clock divider register holds.  A controller may
 * take a smaller divider than it can run at and read back the one in effect
 * (0 acting and reading as 1).
 *
 * Behavior referenced: Lumiere GPU 01dbca37 rtl/soc/mp1/sdio/mp_sdio.v
 * (CLKDIV)
 */
#define MP1_MMC_DIVIDER_MAX		65535ULL

/*
 * The commands whose data error is written after CMD12 stopped the transfer.
 *
 * Values referenced: OpenBSD sys/dev/sdmmc/sdmmcreg.h, master
 * 859883f17cb8e20088fece5398547e4264ad30b3 (MMC_*, SD_* commands)
 */
#define MP1_MMC_STOP_TRANSMISSION	12U
#define MP1_MMC_READ_SINGLE		17U
#define MP1_MMC_READ_MULTIPLE		18U
#define MP1_MMC_WRITE_SINGLE		24U
#define MP1_MMC_WRITE_MULTIPLE		25U

/* The unit number of the slot's card, which names its disk mmcblk0. */
#define MP1_MMC_UNIT			0U

/*
 * The most blocks one command moves.  A read keeps preemption off for about
 * the time its blocks take on the wire, so a run stays short.
 */
#define MP1_MMC_RUN_BLOCKS		32U

/* The bytes of one FIFO word. */
#define MP1_MMC_WORD_BYTES		4U

/*
 * The waits, in microseconds: how long the driver spins before it sleeps
 * between looks, how long it sleeps, and how long the engine, a command, the
 * busy time of a card and the data may take.  The data and busy deadlines
 * are software backstops behind the controller's own time-out.
 */
#define MP1_MMC_SPIN_US			200U
#define MP1_MMC_SLEEP_US		1000U
#define MP1_MMC_IDLE_US			10000U
#define MP1_MMC_COMMAND_US		100000U
#define MP1_MMC_BUSY_US			2000000U
#define MP1_MMC_STALL_US		2000000U

/* How long a changed clock divider and a clock that was just switched on take. */
#define MP1_MMC_CLOCK_SETTLE_US		10U
#define MP1_MMC_POWER_UP_US		1000U

/*
 * The bounds of a read's time with preemption off: released after this long
 * without a word to take, and after this long at all.
 */
#define MP1_MMC_HOLD_IDLE_US		2000U
#define MP1_MMC_HOLD_LIMIT_US		4000U

/* Words read between preemption-limit checks while data is flowing. */
#define MP1_MMC_HOLD_CHECK_WORDS	64U

/* The values a read of an absent block gives when it does not fault. */
#define MP1_MMC_ABSENT_ONES		0xffffffffU
#define MP1_MMC_ABSENT_POISON		0xdeadbeefU

/*
 * The one controller of the slot.
 *
 * It is filled by the attach and kept for the life of the system.  The card
 * layer calls the operations one at a time under its mutex, which protects
 * every field.
 */
struct mp1_mmc {
	volatile uint8_t *registers;

	/* The clock of the peripherals, which the card clock is divided from, and the card clock in hertz. */
	uint64_t source_hz;
	uint64_t card_hz;

	/* The card clock a new card is identified at: 400 kHz, or less when the board allows less. */
	uint64_t identify_hz;

	/* The frequency of the monotonic counter the waits are measured by. */
	uint64_t counter_hz;

	/* What the control register holds between the one-time bits: the clock enable and the bus width. */
	uint32_t control;

	/* The status last read, which a failed command reports. */
	uint32_t status;

	/* Data reads run, how many of them met a full FIFO, and data errors, for the log. */
	uint64_t runs;
	uint64_t full_seen;
	uint64_t data_faults;

	/* A data error still to be written to the log, its status and its direction. */
	int report_due;
	uint32_t report_status;
	int report_write;
};

/*
 * The time a read has had preemption off, and since when it has had no word
 * to take, in counter ticks.
 */
struct mp1_mmc_hold {
	uint64_t since;
	uint64_t progress;
};

/* The one controller. */
static struct mp1_mmc mp1_mmc_state;

/* Nonzero once an attach was tried; set by the boot thread alone. */
static int mp1_mmc_tried;

static int mp1_reset(void *context);
static int mp1_set_clock(void *context, uint64_t hz, uint64_t *actual);
static int mp1_set_bus_width(void *context, uint32_t lines);
static int mp1_send_command(void *context, struct drv_sd_command *command);
static uint32_t read_register(const struct mp1_mmc *mmc, uint32_t offset);
static void write_register(struct mp1_mmc *mmc, uint32_t offset, uint32_t value);
static void write_control(struct mp1_mmc *mmc, uint32_t extra);
static uint32_t read_status(struct mp1_mmc *mmc);
static uint32_t clock_divider(uint64_t source_hz, uint64_t hz);
static int counter_now(uint64_t *now);
static uint64_t counter_ticks(const struct mp1_mmc *mmc, uint64_t microseconds);
static int wait_status(struct mp1_mmc *mmc, uint32_t set, uint32_t clear, uint64_t microseconds, uint32_t *status);
static int wait_idle(struct mp1_mmc *mmc);
static int stop_engine(struct mp1_mmc *mmc);
static uint32_t command_word(const struct drv_sd_command *command);
static enum drv_sd_fault start_command(struct mp1_mmc *mmc, struct drv_sd_command *command, struct mp1_mmc_hold *hold);
static enum drv_sd_fault finish_command(struct mp1_mmc *mmc, struct drv_sd_command *command);
static void read_response(struct mp1_mmc *mmc, struct drv_sd_command *command);
static enum drv_sd_fault status_fault(uint32_t status);
static enum drv_sd_fault read_data(struct mp1_mmc *mmc, struct drv_sd_command *command, struct mp1_mmc_hold *hold);
static enum drv_sd_fault write_data(struct mp1_mmc *mmc, struct drv_sd_command *command);
static enum drv_sd_fault finish_data(struct mp1_mmc *mmc, struct drv_sd_command *command, enum drv_sd_fault fault);
static void note_data_fault(struct mp1_mmc *mmc, const struct drv_sd_command *command);
static void report_data_fault(struct mp1_mmc *mmc);
static int fault_errno(enum drv_sd_fault fault);
static void hold_begin(struct mp1_mmc_hold *hold);
static void hold_wait(struct mp1_mmc *mmc, struct mp1_mmc_hold *hold, uint64_t now);
static void hold_breathe(struct mp1_mmc *mmc, struct mp1_mmc_hold *hold, uint64_t now);
static void hold_end(void);
static uint64_t read_clock_rate(const struct drv_fdt *fdt, uint32_t node);
static uint32_t read_number(const struct drv_fdt *fdt, uint32_t node, const char *name, uint32_t fallback);
static uint32_t read_max_frequency(const struct drv_fdt *fdt, uint32_t node);
static int has_property(const struct drv_fdt *fdt, uint32_t node, const char *name);

/* What the card layer calls. */
static const struct drv_sd_host_ops mp1_mmc_ops = {
	.send_command = mp1_send_command,
	.set_clock = mp1_set_clock,
	.set_bus_width = mp1_set_bus_width,
	.reset = mp1_reset
};

/*
 * Brings up the SD card slot's controller and publishes its card as mmcblk0.
 */
int
drv_mp1_mmc_attach(
	const struct drv_fdt *fdt,
	struct disk **disk)
{
	struct mp1_mmc *mmc;
	struct drv_sd_host host;
	struct mmc_slot_config slot;
	uint64_t address;
	uint64_t size;
	uint64_t source_hz;
	uint64_t counter_hz;
	uint64_t now;
	uint32_t node;
	uint32_t status;
	uint32_t width;
	uint32_t maximum;
	uint32_t limit;
	void *mapped;
	bool counted;
	bool enabled;
	int high_speed;
	int error;

	/* Refuses nothing to read from or nowhere to put the disk. */
	if (fdt == NULL || disk == NULL)
		return EINVAL;

	/* The slot has one controller, which is brought up once. */
	if (mp1_mmc_tried)
		return EALREADY;
	mp1_mmc_tried = 1;
	*disk = NULL;

	/* Finds the controller; a tree without it, or with it switched off, has no slot. */
	error = drv_fdt_find_compatible(fdt, "lumiere,mp1-sdio", DRV_FDT_NO_NODE, &node);
	if (error != 0)
		return ENOENT;
	enabled = drv_fdt_node_enabled(fdt, node);
	if (!enabled)
		return ENOENT;

	/* Finds the controller's registers, which must cover all that are used. */
	error = drv_fdt_reg(fdt, node, 0, &address, &size);
	if (error != 0)
		return ENXIO;
	if (size < MP1_MMC_REGISTERS_END)
		return ENXIO;

	/* Finds the clock the card clock is divided from and the counter the waits use. */
	source_hz = read_clock_rate(fdt, node);
	counted = kern_rtc_read_counter(&now, &counter_hz);
	if (!counted || counter_hz == 0)
		return EIO;

	/* Maps the registers as device memory. */
	error = kern_device_map(address, (size_t)size, KERN_DEVICE_UNCACHED, &mapped);
	if (error != 0)
		return error;

	/* Fills the controller's state. */
	mmc = &mp1_mmc_state;
	mmc->registers = mapped;
	mmc->source_hz = source_hz;
	mmc->counter_hz = counter_hz;
	mmc->control = 0;

	/* A read that gives no register's value means the node names no controller. */
	status = read_status(mmc);
	if (status == MP1_MMC_ABSENT_ONES || status == MP1_MMC_ABSENT_POISON) {
		(void)kern_device_unmap(mapped, (size_t)size);
		return ENODEV;
	}

	/* Takes the bus width the board wires. */
	width = read_number(fdt, node, "bus-width", 1U);
	if (width != 4U)
		width = 1U;

	/* Takes the fastest clock the board allows: above the default speed only with high speed. */
	high_speed = has_property(fdt, node, "cap-sd-highspeed");
	limit = (uint32_t)MP1_MMC_DEFAULT_SPEED_HZ;
	if (high_speed)
		limit = (uint32_t)MP1_MMC_HIGH_SPEED_HZ;
	maximum = read_max_frequency(fdt, node);
	if (maximum == 0) {
		maximum = (uint32_t)MP1_MMC_SAFE_HZ;
		kern_logf("mp1-mmc: no usable max-frequency in the tree; the card clock stays at %u Hz at most\n", maximum);
	}
	if (maximum > limit)
		maximum = limit;

	/* A new card is identified at no more than the board allows either. */
	mmc->identify_hz = MP1_MMC_IDENTIFY_HZ;
	if (maximum < mmc->identify_hz)
		mmc->identify_hz = maximum;
	mmc->card_hz = mmc->identify_hz;

	/* Describes the slot to the card layer. */
	kern_memset(&host, 0, sizeof(host));
	host.name = "mp1-mmc";
	host.ops = &mp1_mmc_ops;
	host.context = mmc;
	host.unit = MP1_MMC_UNIT;
	host.bus_width = width;
	host.max_frequency = maximum;
	host.run_blocks = MP1_MMC_RUN_BLOCKS;

	/* Brings the card up and publishes it. */
	error = drv_sd_card_attach(&host, disk);
	if (error != 0) {
		(void)kern_device_unmap(mapped, (size_t)size);
		return error;
	}

	/* Watches the slot for the card being taken out and put back; it has no detect pin. */
	slot.unit = MP1_MMC_UNIT;
	slot.check = drv_sd_card_check;
	slot.attach = drv_sd_card_reattach;
	slot.card_present = NULL;
	slot.context = NULL;
	error = mmc_slot_register(&slot, *disk);
	if (error != 0)
		kern_logf("mp1-mmc: the slot is not watched (%d)\n", error);

	/* Succeeded: the slot's card is a disk. */
	return 0;
}

/*
 * Starts the controller over: the engine stopped, 400 kHz, one data line, and
 * the 80 clocks a card needs after power-up.  No command goes to the card.
 */
static int
mp1_reset(
	void *context)
{
	struct mp1_mmc *mmc;
	uint64_t actual;
	int error;

	/* Writes a data error that no command stopping a transfer followed. */
	mmc = context;
	report_data_fault(mmc);

	/* Resets the state machine and the FIFOs; the clock stops and the bus is one line. */
	write_register(mmc, MP1_MMC_CONTROL, MP1_MMC_CONTROL_SOFT_RESET);
	mmc->control = MP1_MMC_CONTROL_CLOCK_ENABLE;
	error = wait_idle(mmc);
	if (error != 0)
		return EIO;

	/* Takes no interrupt, and forgets what was pending. */
	write_register(mmc, MP1_MMC_IRQ_ENABLE, 0);
	write_register(mmc, MP1_MMC_IRQ_STATUS, MP1_MMC_IRQ_ALL);

	/* Sets the identification clock and switches the clock on. */
	error = mp1_set_clock(mmc, mmc->identify_hz, &actual);
	if (error != 0)
		return error;
	write_control(mmc, 0);
	kern_usleep_range(MP1_MMC_POWER_UP_US, MP1_MMC_POWER_UP_US);

	/* Sends the card the clocks it waits for. */
	write_control(mmc, MP1_MMC_CONTROL_INIT_CLOCKS);
	error = wait_idle(mmc);
	if (error != 0)
		return EIO;

	/* Succeeded: the controller is as after power-up. */
	return 0;
}

/* Sets the card clock to the fastest rate that does not exceed hz and reports it. */
static int
mp1_set_clock(
	void *context,
	uint64_t hz,
	uint64_t *actual)
{
	struct mp1_mmc *mmc;
	uint32_t divider;
	int error;

	/* A clock of no rate cannot be set. */
	mmc = context;
	if (hz == 0)
		return EINVAL;

	/* The divider changes only while the engine is idle. */
	error = wait_idle(mmc);
	if (error != 0)
		return EIO;

	/* Sets the divider and gives the clock time to change. */
	divider = clock_divider(mmc->source_hz, hz);
	write_register(mmc, MP1_MMC_CLOCK_DIVIDER, divider);
	kern_usleep_range(MP1_MMC_CLOCK_SETTLE_US, MP1_MMC_CLOCK_SETTLE_US);

	/* Takes the divider in effect, which may be slower than the one written. */
	divider = read_register(mmc, MP1_MMC_CLOCK_DIVIDER) & (uint32_t)MP1_MMC_DIVIDER_MAX;

	/* Keeps the rate that results, which the time-outs are counted in. */
	mmc->card_hz = mmc->source_hz / (2ULL * ((uint64_t)divider + 1ULL));
	*actual = mmc->card_hz;

	/* Succeeded: the card runs at that rate. */
	return 0;
}

/* Sets how many data lines the controller drives: one or four. */
static int
mp1_set_bus_width(
	void *context,
	uint32_t lines)
{
	struct mp1_mmc *mmc;
	int error;

	/* The controller has one or four lines. */
	mmc = context;
	if (lines != 1U && lines != 4U)
		return EINVAL;

	/* The width changes only while the engine is idle. */
	error = wait_idle(mmc);
	if (error != 0)
		return EIO;

	/* Keeps the width in the control register's shadow and writes it. */
	mmc->control &= ~MP1_MMC_CONTROL_4BIT;
	if (lines == 4U)
		mmc->control |= MP1_MMC_CONTROL_4BIT;
	write_control(mmc, 0);

	/* Succeeded: the controller drives that many lines. */
	return 0;
}

/*
 * Sends one command, moves its data and waits for the end of its busy time.
 *
 * Success or failure, it returns with the engine stopped and the FIFOs empty.
 */
static int
mp1_send_command(
	void *context,
	struct drv_sd_command *command)
{
	struct mp1_mmc *mmc;
	struct mp1_mmc_hold hold;
	enum drv_sd_fault fault;
	uint32_t status;
	unsigned word;
	int error;

	/* Refuses a command the controller cannot express. */
	mmc = context;
	command->fault = DRV_SD_FAULT_HOST;
	command->status = 0;
	if (command->index > MP1_MMC_COMMAND_INDEX || command->response_kind > DRV_SD_RESPONSE_LONG)
		return EINVAL;

	/* Data moves as whole blocks of 8, 64 or 512 bytes, one run at most; a command without data has none. */
	if (command->data == NULL) {
		if (command->block_size != 0 || command->block_count != 0)
			return EINVAL;
	} else {
		if (command->block_size != 8U && command->block_size != 64U && command->block_size != 512U)
			return EINVAL;
		if (command->block_count == 0 || command->block_count > MP1_MMC_RUN_BLOCKS)
			return EINVAL;
	}

	/* Starts with no response and no fault. */
	command->fault = DRV_SD_FAULT_NONE;
	for (word = 0; word < 4U; word++)
		command->response[word] = 0;

	/* Sends the command; a read that was accepted holds preemption off from here. */
	fault = start_command(mmc, command, &hold);

	/* Takes what the command brings: its response and busy time, or its data. */
	if (fault == DRV_SD_FAULT_NONE) {
		if (command->data == NULL) {
			fault = finish_command(mmc, command);
		} else if (command->write) {
			fault = write_data(mmc, command);
			fault = finish_data(mmc, command, fault);
		} else {
			mmc->runs++;
			fault = read_data(mmc, command, &hold);
			fault = finish_data(mmc, command, fault);
		}
	}

	/* A failed command leaves the engine and the FIFOs stopped and empty. */
	status = mmc->status;
	if (fault != DRV_SD_FAULT_NONE) {
		error = stop_engine(mmc);
		if (error != 0)
			fault = DRV_SD_FAULT_HOST;
	}

	/* Records what happened and counts a data error. */
	command->fault = fault;
	command->status = status;
	if (command->data != NULL && (fault == DRV_SD_FAULT_DATA_CRC || fault == DRV_SD_FAULT_DATA_TIMEOUT))
		note_data_fault(mmc, command);

	/* A block command's data error is written once CMD12 has stopped the card's transfer. */
	if (command->index == MP1_MMC_STOP_TRANSMISSION && command->data == NULL)
		report_data_fault(mmc);

	/* Reports the errno that goes with the fault. */
	if (fault != DRV_SD_FAULT_NONE) {
		error = fault_errno(fault);
		return error;
	}

	/* Succeeded: the command and its data are done. */
	return 0;
}

/* Reads one of the controller's registers. */
static uint32_t
read_register(
	const struct mp1_mmc *mmc,
	uint32_t offset)
{
	uint32_t value;

	/* Reads the register. */
	value = kern_mmio_read32(mmc->registers + offset);

	/* Reports its value. */
	return value;
}

/* Writes one of the controller's registers. */
static void
write_register(
	struct mp1_mmc *mmc,
	uint32_t offset,
	uint32_t value)
{
	/* Writes the register. */
	kern_mmio_write32(mmc->registers + offset, value);
}

/* Writes the control register: the shadow and the one-time bits of extra. */
static void
write_control(
	struct mp1_mmc *mmc,
	uint32_t extra)
{
	/* The one-time bits act on this write and are not kept. */
	write_register(mmc, MP1_MMC_CONTROL, mmc->control | extra);
}

/* Reads the status register and keeps it for a failed command's report. */
static uint32_t
read_status(
	struct mp1_mmc *mmc)
{
	/* Reads the register. */
	mmc->status = read_register(mmc, MP1_MMC_STATUS);

	/* Reports the status. */
	return mmc->status;
}

/*
 * Computes the divider of the fastest card clock that does not exceed hz:
 * the card clock is source_hz / (2 * (divider + 1)).
 */
static uint32_t
clock_divider(
	uint64_t source_hz,
	uint64_t hz)
{
	uint64_t divider;

	/* A rate of nothing is taken as the slowest there is. */
	if (hz == 0)
		return (uint32_t)MP1_MMC_DIVIDER_MAX;

	/* Rounds up, so that the rate never goes above the one asked for. */
	divider = (source_hz + 2ULL * hz - 1ULL) / (2ULL * hz);
	if (divider > 0)
		divider--;

	/* The register holds 16 bits. */
	if (divider > MP1_MMC_DIVIDER_MAX)
		divider = MP1_MMC_DIVIDER_MAX;

	/* Reports the divider. */
	return (uint32_t)divider;
}

/* Reads the monotonic counter. */
static int
counter_now(
	uint64_t *now)
{
	uint64_t frequency;
	bool counted;

	/* Without a counter no wait can end. */
	counted = kern_rtc_read_counter(now, &frequency);
	if (!counted)
		return EIO;

	/* Succeeded: the counter's value. */
	return 0;
}

/* Converts a number of microseconds to counter ticks. */
static uint64_t
counter_ticks(
	const struct mp1_mmc *mmc,
	uint64_t microseconds)
{
	uint64_t ticks;

	/* The counter counts counter_hz ticks a second. */
	ticks = mmc->counter_hz * microseconds / 1000000ULL;

	/* Reports the ticks. */
	return ticks;
}

/*
 * Waits until the status has one of the bits in set, or none of the bits in
 * clear (a mask of zero asks nothing).  It spins for a short time, since
 * most commands answer at once, and then sleeps between the looks.
 *
 * Returns 0 with the status, or ETIMEDOUT with the last status read.
 */
static int
wait_status(
	struct mp1_mmc *mmc,
	uint32_t set,
	uint32_t clear,
	uint64_t microseconds,
	uint32_t *status)
{
	uint64_t start;
	uint64_t now;
	uint64_t limit;
	uint64_t spin;
	int late;
	int error;

	/* Takes the time the wait starts at, and how long it spins and lasts. */
	error = counter_now(&start);
	if (error != 0)
		return ETIMEDOUT;
	limit = counter_ticks(mmc, microseconds);
	spin = counter_ticks(mmc, MP1_MMC_SPIN_US);

	/* Looks at the status until it says what is wanted. */
	late = 0;
	for (;;) {
		/* Takes the status. */
		*status = read_status(mmc);
		if ((*status & set) != 0)
			break;
		if (clear != 0 && (*status & clear) == 0)
			break;

		/* A wait that was over before this look is given up on. */
		if (late)
			return ETIMEDOUT;

		/*
		 * A wait that is over looks once more: the CPU may have been
		 * taken away past the deadline after the status was read.
		 */
		error = counter_now(&now);
		if (error != 0)
			return ETIMEDOUT;
		if (now - start >= limit) {
			late = 1;
			continue;
		}

		/* A wait that has spun long enough sleeps between the looks. */
		if (now - start >= spin)
			kern_usleep_range(MP1_MMC_SLEEP_US, MP1_MMC_SLEEP_US);
	}

	/* Succeeded: the status is as wanted. */
	return 0;
}

/*
 * Waits until the engine is idle.  A start, the initialization clocks, the
 * divider and the width are only taken while it is.
 */
static int
wait_idle(
	struct mp1_mmc *mmc)
{
	uint32_t status;
	int error;

	/* Waits until neither the command, the data nor the clocks are busy. */
	error = wait_status(mmc, 0, MP1_MMC_STATUS_ALL_BUSY, MP1_MMC_IDLE_US, &status);
	if (error != 0)
		return error;

	/* Succeeded: the engine is idle. */
	return 0;
}

/*
 * Stops the engine and empties the FIFOs, by a soft reset unless both are so
 * already.  A card clock that is running stops low, after its high half.
 */
static int
stop_engine(
	struct mp1_mmc *mmc)
{
	uint32_t status;
	int quiet;
	int error;

	/* An idle engine with empty FIFOs needs only its flags cleared. */
	status = read_status(mmc);
	quiet = 0;
	if ((status & (MP1_MMC_STATUS_COMMAND_BUSY | MP1_MMC_STATUS_DATA_BUSY)) == 0 &&
	    (status & MP1_MMC_STATUS_TX_EMPTY) != 0 &&
	    (status & MP1_MMC_STATUS_RX_EMPTY) != 0)
		quiet = 1;
	if (quiet) {
		write_register(mmc, MP1_MMC_IRQ_STATUS, MP1_MMC_IRQ_ALL);
		return 0;
	}

	/* Resets the engine and the FIFOs with the clock off, then puts the control register back. */
	write_register(mmc,
		       MP1_MMC_CONTROL,
		       (mmc->control & ~MP1_MMC_CONTROL_CLOCK_ENABLE) | MP1_MMC_CONTROL_SOFT_RESET);
	error = wait_idle(mmc);
	write_control(mmc, 0);
	write_register(mmc, MP1_MMC_IRQ_STATUS, MP1_MMC_IRQ_ALL);

	/* Reports an engine that did not stop. */
	if (error != 0)
		return error;

	/* Succeeded: the engine is stopped and empty. */
	return 0;
}

/* Builds the command register's value for a command. */
static uint32_t
command_word(
	const struct drv_sd_command *command)
{
	uint32_t value;

	/* Every command names its index and is started. */
	value = MP1_MMC_COMMAND_START | (command->index & MP1_MMC_COMMAND_INDEX);

	/* Asks for the response the command expects, with its CRC checked where it has one. */
	switch (command->response_kind) {
	case DRV_SD_RESPONSE_SHORT:
		value |= MP1_MMC_COMMAND_SHORT | MP1_MMC_COMMAND_CHECK_CRC;
		break;
	case DRV_SD_RESPONSE_SHORT_NO_CRC:
		value |= MP1_MMC_COMMAND_SHORT;
		break;
	case DRV_SD_RESPONSE_BUSY:
		value |= MP1_MMC_COMMAND_SHORT | MP1_MMC_COMMAND_CHECK_CRC | MP1_MMC_COMMAND_CHECK_BUSY;
		break;
	case DRV_SD_RESPONSE_LONG:
		value |= MP1_MMC_COMMAND_LONG | MP1_MMC_COMMAND_CHECK_CRC;
		break;
	case DRV_SD_RESPONSE_NONE:
		break;
	}

	/* Marks a command that moves data, and its direction. */
	if (command->data != NULL) {
		value |= MP1_MMC_COMMAND_DATA;
		if (command->write)
			value |= MP1_MMC_COMMAND_WRITE;
	}

	/* Reports the register's value. */
	return value;
}

/*
 * Prepares the registers, starts a command and checks that the controller
 * took the start.  A read holds preemption off from before the start, and
 * keeps it so on success (see struct mp1_mmc_hold).
 *
 * Returns DRV_SD_FAULT_NONE, or DRV_SD_FAULT_HOST.
 */
static enum drv_sd_fault
start_command(
	struct mp1_mmc *mmc,
	struct drv_sd_command *command,
	struct mp1_mmc_hold *hold)
{
	uint32_t timeout;
	uint32_t status;
	uint32_t pending;
	uint32_t value;
	int reading;
	int dropped;
	int error;

	/* A start is only taken by an idle engine, and a waiting one would run later. */
	error = wait_idle(mmc);
	if (error != 0)
		return DRV_SD_FAULT_HOST;

	/* Forgets the flags of the command before, which a lost start would leave. */
	write_register(mmc, MP1_MMC_IRQ_STATUS, MP1_MMC_IRQ_ALL);

	/*
	 * A command with data or a busy time gives the card a second of card
	 * clocks; one with neither only waits for its response.  Data also
	 * starts with empty FIFOs, since a start does not clear them.
	 */
	timeout = MP1_MMC_RESPONSE_CLOCKS;
	if (command->data != NULL || command->response_kind == DRV_SD_RESPONSE_BUSY)
		timeout = (uint32_t)mmc->card_hz;
	if (command->data != NULL)
		write_control(mmc, MP1_MMC_CONTROL_TX_CLEAR | MP1_MMC_CONTROL_RX_CLEAR);
	write_register(mmc, MP1_MMC_TIMEOUT, timeout);
	if (command->data != NULL) {
		write_register(mmc, MP1_MMC_BLOCK_SIZE, command->block_size);
		write_register(mmc, MP1_MMC_BLOCK_COUNT, command->block_count);
	}
	write_register(mmc, MP1_MMC_ARGUMENT, command->argument);

	/* A read's data follows the response at once, so preemption goes off first. */
	reading = 0;
	if (command->data != NULL && !command->write)
		reading = 1;
	if (reading)
		hold_begin(hold);

	/* Starts the command. */
	value = command_word(command);
	write_register(mmc, MP1_MMC_COMMAND, value);

	/*
	 * A start that was taken leaves the engine busy or already done; one
	 * that was dropped says so, and one that was lost leaves neither.
	 */
	status = read_status(mmc);
	pending = read_register(mmc, MP1_MMC_IRQ_STATUS);
	dropped = 0;
	if ((status & MP1_MMC_STATUS_START_DROPPED) != 0)
		dropped = 1;
	else if ((status & (MP1_MMC_STATUS_COMMAND_BUSY | MP1_MMC_STATUS_DATA_BUSY)) == 0 &&
		 (pending & MP1_MMC_IRQ_COMMAND_DONE) == 0)
		dropped = 1;
	if (dropped) {
		if (reading)
			hold_end();
		return DRV_SD_FAULT_HOST;
	}

	/* Succeeded: the command is on its way. */
	return DRV_SD_FAULT_NONE;
}

/*
 * Waits for the response of a command without data, reads it and waits for
 * the end of its busy time.
 */
static enum drv_sd_fault
finish_command(
	struct mp1_mmc *mmc,
	struct drv_sd_command *command)
{
	enum drv_sd_fault fault;
	uint32_t status;
	int error;

	/* Waits for the response, or for the card to fail to give one. */
	error = wait_status(mmc, MP1_MMC_STATUS_COMMAND_DONE, 0, MP1_MMC_COMMAND_US, &status);
	if (error != 0)
		return DRV_SD_FAULT_NO_RESPONSE;

	/* A silent card or a bad response CRC ends the command. */
	fault = status_fault(status & MP1_MMC_STATUS_COMMAND_ERRORS);
	if (fault != DRV_SD_FAULT_NONE)
		return fault;

	/* Takes the response. */
	read_response(mmc, command);

	/* Waits out the busy time of an R1b command; only the data time-out ends a card that never leaves it. */
	if (command->response_kind == DRV_SD_RESPONSE_BUSY) {
		error = wait_status(mmc, MP1_MMC_STATUS_DATA_TIMEOUT, MP1_MMC_STATUS_COMMAND_BUSY, MP1_MMC_BUSY_US, &status);
		if (error != 0)
			return DRV_SD_FAULT_DATA_TIMEOUT;
		if ((status & MP1_MMC_STATUS_DATA_TIMEOUT) != 0)
			return DRV_SD_FAULT_DATA_TIMEOUT;
	}

	/* The engine stays busy a few clocks after the response. */
	error = wait_idle(mmc);
	if (error != 0)
		return DRV_SD_FAULT_HOST;

	/* Succeeded: the command is done. */
	return DRV_SD_FAULT_NONE;
}

/*
 * Reads the response of a command: four words for a long one, one for a
 * short one.  The other response registers of a short response are not read,
 * since a read of the last could take a word from the data FIFO.
 */
static void
read_response(
	struct mp1_mmc *mmc,
	struct drv_sd_command *command)
{
	unsigned word;

	/* A long response holds its bits 31:0 in the first register. */
	if (command->response_kind == DRV_SD_RESPONSE_LONG) {
		for (word = 0; word < 4U; word++)
			command->response[word] = read_register(mmc, MP1_MMC_RESPONSE0 + word * MP1_MMC_WORD_BYTES);
	} else if (command->response_kind != DRV_SD_RESPONSE_NONE) {
		/* A short response is the card's argument in the first register. */
		command->response[0] = read_register(mmc, MP1_MMC_RESPONSE0);
	}
}

/* Names the fault a status shows: the command's errors come before the data's. */
static enum drv_sd_fault
status_fault(
	uint32_t status)
{
	/* A card that did not answer, then a response whose CRC was bad. */
	if ((status & MP1_MMC_STATUS_COMMAND_TIMEOUT) != 0)
		return DRV_SD_FAULT_NO_RESPONSE;
	if ((status & MP1_MMC_STATUS_COMMAND_CRC) != 0)
		return DRV_SD_FAULT_RESPONSE_CRC;

	/* A block whose CRC was wrong, or that the card refused. */
	if ((status & (MP1_MMC_STATUS_DATA_CRC | MP1_MMC_STATUS_WRITE_NAK)) != 0)
		return DRV_SD_FAULT_DATA_CRC;

	/* Data or a busy time that did not come to an end. */
	if ((status & MP1_MMC_STATUS_DATA_TIMEOUT) != 0)
		return DRV_SD_FAULT_DATA_TIMEOUT;

	/* No error bit. */
	return DRV_SD_FAULT_NONE;
}

/*
 * Empties the RX FIFO into the command's buffer until every word is read or an
 * error shows.  The caller holds preemption off (start_command), and it is on
 * again when this returns.
 */
static enum drv_sd_fault
read_data(
	struct mp1_mmc *mmc,
	struct drv_sd_command *command,
	struct mp1_mmc_hold *hold)
{
	enum drv_sd_fault fault;
	uint64_t moved_at;
	uint64_t stall;
	uint64_t now;
	uint32_t total;
	uint32_t done;
	uint32_t level;
	uint32_t status;
	uint32_t word;
	uint32_t index;
	uint32_t check_words;
	uint32_t *aligned_words;
	int full;
	int late;
	int error;

	/* The words of the whole run, when the last one arrived and how long none may arrive. */
	stall = counter_ticks(mmc, MP1_MMC_STALL_US);
	total = command->block_size * command->block_count / MP1_MMC_WORD_BYTES;
	done = 0;
	check_words = 0;
	full = 0;
	late = 0;
	fault = DRV_SD_FAULT_NONE;
	moved_at = hold->progress;

	/* Uses direct 32-bit stores when the destination buffer is word-aligned. */
	aligned_words = NULL;
	if (((uintptr_t)command->data & (MP1_MMC_WORD_BYTES - 1U)) == 0U)
		aligned_words = (uint32_t *)(void *)command->data;

	/* Takes what the FIFO holds, a status read for each burst. */
	while (done < total) {
		/* An error bit ends the loop; the caller settles which fault it is. */
		status = read_status(mmc);
		fault = status_fault(status);
		if (fault != DRV_SD_FAULT_NONE)
			break;
		if ((status & MP1_MMC_STATUS_RX_FULL) != 0)
			full = 1;

		/* Reads the words that are there, never more than are left. */
		level = status >> MP1_MMC_STATUS_RX_LEVEL_SHIFT;
		if (level > total - done)
			level = total - done;
		if (aligned_words != NULL) {
			/* Copies word-aligned bursts straight into the buffer. */
			for (index = 0; index < level; index++) {
				aligned_words[done] = read_register(mmc, MP1_MMC_DATA);
				done++;
			}
		} else {
			/* Copies unaligned bursts byte-safely through kern_memcpy. */
			for (index = 0; index < level; index++) {
				word = read_register(mmc, MP1_MMC_DATA);
				kern_memcpy(command->data + (size_t)done * MP1_MMC_WORD_BYTES, &word, MP1_MMC_WORD_BYTES);
				done++;
			}
		}

		/* The run is over once every word is read. */
		if (done == total)
			break;

		/* Without a word there is nothing to do but wait; with words, preemption gets its turn periodically. */
		if (level == 0) {
			error = counter_now(&now);
			if (error != 0) {
				fault = DRV_SD_FAULT_HOST;
				break;
			}

			/* Records progress from a short burst that did not yet trigger a check. */
			if (check_words != 0) {
				check_words = 0;
				late = 0;
				moved_at = now;
				hold->progress = now;
				hold_breathe(mmc, hold, now);
				continue;
			}

			/*
			 * A card that sends nothing for long enough is given up
			 * on, after one more look: the CPU may have been taken
			 * away past the deadline after the status was read.
			 */
			if (now - moved_at >= stall) {
				if (late) {
					fault = DRV_SD_FAULT_DATA_TIMEOUT;
					break;
				}
				late = 1;
				continue;
			}
			hold_wait(mmc, hold, now);
		} else {
			late = 0;
			check_words += level;
			if (check_words >= MP1_MMC_HOLD_CHECK_WORDS) {
				check_words = 0;
				error = counter_now(&now);
				if (error != 0) {
					fault = DRV_SD_FAULT_HOST;
					break;
				}
				moved_at = now;
				hold->progress = now;
				hold_breathe(mmc, hold, now);
			}
		}
	}

	/* Every path lets preemption back on. */
	hold_end();

	/* Counts a run whose FIFO filled, which stops the card clock. */
	if (full)
		mmc->full_seen++;

	/* Reports how the data moved. */
	return fault;
}

/*
 * Waits for a write's response and then fills the TX FIFO a block at a time,
 * each only once the one before has left it.
 */
static enum drv_sd_fault
write_data(
	struct mp1_mmc *mmc,
	struct drv_sd_command *command)
{
	struct mp1_mmc_hold hold;
	enum drv_sd_fault fault;
	uint32_t words;
	uint32_t status;
	uint32_t block;
	uint32_t index;
	uint32_t word;
	const uint8_t *data;
	const uint32_t *aligned_words;
	int error;

	/* Nothing is put into the FIFO before the card has answered. */
	error = wait_status(mmc, MP1_MMC_STATUS_COMMAND_DONE, 0, MP1_MMC_COMMAND_US, &status);
	if (error != 0)
		return DRV_SD_FAULT_NO_RESPONSE;
	fault = status_fault(status & MP1_MMC_STATUS_COMMAND_ERRORS);
	if (fault != DRV_SD_FAULT_NONE)
		return fault;
	read_response(mmc, command);

	/* Uses direct 32-bit loads when the source buffer is word-aligned. */
	aligned_words = NULL;
	if (((uintptr_t)command->data & (MP1_MMC_WORD_BYTES - 1U)) == 0U)
		aligned_words = (const uint32_t *)(const void *)command->data;

	/* Puts the blocks in one by one. */
	words = command->block_size / MP1_MMC_WORD_BYTES;
	data = command->data;
	for (block = 0; block < command->block_count; block++) {
		/* Waits for the FIFO to be empty, or for the card to refuse what it was given. */
		error = wait_status(mmc,
				    MP1_MMC_STATUS_DATA_ERRORS,
				    MP1_MMC_STATUS_TX_LEVEL,
				    MP1_MMC_STALL_US,
				    &status);
		if (error != 0)
			return DRV_SD_FAULT_DATA_TIMEOUT;
		fault = status_fault(status);
		if (fault != DRV_SD_FAULT_NONE)
			return fault;

		/* Fills the FIFO whole without being switched out in the middle of it. */
		hold_begin(&hold);
		if (aligned_words != NULL) {
			/* Pushes word-aligned blocks straight into the FIFO. */
			for (index = 0; index < words; index++) {
				write_register(mmc, MP1_MMC_DATA, *aligned_words);
				aligned_words++;
			}
		} else {
			/* Pushes unaligned blocks byte-safely through kern_memcpy. */
			for (index = 0; index < words; index++) {
				kern_memcpy(&word, data, MP1_MMC_WORD_BYTES);
				write_register(mmc, MP1_MMC_DATA, word);
				data += MP1_MMC_WORD_BYTES;
			}
		}
		hold_end();
	}

	/* Every block is in the FIFO. */
	return DRV_SD_FAULT_NONE;
}

/*
 * Ends a command with data: waits for the end of the data and looks at every
 * error bit, or settles an error into its fault once the response is in.
 */
static enum drv_sd_fault
finish_data(
	struct mp1_mmc *mmc,
	struct drv_sd_command *command,
	enum drv_sd_fault fault)
{
	enum drv_sd_fault seen;
	uint32_t status;
	int error;

	/* Waits for the last block of the data, and for the engine to be idle. */
	if (fault == DRV_SD_FAULT_NONE) {
		error = wait_status(mmc,
				    MP1_MMC_STATUS_DATA_DONE | MP1_MMC_STATUS_DATA_ERRORS | MP1_MMC_STATUS_COMMAND_ERRORS,
				    0,
				    MP1_MMC_STALL_US,
				    &status);
		if (error != 0) {
			fault = DRV_SD_FAULT_DATA_TIMEOUT;
		} else {
			error = wait_idle(mmc);
			if (error != 0)
				return DRV_SD_FAULT_HOST;
			status = read_status(mmc);
			fault = status_fault(status);
		}
	}
	if (fault == DRV_SD_FAULT_HOST)
		return fault;

	/*
	 * A data error can show before the response is all in, so the command
	 * is waited for first; the command's errors then come before the
	 * data's.  The write path has waited already.
	 */
	if (fault != DRV_SD_FAULT_NONE) {
		error = wait_status(mmc, MP1_MMC_STATUS_COMMAND_DONE, 0, MP1_MMC_COMMAND_US, &status);
		if (error != 0)
			return DRV_SD_FAULT_HOST;
		seen = status_fault(status);
		if (seen != DRV_SD_FAULT_NONE)
			fault = seen;
		if (fault != DRV_SD_FAULT_DATA_CRC && fault != DRV_SD_FAULT_DATA_TIMEOUT)
			return fault;
	}

	/* The response arrived, whatever became of the data. */
	read_response(mmc, command);

	/* Reports how the data moved. */
	return fault;
}

/*
 * Counts a data error and keeps it for the log.  A block read or write is
 * followed by CMD12, which stops the card's transfer, so its error is written
 * after that; any other data command's is written at once.
 */
static void
note_data_fault(
	struct mp1_mmc *mmc,
	const struct drv_sd_command *command)
{
	/* Writes an error still waiting before this one takes its place. */
	report_data_fault(mmc);

	/* Keeps this one. */
	mmc->data_faults++;
	mmc->report_due = 1;
	mmc->report_status = command->status;
	mmc->report_write = command->write;

	/* An error no CMD12 follows is written now. */
	if (command->index != MP1_MMC_READ_SINGLE &&
	    command->index != MP1_MMC_READ_MULTIPLE &&
	    command->index != MP1_MMC_WRITE_SINGLE &&
	    command->index != MP1_MMC_WRITE_MULTIPLE)
		report_data_fault(mmc);
}

/* Writes a data error that is due, with how often reads have met a full FIFO. */
static void
report_data_fault(
	struct mp1_mmc *mmc)
{
	const char *direction;

	/* Nothing is due. */
	if (!mmc->report_due)
		return;
	mmc->report_due = 0;

	/* Names the direction for the log. */
	direction = "read";
	if (mmc->report_write)
		direction = "write";

	/* Writes the status with what is known of the FIFO. */
	kern_logf("mp1-mmc: %s data error (status %08x); %llu of %llu reads found the FIFO full (%llu data errors)\n",
		  direction,
		  mmc->report_status,
		  (unsigned long long)mmc->full_seen,
		  (unsigned long long)mmc->runs,
		  (unsigned long long)mmc->data_faults);
}

/* The errno that goes with a fault. */
static int
fault_errno(
	enum drv_sd_fault fault)
{
	/* A card that did not answer, or data or busy that did not end. */
	if (fault == DRV_SD_FAULT_NO_RESPONSE || fault == DRV_SD_FAULT_DATA_TIMEOUT)
		return ETIMEDOUT;

	/* A response or a block with a bad CRC. */
	if (fault == DRV_SD_FAULT_RESPONSE_CRC || fault == DRV_SD_FAULT_DATA_CRC)
		return EILSEQ;

	/* The controller did not do as told. */
	return EIO;
}

/* Turns preemption off for a read and starts its clocks. */
static void
hold_begin(
	struct mp1_mmc_hold *hold)
{
	int error;

	/* Holds preemption off; a matching hold_end lets it back. */
	kern_preempt_disable();

	/* Takes the time it began, which is also the last progress so far. */
	error = counter_now(&hold->since);
	if (error != 0)
		hold->since = 0;
	hold->progress = hold->since;
}

/*
 * Waits with preemption off for a word to arrive, and lets it on for a
 * sleep when none has for MP1_MMC_HOLD_IDLE_US.
 */
static void
hold_wait(
	struct mp1_mmc *mmc,
	struct mp1_mmc_hold *hold,
	uint64_t now)
{
	uint64_t idle;

	/* A card that is slow to send, not merely a slow burst, lets other threads run. */
	idle = counter_ticks(mmc, MP1_MMC_HOLD_IDLE_US);
	if (now - hold->progress >= idle) {
		hold_end();
		kern_usleep_range(MP1_MMC_SLEEP_US, MP1_MMC_SLEEP_US);
		hold_begin(hold);
		return;
	}

	/* The whole time with preemption off has a limit too. */
	hold_breathe(mmc, hold, now);
}

/* Lets a switch that is due run once preemption has been off for long enough. */
static void
hold_breathe(
	struct mp1_mmc *mmc,
	struct mp1_mmc_hold *hold,
	uint64_t now)
{
	uint64_t limit;

	/* Nothing to do while preemption has not been off for long. */
	limit = counter_ticks(mmc, MP1_MMC_HOLD_LIMIT_US);
	if (now - hold->since < limit)
		return;

	/* Turns preemption on, which runs a deferred switch, and off again. */
	kern_preempt_enable();
	kern_preempt_disable();
	hold->since = now;
}

/* Lets preemption back on at the end of a hold_begin. */
static void
hold_end(
	void)
{
	/* Undoes the hold. */
	kern_preempt_enable();
}

/* Reads the rate of the clock the node names, or the SoC's 100 MHz without one. */
static uint64_t
read_clock_rate(
	const struct drv_fdt *fdt,
	uint32_t node)
{
	uint32_t phandle;
	uint32_t clock;
	uint32_t rate;
	int error;

	/* Finds the clock's node from the reference in clocks. */
	phandle = read_number(fdt, node, "clocks", 0);
	if (phandle == 0)
		return MP1_MMC_DEFAULT_SOURCE_HZ;
	error = drv_fdt_find_phandle(fdt, phandle, &clock);
	if (error != 0)
		return MP1_MMC_DEFAULT_SOURCE_HZ;

	/* Takes its rate; a clock without one is taken as the SoC's. */
	rate = read_number(fdt, clock, "clock-frequency", 0);
	if (rate == 0)
		return MP1_MMC_DEFAULT_SOURCE_HZ;

	/* Reports the rate. */
	return rate;
}

/* Reads a one-cell number property, or the fallback when the node does not have it. */
static uint32_t
read_number(
	const struct drv_fdt *fdt,
	uint32_t node,
	const char *name,
	uint32_t fallback)
{
	const uint8_t *value;
	uint32_t length;
	uint64_t number;
	int error;

	/* Finds the property; a missing or short one gives the fallback. */
	error = drv_fdt_property(fdt, node, name, &value, &length);
	if (error != 0)
		return fallback;
	if (length < 4U)
		return fallback;

	/* Decodes its first cell. */
	number = drv_fdt_cells_value(value, 0, 1U);

	/* Reports the number. */
	return (uint32_t)number;
}

/* Reads the node's max-frequency: 0 when it is missing, or not one cell. */
static uint32_t
read_max_frequency(
	const struct drv_fdt *fdt,
	uint32_t node)
{
	const uint8_t *value;
	uint32_t length;
	uint64_t number;
	int error;

	/* Finds the property, which must be one cell to be taken at its word. */
	error = drv_fdt_property(fdt, node, "max-frequency", &value, &length);
	if (error != 0)
		return 0;
	if (length != 4U)
		return 0;

	/* Decodes the cell. */
	number = drv_fdt_cells_value(value, 0, 1U);

	/* Reports the rate. */
	return (uint32_t)number;
}

/* Reports whether a node has a property, which for a flag means the flag is set. */
static int
has_property(
	const struct drv_fdt *fdt,
	uint32_t node,
	const char *name)
{
	const uint8_t *value;
	uint32_t length;
	int error;

	/* Looks the property up. */
	error = drv_fdt_property(fdt, node, name, &value, &length);
	if (error != 0)
		return 0;

	/* The node has it. */
	return 1;
}
