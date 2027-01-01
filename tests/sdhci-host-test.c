/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the SDHCI driver on the host against a fake controller and card, and
 * checks the commands it sends: a run of blocks is one CMD18 or CMD25 with
 * the block count and the automatic CMD12, a single block is CMD17 or CMD24,
 * and a run that fails is recovered (CMD13, CMD12) and moved again one block
 * at a time.  It also checks the clock divisor a controller older than
 * version 3.00 is limited to, and the card size the driver takes from the
 * CSD of either version, with an unknown version left without a size, and
 * that the CSD confirms whether the card is addressed by block or by byte.
 * A controller whose slot was empty at the attach is taken over, and brings
 * up a card put in later.
 *
 * The build copies the driver with its include lines removed, and this file
 * includes that copy after the driver's own header and the few kernel types
 * and functions it uses, among them a fake monotonic counter.
 *
 * "-t" prints every register access, so the accesses of two builds of the
 * driver can be compared line by line.
 */

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drivers/mmc/sdhci.h>
#include <kern/klog.h>

/* The disk flags and the statistics kind the driver sets. */
#define DISK_REMOVABLE 0x1U
#define DISK_PAGE_VECTOR 0x2U
#define DISK_STATS_KIND_SDMMC 3

/* The page size of a request given as pages, which this test does not send. */
#define KERN_PAGE_SIZE 4096U

/* The kernel's C functions the driver uses are the host's; the allocations are counted. */
#define kern_malloc count_malloc
#define kern_free free
#define kern_memcmp memcmp
#define kern_memcpy memcpy
#define LOCK_RANK_DISK 1

/* The fake card's capacity in blocks. */
#define CARD_BLOCKS 1024U

/* The bytes of a CSD, and the response words the controller holds it in. */
#define CSD_BYTES 16U
#define CSD_WORDS 4U

/* The most commands one test records. */
#define LOG_MAX 512U

/* The interrupt status bits the fake sets for command and data errors. */
#define FAKE_COMMAND_TIMEOUT_ERROR 0x00010000U
#define FAKE_COMMAND_CRC_ERROR 0x00020000U
#define FAKE_DATA_TIMEOUT_ERROR 0x00100000U
#define FAKE_DATA_CRC_ERROR 0x00200000U

/* The R1 status bits the fake checks for a refused or corrupted ACMD6. */
#define FAKE_R1_COM_CRC_ERROR 0x00800000U
#define FAKE_R1_ILLEGAL_COMMAND 0x00400000U

/* The kinds of request the driver serves. */
enum bio_op {
	BIO_READ,
	BIO_WRITE,
	BIO_FLUSH,
	BIO_DISCARD
};

struct disk;
struct bio;

/* The disk operations the driver publishes. */
struct disk_ops {
	int (*submit)(struct disk *disk, struct bio *bio);
	int (*ioctl)(struct disk *disk, unsigned long request, void *argument);
};

/* The fields of a disk that the driver fills in. */
struct disk {
	char d_name[16];
	uint32_t d_flags;
	uint32_t d_block_size;
	uint64_t d_block_count;
	uint32_t d_max_transfer_blocks;
	const struct disk_ops *d_ops;
	void *d_data;
};

/* One block request, as the disk layer hands it to the driver. */
struct bio {
	enum bio_op b_op;
	void *b_data;
	const uint64_t *b_pages;
	uint32_t b_block_count;
	uint64_t b_mapped_block;
	int completed;
	int error;
	size_t transferred;
};

/* The driver's lock; the test runs on one thread. */
struct mutex {
	int held;
};

/* One command the fake controller saw, or the CMD12 it sent by itself. */
struct log_entry {
	uint32_t index;
	uint32_t argument;
	uint16_t mode;
	uint16_t count;
	int automatic;
};

/*
 * The fake controller's registers, the word at each offset, which the test
 * hands to the driver as the mapped registers.
 */
static uint32_t fake_registers[0x100U / 4U];

/* The interrupt status the fake has raised and the driver not yet cleared. */
static uint32_t fake_status;

/* The block size and count, and the transfer mode, the driver last wrote. */
static uint32_t fake_block_word;
static uint16_t fake_mode;

/* The card: its blocks, its state in the R1 status, and a pending ACMD. */
static uint8_t card_data[CARD_BLOCKS * 512U];

/*
 * The CSD the card answers CMD9 with, as the four response words: filled
 * by main() before the attach, a version 2 CSD of CARD_BLOCKS blocks.
 */
static uint32_t card_csd[CSD_WORDS];
static uint32_t card_state;
static int card_app_command;

/*
 * The card in the slot: whether there is one, the serial number and the
 * maker (the lowest and the highest word) in its identity, and its address,
 * 0 until CMD3 gives it one.  A card put into the slot starts without an
 * address and answers no command that needs one.
 */
static int card_inserted = 1;
static uint32_t card_serial = 1U;
static uint32_t card_maker = 3U;
static uint32_t card_address;

/*
 * What the highest byte of the response registers holds: a long response
 * does not reach it, so an earlier answer stays there.
 */
static uint32_t response_leftover;

/*
 * Whether the card is a high-capacity one, addressed by block, and how many
 * of its next answers to ACMD41 say the opposite, as a bit does that was
 * changed on the way: that answer has no CRC.
 */
static int card_high_capacity = 1;
static unsigned card_flipped_answers;

/*
 * Errors the card reports in its status: the command whose answer carries
 * them (12 for the automatic CMD12), the bits, how many answers to that
 * command come before without them, and how many carry them.
 */
static uint32_t report_index;
static uint32_t report_bits;
static unsigned report_after;
static unsigned report_remaining;

/* Whether the card is still programming when a write's data has crossed the bus. */
static int card_programs;

/* Whether a card that programs goes on until it is reset; each question then takes a second. */
static int card_never_programs;

/* Whether the controller leaves the answer to the automatic CMD12 out of its registers. */
static int stop_answer_lost;

/* The request the driver is serving, or NULL. */
static struct bio *served_bio;

/* How many times the driver said that the disk's card is gone. */
static unsigned gone_count;

/* The data phase under way: direction, position, blocks done, words moved. */
static int data_active;
static int data_write;
static uint32_t data_block;
static uint32_t data_count;
static uint32_t data_done;
static uint32_t data_word;
static uint32_t data_auto_stop;
static uint32_t data_command;
static uint8_t data_fifo[512];

/* A fault to inject: the command it hits, the block of the run, how often. */
static uint32_t fault_command;
static uint32_t fault_command_other;
static uint32_t fault_block;
static unsigned fault_remaining;

/* A command the card fails to answer, and how many more times it does. */
static uint32_t refuse_index;
static unsigned refuse_remaining;

/* The bus width the fake card is configured for (1 after CMD0, 4 after ACMD6). */
static unsigned card_bus_width = 1U;

/* A command whose response is corrupted on the bus after the card executed it. */
static uint32_t corrupt_response_index;
static unsigned corrupt_response_remaining;

/* A command the controller leaves without any completion or error interrupt (ETIMEDOUT). */
static uint32_t stall_index;
static unsigned stall_remaining;

/* Whether the fake card received a valid CMD8 since power-up or the last CMD0. */
static int card_saw_cmd8;

/* How many times each command was sent since the last clear, answered or not. */
static unsigned issued_count[64];

/* The lines the driver wrote, and its sleeps, of which those with the unit lock held. */
static unsigned log_lines;
static unsigned sleep_count;
static unsigned locked_sleep_count;

/* The commands seen since the last clear. */
static struct log_entry command_log[LOG_MAX];
static unsigned command_count;

/* The fake monotonic counter. */
static uint64_t host_time;

/* Whether the driver's messages are printed. */
static int verbose;

/* Whether every register access is printed. */
static int trace;

/* The disk the driver allocates. */
static struct disk fake_disk;

/* The disk slots taken and not given back, and whether publishing fails. */
static int live_disks;
static int create_fails;

/* The unit whose disk is being published. */
static unsigned publishing_unit;

/*
 * What a controller that is not a working SD slot reads as: the present state,
 * a reset that never ends, and the slot type of the capabilities.
 */
static uint32_t fake_present;
static int fake_reset_stuck;
static uint32_t fake_slot_type;

/* How often the driver prepared a lock and took memory. */
static unsigned mutex_init_count;
static unsigned malloc_count;

/* How many checks failed. */
static int failures;

bool kern_rtc_read_counter(uint64_t *counter, uint64_t *frequency_hz);
void kern_usleep_range(unsigned min_us, unsigned max_us);
struct disk *disk_alloc(void);
int disk_create(struct disk *disk);
int disk_destroy(struct disk *disk);
void *count_malloc(size_t size);
void disk_set_stats_kind(struct disk *disk, int kind);
void disk_media_gone(struct disk *disk);
void *kern_pmem_to_kernel(uint64_t address);
void bio_complete(struct bio *bio, int error, size_t transferred);
int mutex_init(struct mutex *lock, int rank, const char *name);
void mutex_lock(struct mutex *lock);
void mutex_unlock(struct mutex *lock);
void kern_logf(const char *format, ...);
uint32_t kern_mmio_read32(const volatile void *address);
void kern_mmio_write32(volatile void *address, uint32_t value);
static void fake_command(uint32_t index, uint32_t argument);
static int card_answers(uint32_t index, uint32_t argument);
static void insert_card(uint32_t serial, uint32_t maker);
static void leave_card_working(void);
static uint32_t reported_errors(uint32_t index);
static void fake_next_block(void);
static void fake_block_done(void);
static void fake_buffer_write(uint32_t value);
static uint32_t fake_buffer_read(void);
static void log_command(uint32_t index, uint32_t argument, uint16_t mode, uint16_t count, int automatic);
static void check(int condition, const char *what);
static void fill_pattern(uint8_t *data, uint32_t blocks, uint32_t seed);
static void reset_log(void);
static int submit(enum bio_op op, uint64_t block, uint32_t count, void *data, struct bio *bio);
static void test_write_run(void);
static void test_read_run(void);
static void test_single_block(void);
static void test_long_request(void);
static void test_write_fault(void);
static void test_read_fault(void);
static void test_persistent_fault(void);
static void test_version_2_divisor(void);
static void test_csd_sizes(void);
static void test_same_card(void);
static void test_leftover_bits(void);
static void test_other_card(void);
static void test_other_maker(void);
static void check_refused_card(uint32_t serial, uint32_t maker);
static void test_no_card(void);
static void test_reattach(void);
static void test_publish_failure(void);
static void test_check_answers(void);
static void test_check_gone(void);
static void test_reinitialize_errors(void);
static void test_quiet_reattach(void);
static void test_flipped_capacity(void);
static void test_standard_capacity(void);
static void test_reported_errors(void);
static void test_acmd6_response_drop(void);
static void test_reinit_cmd8_drop(void);
static void test_boot_empty(void);
static void report(uint32_t index, uint32_t bits, unsigned after, unsigned count);
static void pack_csd(const uint8_t csd[CSD_BYTES], uint32_t response[CSD_WORDS]);
static void make_csd_v1(uint32_t device_size, uint32_t multiplier, uint32_t block_length, uint32_t response[CSD_WORDS]);
static void make_csd_v2(uint32_t device_size, uint32_t response[CSD_WORDS]);

#include "sdhci-under-test.c"

/*
 * Runs every test and reports the result.
 */
int
main(
	int argc,
	char **argv)
{
	struct drv_sdhci_config config;
	struct disk *disk;
	int different;
	int error;

	/* "-v" prints the driver's own messages, "-t" every register access. */
	verbose = 0;
	trace = 0;
	different = 1;
	if (argc > 1)
		different = strcmp(argv[1], "-v");
	if (different == 0)
		verbose = 1;
	different = 1;
	if (argc > 1)
		different = strcmp(argv[1], "-t");
	if (different == 0)
		trace = 1;

	/* Gives the card a version 2 CSD of its CARD_BLOCKS blocks: one 512 KiB unit. */
	make_csd_v2(0, card_csd);

	/* Describes the fake controller as a glue would, with nothing but its registers. */
	memset(&config, 0, sizeof(config));
	config.registers = (volatile uint8_t *)fake_registers;
	config.physical_base = 0xfe340000U;
	config.unit = 0;

	/* Brings the driver up against the fake card. */
	disk = NULL;
	error = drv_sdhci_attach(&config, &disk);
	check(error == 0, "the driver initializes the fake card");
	check(disk == &fake_disk, "the attach hands back the disk");
	check(strcmp(fake_disk.d_name, "mmcblk0") == 0, "the disk is mmcblk0");
	check(fake_disk.d_max_transfer_blocks == SD_RUN_BLOCKS,
	      "the disk takes 128-block requests");
	check(sdhci_units[0].card.high_capacity == 1, "the card is addressed in blocks");
	check(sdhci_units[0].card.bus_width == 4U, "the card runs on four lines");
	check(sdhci_units[0].card.card_clock == 25000000U, "the card runs at 25 MHz");
	check(fake_disk.d_block_count == CARD_BLOCKS, "the disk has the size the CSD gives");
	if (failures != 0) {
		fprintf(stderr, "sdhci-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	/* Runs the request-order and error-path tests. */
	test_write_run();
	test_read_run();
	test_single_block();
	test_long_request();
	test_write_fault();
	test_read_fault();
	test_persistent_fault();
	test_version_2_divisor();
	test_csd_sizes();

	/* Runs the tests of a card taken out of the slot. */
	test_same_card();
	test_leftover_bits();
	test_other_card();
	test_other_maker();
	test_no_card();

	/* Runs the tests of bringing up the slot again as a new disk. */
	test_reattach();
	test_publish_failure();

	/* Runs the tests of the check of a card that may be gone. */
	test_check_answers();
	test_check_gone();
	test_reinitialize_errors();
	test_quiet_reattach();

	/* Runs the tests of how the card is addressed. */
	test_flipped_capacity();
	test_standard_capacity();

	/* Runs the tests of the errors the card reports in its status. */
	test_reported_errors();

	/* Runs the tests of ACMD6 response drops and refusals. */
	test_acmd6_response_drop();

	/* Runs the tests of CMD8 drops, quiet single-try and ETIMEDOUT. */
	test_reinit_cmd8_drop();

	/* Runs the test of a slot that was empty at the attach, on the second unit. */
	test_boot_empty();

	/* Reports the failed checks. */
	if (failures != 0) {
		fprintf(stderr, "sdhci-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	/* Reports that every check held. */
	printf("sdhci-host-test: PASS\n");

	/* Succeeded: every check held. */
	return 0;
}

/*
 * Reads the fake monotonic counter, which runs at one million ticks a
 * second and advances a thousandth of that on every read, so a deadline
 * passes in a few thousand polls.
 */
bool
kern_rtc_read_counter(
	uint64_t *counter,
	uint64_t *frequency_hz)
{
	/* Advances the counter. */
	host_time += 1000U;

	/* Succeeded: the time now and the counter's rate. */
	*counter = host_time;
	*frequency_hz = 1000000U;
	return true;
}

/* Hands out the one disk the driver needs. */
struct disk *
disk_alloc(
	void)
{
	/* The disk starts empty. */
	memset(&fake_disk, 0, sizeof(fake_disk));
	live_disks++;

	/* Succeeded: the disk. */
	return &fake_disk;
}

/* Publishes the disk, which the test has nothing to do for, or refuses it. */
int
disk_create(
	struct disk *disk)
{
	/* The unit names the disk before it is published. */
	check(sdhci_units[publishing_unit].disk == disk, "the unit names the disk it publishes");
	if (create_fails)
		return ENOSPC;

	/* Succeeded. */
	return 0;
}

/* Gives the disk slot back. */
int
disk_destroy(
	struct disk *disk)
{
	check(disk == &fake_disk, "the slot given back is the disk's");
	live_disks--;

	/* Succeeded. */
	return 0;
}

/* Takes memory and counts the take. */
void *
count_malloc(
	size_t size)
{
	void *memory;

	malloc_count++;
	memory = malloc(size);

	/* Succeeded or not: the memory. */
	return memory;
}

/* Records the statistics kind, which the test does not check. */
void
disk_set_stats_kind(
	struct disk *disk,
	int kind)
{
	(void)disk;
	(void)kind;
}

/* Counts the disks told as gone; the lock is free and the request not yet completed then. */
void
disk_media_gone(
	struct disk *disk)
{
	check(disk == &fake_disk, "the disk told as gone is the card's");
	check(sdhci_units[0].lock.held == 0, "the disk is told as gone without the unit lock");
	check(served_bio != NULL && !served_bio->completed, "the disk is told as gone before the request is completed");
	gone_count++;
}

/* Finds the kernel's view of a page, which no request of this test needs. */
void *
kern_pmem_to_kernel(
	uint64_t address)
{
	(void)address;

	/* Failed: the test hands down no pages. */
	return NULL;
}

/* Records how a request ended. */
void
bio_complete(
	struct bio *bio,
	int error,
	size_t transferred)
{
	/* The request is done with this outcome. */
	bio->completed = 1;
	bio->error = error;
	bio->transferred = transferred;
}

/* Initializes the lock. */
int
mutex_init(
	struct mutex *lock,
	int rank,
	const char *name)
{
	(void)rank;
	(void)name;

	/* The lock starts free. */
	lock->held = 0;
	mutex_init_count++;

	/* Succeeded. */
	return 0;
}

/* Takes the lock; a lock taken twice is a failure of the driver. */
void
mutex_lock(
	struct mutex *lock)
{
	/* The driver never nests the lock. */
	check(lock->held == 0, "the unit lock is not taken twice");
	lock->held = 1;
}

/* Releases the lock. */
void
mutex_unlock(
	struct mutex *lock)
{
	/* The driver releases only what it holds. */
	check(lock->held == 1, "the unit lock is released by its holder");
	lock->held = 0;
}

/* Sleeps on the fake counter, and counts the sleeps made with the unit lock held. */
void
kern_usleep_range(
	unsigned min_us,
	unsigned max_us)
{
	(void)max_us;

	/* Time passes without the processor. */
	host_time += min_us;
	sleep_count++;
	if (sdhci_units[0].lock.held != 0)
		locked_sleep_count++;
}

/* Prints a driver message when asked to. */
void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;

	/* Counts the line. */
	log_lines++;

	/* Quiet unless "-v" was given. */
	if (!verbose)
		return;

	/* Prints the message. */
	va_start(arguments, format);
	vfprintf(stderr, format, arguments);
	va_end(arguments);
}

/* A diagnostic record is counted and printed as any other line. */
void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	va_list arguments;

	/* Counts the line. */
	(void)log_class;
	log_lines++;

	/* Quiet unless "-v" was given. */
	if (!verbose)
		return;

	/* Prints the message. */
	va_start(arguments, format);
	vfprintf(stderr, format, arguments);
	va_end(arguments);
}

/* Reads a register of the fake controller. */
uint32_t
kern_mmio_read32(
	const volatile void *address)
{
	uint32_t offset;
	uint32_t word;

	/* The register's offset from the fake base. */
	offset = (uint32_t)((uintptr_t)address - (uintptr_t)fake_registers);

	/* Prints the access when asked to. */
	if (trace)
		printf("R %02x\n", (unsigned)offset);

	/* The buffer port gives the next word of the block being read. */
	if (offset == REG_BUFFER) {
		word = fake_buffer_read();

		/* Reports the word the buffer port gave. */
		return word;
	}

	/* The interrupt status is what the fake raised. */
	if (offset == REG_INT_STATUS)
		return fake_status;

	/* The present state shows no inhibit: the fake is never busy between calls. */
	if (offset == REG_PRESENT)
		return fake_present;

	/* The clock reports itself stable once enabled, and a reset ends at once. */
	if (offset == REG_CLOCK_CONTROL) {
		word = fake_registers[offset / 4U] & 0x00ffffffU;
		if ((word & 1U) != 0)
			word |= 2U;
		if (fake_reset_stuck)
			word |= (uint32_t)SOFTWARE_RESET_ALL << 24;
		return word;
	}

	/* A 100 MHz base clock, and a removable card's slot unless the test says otherwise. */
	if (offset == REG_CAPABILITIES)
		return (100U << 8) | (fake_slot_type << 30);

	/* Anything else reads back what was written. */
	return fake_registers[offset / 4U];
}

/* Writes a register of the fake controller and acts on it. */
void
kern_mmio_write32(
	volatile void *address,
	uint32_t value)
{
	uint32_t offset;
	uint8_t reset;

	/* The register's offset from the fake base. */
	offset = (uint32_t)((uintptr_t)address - (uintptr_t)fake_registers);

	/* Prints the access when asked to. */
	if (trace)
		printf("W %02x %08x\n", (unsigned)offset, (unsigned)value);

	/* Picks the register's behaviour. */
	switch (offset) {
	case REG_BUFFER:
		fake_buffer_write(value);
		return;
	case REG_INT_STATUS:
		/* The status bits are cleared by writing them. */
		fake_status &= ~value;
		return;
	case REG_BLOCK_SIZE:
		fake_block_word = value;
		return;
	case REG_TRANSFER_MODE:
		/* The transfer mode and the command go in one write, which starts the command. */
		fake_mode = (uint16_t)value;
		fake_command((value >> 24) & 0x3fU, fake_registers[REG_ARGUMENT / 4U]);
		return;
	case REG_CLOCK_CONTROL:
		/* A reset of the data line ends the data phase; a full reset clears the host width. */
		reset = (uint8_t)(value >> 24);
		if ((reset & (SOFTWARE_RESET_DATA | SOFTWARE_RESET_ALL)) != 0)
			data_active = 0;
		if ((reset & SOFTWARE_RESET_ALL) != 0)
			fake_registers[REG_HOST_CONTROL / 4U] &= ~(uint32_t)HOST_CONTROL_FOUR_BIT;
		fake_registers[offset / 4U] = value & 0x00ffffffU;
		return;
	default:
		fake_registers[offset / 4U] = value;
		return;
	}
}

/* Answers one command the way an SD card in the transfer state would. */
static void
fake_command(
	uint32_t index,
	uint32_t argument)
{
	uint32_t response;
	uint32_t count;
	int application;
	int answered;

	/* Counts the command, and stalls or fails one the test injected a fault on. */
	issued_count[index & 63U]++;
	if (index == stall_index && stall_remaining != 0) {
		stall_remaining--;
		return;
	}
	if (index == refuse_index && refuse_remaining != 0) {
		refuse_remaining--;
		fake_status |= INT_ERROR | FAKE_COMMAND_TIMEOUT_ERROR;
		return;
	}

	/* A command no card answers ends with a command time-out. */
	answered = card_answers(index, argument);
	if (!answered) {
		fake_status |= INT_ERROR | FAKE_COMMAND_TIMEOUT_ERROR;
		return;
	}

	/* The command follows CMD55 when it is an application command. */
	application = card_app_command;
	card_app_command = 0;
	response = 0;
	count = (fake_block_word >> 16) & 0xffffU;
	log_command(index, argument, fake_mode, (uint16_t)count, 0);

	/* Picks the card's answer. */
	switch (index) {
	case 55U:
		card_app_command = 1;
		response = 0x00000120U;
		break;
	case 41U:
		/* ACMD41: a high-capacity card does not answer until it has seen a valid CMD8. */
		if (application) {
			if (card_high_capacity && !card_saw_cmd8) {
				fake_status |= INT_ERROR | FAKE_COMMAND_TIMEOUT_ERROR;
				return;
			}
			response = 0x80ff8000U;
			if (card_high_capacity)
				response |= OCR_HIGH_CAPACITY;
			if (card_flipped_answers != 0) {
				card_flipped_answers--;
				response ^= OCR_HIGH_CAPACITY;
			}
		}
		break;
	case 0U:
		/* CMD0 takes the card back to the idle state, without an address and on one line. */
		card_address = 0;
		card_state = 0;
		card_bus_width = 1U;
		card_saw_cmd8 = 0;
		break;
	case 8U:
		/* CMD8: a high-capacity card echoes the voltage and check pattern; v1.x stays silent. */
		if (card_high_capacity && argument == CMD8_ARGUMENT) {
			card_saw_cmd8 = 1;
			response = argument;
		} else {
			fake_status |= INT_ERROR | FAKE_COMMAND_TIMEOUT_ERROR;
			return;
		}
		break;
	case 6U:
		/* ACMD6: switches the card's bus width unless R1 reports a refusal or error. */
		if (application) {
			response = 0x00000900U | reported_errors(6U);
			if ((response & (CARD_ERRORS | FAKE_R1_COM_CRC_ERROR | FAKE_R1_ILLEGAL_COMMAND)) == 0) {
				if ((argument & 3U) == ACMD6_FOUR_BIT) {
					card_bus_width = 4U;
				} else if ((argument & 3U) == 0U) {
					card_bus_width = 1U;
				}
			}
			if (index == corrupt_response_index && corrupt_response_remaining != 0) {
				corrupt_response_remaining--;
				fake_status |= INT_ERROR | FAKE_COMMAND_CRC_ERROR;
				return;
			}
		}
		break;
	case 2U:
		/* CMD2: the identity fills all four response words. */
		fake_registers[REG_RESPONSE0 / 4U + 1U] = 0x53553034U;
		fake_registers[REG_RESPONSE0 / 4U + 2U] = 0x03534400U;
		fake_registers[REG_RESPONSE0 / 4U + 3U] = (response_leftover << 24) | card_maker;
		response = card_serial;
		break;
	case 3U:
		card_address = 0x1234U;
		response = 0x12340000U;
		break;
	case 9U:
		/* CMD9: the CSD fills all four response words. */
		fake_registers[REG_RESPONSE0 / 4U + 1U] = card_csd[1];
		fake_registers[REG_RESPONSE0 / 4U + 2U] = card_csd[2];
		fake_registers[REG_RESPONSE0 / 4U + 3U] = card_csd[3];
		response = card_csd[0];
		break;
	case 7U:
		/* CMD7 selects the card, which enters the transfer state. */
		card_state = CARD_STATE_TRANSFER;
		break;
	case 13U:
		/* CMD13: the state, and a card still programming finishes now. */
		response = (card_state << CARD_STATE_SHIFT) | CARD_READY_FOR_DATA;
		response |= reported_errors(13U);
		if (card_state == CARD_STATE_PROGRAM && !card_never_programs)
			card_state = CARD_STATE_TRANSFER;
		if (card_never_programs)
			host_time += 1000000U;
		break;
	case 12U:
		/* CMD12 sent by the driver: the card stops and programs what it took. */
		data_active = 0;
		card_state = CARD_STATE_PROGRAM;
		break;
	case 17U:
	case 18U:
	case 24U:
	case 25U:
		/* A data command starts a data phase of one block or of the counted run. */
		data_active = 1;
		data_write = index == 24U || index == 25U;
		data_block = argument;
		if (!card_high_capacity)
			data_block = argument / 512U;
		data_count = 1;
		if (index == 18U || index == 25U)
			data_count = count;
		data_done = 0;
		data_word = 0;
		data_command = index;
		data_auto_stop = (fake_mode & XFER_AUTO_CMD12) != 0;
		card_state = CARD_STATE_DATA;
		if (data_write)
			card_state = CARD_STATE_RECEIVE;
		fake_status |= INT_CMD_COMPLETE;
		fake_next_block();
		fake_registers[REG_RESPONSE0 / 4U] = 0x00000900U | reported_errors(index);
		return;
	default:
		break;
	}

	/* Every other command completes at once with its response. */
	fake_registers[REG_RESPONSE0 / 4U] = response;
	fake_status |= INT_CMD_COMPLETE;
}

/* Reports whether a card in the slot answers a command in the state it is in. */
static int
card_answers(
	uint32_t index,
	uint32_t argument)
{
	/* An empty slot answers only CMD0, which has no response. */
	if (index == 0U)
		return 1;
	if (!card_inserted)
		return 0;

	/* The commands that name the card need its address. */
	if (index == 7U || index == 9U || index == 13U || index == 55U) {
		if ((argument >> 16) != card_address)
			return 0;
	}

	/* The data and stop commands need a card that was selected, which CMD7 leaves out of the idle state. */
	if (index == 12U || index == 17U || index == 18U || index == 24U || index == 25U) {
		if (card_state == 0)
			return 0;
	}

	/* The card answers. */
	return 1;
}

/* Puts a card with the given serial number and maker into the slot; it has just been powered up. */
static void
insert_card(
	uint32_t serial,
	uint32_t maker)
{
	card_inserted = 1;
	card_serial = serial;
	card_maker = maker;
	card_address = 0;
	card_state = 0;
	card_app_command = 0;
	card_bus_width = 1U;
	card_saw_cmd8 = 0;
	data_active = 0;
}

/* Leaves the unit with the card the attach brought up, for the next test. */
static void
leave_card_working(
	void)
{
	int error;

	/* Puts the card back and initializes it again. */
	insert_card(1U, 3U);
	sdhci_units[0].failed = 0;
	error = controller_init(&sdhci_units[0], 1);
	check(error == 0, "the card the attach brought up is initialized again");
	gone_count = 0;
}

/* Gives the error bits the next answer to a command carries, which a card reports once. */
static uint32_t
reported_errors(
	uint32_t index)
{
	/* The errors belong to another command, or have all been reported. */
	if (index != report_index || report_remaining == 0)
		return 0;

	/* Some answers come before the one with the errors. */
	if (report_after != 0) {
		report_after--;
		return 0;
	}

	/* Reports the errors. */
	report_remaining--;
	return report_bits;
}

/* Readies the buffer for the next block of the run, or injects the fault. */
static void
fake_next_block(
	void)
{
	uint32_t host_control;
	unsigned host_width;

	/* A mismatched bus width between host and card fails every data block with a CRC error. */
	host_control = (fake_registers[REG_HOST_CONTROL / 4U] >> (8U * (REG_HOST_CONTROL % 4U))) & 0xffU;
	host_width = 1U;
	if ((host_control & HOST_CONTROL_FOUR_BIT) != 0)
		host_width = 4U;
	if (host_width != card_bus_width) {
		data_active = 0;
		fake_status |= INT_ERROR | FAKE_DATA_CRC_ERROR;
		return;
	}

	/* A fault aimed at this block of this command ends the data phase with an error. */
	if (fault_remaining != 0 &&
	    (data_command == fault_command || data_command == fault_command_other) &&
	    data_done == fault_block) {
		fault_remaining--;
		data_active = 0;
		fake_status |= INT_ERROR | FAKE_DATA_TIMEOUT_ERROR;
		return;
	}

	/* A read fills the buffer from the card. */
	data_word = 0;
	if (!data_write) {
		memcpy(data_fifo, card_data + (size_t)(data_block + data_done) * 512U, 512U);
		fake_status |= INT_BUFFER_READ_READY;
		return;
	}

	/* A write waits for the driver to fill the buffer. */
	fake_status |= INT_BUFFER_WRITE_READY;
}

/* Ends a block once the buffer port has moved all of it. */
static void
fake_block_done(
	void)
{
	/* A written block goes onto the card. */
	if (data_write)
		memcpy(card_data + (size_t)(data_block + data_done) * 512U, data_fifo, 512U);
	data_done++;

	/* More blocks to go: the buffer is readied for the next. */
	if (data_done < data_count) {
		fake_next_block();
		return;
	}

	/* The run is over; the controller stops it with CMD12 when told to. */
	data_active = 0;
	if (data_auto_stop) {
		log_command(12U, 0, 0, 0, 1);
		if (!stop_answer_lost) {
			fake_registers[REG_RESPONSE0 / 4U + 3U] =
				(card_state << CARD_STATE_SHIFT) | CARD_READY_FOR_DATA | reported_errors(12U);
		}
	}

	/* A written card may go on programming until it has been asked once. */
	card_state = CARD_STATE_TRANSFER;
	if (data_write && card_programs)
		card_state = CARD_STATE_PROGRAM;
	fake_status |= INT_TRANSFER_COMPLETE;
}

/* Takes one word written to the buffer port. */
static void
fake_buffer_write(
	uint32_t value)
{
	/* A word outside a write data phase is a driver error. */
	if (!data_active || !data_write) {
		check(0, "the buffer port is written only during a write");
		return;
	}

	/* The word lands in the buffer; a full buffer ends the block. */
	memcpy(data_fifo + data_word * 4U, &value, 4U);
	data_word++;
	if (data_word == 128U)
		fake_block_done();
}

/* Gives one word of the block being read from the buffer port. */
static uint32_t
fake_buffer_read(
	void)
{
	uint32_t value;

	/* A word outside a read data phase is a driver error. */
	if (!data_active || data_write) {
		check(0, "the buffer port is read only during a read");
		return 0;
	}

	/* The next word of the buffer; an empty buffer ends the block. */
	memcpy(&value, data_fifo + data_word * 4U, 4U);
	data_word++;
	if (data_word == 128U)
		fake_block_done();

	/* Reports the word. */
	return value;
}

/* Records one command in the log. */
static void
log_command(
	uint32_t index,
	uint32_t argument,
	uint16_t mode,
	uint16_t count,
	int automatic)
{
	/* A test that sends more commands than the log holds is a failure. */
	if (command_count == LOG_MAX) {
		check(0, "the command log does not overflow");
		return;
	}

	/* Appends the command. */
	command_log[command_count].index = index;
	command_log[command_count].argument = argument;
	command_log[command_count].mode = mode;
	command_log[command_count].count = count;
	command_log[command_count].automatic = automatic;
	command_count++;
}

/* Counts a failed check and names it. */
static void
check(
	int condition,
	const char *what)
{
	/* A check that holds says nothing. */
	if (condition)
		return;

	/* Names the failed check and counts it. */
	fprintf(stderr, "sdhci-host-test: FAIL: %s\n", what);
	failures++;
}

/* Fills blocks with bytes that differ per block and per seed. */
static void
fill_pattern(
	uint8_t *data,
	uint32_t blocks,
	uint32_t seed)
{
	size_t index;

	/* Every byte depends on its position and the seed. */
	for (index = 0; index < (size_t)blocks * 512U; index++)
		data[index] = (uint8_t)(index * 7U + seed * 13U + index / 512U);
}

/* Forgets the commands of the previous test. */
static void
reset_log(
	void)
{
	command_count = 0;
	memset(issued_count, 0, sizeof(issued_count));
	log_lines = 0;
	sleep_count = 0;
	locked_sleep_count = 0;
}

/* Submits one request to the driver and checks that it completed. */
static int
submit(
	enum bio_op op,
	uint64_t block,
	uint32_t count,
	void *data,
	struct bio *bio)
{
	/* Describes the request. */
	memset(bio, 0, sizeof(*bio));
	bio->b_op = op;
	bio->b_data = data;
	bio->b_block_count = count;
	bio->b_mapped_block = block;

	/* Hands it to the driver, which completes it before returning. */
	served_bio = bio;
	(void)fake_disk.d_ops->submit(&fake_disk, bio);
	served_bio = NULL;
	check(bio->completed == 1, "the request is completed");

	/* Reports the request's own outcome. */
	return bio->error;
}

/* Has the card report errors in the answers to a command, and forgets the last test's commands. */
static void
report(
	uint32_t index,
	uint32_t bits,
	unsigned after,
	unsigned count)
{
	report_index = index;
	report_bits = bits;
	report_after = after;
	report_remaining = count;
	reset_log();
}

/*
 * An error the card reports in its status fails the write that caused it,
 * whichever answer carries it, and the write is tried again; what is not an
 * error of the transfer changes nothing.
 */
static void
test_reported_errors(
	void)
{
	static uint8_t data[4U * 512U];
	struct bio bio;
	int error;

	leave_card_working();
	fill_pattern(data, 4U, 31U);

	/* A single write: the error in the status asked after it, and in the command's own answer. */
	report(13U, 0x00080000U, 0, 1U);
	error = submit(BIO_WRITE, 40U, 1U, data, &bio);
	check(error == 0 && issued_count[24] == 2U, "reported: a block the card could not write is written again");
	report(24U, 0x40000000U, 0, 1U);
	error = submit(BIO_WRITE, 40U, 1U, data, &bio);
	check(error == 0 && issued_count[24] == 2U, "reported: a refused write command is sent again");

	/* An error that never goes away fails the request, and the card is kept. */
	report(13U, 0x00200000U, 0, 1000U);
	error = submit(BIO_WRITE, 40U, 1U, data, &bio);
	report_remaining = 0;
	check(error != 0 && bio.transferred == 0, "reported: a block that is never written fails the request");
	check(issued_count[24] == SD_TRANSFER_ATTEMPTS && sdhci_units[0].failed == 0,
	      "reported: after its tries, with the card kept");

	/* A run: the error in the answer to the automatic CMD12. */
	report(12U, 0x00080000U, 0, 1U);
	error = submit(BIO_WRITE, 40U, 4U, data, &bio);
	check(error == 0 && issued_count[25] == 1U && issued_count[24] == 4U,
	      "reported: a run whose stop reports an error is written a block at a time");
	report(12U, 0x04000000U, 0, 1U);
	error = submit(BIO_WRITE, 40U, 4U, data, &bio);
	check(error == 0 && issued_count[24] == 4U, "reported: so is a run that met a protected block");

	/* A card still programming: the error comes with the answer after the programming. */
	card_programs = 1;
	report(13U, 0x00080000U, 1U, 1U);
	error = submit(BIO_WRITE, 40U, 1U, data, &bio);
	card_programs = 0;
	check(error == 0 && issued_count[24] == 2U, "reported: an error after the programming is not missed");

	/* The error comes with the answer given while the card still programs. */
	card_programs = 1;
	report(13U, 0x00080000U, 0, 1U);
	error = submit(BIO_WRITE, 40U, 1U, data, &bio);
	card_programs = 0;
	check(error == 0 && issued_count[24] == 2U, "reported: an error during the programming is not missed");

	/* A card that never finishes programming is given up on, each try after its wait. */
	card_programs = 1;
	card_never_programs = 1;
	report(0, 0, 0, 0);
	error = submit(BIO_WRITE, 40U, 1U, data, &bio);
	card_programs = 0;
	card_never_programs = 0;
	check(error == ETIMEDOUT && bio.transferred == 0 && issued_count[24] == SD_TRANSFER_ATTEMPTS,
	      "reported: a card that never finishes programming fails the write");
	leave_card_working();

	/* The bits about the previous command are no error of the write. */
	report(13U, 0x00c00000U, 0, 1U);
	error = submit(BIO_WRITE, 40U, 1U, data, &bio);
	check(error == 0 && issued_count[24] == 1U, "reported: the bits of an earlier command do not fail a write");

	/* A read that ends at the end of the card may report the block after it. */
	report(12U, 0x80000000U, 0, 1U);
	error = submit(BIO_READ, CARD_BLOCKS - 4U, 4U, data, &bio);
	check(error == 0 && issued_count[18] == 1U && issued_count[17] == 0,
	      "reported: a read of the last blocks is not failed for reading ahead");

	/* So may a write that ends there, in the answer to the stop or in the status after it. */
	report(12U, 0x80000000U, 0, 1U);
	error = submit(BIO_WRITE, CARD_BLOCKS - 4U, 4U, data, &bio);
	check(error == 0 && issued_count[25] == 1U && issued_count[24] == 0,
	      "reported: a write of the last blocks is not failed for the block after them");
	report(13U, 0x80000000U, 0, 1U);
	error = submit(BIO_WRITE, CARD_BLOCKS - 4U, 4U, data, &bio);
	check(error == 0 && issued_count[25] == 1U && issued_count[24] == 0,
	      "reported: nor when the status after the write tells of it");

	/* Another error there still fails the run, and so does the bit anywhere else. */
	report(12U, 0x80080000U, 0, 1U);
	error = submit(BIO_WRITE, CARD_BLOCKS - 4U, 4U, data, &bio);
	check(error == 0 && issued_count[24] == 4U, "reported: another error at the end is not missed");
	report(12U, 0x80000000U, 0, 1U);
	error = submit(BIO_WRITE, CARD_BLOCKS - 5U, 4U, data, &bio);
	check(error == 0 && issued_count[24] == 4U, "reported: the bit before the end fails the run");
	report(13U, 0x80000000U, 0, 1U);
	error = submit(BIO_WRITE, CARD_BLOCKS - 1U, 1U, data, &bio);
	check(error == 0 && issued_count[24] == 2U, "reported: the bit fails a single block, which has no block after it in the run");

	/* A controller that does not keep the stop's answer leaves older bits, which are not taken for one. */
	report(0, 0, 0, 0);
	leave_card_working();
	reset_log();
	stop_answer_lost = 1;
	error = submit(BIO_WRITE, 40U, 4U, data, &bio);
	stop_answer_lost = 0;
	check(error == 0 && issued_count[25] == 1U && issued_count[24] == 0,
	      "reported: a stop without an answer does not fail the run");

	/* Nor is another value left in that register taken for one: its state is programming, under error bits. */
	report(0, 0, 0, 0);
	stop_answer_lost = 1;
	fake_registers[REG_RESPONSE0 / 4U + 3U] = 0xffff0e00U;
	error = submit(BIO_WRITE, 40U, 4U, data, &bio);
	stop_answer_lost = 0;
	check(error == 0 && issued_count[25] == 1U && issued_count[24] == 0,
	      "reported: a register that holds no answer does not fail the run");
}

/* A 128-block write is one CMD25 with the count and the automatic CMD12. */
static void
test_write_run(
	void)
{
	static uint8_t data[128U * 512U];
	struct bio bio;
	int error;

	/* Writes 128 blocks at block 100. */
	fill_pattern(data, 128U, 1U);
	reset_log();
	error = submit(BIO_WRITE, 100U, 128U, data, &bio);
	check(error == 0, "write run: the request succeeds");
	check(bio.transferred == sizeof(data), "write run: every byte is reported moved");

	/* The commands: CMD25 for the whole run, then the controller's CMD12. */
	check(command_count == 3U, "write run: three commands");
	check(command_log[0].index == 25U, "write run: CMD25");
	check(command_log[0].argument == 100U, "write run: at block 100");
	check(command_log[0].count == 128U, "write run: block count 128");
	check(command_log[0].mode == (XFER_MULTI_BLOCK | XFER_BLOCK_COUNT_ENABLE | XFER_AUTO_CMD12),
	      "write run: multiple blocks, counted, stopped by the automatic CMD12");
	check(command_log[1].index == 12U && command_log[1].automatic,
	      "write run: the controller's CMD12 ends it");
	check(command_log[2].index == 13U, "write run: the card's status is asked");

	/* The card holds what was written. */
	check(memcmp(card_data + 100U * 512U, data, sizeof(data)) == 0,
	      "write run: the card holds the data");
}

/* A 128-block read is one CMD18 with the count and the automatic CMD12. */
static void
test_read_run(
	void)
{
	static uint8_t data[128U * 512U];
	struct bio bio;
	int error;

	/* Reads back the 128 blocks at block 100. */
	memset(data, 0, sizeof(data));
	reset_log();
	error = submit(BIO_READ, 100U, 128U, data, &bio);
	check(error == 0, "read run: the request succeeds");

	/* The commands: CMD18 for the whole run, then the controller's CMD12. */
	check(command_count == 2U, "read run: two commands");
	check(command_log[0].index == 18U, "read run: CMD18");
	check(command_log[0].argument == 100U, "read run: at block 100");
	check(command_log[0].count == 128U, "read run: block count 128");
	check(command_log[0].mode == (XFER_READ | XFER_MULTI_BLOCK | XFER_BLOCK_COUNT_ENABLE | XFER_AUTO_CMD12),
	      "read run: a counted multiple-block read stopped by the automatic CMD12");
	check(command_log[1].index == 12U && command_log[1].automatic,
	      "read run: the controller's CMD12 ends it");

	/* The buffer holds what the card had. */
	check(memcmp(card_data + 100U * 512U, data, sizeof(data)) == 0,
	      "read run: the data matches the card");
}

/* A one-block request stays a single-block command without the stop. */
static void
test_single_block(
	void)
{
	static uint8_t data[512U];
	static uint8_t back[512U];
	struct bio bio;
	int error;

	/* Writes one block at block 5. */
	fill_pattern(data, 1U, 2U);
	reset_log();
	error = submit(BIO_WRITE, 5U, 1U, data, &bio);
	check(error == 0, "single write: the request succeeds");
	check(command_count == 2U && command_log[1].index == 13U, "single write: one command and the status");
	check(command_log[0].index == 24U, "single write: CMD24");
	check(command_log[0].mode == 0, "single write: no multiple-block bits");

	/* Reads it back. */
	reset_log();
	error = submit(BIO_READ, 5U, 1U, back, &bio);
	check(error == 0, "single read: the request succeeds");
	check(command_count == 1U, "single read: one command");
	check(command_log[0].index == 17U, "single read: CMD17");
	check(command_log[0].mode == XFER_READ, "single read: only the read direction");
	check(memcmp(back, data, sizeof(data)) == 0, "single read: the data matches");

	/* A flush sends nothing to the card. */
	reset_log();
	error = submit(BIO_FLUSH, 0, 0, NULL, &bio);
	check(error == 0, "flush: the request succeeds");
	check(command_count == 0U, "flush: no command");
}

/* A request longer than one run is served as runs of at most 128 blocks. */
static void
test_long_request(
	void)
{
	static uint8_t data[200U * 512U];
	struct bio bio;
	int error;

	/* Writes 200 blocks at block 400. */
	fill_pattern(data, 200U, 3U);
	reset_log();
	error = submit(BIO_WRITE, 400U, 200U, data, &bio);
	check(error == 0, "long write: the request succeeds");

	/* The runs: 128 blocks, then the 72 left. */
	check(command_count == 6U, "long write: two runs, each with its CMD12 and the status");
	check(command_log[0].index == 25U && command_log[0].argument == 400U &&
	      command_log[0].count == 128U,
	      "long write: the first run is 128 blocks at block 400");
	check(command_log[3].index == 25U && command_log[3].argument == 528U &&
	      command_log[3].count == 72U,
	      "long write: the second run is 72 blocks at block 528");
	check(memcmp(card_data + 400U * 512U, data, sizeof(data)) == 0,
	      "long write: the card holds the data");
}

/*
 * A write run that fails at its sixth block is recovered (CMD13 finds the
 * card receiving, CMD12 stops it, CMD13 waits out the programming) and
 * written again one block at a time.
 */
static void
test_write_fault(
	void)
{
	static uint8_t data[16U * 512U];
	struct bio bio;
	unsigned index;
	unsigned first_single;
	unsigned singles;
	unsigned stop;
	int in_order;
	int error;

	/* Writes 16 blocks at block 300, failing once at block 5 of the run. */
	fill_pattern(data, 16U, 4U);
	fault_command = 25U;
	fault_command_other = 25U;
	fault_block = 5U;
	fault_remaining = 1U;
	reset_log();
	error = submit(BIO_WRITE, 300U, 16U, data, &bio);
	check(error == 0, "write fault: the request succeeds after the fallback");
	check(fault_remaining == 0, "write fault: the fault was hit");
	check(command_log[0].index == 25U && command_log[0].count == 16U,
	      "write fault: the run is tried with CMD25 first");

	/* Finds the stop the recovery sent, and the single-block writes after it. */
	stop = 0;
	first_single = 0;
	singles = 0;
	in_order = 1;
	for (index = 1; index < command_count; index++) {
		if (command_log[index].index == 12U && !command_log[index].automatic && stop == 0)
			stop = index;
		if (command_log[index].index == 25U)
			check(0, "write fault: CMD25 is not tried again");
		if (command_log[index].index == 24U) {
			if (singles == 0)
				first_single = index;
			if (command_log[index].argument != 300U + singles)
				in_order = 0;
			singles++;
		}
	}

	/* The recovery came first, then every block on its own and in order. */
	check(stop != 0, "write fault: the recovery stops the card with CMD12");
	check(command_log[1].index == 13U, "write fault: the recovery asks the card's state first");
	check(first_single > stop, "write fault: the single blocks follow the recovery");
	check(singles == 16U, "write fault: all 16 blocks are written again one at a time");
	check(in_order, "write fault: the single blocks go in order");
	check(memcmp(card_data + 300U * 512U, data, sizeof(data)) == 0,
	      "write fault: the card holds the data");
	check(sdhci_units[0].failed == 0, "write fault: the card is not marked failed");
}

/* A read run that fails before its first block is read again one block at a time. */
static void
test_read_fault(
	void)
{
	static uint8_t data[8U * 512U];
	struct bio bio;
	unsigned index;
	unsigned singles;
	int error;

	/* Reads 8 blocks at block 300, failing once at the first block of the run. */
	memset(data, 0, sizeof(data));
	fault_command = 18U;
	fault_command_other = 18U;
	fault_block = 0;
	fault_remaining = 1U;
	reset_log();
	error = submit(BIO_READ, 300U, 8U, data, &bio);
	check(error == 0, "read fault: the request succeeds after the fallback");
	check(fault_remaining == 0, "read fault: the fault was hit");

	/* Counts the single-block reads. */
	singles = 0;
	for (index = 0; index < command_count; index++) {
		if (command_log[index].index == 17U)
			singles++;
	}

	/* Every block was read again and the data is the card's. */
	check(singles == 8U, "read fault: all 8 blocks are read again one at a time");
	check(memcmp(card_data + 300U * 512U, data, sizeof(data)) == 0,
	      "read fault: the data matches the card");
}

/* A card that fails every write leaves the request failed after the retries of its first block. */
static void
test_persistent_fault(
	void)
{
	static uint8_t data[4U * 512U];
	struct bio bio;
	unsigned index;
	unsigned singles;
	int error;

	/* Writes 4 blocks at block 600 to a card that fails every write. */
	fill_pattern(data, 4U, 5U);
	fault_command = 25U;
	fault_command_other = 24U;
	fault_block = 0;
	fault_remaining = 1000U;
	reset_log();
	error = submit(BIO_WRITE, 600U, 4U, data, &bio);
	fault_remaining = 0;
	check(error != 0, "persistent fault: the request fails");
	check(bio.transferred == 0, "persistent fault: no bytes are reported moved");

	/* The first block is tried as often as a block is, and the rest are not. */
	singles = 0;
	for (index = 0; index < command_count; index++) {
		if (command_log[index].index == 24U) {
			check(command_log[index].argument == 600U,
			      "persistent fault: only the first block is retried");
			singles++;
		}
	}

	/* The block had its three tries, and the card still takes commands. */
	check(singles == SD_TRANSFER_ATTEMPTS, "persistent fault: the first block is tried three times");
	check(sdhci_units[0].failed == 0, "persistent fault: a card that recovers is not marked failed");
}

/*
 * A card that lost its power (a glitch, a sleep of the machine) and is the
 * same one is initialized again, and the write reaches it.
 */
static void
test_same_card(
	void)
{
	static uint8_t data[4U * 512U];
	struct bio bio;
	int error;

	/* Takes the card's address away, and writes 4 blocks at block 700. */
	gone_count = 0;
	insert_card(1U, 3U);
	fill_pattern(data, 4U, 6U);
	reset_log();
	error = submit(BIO_WRITE, 700U, 4U, data, &bio);
	check(error == 0, "same card: the write succeeds after the card is initialized again");
	check(memcmp(card_data + 700U * 512U, data, sizeof(data)) == 0,
	      "same card: the card holds the data");
	check(gone_count == 0, "same card: the disk is not told as gone");
	check(sdhci_units[0].failed == 0, "same card: the card is not marked failed");
}

/*
 * The same card is known again when the highest byte of the response
 * registers, which is not a part of its identity, holds something else
 * than at the attach.
 */
static void
test_leftover_bits(
	void)
{
	static uint8_t data[512U];
	struct bio bio;
	int error;

	/* Leaves an earlier answer's bits in the register, and reads one block. */
	gone_count = 0;
	insert_card(1U, 3U);
	response_leftover = 0x0bU;
	reset_log();
	error = submit(BIO_READ, 700U, 1U, data, &bio);
	response_leftover = 0;
	check(error == 0, "leftover bits: the read succeeds after the card is initialized again");
	check(gone_count == 0, "leftover bits: the disk is not told as gone");

	/* Leaves the unit working. */
	leave_card_working();
}

/* A card that differs in the lowest word of the identity is another card. */
static void
test_other_card(
	void)
{
	check_refused_card(2U, 3U);
}

/* A card that differs only in the highest word of the identity is another card. */
static void
test_other_maker(
	void)
{
	check_refused_card(1U, 4U);
}

/*
 * Another card in the slot gets none of the first card's writes: the
 * request fails, the disk is told as gone, and later requests send nothing.
 */
static void
check_refused_card(
	uint32_t serial,
	uint32_t maker)
{
	static uint8_t data[4U * 512U];
	static uint8_t before[4U * 512U];
	struct bio bio;
	unsigned index;
	int error;

	/* Puts another card into the slot, and writes 4 blocks at block 700. */
	gone_count = 0;
	insert_card(serial, maker);
	memcpy(before, card_data + 700U * 512U, sizeof(before));
	fill_pattern(data, 4U, 7U);
	reset_log();
	error = submit(BIO_WRITE, 700U, 4U, data, &bio);
	check(error != 0, "other card: the write fails");
	check(gone_count != 0, "other card: the disk is told as gone");
	check(memcmp(card_data + 700U * 512U, before, sizeof(before)) == 0,
	      "other card: the card keeps what it had");

	/* No write command reached a card that answers it. */
	for (index = 0; index < command_count; index++) {
		if (command_log[index].index == 24U || command_log[index].index == 25U)
			check(0, "other card: no write command is answered");
	}

	/* A later request fails without a command. */
	reset_log();
	error = submit(BIO_READ, 700U, 1U, data, &bio);
	check(error != 0, "other card: a later read fails");
	check(command_count == 0, "other card: a later read sends no command");

	/* Leaves the unit working. */
	leave_card_working();
}

/* An empty slot fails the request and tells the disk as gone. */
static void
test_no_card(
	void)
{
	static uint8_t data[512U];
	struct bio bio;
	int error;

	/* Takes the card out, and reads one block. */
	gone_count = 0;
	card_inserted = 0;
	reset_log();
	error = submit(BIO_READ, 700U, 1U, data, &bio);
	check(error != 0, "no card: the read fails");
	check(gone_count != 0, "no card: the disk is told as gone");

	/* Leaves the unit working. */
	leave_card_working();
}

/*
 * A slot brought up again is a new disk whatever card it holds, and the
 * card of the old disk is not looked for.  An empty slot gives no disk.
 */
static void
test_reattach(
	void)
{
	static uint8_t data[4U * 512U];
	struct disk *disk;
	struct bio bio;
	int error;

	/* The card of the first disk is given up, as before a slot is brought up again. */
	card_inserted = 0;
	error = submit(BIO_READ, 700U, 1U, data, &bio);
	check(error != 0 && sdhci_units[0].failed != 0, "reattach: the old card is given up");
	gone_count = 0;

	/* Brings up another card than the one of the first disk. */
	insert_card(2U, 4U);
	disk = NULL;
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0 && disk == &fake_disk, "reattach: another card is a new disk");
	check(strcmp(fake_disk.d_name, "mmcblk0") == 0, "reattach: the disk is mmcblk0");
	check(sdhci_units[0].failed == 0, "reattach: the unit is not failed");
	fill_pattern(data, 4U, 8U);
	error = submit(BIO_WRITE, 800U, 4U, data, &bio);
	check(error == 0 && memcmp(card_data + 800U * 512U, data, sizeof(data)) == 0,
	      "reattach: the new disk writes to the new card");

	/* An empty slot gives nothing, and a later try with a card succeeds. */
	card_inserted = 0;
	disk = &fake_disk;
	error = drv_sdhci_reattach(0, &disk);
	check(error != 0 && disk == NULL, "reattach: an empty slot gives no disk");
	check(sdhci_units[0].disk == NULL, "reattach: an empty slot leaves the unit without a disk");
	insert_card(1U, 3U);
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0 && disk == &fake_disk, "reattach: the card put back is a new disk");

	/* A unit that was never attached has nothing to bring up again. */
	error = drv_sdhci_reattach(1, &disk);
	check(error == ENODEV, "reattach: a unit never attached is refused");
	error = drv_sdhci_reattach(DRV_SDHCI_UNIT_MAX, &disk);
	check(error == ENODEV, "reattach: a unit outside the table is refused");
}

/*
 * A disk that cannot be published is given back, and the lock and the
 * staging are prepared once however often the slot is brought up.
 */
static void
test_publish_failure(
	void)
{
	struct disk *disk;
	unsigned locks;
	unsigned memory;
	int live;
	int error;
	unsigned attempt;

	/* The counts as the first attach left them. */
	locks = mutex_init_count;
	memory = malloc_count;
	live = live_disks;

	/* A full disk table, many times over, takes no slot and prepares nothing again. */
	create_fails = 1;
	for (attempt = 0; attempt < 10U; attempt++) {
		disk = &fake_disk;
		error = drv_sdhci_reattach(0, &disk);
		check(error == ENOSPC && disk == NULL, "publish failure: the error is reported");
		check(sdhci_units[0].disk == NULL, "publish failure: the unit keeps no disk");
	}

	create_fails = 0;
	check(live_disks == live, "publish failure: every slot is given back");
	check(mutex_init_count == locks && locks == 1U, "publish failure: the lock is prepared once");
	check(malloc_count == memory && memory == 1U, "publish failure: the staging is taken once");

	/* The disk can be published afterwards. */
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0 && disk == &fake_disk, "publish failure: a later publication succeeds");
}

/*
 * The check of a card that answers: the status is asked, unless a transfer
 * answered for the card a moment ago, and a card silent for a moment or put
 * back is kept.
 */
static void
test_check_answers(
	void)
{
	static uint8_t data[512U];
	struct bio bio;
	int error;

	/* A card that answers its status is there. */
	leave_card_working();
	host_time += 10000000U;
	reset_log();
	error = drv_sdhci_check(0);
	check(error == 0 && issued_count[13] == 1U, "check: a card that answers is there");

	/* A transfer made a moment ago answers for the card. */
	error = submit(BIO_READ, 700U, 1U, data, &bio);
	check(error == 0, "check: a read");
	reset_log();
	error = drv_sdhci_check(0);
	check(error == 0 && issued_count[13] == 0, "check: a read just made answers for the card");
	host_time += 10000000U;
	reset_log();
	error = drv_sdhci_check(0);
	check(error == 0 && issued_count[13] == 1U, "check: five seconds later the card is asked");

	/* A card that misses one or two questions is kept, without the lock held while waiting. */
	reset_log();
	refuse_index = 13U;
	refuse_remaining = 2U;
	error = drv_sdhci_check(0);
	check(error == 0 && issued_count[13] == 3U, "check: a card that misses twice is asked again");
	check(issued_count[0] == 0 && sdhci_units[0].failed == 0, "check: and is not initialized again");
	check(sleep_count == 2U && locked_sleep_count == 0, "check: the waits are sleeps without the lock");

	/* The same card put back has no address; it is initialized again and kept. */
	insert_card(1U, 3U);
	reset_log();
	error = drv_sdhci_check(0);
	check(error == 0 && issued_count[13] == 3U && issued_count[0] == 1U, "check: a card put back is initialized again");
	check(sdhci_units[0].failed == 0, "check: and is kept");

	/* A unit that was never attached has no card. */
	error = drv_sdhci_check(1);
	check(error == ENODEV, "check: a unit never attached is refused");
}

/* The check of a card that is gone: another card and an empty slot end it at once. */
static void
test_check_gone(
	void)
{
	int error;

	/* Another card is refused after one look at its identity. */
	leave_card_working();
	host_time += 10000000U;
	insert_card(2U, 3U);
	reset_log();
	error = drv_sdhci_check(0);
	check(error == ENXIO && sdhci_units[0].failed != 0, "check: another card is gone");
	check(issued_count[2] == 1U, "check: the other card is identified once");
	check(gone_count == 0, "check: the check leaves the revoking to its caller");

	/* A unit given up stays given up without a command. */
	reset_log();
	error = drv_sdhci_check(0);
	check(error == ENXIO && issued_count[13] == 0 && issued_count[0] == 0, "check: a unit given up stays so");

	/* An empty slot is tried once and no more. */
	leave_card_working();
	host_time += 10000000U;
	card_inserted = 0;
	reset_log();
	error = drv_sdhci_check(0);
	check(error == ENXIO && sdhci_units[0].failed != 0, "check: an empty slot is gone");
	check(issued_count[13] == 3U && issued_count[0] == 1U, "check: an empty slot is initialized once");
	check(locked_sleep_count > 2U, "check: the wait for an empty slot's power-up sleeps");

	leave_card_working();
}

/*
 * The initialization after an error is tried again when one bad answer may
 * have caused it, both in a transfer and in the check.
 */
static void
test_reinitialize_errors(
	void)
{
	static uint8_t data[4U * 512U];
	struct bio bio;
	int error;

	/* One refused CMD2 in the recovery of a write leaves the card working. */
	leave_card_working();
	insert_card(1U, 3U);
	fill_pattern(data, 4U, 9U);
	reset_log();
	refuse_index = 2U;
	refuse_remaining = 1U;
	gone_count = 0;
	error = submit(BIO_WRITE, 700U, 4U, data, &bio);
	check(error == 0 && gone_count == 0 && sdhci_units[0].failed == 0, "errors: one bad CMD2 is tried again");
	check(issued_count[2] == 2U, "errors: CMD2 is sent again");

	/* Three refused CMD3s give the card up. */
	leave_card_working();
	insert_card(1U, 3U);
	reset_log();
	refuse_index = 3U;
	refuse_remaining = 3U;
	error = submit(BIO_WRITE, 700U, 4U, data, &bio);
	check(error != 0 && sdhci_units[0].failed != 0 && gone_count != 0, "errors: three bad CMD3s give the card up");
	check(issued_count[3] == 3U, "errors: CMD3 is sent three times");

	/* Another card is identified once, not three times. */
	leave_card_working();
	insert_card(2U, 3U);
	reset_log();
	error = submit(BIO_WRITE, 700U, 4U, data, &bio);
	check(error != 0 && issued_count[2] == 1U, "errors: another card is not tried again");

	/* An empty slot is not tried again. */
	leave_card_working();
	card_inserted = 0;
	reset_log();
	error = submit(BIO_READ, 700U, 1U, data, &bio);
	check(error != 0 && issued_count[0] == 1U, "errors: an empty slot is not tried again");

	/* The check tries a bad answer again, too, and gives up after three. */
	leave_card_working();
	host_time += 10000000U;
	insert_card(1U, 3U);
	reset_log();
	refuse_index = 3U;
	refuse_remaining = 1U;
	error = drv_sdhci_check(0);
	check(error == 0 && issued_count[3] == 2U && sdhci_units[0].failed == 0, "errors: the check tries CMD3 again");
	check(sleep_count - locked_sleep_count == 4U, "errors: the check waits between its questions and tries without the lock");
	insert_card(1U, 3U);
	host_time += 10000000U;
	reset_log();
	refuse_index = 3U;
	refuse_remaining = 3U;
	error = drv_sdhci_check(0);
	check(error == ENXIO && issued_count[3] == 3U && sdhci_units[0].failed != 0,
	      "errors: the check gives up after three");
	refuse_remaining = 0;

	leave_card_working();
}

/*
 * A new card is looked for without a word in the log, with sleeps, and an
 * empty slot is left without power after a short try.
 */
static void
test_quiet_reattach(
	void)
{
	struct disk *disk;
	int error;

	/* An empty slot gives up after three unanswered CMD55s. */
	card_inserted = 0;
	reset_log();
	error = drv_sdhci_reattach(0, &disk);
	check(error == ENODEV && disk == NULL, "quiet: an empty slot gives no disk");
	check(issued_count[55] == 3U, "quiet: an empty slot is given up early");
	check(log_lines == 0, "quiet: an empty slot writes nothing");
	check(sleep_count >= 3U, "quiet: the waits are sleeps");
	check((fake_registers[REG_POWER_CONTROL / 4U] >> (8U * (REG_POWER_CONTROL % 4U)) & 0xffU) == 0,
	      "quiet: the bus is left without power");

	/* A card put in is brought up without the bring-up's lines. */
	insert_card(2U, 4U);
	reset_log();
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0 && disk == &fake_disk, "quiet: a card put in is a new disk");
	check(log_lines == 0, "quiet: nothing is written");
	check(sdhci_units[0].quiet == 0, "quiet: the unit speaks again afterwards");
}

/*
 * A capacity bit that arrives flipped while the card is initialized again
 * must not change where a write lands: the CSD does not confirm it, so the
 * card is initialized once more, or given up when it never agrees.
 */
static void
test_flipped_capacity(
	void)
{
	static uint8_t data[512U];
	static uint8_t before[512U];
	struct disk *disk;
	struct bio bio;
	unsigned index;
	int error;

	/* Brings up a high-capacity card, and takes its address away. */
	insert_card(1U, 3U);
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0, "flipped capacity: the card comes up");
	insert_card(1U, 3U);

	/* One flipped answer in the recovery: the block still lands in its place, and nowhere else. */
	fill_pattern(data, 1U, 21U);
	memcpy(before, card_data + 512U * 512U, sizeof(before));
	reset_log();
	card_flipped_answers = 1U;
	error = submit(BIO_WRITE, 1U, 1U, data, &bio);
	check(card_flipped_answers == 0, "flipped capacity: the flipped answer was given");
	check(error == 0, "flipped capacity: the write succeeds after another initialization");
	check(memcmp(card_data + 1U * 512U, data, sizeof(data)) == 0,
	      "flipped capacity: the block is in its place");
	check(memcmp(card_data + 512U * 512U, before, sizeof(before)) == 0,
	      "flipped capacity: the block at the byte address is untouched");
	for (index = 0; index < command_count; index++) {
		if (command_log[index].index == 24U && command_log[index].argument != 1U)
			check(0, "flipped capacity: no write goes to another address");
	}

	/* Answers that never agree with the CSD give the card up without a write. */
	insert_card(1U, 3U);
	reset_log();
	card_flipped_answers = 1000U;
	error = submit(BIO_WRITE, 1U, 1U, data, &bio);
	card_flipped_answers = 0;
	check(error != 0 && sdhci_units[0].failed != 0, "flipped capacity: a card that never agrees is given up");
	check(memcmp(card_data + 512U * 512U, before, sizeof(before)) == 0,
	      "flipped capacity: a card given up is not written");
	leave_card_working();

	/* A new card whose answer is flipped once or twice comes up at the same look. */
	card_flipped_answers = 1U;
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0 && disk == &fake_disk, "flipped capacity: a new card comes up after one flipped answer");
	leave_card_working();
	card_flipped_answers = 2U;
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0 && disk == &fake_disk, "flipped capacity: and after two");
	leave_card_working();

	/* One that is flipped at every try of a look is refused, and comes up at the next look. */
	card_flipped_answers = 3U;
	error = drv_sdhci_reattach(0, &disk);
	check(error == EIO && disk == NULL && card_flipped_answers == 0, "flipped capacity: a new card is refused after three");
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0 && disk == &fake_disk, "flipped capacity: and comes up at the next look");
}

/*
 * A standard-capacity card has a version 1 CSD and is addressed by byte; an
 * answer that calls it a high-capacity card is refused, and so is a block
 * whose byte address does not fit in the argument.
 */
static void
test_standard_capacity(
	void)
{
	static uint8_t data[512U];
	uint32_t saved_csd[CSD_WORDS];
	struct disk *disk;
	struct bio bio;
	int error;

	/* Puts in a 2 GiB standard-capacity card. */
	memcpy(saved_csd, card_csd, sizeof(saved_csd));
	make_csd_v1(4095U, 7U, 10U, card_csd);
	card_high_capacity = 0;
	insert_card(5U, 3U);

	/* A flipped answer is refused. */
	card_flipped_answers = 3U;
	error = drv_sdhci_reattach(0, &disk);
	check(error == EIO && disk == NULL, "standard capacity: a flipped answer at every try is refused");

	/* The card's own answer brings it up. */
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0 && disk == &fake_disk, "standard capacity: the card comes up");
	check(fake_disk.d_block_count == 4194304U, "standard capacity: with the size of its CSD");
	fill_pattern(data, 1U, 22U);
	reset_log();
	error = submit(BIO_WRITE, 3U, 1U, data, &bio);
	check(error == 0 && command_log[0].index == 24U && command_log[0].argument == 3U * 512U,
	      "standard capacity: a write names the byte");
	check(memcmp(card_data + 3U * 512U, data, sizeof(data)) == 0,
	      "standard capacity: the block is in its place");

	/* The block 4 GiB and 512 bytes in would wrap around to block 1. */
	reset_log();
	error = submit(BIO_WRITE, 0x800001U, 1U, data, &bio);
	check(error != 0 && issued_count[24] == 0, "standard capacity: an address past 4 GiB is refused");

	/* Puts the first card back. */
	memcpy(card_csd, saved_csd, sizeof(saved_csd));
	card_high_capacity = 1;
	insert_card(1U, 3U);
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0, "standard capacity: the high-capacity card comes up again");
}

/*
 * A controller older than version 3.00 holds the clock divisor in eight
 * bits: a slow target stops at 128, encoded in bits 15:8 with bits 7:6
 * clear, where a version 3.00 controller goes on to 512.
 */
static void
test_version_2_divisor(
	void)
{
	struct sdhci_unit *unit;
	uint32_t word;
	unsigned saved_version;
	int error;

	/* Sets a 100 kHz clock as a version 2.00 controller. */
	unit = &sdhci_units[0];
	saved_version = unit->spec_version;
	unit->spec_version = 1U;
	error = set_clock(unit, 100000U);
	word = fake_registers[REG_CLOCK_CONTROL / 4U];
	check(error == 0, "version 2 divisor: the clock is set");
	check(((word >> 8) & 0xffU) == 0x80U, "version 2 divisor: 128 in bits 15:8");
	check((word & 0xc0U) == 0, "version 2 divisor: bits 7:6 clear");
	check(unit->card.card_clock == 390625U, "version 2 divisor: 100 MHz / 256");

	/* Sets the same clock as a version 3.00 controller. */
	unit->spec_version = 2U;
	error = set_clock(unit, 100000U);
	word = fake_registers[REG_CLOCK_CONTROL / 4U];
	check(error == 0, "version 3 divisor: the clock is set");
	check(((word >> 8) & 0xffU) == 0, "version 3 divisor: 512 has no low eight bits");
	check((word & 0xc0U) == 0x80U, "version 3 divisor: 512's upper bits in 7:6");
	check(unit->card.card_clock == 97656U, "version 3 divisor: 100 MHz / 1024");

	/* Leaves the unit as the attach found it. */
	unit->spec_version = saved_version;
}

/*
 * The driver takes a card's size from either version of the CSD: a
 * version 1 CSD multiplies its device size by two powers of two, a
 * version 2 CSD counts 512 KiB units.  A CSD of another version, or one
 * whose size comes to less than a block, gives no size.
 */
static void
test_csd_sizes(
	void)
{
	uint32_t response[CSD_WORDS];
	uint64_t blocks;

	/* A 512 MiB standard-capacity card as the emulator describes one. */
	make_csd_v1(2047U, 7U, 9U, response);
	blocks = csd_block_count(response);
	check(blocks == 1048576U, "csd v1: 512 MiB is 1048576 blocks");

	/* A 2 GiB standard-capacity card, which counts 1024-byte blocks. */
	make_csd_v1(4095U, 7U, 10U, response);
	blocks = csd_block_count(response);
	check(blocks == 4194304U, "csd v1: 2 GiB is 4194304 blocks");

	/* A 32 GB high-capacity card. */
	make_csd_v2(60719U, response);
	blocks = csd_block_count(response);
	check(blocks == 62177280U, "csd v2: 60720 units of 512 KiB");

	/* The largest version 2 device size, all 22 bits of the field. */
	make_csd_v2(0x3fffffU, response);
	blocks = csd_block_count(response);
	check(blocks == 0x100000000ULL, "csd v2: the 22-bit device size is read whole");

	/* An ultra-capacity card's version 3 CSD gives no size. */
	make_csd_v2(60719U, response);
	response[3] &= ~0x00c00000U;
	response[3] |= 0x00800000U;
	blocks = csd_block_count(response);
	check(blocks == 0, "csd v3: no size");

	/* A version 1 CSD of less than a block gives no size. */
	make_csd_v1(0, 0, 0, response);
	blocks = csd_block_count(response);
	check(blocks == 0, "csd v1: a size below one block is none");
}

/*
 * Packs a CSD, most significant byte first, into the four response words
 * the way a controller holds a long response: without its last byte (the
 * CRC), the rest shifted down by eight bits.
 */
static void
pack_csd(
	const uint8_t csd[CSD_BYTES],
	uint32_t response[CSD_WORDS])
{
	/* The lowest word holds bytes 11 to 14, the highest bytes 0 to 2. */
	response[0] = ((uint32_t)csd[11] << 24) | ((uint32_t)csd[12] << 16) |
		((uint32_t)csd[13] << 8) | csd[14];
	response[1] = ((uint32_t)csd[7] << 24) | ((uint32_t)csd[8] << 16) |
		((uint32_t)csd[9] << 8) | csd[10];
	response[2] = ((uint32_t)csd[3] << 24) | ((uint32_t)csd[4] << 16) |
		((uint32_t)csd[5] << 8) | csd[6];
	response[3] = ((uint32_t)csd[0] << 16) | ((uint32_t)csd[1] << 8) | csd[2];
}

/*
 * Builds the response words of a version 1 CSD with the given device
 * size (C_SIZE, bits 73:62), multiplier (C_SIZE_MULT, bits 49:47) and
 * read block length (READ_BL_LEN, bits 83:80), the other fields as the
 * emulator sets them.
 */
static void
make_csd_v1(
	uint32_t device_size,
	uint32_t multiplier,
	uint32_t block_length,
	uint32_t response[CSD_WORDS])
{
	uint8_t csd[CSD_BYTES];

	/* Fills the fields byte by byte, most significant first. */
	memset(csd, 0, sizeof(csd));
	csd[0] = 0x00;
	csd[1] = 0x26;
	csd[3] = 0x32;
	csd[4] = 0x5f;
	csd[5] = (uint8_t)(0x50U | (block_length & 0x0fU));
	csd[6] = (uint8_t)(0xe0U | ((device_size >> 10) & 0x03U));
	csd[7] = (uint8_t)((device_size >> 2) & 0xffU);
	csd[8] = (uint8_t)(0x3fU | ((device_size << 6) & 0xc0U));
	csd[9] = (uint8_t)(0xfcU | ((multiplier >> 1) & 0x03U));
	csd[10] = (uint8_t)(0x40U | ((multiplier << 7) & 0x80U) | 0x1fU);
	csd[15] = 0x01;

	/* Hands the CSD over as the controller would. */
	pack_csd(csd, response);
}

/* Builds the response words of a version 2 CSD with the given device size (C_SIZE, bits 69:48). */
static void
make_csd_v2(
	uint32_t device_size,
	uint32_t response[CSD_WORDS])
{
	uint8_t csd[CSD_BYTES];

	/* Fills the fields byte by byte, most significant first. */
	memset(csd, 0, sizeof(csd));
	csd[0] = 0x40;
	csd[1] = 0x0e;
	csd[3] = 0x32;
	csd[4] = 0x5b;
	csd[5] = 0x59;
	csd[7] = (uint8_t)((device_size >> 16) & 0x3fU);
	csd[8] = (uint8_t)((device_size >> 8) & 0xffU);
	csd[9] = (uint8_t)(device_size & 0xffU);
	csd[10] = 0x7f;
	csd[11] = 0x80;
	csd[12] = 0x0a;
	csd[13] = 0x40;
	csd[15] = 0x01;

	/* Hands the CSD over as the controller would. */
	pack_csd(csd, response);
}

/*
 * Checks that ACMD6 response drops are retried, fall back through CMD0 and
 * ultimately bring the card up on one line, and that only an explicit R1
 * refusal stays on one line immediately.
 */
static void
test_acmd6_response_drop(
	void)
{
	static uint8_t write_data[512U];
	static uint8_t read_data[512U];
	struct disk *disk;
	struct bio bio;
	int error;

	/* 1x dropped ACMD6 response: retried within the same init and succeeds on four lines. */
	insert_card(1U, 3U);
	corrupt_response_index = 6U;
	corrupt_response_remaining = 1U;
	reset_log();
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0, "acmd6 drop 1x: attach succeeds");
	check(issued_count[0] == 1U && issued_count[6] == 2U,
	      "acmd6 drop 1x: CMD0 sent once and ACMD6 retried once");
	check(sdhci_units[0].card.bus_width == 4U && card_bus_width == 4U,
	      "acmd6 drop 1x: host and card both on four lines");
	fill_pattern(write_data, 1U, 31U);
	error = submit(BIO_WRITE, 10U, 1U, write_data, &bio);
	check(error == 0 && sdhci_units[0].failed == 0, "acmd6 drop 1x: write succeeds");
	memset(read_data, 0, sizeof(read_data));
	error = submit(BIO_READ, 10U, 1U, read_data, &bio);
	check(error == 0 && memcmp(read_data, write_data, sizeof(read_data)) == 0,
	      "acmd6 drop 1x: read succeeds with matching data");

	/* 2x dropped ACMD6 response: retried twice within the same init and succeeds on four lines. */
	insert_card(1U, 3U);
	corrupt_response_index = 6U;
	corrupt_response_remaining = 2U;
	reset_log();
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0, "acmd6 drop 2x: attach succeeds");
	check(issued_count[0] == 1U && issued_count[6] == 3U,
	      "acmd6 drop 2x: CMD0 sent once and ACMD6 retried twice");
	check(sdhci_units[0].card.bus_width == 4U && card_bus_width == 4U,
	      "acmd6 drop 2x: host and card both on four lines");
	fill_pattern(write_data, 1U, 32U);
	error = submit(BIO_WRITE, 11U, 1U, write_data, &bio);
	check(error == 0 && sdhci_units[0].failed == 0, "acmd6 drop 2x: write succeeds");
	memset(read_data, 0, sizeof(read_data));
	error = submit(BIO_READ, 11U, 1U, read_data, &bio);
	check(error == 0 && memcmp(read_data, write_data, sizeof(read_data)) == 0,
	      "acmd6 drop 2x: read succeeds with matching data");

	/* 3x dropped ACMD6 response: first init fails with EIO, CMD0 reinit succeeds on four lines. */
	insert_card(1U, 3U);
	corrupt_response_index = 6U;
	corrupt_response_remaining = 3U;
	reset_log();
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0, "acmd6 drop 3x: attach succeeds after CMD0 reinit");
	check(issued_count[0] == 2U && issued_count[6] == 4U,
	      "acmd6 drop 3x: CMD0 sent twice and ACMD6 sent four times");
	check(sdhci_units[0].card.bus_width == 4U && card_bus_width == 4U,
	      "acmd6 drop 3x: host and card both on four lines");
	fill_pattern(write_data, 1U, 33U);
	error = submit(BIO_WRITE, 12U, 1U, write_data, &bio);
	check(error == 0 && sdhci_units[0].failed == 0, "acmd6 drop 3x: write succeeds");
	memset(read_data, 0, sizeof(read_data));
	error = submit(BIO_READ, 12U, 1U, read_data, &bio);
	check(error == 0 && memcmp(read_data, write_data, sizeof(read_data)) == 0,
	      "acmd6 drop 3x: read succeeds with matching data");

	/* ACMD6 drops every time: final init attempt skips ACMD6 and brings the card up on one line. */
	insert_card(1U, 3U);
	corrupt_response_index = 6U;
	corrupt_response_remaining = 100U;
	reset_log();
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0, "acmd6 drop always: attach succeeds on final 1-bit attempt");
	check(issued_count[0] == 3U && issued_count[6] == 6U,
	      "acmd6 drop always: three CMD0s and six ACMD6s before 1-bit fallback");
	check(sdhci_units[0].card.bus_width == 1U && card_bus_width == 1U,
	      "acmd6 drop always: host and card both on one line");
	fill_pattern(write_data, 1U, 34U);
	error = submit(BIO_WRITE, 13U, 1U, write_data, &bio);
	check(error == 0 && sdhci_units[0].failed == 0, "acmd6 drop always: write succeeds in 1-bit mode");
	memset(read_data, 0, sizeof(read_data));
	error = submit(BIO_READ, 13U, 1U, read_data, &bio);
	check(error == 0 && memcmp(read_data, write_data, sizeof(read_data)) == 0,
	      "acmd6 drop always: read succeeds in 1-bit mode");

	/* Reinitialization during I/O when ACMD6 drops every time also falls back to one line. */
	corrupt_response_remaining = 0;
	leave_card_working();
	insert_card(1U, 3U);
	corrupt_response_index = 6U;
	corrupt_response_remaining = 100U;
	reset_log();
	fill_pattern(write_data, 1U, 35U);
	error = submit(BIO_WRITE, 14U, 1U, write_data, &bio);
	check(error == 0 && sdhci_units[0].failed == 0, "acmd6 reinit always: write succeeds in 1-bit mode");
	check(issued_count[0] == 3U && issued_count[6] == 6U,
	      "acmd6 reinit always: three CMD0s and six ACMD6s before 1-bit fallback");
	check(sdhci_units[0].card.bus_width == 1U && card_bus_width == 1U,
	      "acmd6 reinit always: host and card both on one line");
	memset(read_data, 0, sizeof(read_data));
	error = submit(BIO_READ, 14U, 1U, read_data, &bio);
	check(error == 0 && memcmp(read_data, write_data, sizeof(read_data)) == 0,
	      "acmd6 reinit always: read succeeds in 1-bit mode");
	corrupt_response_remaining = 0;

	/* Explicit R1 refusal (ILLEGAL_COMMAND): stays on one line immediately without retries. */
	insert_card(1U, 3U);
	report(6U, FAKE_R1_ILLEGAL_COMMAND, 0U, 1U);
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0, "acmd6 r1 refuse: attach succeeds");
	check(issued_count[0] == 1U && issued_count[6] == 1U,
	      "acmd6 r1 refuse: CMD0 sent once and ACMD6 sent once");
	check(sdhci_units[0].card.bus_width == 1U && card_bus_width == 1U,
	      "acmd6 r1 refuse: host and card both on one line");
	fill_pattern(write_data, 1U, 36U);
	error = submit(BIO_WRITE, 15U, 1U, write_data, &bio);
	check(error == 0 && sdhci_units[0].failed == 0, "acmd6 r1 refuse: write succeeds in 1-bit mode");
	memset(read_data, 0, sizeof(read_data));
	error = submit(BIO_READ, 15U, 1U, read_data, &bio);
	check(error == 0 && memcmp(read_data, write_data, sizeof(read_data)) == 0,
	      "acmd6 r1 refuse: read succeeds in 1-bit mode");
	report_remaining = 0;

	leave_card_working();
}

/*
 * Checks that CMD8 is retried up to three times on bus errors, sent only once
 * when quiet, never retried on ETIMEDOUT, and never skips ACMD41.
 */
static void
test_reinit_cmd8_drop(
	void)
{
	static uint8_t write_data[4U * 512U];
	static uint8_t read_data[4U * 512U];
	struct disk *disk;
	struct bio bio;
	int error;

	/* 1x dropped CMD8 during reinit: retried once and card recovers with I/O working. */
	leave_card_working();
	insert_card(1U, 3U);
	fill_pattern(write_data, 4U, 41U);
	reset_log();
	refuse_index = 8U;
	refuse_remaining = 1U;
	gone_count = 0;
	error = submit(BIO_WRITE, 700U, 4U, write_data, &bio);
	check(error == 0 && gone_count == 0 && sdhci_units[0].failed == 0,
	      "cmd8 drop 1x: write recovers instead of losing the card");
	check(issued_count[8] == 2U, "cmd8 drop 1x: CMD8 sent twice");
	memset(read_data, 0, sizeof(read_data));
	error = submit(BIO_READ, 700U, 4U, read_data, &bio);
	check(error == 0 && memcmp(read_data, write_data, sizeof(read_data)) == 0,
	      "cmd8 drop 1x: subsequent read succeeds with matching data");
	refuse_remaining = 0;

	/* 2x dropped CMD8 during reinit: retried twice and card recovers with I/O working. */
	leave_card_working();
	insert_card(1U, 3U);
	fill_pattern(write_data, 4U, 42U);
	reset_log();
	refuse_index = 8U;
	refuse_remaining = 2U;
	gone_count = 0;
	error = submit(BIO_WRITE, 704U, 4U, write_data, &bio);
	check(error == 0 && gone_count == 0 && sdhci_units[0].failed == 0,
	      "cmd8 drop 2x: write recovers on third CMD8");
	check(issued_count[8] == 3U, "cmd8 drop 2x: CMD8 sent three times");
	memset(read_data, 0, sizeof(read_data));
	error = submit(BIO_READ, 704U, 4U, read_data, &bio);
	check(error == 0 && memcmp(read_data, write_data, sizeof(read_data)) == 0,
	      "cmd8 drop 2x: subsequent read succeeds with matching data");
	refuse_remaining = 0;

	/* 3x dropped CMD8 during reinit: stops after three CMD8s, still tries ACMD41, then fails. */
	leave_card_working();
	insert_card(1U, 3U);
	fill_pattern(write_data, 4U, 43U);
	reset_log();
	refuse_index = 8U;
	refuse_remaining = 3U;
	gone_count = 0;
	error = submit(BIO_WRITE, 708U, 4U, write_data, &bio);
	check(error != 0 && gone_count != 0 && sdhci_units[0].failed != 0,
	      "cmd8 drop 3x: write fails after three dropped CMD8s");
	check(issued_count[8] == 3U, "cmd8 drop 3x: CMD8 sent three times");
	check(issued_count[41] >= 1U, "cmd8 drop 3x: ACMD41 is not skipped");
	error = submit(BIO_READ, 708U, 4U, read_data, &bio);
	check(error != 0, "cmd8 drop 3x: subsequent read fails on failed unit");
	refuse_remaining = 0;

	/* Quiet reattach with 1x dropped CMD8: sends CMD8 only once and does not skip ACMD41. */
	insert_card(1U, 3U);
	reset_log();
	refuse_index = 8U;
	refuse_remaining = 1U;
	disk = &fake_disk;
	error = drv_sdhci_reattach(0, &disk);
	check(error != 0 && disk == NULL, "cmd8 quiet 1x: quiet reattach fails after single CMD8 drop");
	check(issued_count[8] == 1U, "cmd8 quiet 1x: CMD8 sent only once when quiet");
	check(issued_count[41] >= 1U, "cmd8 quiet 1x: ACMD41 is not skipped");
	refuse_remaining = 0;

	/* Next quiet reattach without a fault succeeds and I/O works. */
	error = drv_sdhci_reattach(0, &disk);
	check(error == 0 && disk == &fake_disk, "cmd8 quiet 1x: next reattach succeeds");
	fill_pattern(write_data, 4U, 44U);
	error = submit(BIO_WRITE, 712U, 4U, write_data, &bio);
	check(error == 0, "cmd8 quiet 1x: write succeeds after recovery");
	memset(read_data, 0, sizeof(read_data));
	error = submit(BIO_READ, 712U, 4U, read_data, &bio);
	check(error == 0 && memcmp(read_data, write_data, sizeof(read_data)) == 0,
	      "cmd8 quiet 1x: read succeeds after recovery");

	/* CMD8 ETIMEDOUT: not retried, does not skip ACMD41, and fails the transfer. */
	leave_card_working();
	insert_card(1U, 3U);
	fill_pattern(write_data, 4U, 45U);
	reset_log();
	stall_index = 8U;
	stall_remaining = 1U;
	gone_count = 0;
	error = submit(BIO_WRITE, 716U, 4U, write_data, &bio);
	check(error != 0 && gone_count != 0 && sdhci_units[0].failed != 0,
	      "cmd8 etimedout: write fails without retrying CMD8");
	check(issued_count[8] == 1U, "cmd8 etimedout: CMD8 sent only once");
	check(issued_count[41] >= 1U, "cmd8 etimedout: ACMD41 is not skipped");
	error = submit(BIO_READ, 716U, 4U, read_data, &bio);
	check(error != 0, "cmd8 etimedout: subsequent read fails on failed unit");
	stall_remaining = 0;

	leave_card_working();
}

/*
 * A controller whose slot had no card at the attach is taken over, unless it
 * does not answer or its card cannot be changed, and a card put in later is
 * brought up as the unit's disk.
 */
static void
test_boot_empty(
	void)
{
	static uint8_t write_data[4U * 512U];
	struct drv_sdhci_config config;
	struct disk *disk;
	struct bio bio;
	int error;

	/* Describes the second controller, whose slot is empty. */
	memset(&config, 0, sizeof(config));
	config.registers = (volatile uint8_t *)fake_registers;
	config.physical_base = 0xfe300000U;
	config.unit = 1;
	card_inserted = 0;

	/* A controller whose registers read all ones is not taken. */
	fake_present = 0xffffffffU;
	error = drv_sdhci_attach_empty(&config);
	check(error == ENXIO, "boot empty: a controller that reads all ones is refused");
	fake_present = 0;

	/* Nor is one whose reset never ends. */
	fake_reset_stuck = 1;
	error = drv_sdhci_attach_empty(&config);
	check(error == ENXIO, "boot empty: a controller stuck in reset is refused");
	fake_reset_stuck = 0;

	/* Nor a slot whose card cannot be changed. */
	fake_slot_type = 1U;
	error = drv_sdhci_attach_empty(&config);
	check(error == ENODEV, "boot empty: an embedded slot is refused");
	fake_slot_type = 0;

	/* A refused unit stays free: the attach may use it, and fails as for an empty slot. */
	error = drv_sdhci_reattach(1, &disk);
	check(error == ENODEV, "boot empty: a refused unit is not taken");
	disk = &fake_disk;
	error = drv_sdhci_attach(&config, &disk);
	check(error == ETIMEDOUT && disk == NULL, "boot empty: the attach of an empty slot times out");

	/* The empty slot is taken, once, and left without clock and power. */
	error = drv_sdhci_attach_empty(&config);
	check(error == 0, "boot empty: the empty slot is taken");
	check((fake_registers[REG_CLOCK_CONTROL / 4U] & 0xffffU) == 0, "boot empty: the card clock is left off");
	check((fake_registers[REG_POWER_CONTROL / 4U] >> (8U * (REG_POWER_CONTROL % 4U)) & 0xffU) == 0,
	      "boot empty: the bus is left without power");
	error = drv_sdhci_attach_empty(&config);
	check(error == EBUSY, "boot empty: a taken unit is not taken again");
	error = drv_sdhci_attach(&config, &disk);
	check(error == EBUSY, "boot empty: a taken unit is not attached");

	/* A look at the slot that is still empty gives no disk and writes nothing. */
	log_lines = 0;
	disk = &fake_disk;
	error = drv_sdhci_reattach(1, &disk);
	check(error == ENODEV && disk == NULL, "boot empty: no disk while the slot is empty");
	check(log_lines == 0, "boot empty: the look writes nothing");

	/* A card put in is the disk of the second unit, and it works. */
	insert_card(1U, 3U);
	publishing_unit = 1;
	error = drv_sdhci_reattach(1, &disk);
	check(error == 0 && disk == &fake_disk, "boot empty: a card put in is a new disk");
	check(strcmp(fake_disk.d_name, "mmcblk1") == 0, "boot empty: the disk is mmcblk1");
	fill_pattern(write_data, 4U, 51U);
	error = submit(BIO_WRITE, 720U, 4U, write_data, &bio);
	check(error == 0 && memcmp(card_data + 720U * 512U, write_data, sizeof(write_data)) == 0,
	      "boot empty: the disk writes to the card");
}
