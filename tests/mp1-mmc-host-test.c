/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the SD card slot's driver of the Moonphaser SoC v1 (mp1)
 * together with the SD memory card layer, on a model of the controller with
 * an SD card behind it.
 *
 * The model holds the controller's registers (CTRL, CLKDIV, CMD, ARG,
 * BLKSIZE, BLKCNT, STATUS, IRQ_STAT, IRQ_EN, RESP0-3, DATA, TIMEOUT), its
 * two FIFOs of 128 words and an engine that moves one card clock at a time:
 * command, response, busy, the parallel data read, the data write with its
 * CRC status and busy, and the trailing clocks.  The card clock stops while
 * a FIFO cannot take or give a word.  The clock of the model moves by 300 ns
 * at every register access and by the longest time of every sleep.  A
 * scenario may model the controller that takes a divider of 0 as 1, the card
 * that never answers or never finishes, and a CPU taken away between two
 * accesses.
 *
 * Every rule a driver must keep with this controller is watched in every
 * scenario: no start, divider or width change while the engine is busy, no
 * data start with words left in a FIFO, no read of an empty RX FIFO, no write
 * to a full TX FIFO, RESP1-3 read only for a long response, no interrupt
 * enabled, no response type 3, no command before a changed divider has had
 * 10 us, no initialization clocks before the card clock has run 1 ms, no data
 * at a bus width the card does not use, no soft reset before a command is
 * done unless its 100 ms are over, nothing outside the registers, only 32-bit accesses,
 * no sleep with preemption off, and every lock, preemption hold and mapping
 * undone.
 *
 * Each scenario runs in its own process, since the driver is brought up once:
 *
 *   mp1-mmc-host-test SCENARIO
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include DRIVER_SOURCE

#include <kern/disk.h>
#include <kern/lock.h>

/* The fake card's capacity in blocks. */
#define CARD_BLOCKS		4096U
#define CARD_BYTES		((size_t)CARD_BLOCKS * 512U)

/* The card's states, numbered as the current state field of its status. */
#define ST_IDLE			0U
#define ST_READY		1U
#define ST_IDENT		2U
#define ST_STBY			3U
#define ST_TRAN			4U
#define ST_DATA			5U
#define ST_RCV			6U
#define ST_PRG			7U

/* The node's registers and the size of its window. */
#define NODE_ADDRESS		0x10020000ULL
#define NODE_SIZE		0x10000U

/* The engine's states; the data write states come last, as STATUS[1] tells them apart. */
enum engine_state {
	E_IDLE,
	E_INIT,
	E_COMMAND,
	E_WAIT_RESPONSE,
	E_RESPONSE,
	E_BUSY,
	E_TRAIL,
	E_READ_HOLD,
	E_WRITE_WAIT,
	E_WRITE_DATA,
	E_WRITE_CRC,
	E_WRITE_STATUS,
	E_WRITE_BUSY
};

/* The parallel data read's states. */
enum read_state {
	D_IDLE,
	D_WAIT,
	D_DATA,
	D_CRC
};

/* What the card makes of one command. */
struct reply {
	int respond;
	int long_response;
	uint32_t response[4];
	int crc_error;
	uint32_t busy_clocks;
	int sends_data;
};

/* The fake controller. */
struct engine {
	uint32_t clock_enable;
	uint32_t four_bit;
	uint32_t divider;
	uint32_t argument;
	uint32_t block_size;
	uint32_t block_count;
	uint32_t timeout;
	uint32_t irq_status;
	uint32_t irq_enable;
	uint32_t response[4];
	int command_done;
	int data_done;
	int command_timeout;
	int command_crc;
	int data_timeout;
	int data_crc;
	int write_nak;
	int dropped;
	uint32_t tx[128];
	unsigned tx_head;
	unsigned tx_count;
	uint32_t rx[128];
	unsigned rx_head;
	unsigned rx_count;

	enum engine_state state;
	uint64_t count;
	enum read_state read;
	uint64_t read_count;
	unsigned read_sub;
	unsigned read_word;
	uint8_t read_block_data[512];
	uint64_t read_delay;

	/* The command latched by an accepted start. */
	uint32_t index;
	uint32_t latched_argument;
	uint32_t response_type;
	int check_crc;
	int check_busy;
	int data_enable;
	int data_write;
	uint32_t latched_size;
	uint32_t blocks_left;
	uint32_t blocks_done;
	struct reply reply;
	uint32_t busy_left;

	/* The write's word being sent and the block gathered for the card. */
	int tx_valid;
	uint32_t tx_word;
	unsigned tx_sub;
	unsigned tx_index;
	uint8_t tx_block[512];
	unsigned words_pushed;

	/* When the command started, the divider and clock last changed, and when a soft reset ends. */
	uint64_t divider_written_ns;
	uint64_t clock_on_ns;
	uint64_t started_ns;
	uint64_t reset_until;
	uint64_t next_tick;
};

/* The card in the slot, and the faults it takes. */
struct card {
	int present;
	unsigned state;
	int app;
	int powered_left;
	uint32_t rca;
	uint32_t cid[4];
	uint32_t csd[4];
	uint8_t scr[8];
	int programming_left;
	uint8_t memory[CARD_BYTES];
	uint32_t data_index;
	uint32_t data_block;
	uint32_t data_argument;

	/* One command not answered, or answered with a bad CRC, or never leaving busy. */
	int mute_index;
	int crc_index;
	int stuck_index;

	/* One block read with a bad CRC, or written and refused; -1 for none. */
	int data_crc_block;
	int nak_block;

	/* A read whose data never comes (once, or always), and how late the next read's data is. */
	int no_data;
	int no_data_ever;
	uint64_t data_delay_ns;

	/* A written block that gets no CRC status, or whose busy time never ends; -1 for none. */
	int no_token_block;
	int stuck_block;
	uint32_t write_busy;

	/* A card that never powers up, and how long the next write keeps it programming. */
	int never_ready;
	uint64_t program_ns;
	uint64_t busy_until;
	int four_bit;

	/* The commands the card received, by index. */
	unsigned received[64];
};

/* One register write the attach is checked by. */
struct event {
	char kind;
	uint32_t value;
	uint32_t timeout;
};

/* The options of the device tree a scenario builds. */
struct tree_options {
	int node;
	int disabled;
	int reg;
	uint32_t reg_size;
	uint32_t bus_width;
	uint32_t max_frequency;
	int max_zero;
	int max_two_cells;
	int high_speed;
	uint32_t source_hz;
};

static struct engine sim;
static struct card card;

/* The registers' window, and the model's clock in nanoseconds. */
static uint8_t window[NODE_SIZE];
static uint64_t now_ns;
static uint64_t counter_offset_ns;
static uint64_t read_cost_ns = 300U;
static int stall_gap_phase;

/* The smallest divider the modelled controller runs at: 0, or 1 with 0 read back as 1. */
static uint32_t least_divider;

/* How long the CPU is taken away between a read of the status and the next read of the counter. */
static uint64_t stolen_ns;
static int status_looked;

/* The controller's injected faults. */
static unsigned drop_starts;
static int absent_status;

/* A status that a stopped controller keeps giving; 0 for none. */
static uint32_t stuck_status;

/* What was seen. */
static struct event events[256];
static unsigned event_count;
static unsigned status_reads;
static unsigned data_reads;
static unsigned counter_reads;
static unsigned soft_resets;
static unsigned init_writes;
static unsigned violations;

/* Preemption. */
static int preempt_depth;
static uint64_t held_since_ns;
static uint64_t held_longest_ns;
static unsigned preempt_releases;
static unsigned sleeps;

/* The mappings, the locks and the disks. */
static unsigned maps;
static unsigned unmaps;
static int locks_held;
static unsigned disks_allocated;
static unsigned disks_published;
static unsigned disks_destroyed;
static struct disk *held_disk;

/* The log, and how many CMD12s the card had received when a failure was last written. */
static unsigned stops_at_data_log;
static unsigned stops_at_run_log;
static char log_text[65536];
static unsigned log_lines;

/* The slot the driver registered. */
static struct mmc_slot_config slot_config;
static unsigned slot_registers;

/* The completed request. */
static int completed_error;
static size_t completed_bytes;

static int failures;

static uint8_t blob[4096];
static uint8_t structure[2048];
static uint32_t structure_length;
static char strings[512];
static uint32_t strings_length;
static struct drv_fdt tree;

/* Prints one check's outcome and counts a failure. */
static void
check(
	int condition,
	const char *what)
{
	if (condition) {
		printf("PASS: %s\n", what);
	} else {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/* Records a broken rule of the controller; only the first few are written. */
static void
violation(
	const char *what)
{
	violations++;
	if (violations <= 8U)
		printf("FAIL: rule broken: %s (at %llu ns)\n", what, (unsigned long long)now_ns);
	failures++;
}

/* ------------------------------------------------------------------ card */

/* Sets width bits of a 128-bit register at start. */
static void
set_bits(
	uint32_t *words,
	uint32_t start,
	uint32_t width,
	uint32_t value)
{
	uint32_t bit;
	uint32_t position;

	for (bit = 0; bit < width; bit++) {
		position = start + bit;
		if (((value >> bit) & 1U) != 0)
			words[position / 32U] |= 1U << (position % 32U);
	}
}

/* Builds the card: version 2, high capacity, 4096 blocks. */
static void
insert_card(
	void)
{
	size_t index;

	memset(&card, 0, sizeof(card));
	card.present = 1;
	card.rca = 0xb368U;
	card.mute_index = -1;
	card.crc_index = -1;
	card.stuck_index = -1;
	card.data_crc_block = -1;
	card.nak_block = -1;
	card.no_token_block = -1;
	card.stuck_block = -1;
	card.write_busy = 20U;

	/* Manufacturer 03, OEM "SD", product "SU08G", revision 8.0, serial 12345678. */
	set_bits(card.cid, 120U, 8U, 0x03U);
	set_bits(card.cid, 104U, 16U, ('S' << 8) | 'D');
	set_bits(card.cid, 96U, 8U, 'S');
	set_bits(card.cid, 88U, 8U, 'U');
	set_bits(card.cid, 80U, 8U, '0');
	set_bits(card.cid, 72U, 8U, '8');
	set_bits(card.cid, 64U, 8U, 'G');
	set_bits(card.cid, 56U, 8U, 0x80U);
	set_bits(card.cid, 24U, 32U, 0x12345678U);

	/* Version 2: (3 + 1) * 1024 blocks, the switch class listed. */
	set_bits(card.csd, 126U, 2U, 1U);
	set_bits(card.csd, 84U, 12U, 0x5b5U);
	set_bits(card.csd, 80U, 4U, 9U);
	set_bits(card.csd, 48U, 22U, 3U);

	/* Specification 2.00, one and four data lines. */
	card.scr[0] = 0x02U;
	card.scr[1] = 0x05U;

	/* A pattern that names each block. */
	for (index = 0; index < CARD_BYTES; index++)
		card.memory[index] = (uint8_t)(index * 7U + index / 512U);
}

/* The card status in the current state. */
static uint32_t
card_status(
	void)
{
	uint32_t status;

	status = card.state << 9;
	if (card.state == ST_TRAN || card.state == ST_STBY || card.state == ST_PRG)
		status |= 0x100U;
	return status;
}

/* Answers with a short response. */
static void
respond(
	struct reply *reply,
	uint32_t value)
{
	reply->respond = 1;
	reply->response[0] = value;
}

/* What the card makes of one command it receives. */
static void
card_command(
	uint32_t index,
	uint32_t argument,
	struct reply *reply)
{
	uint32_t status;
	unsigned word;
	int app;

	memset(reply, 0, sizeof(*reply));
	if (!card.present)
		return;
	card.received[index]++;
	app = card.app;
	card.app = 0;

	/* CMD0 expects no response. */
	if (index == 0U) {
		card.state = ST_IDLE;
		card.powered_left = 2;
		card.busy_until = 0;
		card.four_bit = 0;
		return;
	}

	/* One command the card does not hear. */
	if (card.mute_index == (int)index) {
		card.mute_index = -1;
		return;
	}

	if (app && index == 41U) {
		if (card.never_ready) {
			respond(reply, 0x00ff8000U);
		} else if (card.powered_left > 0) {
			card.powered_left--;
			respond(reply, 0x00ff8000U);
		} else {
			card.state = ST_READY;
			respond(reply, 0xc0ff8000U);
		}
	} else if (app && index == 51U) {
		if (card.state == ST_TRAN) {
			card.data_index = 51U;
			card.data_argument = argument;
			reply->sends_data = 1;
			respond(reply, card_status());
		}
	} else if (app && index == 6U) {
		if (card.state == ST_TRAN) {
			respond(reply, card_status());
			card.four_bit = argument == 2U;
		}
	} else if (index == 8U) {
		if (card.state == ST_IDLE)
			respond(reply, argument & 0xfffU);
	} else if (index == 55U) {
		if (card.state < ST_STBY || (argument >> 16) == card.rca) {
			card.app = 1;
			respond(reply, card_status() | 0x20U);
		}
	} else if (index == 2U) {
		if (card.state == ST_READY) {
			card.state = ST_IDENT;
			reply->respond = 1;
			reply->long_response = 1;
			for (word = 0; word < 4U; word++)
				reply->response[word] = card.cid[word];
		}
	} else if (index == 3U) {
		if (card.state == ST_IDENT) {
			card.state = ST_STBY;
			respond(reply, card.rca << 16);
		}
	} else if (index == 9U) {
		if (card.state == ST_STBY && (argument >> 16) == card.rca) {
			reply->respond = 1;
			reply->long_response = 1;
			for (word = 0; word < 4U; word++)
				reply->response[word] = card.csd[word];
		}
	} else if (index == 7U) {
		if (card.state == ST_STBY && (argument >> 16) == card.rca) {
			respond(reply, card_status());
			reply->busy_clocks = 10U;
			card.state = ST_TRAN;
		}
	} else if (index == 16U) {
		if (card.state == ST_TRAN && argument == 512U)
			respond(reply, card_status());
	} else if (index == 6U) {
		if (card.state == ST_TRAN) {
			card.data_index = 6U;
			card.data_argument = argument;
			reply->sends_data = 1;
			respond(reply, card_status());
		}
	} else if (index == 17U || index == 18U || index == 24U || index == 25U) {
		if (card.state == ST_TRAN) {
			respond(reply, card_status());
			card.data_index = index;
			card.data_block = argument;
			reply->sends_data = index == 17U || index == 18U;
			if (index == 18U)
				card.state = ST_DATA;
			if (index == 25U)
				card.state = ST_RCV;
		}
	} else if (index == 12U) {
		if (card.state == ST_DATA || card.state == ST_RCV) {
			respond(reply, card_status());
			reply->busy_clocks = 10U;
			if (card.state == ST_RCV)
				card.programming_left = 1;
			card.state = ST_TRAN;
		}
	} else if (index == 13U) {
		if (card.state >= ST_STBY && (argument >> 16) == card.rca) {
			status = card_status();
			if (now_ns < card.busy_until && card.state == ST_TRAN) {
				status = (ST_PRG << 9) | 0x100U;
			} else if (card.programming_left > 0 && card.state == ST_TRAN) {
				card.programming_left--;
				status = (ST_PRG << 9) | 0x100U;
			}
			respond(reply, status);
		}
	}

	/* A response with a bad CRC, or a busy time that never ends, once. */
	if (reply->respond && card.crc_index == (int)index) {
		card.crc_index = -1;
		reply->crc_error = 1;
	}
	if (reply->respond && card.stuck_index == (int)index) {
		card.stuck_index = -1;
		reply->busy_clocks = 0xffffffffU;
	}
}

/* Gives the data of block n of the current read. */
static void
card_read(
	uint32_t n,
	uint8_t *data,
	uint32_t size)
{
	memset(data, 0, 512U);
	if (card.data_index == 51U) {
		memcpy(data, card.scr, 8U);
	} else if (card.data_index == 6U) {
		data[12] = 0x80U;
		data[13] = 0x03U;
		if ((card.data_argument & 0x80000000U) != 0)
			data[16] = 1U;
	} else if (card.data_block + n < CARD_BLOCKS) {
		memcpy(data, card.memory + (size_t)(card.data_block + n) * 512U, size);
	}
}

/* Takes block n of the current write. */
static void
card_write(
	uint32_t n,
	const uint8_t *data,
	uint32_t size)
{
	if ((card.data_index != 24U && card.data_index != 25U) || card.data_block + n >= CARD_BLOCKS)
		return;
	memcpy(card.memory + (size_t)(card.data_block + n) * 512U, data, size);
	if (card.data_index == 24U)
		card.programming_left = 1;
	if (card.program_ns != 0) {
		card.busy_until = now_ns + card.program_ns;
		card.program_ns = 0;
	}
}

/* ---------------------------------------------------------------- engine */

/* The nanoseconds of one card clock, from a 100 MHz source unless the tree says another. */
static uint32_t source_clock_hz = 100000000U;

static uint64_t
period_ns(
	void)
{
	uint32_t divider;

	divider = sim.divider < least_divider ? least_divider : sim.divider;
	return 2000000000ULL * ((uint64_t)divider + 1ULL) / source_clock_hz;
}

/* The card clocks one FIFO word takes. */
static unsigned
clocks_per_word(
	void)
{
	if (sim.four_bit)
		return 8U;
	return 32U;
}

static int
engine_idle(
	void)
{
	return sim.state == E_IDLE && sim.read == D_IDLE && now_ns >= sim.reset_until;
}

/* Fetches the write's next word when there is one to fetch. */
static void
prefetch(
	void)
{
	if ((sim.state == E_WRITE_WAIT || sim.state == E_WRITE_DATA) && !sim.tx_valid && sim.tx_count > 0) {
		sim.tx_word = sim.tx[sim.tx_head];
		sim.tx_head = (sim.tx_head + 1U) % 128U;
		sim.tx_count--;
		sim.tx_valid = 1;
	}
}

/* Whether a FIFO stops the card clock. */
static int
stalled(
	void)
{
	if (sim.read == D_DATA && sim.rx_count == 128U && sim.read_sub + 1U >= clocks_per_word())
		return 1;
	if ((sim.state == E_WRITE_WAIT || sim.state == E_WRITE_DATA) && !sim.tx_valid && sim.tx_count == 0)
		return 1;
	return 0;
}

static void
enter(
	enum engine_state state)
{
	sim.state = state;
	sim.count = 0;
}

/* The state that follows the response. */
static void
after_response(
	void)
{
	if (sim.data_enable && !sim.data_write) {
		if (sim.read == D_IDLE)
			enter(sim.data_timeout ? E_IDLE : E_TRAIL);
		else
			enter(E_READ_HOLD);
	} else if (sim.data_enable) {
		sim.tx_valid = 0;
		enter(E_WRITE_WAIT);
	} else if (sim.check_busy) {
		sim.busy_left = sim.reply.busy_clocks;
		enter(E_BUSY);
	} else {
		enter(E_TRAIL);
	}
}

/* One card clock of the parallel data read. */
static void
step_read(
	void)
{
	uint32_t word;
	unsigned byte;
	unsigned words;

	words = (sim.latched_size + 3U) / 4U;
	switch (sim.read) {
	case D_WAIT:
		sim.read_count++;
		if (sim.reply.sends_data && !card.no_data && !card.no_data_ever && sim.read_count >= sim.read_delay) {
			card_read(sim.blocks_done, sim.read_block_data, sim.latched_size);
			sim.read = D_DATA;
			sim.read_sub = 0;
			sim.read_word = 0;
		} else if (sim.read_count >= sim.timeout) {
			sim.data_timeout = 1;
			sim.data_done = 1;
			sim.irq_status |= 6U;
			sim.read = D_IDLE;
			if (card.no_data)
				card.no_data = 0;
		}
		break;
	case D_DATA:
		sim.read_sub++;
		if (sim.read_sub < clocks_per_word())
			break;
		sim.read_sub = 0;
		word = 0;
		for (byte = 0; byte < 4U; byte++) {
			if (sim.read_word * 4U + byte < sim.latched_size)
				word |= (uint32_t)sim.read_block_data[sim.read_word * 4U + byte] << (8U * byte);
		}
		sim.rx[(sim.rx_head + sim.rx_count) % 128U] = word;
		sim.rx_count++;
		sim.read_word++;
		if (sim.read_word == words) {
			sim.read = D_CRC;
			sim.read_count = 0;
		}
		break;
	case D_CRC:
		if (++sim.read_count < 17U)
			break;
		if (card.data_crc_block == (int)sim.blocks_done) {
			card.data_crc_block = -1;
			sim.data_crc = 1;
			sim.irq_status |= 4U;
		}
		sim.blocks_done++;
		sim.blocks_left--;
		if (sim.blocks_left == 0) {
			sim.data_done = 1;
			sim.irq_status |= 2U;
			sim.read = D_IDLE;
		} else {
			sim.read = D_WAIT;
			sim.read_count = 0;
			sim.read_delay = 2U;
		}
		break;
	default:
		break;
	}
}

/* A write whose card never gives its CRC status or never ends its busy time. */
static void
write_timed_out(
	void)
{
	sim.data_timeout = 1;
	sim.data_done = 1;
	sim.irq_status |= 6U;
	enter(E_IDLE);
}

/* One card clock of the command and write engine. */
static void
step_engine(
	void)
{
	uint32_t limit;
	unsigned byte;
	unsigned words;
	unsigned offset;

	words = (sim.latched_size + 3U) / 4U;
	switch (sim.state) {
	case E_INIT:
		if (++sim.count == 80U)
			enter(E_IDLE);
		break;
	case E_COMMAND:
		if (++sim.count < 48U)
			break;
		card_command(sim.index, sim.latched_argument, &sim.reply);
		if (sim.data_enable && sim.reply.respond && (uint32_t)card.four_bit != sim.four_bit)
			violation("data at a bus width the card does not use");
		if (sim.data_enable && !sim.data_write) {
			sim.read = D_WAIT;
			sim.read_count = 0;
			sim.read_delay = 2U + card.data_delay_ns / period_ns();
			card.data_delay_ns = 0;
		}
		if (sim.response_type == 0) {
			sim.command_done = 1;
			sim.irq_status |= 1U;
			after_response();
		} else {
			enter(E_WAIT_RESPONSE);
		}
		break;
	case E_WAIT_RESPONSE:
		sim.count++;
		limit = sim.timeout < 256U ? sim.timeout : 256U;
		if (sim.reply.respond && sim.count >= 4U) {
			enter(E_RESPONSE);
		} else if (sim.count >= limit) {
			sim.command_timeout = 1;
			sim.command_done = 1;
			sim.irq_status |= 5U;
			sim.read = D_IDLE;
			enter(E_IDLE);
		}
		break;
	case E_RESPONSE:
		if (++sim.count < (sim.response_type == 2U ? 136U : 48U))
			break;
		if (sim.response_type == 2U) {
			for (byte = 0; byte < 4U; byte++)
				sim.response[byte] = sim.reply.response[byte];
		} else {
			sim.response[0] = sim.reply.response[0];
		}
		if (sim.reply.crc_error && sim.check_crc) {
			sim.command_crc = 1;
			sim.irq_status |= 4U;
		}
		sim.command_done = 1;
		sim.irq_status |= 1U;
		after_response();
		break;
	case E_BUSY:
		if (sim.busy_left > 0) {
			sim.busy_left--;
			if (++sim.count >= sim.timeout) {
				sim.data_timeout = 1;
				sim.irq_status |= 4U;
				enter(E_IDLE);
			}
		} else {
			enter(E_TRAIL);
		}
		break;
	case E_TRAIL:
		if (++sim.count == 8U)
			enter(E_IDLE);
		break;
	case E_READ_HOLD:
		if (sim.read == D_IDLE)
			enter(sim.data_timeout ? E_IDLE : E_TRAIL);
		break;
	case E_WRITE_WAIT:
		if (sim.tx_valid && ++sim.count >= 2U) {
			enter(E_WRITE_DATA);
			sim.tx_sub = 0;
			sim.tx_index = 0;
		}
		break;
	case E_WRITE_DATA:
		if (!sim.tx_valid)
			break;
		if (++sim.tx_sub < clocks_per_word())
			break;
		sim.tx_sub = 0;
		offset = sim.tx_index * 4U;
		for (byte = 0; byte < 4U && offset + byte < 512U; byte++)
			sim.tx_block[offset + byte] = (uint8_t)(sim.tx_word >> (8U * byte));
		sim.tx_index++;
		if (sim.tx_index == words)
			enter(E_WRITE_CRC);
		else
			sim.tx_valid = 0;
		break;
	case E_WRITE_CRC:
		if (++sim.count == 17U)
			enter(E_WRITE_STATUS);
		break;
	case E_WRITE_STATUS:
		sim.count++;
		if (card.no_token_block == (int)sim.blocks_done) {
			if (sim.count >= sim.timeout) {
				card.no_token_block = -1;
				write_timed_out();
			}
			break;
		}
		if (sim.count < 7U)
			break;
		if (card.nak_block == (int)sim.blocks_done) {
			card.nak_block = -1;
			sim.write_nak = 1;
			sim.irq_status |= 4U;
		} else if (sim.reply.respond) {
			card_write(sim.blocks_done, sim.tx_block, sim.latched_size);
		}
		sim.busy_left = card.write_busy;
		if (card.stuck_block == (int)sim.blocks_done) {
			card.stuck_block = -1;
			sim.busy_left = 0xffffffffU;
		}
		enter(E_WRITE_BUSY);
		break;
	case E_WRITE_BUSY:
		if (sim.busy_left > 0) {
			sim.busy_left--;
			if (++sim.count >= sim.timeout)
				write_timed_out();
			break;
		}
		if (sim.write_nak || sim.blocks_left <= 1U) {
			sim.data_done = 1;
			sim.irq_status |= 2U;
			enter(E_TRAIL);
		} else {
			sim.blocks_left--;
			sim.blocks_done++;
			sim.tx_valid = 0;
			enter(E_WRITE_WAIT);
		}
		break;
	default:
		break;
	}
}

/* Runs the engine's card clocks up to the model's clock. */
static void
advance(
	void)
{
	while (sim.clock_enable && (sim.state != E_IDLE || sim.read != D_IDLE)) {
		prefetch();
		if (stalled())
			break;
		if (sim.next_tick > now_ns)
			return;
		if (sim.read != D_IDLE)
			step_read();
		step_engine();
		sim.next_tick += period_ns();
	}

	/* A clock that stopped starts again one period after it is let go. */
	sim.next_tick = now_ns + period_ns();
}

static void
record(
	char kind,
	uint32_t value)
{
	if (event_count < sizeof(events) / sizeof(events[0])) {
		events[event_count].kind = kind;
		events[event_count].value = value;
		events[event_count].timeout = sim.timeout;
		event_count++;
	}
}

static void
clear_fifos_and_flags(
	void)
{
	sim.tx_head = 0;
	sim.tx_count = 0;
	sim.rx_head = 0;
	sim.rx_count = 0;
	sim.command_done = 0;
	sim.data_done = 0;
	sim.command_timeout = 0;
	sim.command_crc = 0;
	sim.data_timeout = 0;
	sim.data_crc = 0;
	sim.write_nak = 0;
	sim.dropped = 0;
}

static void
write_control_register(
	uint32_t value)
{
	uint32_t width;
	int running;

	record('C', value);
	width = (value >> 1) & 1U;
	if ((value & 0x04U) != 0) {
		/* A soft reset may cut a command short only once its 100 ms are over. */
		if ((sim.state == E_COMMAND || sim.state == E_WAIT_RESPONSE || sim.state == E_RESPONSE) &&
		    !sim.command_done && now_ns - sim.started_ns < 100000000ULL)
			violation("soft reset before the command is done");
		running = sim.state != E_IDLE || sim.read != D_IDLE;
		soft_resets++;
		enter(E_IDLE);
		sim.read = D_IDLE;
		sim.tx_valid = 0;
		sim.irq_status = 0;
		clear_fifos_and_flags();
		if (running)
			sim.reset_until = now_ns + ((uint64_t)sim.divider + 1U) * 10U;
	} else if (width != sim.four_bit && !engine_idle()) {
		violation("bus width changed while busy");
	}
	if ((value & 1U) != 0 && !sim.clock_enable)
		sim.clock_on_ns = now_ns;
	sim.clock_enable = value & 1U;
	sim.four_bit = width;
	if ((value & 0x08U) != 0) {
		sim.tx_head = 0;
		sim.tx_count = 0;
	}
	if ((value & 0x10U) != 0) {
		sim.rx_head = 0;
		sim.rx_count = 0;
	}
	if ((value & 0x20U) != 0) {
		if (now_ns - sim.clock_on_ns < 1000000ULL)
			violation("initialization clocks before 1 ms of card clock");
		if (!engine_idle()) {
			violation("initialization clocks while busy");
		} else {
			init_writes++;
			enter(E_INIT);
			sim.next_tick = now_ns + period_ns();
		}
	}
}

static void
write_command_register(
	uint32_t value)
{
	uint32_t type;

	record('M', value);
	type = (value >> 6) & 3U;
	if (type == 3U)
		violation("response type 3");
	if ((value & 0x8000U) == 0)
		return;

	/* A start that is lost leaves no trace. */
	if (drop_starts > 0 && engine_idle()) {
		drop_starts--;
		return;
	}
	if (!engine_idle()) {
		violation("start while busy");
		sim.dropped = 1;
		return;
	}
	if (sim.divider_written_ns != 0 && now_ns - sim.divider_written_ns < 10000ULL)
		violation("a command before the divider settled");
	if ((value & 0x0400U) != 0 && (sim.tx_count != 0 || sim.rx_count != 0))
		violation("data start with words in a FIFO");

	sim.index = value & 0x3fU;
	sim.latched_argument = sim.argument;
	sim.response_type = type;
	sim.check_crc = (value & 0x0100U) != 0;
	sim.check_busy = (value & 0x0200U) != 0;
	sim.data_enable = (value & 0x0400U) != 0;
	sim.data_write = (value & 0x0800U) != 0;
	sim.latched_size = sim.block_size == 0 ? 512U : sim.block_size;
	sim.blocks_left = sim.block_count == 0 ? 1U : sim.block_count;
	sim.blocks_done = 0;
	sim.words_pushed = 0;
	sim.command_done = 0;
	sim.data_done = 0;
	sim.command_timeout = 0;
	sim.command_crc = 0;
	sim.data_timeout = 0;
	sim.data_crc = 0;
	sim.write_nak = 0;
	sim.dropped = 0;
	sim.started_ns = now_ns;
	enter(E_COMMAND);
	sim.next_tick = now_ns + period_ns();
}

static uint32_t
status_register(
	void)
{
	uint32_t value;
	int command_busy;
	int data_busy;

	command_busy = now_ns < sim.reset_until ||
		       (sim.state >= E_COMMAND && sim.state <= E_TRAIL);
	data_busy = sim.read != D_IDLE || sim.state >= E_WRITE_WAIT;
	value = 0;
	if (command_busy)
		value |= 1U << 0;
	if (data_busy)
		value |= 1U << 1;
	if (sim.state == E_BUSY || sim.state == E_WRITE_BUSY)
		value |= 1U << 2;
	value |= (uint32_t)sim.command_done << 3;
	value |= (uint32_t)sim.data_done << 4;
	value |= (uint32_t)sim.command_timeout << 5;
	value |= (uint32_t)sim.command_crc << 6;
	value |= (uint32_t)sim.data_timeout << 7;
	value |= (uint32_t)sim.data_crc << 8;
	value |= (uint32_t)sim.write_nak << 9;
	if (sim.tx_count == 0)
		value |= 1U << 10;
	if (sim.tx_count == 128U)
		value |= 1U << 11;
	if (sim.rx_count == 0)
		value |= 1U << 12;
	if (sim.rx_count == 128U)
		value |= 1U << 13;
	if (sim.state == E_INIT)
		value |= 1U << 14;
	value |= (uint32_t)sim.dropped << 15;
	value |= (uint32_t)sim.tx_count << 16;
	value |= (uint32_t)sim.rx_count << 24;
	return value;
}

/* The offset of an access, which must be one of the registers. */
static uint32_t
register_offset(
	const volatile void *address)
{
	uintptr_t offset;

	offset = (uintptr_t)address - (uintptr_t)window;
	if (offset > 0x38U || (offset & 3U) != 0) {
		violation("access outside the registers");
		return 0xfffU;
	}
	return (uint32_t)offset;
}

uint32_t
kern_mmio_read32(
	const volatile void *address)
{
	uint32_t offset;
	uint32_t value;

	now_ns += read_cost_ns;
	advance();
	offset = register_offset(address);
	switch (offset) {
	case 0x00:
		return sim.clock_enable | (sim.four_bit << 1);
	case 0x04:
		return sim.divider < least_divider ? least_divider : sim.divider;
	case 0x0c:
		return sim.argument;
	case 0x18:
		status_reads++;
		status_looked = 1;
		if (absent_status)
			return 0xffffffffU;
		if (stuck_status != 0)
			return stuck_status;
		return status_register();
	case 0x1c:
		return sim.irq_status;
	case 0x20:
		return sim.irq_enable;
	case 0x24:
		return sim.response[0];
	case 0x28:
	case 0x2c:
	case 0x30:
		if (sim.response_type != 2U)
			violation("RESP1-3 read for a short response");
		return sim.response[(offset - 0x24U) / 4U];
	case 0x34:
		data_reads++;
		if (sim.rx_count == 0) {
			violation("read of an empty RX FIFO");
			return 0;
		}
		value = sim.rx[sim.rx_head];
		sim.rx_head = (sim.rx_head + 1U) % 128U;
		sim.rx_count--;
		return value;
	case 0x38:
		return sim.timeout;
	default:
		return 0;
	}
}

void
kern_mmio_write32(
	volatile void *address,
	uint32_t value)
{
	uint32_t offset;

	now_ns += 300U;
	advance();
	offset = register_offset(address);
	switch (offset) {
	case 0x00:
		write_control_register(value);
		break;
	case 0x04:
		record('D', value);
		if (!engine_idle())
			violation("divider changed while busy");
		sim.divider = value & 0xffffU;
		sim.divider_written_ns = now_ns;
		break;
	case 0x08:
		write_command_register(value);
		break;
	case 0x0c:
		sim.argument = value;
		break;
	case 0x10:
		sim.block_size = value & 0xfffU;
		break;
	case 0x14:
		sim.block_count = value & 0xffffU;
		break;
	case 0x1c:
		sim.irq_status &= ~value;
		break;
	case 0x20:
		if (value != 0)
			violation("an interrupt enabled");
		sim.irq_enable = value;
		break;
	case 0x34:
		if (sim.tx_count == 128U) {
			violation("write to a full TX FIFO");
			break;
		}
		if (!sim.data_enable || !sim.data_write) {
			violation("data written without a write command");
		} else {
			if (!sim.command_done)
				violation("data written before the response");
			if (sim.words_pushed % ((sim.latched_size + 3U) / 4U) == 0 && sim.tx_count != 0)
				violation("a block written before the FIFO emptied");
			sim.words_pushed++;
		}
		sim.tx[(sim.tx_head + sim.tx_count) % 128U] = value;
		sim.tx_count++;
		break;
	case 0x38:
		sim.timeout = value;
		break;
	default:
		violation("write of a read-only register");
		break;
	}
}

uint8_t
kern_mmio_read8(
	const volatile void *address)
{
	(void)address;
	violation("8-bit access");
	return 0;
}

uint16_t
kern_mmio_read16(
	const volatile void *address)
{
	(void)address;
	violation("16-bit access");
	return 0;
}

uint64_t
kern_mmio_read64(
	const volatile void *address)
{
	(void)address;
	violation("64-bit access");
	return 0;
}

void
kern_mmio_write8(
	volatile void *address,
	uint8_t value)
{
	(void)address;
	(void)value;
	violation("8-bit access");
}

void
kern_mmio_write16(
	volatile void *address,
	uint16_t value)
{
	(void)address;
	(void)value;
	violation("16-bit access");
}

void
kern_mmio_write64(
	volatile void *address,
	uint64_t value)
{
	(void)address;
	(void)value;
	violation("64-bit access");
}

/* ---------------------------------------------------------------- kernel */

bool
kern_rtc_read_counter(
	uint64_t *counter,
	uint64_t *frequency_hz)
{
	counter_reads++;
	if (status_looked && stolen_ns != 0)
		now_ns += stolen_ns;
	if (status_looked && stall_gap_phase == 1 && sim.read != D_IDLE && data_reads == 0 && sim.rx_count == 0) {
		counter_offset_ns += 1900000000ULL;
		stall_gap_phase = 2;
	} else if (status_looked && stall_gap_phase == 2 && data_reads > 0U && data_reads < 64U && sim.rx_count == 0) {
		counter_offset_ns += 200000000ULL;
		stall_gap_phase = 3;
	}
	status_looked = 0;
	*counter = now_ns + counter_offset_ns;
	*frequency_hz = 1000000000ULL;
	return true;
}

void
kern_usleep_range(
	unsigned min_us,
	unsigned max_us)
{
	(void)min_us;
	if (preempt_depth != 0)
		violation("sleep with preemption off");
	sleeps++;
	now_ns += (uint64_t)max_us * 1000U;
}

void
kern_preempt_disable(
	void)
{
	if (preempt_depth == 0)
		held_since_ns = now_ns;
	preempt_depth++;
}

void
kern_preempt_enable(
	void)
{
	preempt_depth--;
	if (preempt_depth < 0)
		violation("preemption enabled more than disabled");
	if (preempt_depth == 0) {
		preempt_releases++;
		if (now_ns - held_since_ns > held_longest_ns)
			held_longest_ns = now_ns - held_since_ns;
	}
}

int
kern_device_map(
	uint64_t address,
	size_t size,
	unsigned attributes,
	void **mapped)
{
	if (address != NODE_ADDRESS || size != NODE_SIZE || attributes != KERN_DEVICE_UNCACHED)
		violation("a mapping the node does not describe");
	maps++;
	*mapped = window;
	return 0;
}

int
kern_device_unmap(
	void *mapped,
	size_t size)
{
	if (mapped != (void *)window || size != NODE_SIZE)
		violation("an unmapping of what was not mapped");
	unmaps++;
	return 0;
}

int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	(void)rank;
	(void)name;
	mutex->locked = 0;
	return 0;
}

void
mutex_lock(
	struct mutex *mutex)
{
	if (mutex->locked != 0)
		violation("the mutex taken twice");
	mutex->locked = 1;
	locks_held++;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	if (mutex->locked == 0)
		violation("a free mutex released");
	mutex->locked = 0;
	locks_held--;
}

struct disk *
disk_alloc(
	void)
{
	disks_allocated++;
	held_disk = calloc(1, sizeof(struct disk));
	return held_disk;
}

int
disk_create(
	struct disk *disk)
{
	(void)disk;
	disks_published++;
	return 0;
}

int
disk_destroy(
	struct disk *disk)
{
	disks_destroyed++;
	free(disk);
	held_disk = NULL;
	return 0;
}

void
disk_set_stats_kind(
	struct disk *disk,
	uint32_t kind)
{
	(void)disk;
	(void)kind;
}

void
disk_media_gone(
	struct disk *disk)
{
	(void)disk;
}

void
disk_persistence_forget(
	struct disk *disk)
{
	(void)disk;
}

void
bio_complete(
	struct bio *bio,
	int error,
	size_t transferred)
{
	(void)bio;
	completed_error = error;
	completed_bytes = transferred;
}

int
mmc_slot_register(
	const struct mmc_slot_config *config,
	struct disk *disk)
{
	if (disk == NULL)
		violation("a slot registered without a disk");
	slot_config = *config;
	slot_registers++;
	return 0;
}

void
kern_logf(
	const char *format,
	...)
{
	char line[512];
	va_list arguments;

	log_lines++;
	va_start(arguments, format);
	vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	printf("  log: %s", line);
	if (strstr(line, "data error (status") != NULL)
		stops_at_data_log = card.received[12];
	if (strstr(line, " failed (") != NULL)
		stops_at_run_log = card.received[12];
	if (strlen(log_text) + strlen(line) < sizeof(log_text))
		strcat(log_text, line);
}

/* ----------------------------------------------------------- device tree */

static void
put_be32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}

static void
token(
	uint32_t value)
{
	put_be32(structure + structure_length, value);
	structure_length += 4U;
}

static void
bytes_padded(
	const void *data,
	uint32_t length)
{
	memcpy(structure + structure_length, data, length);
	structure_length += length;
	while ((structure_length & 3U) != 0)
		structure[structure_length++] = 0;
}

static void
begin_node(
	const char *name)
{
	token(1U);
	bytes_padded(name, (uint32_t)strlen(name) + 1U);
}

static void
end_node(
	void)
{
	token(2U);
}

static void
property(
	const char *name,
	const void *data,
	uint32_t length)
{
	uint32_t offset;

	offset = strings_length;
	strcpy(strings + strings_length, name);
	strings_length += (uint32_t)strlen(name) + 1U;
	token(3U);
	token(length);
	token(offset);
	bytes_padded(data, length);
}

static void
cells(
	const char *name,
	const uint32_t *values,
	unsigned count)
{
	uint8_t data[32];
	unsigned index;

	for (index = 0; index < count; index++)
		put_be32(data + index * 4U, values[index]);
	property(name, data, count * 4U);
}

static void
cell(
	const char *name,
	uint32_t value)
{
	cells(name, &value, 1U);
}

/* The tree of a board with the controller as the options say. */
static void
build_tree(
	const struct tree_options *options)
{
	uint32_t reg[4];
	uint32_t total;
	uint32_t structure_offset;
	uint32_t strings_offset;
	int error;

	structure_length = 0;
	strings_length = 0;
	begin_node("");
	cell("#address-cells", 2U);
	cell("#size-cells", 2U);
	begin_node("clock");
	cell("phandle", 1U);
	if (options->source_hz != 0)
		cell("clock-frequency", options->source_hz);
	end_node();
	begin_node("soc");
	cell("#address-cells", 2U);
	cell("#size-cells", 2U);
	property("ranges", "", 0);
	if (options->node) {
		begin_node("mmc@10020000");
		property("compatible", "lumiere,mp1-sdio", 17U);
		if (options->reg) {
			reg[0] = 0;
			reg[1] = (uint32_t)NODE_ADDRESS;
			reg[2] = 0;
			reg[3] = options->reg_size;
			cells("reg", reg, 4U);
		}
		cell("clocks", 1U);
		if (options->bus_width != 0)
			cell("bus-width", options->bus_width);
		if (options->max_zero) {
			cell("max-frequency", 0);
		} else if (options->max_two_cells) {
			reg[0] = 0;
			reg[1] = options->max_frequency;
			cells("max-frequency", reg, 2U);
		} else if (options->max_frequency != 0) {
			cell("max-frequency", options->max_frequency);
		}
		if (options->high_speed)
			property("cap-sd-highspeed", "", 0);
		if (options->disabled)
			property("status", "disabled", 9U);
		else
			property("status", "okay", 5U);
		end_node();
	}
	end_node();
	end_node();
	token(9U);

	structure_offset = 40U + 16U;
	strings_offset = structure_offset + structure_length;
	total = strings_offset + strings_length;
	memset(blob, 0, sizeof(blob));
	put_be32(blob + 0, 0xd00dfeedU);
	put_be32(blob + 4, total);
	put_be32(blob + 8, structure_offset);
	put_be32(blob + 12, strings_offset);
	put_be32(blob + 16, 40U);
	put_be32(blob + 20, 17U);
	put_be32(blob + 24, 16U);
	put_be32(blob + 32, strings_length);
	put_be32(blob + 36, structure_length);
	memcpy(blob + structure_offset, structure, structure_length);
	memcpy(blob + strings_offset, strings, strings_length);
	error = drv_fdt_open(&tree, blob, total);
	if (error != 0) {
		printf("FAIL: the test's tree is bad (%d)\n", error);
		exit(1);
	}
}

/* The options of the board's tree: four lines, 17 MHz, a 100 MHz clock. */
static struct tree_options
board_tree(
	void)
{
	struct tree_options options;

	memset(&options, 0, sizeof(options));
	options.node = 1;
	options.reg = 1;
	options.reg_size = NODE_SIZE;
	options.bus_width = 4U;
	options.max_frequency = 17000000U;
	options.source_hz = 100000000U;
	return options;
}

/* Builds the tree and attaches the driver. */
static int
attach_tree(
	const struct tree_options *options,
	struct disk **disk)
{
	build_tree(options);
	if (options->source_hz != 0)
		source_clock_hz = options->source_hz;
	return drv_mp1_mmc_attach(&tree, disk);
}

/* A card in the slot of the board's tree, attached. */
static struct disk *
attach_board(
	void)
{
	struct tree_options options;
	struct disk *disk;
	int error;

	insert_card();
	options = board_tree();
	disk = NULL;
	error = attach_tree(&options, &disk);
	if (error != 0 || disk == NULL) {
		printf("FAIL: the attach failed (%d)\n", error);
		exit(1);
	}
	return disk;
}

/* --------------------------------------------------------------- helpers */

/* Sends one command through the driver's operations, without the card layer. */
static int
send(
	struct drv_sd_command *command,
	uint32_t index,
	uint32_t argument,
	enum drv_sd_response kind,
	void *data,
	uint32_t size,
	uint32_t count,
	int write)
{
	memset(command, 0, sizeof(*command));
	command->index = index;
	command->argument = argument;
	command->response_kind = kind;
	command->data = data;
	command->block_size = size;
	command->block_count = count;
	command->write = write;
	return mp1_mmc_ops.send_command(&mp1_mmc_state, command);
}

/* Sends a command without data. */
static int
plain(
	struct drv_sd_command *command,
	uint32_t index,
	uint32_t argument,
	enum drv_sd_response kind)
{
	return send(command, index, argument, kind, NULL, 0, 0, 0);
}

/* Whether the card answers CMD13 in the transfer state. */
static int
card_answers(
	void)
{
	struct drv_sd_command command;
	int error;

	error = plain(&command, 13U, card.rca << 16, DRV_SD_RESPONSE_SHORT);
	return error == 0;
}

/* Whether the engine is stopped and empty. */
static int
engine_empty(
	void)
{
	now_ns += 100000U;
	advance();
	return sim.state == E_IDLE && sim.read == D_IDLE && sim.tx_count == 0 && sim.rx_count == 0;
}

static int
submit(
	struct disk *disk,
	enum bio_op op,
	uint64_t block,
	uint32_t count,
	void *data)
{
	struct bio bio;

	memset(&bio, 0, sizeof(bio));
	bio.b_op = op;
	bio.b_disk = disk;
	bio.b_block = block;
	bio.b_mapped_block = block;
	bio.b_block_count = count;
	bio.b_data = data;
	completed_error = -1;
	completed_bytes = 0;
	(void)disk->d_ops->submit(disk, &bio);
	if (completed_error == 0 && completed_bytes != (size_t)count * 512U) {
		printf("FAIL: a completed request moved %lu bytes\n", (unsigned long)completed_bytes);
		failures++;
	}
	return completed_error;
}

static uint8_t buffer[130U * 512U];

/* A read that must give the card's blocks, into buffer + shift. */
static int
read_matches(
	struct disk *disk,
	uint32_t block,
	uint32_t count,
	unsigned shift)
{
	int error;

	memset(buffer, 0xcc, sizeof(buffer));
	error = submit(disk, BIO_READ, block, count, buffer + shift);
	if (error != 0)
		return 0;
	return memcmp(buffer + shift, card.memory + (size_t)block * 512U, (size_t)count * 512U) == 0;
}

/* A write whose blocks must reach the card, from buffer + shift. */
static int
write_reaches(
	struct disk *disk,
	uint32_t block,
	uint32_t count,
	unsigned shift,
	uint8_t seed)
{
	size_t index;
	int error;

	for (index = 0; index < (size_t)count * 512U; index++)
		buffer[shift + index] = (uint8_t)(seed + index * 13U + index / 512U);
	error = submit(disk, BIO_WRITE, block, count, buffer + shift);
	if (error != 0)
		return 0;
	return memcmp(buffer + shift, card.memory + (size_t)block * 512U, (size_t)count * 512U) == 0;
}

/* --------------------------------------------------------------- scenarios */

static void
scenario_divider(
	void)
{
	static const struct {
		uint64_t source;
		uint64_t hz;
		uint32_t divider;
	} table[] = {
		{ 100000000ULL, 400000ULL, 124U },
		{ 100000000ULL, 17000000ULL, 2U },
		{ 100000000ULL, 25000000ULL, 1U },
		{ 100000000ULL, 50000000ULL, 0U },
		{ 100000000ULL, 12500000ULL, 3U },
		{ 100000000ULL, 200000000ULL, 0U },
		{ 100000000ULL, 1ULL, 65535U },
		{ 75000000ULL, 17000000ULL, 2U },
		{ 125000000ULL, 17000000ULL, 3U },
		{ 150000000ULL, 17000000ULL, 4U },
		{ 200000000ULL, 17000000ULL, 5U },
	};
	static const uint64_t sources[] = { 75000000ULL, 100000000ULL, 125000000ULL, 150000000ULL, 200000000ULL, 333333333ULL };
	uint32_t divider;
	uint64_t hz;
	unsigned index;
	int over;

	for (index = 0; index < sizeof(table) / sizeof(table[0]); index++) {
		divider = clock_divider(table[index].source, table[index].hz);
		printf("  source %llu target %llu divider %u\n",
		       (unsigned long long)table[index].source,
		       (unsigned long long)table[index].hz,
		       divider);
		check(divider == table[index].divider, "the divider of the controller's formula");
	}

	/* The actual rate source / (2 * (divider + 1)) never goes above the one asked for. */
	over = 0;
	for (index = 0; index < sizeof(sources) / sizeof(sources[0]); index++) {
		for (hz = 400000ULL; hz <= 50000000ULL; hz += 100000ULL) {
			divider = clock_divider(sources[index], hz);
			if (sources[index] > hz * 2ULL * ((uint64_t)divider + 1ULL))
				over++;
		}
	}
	check(over == 0, "no rate goes above the one asked for");
}

/* The writes of CTRL, CLKDIV and CMD an attach makes, with CMD's TIMEOUT. */
static void
scenario_attach(
	void)
{
	static const struct event expected[] = {
		{ 'C', 0x04U, 0 }, { 'D', 124U, 0 }, { 'C', 0x01U, 0 }, { 'C', 0x21U, 0 },
		{ 'M', 0x8000U, 1024U }, { 'M', 0x8148U, 1024U },
		{ 'M', 0x8177U, 1024U }, { 'M', 0x8069U, 1024U },
		{ 'M', 0x8177U, 1024U }, { 'M', 0x8069U, 1024U },
		{ 'M', 0x8177U, 1024U }, { 'M', 0x8069U, 1024U },
		{ 'M', 0x8182U, 1024U }, { 'M', 0x8143U, 1024U }, { 'M', 0x8189U, 1024U },
		{ 'M', 0x8347U, 400000U }, { 'M', 0x8150U, 1024U },
		{ 'D', 2U, 0 },
		{ 'M', 0x8177U, 1024U }, { 'C', 0x19U, 0 }, { 'M', 0x8573U, 16666666U },
		{ 'M', 0x8177U, 1024U }, { 'M', 0x8146U, 1024U },
		{ 'C', 0x03U, 0 },
	};
	struct drv_sd_card_info info;
	struct disk *disk;
	unsigned index;
	unsigned count;
	int same;
	int error;

	disk = attach_board();
	count = sizeof(expected) / sizeof(expected[0]);
	same = event_count == count;
	for (index = 0; index < event_count && index < count; index++) {
		if (events[index].kind != expected[index].kind || events[index].value != expected[index].value ||
		    (expected[index].kind == 'M' && events[index].timeout != expected[index].timeout)) {
			printf("  write %u: %c %x timeout %u, expected %c %x timeout %u\n",
			       index,
			       events[index].kind,
			       events[index].value,
			       events[index].timeout,
			       expected[index].kind,
			       expected[index].value,
			       expected[index].timeout);
			same = 0;
		}
	}
	printf("  %u register writes\n", event_count);
	check(same, "the CTRL, CLKDIV, CMD and TIMEOUT values of the register table");
	check(disk->d_block_count == 4096U, "the disk has the card's 4096 blocks");
	error = drv_sd_card_info(0, &info);
	check(error == 0 && memcmp(info.cid, card.cid, sizeof(info.cid)) == 0, "the CID arrives word for word");
	check(error == 0 && memcmp(info.csd, card.csd, sizeof(info.csd)) == 0, "the CSD arrives word for word");
	check(error == 0 && info.rca == 0xb368U, "the address is the card's");
	check(sim.divider == 2U && sim.four_bit == 1U, "the card runs at divider 2 on four lines");
	check(slot_registers == 1U && slot_config.unit == 0 && slot_config.check == drv_sd_card_check &&
	      slot_config.attach == drv_sd_card_reattach && slot_config.card_present == NULL,
	      "the slot is watched through the card layer");
	check(maps == 1U && unmaps == 0, "the registers stay mapped");

	/* A second attach is refused. */
	error = drv_mp1_mmc_attach(&tree, &disk);
	check(error == EALREADY, "a second attach is EALREADY");
}

static void
failing_attach(
	const struct tree_options *options,
	int expected,
	const char *what)
{
	struct disk *disk;
	int error;

	disk = NULL;
	error = attach_tree(options, &disk);
	printf("  attach: %d, %u log lines\n", error, log_lines);
	check(error == expected, what);
	check(disk == NULL && log_lines <= 1U, "no disk and at most one line");
	check(maps == unmaps, "every mapping is undone");
	check(disks_published == 0 && slot_registers == 0, "nothing is published or watched");
}

static void
scenario_no_node(
	void)
{
	struct tree_options options;

	insert_card();
	options = board_tree();
	options.node = 0;
	failing_attach(&options, ENOENT, "a tree without the node is ENOENT");
}

static void
scenario_disabled(
	void)
{
	struct tree_options options;

	insert_card();
	options = board_tree();
	options.disabled = 1;
	failing_attach(&options, ENOENT, "a disabled node is ENOENT");
}

static void
scenario_no_reg(
	void)
{
	struct tree_options options;

	insert_card();
	options = board_tree();
	options.reg = 0;
	failing_attach(&options, ENXIO, "a node without reg is ENXIO");
}

static void
scenario_small_reg(
	void)
{
	struct tree_options options;

	insert_card();
	options = board_tree();
	options.reg_size = 0x38U;
	failing_attach(&options, ENXIO, "a reg that does not cover TIMEOUT is ENXIO");
}

static void
scenario_no_card(
	void)
{
	struct tree_options options;

	insert_card();
	card.present = 0;
	options = board_tree();
	failing_attach(&options, ENODEV, "an empty slot is ENODEV");
}

static void
scenario_absent(
	void)
{
	struct tree_options options;

	insert_card();
	absent_status = 1;
	options = board_tree();
	failing_attach(&options, ENODEV, "a status of all ones is ENODEV");
}

static void
scenario_one_line(
	void)
{
	struct tree_options options;
	struct disk *disk;
	unsigned index;
	int wide;
	int error;

	insert_card();
	options = board_tree();
	options.bus_width = 0;
	disk = NULL;
	error = attach_tree(&options, &disk);
	wide = 0;
	for (index = 0; index < event_count; index++) {
		if (events[index].kind == 'C' && (events[index].value & 0x02U) != 0)
			wide = 1;
	}
	check(error == 0 && !wide && card.received[6] == 0, "without bus-width the card stays on one line");
	check(error == 0 && read_matches(disk, 3U, 4U, 0), "a read on one line");
}

static void
scenario_clock_source(
	void)
{
	struct tree_options options;
	struct disk *disk;
	uint32_t first;
	uint32_t last;
	unsigned index;
	unsigned count;
	int error;

	insert_card();
	options = board_tree();
	options.source_hz = 125000000U;
	disk = NULL;
	error = attach_tree(&options, &disk);
	first = 0;
	last = 0;
	count = 0;
	for (index = 0; index < event_count; index++) {
		if (events[index].kind != 'D')
			continue;
		if (count == 0)
			first = events[index].value;
		last = events[index].value;
		count++;
	}

	/* 125 MHz / 800 kHz = 156.25, so 156; 125 / 34 = 3.7, so 3. */
	printf("  dividers %u then %u\n", first, last);
	check(error == 0 && first == 156U && last == 3U, "the dividers follow the tree's clock");
}

static void
scenario_no_clock_rate(
	void)
{
	struct tree_options options;
	struct disk *disk;
	int error;

	insert_card();
	options = board_tree();
	options.source_hz = 0;
	disk = NULL;
	error = attach_tree(&options, &disk);
	check(error == 0 && sim.divider == 2U, "without a clock rate the source is 100 MHz");
}

static void
scenario_fifty(
	void)
{
	struct tree_options options;
	struct disk *disk;
	int error;

	insert_card();
	options = board_tree();
	options.max_frequency = 50000000U;
	options.high_speed = 1;
	disk = NULL;
	error = attach_tree(&options, &disk);
	check(error == 0 && sim.divider == 0 && card.received[6] == 3U, "with cap-sd-highspeed: CMD6 twice and divider 0");

	held_longest_ns = 0;
	status_reads = 0;
	data_reads = 0;
	check(error == 0 && read_matches(disk, 100U, 32U, 0), "a 32-block read at 50 MHz");
	printf("  held %llu ns, %u status reads for %u words\n",
	       (unsigned long long)held_longest_ns,
	       status_reads,
	       data_reads);
	check(held_longest_ns <= 4100000ULL, "preemption off no longer than 4.1 ms");
	check(data_reads == 4096U && status_reads < data_reads / 8U, "one status read for many words");
}

static void
scenario_fifty_without_cap(
	void)
{
	struct tree_options options;
	struct disk *disk;
	int error;

	insert_card();
	options = board_tree();
	options.max_frequency = 50000000U;
	disk = NULL;
	error = attach_tree(&options, &disk);
	/* The one CMD6 is ACMD6; the switch's CMD6 is never sent. */
	check(error == 0 && sim.divider == 1U && card.received[6] == 1U, "without the flag: 25 MHz and no switch");

	held_longest_ns = 0;
	status_reads = 0;
	data_reads = 0;
	check(error == 0 && read_matches(disk, 100U, 32U, 0), "a 32-block read at 25 MHz");
	printf("  held %llu ns, %u status reads for %u words\n",
	       (unsigned long long)held_longest_ns,
	       status_reads,
	       data_reads);
	check(held_longest_ns <= 4100000ULL, "preemption off no longer than 4.1 ms");
	check(data_reads == 4096U && status_reads < data_reads / 4U, "one status read for many words");
}

static void
scenario_no_response(
	void)
{
	struct drv_sd_command command;
	uint64_t before;
	uint64_t taken;
	int error;

	(void)attach_board();
	error = mp1_mmc_ops.reset(&mp1_mmc_state);
	check(error == 0 && sim.divider == 124U, "reset goes to 400 kHz");
	error = plain(&command, 0, 0, DRV_SD_RESPONSE_NONE);
	check(error == 0, "CMD0");

	card.mute_index = 8;
	before = now_ns;
	error = plain(&command, 8U, 0x123U, DRV_SD_RESPONSE_SHORT);
	taken = now_ns - before;
	printf("  no response after %llu ns\n", (unsigned long long)taken);
	check(error == ETIMEDOUT && command.fault == DRV_SD_FAULT_NO_RESPONSE, "a silent card is NO_RESPONSE");
	check(taken <= 10000000ULL, "within 10 ms");

	error = plain(&command, 8U, 0x123U, DRV_SD_RESPONSE_SHORT);
	check(error == 0 && command.response[0] == 0x123U, "the next command passes at once");
}

static void
scenario_lost_start(
	void)
{
	static uint8_t data[512];
	struct drv_sd_command command;
	unsigned received;
	int error;

	(void)attach_board();
	check(card_answers(), "CMD13");

	received = card.received[13];
	drop_starts = 1;
	error = plain(&command, 13U, card.rca << 16, DRV_SD_RESPONSE_SHORT);
	check(error == EIO && command.fault == DRV_SD_FAULT_HOST, "a lost start is HOST, not the last success");
	check(card.received[13] == received, "the card got nothing");
	check(card_answers(), "the next command passes");

	drop_starts = 1;
	error = send(&command, 17U, 5U, DRV_SD_RESPONSE_SHORT, data, 512U, 1U, 0);
	check(error == EIO && command.fault == DRV_SD_FAULT_HOST && preempt_depth == 0, "a lost read start is HOST");

	drop_starts = 1;
	error = send(&command, 24U, 5U, DRV_SD_RESPONSE_SHORT, data, 512U, 1U, 1);
	check(error == EIO && command.fault == DRV_SD_FAULT_HOST, "a lost write start is HOST");
	check(card_answers(), "and the card still answers");
}

static void
scenario_stale_fifo(
	void)
{
	struct disk *disk;
	unsigned index;

	disk = attach_board();
	for (index = 0; index < 5U; index++) {
		sim.tx[index] = 0xdeadbeefU;
		sim.rx[index] = 0x5a5a5a5aU;
	}
	sim.tx_head = 0;
	sim.tx_count = 5U;
	sim.rx_head = 0;
	sim.rx_count = 5U;
	check(write_reaches(disk, 40U, 3U, 0, 0x31U), "a write after words left in the FIFOs");

	sim.tx_head = 0;
	sim.tx_count = 7U;
	check(write_reaches(disk, 50U, 1U, 0, 0x77U), "a one-block write after words left in the FIFO");
}

static void
scenario_response(
	void)
{
	struct drv_sd_command command;
	unsigned word;
	int error;

	(void)attach_board();
	error = mp1_mmc_ops.reset(&mp1_mmc_state);
	error |= plain(&command, 0, 0, DRV_SD_RESPONSE_NONE);
	error |= plain(&command, 8U, 0x123U, DRV_SD_RESPONSE_SHORT);
	for (word = 0; word < 3U; word++) {
		error |= plain(&command, 55U, 0, DRV_SD_RESPONSE_SHORT);
		error |= plain(&command, 41U, 0x40300000U, DRV_SD_RESPONSE_SHORT_NO_CRC);
	}
	check(error == 0 && command.response[0] == 0xc0ff8000U, "ACMD41 answers ready");

	error = plain(&command, 2U, 0, DRV_SD_RESPONSE_LONG);
	check(error == 0 && memcmp(command.response, card.cid, sizeof(card.cid)) == 0, "a long response, bits 31:0 first");

	error = plain(&command, 3U, 0, DRV_SD_RESPONSE_SHORT);
	check(error == 0 && command.response[0] == 0xb3680000U && command.response[1] == 0 &&
	      command.response[2] == 0 && command.response[3] == 0,
	      "a short response fills the first word only");
}

static void
scenario_response_crc(
	void)
{
	static uint8_t data[4U * 512U];
	struct drv_sd_command command;
	struct disk *disk;
	unsigned resets;
	int error;

	disk = attach_board();
	card.crc_index = 18;
	resets = soft_resets;
	error = send(&command, 18U, 8U, DRV_SD_RESPONSE_SHORT, data, 512U, 4U, 0);
	check(error == EILSEQ && command.fault == DRV_SD_FAULT_RESPONSE_CRC, "a bad response CRC with data following");
	check(soft_resets == resets + 1U && engine_empty(), "the engine is stopped and empty");
	check(sim.four_bit == 1U && sim.divider == 2U && sim.clock_enable == 1U, "width and clock are kept");
	error = plain(&command, 12U, 0, DRV_SD_RESPONSE_BUSY);
	check(error == 0 && card_answers(), "CMD12 and CMD13 pass");

	card.crc_index = 25;
	error = send(&command, 25U, 8U, DRV_SD_RESPONSE_SHORT, data, 512U, 4U, 1);
	check(error == EILSEQ && command.fault == DRV_SD_FAULT_RESPONSE_CRC && sim.words_pushed == 0,
	      "a write's bad response CRC pushes no data");
	check(engine_empty(), "the engine is stopped and empty");
	error = plain(&command, 12U, 0, DRV_SD_RESPONSE_BUSY);
	check(error == 0, "CMD12 passes");

	card.crc_index = 18;
	check(read_matches(disk, 60U, 8U, 0), "a read succeeds on a retry");
	card.crc_index = 25;
	check(write_reaches(disk, 70U, 8U, 0, 0x11U), "a write succeeds on a retry");
}

static void
scenario_write_nak(
	void)
{
	static uint8_t data[8U * 512U];
	struct drv_sd_command command;
	struct disk *disk;
	uint64_t before;
	uint64_t taken;
	int error;

	disk = attach_board();
	memset(data, 0x42, sizeof(data));
	card.nak_block = 2;
	before = now_ns;
	error = send(&command, 25U, 20U, DRV_SD_RESPONSE_SHORT, data, 512U, 8U, 1);
	taken = now_ns - before;
	printf("  refused after %llu ns\n", (unsigned long long)taken);
	check(error == EILSEQ && command.fault == DRV_SD_FAULT_DATA_CRC, "a refused block is DATA_CRC");
	check(taken < 10000000ULL, "without waiting for the rest");
	check(engine_empty() && sim.words_pushed <= 4U * 128U, "no more blocks are pushed");
	error = plain(&command, 12U, 0, DRV_SD_RESPONSE_BUSY);
	check(error == 0, "CMD12 passes");

	card.nak_block = 2;
	check(write_reaches(disk, 30U, 8U, 0, 0x99U), "every block reaches the card after the retry");
}

/* A failed write of the last block, or of the only block, is never a success. */
static void
failed_last_block(
	int *block_fault,
	enum drv_sd_fault fault,
	int expected,
	const char *what)
{
	static uint8_t data[4U * 512U];
	struct drv_sd_command command;
	struct disk *disk;
	int error;

	disk = attach_board();
	memset(data, 0x5aU, sizeof(data));

	*block_fault = 3;
	error = send(&command, 25U, 100U, DRV_SD_RESPONSE_SHORT, data, 512U, 4U, 1);
	printf("  %s: %d, fault %d\n", what, error, (int)command.fault);
	check(error == expected && command.fault == fault, "the last of four blocks fails the write");
	error = plain(&command, 12U, 0, DRV_SD_RESPONSE_BUSY);
	check(error == 0 && card_answers(), "CMD12 and CMD13 pass");

	*block_fault = 0;
	error = send(&command, 24U, 110U, DRV_SD_RESPONSE_SHORT, data, 512U, 1U, 1);
	check(error == expected && command.fault == fault, "the only block fails the write");
	check(card_answers() && engine_empty(), "and the engine is clean");

	*block_fault = 3;
	check(write_reaches(disk, 120U, 4U, 0, 0x21U), "a write of four blocks succeeds on a retry");
	*block_fault = 0;
	check(write_reaches(disk, 130U, 1U, 0, 0x22U), "a write of one block succeeds on a retry");
}

static void
scenario_last_nak(
	void)
{
	failed_last_block(&card.nak_block, DRV_SD_FAULT_DATA_CRC, EILSEQ, "refused");
}

static void
scenario_no_token(
	void)
{
	failed_last_block(&card.no_token_block, DRV_SD_FAULT_DATA_TIMEOUT, ETIMEDOUT, "no status");
}

static void
scenario_stuck_block(
	void)
{
	failed_last_block(&card.stuck_block, DRV_SD_FAULT_DATA_TIMEOUT, ETIMEDOUT, "busy for ever");
}

/* Preemption comes back within its 4 ms and one burst, however slow the CPU. */
static void
scenario_preempt_limit(
	void)
{
	struct disk *disk;

	disk = attach_board();
	read_cost_ns = 3000U;
	held_longest_ns = 0;
	check(read_matches(disk, 600U, 32U, 0), "a CPU ten times slower than the model's usual reads right");
	printf("  held %llu ns\n", (unsigned long long)held_longest_ns);

	/* 4 ms, then one burst of at most 128 words of 3 us and a status read. */
	check(held_longest_ns <= 4500000ULL, "preemption off within 4 ms and one burst");
}

/* A CPU taken away past a deadline after the status was read does not fail what is done. */
static void
scenario_cpu_taken_away(
	void)
{
	static uint8_t data[4U * 512U];
	struct drv_sd_command command;
	int error;

	(void)attach_board();
	stolen_ns = 3000000000ULL;
	check(card_answers(), "CMD13");

	memset(data, 0x3cU, sizeof(data));
	error = send(&command, 25U, 200U, DRV_SD_RESPONSE_SHORT, data, 512U, 4U, 1);
	check(error == 0 && memcmp(data, card.memory + 200U * 512U, sizeof(data)) == 0, "a write of four blocks");
	error = plain(&command, 12U, 0, DRV_SD_RESPONSE_BUSY);
	check(error == 0, "CMD12");

	memset(data, 0, sizeof(data));
	error = send(&command, 17U, 201U, DRV_SD_RESPONSE_SHORT, data, 512U, 1U, 0);
	check(error == 0 && memcmp(data, card.memory + 201U * 512U, 512U) == 0, "a read");

	error = mp1_mmc_ops.reset(&mp1_mmc_state);
	check(error == 0, "a reset");
	stolen_ns = 0;
	check(strstr(log_text, "data error") == NULL, "no error is written");
}

/* The controller that takes a divider of 0 as 1 runs, and is recorded, at 25 MHz. */
static void
scenario_fifty_clamped(
	void)
{
	struct tree_options options;
	struct drv_sd_card_info info;
	struct disk *disk;
	unsigned index;
	uint32_t timeout;
	int error;

	insert_card();
	least_divider = 1U;
	options = board_tree();
	options.max_frequency = 50000000U;
	options.high_speed = 1;
	disk = NULL;
	error = attach_tree(&options, &disk);
	check(error == 0 && sim.divider == 0, "divider 0 is asked for");
	error = drv_sd_card_info(0, &info);
	check(error == 0 && info.card_clock == 25000000ULL, "the recorded rate is the one in effect");
	check(strstr(log_text, "25000000 Hz, high speed") != NULL, "and the log says it");

	event_count = 0;
	check(read_matches(disk, 10U, 2U, 0), "a read");
	timeout = 0;
	for (index = 0; index < event_count; index++) {
		if (events[index].kind == 'M' && (events[index].value & 0x3fU) == 18U)
			timeout = events[index].timeout;
	}
	check(timeout == 25000000U, "the time-out is one second at the rate in effect");
}

/* A tree whose max-frequency cannot be used gets a clock below every board's. */
static void
unusable_max_frequency(
	const struct tree_options *options)
{
	struct drv_sd_card_info info;
	struct disk *disk;
	int error;

	insert_card();
	disk = NULL;
	error = attach_tree(options, &disk);
	check(error == 0 && sim.divider == 3U, "the card runs at divider 3");
	error = drv_sd_card_info(0, &info);
	check(error == 0 && info.card_clock == 12500000ULL, "at 12.5 MHz");
	check(strstr(log_text, "no usable max-frequency") != NULL, "and the log says why");
}

static void
scenario_no_max_frequency(
	void)
{
	struct tree_options options;

	options = board_tree();
	options.max_frequency = 0;
	unusable_max_frequency(&options);
}

static void
scenario_zero_max_frequency(
	void)
{
	struct tree_options options;

	options = board_tree();
	options.max_zero = 1;
	unusable_max_frequency(&options);
}

static void
scenario_wide_max_frequency(
	void)
{
	struct tree_options options;

	options = board_tree();
	options.max_two_cells = 1;
	options.high_speed = 1;
	unusable_max_frequency(&options);
}

/* A board limit below 400 kHz holds the identification too. */
static void
scenario_slow_board(
	void)
{
	struct tree_options options;
	struct disk *disk;
	unsigned index;
	int fast;
	int error;

	insert_card();
	options = board_tree();
	options.max_frequency = 100000U;
	disk = NULL;
	error = attach_tree(&options, &disk);
	fast = 0;
	for (index = 0; index < event_count; index++) {
		/* 100 MHz / (2 * 500) = 100 kHz: no divider below 499. */
		if (events[index].kind == 'D' && events[index].value < 499U)
			fast = 1;
	}
	check(error == 0 && !fast && sim.divider == 499U, "every clock is at most 100 kHz");
	check(error == 0 && read_matches(disk, 4U, 2U, 0), "and the card reads");
}

/* A card that programs for 11 s is reset and the write sent once more. */
static void
scenario_long_programming(
	void)
{
	struct disk *disk;
	unsigned resets;

	disk = attach_board();
	resets = init_writes;
	card.program_ns = 11000000000ULL;
	check(write_reaches(disk, 700U, 4U, 0, 0x45U), "the write is sent again and reaches the card");
	check(init_writes == resets + 1U, "after one reset");
	check(read_matches(disk, 700U, 4U, 0), "and reads back");
}

/* A card that never powers up holds the boot a few seconds and says why. */
static void
scenario_never_ready(
	void)
{
	struct tree_options options;
	struct disk *disk;
	int error;

	insert_card();
	card.never_ready = 1;
	options = board_tree();
	disk = NULL;
	error = attach_tree(&options, &disk);
	printf("  attach %d after %llu ms\n", error, (unsigned long long)(now_ns / 1000000U));
	check(error == ETIMEDOUT && disk == NULL, "a card that never powers up is ETIMEDOUT");
	check(now_ns <= 4000000000ULL, "after three tries of one second");
	check(strstr(log_text, "mp1-mmc: card in slot 0 unusable (") != NULL, "and the log says why");
}

/* A card that answers but never sends a block holds a read a few seconds and says why. */
static void
scenario_no_block_data(
	void)
{
	static uint8_t data[512];
	struct disk *disk;
	uint64_t before;
	int error;

	disk = attach_board();
	card.no_data_ever = 1;
	before = now_ns;
	error = submit(disk, BIO_READ, 0, 1U, data);
	printf("  read %d after %llu ms\n", error, (unsigned long long)((now_ns - before) / 1000000U));
	check(error != 0, "the read fails");
	check(now_ns - before <= 12000000000ULL, "within its tries");
	check(strstr(log_text, "mp1-mmc: read of 1 blocks at 0 failed") != NULL, "and the log says why");
}

/* A card pulled out while the disk is in use is taken as gone. */
static void
scenario_pulled(
	void)
{
	static uint8_t data[512];
	struct disk *disk;

	disk = attach_board();
	card.present = 0;
	check(submit(disk, BIO_READ, 0, 1U, data) != 0, "the read fails");
	check(strstr(log_text, "it is taken as gone") != NULL, "and the card is gone");
	check(engine_empty(), "with a clean engine");
}

/* A controller that stops with its busy bits set fails every wait: nothing succeeds. */
static void
scenario_stuck_controller(
	void)
{
	static const uint32_t stuck[] = {
		/* Command and data busy with empty FIFOs, without and with command done. */
		0x1403U,
		0x140bU,
	};
	static uint8_t data[512];
	struct drv_sd_command command;
	unsigned received;
	unsigned index;
	int error;

	(void)attach_board();
	received = card.received[12] + card.received[13] + card.received[17] + card.received[24];
	for (index = 0; index < 2U; index++) {
		stuck_status = stuck[index];
		error = plain(&command, 13U, card.rca << 16, DRV_SD_RESPONSE_SHORT);
		check(error == EIO && command.fault == DRV_SD_FAULT_HOST, "CMD13 fails");
		error = plain(&command, 12U, 0, DRV_SD_RESPONSE_BUSY);
		check(error == EIO && command.fault == DRV_SD_FAULT_HOST, "CMD12 fails");
		error = send(&command, 24U, 200U, DRV_SD_RESPONSE_SHORT, data, 512U, 1U, 1);
		check(error == EIO && command.fault == DRV_SD_FAULT_HOST, "a write fails");
		error = send(&command, 17U, 200U, DRV_SD_RESPONSE_SHORT, data, 512U, 1U, 0);
		check(error == EIO && command.fault == DRV_SD_FAULT_HOST, "a read fails");
		error = mp1_mmc_ops.reset(&mp1_mmc_state);
		check(error == EIO, "a reset fails");
	}
	check(card.received[12] + card.received[13] + card.received[17] + card.received[24] == received,
	      "and no command is started");

	stuck_status = 0;
	error = mp1_mmc_ops.reset(&mp1_mmc_state);
	check(error == 0, "a controller that runs again is reset");
}

static void
scenario_busy_timeout(
	void)
{
	static uint8_t data[4U * 512U];
	struct drv_sd_command command;
	uint64_t before;
	uint64_t taken;
	int error;

	(void)attach_board();
	error = send(&command, 18U, 0, DRV_SD_RESPONSE_SHORT, data, 512U, 4U, 0);
	check(error == 0, "a multiple read");
	card.stuck_index = 12;
	before = now_ns;
	error = plain(&command, 12U, 0, DRV_SD_RESPONSE_BUSY);
	taken = now_ns - before;
	printf("  busy given up after %llu ns\n", (unsigned long long)taken);
	check(error == ETIMEDOUT && command.fault == DRV_SD_FAULT_DATA_TIMEOUT, "a busy that never ends is DATA_TIMEOUT");
	check(taken >= 1000000000ULL && taken <= 2100000000ULL, "after the controller's one second");
	check(card_answers(), "CMD13 passes after it");
}

static void
scenario_data_timeout(
	void)
{
	static uint8_t data[512];
	struct drv_sd_command command;
	int error;

	(void)attach_board();
	card.no_data = 1;
	error = send(&command, 17U, 3U, DRV_SD_RESPONSE_SHORT, data, 512U, 1U, 0);
	check(error == ETIMEDOUT && command.fault == DRV_SD_FAULT_DATA_TIMEOUT, "data that never comes is DATA_TIMEOUT");
	check(preempt_depth == 0 && held_longest_ns <= 2100000ULL, "waited with preemption mostly on");
	check(engine_empty() && card_answers(), "CMD13 passes after it");
}

static void
scenario_early_data(
	void)
{
	static uint8_t scr[8];
	struct drv_sd_command command;
	int error;

	(void)attach_board();
	error = plain(&command, 55U, card.rca << 16, DRV_SD_RESPONSE_SHORT);
	check(error == 0 && command.response[0] == 0x920U, "CMD55");
	card.data_crc_block = 0;
	error = send(&command, 51U, 0, DRV_SD_RESPONSE_SHORT, scr, 8U, 1U, 0);
	check(error == EILSEQ && command.fault == DRV_SD_FAULT_DATA_CRC, "a data CRC before the response is in");
	check(strstr(log_text, "mp1-mmc: read data error") != NULL, "an error no CMD12 follows is written at once");
	check(command.response[0] == 0x900U, "the response is this command's, not the last one's");

	error = plain(&command, 55U, card.rca << 16, DRV_SD_RESPONSE_SHORT);
	error |= send(&command, 51U, 0, DRV_SD_RESPONSE_SHORT, scr, 8U, 1U, 0);
	check(error == 0 && command.response[0] == 0x900U && scr[0] == 0x02U && scr[1] == 0x05U,
	      "the SCR and its response");
}

static void
scenario_data_crc_log(
	void)
{
	struct disk *disk;

	disk = attach_board();
	card.data_crc_block = 2;
	check(read_matches(disk, 8U, 4U, 0), "a read with a bad block succeeds on a retry");
	check(strstr(log_text, "mp1-mmc: read data error (status") != NULL, "the data error is logged");

	/* The SCR was the first data read, this one the second; the CPU kept up with 16.7 MHz. */
	check(strstr(log_text, "; 0 of 2 reads found the FIFO full (1 data errors)") != NULL, "with the FIFO count");

	/* Both lines follow the CMD12 that stopped the card. */
	check(stops_at_data_log == 1U && stops_at_run_log == 1U, "written after CMD12");
}

static void
scenario_read32(
	void)
{
	struct disk *disk;

	disk = attach_board();
	status_reads = 0;
	data_reads = 0;
	check(read_matches(disk, 500U, 32U, 0), "a 32-block read");
	printf("  %u status reads for %u words\n", status_reads, data_reads);
	check(data_reads == 4096U, "each word read once");
	check(status_reads < data_reads, "fewer status reads than words");
}

static void
scenario_write32(
	void)
{
	struct disk *disk;

	disk = attach_board();
	check(write_reaches(disk, 900U, 32U, 0, 0x55U), "a 32-block write");
	check(write_reaches(disk, 3000U, 1U, 0, 0x66U), "a one-block write");
	card.write_busy = 100000U;
	check(write_reaches(disk, 1500U, 8U, 0, 0x67U), "a write whose blocks each keep the card busy");
}

static void
scenario_unaligned(
	void)
{
	struct disk *disk;

	disk = attach_board();
	check(read_matches(disk, 7U, 4U, 1U), "a read into a buffer off by one");
	check(write_reaches(disk, 80U, 4U, 3U, 0xa3U), "a write from a buffer off by three");
}

static void
scenario_read_write_unaligned(
	void)
{
	struct disk *disk;
	unsigned shift;

	disk = attach_board();
	for (shift = 0; shift < 4U; shift++) {
		check(read_matches(disk, 500U + shift * 32U, 32U, shift),
		      "a 32-block read at every byte offset");
		check(write_reaches(disk, 900U + shift * 32U, 32U, shift, (uint8_t)(0x40U + shift)),
		      "a 32-block write at every byte offset");
		check(read_matches(disk, 900U + shift * 32U, 32U, shift),
		      "a 32-block readback at every byte offset");
	}
}

static void
scenario_read_counter_cap(
	void)
{
	struct disk *disk;

	disk = attach_board();
	counter_reads = 0;
	check(read_matches(disk, 500U, 32U, 0), "a 32-block read");
	printf("  %u counter reads for 32 blocks\n", counter_reads);
	check(counter_reads > 0U && counter_reads <= 512U, "counter reads stay bounded during a 32-block read");
}

static void
scenario_read_burst_breathe(
	void)
{
	struct disk *disk;

	disk = attach_board();
	read_cost_ns = 3000U;
	held_longest_ns = 0;
	preempt_releases = 0;
	check(read_matches(disk, 600U, 32U, 0), "a sustained burst reads right");
	printf("  %u preempt releases, longest hold %llu ns\n",
	       preempt_releases,
	       (unsigned long long)held_longest_ns);
	check(preempt_releases >= 3U, "preemption breathes mid-burst");
	check(held_longest_ns <= 4500000ULL, "each burst hold stays within 4 ms and one burst");
}

static void
scenario_read_stall_progress(
	void)
{
	static uint8_t data[2U * 512U];
	struct drv_sd_command command;
	int error;

	(void)attach_board();
	read_cost_ns = 100U;
	data_reads = 0;
	counter_offset_ns = 0;
	card.data_delay_ns = 1500000ULL;
	stall_gap_phase = 1;
	error = send(&command, 18U, 10U, DRV_SD_RESPONSE_SHORT, data, 512U, 2U, 0);
	check(stall_gap_phase == 3, "both stall phases were exercised");
	stall_gap_phase = 0;
	counter_offset_ns = 0;
	check(error == 0 && command.fault == DRV_SD_FAULT_NONE,
	      "short burst between 1.9 s and 0.2 s stalls does not false-timeout");
	check(memcmp(data, card.memory + 10U * 512U, sizeof(data)) == 0,
	      "all block bytes arrive after the split stall");
	error = plain(&command, 12U, 0, DRV_SD_RESPONSE_BUSY);
	check(error == 0, "CMD12 passes after the split stall");
}

static void
scenario_slow_card(
	void)
{
	struct disk *disk;
	unsigned before;

	disk = attach_board();
	held_longest_ns = 0;
	before = sleeps;
	card.data_delay_ns = 100000000ULL;
	check(read_matches(disk, 200U, 8U, 0), "data 100 ms late still arrives");
	printf("  held %llu ns\n", (unsigned long long)held_longest_ns);
	check(held_longest_ns <= 2100000ULL, "preemption off no longer than 2.1 ms");
	/* At most 2 ms held, then 1 ms asleep: about 33 sleeps in 100 ms. */
	check(sleeps >= before + 30U, "and the wait sleeps");
}

static void
scenario_slow_cpu(
	void)
{
	struct disk *disk;
	uint64_t seen;

	disk = attach_board();
	seen = mp1_mmc_state.full_seen;
	read_cost_ns = 1000U;
	check(read_matches(disk, 600U, 32U, 0), "a CPU slower than the line reads right");
	check(mp1_mmc_state.full_seen == seen + 1U, "and the full FIFO is counted");
	printf("  held %llu ns\n", (unsigned long long)held_longest_ns);
	check(held_longest_ns <= 4200000ULL, "preemption off within its limit and one burst");
}

static void
scenario_ops_reset(
	void)
{
	unsigned inits;
	int error;

	(void)attach_board();
	check(sim.four_bit == 1U && sim.divider == 2U, "four lines and divider 2 before");
	inits = init_writes;
	error = mp1_mmc_ops.reset(&mp1_mmc_state);
	check(error == 0 && sim.four_bit == 0 && sim.divider == 124U, "one line and divider 124");
	check(init_writes == inits + 1U && sim.irq_enable == 0 && sim.clock_enable == 1U,
	      "the clock on, the initialization clocks once, no interrupt");
}

static const struct {
	const char *name;
	void (*run)(void);
} scenarios[] = {
	{ "divider", scenario_divider },
	{ "attach", scenario_attach },
	{ "no-node", scenario_no_node },
	{ "disabled", scenario_disabled },
	{ "no-reg", scenario_no_reg },
	{ "small-reg", scenario_small_reg },
	{ "no-card", scenario_no_card },
	{ "absent", scenario_absent },
	{ "one-line", scenario_one_line },
	{ "clock-source", scenario_clock_source },
	{ "no-clock-rate", scenario_no_clock_rate },
	{ "fifty", scenario_fifty },
	{ "fifty-without-cap", scenario_fifty_without_cap },
	{ "no-response", scenario_no_response },
	{ "lost-start", scenario_lost_start },
	{ "stale-fifo", scenario_stale_fifo },
	{ "response", scenario_response },
	{ "response-crc", scenario_response_crc },
	{ "write-nak", scenario_write_nak },
	{ "last-nak", scenario_last_nak },
	{ "no-token", scenario_no_token },
	{ "stuck-block", scenario_stuck_block },
	{ "preempt-limit", scenario_preempt_limit },
	{ "cpu-taken-away", scenario_cpu_taken_away },
	{ "fifty-clamped", scenario_fifty_clamped },
	{ "no-max-frequency", scenario_no_max_frequency },
	{ "zero-max-frequency", scenario_zero_max_frequency },
	{ "wide-max-frequency", scenario_wide_max_frequency },
	{ "slow-board", scenario_slow_board },
	{ "long-programming", scenario_long_programming },
	{ "never-ready", scenario_never_ready },
	{ "no-block-data", scenario_no_block_data },
	{ "pulled", scenario_pulled },
	{ "stuck-controller", scenario_stuck_controller },
	{ "busy-timeout", scenario_busy_timeout },
	{ "data-timeout", scenario_data_timeout },
	{ "early-data", scenario_early_data },
	{ "data-crc-log", scenario_data_crc_log },
	{ "read32", scenario_read32 },
	{ "write32", scenario_write32 },
	{ "unaligned", scenario_unaligned },
	{ "read-write-unaligned", scenario_read_write_unaligned },
	{ "read-counter-cap", scenario_read_counter_cap },
	{ "read-burst-breathe", scenario_read_burst_breathe },
	{ "read-stall-progress", scenario_read_stall_progress },
	{ "slow-card", scenario_slow_card },
	{ "slow-cpu", scenario_slow_cpu },
	{ "ops-reset", scenario_ops_reset },
};

int
main(
	int argc,
	char **argv)
{
	unsigned index;
	unsigned count;

	count = sizeof(scenarios) / sizeof(scenarios[0]);
	if (argc == 2 && strcmp(argv[1], "list") == 0) {
		for (index = 0; index < count; index++)
			printf("%s\n", scenarios[index].name);
		return 0;
	}
	for (index = 0; index < count; index++) {
		if (argc != 2 || strcmp(argv[1], scenarios[index].name) != 0)
			continue;
		sim.divider = 124U;
		sim.block_size = 512U;
		sim.block_count = 1U;
		sim.timeout = 5000000U;
		scenarios[index].run();

		/* Every hold, lock and disk is undone. */
		check(preempt_depth == 0, "preemption is left on");
		check(locks_held == 0, "no lock is left held");
		check(disks_allocated == disks_published + disks_destroyed, "no disk is leaked");
		check(violations == 0, "no rule of the controller is broken");
		free(held_disk);
		if (failures != 0) {
			printf("%s: FAIL (%d)\n", scenarios[index].name, failures);
			return 1;
		}
		printf("%s: PASS\n", scenarios[index].name);
		return 0;
	}
	fprintf(stderr, "usage: %s list | SCENARIO\n", argv[0]);
	return 2;
}
