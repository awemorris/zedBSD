/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SD memory card layer, independent of the controller.
 *
 * sd-card.c brings a card up from the idle state, moves its blocks, retries
 * and recovers, and publishes it as the disk mmcblk<unit>.  A controller
 * driver (the host) supplies the four operations of struct drv_sd_host_ops
 * and nothing else.
 *
 * What the host promises:
 *
 *   all            sd-card.c is the only caller.  The calls come one at a
 *                  time from a thread that holds the unit's mutex (during
 *                  attach and reattach, from a single thread), and may
 *                  sleep.
 *   send_command   returns after the response, the last block of the data
 *                  and the end of the busy time of a write or of an R1b
 *                  command.  On success and on failure alike the engine
 *                  has stopped and the FIFO is empty.  fault and status
 *                  are always filled in.  The errno follows the comment on
 *                  enum drv_sd_fault; a malformed command is EINVAL.  When
 *                  a response arrived (fault NONE, DATA_CRC or
 *                  DATA_TIMEOUT), response[] is valid.  A command without
 *                  data has data NULL, block_size 0 and block_count 0.
 *   set_clock      takes the closest clock that does not exceed hz and
 *                  stores what it set in *actual.
 *   set_bus_width  takes 1 or 4.
 *   reset          starts the controller over: the engine stopped, 400 kHz,
 *                  one data line, and at least 80 clocks sent to the card.
 *                  It sends the card no command.
 *
 * The waits: a host waits at least 100 ms for read data and at least 500 ms
 * for the card to leave busy.  A host that cannot wait that long returns
 * DRV_SD_FAULT_DATA_TIMEOUT, and the card layer then waits for the card with
 * CMD13.
 *
 * The data buffer may be on the card layer's stack and is not aligned to a
 * cache line, which it may share with other data.  A host that moves data by
 * DMA moves it through a buffer of its own.
 *
 * response[] holds a response as follows.  A short response (48 bits) puts
 * the card's 32-bit argument (bits 39:8 of the response) in response[0] and
 * zero in response[1] to response[3].  A long response (136 bits) puts its
 * bits 31:0 in response[0], 63:32 in response[1], 95:64 in response[2] and
 * 127:96 in response[3]; the CRC7 and the end bit are included.  A
 * controller that does not deliver the low 8 bits shifts the words into place
 * and leaves those bits zero.
 *
 * What the card layer promises: the host description is copied; ops,
 * context and name must stay valid for the life of the system.  attach
 * returns ENODEV when neither CMD8 nor the first CMD55 is answered (no
 * card), EBUSY when the unit is in use, EINVAL, ENOMEM, ENOTSUP (a CSD of
 * version 3 or later), or the errno of the step that failed.  A card that
 * fails to come up is tried three times before attach, reattach or a recovery
 * gives it up.  A card whose CSD says it is write protected is published as a
 * read-only disk.  check returns
 * 0, ENXIO (the card is gone for good) or ENODEV (the unit was never
 * attached).
 */

#ifndef KERN_DRIVERS_MMC_SD_CARD_H
#define KERN_DRIVERS_MMC_SD_CARD_H

#include <stdint.h>

struct disk;

/* The kinds of response a command expects. */
enum drv_sd_response {
	DRV_SD_RESPONSE_NONE,
	DRV_SD_RESPONSE_SHORT,          /* 48 bits, CRC checked: R1, R6, R7 */
	DRV_SD_RESPONSE_SHORT_NO_CRC,   /* 48 bits, CRC not checked: R3 */
	DRV_SD_RESPONSE_BUSY,           /* 48 bits, then the card may hold DAT0: R1b */
	DRV_SD_RESPONSE_LONG            /* 136 bits: R2 */
};

/* Why a command failed, for the retry's choice. */
enum drv_sd_fault {
	DRV_SD_FAULT_NONE,
	DRV_SD_FAULT_NO_RESPONSE,       /* ETIMEDOUT */
	DRV_SD_FAULT_RESPONSE_CRC,      /* EILSEQ */
	DRV_SD_FAULT_DATA_CRC,          /* EILSEQ; a write the card refused by its CRC status too */
	DRV_SD_FAULT_DATA_TIMEOUT,      /* ETIMEDOUT; also a busy that did not end */
	DRV_SD_FAULT_HOST,              /* EIO: the controller itself did not do as told */
	DRV_SD_FAULT_CARD               /* set by sd-card.c only: an error bit in the card's status */
};

/* One command to the card, with the data it moves and what came back. */
struct drv_sd_command {
	uint32_t index;                 /* 0..63 */
	uint32_t argument;
	enum drv_sd_response response_kind;
	uint8_t *data;                  /* NULL: no data; any alignment */
	uint32_t block_size;            /* 8, 64 or 512 */
	uint32_t block_count;           /* 1..run_blocks */
	int write;
	uint32_t response[4];           /* out */
	enum drv_sd_fault fault;        /* out */
	uint32_t status;                /* out: the controller's raw status, for the log */
};

/* What a controller driver does for the card layer. */
struct drv_sd_host_ops {
	int (*send_command)(void *context, struct drv_sd_command *command);
	int (*set_clock)(void *context, uint64_t hz, uint64_t *actual);
	int (*set_bus_width)(void *context, uint32_t lines);
	int (*reset)(void *context);
};

/* One controller and its slot, as the glue describes them at the attach. */
struct drv_sd_host {
	const char *name;               /* the log's tag, e.g. "mp1-mmc" */
	const struct drv_sd_host_ops *ops;
	void *context;
	unsigned unit;                  /* mmcblk<unit>, 0..1 */
	uint32_t bus_width;             /* 1 or 4 */
	uint64_t max_frequency;         /* above 25 MHz only when the slot may run high speed */
	uint32_t run_blocks;            /* 1..128 */
};

/* What the attach found, for the log and the tests. */
struct drv_sd_card_info {
	unsigned csd_version;           /* 1 or 2 */
	int high_capacity;              /* blocks are addressed by number */
	uint64_t block_count;           /* 512-byte blocks */
	uint32_t rca;
	uint32_t ocr;
	uint32_t cid[4];                /* as response[] of a long response */
	uint32_t csd[4];
	uint32_t manufacturer;
	char oem[3];
	char product[6];
	uint32_t revision;
	uint32_t serial;
	uint32_t bus_width;             /* 1 or 4, as it runs */
	uint64_t card_clock;            /* hertz, as it runs */
	int high_speed;
	int slowed;                     /* the clock was moved down for errors */
};

int drv_sd_card_attach(const struct drv_sd_host *host, struct disk **disk);
int drv_sd_card_check(unsigned unit);                          /* mmc_slot_config.check */
int drv_sd_card_reattach(unsigned unit, struct disk **disk);   /* mmc_slot_config.attach */
int drv_sd_card_info(unsigned unit, struct drv_sd_card_info *info);

#endif
