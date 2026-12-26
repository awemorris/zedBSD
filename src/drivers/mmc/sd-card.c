/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SD memory card, over a controller's four operations.
 *
 * The layer brings one card up from the idle state (identification at
 * 400 kHz, the bus widened to four lines, high speed when the card and the
 * slot allow it) and publishes it as one disk.  A request is moved in runs
 * of one single-block or multiple-block command each, a multiple-block run
 * being ended with its own stop command.  A run that fails is stopped, the
 * card is brought back to the transfer state, and the run is tried again;
 * CRC errors move the clock down, and a card that stops answering is reset
 * and identified again, which is accepted only when it is the same card.
 * A card that cannot be brought back is failed: its disk is told as gone,
 * and a slot watcher may bring up whatever is in the slot as a new disk.
 *
 * Bringing a card up is tried a few times, at the attach and at a recovery
 * alike.  A card that is programming is waited for far longer than for any
 * other state, and one that programs past that time is reset once and fails
 * its request without another try.
 *
 * The controller is reached only through struct drv_sd_host_ops, which is
 * called one command at a time under the unit's mutex.
 *
 * Procedure referenced: OpenBSD sys/dev/sdmmc/sdmmc.c and
 * sys/dev/sdmmc/sdmmc_mem.c, master
 * 859883f17cb8e20088fece5398547e4264ad30b3 (ISC).
 */

#include <drivers/mmc/sd-card.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/disk.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/lock.h>
#include <uapi/errno.h>
#include <uapi/sysctl.h>

/* How many cards the layer serves at once: mmcblk0 and mmcblk1. */
#define SD_CARD_UNIT_MAX		2U

/*
 * The SD commands the layer sends, by number.
 *
 * Values referenced: OpenBSD sys/dev/sdmmc/sdmmcreg.h, master
 * 859883f17cb8e20088fece5398547e4264ad30b3 (MMC_*, SD_* commands).
 */
#define SD_GO_IDLE			0U
#define SD_ALL_SEND_CID			2U
#define SD_SEND_RELATIVE_ADDRESS	3U
#define SD_SWITCH_FUNCTION		6U
#define SD_SELECT_CARD			7U
#define SD_SEND_INTERFACE_CONDITION	8U
#define SD_SEND_CSD			9U
#define SD_STOP_TRANSMISSION		12U
#define SD_SEND_STATUS			13U
#define SD_SET_BLOCK_LENGTH		16U
#define SD_READ_SINGLE			17U
#define SD_READ_MULTIPLE		18U
#define SD_WRITE_SINGLE			24U
#define SD_WRITE_MULTIPLE		25U
#define SD_APPLICATION			55U
#define SD_APP_SET_BUS_WIDTH		6U
#define SD_APP_SEND_OPERATING		41U
#define SD_APP_SEND_SCR			51U

/*
 * The fields of the operating conditions (OCR), the card status and the
 * bus width argument.
 *
 * Values referenced: OpenBSD sys/dev/sdmmc/sdmmcreg.h, master
 * 859883f17cb8e20088fece5398547e4264ad30b3 (MMC_OCR_MEM_READY,
 * MMC_OCR_HCS, MMC_OCR_3_2V_3_3V, MMC_OCR_3_3V_3_4V,
 * MMC_R1_READY_FOR_DATA, MMC_R1_CURRENT_STATE, MMC_R1_APP_CMD,
 * SD_ARG_BUS_WIDTH_4).
 */
#define SD_OCR_READY			0x80000000U
#define SD_OCR_HIGH_CAPACITY		0x40000000U
#define SD_OCR_3V3			0x00300000U
#define SD_STATUS_READY_FOR_DATA	0x00000100U
#define SD_STATUS_STATE_SHIFT		9U
#define SD_STATUS_STATE_MASK		0x0000000fU
#define SD_STATUS_APP_COMMAND		0x00000020U
#define SD_STATE_TRANSFER		4U
#define SD_STATE_PROGRAMMING		7U
#define SD_BUS_WIDTH_4_ARGUMENT		2U

/*
 * The error bits of the card status that fail a read or a write.
 *
 * Values referenced: Linux v7.2 include/linux/mmc/mmc.h (R1_OUT_OF_RANGE,
 * R1_ADDRESS_ERROR, R1_BLOCK_LEN_ERROR, R1_WP_VIOLATION,
 * R1_CARD_ECC_FAILED, R1_CC_ERROR, R1_ERROR) and drivers/mmc/core/block.c
 * (CMD_ERRORS: which of them a transfer looks at).
 */
#define SD_STATUS_OUT_OF_RANGE		0x80000000U
#define SD_STATUS_ADDRESS_ERROR		0x40000000U
#define SD_STATUS_BLOCK_LEN_ERROR	0x20000000U
#define SD_STATUS_WP_VIOLATION		0x04000000U
#define SD_STATUS_CARD_ECC_FAILED	0x00200000U
#define SD_STATUS_CC_ERROR		0x00100000U
#define SD_STATUS_ERROR			0x00080000U
#define SD_CARD_ERRORS			(SD_STATUS_OUT_OF_RANGE | SD_STATUS_ADDRESS_ERROR | SD_STATUS_BLOCK_LEN_ERROR | SD_STATUS_WP_VIOLATION | SD_STATUS_CARD_ECC_FAILED | SD_STATUS_CC_ERROR | SD_STATUS_ERROR)

/*
 * The interface condition the layer asks: the supply voltage is in the
 * range bit 8 stands for, and a pattern; the card echoes both back.
 *
 * Values referenced: OpenBSD sys/dev/sdmmc/sdmmc.c, master
 * 859883f17cb8e20088fece5398547e4264ad30b3 (sdmmc_send_if_cond).
 */
#define SD_INTERFACE_VOLTAGE		0x00000100U
#define SD_INTERFACE_PATTERN		0x23U
#define SD_INTERFACE_ECHO_MASK		0xfffU

/*
 * The fields of the CSD (bit positions of the 128-bit register, CRC
 * included), the CID and the SCR.
 *
 * Values referenced: OpenBSD sys/dev/sdmmc/sdmmcreg.h, master
 * 859883f17cb8e20088fece5398547e4264ad30b3 (SD_CSD_*, SD_CID_*, SCR_*);
 * its MMC_RSP_BITS() counts from a response without the CRC byte, so its
 * positions are 8 below these.  The temporary and permanent write protect
 * bits (13:12), and which bits can be programmed after the card is made
 * (15:10, and the CRC with them), are from the CSD register table of the SD
 * Physical Layer Simplified Specification.
 */
#define SD_CSD_VERSION_BIT		126U
#define SD_CSD_CCC_BIT			84U
#define SD_CSD_CCC_SWITCH		0x400U
#define SD_CSD_READ_LENGTH_BIT		80U
#define SD_CSD_V1_SIZE_BIT		62U
#define SD_CSD_V1_SIZE_WIDTH		12U
#define SD_CSD_V1_MULTIPLIER_BIT	47U
#define SD_CSD_V2_SIZE_BIT		48U
#define SD_CSD_V2_SIZE_WIDTH		22U
#define SD_CSD_WRITE_PROTECT_BIT	12U
#define SD_CSD_WRITE_PROTECT_WIDTH	2U
#define SD_CSD_WORD0_FIXED		0xffff0000U
#define SD_CID_MANUFACTURER_BIT		120U
#define SD_CID_OEM_BIT			104U
#define SD_CID_PRODUCT_BIT		64U
#define SD_CID_REVISION_BIT		56U
#define SD_CID_SERIAL_BIT		24U
#define SD_SCR_BYTES			8U
#define SD_SCR_SPEC_1_10		1U
#define SD_SCR_BUS_WIDTH_4		0x4U

/*
 * The switch function (CMD6) and its 64-byte answer: the functions group 1
 * supports are bits 415:400 (bytes 12 and 13), and the function the card
 * switched group 1 to is bits 379:376 (the low four bits of byte 16).
 *
 * Values referenced: OpenBSD sys/dev/sdmmc/sdmmcreg.h
 * (SFUNC_STATUS_GROUP, SD_ACCESS_MODE_SDR25) and
 * sys/dev/sdmmc/sdmmc_mem.c (the switch argument), master
 * 859883f17cb8e20088fece5398547e4264ad30b3; Linux v7.2
 * drivers/mmc/core/sd.c (mmc_sd_switch_hs: the selected function in byte
 * 16 of the answer).
 */
#define SD_SWITCH_STATUS_BYTES		64U
#define SD_SWITCH_SUPPORT_BYTE		12U
#define SD_SWITCH_SELECTED_BYTE		16U
#define SD_SWITCH_HIGH_SPEED		1U
#define SD_SWITCH_SET			0x80000000U
#define SD_SWITCH_KEEP			0x00ffffffU
#define SD_SWITCH_GROUP1_MASK		0x0000000fU

/* The bytes of one block, the only block length of a data transfer. */
#define SD_BLOCK_BYTES			512U

/* The most bytes a card addressed by byte can hold under a 32-bit address. */
#define SD_BYTE_ADDRESSED_MAX_BYTES	0x100000000ULL

/* The most blocks one run may move, as the disk layer splits requests. */
#define SD_RUN_BLOCKS_MAX		128U

/*
 * How many times one run is tried, with a recovery between the tries, and
 * how many times one recovery is tried before the card is reset.  A run of
 * several blocks that fails every try is then moved a block at a time, each
 * block with its own tries.
 *
 * Value referenced: Linux v7.2 drivers/mmc/core/block.c (MMC_MAX_RETRIES
 * 5, and a failed multiple-block read retried a sector at a time).
 */
#define SD_RUN_TRIES			5U
#define SD_RECOVER_TRIES		3U

/* How many times a card is brought up before it is given up on, and the pause between. */
#define SD_INITIALIZE_TRIES		3U
#define SD_INITIALIZE_PAUSE_US		10000U

/* How many CRC errors in a row, within one request, move the clock to the slow rate. */
#define SD_CRC_STREAK_LIMIT		3U

/* How often a check asks the card's status, and how long it pauses between. */
#define SD_CHECK_TRIES			3U
#define SD_CHECK_PAUSE_US		100000U

/* A transfer this recent answers for the card, so that a check asks nothing. */
#define SD_CHECK_QUIET_US		5000000ULL

/*
 * The clocks the card runs at: identified, by default, at high speed, and
 * after repeated CRC errors.
 */
#define SD_IDENTIFY_HZ			400000ULL
#define SD_DEFAULT_HZ			25000000ULL
#define SD_HIGH_SPEED_HZ		50000000ULL
#define SD_SLOW_HZ			12500000ULL

/*
 * How long the card may take to power up, to get ready for data, and to
 * finish programming, and the pauses between asking.  Some cards stay in
 * programming far longer than the standard's half second while they manage
 * their storage, and resetting one in the middle would cut a write short.
 */
#define SD_POWER_WAIT_US		1000000ULL
#define SD_POWER_RETRY_US		10000U
#define SD_READY_WAIT_US		1000000ULL
#define SD_PROGRAM_WAIT_US		10000000ULL
#define SD_READY_RETRY_US		1000U

/* How long the card has to take in the switch before the clock moves up. */
#define SD_SWITCH_SETTLE_US		25U

/* The capacity above which a version 2 card is an SDXC card. */
#define SD_SDHC_MAX_BLOCKS		(32ULL * 1024ULL * 1024ULL * 2ULL)

/* Marks a parameter that the disk layer passes but this driver does not need. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * One slot and the card in it.
 *
 * A unit is claimed by an attach and kept for the life of the system.
 * During an attach or a reattach only that one thread touches it, since no
 * disk of the unit is published then; afterwards the mutex serializes the
 * commands of the requests, the checks and the queries.  The fields below
 * are under the mutex once a disk is published, except where stated.
 */
struct sd_card_unit {
	/* Whether an attach claimed the unit; set and cleared by the attaching thread alone. */
	int in_use;

	/* The controller, as the glue described it; written by the attach and then only read. */
	struct drv_sd_host host;

	/* Serializes the commands; initialized by the first attach for the life of the unit. */
	struct mutex lock;
	int lock_ready;

	/* What the bring-up found; card.rca is the card's address. */
	struct drv_sd_card_info card;

	/* The command classes the card's CSD lists. */
	uint32_t command_classes;

	/* Whether the card's CSD says it is write protected, for good or for now. */
	int write_protected;

	/* The published disk, or NULL before a bring-up finished or after one failed. */
	struct disk *disk;

	/*
	 * Set once a failed run could not bring the card back.  Every later
	 * request fails at once instead of waiting out its deadlines.
	 */
	int failed;

	/* Set while a reattach looks at a slot that may be empty, so that nothing is logged until a card answers. */
	int quiet;

	/* The fastest card clock allowed: the slot's limit, lowered after CRC errors until the next reattach. */
	uint64_t clock_limit;

	/* CRC errors in a row since the start of the request or the last run that moved. */
	unsigned crc_streak;

	/* Whether a transfer succeeded lately, and until what counter value it counts. */
	int transfer_recent;
	uint64_t recent_deadline;

	/* The controller's status and the fault of the last command, for the log and the retry's choice. */
	uint32_t last_status;
	enum drv_sd_fault last_fault;

	/*
	 * Set when a card stayed in programming past its time; a recovery then
	 * resets it without waiting again.  Cleared as each request and check
	 * starts, and before the request sends the run again.
	 */
	int programming_expired;

	/*
	 * Set once the request in progress has sent a run again after such a
	 * card was reset; it sends none again and moves none a block at a time,
	 * so that the waits of one request stay bounded.  Cleared as each
	 * request starts.
	 */
	int programming_resent;

	/* Failed tries and runs that moved only a block at a time, since the attach, for the log. */
	uint64_t errors;
	uint64_t split_runs;
};

/*
 * The slots the layer serves.
 *
 * A slot is claimed by drv_sd_card_attach() and never released once a disk
 * was published; that disk points back at it through d_data.
 */
static struct sd_card_unit sd_card_units[SD_CARD_UNIT_MAX];

static int start_deadline(uint64_t microseconds, uint64_t *deadline);
static int deadline_passed(uint64_t deadline);
static void forget_card(struct sd_card_unit *unit);
static int bring_up_card(struct sd_card_unit *unit);
static int initialize_card(struct sd_card_unit *unit);
static int initialize_card_tries(struct sd_card_unit *unit);
static int identify_card(struct sd_card_unit *unit);
static int wait_card_powered(struct sd_card_unit *unit, int version2, uint32_t *ocr);
static int decode_csd(struct sd_card_unit *unit, const uint32_t *csd);
static void decode_cid(struct sd_card_unit *unit, const uint32_t *cid);
static uint32_t response_bits(const uint32_t *response, uint32_t start, uint32_t width);
static int select_card(struct sd_card_unit *unit);
static int configure_bus(struct sd_card_unit *unit);
static int read_scr(struct sd_card_unit *unit, uint32_t *specification, uint32_t *bus_widths);
static int switch_high_speed(struct sd_card_unit *unit, int *switched);
static int set_card_clock(struct sd_card_unit *unit, uint64_t target);
static void prepare_command(struct drv_sd_command *command, uint32_t index, uint32_t argument, enum drv_sd_response response_kind);
static int send_command(struct sd_card_unit *unit, struct drv_sd_command *command);
static int announce_app_command(struct sd_card_unit *unit);
static int send_app_command(struct sd_card_unit *unit, struct drv_sd_command *command);
static int card_error(uint32_t status, int ignore_out_of_range);
static int check_card_status(struct sd_card_unit *unit, const struct drv_sd_command *command);
static int wait_card_ready(struct sd_card_unit *unit, int look_at_errors);
static int transfer_run(struct sd_card_unit *unit, int write, uint64_t block, uint32_t count, uint8_t *data);
static void log_failed_run(struct sd_card_unit *unit, const char *direction, uint32_t count, uint64_t block, int error, uint32_t status, unsigned attempt);
static int transfer_run_tries(struct sd_card_unit *unit, int write, uint64_t block, uint32_t count, uint8_t *data);
static int transfer_run_recovering(struct sd_card_unit *unit, int write, uint64_t block, uint32_t count, uint8_t *data);
static int transfer_blocks(struct sd_card_unit *unit, int write, uint64_t block, uint32_t count, uint8_t *data);
static int slow_clock(struct sd_card_unit *unit);
static int recover_card(struct sd_card_unit *unit);
static int reinitialize_card(struct sd_card_unit *unit);
static int recover_card_tries(struct sd_card_unit *unit, const char *during);
static int ask_card(struct sd_card_unit *unit);
static int recover_checked(struct sd_card_unit *unit);
static void note_transfer(struct sd_card_unit *unit);
static int transfer_is_recent(struct sd_card_unit *unit);
static int publish_disk(struct sd_card_unit *unit);
static void log_card(const struct sd_card_unit *unit);
static const char *card_kind(const struct drv_sd_card_info *card);
static int disk_submit(struct disk *disk, struct bio *bio);
static int disk_control(struct disk *disk, unsigned long request, void *argument);

/* The operations of an SD card's disk. */
static const struct disk_ops sd_card_disk_ops = {
	.submit = disk_submit,
	.ioctl = disk_control
};

/*
 * Claims a slot, brings up the card in it and publishes it as a disk.
 *
 * Returns 0 with the disk, ENODEV when no card answers, EBUSY when the unit
 * is in use or out of range, EINVAL for a description the layer cannot use,
 * or the errno of the step that failed; a failed attach leaves no disk and
 * the unit free.
 */
int
drv_sd_card_attach(
	const struct drv_sd_host *host,
	struct disk **disk)
{
	struct sd_card_unit *unit;
	int error;

	/* Refuses a missing description or nowhere to put the disk. */
	if (host == NULL)
		return EINVAL;
	if (disk == NULL)
		return EINVAL;

	/* Refuses a host without its operations or its log tag. */
	if (host->name == NULL)
		return EINVAL;
	if (host->ops == NULL)
		return EINVAL;
	if (host->ops->send_command == NULL)
		return EINVAL;
	if (host->ops->set_clock == NULL)
		return EINVAL;
	if (host->ops->set_bus_width == NULL)
		return EINVAL;
	if (host->ops->reset == NULL)
		return EINVAL;

	/* Refuses a slot that is neither one nor four lines wide, or has no clock. */
	if (host->bus_width != 1U && host->bus_width != 4U)
		return EINVAL;
	if (host->max_frequency == 0)
		return EINVAL;

	/* Refuses a run size the disk layer cannot use. */
	if (host->run_blocks == 0)
		return EINVAL;
	if (host->run_blocks > SD_RUN_BLOCKS_MAX)
		return EINVAL;

	/* Claims the unit the glue numbered. */
	if (host->unit >= SD_CARD_UNIT_MAX)
		return EBUSY;

	/* A unit another attach holds is not taken over. */
	unit = &sd_card_units[host->unit];
	if (unit->in_use)
		return EBUSY;

	/* Starts without a disk, which every failure below leaves. */
	*disk = NULL;

	/* Prepares the lock that serializes the commands, once for the unit's life. */
	if (!unit->lock_ready) {
		error = mutex_init(&unit->lock, LOCK_RANK_DISK, "sd-card");
		if (error != 0)
			return error;
		unit->lock_ready = 1;
	}

	/* Takes the unit, keeps the description, and clears what an earlier attempt left. */
	unit->in_use = 1;
	unit->host = *host;
	unit->quiet = 0;
	unit->errors = 0;
	unit->split_runs = 0;

	/* Brings the card up and publishes it; a unit that failed is free again. */
	error = bring_up_card(unit);
	if (error != 0) {
		unit->in_use = 0;
		return error;
	}

	/* Succeeded: the card is a disk. */
	*disk = unit->disk;
	return 0;
}

/*
 * Asks whether the card the unit published is still in the slot.
 *
 * The card's status is asked a few times, and a card that does not answer is
 * recovered once.  Returns 0 when the card is there, ENXIO when it is gone
 * for good, after which every request of the unit fails, or ENODEV for a
 * unit that was never attached.  The caller revokes the disk.  No lock is
 * held while the check pauses between its questions.
 */
int
drv_sd_card_check(
	unsigned unit_number)
{
	struct sd_card_unit *unit;
	unsigned attempt;
	int error;

	/* Refuses a unit that was never attached. */
	if (unit_number >= SD_CARD_UNIT_MAX)
		return ENODEV;

	/* Refuses a unit no attach claimed. */
	unit = &sd_card_units[unit_number];
	if (!unit->in_use)
		return ENODEV;

	/* Asks the card's status; an answer, or a unit already given up, ends the check. */
	for (attempt = 0; attempt < SD_CHECK_TRIES; attempt++) {
		/* Asks under the lock, so that no request's commands mix with the question. */
		mutex_lock(&unit->lock);

		error = ask_card(unit);

		mutex_unlock(&unit->lock);

		/* Only silence is asked again. */
		if (error != EIO)
			return error;

		/* A card that was only busy for a moment answers a little later. */
		kern_usleep_range(SD_CHECK_PAUSE_US, SD_CHECK_PAUSE_US);
	}

	/* Recovers the card once, as a failed transfer would. */
	mutex_lock(&unit->lock);

	error = recover_checked(unit);

	mutex_unlock(&unit->lock);

	/* Reports a card that is gone. */
	if (error != 0)
		return error;

	/* Succeeded: the card is there. */
	return 0;
}

/*
 * Brings up whatever card is in the slot of an attached unit as a new disk,
 * after the disk of the card that was there has been destroyed.
 *
 * Returns 0 with the disk, EINVAL, ENODEV for a unit that was never attached
 * or a slot without a card, or the errno of the step that failed; a failed
 * call leaves no disk and may be repeated.
 */
int
drv_sd_card_reattach(
	unsigned unit_number,
	struct disk **disk)
{
	struct sd_card_unit *unit;
	int error;

	/* Refuses nowhere to put the disk, or a unit that was never attached. */
	if (disk == NULL)
		return EINVAL;
	if (unit_number >= SD_CARD_UNIT_MAX)
		return ENODEV;

	/* Refuses a unit no attach claimed. */
	unit = &sd_card_units[unit_number];
	if (!unit->in_use)
		return ENODEV;

	/* Starts without a disk, which every failure below leaves. */
	*disk = NULL;

	/*
	 * Brings the card up and publishes it.  A slot without a detect pin is
	 * looked at this way every few seconds, so it is quiet until a card
	 * answers.
	 */
	unit->quiet = 1;
	error = bring_up_card(unit);
	unit->quiet = 0;
	if (error != 0)
		return error;

	/* Succeeded: the card in the slot is a new disk. */
	*disk = unit->disk;
	return 0;
}

/*
 * Copies what the bring-up of a unit found in its slot.
 *
 * Returns 0, EINVAL for nowhere to copy to, or ENODEV for a unit without a
 * published card.
 */
int
drv_sd_card_info(
	unsigned unit_number,
	struct drv_sd_card_info *info)
{
	struct sd_card_unit *unit;
	int published;

	/* Refuses nowhere to copy to and a unit outside the table. */
	if (info == NULL)
		return EINVAL;
	if (unit_number >= SD_CARD_UNIT_MAX)
		return ENODEV;

	/* Refuses a unit no attach claimed. */
	unit = &sd_card_units[unit_number];
	if (!unit->in_use)
		return ENODEV;

	/* Copies the description of the published card, which a request may be changing. */
	mutex_lock(&unit->lock);

	published = 0;
	if (unit->disk != NULL) {
		*info = unit->card;
		published = 1;
	}

	mutex_unlock(&unit->lock);

	/* A unit without a disk has no card to describe. */
	if (!published)
		return ENODEV;

	/* Succeeded: the card's description. */
	return 0;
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
	if (frequency == 0)
		return EIO;

	/* Succeeded: the counter value the wait ends at. */
	*deadline = now + frequency * microseconds / 1000000ULL;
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

	/* A counter that cannot be read ends the wait rather than waiting forever. */
	counted = kern_rtc_read_counter(&now, &frequency);
	if (!counted)
		return 1;

	/* The deadline has passed once the counter reaches it. */
	if (now >= deadline)
		return 1;

	/* The wait goes on. */
	return 0;
}

/*
 * Forgets what an earlier card, or an earlier attempt, left in the unit,
 * and lets the clock run at the slot's limit again.
 */
static void
forget_card(
	struct sd_card_unit *unit)
{
	/* The disk, the failure and the command history of the card. */
	unit->disk = NULL;
	unit->failed = 0;
	unit->command_classes = 0;
	unit->write_protected = 0;
	unit->programming_expired = 0;
	unit->programming_resent = 0;
	unit->last_status = 0;
	unit->last_fault = DRV_SD_FAULT_NONE;

	/* A new card starts at the slot's limit with no errors counted. */
	unit->clock_limit = unit->host.max_frequency;
	unit->crc_streak = 0;

	/* No transfer has answered for the card yet. */
	unit->transfer_recent = 0;

	/* What the bring-up found in the slot. */
	kern_memset(&unit->card, 0, sizeof(unit->card));
}

/*
 * Forgets what was in the unit, brings the card in the slot to the transfer
 * state and publishes it as the unit's disk.  A failure is logged, except for
 * silence while the unit is quiet or for an empty slot.
 */
static int
bring_up_card(
	struct sd_card_unit *unit)
{
	int quiet;
	int error;

	/* Keeps whether this is a silent look at the slot, which ends once the card has answered. */
	quiet = unit->quiet;

	/* Brings up the card under the lock, so that a query never reads a description being written. */
	mutex_lock(&unit->lock);

	forget_card(unit);
	error = initialize_card_tries(unit);

	mutex_unlock(&unit->lock);

	/* Reports a card that would not come up; an empty slot and a silent look that nothing answered are not written. */
	if (error != 0) {
		if (!unit->quiet && error != ENODEV) {
			kern_logf("%s: card in slot %u unusable (%d, status %x)\n",
				  unit->host.name,
				  unit->host.unit,
				  error,
				  unit->last_status);
		}
		return error;
	}

	/* Publishes the card. */
	error = publish_disk(unit);
	if (error != 0) {
		kern_logf("%s: disk for slot %u unavailable (%d)\n", unit->host.name, unit->host.unit, error);
		return error;
	}

	/* Writes what the card is to the boot log. */
	if (!quiet)
		log_card(unit);

	/* Succeeded: the card is a disk. */
	return 0;
}

/* Takes the card from the controller's reset to the transfer state with its bus set up. */
static int
initialize_card(
	struct sd_card_unit *unit)
{
	int error;

	/* Identifies the card, which is where an empty slot shows. */
	error = identify_card(unit);
	if (error != 0)
		return error;

	/* The card answers: from here on a failure is a card's, and is written. */
	unit->quiet = 0;

	/* Selects the card, which takes it to the transfer state. */
	error = select_card(unit);
	if (error != 0)
		return error;

	/* Widens the bus and moves to high speed where both ends allow it. */
	error = configure_bus(unit);
	if (error != 0)
		return error;

	/* Succeeded: the card is ready to move blocks. */
	return 0;
}

/*
 * Initializes the card, again from the reset when it fails, a few times: one
 * lost response or bad CRC must not cost the card.  A slot that looks empty is
 * tried again only when a published card was in it.
 */
static int
initialize_card_tries(
	struct sd_card_unit *unit)
{
	unsigned attempt;
	int error;

	/* Tries until the card comes up or the tries run out. */
	error = EIO;
	for (attempt = 0; attempt < SD_INITIALIZE_TRIES; attempt++) {
		/* Gives a card that failed a moment before it is reset again. */
		if (attempt != 0)
			kern_usleep_range(SD_INITIALIZE_PAUSE_US, SD_INITIALIZE_PAUSE_US);

		/* Initializes the card from the reset. */
		error = initialize_card(unit);

		/* A card that came up ends the tries, and so does a slot without one. */
		if (error == 0)
			break;
		if (error == ENODEV && unit->disk == NULL)
			break;
	}

	/* The last try's outcome. */
	return error;
}

/*
 * Resets the card, learns its operating conditions and capacity class, reads
 * its identity and capacity, and has it publish its address.
 *
 * Returns ENODEV for a slot in which nothing answers.
 *
 * Procedure referenced: OpenBSD sys/dev/sdmmc/sdmmc.c, master
 * 859883f17cb8e20088fece5398547e4264ad30b3 (sdmmc_go_idle_state,
 * sdmmc_send_if_cond, sdmmc_set_relative_addr) and
 * sys/dev/sdmmc/sdmmc_mem.c (sdmmc_mem_enable, sdmmc_mem_scan).
 */
static int
identify_card(
	struct sd_card_unit *unit)
{
	struct drv_sd_command command;
	uint32_t ocr;
	uint32_t echo;
	unsigned word;
	int version2;
	int error;

	/* Starts the controller over: 400 kHz, one data line. */
	error = unit->host.ops->reset(unit->host.context);
	if (error != 0)
		return error;

	/* The bus is as the reset left it. */
	unit->card.rca = 0;
	unit->card.bus_width = 1U;
	unit->card.card_clock = SD_IDENTIFY_HZ;
	unit->card.high_speed = 0;

	/* Resets the card to the idle state; the command has no response. */
	prepare_command(&command, SD_GO_IDLE, 0, DRV_SD_RESPONSE_NONE);
	error = send_command(unit, &command);
	if (error != 0)
		return error;

	/*
	 * Asks whether the card takes the supply voltage.  A version 2 card
	 * echoes the pattern and may be a high-capacity card; an older card
	 * does not answer, and is a standard-capacity card.
	 */
	version2 = 0;
	prepare_command(&command,
			SD_SEND_INTERFACE_CONDITION,
			SD_INTERFACE_VOLTAGE | SD_INTERFACE_PATTERN,
			DRV_SD_RESPONSE_SHORT);
	error = send_command(unit, &command);
	if (error == 0) {
		/* A version 2 card that echoes another voltage or pattern did not take the condition. */
		echo = command.response[0] & SD_INTERFACE_ECHO_MASK;
		if (echo != (SD_INTERFACE_VOLTAGE | SD_INTERFACE_PATTERN))
			return EIO;
		version2 = 1;
	} else if (command.fault != DRV_SD_FAULT_NO_RESPONSE) {
		/* Anything but silence is a failure of the controller or the card. */
		return error;
	}

	/* Has the card power up at 3.3 V, waiting until it says it is ready. */
	error = wait_card_powered(unit, version2, &ocr);
	if (error != 0)
		return error;

	/* Records the conditions and whether the card is a high-capacity one. */
	unit->card.ocr = ocr;
	unit->card.high_capacity = 0;
	if ((ocr & SD_OCR_HIGH_CAPACITY) != 0)
		unit->card.high_capacity = 1;

	/* Reads the card's identity, which takes it to the identification state. */
	prepare_command(&command, SD_ALL_SEND_CID, 0, DRV_SD_RESPONSE_LONG);
	error = send_command(unit, &command);
	if (error != 0)
		return error;

	/* Keeps the identity, which tells one card from another. */
	for (word = 0; word < 4U; word++)
		unit->card.cid[word] = command.response[word];

	/* Has the card publish its address, which takes it to the stand-by state. */
	prepare_command(&command, SD_SEND_RELATIVE_ADDRESS, 0, DRV_SD_RESPONSE_SHORT);
	error = send_command(unit, &command);
	if (error != 0)
		return error;

	/* Records the address, which every later command names the card by. */
	unit->card.rca = command.response[0] >> 16;

	/* Address zero stands for no card, so a card that publishes it cannot be selected. */
	if (unit->card.rca == 0)
		return EIO;

	/* Reads the card's capacity register. */
	prepare_command(&command, SD_SEND_CSD, unit->card.rca << 16, DRV_SD_RESPONSE_LONG);
	error = send_command(unit, &command);
	if (error != 0)
		return error;

	/* Keeps the capacity register. */
	for (word = 0; word < 4U; word++)
		unit->card.csd[word] = command.response[word];

	/* Decodes the capacity. */
	error = decode_csd(unit, unit->card.csd);
	if (error != 0)
		return error;

	/*
	 * How blocks are addressed comes from the conditions, whose response has
	 * no CRC.  The CSD has one and its version says the same, so a flipped
	 * bit is caught here before a write goes to another block.
	 */
	if (unit->card.high_capacity && unit->card.csd_version != 2U)
		return EIO;
	if (!unit->card.high_capacity && unit->card.csd_version == 2U)
		return EIO;

	/* Decodes the identity. */
	decode_cid(unit, unit->card.cid);

	/* Succeeded: the card is identified and waits to be selected. */
	return 0;
}

/*
 * Sends the operating conditions until the card has powered up.
 *
 * A first CMD55 without an answer after an unanswered CMD8 means that the
 * slot is empty (ENODEV).
 *
 * Procedure referenced: OpenBSD sys/dev/sdmmc/sdmmc_mem.c, master
 * 859883f17cb8e20088fece5398547e4264ad30b3 (sdmmc_mem_send_op_cond).
 */
static int
wait_card_powered(
	struct sd_card_unit *unit,
	int version2,
	uint32_t *ocr)
{
	struct drv_sd_command command;
	uint64_t deadline;
	uint32_t request;
	int first;
	int passed;
	int error;

	/* Offers 3.3 V, and high capacity to a card that knows of it. */
	request = SD_OCR_3V3;
	if (version2)
		request |= SD_OCR_HIGH_CAPACITY;

	/* Sets how long the card has to power up. */
	error = start_deadline(SD_POWER_WAIT_US, &deadline);
	if (error != 0)
		return error;

	/* Repeats the request until the card reports that it has powered up. */
	first = 1;
	for (;;) {
		/* Tells the card the next command is an application command. */
		error = announce_app_command(unit);
		if (error != 0) {
			/* Nothing answered at all: there is no card. */
			if (first &&
			    !version2 &&
			    unit->last_fault == DRV_SD_FAULT_NO_RESPONSE)
				return ENODEV;
			return error;
		}

		/* Sends the request; the card answers with its conditions. */
		prepare_command(&command, SD_APP_SEND_OPERATING, request, DRV_SD_RESPONSE_SHORT_NO_CRC);
		error = send_command(unit, &command);
		if (error != 0)
			return error;

		/* A card that has powered up says so in its conditions. */
		if ((command.response[0] & SD_OCR_READY) != 0)
			break;

		/* A card that never powers up is given up on. */
		passed = deadline_passed(deadline);
		if (passed)
			return ETIMEDOUT;

		/* Gives the card time before the next request. */
		kern_usleep_range(SD_POWER_RETRY_US, SD_POWER_RETRY_US);
		first = 0;
	}

	/* Succeeded: the conditions of the powered card. */
	*ocr = command.response[0];
	return 0;
}

/*
 * Decodes the card's capacity in 512-byte blocks from its CSD.
 *
 * A version 1 CSD gives the capacity as a size, a multiplier and a block
 * length; a version 2 CSD gives it in units of 512 KiB.
 *
 * Values referenced: OpenBSD sys/dev/sdmmc/sdmmcreg.h, master
 * 859883f17cb8e20088fece5398547e4264ad30b3 (SD_CSD_CSDVER,
 * SD_CSD_CAPACITY, SD_CSD_V2_CAPACITY, SD_CSD_READ_BL_LEN).
 */
static int
decode_csd(
	struct sd_card_unit *unit,
	const uint32_t *csd)
{
	uint32_t structure;
	uint32_t protection;
	uint64_t size;
	uint32_t multiplier;
	uint32_t length_shift;
	uint64_t bytes;

	/* Keeps whether either write protect bit is set. */
	protection = response_bits(csd, SD_CSD_WRITE_PROTECT_BIT, SD_CSD_WRITE_PROTECT_WIDTH);
	unit->write_protected = 0;
	if (protection != 0)
		unit->write_protected = 1;

	/* Reads the CSD's version and the card's command classes. */
	structure = response_bits(csd, SD_CSD_VERSION_BIT, 2U);
	unit->card.csd_version = structure + 1U;
	unit->command_classes = response_bits(csd, SD_CSD_CCC_BIT, 12U);

	/* Computes the capacity the way the version describes it. */
	if (structure == 0) {
		/* Version 1: (size + 1) blocks of 2^(multiplier + 2) of 2^length bytes. */
		size = response_bits(csd, SD_CSD_V1_SIZE_BIT, SD_CSD_V1_SIZE_WIDTH);
		multiplier = response_bits(csd, SD_CSD_V1_MULTIPLIER_BIT, 3U);
		length_shift = response_bits(csd, SD_CSD_READ_LENGTH_BIT, 4U);
		bytes = (size + 1ULL) << (multiplier + 2U + length_shift);

		/* A version 1 card is addressed by byte and cannot be larger than the address reaches. */
		if (bytes > SD_BYTE_ADDRESSED_MAX_BYTES)
			return EIO;
		unit->card.block_count = bytes / SD_BLOCK_BYTES;
	} else if (structure == 1U) {
		/* Version 2: (size + 1) units of 512 KiB, which is 1024 blocks. */
		size = response_bits(csd, SD_CSD_V2_SIZE_BIT, SD_CSD_V2_SIZE_WIDTH);
		unit->card.block_count = (size + 1ULL) * 1024ULL;
	} else {
		/* Later versions describe cards larger than the layer serves. */
		return ENOTSUP;
	}

	/* Refuses a card without capacity. */
	if (unit->card.block_count == 0)
		return EIO;

	/* Succeeded: the capacity is known. */
	return 0;
}

/*
 * Decodes the card's manufacturer, OEM, product name, revision and serial
 * number from its CID; a dot stands for a character that cannot be printed.
 *
 * Values referenced: OpenBSD sys/dev/sdmmc/sdmmcreg.h, master
 * 859883f17cb8e20088fece5398547e4264ad30b3 (SD_CID_MID, SD_CID_OID,
 * SD_CID_PNM_CPY, SD_CID_REV, SD_CID_PSN).
 */
static void
decode_cid(
	struct sd_card_unit *unit,
	const uint32_t *cid)
{
	uint32_t character;
	uint32_t oem;
	unsigned index;

	/* Reads the manufacturer, the revision and the serial number. */
	unit->card.manufacturer = response_bits(cid, SD_CID_MANUFACTURER_BIT, 8U);
	unit->card.revision = response_bits(cid, SD_CID_REVISION_BIT, 8U);
	unit->card.serial = response_bits(cid, SD_CID_SERIAL_BIT, 32U);

	/* Reads the OEM's two characters, the first in the higher byte. */
	oem = response_bits(cid, SD_CID_OEM_BIT, 16U);
	for (index = 0; index < 2U; index++) {
		character = (oem >> ((1U - index) * 8U)) & 0xffU;

		/* A dot stands for what cannot be printed. */
		if (character < 0x20U || character > 0x7eU)
			character = '.';

		/* Stores the character. */
		unit->card.oem[index] = (char)character;
	}

	/* Terminates the OEM. */
	unit->card.oem[2] = '\0';

	/* Reads the product name's five characters, the first in the highest bits. */
	for (index = 0; index < 5U; index++) {
		character = response_bits(cid, SD_CID_PRODUCT_BIT + (4U - index) * 8U, 8U);

		/* A dot stands for what cannot be printed. */
		if (character < 0x20U || character > 0x7eU)
			character = '.';

		/* Stores the character. */
		unit->card.product[index] = (char)character;
	}

	/* Terminates the name. */
	unit->card.product[5] = '\0';
}

/*
 * Extracts a field of up to 32 bits from a response, counting bit 0 as the
 * lowest bit of word 0.
 */
static uint32_t
response_bits(
	const uint32_t *response,
	uint32_t start,
	uint32_t width)
{
	uint32_t position;
	uint32_t value;
	uint32_t bit;

	/* Gathers the field one bit at a time, lowest first. */
	value = 0;
	for (bit = 0; bit < width; bit++) {
		position = start + bit;
		if (((response[position / 32U] >> (position % 32U)) & 1U) != 0) {
			value |= 1U << bit;
		}
	}

	/* Reports the field. */
	return value;
}

/*
 * Selects the card, which takes it to the transfer state, and sets the block
 * length.
 *
 * Procedure referenced: OpenBSD sys/dev/sdmmc/sdmmc_mem.c, master
 * 859883f17cb8e20088fece5398547e4264ad30b3 (sdmmc_mem_init,
 * sdmmc_mem_set_blocklen).
 */
static int
select_card(
	struct sd_card_unit *unit)
{
	struct drv_sd_command command;
	int error;

	/* Selects the card by its address; the card may hold the line busy. */
	prepare_command(&command, SD_SELECT_CARD, unit->card.rca << 16, DRV_SD_RESPONSE_BUSY);
	error = send_command(unit, &command);
	if (error != 0)
		return error;
	error = check_card_status(unit, &command);
	if (error != 0)
		return error;

	/* Sets the block length; a high-capacity card's is fixed at the same 512 bytes. */
	prepare_command(&command, SD_SET_BLOCK_LENGTH, SD_BLOCK_BYTES, DRV_SD_RESPONSE_SHORT);
	error = send_command(unit, &command);
	if (error != 0)
		return error;
	error = check_card_status(unit, &command);
	if (error != 0)
		return error;

	/* Succeeded: the card is in the transfer state. */
	return 0;
}

/*
 * Runs the bus at the default speed, widens it to four lines when the slot
 * and the card have them, and moves to high speed when both allow it.
 *
 * Procedure referenced: OpenBSD sys/dev/sdmmc/sdmmc_mem.c, master
 * 859883f17cb8e20088fece5398547e4264ad30b3 (sdmmc_mem_sd_init,
 * sdmmc_mem_set_bus_width).
 */
static int
configure_bus(
	struct sd_card_unit *unit)
{
	struct drv_sd_command command;
	uint32_t specification;
	uint32_t bus_widths;
	int switched;
	int error;

	/* Every card runs at the default speed once identified. */
	error = set_card_clock(unit, SD_DEFAULT_HZ);
	if (error != 0)
		return error;

	/* Reads which bus widths and which specification the card has. */
	error = read_scr(unit, &specification, &bus_widths);
	if (error != 0)
		return error;

	/* Widens the bus to four lines when the slot wires them and the card has them. */
	if (unit->host.bus_width >= 4U && (bus_widths & SD_SCR_BUS_WIDTH_4) != 0) {
		/* Widens the card's side first. */
		prepare_command(&command, SD_APP_SET_BUS_WIDTH, SD_BUS_WIDTH_4_ARGUMENT, DRV_SD_RESPONSE_SHORT);
		error = send_app_command(unit, &command);
		if (error != 0)
			return error;
		error = check_card_status(unit, &command);
		if (error != 0)
			return error;

		/* Then widens the controller's side. */
		error = unit->host.ops->set_bus_width(unit->host.context, 4U);
		if (error != 0)
			return error;

		/* Records the width for the boot log. */
		unit->card.bus_width = 4U;
	}

	/*
	 * Moves to high speed only when the slot allows a faster clock and no
	 * errors lowered it, and the card has the switch function: a card of
	 * specification 1.10 or later that lists the switch class.
	 */
	switched = 0;
	if (unit->clock_limit > SD_DEFAULT_HZ &&
	    specification >= SD_SCR_SPEC_1_10 &&
	    (unit->command_classes & SD_CSD_CCC_SWITCH) != 0) {
		error = switch_high_speed(unit, &switched);
		if (error != 0)
			return error;
	}

	/* Runs the clock at high speed, kept under the slot's limit. */
	if (switched) {
		/* Gives the card eight clocks at the old rate to finish the switch. */
		kern_usleep_range(SD_SWITCH_SETTLE_US, SD_SWITCH_SETTLE_US);

		/* Moves the card clock to the higher rate. */
		error = set_card_clock(unit, SD_HIGH_SPEED_HZ);
		if (error != 0)
			return error;

		/* Records the speed for the boot log. */
		unit->card.high_speed = 1;
	}

	/* Succeeded: the bus runs as fast and as wide as both ends allow. */
	return 0;
}

/*
 * Reads the card's SCR and reports its specification version and bus widths.
 *
 * The SCR arrives as eight bytes, the highest bits first: bits 59:56 in the
 * low half of byte 0 are the specification, bits 51:48 in the low half of
 * byte 1 the bus widths.
 *
 * Procedure referenced: OpenBSD sys/dev/sdmmc/sdmmc_mem.c, master
 * 859883f17cb8e20088fece5398547e4264ad30b3 (sdmmc_mem_send_scr,
 * sdmmc_mem_decode_scr).  Values referenced: OpenBSD
 * sys/dev/sdmmc/sdmmcreg.h (SCR_SD_SPEC, SCR_SD_BUS_WIDTHS).
 */
static int
read_scr(
	struct sd_card_unit *unit,
	uint32_t *specification,
	uint32_t *bus_widths)
{
	struct drv_sd_command command;
	uint8_t scr[SD_SCR_BYTES];
	int error;

	/* Reads the eight bytes of the SCR as one short block. */
	prepare_command(&command, SD_APP_SEND_SCR, 0, DRV_SD_RESPONSE_SHORT);
	command.data = scr;
	command.block_size = SD_SCR_BYTES;
	command.block_count = 1U;
	error = send_app_command(unit, &command);
	if (error != 0)
		return error;

	/* Succeeded: the specification version and the bus widths. */
	*specification = scr[0] & 0x0fU;
	*bus_widths = scr[1] & 0x0fU;
	return 0;
}

/*
 * Asks the card which bus speeds it has, and switches it to high speed when
 * it has that.
 *
 * *switched is set only when the card's answer to the switch names high
 * speed as selected; a card that refuses stays at the default speed, which
 * is not an error.  A question that fails leaves the card at the default
 * speed once it is back in the transfer state.  A switch that fails leaves
 * the card's mode unknown, so it fails the bring-up and the next one does
 * not ask for high speed.
 */
static int
switch_high_speed(
	struct sd_card_unit *unit,
	int *switched)
{
	struct drv_sd_command command;
	uint8_t status[SD_SWITCH_STATUS_BYTES];
	uint32_t supported;
	uint32_t selected;
	int error;

	/* Asks, without switching, which functions of group 1 the card has. */
	*switched = 0;
	prepare_command(&command, SD_SWITCH_FUNCTION, SD_SWITCH_KEEP, DRV_SD_RESPONSE_SHORT);
	command.data = status;
	command.block_size = SD_SWITCH_STATUS_BYTES;
	command.block_count = 1U;
	error = send_command(unit, &command);
	if (error != 0) {
		/* Nothing was switched: the card goes on once it is back in the transfer state. */
		error = wait_card_ready(unit, 0);
		if (error != 0)
			return error;
		return 0;
	}

	/* A card without high speed stays at the default speed. */
	supported = (uint32_t)status[SD_SWITCH_SUPPORT_BYTE] << 8;
	supported |= (uint32_t)status[SD_SWITCH_SUPPORT_BYTE + 1U];
	if ((supported & (1U << SD_SWITCH_HIGH_SPEED)) == 0)
		return 0;

	/* Switches group 1 to high speed, keeping every other group. */
	prepare_command(&command,
			SD_SWITCH_FUNCTION,
			SD_SWITCH_SET | (SD_SWITCH_KEEP & ~SD_SWITCH_GROUP1_MASK) | SD_SWITCH_HIGH_SPEED,
			DRV_SD_RESPONSE_SHORT);
	command.data = status;
	command.block_size = SD_SWITCH_STATUS_BYTES;
	command.block_count = 1U;
	error = send_command(unit, &command);
	if (error != 0) {
		/* Keeps the card at the default speed from the next bring-up on, until a new card. */
		unit->clock_limit = SD_DEFAULT_HZ;
		kern_logf("%s: the switch to high speed failed (%d), not asked again\n", unit->host.name, error);
		return error;
	}

	/* A card that did not select high speed stays at the default speed. */
	selected = status[SD_SWITCH_SELECTED_BYTE] & SD_SWITCH_GROUP1_MASK;
	if (selected != SD_SWITCH_HIGH_SPEED)
		return 0;

	/* Succeeded: the card runs at high speed once the clock follows. */
	*switched = 1;
	return 0;
}

/* Sets the card clock to the fastest rate at or below the target and the unit's limit. */
static int
set_card_clock(
	struct sd_card_unit *unit,
	uint64_t target)
{
	uint64_t actual;
	int error;

	/* Keeps under the slot's limit and under what errors lowered it to. */
	if (target > unit->clock_limit)
		target = unit->clock_limit;

	/* Has the controller set the clock. */
	actual = 0;
	error = unit->host.ops->set_clock(unit->host.context, target, &actual);
	if (error != 0)
		return error;

	/* Succeeded: the card runs at the rate the controller reports. */
	unit->card.card_clock = actual;
	return 0;
}

/* Fills in a command that moves no data and clears its response. */
static void
prepare_command(
	struct drv_sd_command *command,
	uint32_t index,
	uint32_t argument,
	enum drv_sd_response response_kind)
{
	unsigned word;

	/* Names the command, its argument and the response it expects. */
	command->index = index;
	command->argument = argument;
	command->response_kind = response_kind;

	/* Moves no data until the caller says otherwise. */
	command->data = NULL;
	command->block_size = 0;
	command->block_count = 0;
	command->write = 0;

	/* Clears what comes back. */
	for (word = 0; word < 4U; word++)
		command->response[word] = 0;

	/* No fault and no status until the controller reports them. */
	command->fault = DRV_SD_FAULT_NONE;
	command->status = 0;
}

/*
 * Has the controller send one command, and keeps its status and fault.
 *
 * Returns 0, or the errno of the failure; the fault is then never NONE.
 */
static int
send_command(
	struct sd_card_unit *unit,
	struct drv_sd_command *command)
{
	int error;

	/* Sends the command and moves its data. */
	error = unit->host.ops->send_command(unit->host.context, command);

	/* A controller that failed without naming a fault is at fault itself. */
	if (error != 0 && command->fault == DRV_SD_FAULT_NONE)
		command->fault = DRV_SD_FAULT_HOST;

	/* Keeps what the retry and the log look at. */
	unit->last_status = command->status;
	unit->last_fault = command->fault;

	/* Reports the controller's error. */
	if (error != 0)
		return error;

	/* A fault the controller named without an error still fails the command. */
	if (command->fault != DRV_SD_FAULT_NONE)
		return EIO;

	/* Succeeded: the command ran and its data moved. */
	return 0;
}

/* Sends CMD55 with the card's address, which makes the next command an application command. */
static int
announce_app_command(
	struct sd_card_unit *unit)
{
	struct drv_sd_command command;
	int error;

	/* Sends the announcement. */
	prepare_command(&command, SD_APPLICATION, unit->card.rca << 16, DRV_SD_RESPONSE_SHORT);
	error = send_command(unit, &command);
	if (error != 0)
		return error;

	/* A card that does not say so would take the next command as an ordinary one. */
	if ((command.response[0] & SD_STATUS_APP_COMMAND) == 0) {
		unit->last_fault = DRV_SD_FAULT_CARD;
		unit->last_status = command.response[0];
		return EIO;
	}

	/* Succeeded: the card waits for the application command. */
	return 0;
}

/* Sends an application command. */
static int
send_app_command(
	struct sd_card_unit *unit,
	struct drv_sd_command *command)
{
	int error;

	/* Tells the card the next command is an application command. */
	error = announce_app_command(unit);
	if (error != 0)
		return error;

	/* Sends the command itself. */
	error = send_command(unit, command);
	if (error != 0)
		return error;

	/* Succeeded: the application command ran. */
	return 0;
}

/*
 * Reads the error bits of a card status.
 *
 * Returns 0 for none, EROFS for a write to a protected card, and EIO for any
 * other error.  A read that ends at the card's last block ignores
 * OUT_OF_RANGE, which the card sets when it reads ahead past the end.
 */
static int
card_error(
	uint32_t status,
	int ignore_out_of_range)
{
	uint32_t bits;

	/* Keeps the error bits that fail a transfer. */
	bits = status & SD_CARD_ERRORS;
	if (ignore_out_of_range)
		bits &= ~SD_STATUS_OUT_OF_RANGE;

	/* A protected card refuses every write, so it is named for itself. */
	if ((bits & SD_STATUS_WP_VIOLATION) != 0)
		return EROFS;

	/* Any other error bit fails the transfer. */
	if (bits != 0)
		return EIO;

	/* Succeeded: no error bit is set. */
	return 0;
}

/* Fails a command whose response carries an error bit, keeping the status for the log. */
static int
check_card_status(
	struct sd_card_unit *unit,
	const struct drv_sd_command *command)
{
	int refused;

	/* Reads the error bits of the response. */
	refused = card_error(command->response[0], 0);
	if (refused != 0) {
		unit->last_fault = DRV_SD_FAULT_CARD;
		unit->last_status = command->response[0];
		return refused;
	}

	/* Succeeded: the card took the command. */
	return 0;
}

/*
 * Asks the card for its status until it is ready for data and back in the
 * transfer state, which a write reaches once the card has programmed the
 * blocks.  A card that answers that it is still programming is given
 * SD_PROGRAM_WAIT_US, any other state SD_READY_WAIT_US, and a card that does
 * not answer fails at once.
 *
 * With look_at_errors an error bit in any answer fails the wait, since the
 * bits are cleared as they are read; a recovery reads them away instead.
 *
 * Procedure referenced: OpenBSD sys/dev/sdmmc/sdmmc_mem.c, master
 * 859883f17cb8e20088fece5398547e4264ad30b3 (sdmmc_mem_read_block_subr, the
 * status loop).
 */
static int
wait_card_ready(
	struct sd_card_unit *unit,
	int look_at_errors)
{
	struct drv_sd_command command;
	uint64_t deadline;
	uint64_t program_deadline;
	uint32_t state;
	uint32_t ready;
	int refused;
	int passed;
	int error;

	/* Sets how long the card may take to get ready, and to finish programming. */
	error = start_deadline(SD_READY_WAIT_US, &deadline);
	if (error != 0)
		return error;
	error = start_deadline(SD_PROGRAM_WAIT_US, &program_deadline);
	if (error != 0)
		return error;

	/* Repeats the status query until the card is ready for data. */
	for (;;) {
		/* Asks the card for its status. */
		prepare_command(&command, SD_SEND_STATUS, unit->card.rca << 16, DRV_SD_RESPONSE_SHORT);
		error = send_command(unit, &command);
		if (error != 0)
			return error;

		/* An error bit in the answer is lost once read, so it fails at once. */
		if (look_at_errors) {
			refused = card_error(command.response[0], 0);
			if (refused != 0) {
				unit->last_fault = DRV_SD_FAULT_CARD;
				unit->last_status = command.response[0];
				return refused;
			}
		}

		/* A card ready for data in the transfer state has finished the last command's work. */
		ready = command.response[0] & SD_STATUS_READY_FOR_DATA;
		state = (command.response[0] >> SD_STATUS_STATE_SHIFT) & SD_STATUS_STATE_MASK;
		if (ready != 0 && state == SD_STATE_TRANSFER)
			break;

		/* A card that stays busy is given up on; one that is programming gets far longer. */
		if (state == SD_STATE_PROGRAMMING) {
			passed = deadline_passed(program_deadline);
			if (passed)
				unit->programming_expired = 1;
		} else {
			passed = deadline_passed(deadline);
		}
		if (passed) {
			unit->last_fault = DRV_SD_FAULT_DATA_TIMEOUT;
			return ETIMEDOUT;
		}

		/* Lets the card work before it is asked again. */
		kern_usleep_range(SD_READY_RETRY_US, SD_READY_RETRY_US);
	}

	/* Succeeded: the card is ready for the next command. */
	return 0;
}

/*
 * Moves one run of blocks with one command: CMD17 or CMD24 for a single
 * block, CMD18 or CMD25 followed by its stop command for more.
 *
 * The error bits of the card are looked at before the data's fault, since a
 * protected card refuses a write in the command's response and then lets the
 * data time out.
 */
static int
transfer_run(
	struct sd_card_unit *unit,
	int write,
	uint64_t block,
	uint32_t count,
	uint8_t *data)
{
	struct drv_sd_command command;
	struct drv_sd_command stop;
	uint64_t address;
	uint32_t index;
	int ignore_out_of_range;
	int refused;
	int error;

	/* A high-capacity card is addressed by block, an older card by byte. */
	address = block;
	if (!unit->card.high_capacity)
		address = block * SD_BLOCK_BYTES;

	/* Refuses an address the 32-bit argument cannot carry. */
	if (address > 0xffffffffULL)
		return EINVAL;

	/* A card that protected itself while its disk was in use takes no more writes. */
	if (write && unit->write_protected)
		return EROFS;

	/* Picks the single-block or multiple-block command of the direction. */
	if (write) {
		index = SD_WRITE_SINGLE;
		if (count > 1U)
			index = SD_WRITE_MULTIPLE;
	} else {
		index = SD_READ_SINGLE;
		if (count > 1U)
			index = SD_READ_MULTIPLE;
	}

	/* Sends the command and moves its blocks. */
	prepare_command(&command, index, (uint32_t)address, DRV_SD_RESPONSE_SHORT);
	command.data = data;
	command.block_size = SD_BLOCK_BYTES;
	command.block_count = count;
	command.write = write;
	error = send_command(unit, &command);

	/* Without a usable response there is nothing to look at. */
	if (command.fault == DRV_SD_FAULT_NO_RESPONSE ||
	    command.fault == DRV_SD_FAULT_RESPONSE_CRC ||
	    command.fault == DRV_SD_FAULT_HOST)
		return error;

	/* The card's own refusal comes before what happened to the data. */
	refused = card_error(command.response[0], 0);
	if (refused != 0) {
		unit->last_fault = DRV_SD_FAULT_CARD;
		unit->last_status = command.response[0];
		return refused;
	}

	/* The data did not move. */
	if (error != 0)
		return error;

	/* Ends a multiple-block command; the card may hold the line busy while it does. */
	if (count > 1U) {
		/* Sends the stop command. */
		prepare_command(&stop, SD_STOP_TRANSMISSION, 0, DRV_SD_RESPONSE_BUSY);
		error = send_command(unit, &stop);

		/* A stop without a usable response fails the run. */
		if (stop.fault == DRV_SD_FAULT_NO_RESPONSE ||
		    stop.fault == DRV_SD_FAULT_RESPONSE_CRC ||
		    stop.fault == DRV_SD_FAULT_HOST)
			return error;

		/* A read to the last block has the card run past the end, which is not an error. */
		ignore_out_of_range = 0;
		if (!write && block + count == unit->card.block_count)
			ignore_out_of_range = 1;

		/* The card reports in the stop's response what went wrong with the run. */
		refused = card_error(stop.response[0], ignore_out_of_range);
		if (refused != 0) {
			unit->last_fault = DRV_SD_FAULT_CARD;
			unit->last_status = stop.response[0];
			return refused;
		}

		/* The busy time of the stop did not end. */
		if (error != 0)
			return error;
	}

	/* A write is done once the card has programmed the blocks. */
	if (write) {
		error = wait_card_ready(unit, 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the run has moved. */
	return 0;
}

/*
 * Tries one run up to SD_RUN_TRIES times, recovering the card between the
 * tries; a card that a recovery cannot bring back marks the unit failed.
 *
 * CRC errors move the clock down before the next try.  A write the card
 * refuses because it is protected is not tried again.  A run whose card
 * programmed past its time is sent once more after the card is reset, once in
 * a request; a second overrun ends it.  A failed try is written to the log
 * after the recovery, so that CMD12, which stops the card's transfer, is the
 * first thing to follow the failure.
 */
static int
transfer_run_tries(
	struct sd_card_unit *unit,
	int write,
	uint64_t block,
	uint32_t count,
	uint8_t *data)
{
	const char *direction;
	enum drv_sd_fault fault;
	uint64_t limit;
	uint64_t slower;
	uint32_t status;
	unsigned attempt;
	unsigned tries;
	int recovered;
	int slowed;
	int error;

	/* Names the direction for the log. */
	direction = "read";
	if (write)
		direction = "write";

	/* Tries the run, recovering the card between the tries. */
	error = EIO;
	tries = SD_RUN_TRIES;
	for (attempt = 0; attempt < tries; attempt++) {
		/* Moves the run; a run that moved ends the tries. */
		error = transfer_run(unit, write, block, count, data);
		if (error == 0)
			break;

		/* Keeps what ended the try, which the recovery's commands replace, and counts it. */
		fault = unit->last_fault;
		status = unit->last_status;
		unit->errors++;

		/* A protected card answers the same every time; it is only brought back. */
		if (error == EROFS) {
			recovered = recover_card_tries(unit, "after a refused write");
			if (recovered != 0)
				unit->failed = 1;
			log_failed_run(unit, direction, count, block, error, status, attempt);
			break;
		}

		/* CRC errors move the clock down before the card is brought back. */
		slower = 0;
		if (fault == DRV_SD_FAULT_DATA_CRC || fault == DRV_SD_FAULT_RESPONSE_CRC) {
			limit = unit->clock_limit;
			slowed = slow_clock(unit);
			if (slowed != 0) {
				log_failed_run(unit, direction, count, block, error, status, attempt);
				unit->failed = 1;
				break;
			}

			/* Keeps a lowered rate for the log. */
			if (unit->clock_limit < limit)
				slower = unit->card.card_clock;
		}

		/* Brings the card back to the transfer state; a card that never comes back is failed. */
		recovered = recover_card_tries(unit, "after a failed run");

		/* Reports the failed try and a slower clock, after the recovery's CMD12. */
		log_failed_run(unit, direction, count, block, error, status, attempt);
		if (slower != 0) {
			kern_logf("%s: CRC errors, card clock down to %llu Hz\n",
				  unit->host.name,
				  (unsigned long long)slower);
		}
		if (recovered != 0) {
			unit->failed = 1;
			break;
		}

		/*
		 * A card that programmed past its time was reset and brought
		 * back.  The run is sent once more, so that a card that works
		 * again does not cost the request.
		 */
		if (unit->programming_expired) {
			/* A second overrun in one request ends the run. */
			if (unit->programming_resent)
				break;

			/* Sends the run again, with a try of its own when none is left. */
			unit->programming_resent = 1;
			unit->programming_expired = 0;
			if (attempt + 1U == tries)
				tries++;
		}
	}

	/* Reports why the run did not move. */
	if (error != 0)
		return error;

	/* Succeeded: the run has moved, which ends a streak of CRC errors. */
	unit->crc_streak = 0;
	return 0;
}

/* Reports a failed try of a run with the status that ended it, and the count so far. */
static void
log_failed_run(
	struct sd_card_unit *unit,
	const char *direction,
	uint32_t count,
	uint64_t block,
	int error,
	uint32_t status,
	unsigned attempt)
{
	/* Writes the try. */
	kern_logf("%s: %s of %u blocks at %llu failed (%d, status %x), try %u (errors %llu)\n",
		  unit->host.name,
		  direction,
		  count,
		  (unsigned long long)block,
		  error,
		  status,
		  attempt + 1U,
		  (unsigned long long)unit->errors);
}

/*
 * Moves one run, and a block at a time when the whole run never moves.
 *
 * A card that cannot be recovered marks the unit failed.
 */
static int
transfer_run_recovering(
	struct sd_card_unit *unit,
	int write,
	uint64_t block,
	uint32_t count,
	uint8_t *data)
{
	const char *direction;
	uint32_t index;
	int error;

	/* Moves the whole run, with its tries. */
	error = transfer_run_tries(unit, write, block, count, data);
	if (error == 0)
		return 0;

	/* A failed or overdue card, a protected card, or a run of one block has nothing left to try. */
	if (unit->failed)
		return error;
	if (unit->programming_resent)
		return error;
	if (error == EROFS)
		return error;
	if (count == 1U)
		return error;

	/* Names the direction for the log. */
	direction = "read";
	if (write)
		direction = "write";

	/* A run of several blocks that never moved goes a block at a time, each with its own tries. */
	unit->split_runs++;
	kern_logf("%s: %s of %u blocks at %llu moved a block at a time (errors %llu, split runs %llu)\n",
		  unit->host.name,
		  direction,
		  count,
		  (unsigned long long)block,
		  (unsigned long long)unit->errors,
		  (unsigned long long)unit->split_runs);
	for (index = 0; index < count; index++) {
		error = transfer_run_tries(unit, write, block + index, 1U, data + (size_t)index * SD_BLOCK_BYTES);
		if (error != 0)
			return error;
	}

	/* Succeeded: every block has moved. */
	return 0;
}

/*
 * Moves blocks run by run, stopping at the first run that fails; the caller
 * holds the unit's lock.
 */
static int
transfer_blocks(
	struct sd_card_unit *unit,
	int write,
	uint64_t block,
	uint32_t count,
	uint8_t *data)
{
	uint32_t done;
	uint32_t run;
	int error;

	/* Moves the blocks in order, a run per command. */
	for (done = 0; done < count; done += run) {
		/* The run, or what is left of the request when that is less. */
		run = count - done;
		if (run > unit->host.run_blocks)
			run = unit->host.run_blocks;

		/* Moves the run, recovering the card if it fails. */
		error = transfer_run_recovering(unit,
						write,
						block + done,
						run,
						data + (size_t)done * SD_BLOCK_BYTES);
		if (error != 0)
			return error;
	}

	/* Succeeded: every block has moved. */
	return 0;
}

/*
 * Lowers the card clock after a CRC error.
 *
 * Above the default speed one error moves the clock to the default speed.
 * At the default speed or below, SD_CRC_STREAK_LIMIT errors in a row move it
 * to the slow rate, once.  The lower limit lasts until the next reattach.
 * The card stays in its high speed mode at a lower clock, which the mode
 * allows: high speed only raises the highest clock to 50 MHz.
 */
static int
slow_clock(
	struct sd_card_unit *unit)
{
	uint64_t target;
	int error;

	/* Picks the next rate down, or none when the card already runs at the slow rate. */
	if (unit->card.card_clock > SD_DEFAULT_HZ) {
		target = SD_DEFAULT_HZ;
	} else {
		/* The slow rate is the last step. */
		if (unit->clock_limit <= SD_SLOW_HZ)
			return 0;

		/* Only errors in a row move the clock further down. */
		unit->crc_streak++;
		if (unit->crc_streak < SD_CRC_STREAK_LIMIT)
			return 0;
		target = SD_SLOW_HZ;
	}

	/* Keeps the lower rate as the limit, and counts errors afresh at it. */
	unit->crc_streak = 0;
	if (target < unit->clock_limit)
		unit->clock_limit = target;

	/* Moves the card clock down. */
	error = set_card_clock(unit, target);
	if (error != 0)
		return error;

	/* Records the slower clock, which the caller writes to the log. */
	unit->card.slowed = 1;

	/* Succeeded: the next try runs at the lower rate. */
	return 0;
}

/*
 * Tries to bring the card back to the transfer state after a failed command:
 * the transfer in progress is ended, and the card is asked until it is ready
 * for data.
 */
static int
recover_card(
	struct sd_card_unit *unit)
{
	struct drv_sd_command command;
	int error;

	/* Ends a transfer still in progress; a card with none refuses it, which is harmless. */
	prepare_command(&command, SD_STOP_TRANSMISSION, 0, DRV_SD_RESPONSE_BUSY);
	(void)send_command(unit, &command);

	/* Waits until the card is ready for data again, reading away the error bits. */
	error = wait_card_ready(unit, 0);
	if (error != 0)
		return error;

	/* Succeeded: the card is back in the transfer state. */
	return 0;
}

/*
 * Resets the controller and brings the card up again, and accepts it only
 * when it is the card that was there.
 *
 * A card that lost its power may have dropped what it had not yet written,
 * so the disk forgets its proof of persistence.
 */
static int
reinitialize_card(
	struct sd_card_unit *unit)
{
	struct drv_sd_card_info before;
	uint32_t classes;
	int differs;
	int error;

	/* Keeps the card's description, which the bring-up overwrites. */
	before = unit->card;
	classes = unit->command_classes;

	/* Brings the card up again from the reset, its bus under the limit errors left. */
	error = initialize_card_tries(unit);

	/* A card that would not come up leaves the description as it was. */
	if (error != 0) {
		unit->card = before;
		unit->command_classes = classes;
		return error;
	}

	/*
	 * Another card in the slot, or one that now describes itself otherwise,
	 * must not be written to as the old one.  The bits a card may program
	 * into its CSD later, the write protection among them, do not count.
	 */
	differs = kern_memcmp(before.cid, unit->card.cid, sizeof(before.cid));
	if (differs == 0)
		differs = kern_memcmp(&before.csd[1], &unit->card.csd[1], sizeof(before.csd) - sizeof(before.csd[0]));
	if (((before.csd[0] ^ unit->card.csd[0]) & SD_CSD_WORD0_FIXED) != 0)
		differs = 1;
	if (before.high_capacity != unit->card.high_capacity)
		differs = 1;
	if (differs != 0) {
		unit->card = before;
		unit->command_classes = classes;
		kern_logf("%s: another card is in the slot\n", unit->host.name);
		return ENXIO;
	}

	/* What was written before may not have reached the card. */
	disk_persistence_forget(unit->disk);

	/* Succeeded: the same card is back in the transfer state. */
	return 0;
}

/*
 * Brings the card back: up to SD_RECOVER_TRIES recoveries, and after those a
 * reset and a new identification.  A card that programmed past its time is
 * reset without waiting for it again.  Reports a card that never comes back,
 * naming when it was tried.
 *
 * Returns 0, or the errno of the last attempt.
 */
static int
recover_card_tries(
	struct sd_card_unit *unit,
	const char *during)
{
	unsigned again;
	int error;

	/* Tries the recovery until it succeeds, the tries run out, or a wait for programming has run out. */
	error = EIO;
	for (again = 0; again < SD_RECOVER_TRIES && !unit->programming_expired; again++) {
		/* Brings the card back; a recovery that worked ends the tries. */
		error = recover_card(unit);
		if (error == 0)
			break;
	}

	/* A card that did not come back is reset and identified again. */
	if (error != 0)
		error = reinitialize_card(unit);

	/* Reports a card that did not come back. */
	if (error != 0) {
		kern_logf("%s: the card did not come back %s (%d, status %x); it is taken as gone\n",
			  unit->host.name,
			  during,
			  error,
			  unit->last_status);
		return error;
	}

	/* Succeeded: the card is back in the transfer state. */
	return 0;
}

/*
 * Asks the card's status once, for the check of a card that may be gone.
 *
 * Returns 0 when the card answered, or a transfer went through so lately that
 * it need not be asked; ENXIO when the unit is given up; EIO when the card
 * did not answer.  Under the lock.
 */
static int
ask_card(
	struct sd_card_unit *unit)
{
	struct drv_sd_command command;
	int recent;
	int error;

	/* A unit given up stays given up. */
	if (unit->failed)
		return ENXIO;

	/* The check is no harsher than ordinary I/O: a transfer just made answers for the card. */
	recent = transfer_is_recent(unit);
	if (recent)
		return 0;

	/* Asks for the status. */
	prepare_command(&command, SD_SEND_STATUS, unit->card.rca << 16, DRV_SD_RESPONSE_SHORT);
	error = send_command(unit, &command);
	if (error != 0)
		return EIO;

	/* Succeeded: the card is there. */
	return 0;
}

/*
 * Recovers a card that did not answer the check, as a failed transfer would,
 * and gives the unit up when it does not come back.  Under the lock.
 */
static int
recover_checked(
	struct sd_card_unit *unit)
{
	int recent;
	int error;

	/* A unit given up stays given up. */
	if (unit->failed)
		return ENXIO;

	/* A transfer that went through while the questions were asked answers for it. */
	recent = transfer_is_recent(unit);
	if (recent)
		return 0;

	/* A wait of an earlier request does not count against this recovery. */
	unit->programming_expired = 0;

	/* A card that comes back to the transfer state is there. */
	error = recover_card_tries(unit, "when it was checked");
	if (error == 0)
		return 0;

	/* The card is gone: every later request fails at once. */
	unit->failed = 1;
	return ENXIO;
}

/* Keeps that a read or a write just went through.  Under the lock. */
static void
note_transfer(
	struct sd_card_unit *unit)
{
	int error;

	/* Without a counter no transfer counts as recent. */
	unit->transfer_recent = 0;
	error = start_deadline(SD_CHECK_QUIET_US, &unit->recent_deadline);
	if (error == 0)
		unit->transfer_recent = 1;
}

/* Tells whether a read or a write went through lately enough to answer for the card.  Under the lock. */
static int
transfer_is_recent(
	struct sd_card_unit *unit)
{
	int passed;

	/* Nothing went through since the card was brought up. */
	if (!unit->transfer_recent)
		return 0;

	/* The last transfer's time has run out. */
	passed = deadline_passed(unit->recent_deadline);
	if (passed) {
		unit->transfer_recent = 0;
		return 0;
	}

	/* Succeeded: the last transfer was a moment ago. */
	return 1;
}

/* Publishes the card as the disk mmcblk<unit>. */
static int
publish_disk(
	struct sd_card_unit *unit)
{
	struct disk *disk;
	int error;

	/* Allocates the disk. */
	disk = disk_alloc();
	if (disk == NULL)
		return ENOMEM;

	/* Names the disk mmcblk<unit>; the unit number is one digit. */
	disk->d_name[0] = 'm';
	disk->d_name[1] = 'm';
	disk->d_name[2] = 'c';
	disk->d_name[3] = 'b';
	disk->d_name[4] = 'l';
	disk->d_name[5] = 'k';
	disk->d_name[6] = (char)('0' + unit->host.unit);
	disk->d_name[7] = '\0';

	/* Describes the card: removable, 512-byte blocks, its capacity, runs the controller takes. */
	disk->d_flags = DISK_REMOVABLE;
	if (unit->write_protected)
		disk->d_flags |= DISK_READ_ONLY;
	disk->d_block_size = SD_BLOCK_BYTES;
	disk->d_block_count = unit->card.block_count;
	disk->d_max_transfer_blocks = unit->host.run_blocks;
	disk->d_ops = &sd_card_disk_ops;
	disk->d_data = unit;

	/* hw.diskstats lists the card as an SD/MMC disk. */
	disk_set_stats_kind(disk, DISK_STATS_KIND_SDMMC);

	/*
	 * Names the disk in the unit before it is published: the events of a new
	 * disk are read at once.
	 */
	unit->disk = disk;

	/* Publishes the disk; a disk that could not be published is given back. */
	error = disk_create(disk);
	if (error != 0) {
		unit->disk = NULL;
		(void)disk_destroy(disk);
		return error;
	}

	/* Succeeded: the card is a published disk. */
	return 0;
}

/* Writes the card's kind, identity, size and bus to the boot log. */
static void
log_card(
	const struct sd_card_unit *unit)
{
	const struct drv_sd_card_info *card;
	const char *kind;
	const char *speed;

	/* Names the card's kind. */
	card = &unit->card;
	kind = card_kind(card);

	/* Writes the card's kind, identity and size. */
	kern_logf("%s: %s %s card %s, manufacturer %02x, OEM %s, revision %u.%u, serial %08x\n",
		  unit->host.name,
		  unit->disk->d_name,
		  kind,
		  card->product,
		  card->manufacturer,
		  card->oem,
		  card->revision >> 4,
		  card->revision & 0x0fU,
		  card->serial);
	kern_logf("%s: %s %llu blocks of 512 bytes (%llu MiB)\n",
		  unit->host.name,
		  unit->disk->d_name,
		  (unsigned long long)card->block_count,
		  (unsigned long long)(card->block_count / 2048ULL));

	/* Writes how the bus runs. */
	speed = "default speed";
	if (card->high_speed)
		speed = "high speed";
	kern_logf("%s: %s bus %u-bit, %llu Hz, %s\n",
		  unit->host.name,
		  unit->disk->d_name,
		  card->bus_width,
		  (unsigned long long)card->card_clock,
		  speed);
}

/*
 * Names the card's kind: SDSC for a version 1 CSD, SDHC for a version 2 CSD
 * of up to 32 GiB, and SDXC above that.
 */
static const char *
card_kind(
	const struct drv_sd_card_info *card)
{
	/* A version 1 CSD describes a standard-capacity card. */
	if (card->csd_version == 1U)
		return "SDSC";

	/* A version 2 CSD above 32 GiB describes an extended-capacity card. */
	if (card->block_count > SD_SDHC_MAX_BLOCKS)
		return "SDXC";

	/* The rest are high-capacity cards. */
	return "SDHC";
}

/*
 * Serves one request to the card's disk: reads and writes are moved run by
 * run, and a flush has nothing to wait for, since every write has been
 * programmed before it completed.
 */
static int
disk_submit(
	struct disk *disk,
	struct bio *bio)
{
	struct sd_card_unit *unit;
	size_t transferred;
	int write;
	int gone;
	int error;

	/* Picks the unit and the direction of a read or a write. */
	unit = disk->d_data;
	write = 0;
	if (bio->b_op == BIO_WRITE)
		write = 1;

	/* Serves the request by its kind. */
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

		/* CRC errors in a row, and a wait for programming, are counted within one request. */
		unit->crc_streak = 0;
		unit->programming_expired = 0;
		unit->programming_resent = 0;

		/* A card marked failed is not tried again. */
		error = EIO;
		if (!unit->failed)
			error = transfer_blocks(unit, write, bio->b_mapped_block, bio->b_block_count, bio->b_data);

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

	/* Completes the request with the bytes it moved. */
	transferred = 0;
	if (error == 0)
		transferred = (size_t)bio->b_block_count * SD_BLOCK_BYTES;
	bio_complete(bio, error, transferred);

	/* Succeeded: the request was completed, with its own error if any. */
	return 0;
}

/* Answers a control request to the card's disk; the card has none. */
static int
disk_control(
	struct disk *disk,
	unsigned long request,
	void *argument)
{
	UNUSED_PARAMETER(disk);
	UNUSED_PARAMETER(request);
	UNUSED_PARAMETER(argument);

	/* Refuses every request. */
	return EOPNOTSUPP;
}
