/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a host test of a USB serial driver asks of the fake kernel in
 * usb-serial-host-fake.c.
 *
 * The fake stands behind the closed list of kernel functions of
 * usb-serial-host-test.h and is shared by the tests of usb-serial.c,
 * usb-pl2303.c and usb-ftdi.c.  It is one world at a time: fake_reset()
 * makes it empty, fake_build() puts one adapter in it, and the test then
 * drives the driver and looks at what the driver did through the functions
 * below.  Nothing in it runs by itself: threads are made and never run,
 * transfers end only when the test ends them, and the clock moves only when
 * a driver sleeps.
 *
 * Every entry the fake gives a driver stops the test with a message when a
 * spin lock is held at the call (the drivers must call the terminal, the USB
 * core and the chip driver with no lock held), and when a driver frees a
 * transfer that is still on the bus.
 */

#ifndef TESTS_USB_SERIAL_HOST_FAKE_H
#define TESTS_USB_SERIAL_HOST_FAKE_H

#include <stddef.h>
#include <stdint.h>

#include "usb-serial-host-test.h"

/* The control transfers the fake keeps a record of, at most. */
#define FAKE_CONTROL_MAX		64U

/* The data bytes of one control transfer the fake keeps and answers with, at most. */
#define FAKE_CONTROL_DATA_MAX		64U

/* The events the fake keeps in order, at most. */
#define FAKE_EVENT_MAX			4096U

/* The log lines the fake keeps, at most; each is cut at FAKE_LOG_LINE_MAX - 1 characters. */
#define FAKE_LOG_MAX			64U
#define FAKE_LOG_LINE_MAX		200U

/* The calls of tty_port_input() the fake keeps the details of, at most. */
#define FAKE_INPUT_CALL_MAX		256U

/*
 * What the adapter the fake builds looks like.
 *
 * fake_adapter_default() fills it with a full-speed adapter that has all
 * three endpoints on interface 0: bulk IN 0x81 and bulk OUT 0x02 of 64
 * bytes, interrupt IN 0x83 of 10 bytes, a host controller that runs
 * several transfers at once and queues bulk transfers two deep.
 */
struct fake_adapter {
	/* wMaxPacketSize of the bulk IN endpoint. */
	unsigned in_packet;

	/* wMaxPacketSize of the bulk OUT endpoint. */
	unsigned out_packet;

	/* wMaxPacketSize of the interrupt IN endpoint. */
	unsigned interrupt_packet;

	/* Nonzero for an interrupt IN endpoint, 0 for none. */
	int has_interrupt;

	/* Nonzero puts the interrupt IN endpoint on interface 1 and gives interface 1 no other endpoint. */
	int interrupt_on_second_interface;

	/* DRV_USB_HCD_CAP_ bits the device's host controller reports. */
	unsigned hcd_capabilities;

	/* The deepest bulk queue the host controller grants; 1 grants no queueing. */
	unsigned queue_limit;
};

/* The kinds of event the fake notes, in the order they happen. */
enum fake_event_type {
	FAKE_EVENT_URB_SUBMIT,
	FAKE_EVENT_URB_CANCEL,
	FAKE_EVENT_URB_DRAIN,
	FAKE_EVENT_URB_FREE,
	FAKE_EVENT_CLEAR_HALT,
	FAKE_EVENT_CONTROL,
	FAKE_EVENT_TTY_REGISTER,
	FAKE_EVENT_TTY_WITHDRAW,
	FAKE_EVENT_TTY_RELEASE,
	FAKE_EVENT_TTY_INPUT,
	FAKE_EVENT_TTY_OUTPUT_TAKE,
	FAKE_EVENT_TTY_MODEM_STATUS,
	FAKE_EVENT_THREAD_CREATE,
	FAKE_EVENT_THREAD_START,
	FAKE_EVENT_THREAD_WAIT_EXIT,
	FAKE_EVENT_THREAD_WAIT,
	FAKE_EVENT_CHIP
};

/*
 * One event.
 *
 * value tells which: the endpoint address for a transfer or a halt, the
 * byte count for terminal input and output, the request for a control
 * transfer, and what the test gave to fake_note_chip() for a chip event.
 */
struct fake_event {
	/* What happened. */
	enum fake_event_type type;

	/* The detail described above. */
	unsigned value;
};

/* One control transfer a driver made, as the fake saw it. */
struct fake_control_record {
	/* bmRequestType. */
	uint8_t request_type;

	/* bRequest. */
	uint8_t request;

	/* wValue. */
	uint16_t value;

	/* wIndex. */
	uint16_t index;

	/* wLength: the length the driver asked for. */
	size_t length;

	/* The bytes of an OUT transfer, up to FAKE_CONTROL_DATA_MAX; nothing for an IN transfer. */
	uint8_t data[FAKE_CONTROL_DATA_MAX];

	/* How many bytes of data are valid. */
	size_t data_length;
};

/* One call of tty_port_input(), as the fake saw it. */
struct fake_input_call {
	/* The bytes the driver offered. */
	size_t offered;

	/* The bytes the fake took. */
	size_t taken;

	/* The error the driver gave for them. */
	enum tty_line_error error;
};

/* The world. */

/* Fills adapter with the default adapter described above. */
void fake_adapter_default(struct fake_adapter *adapter);

/* Empties the world: the adapter, the records, the counters, the scripts and the failures to inject. */
void fake_reset(void);

/* Puts the adapter in the world: a device, interfaces 0 and 1 of the active configuration, their endpoints. */
void fake_build(const struct fake_adapter *adapter);

/* The device of the adapter. */
struct drv_usb_device *fake_device(void);

/* Interface 0 or 1 of the adapter. */
struct drv_usb_interface *fake_interface(unsigned number);

/* The bulk IN endpoint (0x81), the bulk OUT endpoint (0x02), and the interrupt IN endpoint (0x83, NULL when the adapter has none). */
struct drv_usb_endpoint *fake_bulk_in(void);
struct drv_usb_endpoint *fake_bulk_out(void);
struct drv_usb_endpoint *fake_interrupt_in(void);

/*
 * Moves an endpoint of the adapter to interface 0 or 1, as a device whose
 * descriptors put the endpoints on other interfaces than the default.  The
 * endpoint leaves the interface it was on, and the interfaces'
 * endpoint counts follow.
 */
void fake_endpoint_move(struct drv_usb_endpoint *endpoint, unsigned number);

/* The device descriptor the driver reads, for the test to fill in. */
struct drv_usb_device_descriptor *fake_device_descriptor(void);

/* Sets the string a descriptor index gives; an index never set fails drv_usb_device_get_string() with EINVAL. */
void fake_string_set(unsigned index, const char *text);

/* How often drv_usb_device_get_string() was called since the reset, and the language_id of the last call. */
unsigned fake_string_reads(void);
unsigned fake_string_last_language(void);

/* Changes the address (bit 7 is the direction), the attributes (bits 0 and 1 are the type: 2 bulk, 3 interrupt) and the wMaxPacketSize of an endpoint of the adapter. */
void fake_endpoint_describe(struct drv_usb_endpoint *endpoint, uint8_t address, uint8_t attributes, unsigned packet);

/* Memory, transfers, threads. */

/* The blocks of kern_malloc() not yet freed. */
unsigned fake_memory_outstanding(void);

/* The transfers allocated and not yet freed. */
unsigned fake_urbs_outstanding(void);

/* The threads made and not yet collected with thread_wait(). */
unsigned fake_threads_outstanding(void);

/* How many allocations (kern_malloc() and drv_usb_urb_alloc()) have been asked for since the reset. */
unsigned fake_allocations(void);

/* Makes the nth next allocation (kern_malloc() or drv_usb_urb_alloc()) fail; 1 is the very next, 0 stops it. */
void fake_fail_allocation(unsigned nth);

/* Makes kthread_create() fail with error until set to 0. */
void fake_thread_create_error(int error);

/* The threads made, started, and waited for with kern_thread_wait_exit() and with thread_wait(). */
unsigned fake_threads_created(void);
unsigned fake_threads_started(void);
unsigned fake_thread_exit_waits(void);
unsigned fake_thread_waits(void);

/* The thread kthread_create() made last (the worker), or NULL. */
struct thread *fake_worker(void);

/* The nth transfer of the endpoint still on the bus, in the order they were submitted, 0 for the first; NULL when there is none.  An endpoint of NULL means any. */
struct drv_usb_urb *fake_urb_pending(struct drv_usb_endpoint *endpoint, unsigned nth);

/* How many transfers of the endpoint are on the bus; an endpoint of NULL counts all of them. */
unsigned fake_urb_pending_count(struct drv_usb_endpoint *endpoint);

/*
 * Ends a transfer that is on the bus: its status is status, length bytes
 * of data are copied into its buffer (at most what the buffer holds) and
 * its actual length is length; a STALL halts the endpoint as the USB core
 * does.  The transfer's callback runs.  Returns the bytes copied.
 */
size_t fake_urb_complete(struct drv_usb_urb *urb, enum drv_usb_urb_status status, const void *data, size_t length);

/* The bytes of a transfer's buffer and the length set up for it, for the test to read what a driver sent. */
const uint8_t *fake_urb_bytes(const struct drv_usb_urb *urb);
size_t fake_urb_length(const struct drv_usb_urb *urb);

/* While keep is nonzero the transfer never retires: drv_usb_urb_drain() times out and the interface's halts cannot be cleared. */
void fake_urb_keep(struct drv_usb_urb *urb, int keep);

/* How many transfers have been submitted to the endpoint since the reset. */
unsigned fake_submit_count(const struct drv_usb_endpoint *endpoint);

/* Makes every submission to the endpoint fail with error (ENODEV, ENOMEM) until set to 0. */
void fake_submit_error(struct drv_usb_endpoint *endpoint, int error);

/* Whether the endpoint is latched halted, and latching it as a stall the driver did not see would. */
int fake_endpoint_halted(const struct drv_usb_endpoint *endpoint);
void fake_endpoint_halt(struct drv_usb_endpoint *endpoint);

/* Makes drv_usb_endpoint_clear_halt() fail with error until set to 0; and counts its calls. */
void fake_clear_halt_error(int error);
unsigned fake_clear_halt_calls(void);

/* Control transfers, claims, registration. */

/*
 * Queues the answer of the next control transfer: its return value, the
 * bytes an IN transfer returns (the rest of the buffer is zero) and its
 * actual length.  The answers are given in the order they were queued; a
 * transfer with none queued returns 0, zeros and its full length.
 */
void fake_control_answer(int error, const void *data, size_t data_length, size_t actual);

/* The control transfers drivers made since the reset, and the nth of them. */
unsigned fake_control_count(void);
const struct fake_control_record *fake_control_at(unsigned index);

/* How often drv_usb_interface_claim() and drv_usb_interface_release() were called, and a failure to inject into the claim. */
unsigned fake_claim_count(void);
unsigned fake_release_count(void);
void fake_claim_error(int error);

/* The driver that was given to drv_usb_driver_register(), or NULL. */
struct drv_usb_driver *fake_registered_driver(void);

/* Time, locks, log, events. */

/* The fake clock in ticks (one a millisecond), and how often a driver yielded. */
uint64_t fake_clock(void);
unsigned fake_yields(void);

/* The spin locks held now; a driver calling out with one held stops the test. */
unsigned fake_locks_held(void);

/* Stops the test with a message naming where when a spin lock is held; for the test's own chip driver to call. */
void fake_check_unlocked(const char *where);

/* The log lines written since the reset, the nth of them, and how many contain the text. */
unsigned fake_log_count(void);
const char *fake_log_line(unsigned index);
unsigned fake_log_find(const char *text);

/* The events since the reset or the last fake_event_clear(), in order. */
unsigned fake_event_count(void);
struct fake_event fake_event_at(unsigned index);
void fake_event_clear(void);

/* How many events of the type happened, and the index of the first one at or after from (FAKE_EVENT_MAX when none). */
unsigned fake_event_total(enum fake_event_type type);
unsigned fake_event_find(enum fake_event_type type, unsigned from);

/* Notes an event of the chip kind, so a test's chip driver can put its calls in the order of the others. */
void fake_note_chip(unsigned value);

/* The terminal. */

/* The operations and the port pointer the driver registered, and how often it registered. */
const struct tty_port_ops *fake_tty_ops(void);
void *fake_tty_port(void);
unsigned fake_tty_registers(void);

/* The description the driver registered, copied. */
const struct tty_port_description *fake_tty_description(void);

/* Makes tty_port_register() fail with error until set to 0. */
void fake_tty_register_error(int error);

/* How often the terminal was withdrawn and released. */
unsigned fake_tty_withdraws(void);
unsigned fake_tty_releases(void);

/* Gives the driver output to take: appends the bytes; how many are left; how often the driver asked for output. */
void fake_tty_output_put(const void *bytes, size_t count);
size_t fake_tty_output_left(void);
unsigned fake_tty_output_takes(void);

/*
 * The room the terminal has for input.  fake_tty_room() sets it to count
 * bytes and, when the driver was offered more than the terminal took, calls
 * the driver's input_room as the terminal would.  Initially the terminal
 * has room for 1 << 30 bytes.
 */
void fake_tty_room(size_t count);
size_t fake_tty_room_now(void);

/*
 * Scripts the next tty_port_input() call: before it takes anything it calls
 * the driver's input_room, as a terminal that gains room while it is
 * deciding would, and the room it has afterwards is room_after.  The call
 * still takes only what it had room for when it was called.
 */
void fake_tty_script_early_room(size_t room_after);

/* As fake_tty_room(), but without telling the driver: the terminal's room changes and nothing is said. */
void fake_tty_room_silent(size_t count);

/*
 * Calls hook(argument) at the end of every kern_thread_sleep_until(), after the clock has
 * moved, so a test can end a transfer while a driver waits; NULL removes it.
 */
void fake_sleep_hook(void (*hook)(void *), void *argument);

/* The bytes tty_port_input() took since the reset, with the error each was given, and how many. */
size_t fake_tty_received_count(void);
const uint8_t *fake_tty_received(void);
const uint8_t *fake_tty_received_errors(void);

/* The calls of tty_port_input(): how many, and the nth (the first FAKE_INPUT_CALL_MAX are kept). */
unsigned fake_tty_input_calls(void);
struct fake_input_call fake_tty_input_call(unsigned index);

/* How often the fake called the driver's input_room. */
unsigned fake_tty_input_room_calls(void);

/* The modem lines last given to tty_port_modem_status() (0 before any call), and how often it was called. */
unsigned fake_tty_modem_last(void);
unsigned fake_tty_modem_calls(void);

#endif
