/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The DesignWare Mobile Storage Host controller with an SD memory card.
 */

#ifndef KERN_DRIVERS_MMC_DW_MMC_H
#define KERN_DRIVERS_MMC_DW_MMC_H

#include <stdint.h>

struct disk;

/* How many controllers the driver can serve at once. */
#define DRV_DW_MMC_UNIT_MAX	2U

/*
 * What a board's glue tells the driver about one controller.
 *
 * The glue has mapped the registers and switched the controller's clocks,
 * reset and pins on before it hands the controller over; the driver only
 * talks to the controller and the card behind it.  The attach keeps a copy
 * of the structure, which a later bring-up of the slot uses; the registers,
 * the hooks and their contexts must therefore stay valid.  Every field the
 * board does not set must be zero, so the glue clears the structure before it
 * fills it in.
 */
struct drv_dw_mmc_config {
	/* The controller's registers, mapped as device memory. */
	volatile uint8_t *registers;

	/* The rate of the card interface clock (ciu) in Hz, which the card clock divides. */
	uint64_t clock_rate;

	/* The FIFO's depth in entries; zero reads it from the controller. */
	uint32_t fifo_depth;

	/* How many data lines the slot wires: 1 or 4. */
	uint32_t bus_width;

	/* The fastest card clock the slot allows in Hz; zero allows high speed's 50 MHz. */
	uint64_t max_frequency;

	/* Nonzero when the slot may run a card at high speed. */
	int high_speed;

	/* How long the card needs after its power is switched on, in milliseconds. */
	uint32_t power_on_delay_ms;

	/*
	 * Reports whether a card is in the slot, or NULL when the slot has no
	 * card detect and a card is taken to be in.  It returns 0 or an errno.
	 */
	int (*card_present)(void *context, int *present);
	void *context;

	/*
	 * The controller's sample phase as the glue found it, how many
	 * phases the glue can set, and the hook that sets one; a count of 0
	 * or a NULL hook leaves the phase alone.  The driver moves the phase
	 * only when a read at high speed fails with a data CRC, start bit or
	 * end bit error (see the driver's adapt_bus()).
	 */
	uint32_t sample_phase;
	uint32_t sample_phase_count;
	void (*set_sample_phase)(void *context, uint32_t phase);
	void *phase_context;

	/*
	 * Nonzero when the board lets the driver move the data with the
	 * controller's internal DMA (IDMAC), when the controller has one;
	 * zero keeps programmed I/O through the FIFO.
	 */
	int internal_dma;

	/* Nonzero when the controller's DMA snoops the CPU caches. */
	int dma_coherent;

	/*
	 * The controller's interrupt, as the interrupt controller numbers it,
	 * and whether there is one; without one the driver polls for the end
	 * of a transfer.
	 */
	int has_interrupt;
	uint32_t interrupt;

	/*
	 * The fastest card clock in Hz while the data goes by programmed I/O,
	 * which must drain the FIFO as fast as the card fills it; zero sets
	 * no limit beyond max_frequency.  The internal DMA is not held to it.
	 */
	uint64_t pio_max_frequency;

	/* The unit number, which names the disk mmcblk<unit>. */
	unsigned unit;
};

/*
 * What the driver found in the slot, for the boot log and the tests.
 */
struct drv_dw_mmc_card {
	/* The controller's version register and its FIFO's shape. */
	uint32_t controller_version;
	uint32_t fifo_width;
	uint32_t fifo_depth;

	/* The controller's hardware configuration register. */
	uint32_t hardware;

	/* Nonzero when the data moves by the internal DMA, and when its end is taken from the interrupt. */
	int internal_dma;
	int interrupt_driven;

	/* The card's version 1 or 2 CSD, and whether blocks are addressed by number. */
	unsigned csd_version;
	int high_capacity;

	/* The card's size in 512-byte blocks. */
	uint64_t block_count;

	/* The card's address on the bus and its operating conditions. */
	uint32_t rca;
	uint32_t ocr;

	/* The card's identity from its CID. */
	uint32_t manufacturer;
	char oem[3];
	char product[6];
	uint32_t revision;
	uint32_t serial;

	/* How the bus runs once the card is ready. */
	uint32_t bus_width;
	uint64_t card_clock;
	int high_speed;

	/* The sample phase in use, and whether data errors moved the bus to the default speed. */
	uint32_t sample_phase;
	int slowed;
};

int drv_dw_mmc_attach(const struct drv_dw_mmc_config *config, struct disk **disk);

/*
 * Takes a controller whose slot had no card, or a card that did not come up,
 * when it was attached, so that drv_dw_mmc_reattach() can bring up a card that
 * is put in later.  Called from the boot thread after a failed attach; the
 * controller is not touched.  Returns 0, EINVAL for a description without
 * registers or a clock, EBUSY for a unit that is taken or outside the table,
 * or the errno of the lock's preparation.
 */
int drv_dw_mmc_attach_empty(const struct drv_dw_mmc_config *config);

/*
 * Brings up the card in the slot of an attached unit as a new disk; the disk
 * the unit published before must have been destroyed.
 */
int drv_dw_mmc_reattach(unsigned unit, struct disk **disk);

/*
 * Asks whether the card the unit published is still in: 0, ENXIO when it is
 * gone for good and every later request fails, or ENODEV.
 */
int drv_dw_mmc_check(unsigned unit);
int drv_dw_mmc_card_info(unsigned unit, struct drv_dw_mmc_card *card);

#endif
