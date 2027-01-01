/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * An SD Host Controller with an SD memory card, driven by programmed I/O.
 *
 * The driver moves data through the controller's buffer port and polls the
 * controller's interrupt status; it takes no interrupt and uses no DMA.  It
 * brings one SD memory card up from the idle state (identification at
 * 400 kHz, then the transfer clock and the four-line bus when the card takes
 * it) and publishes it as one disk.  A request is moved with one
 * multiple-block command (CMD18 or CMD25) per run of up to SD_RUN_BLOCKS
 * blocks, the controller ending each run with an automatic CMD12, as the SD
 * Host Controller Simplified Specification describes for a transfer without
 * DMA.  A run that fails is moved again one block at a time, each block
 * after the controller and the card were brought back to the transfer
 * state.
 *
 * A request may come as a list of physical pages: each run is staged in
 * a buffer of the unit's own, copied from the pages before a write and to
 * them after a read, so that the block layer can hand down dirty cache
 * lines that are adjacent on the card as one run instead of one line at a
 * time.
 *
 * Every register is reached with 32-bit accesses only, since some
 * controllers (the BCM2711's eMMC2) take no narrower ones.  The board's
 * glue maps the registers, switches the controller's clocks and pins on,
 * and hands the controller over (struct drv_sdhci_config).
 */

#include <drivers/mmc/sdhci.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/disk.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/page.h>
#include <drivers/kapi/pmem.h>
#include <uapi/errno.h>
#include <uapi/sysctl.h>

/* Marks a parameter that the disk operations table passes but this driver does not need. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/* The controller's registers, as offsets from its base. */
#define REG_BLOCK_SIZE 0x04
#define REG_BLOCK_COUNT 0x06
#define REG_ARGUMENT 0x08
#define REG_TRANSFER_MODE 0x0c
#define REG_COMMAND 0x0e
#define REG_RESPONSE0 0x10
#define REG_RESPONSE3 0x1c
#define REG_BUFFER 0x20
#define REG_PRESENT 0x24
#define REG_HOST_CONTROL 0x28
#define REG_POWER_CONTROL 0x29
#define REG_CLOCK_CONTROL 0x2c
#define REG_TIMEOUT_CONTROL 0x2e
#define REG_SOFTWARE_RESET 0x2f
#define REG_INT_STATUS 0x30
#define REG_INT_ENABLE 0x34
#define REG_SIGNAL_ENABLE 0x38
#define REG_AUTO_CMD_ERROR 0x3c
#define REG_CAPABILITIES 0x40
#define REG_HOST_VERSION 0xfe

/* The bits of the present state, the interrupt status, and the command register. */
#define PRESENT_CMD_INHIBIT 0x00000001U
#define PRESENT_DATA_INHIBIT 0x00000002U
#define INT_CMD_COMPLETE 0x00000001U
#define INT_TRANSFER_COMPLETE 0x00000002U
#define INT_BUFFER_WRITE_READY 0x00000010U
#define INT_BUFFER_READ_READY 0x00000020U
#define INT_ERROR 0x00008000U
#define INT_ERROR_MASK 0xffff0000U
#define CMD_RESP_LONG 0x0001U
#define CMD_RESP_SHORT 0x0002U
#define CMD_RESP_BUSY 0x0003U
#define CMD_CRC 0x0008U
#define CMD_INDEX 0x0010U
#define CMD_DATA 0x0020U

/*
 * The bits of the transfer mode register: the block count register counts
 * the blocks of the run, the controller sends CMD12 itself after the last
 * one, the data comes from the card, and the command moves more than one
 * block.
 */
#define XFER_BLOCK_COUNT_ENABLE 0x0002U
#define XFER_AUTO_CMD12 0x0004U
#define XFER_READ 0x0010U
#define XFER_MULTI_BLOCK 0x0020U

/* The bits of the software reset register: the whole controller, or one line. */
#define SOFTWARE_RESET_ALL 0x01U
#define SOFTWARE_RESET_CMD 0x02U
#define SOFTWARE_RESET_DATA 0x04U

/* The bits of the clock control register: the internal clock, its stability, the card clock. */
#define CLOCK_INTERNAL_ENABLE 0x0001U
#define CLOCK_INTERNAL_STABLE 0x0002U
#define CLOCK_CARD_ENABLE 0x0004U

/* Capabilities register voltage support bits. */
#define CAPABILITY_VOLTAGE_3V3 (1U << 24)
#define CAPABILITY_VOLTAGE_3V0 (1U << 25)
#define CAPABILITY_VOLTAGE_1V8 (1U << 26)

/* The capabilities register's slot type, which is 0 for a removable card's slot. */
#define CAPABILITY_SLOT_TYPE_SHIFT 30U
#define CAPABILITY_SLOT_TYPE_MASK 0x3U

/* The bus power voltages, and the longest data time-out the controller counts. */
#define POWER_ON_3V3 0x0fU
#define POWER_ON_3V0 0x0dU
#define POWER_ON_1V8 0x0bU
#define TIMEOUT_LONGEST 0x0eU

/* The bit of the host control register that drives four data lines. */
#define HOST_CONTROL_FOUR_BIT 0x02U

/*
 * The specification version the host version register's low byte reports
 * for version 3.00.  Earlier controllers hold the clock divisor in eight
 * bits as a power of two up to 128; version 3.00 holds it in ten.
 */
#define SPEC_VERSION_3 2U
#define SD_DIVISOR_MAX_V2 0x80U
#define SD_DIVISOR_MAX_V3 0x200U

/* The clock while the card is identified, and the default clock once it is. */
#define SD_IDENTIFY_CLOCK_HZ 400000U
#define SD_DEFAULT_CLOCK_HZ 25000000U

/* The base clock taken when neither the glue nor the capabilities name one. */
#define SD_FALLBACK_BASE_CLOCK_HZ 100000000U

/* The card's state in the R1 status that CMD13 answers with. */
#define CARD_STATE_SHIFT 9
#define CARD_STATE_MASK 0x0fU
#define CARD_STATE_TRANSFER 4U
#define CARD_STATE_DATA 5U
#define CARD_STATE_RECEIVE 6U
#define CARD_STATE_PROGRAM 7U
#define CARD_READY_FOR_DATA 0x00000100U

/*
 * The error bits of the card status that fail a read or a write.
 *
 * Values referenced: Linux v7.2 include/linux/mmc/mmc.h (R1_OUT_OF_RANGE,
 * R1_ADDRESS_ERROR, R1_BLOCK_LEN_ERROR, R1_WP_VIOLATION,
 * R1_CARD_ECC_FAILED, R1_CC_ERROR, R1_ERROR) and drivers/mmc/core/block.c
 * (CMD_ERRORS: which of them a transfer looks at).
 *
 * A CRC error of the command or an illegal command (0x00800000 and
 * 0x00400000) tells of the command before this one, and a card with no
 * transfer to stop sets the latter at the CMD12 of a recovery; neither
 * fails a transfer.  A locked card and the erase and CSD bits are not of a
 * transfer either.
 *
 * Unlike the source, which never looks at the out-of-range bit of a run
 * without a length told in advance, a run is failed for it unless the run
 * ends at the end of the card: there it only tells of the block after.
 */
#define CARD_OUT_OF_RANGE 0x80000000U
#define CARD_COM_CRC_ERROR 0x00800000U
#define CARD_ILLEGAL_COMMAND 0x00400000U
#define CARD_ERRORS (CARD_OUT_OF_RANGE | 0x40000000U | 0x20000000U | 0x04000000U | \
		     0x00200000U | 0x00100000U | 0x00080000U)

/* The bits of the operating conditions ACMD41 answers with: powered up, and high capacity. */
#define OCR_POWERED_UP 0x80000000U
#define OCR_HIGH_CAPACITY 0x40000000U

/* What ACMD41 asks for: high capacity and the 3.2 to 3.4 V window. */
#define OCR_REQUEST 0x40300000U

/* What CMD8 sends: the 2.7 to 3.6 V range and the check pattern. */
#define CMD8_ARGUMENT 0x1aaU

/* What ACMD6 sends for the four-line bus. */
#define ACMD6_FOUR_BIT 2U

/* The microseconds of one second, which the waits below are counted in. */
#define SD_MICROSECONDS_PER_SECOND 1000000ULL

/* How long a reset of the controller or of its lines may take. */
#define SD_RESET_SECONDS 1U

/* How long the internal clock may take to become stable. */
#define SD_CLOCK_SECONDS 1U

/* How long the command and data lines may stay inhibited. */
#define SD_INHIBIT_SECONDS 2U

/*
 * How long the bus power and then the identification clock are left to
 * settle before the card is spoken to.  The reset of the controller
 * switches the bus power off, and a slot whose card supply follows the bus
 * power powers the card up again only at the write that switches it on.
 *
 * Value referenced: Linux v6.12 drivers/mmc/core/core.c (mmc_power_up,
 * power_delay_ms, 10 ms after the power and again after the clock).
 */
#define SD_POWER_SETTLE_MICROSECONDS 10000U

/* How long the card may take to power up after the first ACMD41. */
#define SD_POWER_UP_SECONDS 2U

/*
 * The pause between two ACMD41s while the card powers up, which takes the
 * card tens of milliseconds at least; a card is not asked again at once.
 *
 * Value referenced: OpenBSD sys/dev/sdmmc/sdmmc_mem.c, master
 * 859883f17cb8e20088fece5398547e4264ad30b3 (sdmmc_mem_send_op_cond, 10 ms
 * between the tries).
 */
#define SD_POWER_UP_POLL_MICROSECONDS 10000U

/* How long a command, a data buffer and a read may take before it is abandoned. */
#define SD_COMMAND_SECONDS 2U

/*
 * How long a written block may keep the card busy.  A card that tidies its
 * flash in the background can hold the data line for well over the 250 to
 * 500 ms the specification names, and a block given up while the card is
 * still programming it is a block the next command collides with.
 */
#define SD_WRITE_BUSY_SECONDS 10U

/* How long the card has to come back to the transfer state after an error. */
#define SD_RECOVERY_SECONDS 10U

/* How many times one block is tried, with a recovery between the tries. */
#define SD_TRANSFER_ATTEMPTS 3U

/* How many stop commands one recovery sends to a card stuck in a transfer. */
#define SD_STOP_ATTEMPTS 3U

/* The pause between two status questions while the card is busy. */
#define SD_STATUS_POLL_MICROSECONDS 1000U

/*
 * How the check of a card that may be gone asks: the status a few times,
 * apart, unless a read or a write went through so lately that there is no
 * need to ask at all.
 */
#define SD_CHECK_ATTEMPTS 3U
#define SD_CHECK_PAUSE_MICROSECONDS 100000U
#define SD_CHECK_QUIET_MICROSECONDS 5000000U

/*
 * How many times a card that does not answer as expected is initialized
 * again before it is given up, and the pause between the tries.
 */
#define SD_INIT_ATTEMPTS 3U
#define SD_INIT_PAUSE_MICROSECONDS 10000U

/* How many times ACMD6 is tried after a bus error before reinitializing from CMD0. */
#define SD_ACMD6_ATTEMPTS 3U

/* How many times CMD8 is tried to survive a dropped voltage check answer. */
#define SD_CMD8_ATTEMPTS 3U

/*
 * How many CMD55s in a row an empty slot is allowed to leave unanswered
 * when a new card is looked for.
 */
#define SD_QUIET_MISSES 3U

/* The bytes of one block, the only block length the driver uses. */
#define SD_BLOCK_BYTES 512U

/* The 32-bit words of one block, as the buffer port moves them. */
#define SD_BLOCK_WORDS (SD_BLOCK_BYTES / 4U)

/*
 * The most blocks one multiple-block command moves: 64 KiB, the largest
 * request the disk layer hands down (KERN_IO_BATCH_MAX), and well inside
 * the 16-bit block count register.
 */
#define SD_RUN_BLOCKS 128U

/*
 * The size a card is published with when its CSD gives none: a structure
 * version the driver does not know, or a size that decodes to nothing.
 */
#define SD_UNKNOWN_BLOCK_COUNT 0xffffffffULL

/*
 * How a long response (CMD2's, CMD9's) sits in the four response
 * registers: bits 127:8 of the card's 136-bit answer, the CRC and the end
 * bit dropped, as bits 119:0 of the four words.  A field at bit N of the
 * CSD is at bit N - 8 of the words.
 *
 * Values referenced: SD Host Controller Simplified Specification 4.20,
 * the Response register's mapping of R2; QEMU v10.0.11 hw/sd/sdhci.c
 * (sdhci_send_command, the 16-byte response).
 */
#define RESPONSE_WORDS 4U
#define RESPONSE_DROPPED_BITS 8U

/*
 * The bits of the highest response word that belong to a long response,
 * which has 120 bits.  The eight bits above keep what the register held
 * before, such as a part of the answer to an automatic CMD12.
 */
#define RESPONSE_HIGH_WORD_MASK 0x00ffffffU

/*
 * The fields of the CSD that give the card's size, as the CSD's own bit
 * positions and widths: the structure version (0 for a standard-capacity
 * card, 1 for a high-capacity one); for version 1 the read block length,
 * the device size and its multiplier; for version 2 the device size in
 * 512 KiB units.
 *
 * Values referenced: SD Physical Layer Simplified Specification 9.10,
 * the CSD register (CSD Version 1.0 and CSD Version 2.0 tables).
 */
#define CSD_STRUCTURE_BIT 126U
#define CSD_STRUCTURE_WIDTH 2U
#define CSD_STRUCTURE_VERSION_1 0U
#define CSD_STRUCTURE_VERSION_2 1U
#define CSD_V1_READ_BL_LEN_BIT 80U
#define CSD_V1_READ_BL_LEN_WIDTH 4U
#define CSD_V1_C_SIZE_BIT 62U
#define CSD_V1_C_SIZE_WIDTH 12U
#define CSD_V1_C_SIZE_MULT_BIT 47U
#define CSD_V1_C_SIZE_MULT_WIDTH 3U
#define CSD_V2_C_SIZE_BIT 48U
#define CSD_V2_C_SIZE_WIDTH 22U

/* The 512-byte blocks of one unit of a version 2 device size, 512 KiB. */
#define CSD_V2_BLOCKS_PER_UNIT 1024ULL

/*
 * One controller the driver serves, and the card in its slot.
 *
 * A unit is claimed by a successful drv_sdhci_attach(), or by
 * drv_sdhci_attach_empty() for a slot without a card, and never released;
 * the disk it publishes points back at it through d_data.  A failed call
 * leaves the unit free, so the glue may try the same unit again.
 */
struct sdhci_unit {
	/* The controller's registers, and its bus address for the boot log. */
	volatile uint8_t *base;
	uint64_t physical_base;

	/* The glue's base clock (zero: from the capabilities) and the transfer clock. */
	uint64_t base_clock_hz;
	uint64_t max_clock_hz;

	/* The glue's quirks, and the specification version the controller reports. */
	unsigned quirks;
	unsigned spec_version;

	/* The unit's number, which names its disk. */
	unsigned number;

	/* Nonzero once the unit is taken, by a published disk or as an empty slot to watch. */
	int attached;

	/* What the attach found; card.rca is the card's address. */
	struct drv_sdhci_card card;

	/*
	 * The identity (CID) of the card the attach brought up, as the four
	 * response words without the bits above the answer.  A card
	 * initialized again after an error must have the same one.
	 */
	uint32_t cid[RESPONSE_WORDS];

	/* The published disk, or NULL before the attach finished. */
	struct disk *disk;

	/*
	 * The halves of the register pairs written as one word (see
	 * write_register16): the transfer mode until the command, the block
	 * size until the count.
	 */
	uint16_t transfer_mode;
	uint16_t block_size;

	/* One command at a time: the controller has one set of registers. */
	struct mutex lock;

	/*
	 * Nonzero once the lock is prepared, which the first claim of the
	 * unit does; a lock that may be held is never prepared again.
	 */
	int lock_ready;

	/*
	 * Set once a failed transfer could neither be recovered nor the card
	 * initialized again.  Every later transfer fails at once instead of
	 * waiting out its deadlines, so a sync or a shutdown that meets a dead
	 * card ends with an error rather than hanging.  Under the lock.
	 */
	int failed;

	/*
	 * Nonzero while a slot with a card just put in, or none, is looked at
	 * again: nothing is written to the log.
	 */
	int quiet;

	/*
	 * Nonzero once a read or a write went through, and the counter value
	 * until which that answers for the card being there.  Under the lock.
	 */
	int transfer_recent;
	uint64_t recent_deadline;

	/*
	 * The interrupt status the last failed wait saw, an error or a
	 * time-out.  It is what a failure report shows, since the wait clears
	 * the register.  Under the lock once the disk is published.
	 */
	uint32_t last_error_status;

	/*
	 * Where a run of a request given as a list of pages is staged, one
	 * run (SD_RUN_BLOCKS blocks) long.  NULL when it could not be had;
	 * the disk then takes contiguous buffers only.  Under the lock once
	 * the disk is published.
	 */
	uint8_t *staging;
};

/*
 * The controllers the driver serves, indexed by the glue's unit number.
 *
 * A slot is filled by drv_sdhci_attach() and kept for the kernel's life.
 */
static struct sdhci_unit sdhci_units[DRV_SDHCI_UNIT_MAX];

static uint32_t read_register32(const struct sdhci_unit *unit, unsigned offset);
static uint16_t read_register16(const struct sdhci_unit *unit, unsigned offset);
static uint8_t read_register8(const struct sdhci_unit *unit, unsigned offset);
static void write_register32(struct sdhci_unit *unit, unsigned offset, uint32_t value);
static void write_register16(struct sdhci_unit *unit, unsigned offset, uint16_t value);
static void write_register8(struct sdhci_unit *unit, unsigned offset, uint8_t value);
static int claim_unit(const struct drv_sdhci_config *config, struct sdhci_unit **claimed);
static int start_deadline(uint64_t microseconds, uint64_t *deadline);
static int deadline_passed(uint64_t deadline);
static void pause_microseconds(unsigned microseconds);
static void report_card_detect(const struct drv_sdhci_config *config);
static int bring_up_card(struct sdhci_unit *unit);
static int ask_card(struct sdhci_unit *unit);
static int initialize_checked(struct sdhci_unit *unit, int last);
static void note_transfer(struct sdhci_unit *unit);
static int transfer_is_recent(struct sdhci_unit *unit);
static int reinitialize_card(struct sdhci_unit *unit);
static void pause_bring_up(const struct sdhci_unit *unit, unsigned microseconds);
static int controller_init(struct sdhci_unit *unit, int try_four_bit);
static int configure_bus_width(struct sdhci_unit *unit, int try_four_bit);
static int set_clock(struct sdhci_unit *unit, uint64_t target);
static void read_long_response(const struct sdhci_unit *unit, uint32_t response[RESPONSE_WORDS]);
static uint32_t csd_field(const uint32_t response[RESPONSE_WORDS], unsigned bit, unsigned width);
static uint64_t csd_block_count(const uint32_t response[RESPONSE_WORDS]);
static int command(struct sdhci_unit *unit, uint32_t index, uint32_t argument, uint16_t flags, uint32_t *response);
static int app_command(struct sdhci_unit *unit, uint32_t command_index, uint32_t argument, uint16_t flags, uint32_t *response);
static int wait_bits(struct sdhci_unit *unit, unsigned reg, uint32_t mask, uint32_t expected);
static int wait_interrupt(struct sdhci_unit *unit, uint32_t wanted, unsigned seconds);
static int check_card_status(struct sdhci_unit *unit, uint32_t status, uint32_t ignored);
static int transfer_blocks(struct sdhci_unit *unit, int write, uint64_t block, uint32_t count, void *buffer);
static int wait_programmed(struct sdhci_unit *unit, uint32_t ignored);
static int transfer_block_recovering(struct sdhci_unit *unit, int write, uint64_t block, void *buffer);
static int transfer_run_recovering(struct sdhci_unit *unit, int write, uint64_t block, uint32_t count, uint8_t *data);
static int restore_card(struct sdhci_unit *unit);
static int recover_card(struct sdhci_unit *unit);
static int reset_lines(struct sdhci_unit *unit, uint8_t lines);
static int stop_transmission(struct sdhci_unit *unit);
static int publish_disk(struct sdhci_unit *unit);
static int copy_pages(const struct bio *bio, uint32_t first, uint32_t count, uint8_t *staging, int to_staging);
static int sd_submit(struct disk *disk, struct bio *bio);
static int sd_ioctl(struct disk *disk, unsigned long request, void *argument);

/* The operations of an SD card's disk. */
static const struct disk_ops sd_ops = {
	.submit = sd_submit,
	.ioctl = sd_ioctl
};

/*
 * Claims a controller, brings up the card in its slot and publishes it as a
 * disk.
 *
 * Returns 0 with the disk, EBUSY when the unit number is outside the table
 * or already in use, or the errno of the step that failed; a failed attach
 * leaves no disk and the unit free for another try.
 */
int
drv_sdhci_attach(
	const struct drv_sdhci_config *config,
	struct disk **disk)
{
	struct sdhci_unit *unit;
	int error;

	/* Refuses nowhere to put the disk. */
	if (disk == NULL)
		return EINVAL;

	/* Takes the glue's description into the unit it numbered. */
	error = claim_unit(config, &unit);
	if (error != 0)
		return error;

	/* Starts without a disk, which every failure below leaves. */
	*disk = NULL;

	/* Writes what the slot's card detect says to the boot log. */
	report_card_detect(config);

	/* Brings the card up and publishes it. */
	error = bring_up_card(unit);
	if (error != 0)
		return error;

	/* Succeeded: the unit is taken and the card is a disk. */
	unit->attached = 1;
	*disk = unit->disk;
	return 0;
}

/*
 * Takes a controller whose slot had no card when it was attached, so that
 * drv_sdhci_reattach() can bring up a card that is put in later.
 *
 * Returns 0, EINVAL for a description without registers, EBUSY for a unit
 * that is taken or outside the table, ENODEV for a slot whose card cannot be
 * changed, ENXIO for a controller that does not answer, or the errno of the
 * lock's preparation; a failed call leaves the unit free.
 */
int
drv_sdhci_attach_empty(
	const struct drv_sdhci_config *config)
{
	struct sdhci_unit *unit;
	uint32_t capabilities;
	uint32_t present;
	uint8_t reset;
	int error;

	/* Takes the glue's description into the unit it numbered. */
	error = claim_unit(config, &unit);
	if (error != 0)
		return error;

	/* Reads what the controller advertises and shows. */
	capabilities = read_register32(unit, REG_CAPABILITIES);
	present = read_register32(unit, REG_PRESENT);
	reset = read_register8(unit, REG_SOFTWARE_RESET);

	/* A controller that reads all ones, or never ended its reset, does not answer. */
	if (present == 0xffffffffU)
		return ENXIO;
	if ((reset & SOFTWARE_RESET_ALL) != 0)
		return ENXIO;

	/* Only a removable card's slot (slot type 0) can get a card later; an embedded device is not one. */
	if (((capabilities >> CAPABILITY_SLOT_TYPE_SHIFT) & CAPABILITY_SLOT_TYPE_MASK) != 0)
		return ENODEV;

	/* Leaves the bus without clock and power until the slot is looked at. */
	write_register16(unit, REG_CLOCK_CONTROL, 0);
	write_register8(unit, REG_POWER_CONTROL, 0);

	/* Succeeded: the unit is taken, without a disk. */
	unit->disk = NULL;
	unit->attached = 1;
	return 0;
}

/*
 * Brings up whatever card is in the slot of an attached controller as a new
 * disk, after the disk of the card that was there has been destroyed.
 *
 * The new disk is a new object even when the card is the one that was there:
 * its identity is not compared with the old disk's.  Returns 0 with the disk,
 * EINVAL or ENODEV for a unit that was never attached, or the errno of the
 * step that failed; a failed call leaves no disk and may be repeated.
 */
int
drv_sdhci_reattach(
	unsigned unit_number,
	struct disk **disk)
{
	struct sdhci_unit *unit;
	int error;

	/* Refuses nowhere to put the disk, or a unit that was never attached. */
	if (disk == NULL)
		return EINVAL;
	if (unit_number >= DRV_SDHCI_UNIT_MAX)
		return ENODEV;
	unit = &sdhci_units[unit_number];
	if (!unit->attached)
		return ENODEV;

	/*
	 * Forgets the card that was there.  The old disk is gone, so no request
	 * reaches the unit and its lock is not taken; with no disk, the card's
	 * identity is not compared.
	 */
	*disk = NULL;
	unit->disk = NULL;
	unit->transfer_mode = 0;
	unit->block_size = 0;
	unit->failed = 0;
	unit->last_error_status = 0;
	unit->transfer_recent = 0;

	/*
	 * Brings the card up and publishes it.  An empty slot is looked at this
	 * way every few seconds, so it is quiet, and leaves the bus without
	 * power until the next look.
	 */
	unit->quiet = 1;
	error = bring_up_card(unit);
	unit->quiet = 0;
	if (error != 0) {
		write_register16(unit, REG_CLOCK_CONTROL, 0);
		write_register8(unit, REG_POWER_CONTROL, 0);

		/* Failed: there is no new disk. */
		return error;
	}

	/* Succeeded: the card in the slot is a new disk. */
	*disk = unit->disk;
	return 0;
}

/*
 * Asks whether the card the unit published is still in the slot.
 *
 * The card's status is asked a few times; a card that does not answer is
 * initialized again, which only the same card passes.  Returns 0 when the
 * card is there, ENXIO when it is gone for good, after which every transfer
 * of the unit fails, or ENODEV for a unit that was never attached.  The
 * caller revokes the disk.  No lock is held between its questions and tries;
 * the waits of an initialization sleep under the unit's lock.
 */
int
drv_sdhci_check(
	unsigned unit_number)
{
	struct sdhci_unit *unit;
	unsigned attempt;
	int last;
	int error;

	/* Refuses a unit that was never attached. */
	if (unit_number >= DRV_SDHCI_UNIT_MAX)
		return ENODEV;
	unit = &sdhci_units[unit_number];
	if (!unit->attached)
		return ENODEV;

	/* Asks the card's status; an answer, or a unit already given up, ends the check. */
	for (attempt = 0; attempt < SD_CHECK_ATTEMPTS; attempt++) {
		mutex_lock(&unit->lock);
		error = ask_card(unit);
		mutex_unlock(&unit->lock);
		if (error != EIO)
			return error;

		/* A card that was only busy for a moment answers a little later. */
		kern_usleep_range(SD_CHECK_PAUSE_MICROSECONDS, SD_CHECK_PAUSE_MICROSECONDS);
	}

	/* Initializes the card again; the last try that fails gives the unit up. */
	for (attempt = 0; attempt < SD_INIT_ATTEMPTS; attempt++) {
		last = attempt + 1U == SD_INIT_ATTEMPTS;
		mutex_lock(&unit->lock);
		error = initialize_checked(unit, last);
		mutex_unlock(&unit->lock);
		if (error != EIO)
			return error;
		kern_usleep_range(SD_INIT_PAUSE_MICROSECONDS, SD_INIT_PAUSE_MICROSECONDS);
	}

	/* Not reached: the last try has given the unit up. */
	return ENXIO;
}

/*
 * Copies what the attach of a unit found in its slot.
 *
 * Returns 0, or ENODEV for a unit without a published card.
 */
int
drv_sdhci_card_info(
	unsigned unit_number,
	struct drv_sdhci_card *card)
{
	const struct sdhci_unit *unit;

	/* Refuses nowhere to put the description. */
	if (card == NULL)
		return EINVAL;

	/* Refuses a unit outside the table. */
	if (unit_number >= DRV_SDHCI_UNIT_MAX)
		return ENODEV;

	/* Refuses a unit without a published card. */
	unit = &sdhci_units[unit_number];
	if (!unit->attached)
		return ENODEV;

	/* Succeeded: the card's description. */
	*card = unit->card;
	return 0;
}

/* Reads one 32-bit register of the controller. */
static uint32_t
read_register32(
	const struct sdhci_unit *unit,
	unsigned offset)
{
	uint32_t value;

	/* Reads the word at the offset. */
	value = kern_mmio_read32(unit->base + offset);

	/* Reports the register's contents. */
	return value;
}

/* Reads a 16-bit register out of the word that holds it. */
static uint16_t
read_register16(
	const struct sdhci_unit *unit,
	unsigned offset)
{
	uint32_t word;
	unsigned shift;

	/* Reads the word, and finds the half of it at the offset. */
	word = read_register32(unit, offset & ~3U);
	shift = (offset & 2U) * 8U;

	/* Reports the half. */
	return (uint16_t)(word >> shift);
}

/* Reads an 8-bit register out of the word that holds it. */
static uint8_t
read_register8(
	const struct sdhci_unit *unit,
	unsigned offset)
{
	uint32_t word;
	unsigned shift;

	/* Reads the word, and finds the byte of it at the offset. */
	word = read_register32(unit, offset & ~3U);
	shift = (offset & 3U) * 8U;

	/* Reports the byte. */
	return (uint8_t)(word >> shift);
}

/* Writes one 32-bit register of the controller. */
static void
write_register32(
	struct sdhci_unit *unit,
	unsigned offset,
	uint32_t value)
{
	/* Writes the word at the offset. */
	kern_mmio_write32(unit->base + offset, value);
}

/*
 * Writes a 16-bit register with 32-bit accesses only.
 *
 * Two pairs cannot be written half at a time: writing the command starts
 * it, so the transfer mode must go in the same write, and the block size is
 * written with the block count.  The first half of each pair is kept until
 * the second is written.  Any other register is a read-modify-write of its
 * word.
 */
static void
write_register16(
	struct sdhci_unit *unit,
	unsigned offset,
	uint16_t value)
{
	uint32_t word;
	unsigned shift;

	/* The transfer mode waits for the command. */
	if (offset == REG_TRANSFER_MODE) {
		unit->transfer_mode = value;
		return;
	}

	/* The block size waits for the block count. */
	if (offset == REG_BLOCK_SIZE) {
		unit->block_size = value;
		return;
	}

	/* The command goes out with the transfer mode, which is then used up. */
	if (offset == REG_COMMAND) {
		word = ((uint32_t)value << 16) | unit->transfer_mode;
		write_register32(unit, REG_TRANSFER_MODE, word);
		unit->transfer_mode = 0;
		return;
	}

	/* The block count goes out with the block size. */
	if (offset == REG_BLOCK_COUNT) {
		word = ((uint32_t)value << 16) | unit->block_size;
		write_register32(unit, REG_BLOCK_SIZE, word);
		return;
	}

	/* Replaces the half at the offset; the other half of the word keeps what it holds. */
	word = read_register32(unit, offset & ~3U);
	shift = (offset & 2U) * 8U;
	word &= ~(0xffffU << shift);
	word |= (uint32_t)value << shift;
	write_register32(unit, offset & ~3U, word);
}

/* Writes an 8-bit register as a read-modify-write of the word that holds it. */
static void
write_register8(
	struct sdhci_unit *unit,
	unsigned offset,
	uint8_t value)
{
	uint32_t word;
	unsigned shift;

	/* Replaces the byte at the offset; the other bytes of the word keep what they hold. */
	word = read_register32(unit, offset & ~3U);
	shift = (offset & 3U) * 8U;
	word &= ~(0xffU << shift);
	word |= (uint32_t)value << shift;
	write_register32(unit, offset & ~3U, word);
}

/* Computes the counter value a wait of the given length ends at. */
static int
start_deadline(
	uint64_t microseconds,
	uint64_t *deadline)
{
	uint64_t frequency;
	uint64_t now;
	bool counted;

	/* Reads the monotonic counter; without one no wait can end. */
	counted = kern_rtc_read_counter(&now, &frequency);
	if (!counted)
		return EIO;

	/* Succeeded: the counter value the wait ends at. */
	*deadline = now + frequency * microseconds / SD_MICROSECONDS_PER_SECOND;
	return 0;
}

/* Reports whether the monotonic counter has passed a deadline. */
static int
deadline_passed(
	uint64_t deadline)
{
	uint64_t frequency;
	uint64_t now;
	bool counted;

	/* A counter that cannot be read ends the wait rather than spinning forever. */
	counted = kern_rtc_read_counter(&now, &frequency);
	if (!counted)
		return 1;

	/* The deadline has passed once the counter reaches it. */
	if (now >= deadline)
		return 1;

	/* The wait goes on. */
	return 0;
}

/* Spins for at least the given number of microseconds. */
static void
pause_microseconds(
	unsigned microseconds)
{
	uint64_t deadline;
	int error;
	int passed;

	/* Sets the end of the pause; without a counter the pause is skipped. */
	error = start_deadline(microseconds, &deadline);
	if (error != 0)
		return;

	/* Spins until the counter passes the end of the pause. */
	for (;;) {
		passed = deadline_passed(deadline);
		if (passed)
			break;
	}
}

/*
 * Takes the glue's description into the unit it numbered and prepares the
 * unit's lock.  The unit stays free until the caller marks it taken.
 */
static int
claim_unit(
	const struct drv_sdhci_config *config,
	struct sdhci_unit **claimed)
{
	struct sdhci_unit *unit;
	int error;

	/* Refuses a description without registers. */
	if (config == NULL)
		return EINVAL;
	if (config->registers == NULL)
		return EINVAL;

	/* Refuses a unit number outside the table. */
	if (config->unit >= DRV_SDHCI_UNIT_MAX)
		return EBUSY;

	/* Refuses a unit that is taken. */
	unit = &sdhci_units[config->unit];
	if (unit->attached)
		return EBUSY;

	/* Takes over the glue's description and clears what an earlier failed attach left. */
	unit->base = config->registers;
	unit->physical_base = config->physical_base;
	unit->base_clock_hz = config->base_clock_hz;
	unit->max_clock_hz = config->max_clock_hz;
	unit->quirks = config->quirks;
	unit->number = config->unit;
	unit->disk = NULL;
	unit->transfer_mode = 0;
	unit->block_size = 0;
	unit->failed = 0;
	unit->last_error_status = 0;

	/* A glue that names no transfer clock gets the default speed's. */
	if (unit->max_clock_hz == 0)
		unit->max_clock_hz = SD_DEFAULT_CLOCK_HZ;

	/* Prepares the lock that serializes the unit's commands, once for the unit's life. */
	if (!unit->lock_ready) {
		error = mutex_init(&unit->lock, LOCK_RANK_DISK, "sdhci");
		if (error != 0)
			return error;
		unit->lock_ready = 1;
	}

	/* Succeeded: the unit holds the description. */
	*claimed = unit;
	return 0;
}

/*
 * Waits a pause of the card's bring-up: spinning during the attach, or
 * sleeping afterwards, when the card is looked at or initialized again.
 */
static void
pause_bring_up(
	const struct sdhci_unit *unit,
	unsigned microseconds)
{
	/* An attached unit is only driven by threads that may sleep, with the unit's mutex at most. */
	if (unit->attached) {
		kern_usleep_range(microseconds, microseconds);
		return;
	}

	/* The attach spins. */
	pause_microseconds(microseconds);
}

/*
 * Asks the glue's card detect whether a card is in the slot, for the log.
 *
 * The card is initialized whatever the answer: a detect pin that is wired
 * differently from what the glue expects must not hide a card.
 */
static void
report_card_detect(
	const struct drv_sdhci_config *config)
{
	int present;
	int error;

	/* A slot without a card detect has nothing to report. */
	if (config->card_present == NULL)
		return;

	/* Asks the glue. */
	present = 1;
	error = config->card_present(config->context, &present);
	if (error != 0) {
		kern_logf("sdhci: card detect failed (%d)\n", error);
		return;
	}

	/* Reports an empty slot; the initialization below shows whether it is. */
	if (present == 0)
		kern_logf("sdhci: card detect says absent\n");
}

/*
 * Reads what the controller advertises, brings the card to the transfer
 * state and publishes it as the unit's disk.
 */
static int
bring_up_card(
	struct sdhci_unit *unit)
{
	uint32_t capabilities;
	uint32_t present;
	uint32_t status;
	uint16_t version;
	unsigned attempt;
	int try_four_bit;
	int quiet;
	int error;

	/* Keeps whether this is a silent look at the slot, which ends once the card has answered. */
	quiet = unit->quiet;

	/* Reads what the controller advertises. */
	capabilities = read_register32(unit, REG_CAPABILITIES);
	present = read_register32(unit, REG_PRESENT);
	version = read_register16(unit, REG_HOST_VERSION);

	/* Keeps the capabilities for the card's description and the version for the clock divisor. */
	unit->card.capabilities = capabilities;
	unit->card.rca = 0;
	unit->card.high_capacity = 0;
	unit->card.block_count = SD_UNKNOWN_BLOCK_COUNT;
	unit->card.bus_width = 1U;
	unit->card.card_clock = 0;
	unit->spec_version = (unsigned)(version & 0xffU);

	/* Writes the controller's address and what it advertises to the boot log. */
	if (!quiet) {
		kern_logf_debug(KERN_LOG_CLASS_STORAGE,
				"sdhci: base=%p caps=%x present=%x version=%x\n",
				(void *)(uintptr_t)unit->physical_base,
				capabilities,
				present,
				(unsigned)version);
	}

	/* Resets the controller and brings the card to the transfer state, again after an answer that one bad bit can spoil. */
	for (attempt = 1;; attempt++) {
		try_four_bit = 1;
		if (attempt == SD_INIT_ATTEMPTS)
			try_four_bit = 0;
		error = controller_init(unit, try_four_bit);
		if (error != EIO || attempt == SD_INIT_ATTEMPTS)
			break;
	}

	/* A card that never came up is reported. */
	if (error != 0) {
		if (!quiet) {
			status = read_register32(unit, REG_INT_STATUS);
			present = read_register32(unit, REG_PRESENT);
			kern_logf("sdhci: init error=%u status=%x present=%x\n",
				  (unsigned)error,
				  status,
				  present);
		}

		/* Failed: the card did not come up. */
		return error;
	}

	/* The card answers: from here on a failure is a card's, and is written and waited out as usual. */
	unit->quiet = 0;

	/* Publishes the card as a disk. */
	error = publish_disk(unit);
	if (error != 0)
		return error;

	/* Writes how the card is addressed to the boot log. */
	if (!quiet && unit->card.high_capacity) {
		kern_logf("sdhci: %s ready (block addressing)\n", unit->disk->d_name);
	} else if (!quiet) {
		kern_logf("sdhci: %s ready (byte addressing)\n", unit->disk->d_name);
	}

	/* Succeeded: the card is a disk. */
	return 0;
}

/*
 * Asks the card's status once, for the check of a card that may be gone.
 *
 * Returns 0 when the card answered, or a transfer went through so lately
 * that it need not be asked; ENXIO when the unit is given up; EIO when the
 * card did not answer.  Under the lock.
 */
static int
ask_card(
	struct sdhci_unit *unit)
{
	int recent;
	int error;

	/* A unit given up stays given up. */
	if (unit->failed)
		return ENXIO;

	/* The check is no harsher than ordinary I/O: a transfer just made answers for the card. */
	recent = transfer_is_recent(unit);
	if (recent)
		return 0;

	/* Asks for the status; a failed command leaves the command line reset for the next. */
	error = command(unit, 13, unit->card.rca << 16, CMD_RESP_SHORT | CMD_CRC | CMD_INDEX, NULL);
	if (error != 0)
		return EIO;

	/* Succeeded: the card is there. */
	return 0;
}

/*
 * Initializes a card again that did not answer the check.
 *
 * Returns 0 when the same card answers again, or a transfer has gone
 * through meanwhile; ENXIO after the unit is given up, which another card,
 * an empty slot or the last try does; EIO when it may be tried again.
 * Under the lock.
 */
static int
initialize_checked(
	struct sdhci_unit *unit,
	int last)
{
	int recent;
	int try_four_bit;
	int error;

	/* A unit given up stays given up, and a transfer meanwhile answers for the card. */
	if (unit->failed)
		return ENXIO;
	recent = transfer_is_recent(unit);
	if (recent)
		return 0;

	/* Initializes the card, which only the card of the disk passes. */
	try_four_bit = 1;
	if (last)
		try_four_bit = 0;
	error = controller_init(unit, try_four_bit);
	if (error == 0)
		return 0;

	/* A failure that one bad answer can cause is tried again. */
	if (error != ENXIO && error != ETIMEDOUT && !last)
		return EIO;

	/* The card is gone: every later transfer fails at once. */
	kern_logf("sdhci: the card does not answer (error %d); failing every later transfer\n", error);
	unit->failed = 1;
	return ENXIO;
}

/* Keeps that a read or a write just went through.  Under the lock. */
static void
note_transfer(
	struct sdhci_unit *unit)
{
	int error;

	/* Without a counter no transfer counts as recent. */
	unit->transfer_recent = 0;
	error = start_deadline(SD_CHECK_QUIET_MICROSECONDS, &unit->recent_deadline);
	if (error == 0)
		unit->transfer_recent = 1;
}

/* Tells whether a read or a write went through lately enough to answer for the card.  Under the lock. */
static int
transfer_is_recent(
	struct sdhci_unit *unit)
{
	int passed;

	/* Nothing went through since the card was brought up, or the last time has passed. */
	if (!unit->transfer_recent)
		return 0;
	passed = deadline_passed(unit->recent_deadline);
	if (passed) {
		unit->transfer_recent = 0;
		return 0;
	}

	/* Succeeded: the last transfer was a moment ago. */
	return 1;
}

/*
 * Resets the controller and brings the card from the idle state to the
 * transfer state.
 *
 * The card is identified at 400 kHz (CMD0, CMD8, ACMD41, CMD2, CMD3), its
 * CSD is read for its size (CMD9), it is selected (CMD7), an older card is
 * told the block length (CMD16), and the clock goes up to the transfer
 * clock.  The four-line bus is asked for last (ACMD6) unless try_four_bit
 * is zero; only an explicit R1 refusal keeps the card on one line without
 * returning an error to reinitialize from CMD0.
 */
static int
controller_init(
	struct sdhci_unit *unit,
	int try_four_bit)
{
	uint32_t cid[RESPONSE_WORDS];
	uint32_t csd[RESPONSE_WORDS];
	uint64_t deadline;
	uint64_t blocks;
	uint32_t structure;
	uint32_t response;
	uint8_t pending;
	unsigned attempt;
	unsigned cmd8_attempts;
	unsigned misses;
	int by_block;
	int different;
	int passed;
	int error;

	/* Starts the reset of the whole controller. */
	write_register8(unit, REG_SOFTWARE_RESET, SOFTWARE_RESET_ALL);

	/* Sets how long the controller has to finish the reset. */
	error = start_deadline(SD_RESET_SECONDS * SD_MICROSECONDS_PER_SECOND, &deadline);
	if (error != 0)
		return error;

	/* Waits until the controller clears the reset bit. */
	for (;;) {
		/* The reset is done once its bit reads back clear. */
		pending = (uint8_t)(read_register8(unit, REG_SOFTWARE_RESET) & SOFTWARE_RESET_ALL);
		if (pending == 0)
			break;

		/* A reset that never ends is given up on. */
		passed = deadline_passed(deadline);
		if (passed)
			return ETIMEDOUT;
	}

	/* Forces card detection if requested (e.g. ACPI platforms with GPIO CD). */
	if ((unit->quirks & DRV_SDHCI_QUIRK_FORCE_CD) != 0) {
		write_register8(unit, REG_HOST_CONTROL,
				(uint8_t)(read_register8(unit, REG_HOST_CONTROL) | 0xc0U));
	}

	/* Powers the bus, sets the longest data time-out, and polls every interrupt without signalling it. */
	uint8_t power = POWER_ON_3V3;
	if ((unit->card.capabilities & CAPABILITY_VOLTAGE_3V3) != 0) {
		power = POWER_ON_3V3;
	} else if ((unit->card.capabilities & CAPABILITY_VOLTAGE_3V0) != 0) {
		power = POWER_ON_3V0;
	} else if ((unit->card.capabilities & CAPABILITY_VOLTAGE_1V8) != 0) {
		power = POWER_ON_1V8;
	}
	write_register8(unit, REG_POWER_CONTROL, power);
	write_register8(unit, REG_TIMEOUT_CONTROL, TIMEOUT_LONGEST);
	write_register32(unit, REG_INT_ENABLE, 0xffffffffU);
	write_register32(unit, REG_SIGNAL_ENABLE, 0);

	/* Lets the card's supply settle. */
	pause_bring_up(unit, SD_POWER_SETTLE_MICROSECONDS);

	/* Starts the card clock at the identification rate. */
	error = set_clock(unit, SD_IDENTIFY_CLOCK_HZ);
	if (error != 0) {
		if (!unit->quiet)
			kern_logf("sdhci: clock identification %u\n", (unsigned)error);

		/* Failed: the clock did not become stable. */
		return error;
	}

	/* Gives the card the clocks it counts before its first command. */
	pause_bring_up(unit, SD_POWER_SETTLE_MICROSECONDS);

	/* Puts the card in the idle state. */
	error = command(unit, 0, 0, 0, NULL);
	if (error != 0) {
		if (!unit->quiet)
			kern_logf("sdhci: CMD0 %u\n", (unsigned)error);

		/* Failed: the controller did not send the command. */
		return error;
	}

	/* Tells the card the voltage, retrying a dropped answer unless this is a quiet look. */
	cmd8_attempts = SD_CMD8_ATTEMPTS;
	if (unit->quiet)
		cmd8_attempts = 1U;
	response = 0;
	error = 0;
	for (attempt = 0; attempt < cmd8_attempts; attempt++) {
		response = 0;
		error = command(unit, 8, CMD8_ARGUMENT, CMD_RESP_SHORT | CMD_CRC | CMD_INDEX, &response);
		if (error == 0 && response == CMD8_ARGUMENT)
			break;
		if (error == ETIMEDOUT)
			break;
	}

	/* Logs the CMD8 outcome; an older card that does not answer is still tried with ACMD41. */
	if (error != 0 && !unit->quiet) {
		kern_logf("sdhci: CMD8 error=%u irq=%x\n",
			  (unsigned)error,
			  unit->last_error_status);
	} else if (!unit->quiet) {
		kern_logf_debug(KERN_LOG_CLASS_STORAGE,
				"sdhci: CMD8 response=%x\n", response);
	}

	/* Sets how long the card has to power up; CMD55 goes to address 0 until the card has one. */
	unit->card.rca = 0;
	error = start_deadline(SD_POWER_UP_SECONDS * SD_MICROSECONDS_PER_SECOND, &deadline);
	if (error != 0)
		return error;

	/* Asks the card to power up until it says it has, or the deadline passes. */
	misses = 0;
	for (;;) {
		/* CMD55 says that ACMD41 follows, which goes only to a card that answered it. */
		error = command(unit, 55, unit->card.rca << 16, CMD_RESP_SHORT | CMD_CRC | CMD_INDEX, NULL);
		if (error == 0) {
			misses = 0;
			error = command(unit, 41, OCR_REQUEST, CMD_RESP_SHORT, &response);
		} else {
			misses++;
		}

		/* A card that answers with its power-up bit set is ready. */
		if (error == 0 && (response & OCR_POWERED_UP) != 0)
			break;

		/* A silent look at the slot gives up a slot that answers nothing at once. */
		if (unit->quiet && misses >= SD_QUIET_MISSES)
			return ENODEV;

		/* A card that stays busy past the deadline is given up on below. */
		passed = deadline_passed(deadline);
		if (passed)
			break;

		/* Gives the card time to power up before it is asked again. */
		pause_bring_up(unit, SD_POWER_UP_POLL_MICROSECONDS);
	}

	/* Refuses a card that never answered or never powered up. */
	if (error != 0 || (response & OCR_POWERED_UP) == 0) {
		if (!unit->quiet) {
			kern_logf("sdhci: ACMD41 error=%u irq=%x ocr=%x\n",
				  (unsigned)error,
				  unit->last_error_status,
				  response);
		}

		/* Failed: the card did not power up in time. */
		return ETIMEDOUT;
	}

	/* A high-capacity card is addressed in blocks, an older one in bytes. */
	unit->card.high_capacity = 0;
	if ((response & OCR_HIGH_CAPACITY) != 0)
		unit->card.high_capacity = 1;

	/* Asks the card for its identity, which moves it to the identification state. */
	error = command(unit, 2, 0, CMD_RESP_LONG | CMD_CRC, NULL);
	if (error != 0) {
		if (!unit->quiet)
			kern_logf("sdhci: CMD2 %u\n", (unsigned)error);

		/* Failed: the card did not identify itself. */
		return error;
	}

	/* Reads the card's identity, without the bits that are not the answer's. */
	read_long_response(unit, cid);
	cid[RESPONSE_WORDS - 1U] &= RESPONSE_HIGH_WORD_MASK;

	/*
	 * Refuses another card than the one the disk was published for: the
	 * disk's requests would write the first card's data onto it.
	 */
	different = kern_memcmp(unit->cid, cid, sizeof(cid));
	if (unit->disk != NULL && different != 0) {
		kern_logf("sdhci: another card is in the slot of %s\n", unit->disk->d_name);

		/* Failed: the disk's card was taken out. */
		return ENXIO;
	}

	/* Keeps the identity, for the next time the card is initialized. */
	kern_memcpy(unit->cid, cid, sizeof(cid));

	/* Asks the card for its address on the bus. */
	error = command(unit, 3, 0, CMD_RESP_SHORT | CMD_CRC | CMD_INDEX, &response);
	if (error != 0) {
		if (!unit->quiet)
			kern_logf("sdhci: CMD3 %u\n", (unsigned)error);

		/* Failed: the card published no address. */
		return error;
	}

	/* Refuses the zero address, which no card may take. */
	unit->card.rca = response >> 16;
	if (unit->card.rca == 0)
		return EIO;

	/* Reads the card's CSD. */
	error = command(unit, 9, unit->card.rca << 16, CMD_RESP_LONG | CMD_CRC, NULL);
	if (error != 0) {
		if (!unit->quiet)
			kern_logf("sdhci: CMD9 %u\n", (unsigned)error);

		/* Failed: the card did not send its CSD. */
		return error;
	}

	/*
	 * Takes the card's size from the CSD, which the response registers
	 * hold until the next command.  A CSD that gives no size leaves the
	 * size unknown, as a wrong size would cut the partitions short.
	 */
	read_long_response(unit, csd);
	blocks = csd_block_count(csd);
	unit->card.block_count = SD_UNKNOWN_BLOCK_COUNT;
	if (blocks != 0)
		unit->card.block_count = blocks;

	/* Writes the CSD's version and the size taken from it to the boot log. */
	structure = csd_field(csd, CSD_STRUCTURE_BIT, CSD_STRUCTURE_WIDTH);
	if (!unit->quiet) {
		kern_logf_debug(KERN_LOG_CLASS_STORAGE,
				"sdhci: csd structure=%u blocks=%llu\n",
				(unsigned)structure,
				(unsigned long long)unit->card.block_count);
	}

	/*
	 * Refuses a card whose CSD does not confirm how it is addressed.  A
	 * version 1 CSD belongs to a card addressed by byte and a later one to
	 * a card addressed by block.  The operating conditions say the same,
	 * but arrive without a CRC, and a wrong choice would write every block
	 * to another place on the card.
	 */
	by_block = 0;
	if (structure != CSD_STRUCTURE_VERSION_1)
		by_block = 1;
	if (unit->card.high_capacity != by_block) {
		if (!unit->quiet) {
			kern_logf("sdhci: the card's capacity bit (%d) does not match its CSD structure (%u)\n",
				  (int)unit->card.high_capacity,
				  (unsigned)structure);
		}
		return EIO;
	}

	/* Selects the card, which moves it to the transfer state. */
	error = command(unit, 7, unit->card.rca << 16, CMD_RESP_BUSY | CMD_CRC | CMD_INDEX, NULL);
	if (error != 0) {
		if (!unit->quiet)
			kern_logf("sdhci: CMD7 %u\n", (unsigned)error);

		/* Failed: the card was not selected. */
		return error;
	}

	/* Tells an older card the block length; a high-capacity card's is fixed. */
	if (!unit->card.high_capacity) {
		error = command(unit, 16, SD_BLOCK_BYTES, CMD_RESP_SHORT | CMD_CRC | CMD_INDEX, NULL);
		if (error != 0)
			return error;
	}

	/* Raises the card clock to the transfer rate. */
	error = set_clock(unit, unit->max_clock_hz);
	if (error != 0) {
		if (!unit->quiet)
			kern_logf("sdhci: clock transfer %u\n", (unsigned)error);

		/* Failed: the clock did not become stable. */
		return error;
	}

	/* Configures the bus width, asking for four lines unless this is the last try. */
	error = configure_bus_width(unit, try_four_bit);
	if (error != 0)
		return error;

	/* Succeeded: the card is in the transfer state. */
	return 0;
}

/*
 * Configures the bus width, asking the card for four lines unless this is
 * the last initialization try.
 */
static int
configure_bus_width(
	struct sdhci_unit *unit,
	int try_four_bit)
{
	uint32_t response;
	uint32_t card_errors;
	uint8_t host_control;
	unsigned attempt;
	int error;

	/* Starts on one line, matching the card after CMD0. */
	host_control = read_register8(unit, REG_HOST_CONTROL);
	host_control &= (uint8_t)~HOST_CONTROL_FOUR_BIT;
	write_register8(unit, REG_HOST_CONTROL, host_control);
	unit->card.bus_width = 1U;

	/* The last initialization try stays on one line so a dropped ACMD6 never loses the card. */
	if (!try_four_bit)
		return 0;

	/* Asks for four lines, retrying a bus error before letting the caller reset from CMD0. */
	error = 0;
	response = 0;
	for (attempt = 0; attempt < SD_ACMD6_ATTEMPTS; attempt++) {
		response = 0;
		error = app_command(unit,
				    6,
				    ACMD6_FOUR_BIT,
				    CMD_RESP_SHORT | CMD_CRC | CMD_INDEX,
				    &response);
		if (error != EIO)
			break;
	}

	/* Propagates a bus or controller error so the caller reinitializes from CMD0. */
	if (error != 0)
		return error;

	/* Inspects the card's R1 status: only an explicit refusal leaves the card on one line. */
	card_errors = response & (CARD_ERRORS | CARD_COM_CRC_ERROR | CARD_ILLEGAL_COMMAND);
	if (card_errors == CARD_ILLEGAL_COMMAND) {
		return 0;
	} else if (card_errors != 0) {
		return EIO;
	}

	/* Switches the host to four lines now that the card has accepted them. */
	host_control = read_register8(unit, REG_HOST_CONTROL);
	host_control |= HOST_CONTROL_FOUR_BIT;
	write_register8(unit, REG_HOST_CONTROL, host_control);
	unit->card.bus_width = 4U;

	/* Succeeded: both the card and the host run on four lines. */
	return 0;
}

/*
 * Sets the card clock to the fastest rate at or below the target.
 *
 * The divisor is a power of two that halves the base clock once more each
 * step; a controller older than version 3.00 holds it in eight bits, up to
 * 128.  The internal clock is started, waited for until stable, and only
 * then given to the card.
 */
static int
set_clock(
	struct sdhci_unit *unit,
	uint64_t target)
{
	uint64_t deadline;
	uint64_t base;
	uint32_t capabilities;
	uint32_t divisor;
	uint32_t divisor_max;
	uint32_t encoded;
	uint16_t clock;
	int passed;
	int error;

	/* Takes the base clock the capabilities advertise, in MHz, or the fallback when they say none. */
	capabilities = read_register32(unit, REG_CAPABILITIES);
	base = (uint64_t)((capabilities >> 8) & 0xffU) * 1000000U;
	if (base == 0)
		base = SD_FALLBACK_BASE_CLOCK_HZ;

	/* A base clock the glue knows wins over what the capabilities say. */
	if (unit->base_clock_hz != 0)
		base = unit->base_clock_hz;

	/* Picks the largest divisor the controller's version holds. */
	if (unit->spec_version >= SPEC_VERSION_3) {
		divisor_max = SD_DIVISOR_MAX_V3;
	} else {
		divisor_max = SD_DIVISOR_MAX_V2;
	}

	/* Doubles the divisor until the card clock is at or below the target. */
	divisor = 1;
	while (divisor < divisor_max && base / (2U * divisor) > target)
		divisor <<= 1;

	/* Encodes the divisor: its low eight bits at 15:8, its upper two at 7:6. */
	encoded = (divisor & 0xffU) << 8;
	encoded |= (divisor & 0x300U) >> 2;

	/* Stops the clock, then starts the internal clock at the new rate. */
	write_register16(unit, REG_CLOCK_CONTROL, 0);
	write_register16(unit, REG_CLOCK_CONTROL, (uint16_t)(encoded | CLOCK_INTERNAL_ENABLE));

	/* Sets how long the internal clock has to settle. */
	error = start_deadline(SD_CLOCK_SECONDS * SD_MICROSECONDS_PER_SECOND, &deadline);
	if (error != 0)
		return error;

	/* Waits until the internal clock is stable. */
	for (;;) {
		/* The clock is usable once the controller says it is stable. */
		clock = read_register16(unit, REG_CLOCK_CONTROL);
		if ((clock & CLOCK_INTERNAL_STABLE) != 0)
			break;

		/* A clock that never settles is given up on below. */
		passed = deadline_passed(deadline);
		if (passed)
			break;
	}

	/* Refuses a clock that did not become stable. */
	if ((clock & CLOCK_INTERNAL_STABLE) == 0)
		return ETIMEDOUT;

	/* Gives the clock to the card. */
	write_register16(unit, REG_CLOCK_CONTROL, (uint16_t)(clock | CLOCK_CARD_ENABLE));

	/* Succeeded: the card runs at the divided clock. */
	unit->card.card_clock = base / (2U * divisor);
	return 0;
}

/* Reads the four response registers that hold a long response. */
static void
read_long_response(
	const struct sdhci_unit *unit,
	uint32_t response[RESPONSE_WORDS])
{
	unsigned index;

	/* Reads the words from the lowest bits of the answer up. */
	for (index = 0; index < RESPONSE_WORDS; index++)
		response[index] = read_register32(unit, REG_RESPONSE0 + index * 4U);
}

/*
 * Extracts one field of the CSD from a long response.
 *
 * The bit is the field's lowest bit as the CSD numbers it; the field may
 * span two of the response's words.
 */
static uint32_t
csd_field(
	const uint32_t response[RESPONSE_WORDS],
	unsigned bit,
	unsigned width)
{
	unsigned position;
	unsigned word;
	unsigned shift;
	uint32_t value;
	uint32_t mask;

	/* Finds the field in the words, which lack the CSD's lowest eight bits. */
	position = bit - RESPONSE_DROPPED_BITS;
	word = position / 32U;
	shift = position % 32U;

	/* Takes the field's low part from its word, and the rest from the next one up. */
	value = response[word] >> shift;
	if (shift + width > 32U && word + 1U < RESPONSE_WORDS)
		value |= response[word + 1U] << (32U - shift);

	/* Succeeded: the field, without the bits above it. */
	mask = (1U << width) - 1U;
	return value & mask;
}

/*
 * Computes the card's size in 512-byte blocks from its CSD.
 *
 * A version 1 CSD gives the size as (C_SIZE + 1) * 2^(C_SIZE_MULT + 2)
 * blocks of 2^READ_BL_LEN bytes, a version 2 CSD as (C_SIZE + 1) units of
 * 512 KiB.  Returns 0 for a CSD of any other version, or one whose size
 * is less than a block.
 *
 * Procedure referenced: SD Physical Layer Simplified Specification 9.10,
 * 5.3.2 (C_SIZE, C_SIZE_MULT, READ_BL_LEN) and 5.3.3 (C_SIZE).
 */
static uint64_t
csd_block_count(
	const uint32_t response[RESPONSE_WORDS])
{
	uint64_t bytes;
	uint64_t blocks;
	uint32_t structure;
	uint32_t size;
	uint32_t multiplier;
	uint32_t block_length;

	/* Reads which layout the CSD has. */
	structure = csd_field(response, CSD_STRUCTURE_BIT, CSD_STRUCTURE_WIDTH);

	/* A high-capacity card counts its size in 512 KiB units. */
	if (structure == CSD_STRUCTURE_VERSION_2) {
		size = csd_field(response, CSD_V2_C_SIZE_BIT, CSD_V2_C_SIZE_WIDTH);
		blocks = ((uint64_t)size + 1U) * CSD_V2_BLOCKS_PER_UNIT;

		/* Succeeded: the high-capacity card's size. */
		return blocks;
	}

	/* Refuses a layout the driver does not know, such as an ultra-capacity card's. */
	if (structure != CSD_STRUCTURE_VERSION_1)
		return 0;

	/* A standard-capacity card multiplies its device size by two powers of two. */
	size = csd_field(response, CSD_V1_C_SIZE_BIT, CSD_V1_C_SIZE_WIDTH);
	multiplier = csd_field(response, CSD_V1_C_SIZE_MULT_BIT, CSD_V1_C_SIZE_MULT_WIDTH);
	block_length = csd_field(response, CSD_V1_READ_BL_LEN_BIT, CSD_V1_READ_BL_LEN_WIDTH);
	bytes = ((uint64_t)size + 1U) << (multiplier + 2U);
	bytes <<= block_length;
	blocks = bytes / SD_BLOCK_BYTES;

	/* Succeeded: the standard-capacity card's size, zero when less than a block. */
	return blocks;
}

/*
 * Sends one command and waits for its completion.
 *
 * The response's first word goes to response when the caller asks for it.
 */
static int
command(
	struct sdhci_unit *unit,
	uint32_t index,
	uint32_t argument,
	uint16_t flags,
	uint32_t *response)
{
	uint32_t inhibit;
	int error;

	/* A command with data waits for the data line as well as the command line. */
	inhibit = PRESENT_CMD_INHIBIT;
	if ((flags & CMD_DATA) != 0)
		inhibit |= PRESENT_DATA_INHIBIT;

	/* Waits until the controller takes a command. */
	error = wait_bits(unit, REG_PRESENT, inhibit, 0);
	if (error != 0)
		return error;

	/* Clears the old status, and sends the command with its argument. */
	write_register32(unit, REG_INT_STATUS, 0xffffffffU);
	write_register32(unit, REG_ARGUMENT, argument);
	write_register16(unit, REG_COMMAND, (uint16_t)((index << 8) | flags));

	/*
	 * Waits for the command to complete.  A command that failed leaves the
	 * command line inhibited until the line is reset, so it is reset here
	 * for the next command; the failure is what the caller is told.
	 */
	error = wait_interrupt(unit, INT_CMD_COMPLETE, SD_COMMAND_SECONDS);
	if (error != 0) {
		(void)reset_lines(unit, SOFTWARE_RESET_CMD);
		return error;
	}

	/* Hands the response to a caller that wants it. */
	if (response != NULL)
		*response = read_register32(unit, REG_RESPONSE0);

	/* Succeeded: the card answered. */
	return 0;
}

/* Sends an application command: CMD55 with the card's address, then the command. */
static int
app_command(
	struct sdhci_unit *unit,
	uint32_t command_index,
	uint32_t argument,
	uint16_t flags,
	uint32_t *response)
{
	int error;

	/* Tells the card that an application command follows. */
	error = command(unit, 55, unit->card.rca << 16, CMD_RESP_SHORT | CMD_CRC | CMD_INDEX, NULL);
	if (error != 0)
		return error;

	/* Sends the application command itself. */
	error = command(unit, command_index, argument, flags, response);
	if (error != 0)
		return error;

	/* Succeeded: the card answered the application command. */
	return 0;
}

/* Waits until the masked bits of a register read as expected. */
static int
wait_bits(
	struct sdhci_unit *unit,
	unsigned reg,
	uint32_t mask,
	uint32_t expected)
{
	uint64_t deadline;
	uint32_t bits;
	int passed;
	int error;

	/* Sets how long the bits have to change. */
	error = start_deadline(SD_INHIBIT_SECONDS * SD_MICROSECONDS_PER_SECOND, &deadline);
	if (error != 0)
		return error;

	/* Polls the register until the bits read as expected, or the deadline. */
	for (;;) {
		/* The wait ends once the masked bits read as expected. */
		bits = read_register32(unit, reg) & mask;
		if (bits == expected)
			break;

		/* Bits that never change are given up on. */
		passed = deadline_passed(deadline);
		if (passed)
			return ETIMEDOUT;
	}

	/* Succeeded: the bits read as expected. */
	return 0;
}

/*
 * Waits for the interrupt status to show the wanted event.
 *
 * An error bit ends the wait at once.  Whatever ends the wait other than
 * the wanted event is kept in last_error_status for the failure report,
 * since the status register is cleared here or by the recovery.
 */
static int
wait_interrupt(
	struct sdhci_unit *unit,
	uint32_t wanted,
	unsigned seconds)
{
	uint64_t deadline;
	uint32_t status;
	int passed;
	int error;

	/* Sets the deadline the controller has to answer by. */
	error = start_deadline((uint64_t)seconds * SD_MICROSECONDS_PER_SECOND, &deadline);
	if (error != 0)
		return error;

	/* Polls the status until the event, an error, or the deadline. */
	for (;;) {
		/* An error bit ends the wait, and is acknowledged. */
		status = read_register32(unit, REG_INT_STATUS);
		if ((status & (INT_ERROR | INT_ERROR_MASK)) != 0) {
			unit->last_error_status = status;
			write_register32(unit, REG_INT_STATUS, status);

			/* Failed: the controller reported an error. */
			return EIO;
		}

		/* The wanted event is acknowledged and ends the wait. */
		if ((status & wanted) != 0) {
			write_register32(unit, REG_INT_STATUS, wanted);

			/* Succeeded. */
			return 0;
		}

		/* A controller that never answers is given up on at the deadline. */
		passed = deadline_passed(deadline);
		if (passed) {
			unit->last_error_status = status;
			return ETIMEDOUT;
		}
	}
}

/*
 * Fails a transfer when a card status reports an error of it.
 *
 * The card clears a bit once it has reported it, so an answer that is not
 * looked at loses the error.  last_error_status, the interrupt status of
 * the last failure, is cleared: nothing was wrong on the bus.  The ignored
 * bits do not count.
 */
static int
check_card_status(
	struct sdhci_unit *unit,
	uint32_t status,
	uint32_t ignored)
{
	/* An answer without an error bit passes. */
	if ((status & CARD_ERRORS & ~ignored) == 0)
		return 0;

	/* Says what the card reported. */
	unit->last_error_status = 0;
	kern_logf("sdhci: the card reported an error (card status %08x)\n", status);

	/* Failed: the card could not do what was asked. */
	return EIO;
}

/*
 * Moves a run of 512-byte blocks between the card and the buffer by PIO.
 *
 * One block is moved with CMD17 or CMD24.  More are moved with CMD18 or
 * CMD25: the block count register holds the length of the run, and the
 * controller sends CMD12 by itself once the last block has crossed the
 * bus.  Each block goes through the buffer port once the controller raises
 * buffer read ready or buffer write ready for it.  The run ends with one
 * wait for the transfer-complete interrupt, which the controller raises
 * only when the card has released the data line after programming the
 * last block (and, for a run, after the automatic CMD12).  Between the
 * blocks of a run the controller holds the next block back while the card
 * is busy, so the driver sends one command and waits for completion once
 * per run rather than once per block.
 *
 * The card's answers are looked at for the errors it reports: the
 * command's, and after a write the stop's and the card's status, which is
 * asked once the data has crossed the bus.  A read's stop is not looked at:
 * its transfer-complete interrupt may not wait for the answer, and a card
 * that cannot read stops sending data, which times out.
 */
static int
transfer_blocks(
	struct sdhci_unit *unit,
	int write,
	uint64_t block,
	uint32_t count,
	void *buffer)
{
	uint32_t *words;
	uint32_t argument;
	uint32_t ready;
	uint32_t command_index;
	uint32_t moved;
	uint32_t card_status;
	uint32_t ignored;
	uint32_t stop_status;
	uint32_t card_state;
	uint16_t mode;
	unsigned ready_seconds;
	unsigned completion_seconds;
	unsigned index;
	int error;

	/* A run of no blocks, or one longer than a command is given, is refused. */
	if (count == 0 || count > SD_RUN_BLOCKS)
		return EINVAL;

	/* A run past what a 32-bit argument can name is refused. */
	if (block > 0xffffffffULL - (count - 1U))
		return EINVAL;

	/* A high-capacity card is addressed in blocks, an older one in bytes. */
	if (unit->card.high_capacity) {
		argument = (uint32_t)block;
	} else {
		/* A byte address past what the argument can name is refused, too. */
		if (block > 0xffffffffULL / SD_BLOCK_BYTES)
			return EINVAL;
		argument = (uint32_t)(block * SD_BLOCK_BYTES);
	}

	/* Picks the buffer event and the completion wait of the direction. */
	if (write) {
		ready = INT_BUFFER_WRITE_READY;
		mode = 0;
		completion_seconds = SD_WRITE_BUSY_SECONDS;
	} else {
		ready = INT_BUFFER_READ_READY;
		mode = XFER_READ;
		completion_seconds = SD_COMMAND_SECONDS;
	}

	/* Picks the single-block or the multiple-block command of the direction. */
	if (count == 1U && write) {
		command_index = 24U;
	} else if (count == 1U) {
		command_index = 17U;
	} else if (write) {
		command_index = 25U;
	} else {
		command_index = 18U;
	}

	/*
	 * A run's length is held by the block count register, which counts
	 * down as the blocks cross the bus, and the controller stops the
	 * card with CMD12 when it reaches zero.
	 */
	if (count != 1U) {
		mode |= XFER_MULTI_BLOCK;
		mode |= XFER_BLOCK_COUNT_ENABLE;
		mode |= XFER_AUTO_CMD12;
	}

	/* Describes the run of 512-byte blocks in the direction of the transfer. */
	write_register16(unit, REG_BLOCK_SIZE, SD_BLOCK_BYTES);
	write_register16(unit, REG_BLOCK_COUNT, (uint16_t)count);
	write_register16(unit, REG_TRANSFER_MODE, mode);

	/* Sends the read or write command, which starts the data phase. */
	card_status = 0;
	error = command(unit,
			command_index,
			argument,
			CMD_RESP_SHORT | CMD_CRC | CMD_INDEX | CMD_DATA,
			&card_status);
	if (error != 0)
		return error;

	/* The card's answer says when it refused the command; the recovery ends the data phase. */
	error = check_card_status(unit, card_status, 0);
	if (error != 0)
		return error;

	/* Moves each block through the buffer port once the controller is ready for it. */
	words = buffer;
	for (moved = 0; moved < count; moved++) {
		/*
		 * The first block is ready at once.  Before a later block of
		 * a write the card may still be programming the one before,
		 * and holds the data line busy while it does.
		 */
		ready_seconds = SD_COMMAND_SECONDS;
		if (write && moved != 0)
			ready_seconds = SD_WRITE_BUSY_SECONDS;

		/* Waits until the controller's buffer can take or give the block. */
		error = wait_interrupt(unit, ready, ready_seconds);
		if (error != 0)
			return error;

		/* Moves the block through the buffer port, one word at a time. */
		for (index = 0; index < SD_BLOCK_WORDS; index++) {
			if (write) {
				write_register32(unit, REG_BUFFER, words[index]);
			} else {
				words[index] = read_register32(unit, REG_BUFFER);
			}
		}

		/* The next block follows in the caller's buffer. */
		words += SD_BLOCK_WORDS;
	}

	/* Waits until the run has crossed the bus and a write left the card idle. */
	error = wait_interrupt(unit, INT_TRANSFER_COMPLETE, completion_seconds);
	if (error != 0)
		return error;

	/* A read is done with its data in the buffer. */
	if (!write)
		return 0;

	/* A run that ends at the end of the card may report the block after it. */
	ignored = 0;
	if (count != 1U &&
	    unit->card.block_count != SD_UNKNOWN_BLOCK_COUNT &&
	    block + count == unit->card.block_count)
		ignored = CARD_OUT_OF_RANGE;

	/*
	 * The answer to the automatic CMD12 is kept in the last response
	 * register.  Only a card that was receiving gives the receive state;
	 * a register without the answer holds the top of the CSD, which has
	 * another state there.
	 */
	if (count != 1U) {
		stop_status = read_register32(unit, REG_RESPONSE3);
		card_state = (stop_status >> CARD_STATE_SHIFT) & CARD_STATE_MASK;
		if (card_state == CARD_STATE_RECEIVE) {
			error = check_card_status(unit, stop_status, ignored);
			if (error != 0)
				return error;
		}
	}

	/* Waits until the card has programmed the blocks without reporting an error. */
	error = wait_programmed(unit, ignored);
	if (error != 0)
		return error;

	/* Succeeded: the run is on the card. */
	return 0;
}

/*
 * Asks the card for its status after a write until it has programmed the
 * blocks and is back in the transfer state.
 *
 * The transfer-complete interrupt says the data line was released, not that
 * the card could write what it took; a failure of the programming is told
 * only by the error bits of the status, which every answer reports once.
 * The ignored bits do not count.
 */
static int
wait_programmed(
	struct sdhci_unit *unit,
	uint32_t ignored)
{
	uint64_t deadline;
	uint32_t card_status;
	uint32_t card_state;
	int passed;
	int error;

	/* Sets how long the card may go on programming. */
	error = start_deadline((uint64_t)SD_WRITE_BUSY_SECONDS * SD_MICROSECONDS_PER_SECOND, &deadline);
	if (error != 0)
		return error;

	/* Asks for the status until the card is done. */
	for (;;) {
		/* Asks the card for its status. */
		card_status = 0;
		error = command(unit,
				13,
				unit->card.rca << 16,
				CMD_RESP_SHORT | CMD_CRC | CMD_INDEX,
				&card_status);
		if (error != 0)
			return error;

		/* An error any answer reports fails the write. */
		error = check_card_status(unit, card_status, ignored);
		if (error != 0)
			return error;

		/* A card in the transfer state and ready for data has programmed the blocks. */
		card_state = (card_status >> CARD_STATE_SHIFT) & CARD_STATE_MASK;
		if (card_state == CARD_STATE_TRANSFER && (card_status & CARD_READY_FOR_DATA) != 0)
			break;

		/* A card that stays busy is given up on. */
		passed = deadline_passed(deadline);
		if (passed)
			return ETIMEDOUT;

		/* Gives the card a moment before it is asked again. */
		pause_microseconds(SD_STATUS_POLL_MICROSECONDS);
	}

	/* Succeeded: the blocks are on the card. */
	return 0;
}

/*
 * Moves one block, recovering the controller and the card after a failure.
 *
 * Without the recovery one error leaves the inhibit bits set and every
 * later command times out, so the volume above can neither write its
 * buffers nor be synced at shutdown.  A block is tried again after each
 * recovery; reading or writing the same block again is harmless.  A card
 * that cannot be recovered is initialized again, and one that cannot be
 * initialized either is marked failed.
 */
static int
transfer_block_recovering(
	struct sdhci_unit *unit,
	int write,
	uint64_t block,
	void *buffer)
{
	const char *direction;
	uint32_t present;
	unsigned attempt;
	int error;
	int recovery;

	/* Names the direction in the reports. */
	if (write) {
		direction = "write";
	} else {
		direction = "read";
	}

	/* Tries the block, recovering between the tries. */
	error = EIO;
	for (attempt = 1; attempt <= SD_TRANSFER_ATTEMPTS; attempt++) {
		/* Moves the block; a success after a failure is reported as such. */
		unit->last_error_status = 0;
		error = transfer_blocks(unit, write, block, 1U, buffer);
		if (error == 0) {
			if (attempt > 1) {
				kern_logf("sdhci: %s of block %llu succeeded on attempt %u\n",
					  direction,
					  (unsigned long long)block,
					  attempt);
			}

			/* Succeeded: the block moved. */
			return 0;
		}

		/* Reports the failure with what the controller showed. */
		present = read_register32(unit, REG_PRESENT);
		kern_logf("sdhci: %s of block %llu failed on attempt %u: error %d, interrupt status %x, present state %x\n",
			  direction,
			  (unsigned long long)block,
			  attempt,
			  error,
			  unit->last_error_status,
			  present);

		/* Brings the controller and the card back to the transfer state. */
		recovery = restore_card(unit);
		if (recovery != 0)
			return recovery;
	}

	/* Failed: every attempt failed, though the card took commands again. */
	return error;
}

/*
 * Moves a run of blocks with one command, recovering after a failure.
 *
 * A run that fails may have moved any prefix of its blocks, and which
 * prefix is not known: a write's blocks may be on the card or not, a
 * read's may be in the buffer or not.  After the controller and the card
 * are recovered, the whole run is moved again one block at a time, each
 * block with its own retries; writing or reading a block again is
 * harmless.  A run of one block is the single-block path straight away.
 */
static int
transfer_run_recovering(
	struct sdhci_unit *unit,
	int write,
	uint64_t block,
	uint32_t count,
	uint8_t *data)
{
	const char *direction;
	uint32_t present;
	uint16_t auto_error;
	uint32_t index;
	int error;
	int recovery;

	/* A run of one block has nothing to gain from the multiple-block command. */
	if (count == 1U) {
		error = transfer_block_recovering(unit, write, block, data);
		if (error != 0)
			return error;

		/* Succeeded: the block moved. */
		return 0;
	}

	/* Names the direction in the reports. */
	if (write) {
		direction = "write";
	} else {
		direction = "read";
	}

	/* Moves the run with one command. */
	unit->last_error_status = 0;
	error = transfer_blocks(unit, write, block, count, data);
	if (error == 0) {
		/* Succeeded: the run moved. */
		return 0;
	}

	/* A run the driver refused never reached the controller; there is nothing to recover. */
	if (error == EINVAL)
		return EINVAL;

	/* Reports the failure with what the controller showed, the automatic CMD12 included. */
	auto_error = read_register16(unit, REG_AUTO_CMD_ERROR);
	present = read_register32(unit, REG_PRESENT);
	kern_logf("sdhci: %s of %u blocks at block %llu failed: error %d, interrupt status %x, auto command error %x, present state %x; moving them one block at a time\n",
		  direction,
		  (unsigned)count,
		  (unsigned long long)block,
		  error,
		  unit->last_error_status,
		  (unsigned)auto_error,
		  present);

	/* Brings the controller and the card back to the transfer state. */
	recovery = restore_card(unit);
	if (recovery != 0)
		return recovery;

	/* Moves the run again one block at a time, stopping at the first block that fails. */
	for (index = 0; index < count; index++) {
		error = transfer_block_recovering(unit,
						  write,
						  block + index,
						  data + (size_t)index * SD_BLOCK_BYTES);
		if (error != 0)
			return error;
	}

	/* Succeeded: every block of the run moved on its own. */
	return 0;
}

/*
 * Brings the card back to the transfer state after a failed transfer.
 *
 * The recovery is tried first; a card it cannot bring back is initialized
 * again.  A card that cannot be initialized either is marked failed, and
 * every later transfer fails at once.
 */
static int
restore_card(
	struct sdhci_unit *unit)
{
	int recovery;

	/* Brings the controller and the card back to the transfer state, or initializes the card again. */
	recovery = recover_card(unit);
	if (recovery != 0) {
		kern_logf("sdhci: the card did not return to the transfer state (error %d); initializing it again\n",
			  recovery);
		recovery = reinitialize_card(unit);
	}

	/* A card that cannot be initialized either fails its I/O from now on. */
	if (recovery != 0) {
		kern_logf("sdhci: the card could not be initialized again (error %d); failing every later transfer\n",
			  recovery);
		unit->failed = 1;
		return EIO;
	}

	/* Succeeded: the card takes the next transfer. */
	return 0;
}

/*
 * Initializes a card again that would not return to the transfer state,
 * trying again after a failure that one bad answer can cause.
 *
 * Another card (ENXIO) and a card that does not power up (ETIMEDOUT), such
 * as an empty slot, end the tries at once: asking again would not change the
 * answer.  Under the lock.
 */
static int
reinitialize_card(
	struct sdhci_unit *unit)
{
	unsigned attempt;
	int try_four_bit;
	int error;

	/* Tries the initialization until it succeeds, gives a final answer or the tries run out. */
	for (attempt = 0;; attempt++) {
		try_four_bit = 1;
		if (attempt + 1U >= SD_INIT_ATTEMPTS)
			try_four_bit = 0;
		error = controller_init(unit, try_four_bit);
		if (error == 0 || error == ENXIO || error == ETIMEDOUT)
			break;
		if (attempt + 1U >= SD_INIT_ATTEMPTS)
			break;

		/* Gives the card a moment before it is asked again. */
		kern_usleep_range(SD_INIT_PAUSE_MICROSECONDS, SD_INIT_PAUSE_MICROSECONDS);
	}

	/* Reports how the last try ended. */
	return error;
}

/*
 * Brings the controller and the card back to a state that takes commands.
 *
 * An error interrupt or a time-out leaves the controller's command and
 * data state machines where they stopped, with their inhibit bits set.
 * Both lines are reset, and the card is asked for its state until it is
 * back in the transfer state and ready for data.  A card still sending or
 * receiving the block is told to stop; one still programming is waited
 * for.
 */
static int
recover_card(
	struct sdhci_unit *unit)
{
	uint64_t deadline;
	uint32_t card_status;
	uint32_t card_state;
	unsigned stops;
	int passed;
	int error;

	/* Resets the command and the data state machines of the controller. */
	error = reset_lines(unit, SOFTWARE_RESET_CMD | SOFTWARE_RESET_DATA);
	if (error != 0)
		return error;

	/* Sets how long the card has to settle. */
	error = start_deadline(SD_RECOVERY_SECONDS * SD_MICROSECONDS_PER_SECOND, &deadline);
	if (error != 0)
		return error;

	/* Asks the card for its state until it can take the next transfer. */
	stops = 0;
	for (;;) {
		/* A card that does not settle by the deadline is given up on. */
		passed = deadline_passed(deadline);
		if (passed)
			return ETIMEDOUT;

		/* Reads the card's status; a failed question resets the command line. */
		card_status = 0;
		error = command(unit,
				13,
				unit->card.rca << 16,
				CMD_RESP_SHORT | CMD_CRC | CMD_INDEX,
				&card_status);
		if (error != 0) {
			(void)reset_lines(unit, SOFTWARE_RESET_CMD);
			pause_microseconds(SD_STATUS_POLL_MICROSECONDS);
			continue;
		}

		/* The state field says where the card's own state machine stands. */
		card_state = (card_status >> CARD_STATE_SHIFT) & CARD_STATE_MASK;

		/* A card in the transfer state and ready for data takes the next block. */
		if (card_state == CARD_STATE_TRANSFER) {
			if ((card_status & CARD_READY_FOR_DATA) != 0)
				break;
			pause_microseconds(SD_STATUS_POLL_MICROSECONDS);
			continue;
		}

		/* A card still programming the block is waited for. */
		if (card_state == CARD_STATE_PROGRAM) {
			pause_microseconds(SD_STATUS_POLL_MICROSECONDS);
			continue;
		}

		/* A card in any other state than a transfer is not ours to fix here. */
		if (card_state != CARD_STATE_DATA &&
		    card_state != CARD_STATE_RECEIVE) {
			kern_logf("sdhci: the card is in state %u after an error\n",
				  (unsigned)card_state);
			return EIO;
		}

		/* A card still in a transfer is told to stop, a bounded number of times. */
		if (stops >= SD_STOP_ATTEMPTS)
			return ETIMEDOUT;
		stops++;
		error = stop_transmission(unit);
		if (error != 0)
			(void)reset_lines(unit, SOFTWARE_RESET_CMD | SOFTWARE_RESET_DATA);
	}

	/* Clears what the recovery itself left in the interrupt status. */
	write_register32(unit, REG_INT_STATUS, 0xffffffffU);

	/* Succeeded: the card is in the transfer state and ready for data. */
	return 0;
}

/*
 * Resets the named lines of the controller and waits for the reset to end.
 *
 * Resetting the command line clears the command inhibit; resetting the data
 * line clears the data inhibit and the buffer.  Neither touches the clock,
 * the bus width or the card.
 */
static int
reset_lines(
	struct sdhci_unit *unit,
	uint8_t lines)
{
	uint64_t deadline;
	uint8_t pending;
	int passed;
	int error;

	/* Starts the reset of the lines. */
	write_register8(unit, REG_SOFTWARE_RESET, lines);

	/* Sets how long the controller has to finish the reset. */
	error = start_deadline(SD_RESET_SECONDS * SD_MICROSECONDS_PER_SECOND, &deadline);
	if (error != 0)
		return error;

	/* Waits until the controller clears the reset bits it was given. */
	for (;;) {
		/* The reset is done once its bits read back clear. */
		pending = (uint8_t)(read_register8(unit, REG_SOFTWARE_RESET) & lines);
		if (pending == 0)
			break;

		/* A reset that never ends is reported. */
		passed = deadline_passed(deadline);
		if (passed) {
			kern_logf("sdhci: the reset of lines %x did not end\n",
				  (unsigned)lines);
			return ETIMEDOUT;
		}
	}

	/* Acknowledges whatever the interrupted operation had raised. */
	write_register32(unit, REG_INT_STATUS, 0xffffffffU);

	/* Succeeded: the reset lines take commands again. */
	return 0;
}

/*
 * Tells the card to stop sending or receiving a block.
 *
 * CMD12 answers with R1b: the card may hold the data line busy while it
 * finishes, and the controller keeps the data inhibit set until then.
 */
static int
stop_transmission(
	struct sdhci_unit *unit)
{
	int error;

	/* Sends the stop command. */
	error = command(unit, 12, 0, CMD_RESP_BUSY | CMD_CRC | CMD_INDEX, NULL);
	if (error != 0)
		return error;

	/* Waits for the card to release the data line. */
	error = wait_bits(unit, REG_PRESENT, PRESENT_DATA_INHIBIT, 0);
	if (error != 0)
		return error;

	/* Succeeded: the card has left the transfer. */
	return 0;
}

/* Allocates the unit's disk, names it mmcblk<unit>, and publishes it. */
static int
publish_disk(
	struct sdhci_unit *unit)
{
	struct disk *disk;
	int error;

	/* Allocates the disk. */
	disk = disk_alloc();
	if (disk == NULL)
		return ENOMEM;

	/* Names the disk after the unit; the table holds fewer than ten units. */
	disk->d_name[0] = 'm';
	disk->d_name[1] = 'm';
	disk->d_name[2] = 'c';
	disk->d_name[3] = 'b';
	disk->d_name[4] = 'l';
	disk->d_name[5] = 'k';
	disk->d_name[6] = (char)('0' + unit->number);
	disk->d_name[7] = '\0';

	/* Describes a removable card of 512-byte blocks, of the size its CSD gave, moved in runs. */
	disk->d_flags = DISK_REMOVABLE;
	disk->d_block_size = SD_BLOCK_BYTES;
	disk->d_block_count = unit->card.block_count;
	disk->d_max_transfer_blocks = SD_RUN_BLOCKS;
	disk->d_ops = &sd_ops;
	disk->d_data = unit;

	/*
	 * Takes page lists when a run can be staged; without the staging only
	 * buffers come.  The staging is taken once and kept for the disks to
	 * come.
	 */
	if (unit->staging == NULL)
		unit->staging = kern_malloc((size_t)SD_RUN_BLOCKS * SD_BLOCK_BYTES);
	if (unit->staging != NULL)
		disk->d_flags |= DISK_PAGE_VECTOR;

	/* Lists the card in the disk statistics as an SD/MMC disk. */
	disk_set_stats_kind(disk, DISK_STATS_KIND_SDMMC);

	/*
	 * Names the disk in the unit before it is published: the events of a new
	 * disk are read at once, and the unit must compare the identity of the
	 * card for it from then on.
	 */
	unit->disk = disk;

	/* Publishes the disk; a disk that could not be published is given back. */
	error = disk_create(disk);
	if (error != 0) {
		unit->disk = NULL;
		(void)disk_destroy(disk);
		return error;
	}

	/* Succeeded: the unit's disk is published. */
	return 0;
}

/*
 * Serves one block request from the disk layer.
 *
 * The card is driven by PIO under the unit lock, a run of up to
 * SD_RUN_BLOCKS blocks per command; a run of a request given as pages
 * goes through the staging.  A flush has nothing to do: the card
 * has no write cache enabled, and a written block is reported only once
 * the card has programmed it without reporting an error, which its status
 * is asked for after each write.
 */
static int
sd_submit(
	struct disk *disk,
	struct bio *bio)
{
	struct sdhci_unit *unit;
	uint8_t *data;
	uint32_t done;
	uint32_t run;
	size_t transferred;
	int write;
	int gone;
	int error;

	/* Finds the unit behind the disk and the request's data. */
	unit = disk->d_data;
	data = bio->b_data;

	/* A write moves the data to the card; anything else that moves data reads it. */
	write = 0;
	if (bio->b_op == BIO_WRITE)
		write = 1;

	/* Picks the requests the card serves. */
	gone = 0;
	error = 0;
	if (bio->b_op == BIO_FLUSH) {
		/* A flush has nothing left to write. */
		error = 0;
	} else if (bio->b_op != BIO_READ && bio->b_op != BIO_WRITE) {
		/* Discards and the rest are not served. */
		error = EOPNOTSUPP;
	} else {
		/* Moves every block of the request, stopping at the first failure. */
		mutex_lock(&unit->lock);

		/* A card marked failed is not tried again. */
		if (unit->failed)
			error = EIO;

		/*
		 * Moves the blocks in order, a run per command.  The disk
		 * layer splits at d_max_transfer_blocks, so a request is
		 * normally one run; a longer one is still served in runs.
		 */
		run = 0;
		for (done = 0;
		     done < bio->b_block_count && error == 0;
		     done += run) {
			/* The run, or what is left of the request when that is less. */
			run = bio->b_block_count - done;
			if (run > SD_RUN_BLOCKS)
				run = SD_RUN_BLOCKS;

			/* A run of pages is moved through the staging. */
			if (bio->b_pages != NULL) {
				if (write)
					error = copy_pages(bio, done, run, unit->staging, 1);
				if (error == 0)
					error = transfer_run_recovering(unit,
									write,
									bio->b_mapped_block + done,
									run,
									unit->staging);
				if (error == 0 && !write)
					error = copy_pages(bio, done, run, unit->staging, 0);
				continue;
			}

			/* Moves the run, falling back to single blocks if it fails. */
			error = transfer_run_recovering(unit,
							write,
							bio->b_mapped_block + done,
							run,
							data + (size_t)done * SD_BLOCK_BYTES);
		}

		/* A transfer that went through answers for the card for a while. */
		if (error == 0)
			note_transfer(unit);

		/* A card marked failed is taken as taken out of the slot. */
		gone = unit->failed;

		mutex_unlock(&unit->lock);
	}

	/* Closes the disk of a card that is gone, so that its mounts can be released. */
	if (gone)
		disk_media_gone(disk);

	/* Reports a failed request with what it asked for. */
	if (error != 0) {
		kern_logf("sdhci: op=%u lba=%llu count=%u error=%d\n",
			  (unsigned)bio->b_op,
			  (unsigned long long)bio->b_mapped_block,
			  bio->b_block_count,
			  error);
	}

	/* Completes the request with the bytes it moved. */
	transferred = 0;
	if (error == 0)
		transferred = (size_t)bio->b_block_count * SD_BLOCK_BYTES;
	bio_complete(bio, error, transferred);

	/* Succeeded: the request was completed, with its own error if any. */
	return 0;
}

/*
 * Copies count blocks of a request given as pages, from its block first
 * on, to the staging (to_staging) or back from it.  Reports EIO for a page
 * the kernel has no view of.
 */
static int
copy_pages(
	const struct bio *bio,
	uint32_t first,
	uint32_t count,
	uint8_t *staging,
	int to_staging)
{
	uint64_t offset;
	uint32_t index;
	uint8_t *page;

	/* Copies block by block, since a block never crosses a page. */
	for (index = 0; index < count; index++) {
		offset = (uint64_t)(first + index) * SD_BLOCK_BYTES;
		page = kern_pmem_to_kernel(bio->b_pages[offset / KERN_PAGE_SIZE]);
		if (page == NULL)
			return EIO;
		page += offset % KERN_PAGE_SIZE;
		if (to_staging) {
			kern_memcpy(staging + (size_t)index * SD_BLOCK_BYTES, page, SD_BLOCK_BYTES);
		} else {
			kern_memcpy(page, staging + (size_t)index * SD_BLOCK_BYTES, SD_BLOCK_BYTES);
		}
	}

	/* Succeeded: the blocks are copied. */
	return 0;
}

/* Refuses every control request: the card has none to offer. */
static int
sd_ioctl(
	struct disk *disk,
	unsigned long request,
	void *argument)
{
	UNUSED_PARAMETER(disk);
	UNUSED_PARAMETER(request);
	UNUSED_PARAMETER(argument);

	/* Failed: no request is supported. */
	return EOPNOTSUPP;
}
