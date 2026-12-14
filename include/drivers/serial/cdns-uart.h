/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The receiving side and the polled sending side of a Cadence UART, the
 * Zynq-7000's.
 *
 * The hardware layer has already set the line up; this driver leaves that
 * alone, takes what the line receives, by interrupt, for whoever started
 * it, and sends the console's bytes by polling.
 */

#ifndef KERN_DRIVERS_SERIAL_CDNS_UART_H
#define KERN_DRIVERS_SERIAL_CDNS_UART_H

#include <stdbool.h>
#include <stdint.h>

/* Receives one byte the line delivered; called in interrupt context. */
typedef void (*drv_cdns_uart_receive_t)(uint8_t byte);

/*
 * One UART at an address and interrupt its board knows.
 *
 * The caller owns it and keeps it for the life of the system once input is
 * started or bytes are sent, because the interrupt handler and the senders
 * read it.  drv_cdns_uart_attach() fills every field but receive and
 * input_started, which drv_cdns_uart_start_input() sets once.  output_lock
 * is nonzero while one processor sends a byte; zero is free.
 */
struct drv_cdns_uart {
	uint64_t physical;
	uintptr_t base;
	int irq;
	drv_cdns_uart_receive_t receive;
	bool input_started;
	unsigned output_lock;
};

/*
 * Maps the registers of the UART at physical, which raises the GIC
 * interrupt irq, with its interrupts off.
 *
 * Returns 0 or an errno.
 */
int drv_cdns_uart_attach(struct drv_cdns_uart *port, uint64_t physical, int irq);

/*
 * Starts taking received bytes by interrupt and handing them to receive.
 *
 * Bytes the line held before the start are dropped.  Starting twice is
 * refused with EBUSY.  Returns 0 or an errno.
 */
int drv_cdns_uart_start_input(struct drv_cdns_uart *port, drv_cdns_uart_receive_t receive);

/*
 * Sends one byte by polling, with interrupts off and the other processors
 * kept out for a bounded time; the byte is dropped if the transmitter never
 * frees.  Never sleeps, so it may be used from an interrupt and on a fatal
 * stop.
 */
void drv_cdns_uart_putc_polled(struct drv_cdns_uart *port, uint8_t byte);

#endif
