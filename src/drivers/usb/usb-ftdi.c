/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The FTDI USB serial adapter driver: it binds to the adapter's
 * interface, readies the chip, and hands the UART to the common part of
 * the USB serial drivers.
 *
 * The chip driver here knows the control requests that set the speed,
 * the line, the modem lines and the break, and how the chip frames what it
 * sends: every packet of a bulk IN transfer begins with two status bytes.
 * Everything else (the transfers, the worker thread, the queue of
 * received bytes, the terminal) belongs to <drivers/usb/usb-serial.h>.
 *
 * A chip with several UARTs has one interface for each; the common part
 * makes each interface a port of its own, and the channel in every
 * request's wIndex tells the chip which UART is meant.
 */

#include <drivers/usb/usb-ftdi.h>
#include <drivers/usb/usb-serial.h>
#include <drivers/usb/usb-serial-ids.h>
#include <drivers/usb/usb.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/tty.h>
#include <uapi/errno.h>

/* How well the driver fits an interface it can serve; the core takes the highest. */
#define USB_FTDI_MATCH_SCORE		100

/* The time the latency timer's read is given, in milliseconds. */
#define USB_FTDI_LATENCY_READ_MS	100U

/* The bytes of a device string that are read (the longest JTAG name is shorter), with the NUL. */
#define USB_FTDI_STRING_MAX		64U

/* The bytes of the detail the terminal's log line carries, with the NUL (the terminal cuts it at 47). */
#define USB_FTDI_DETAIL_MAX		48U

/* The bytes the chip answers a modem status request with. */
#define USB_FTDI_MODEM_STATUS_SIZE	2U

/* How often the drain asks the chip whether the transmitter is empty, in milliseconds. */
#define USB_FTDI_DRAIN_POLL_MS		5U

/*
 * The vendor and product of a device whose interface 0 may be the JTAG
 * port of a board: only such a device has its strings read.
 */
#define USB_FTDI_JTAG_VENDOR		0x0403U
#define USB_FTDI_JTAG_PRODUCT		0x6010U

/* The first channel's letter, for the log. */
#define USB_FTDI_CHANNEL_LETTER		'A'

/*
 * One interface's chip.
 *
 * Allocated at the attach and freed by the detach that the common part
 * accepts.  The sleeping operations of the terminal (open, close, the
 * line, the modem lines, the break, the drain) run one at a time and are
 * the only ones that change line and break_on; the parser reads only
 * packet_size, which does not change.
 */
struct usb_ftdi {
	/* The common part's port, from the attach to the detach. */
	struct drv_usb_serial_port *port;

	/* The device, for the control transfers. */
	struct drv_usb_device *device;

	/* The chip. */
	enum drv_ftdi_type type;
	const struct drv_ftdi_type_info *info;

	/* The channel in wIndex: 0 for the single-UART chips of the first generations, 1 for the first UART of the others. */
	unsigned channel;

	/* The bytes of one packet of a bulk IN transfer. */
	size_t packet_size;

	/* The line as the chip has it now. */
	struct tty_line_settings line;

	/* Nonzero while a break is held. */
	unsigned break_on;
};

static int usb_ftdi_match(struct drv_usb_interface *interface, const struct drv_usb_id *id);
static int usb_ftdi_attach(struct drv_usb_interface *interface, const struct drv_usb_id *id);
static int usb_ftdi_detach(struct drv_usb_interface *interface, unsigned flags);
static struct drv_usb_endpoint *usb_ftdi_find_bulk(struct drv_usb_interface *interface, int input);
static int usb_ftdi_control_out(struct drv_usb_device *device, uint8_t request, uint16_t value, uint16_t index);
static int usb_ftdi_latency_readable(struct drv_usb_device *device);
static int usb_ftdi_detect(struct drv_usb_device *device, const struct drv_usb_device_descriptor *descriptor, enum drv_ftdi_type *type);
static int usb_ftdi_excluded(struct drv_usb_device *device, const struct drv_usb_device_descriptor *descriptor, unsigned interface_number);
static void usb_ftdi_describe(struct usb_ftdi *ftdi, char *detail, size_t capacity);
static int usb_ftdi_send_data(struct usb_ftdi *ftdi, const struct tty_line_settings *line, unsigned break_on);
static unsigned usb_ftdi_apply(struct usb_ftdi *ftdi, const struct tty_line_settings *wanted, unsigned items, int *failed);
static int usb_ftdi_open(struct drv_usb_serial_port *port, const struct tty_line_settings *settings, struct tty_line_settings *actual);
static void usb_ftdi_close(struct drv_usb_serial_port *port);
static unsigned usb_ftdi_set_line(struct drv_usb_serial_port *port, const struct tty_line_settings *wanted, unsigned items, struct tty_line_settings *actual);
static int usb_ftdi_set_modem(struct drv_usb_serial_port *port, unsigned lines);
static int usb_ftdi_set_break(struct drv_usb_serial_port *port, int on);
static int usb_ftdi_drain(struct drv_usb_serial_port *port, unsigned milliseconds);
static void usb_ftdi_input(struct drv_usb_serial_port *port, const uint8_t *data, size_t length);
static void usb_ftdi_input_data(struct drv_usb_serial_port *port, const struct drv_ftdi_packet *packet);

/*
 * The driver, registered once at boot.
 *
 * The table of the adapters it takes is another file's data and its
 * length is not a constant, so register fills ids and id_count in.
 */
static struct drv_usb_driver usb_ftdi_driver = {
	.name = "usb-ftdi",
	.match = usb_ftdi_match,
	.attach = usb_ftdi_attach,
	.detach = usb_ftdi_detach
};

/*
 * What the common part calls for an FTDI port.
 *
 * The chip has no interrupt endpoint to parse: its modem lines come in
 * the status bytes of the bulk IN packets.
 */
static const struct drv_usb_serial_chip usb_ftdi_chip = {
	.open = usb_ftdi_open,
	.close = usb_ftdi_close,
	.set_line = usb_ftdi_set_line,
	.set_modem = usb_ftdi_set_modem,
	.set_break = usb_ftdi_set_break,
	.drain = usb_ftdi_drain,
	.input = usb_ftdi_input,
	.interrupt = NULL
};

/*
 * Registers the FTDI driver with the USB core.
 *
 * The core matches it against every interface from now on.
 */
int
drv_usb_ftdi_driver_register(
	void)
{
	int error;

	/* Gives the driver the adapters it takes. */
	usb_ftdi_driver.ids = drv_ftdi_ids;
	usb_ftdi_driver.id_count = drv_ftdi_id_count;

	/* Offers the driver to the core. */
	error = drv_usb_driver_register(&usb_ftdi_driver);
	if (error != 0)
		return error;

	/* Succeeded: the driver is registered. */
	return 0;
}

/*
 * Tells how well the driver fits an interface.
 *
 * It takes a listed adapter whose host controller can run several
 * transfers at once and whose interface has a bulk IN and a bulk OUT
 * endpoint.  Whether the interface is a JTAG port is not asked here: that
 * needs the device's strings, a control transfer, which a match must not
 * make.
 */
static int
usb_ftdi_match(
	struct drv_usb_interface *interface,
	const struct drv_usb_id *id)
{
	const struct drv_usb_device_descriptor *descriptor;
	const struct drv_usb_id *entry;
	struct drv_usb_device *device;
	struct drv_usb_endpoint *bulk_in;
	struct drv_usb_endpoint *bulk_out;
	unsigned capabilities;

	/* The device and what it says it is. */
	(void)id;
	device = drv_usb_interface_device(interface);
	descriptor = drv_usb_device_descriptor(device);

	/* Refuses a vendor and product that the table does not list. */
	entry = drv_usb_serial_id_find(drv_ftdi_ids, drv_ftdi_id_count, descriptor->vendor, descriptor->product);
	if (entry == NULL)
		return 0;

	/* Refuses a host controller that cannot run the bulk and control transfers together. */
	capabilities = drv_usb_device_hcd_capabilities(device);
	if ((capabilities & DRV_USB_HCD_CAP_CONCURRENT_URBS) == 0U)
		return 0;

	/* Refuses an interface without a bulk IN endpoint. */
	bulk_in = usb_ftdi_find_bulk(interface, 1);
	if (bulk_in == NULL)
		return 0;

	/* Refuses an interface without a bulk OUT endpoint. */
	bulk_out = usb_ftdi_find_bulk(interface, 0);
	if (bulk_out == NULL)
		return 0;

	/* This driver takes it. */
	return USB_FTDI_MATCH_SCORE;
}

/*
 * Binds an interface: tells the chip, makes the UART a terminal.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_port_probe (the order: the chip's type from the descriptor, the
 * channel from the interface, then the latency timer) and
 * ftdi_set_max_packet_size (the packet size from the bulk IN endpoint).
 */
static int
usb_ftdi_attach(
	struct drv_usb_interface *interface,
	const struct drv_usb_id *id)
{
	const struct drv_usb_device_descriptor *descriptor;
	struct drv_usb_serial_config config;
	struct drv_usb_device *device;
	struct drv_usb_endpoint *bulk_in;
	struct drv_usb_endpoint *bulk_out;
	struct tty_port_description description;
	const struct drv_ftdi_type_info *info;
	struct usb_ftdi *ftdi;
	enum drv_ftdi_type type;
	char detail[USB_FTDI_DETAIL_MAX];
	uint16_t endpoint_packet;
	size_t packet_size;
	size_t in_size;
	unsigned interface_number;
	unsigned channel;
	int excluded;
	int error;

	/* The device, what it says it is, and which of its interfaces this is. */
	(void)id;
	device = drv_usb_interface_device(interface);
	descriptor = drv_usb_device_descriptor(device);
	interface_number = drv_usb_interface_number(interface);

	/* The bulk endpoints the data goes over. */
	bulk_in = usb_ftdi_find_bulk(interface, 1);
	bulk_out = usb_ftdi_find_bulk(interface, 0);
	if (bulk_in == NULL || bulk_out == NULL)
		return ENODEV;

	/* Tells which chip it is. */
	error = usb_ftdi_detect(device, descriptor, &type);
	if (error != 0)
		return error;

	/* The chip's abilities and the channel of this interface. */
	info = drv_ftdi_type_info(type);
	if (info == NULL)
		return ENODEV;
	channel = drv_ftdi_channel(type, interface_number);

	/* Leaves a JTAG port of a board alone. */
	excluded = usb_ftdi_excluded(device, descriptor, interface_number);
	if (excluded != 0) {
		kern_logf_debug(KERN_LOG_CLASS_USB, "usb-ftdi: JTAG port, not a serial port\n");
		return ENODEV;
	}

	/*
	 * Sets the latency timer to the chip's own default, so received bytes
	 * reach the host within that time; a chip that refuses keeps the
	 * timer it has.
	 *
	 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
	 * write_latency_timer (the request, the value, the channel in wIndex).
	 */
	if (info->latency != 0U)
		(void)usb_ftdi_control_out(device, DRV_FTDI_REQUEST_SET_LATENCY, (uint16_t)DRV_FTDI_LATENCY_MS, (uint16_t)channel);

	/* The packets of a bulk IN transfer are as long as the endpoint's packet, and a transfer holds a whole number of them. */
	endpoint_packet = drv_usb_endpoint_max_packet_size(bulk_in);
	packet_size = drv_ftdi_packet_size(endpoint_packet);
	in_size = (DRV_USB_SERIAL_IN_MAX / packet_size) * packet_size;
	if (in_size == 0U)
		return ENODEV;

	/* The chip's record. */
	ftdi = kern_malloc(sizeof(*ftdi));
	if (ftdi == NULL)
		return ENOMEM;

	/* Starts the record with the line the chip has after a reset: 8 bits, no parity, one stop bit. */
	kern_memset(ftdi, 0, sizeof(*ftdi));
	ftdi->device = device;
	ftdi->type = type;
	ftdi->info = info;
	ftdi->channel = channel;
	ftdi->packet_size = packet_size;
	ftdi->line.char_bits = 8U;
	ftdi->line.stop_bits = 1U;
	ftdi->line.parity = TTY_LINE_PARITY_NONE;
	ftdi->line.baud = 0U;
	ftdi->line.flow = TTY_LINE_FLOW_NONE;

	/* What the terminal's log line says about the port. */
	usb_ftdi_describe(ftdi, detail, sizeof(detail));

	/* Describes the port to the common part, which hands it to the terminal. */
	kern_memset(&description, 0, sizeof(description));
	description.driver = "usb-ftdi";
	description.detail = detail;
	description.baud_min = DRV_FTDI_BAUD_MIN;
	description.baud_max = info->baud_max;
	description.capabilities = TTY_PORT_CAN_BREAK | TTY_PORT_CAN_RTSCTS;

	/* Gives the interface the record before the port exists, so a failed attach has nothing left over. */
	error = drv_usb_interface_set_driver_data(interface, ftdi);
	if (error != 0) {
		kern_free(ftdi);
		return error;
	}

	/* What the common part makes the UART from. */
	kern_memset(&config, 0, sizeof(config));
	config.chip = &usb_ftdi_chip;
	config.chip_data = ftdi;
	config.bulk_in = bulk_in;
	config.bulk_out = bulk_out;
	config.interrupt_in = NULL;
	config.in_size = in_size;
	config.description = description;

	/* Makes the UART a terminal. */
	error = drv_usb_serial_attach(interface, &config, &ftdi->port);
	if (error != 0) {
		(void)drv_usb_interface_set_driver_data(interface, NULL);
		kern_free(ftdi);
		return error;
	}

	/* Succeeded: the UART is a terminal. */
	return 0;
}

/*
 * Lets go of an interface: takes the terminal away and frees the record.
 *
 * The common part refuses (EBUSY) while a transfer has not ended; the
 * record then stays for the core's next call.
 */
static int
usb_ftdi_detach(
	struct drv_usb_interface *interface,
	unsigned flags)
{
	struct usb_ftdi *ftdi;
	int error;

	/* The record the interface had; none when the attach never got that far. */
	(void)flags;
	ftdi = drv_usb_interface_driver_data(interface);
	if (ftdi == NULL)
		return 0;

	/* Takes the port away from the terminal and the transfers. */
	if (ftdi->port != NULL) {
		error = drv_usb_serial_detach(ftdi->port);
		if (error != 0)
			return error;
		ftdi->port = NULL;
	}

	/* Gives the interface and the record up. */
	(void)drv_usb_interface_set_driver_data(interface, NULL);
	kern_free(ftdi);

	/* Succeeded: the interface is free. */
	return 0;
}

/* Finds the first bulk endpoint of an interface in the given direction (nonzero for IN). */
static struct drv_usb_endpoint *
usb_ftdi_find_bulk(
	struct drv_usb_interface *interface,
	int input)
{
	struct drv_usb_endpoint *endpoint;
	enum drv_usb_transfer_type type;
	unsigned count;
	unsigned index;
	bool endpoint_input;

	/* Looks at each endpoint of the interface in turn. */
	count = drv_usb_interface_endpoint_count(interface);
	for (index = 0U;
	     index < count;
	     index++) {
		endpoint = drv_usb_interface_endpoint(interface, index);
		if (endpoint == NULL)
			continue;

		/* A bulk endpoint, and no other kind. */
		type = drv_usb_endpoint_type(endpoint);
		if (type != DRV_USB_TRANSFER_BULK)
			continue;

		/* One that runs in the wanted direction. */
		endpoint_input = drv_usb_endpoint_is_input(endpoint);
		if (input != 0 && !endpoint_input)
			continue;
		if (input == 0 && endpoint_input)
			continue;

		/* Succeeded: this is the endpoint. */
		return endpoint;
	}

	/* None of them is. */
	return NULL;
}

/* Sends a vendor request that writes the chip (no data stage); 0, or the error of the transfer. */
static int
usb_ftdi_control_out(
	struct drv_usb_device *device,
	uint8_t request,
	uint16_t value,
	uint16_t index)
{
	size_t actual;
	int error;

	/* The request goes to the device with no data after it. */
	actual = 0U;
	error = drv_usb_control(device, DRV_FTDI_REQUEST_OUT_TYPE, request, value, index, NULL, 0U, DRV_USB_SERIAL_CONTROL_MS, &actual);
	if (error != 0)
		return error;

	/* Succeeded: the chip took the request. */
	return 0;
}

/*
 * Asks whether the chip answers a read of its latency timer.
 *
 * Returns 1 when it does and 0 when it does not.
 */
static int
usb_ftdi_latency_readable(
	struct drv_usb_device *device)
{
	uint8_t latency;
	size_t actual;
	int error;

	/* Reads the timer; the channel is 0 because only the first generations are asked. */
	latency = 0U;
	actual = 0U;
	error = drv_usb_control(device, DRV_FTDI_REQUEST_IN_TYPE, DRV_FTDI_REQUEST_GET_LATENCY, 0U, 0U, &latency, 1U, USB_FTDI_LATENCY_READ_MS, &actual);
	if (error != 0)
		return 0;

	/* A short answer is no answer. */
	if (actual < 1U)
		return 0;

	/* Succeeded: the timer is readable. */
	return 1;
}

/*
 * Tells which chip the device holds.
 *
 * A chip that reports the release of the oldest generations and has no
 * serial number is told from its successor by whether it answers the
 * latency timer's read.  A release the driver does not serve is logged.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_determine_type and read_latency_timer (the release of each chip,
 * and the read that tells the two oldest chips apart).
 */
static int
usb_ftdi_detect(
	struct drv_usb_device *device,
	const struct drv_usb_device_descriptor *descriptor,
	enum drv_ftdi_type *type)
{
	uint16_t release;
	uint8_t serial_string;
	int readable;
	int error;

	/* What the descriptor says; no read of the timer is made unless it is needed. */
	release = descriptor->device_release;
	serial_string = descriptor->serial_string;

	/* First asks without the timer's answer. */
	error = drv_ftdi_classify(release, serial_string, -1, type);
	if (error == EAGAIN) {
		/* The release is ambiguous: reads the timer and asks again. */
		readable = usb_ftdi_latency_readable(device);
		error = drv_ftdi_classify(release, serial_string, readable, type);
	}

	/* A release the driver does not serve. */
	if (error != 0) {
		kern_logf("usb-ftdi: bcdDevice 0x%04x is not a chip this driver serves\n", (unsigned)release);
		return ENODEV;
	}

	/* Succeeded: the chip's type. */
	return 0;
}

/*
 * Tells whether the interface is the JTAG port of a board and not a serial port.
 *
 * Only interface 0 of a device with the number that boards of this kind
 * share is a candidate; its two strings are read (the language is the
 * device's first) and judged by drv_ftdi_interface_excluded().  Any other
 * interface is not asked about.  Returns 1 for a JTAG port and 0 for a
 * serial port.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_8u2232c_probe (which interface is looked at, and that the
 * strings decide).
 */
static int
usb_ftdi_excluded(
	struct drv_usb_device *device,
	const struct drv_usb_device_descriptor *descriptor,
	unsigned interface_number)
{
	char manufacturer_text[USB_FTDI_STRING_MAX];
	char product_text[USB_FTDI_STRING_MAX];
	const char *manufacturer;
	const char *product_name;
	uint16_t vendor;
	uint16_t product;
	int excluded;
	int error;

	/* Only interface 0 of a device with the shared number is a candidate. */
	vendor = descriptor->vendor;
	product = descriptor->product;
	if (vendor != USB_FTDI_JTAG_VENDOR)
		return 0;
	if (product != USB_FTDI_JTAG_PRODUCT)
		return 0;
	if (interface_number != 0U)
		return 0;

	/* Reads the manufacturer's name; a device with none, or a read that fails, has no name to judge. */
	manufacturer = NULL;
	if (descriptor->manufacturer_string != 0U) {
		error = drv_usb_device_get_string(device, descriptor->manufacturer_string, 0U, manufacturer_text, sizeof(manufacturer_text));
		if (error == 0)
			manufacturer = manufacturer_text;
	}

	/* Reads the product's name in the same way. */
	product_name = NULL;
	if (descriptor->product_string != 0U) {
		error = drv_usb_device_get_string(device, descriptor->product_string, 0U, product_text, sizeof(product_text));
		if (error == 0)
			product_name = product_text;
	}

	/* Judges the two names. */
	excluded = drv_ftdi_interface_excluded(vendor, product, interface_number, manufacturer, product_name);

	/* Succeeded: whether the interface is a JTAG port. */
	return excluded;
}

/* Writes the terminal's description of the port: the chip, its channel and where it is plugged in. */
static void
usb_ftdi_describe(
	struct usb_ftdi *ftdi,
	char *detail,
	size_t capacity)
{
	struct drv_usb_bus *bus;
	unsigned bus_number;
	unsigned port_number;
	char letter;

	/* Where the device is plugged in. */
	bus = drv_usb_device_bus(ftdi->device);
	bus_number = drv_usb_bus_number(bus);
	port_number = drv_usb_device_port(ftdi->device);

	/* A chip of one UART with no channel number does not name one; the others name their channel, the first being A. */
	if (ftdi->channel == 0U) {
		kern_snprintf(detail, capacity, "%s at usb%u port %u", ftdi->info->name, bus_number, port_number);
	} else {
		letter = (char)(USB_FTDI_CHANNEL_LETTER + (int)ftdi->channel - 1);
		kern_snprintf(detail, capacity, "%s channel %c at usb%u port %u", ftdi->info->name, letter, bus_number, port_number);
	}
}

/* Sends the line's data format and the break to the chip; 0, or the error. */
static int
usb_ftdi_send_data(
	struct usb_ftdi *ftdi,
	const struct tty_line_settings *line,
	unsigned break_on)
{
	uint16_t value;
	int error;

	/* Codes the bits, parity, stop bits and break for the request. */
	error = drv_ftdi_data_value(line, (int)break_on, &value);
	if (error != 0)
		return error;

	/* Sends the data format. */
	error = usb_ftdi_control_out(ftdi->device, DRV_FTDI_REQUEST_SET_DATA, value, (uint16_t)ftdi->channel);
	if (error != 0)
		return error;

	/* Succeeded: the chip has the data format. */
	return 0;
}

/*
 * Changes the items of the line that the chip takes and sends them.
 *
 * Returns the TTY_LINE_ITEM_ bits that were changed; *failed is set to 1
 * when a request did not reach the chip.  An item the chip cannot take
 * (a speed outside its range, a character size it lacks) is left as it
 * was and is not a failure.  The three items of the data format go out in
 * one request: the taken ones are joined with the others as they stand.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_set_termios and change_speed (the speed, the data format and the
 * flow control are three requests).
 */
static unsigned
usb_ftdi_apply(
	struct usb_ftdi *ftdi,
	const struct tty_line_settings *wanted,
	unsigned items,
	int *failed)
{
	struct tty_line_settings trial;
	struct tty_line_settings probe;
	enum tty_line_flow flow;
	unsigned changed;
	unsigned accepted;
	uint16_t value;
	uint16_t index;
	uint32_t actual_baud;
	int error;

	/* Nothing is changed yet. */
	changed = 0U;

	/* The speed: a request that the chip's divisor can make within its tolerance. */
	if ((items & TTY_LINE_ITEM_BAUD) != 0U) {
		error = drv_ftdi_baud_request(ftdi->type, ftdi->channel, wanted->baud, &value, &index, &actual_baud);
		if (error == 0) {
			error = usb_ftdi_control_out(ftdi->device, DRV_FTDI_REQUEST_SET_BAUD, value, index);
			if (error == 0) {
				ftdi->line.baud = wanted->baud;
				changed |= TTY_LINE_ITEM_BAUD;
			} else {
				*failed = 1;
			}
		}
	}

	/* The data format: takes each wanted item that the chip can code, one at a time, so a bad one does not hold back the others. */
	trial = ftdi->line;
	accepted = 0U;
	if ((items & TTY_LINE_ITEM_CHAR_BITS) != 0U) {
		probe = ftdi->line;
		probe.char_bits = wanted->char_bits;
		error = drv_ftdi_data_value(&probe, 0, &value);
		if (error == 0) {
			trial.char_bits = wanted->char_bits;
			accepted |= TTY_LINE_ITEM_CHAR_BITS;
		}
	}
	if ((items & TTY_LINE_ITEM_STOP_BITS) != 0U) {
		probe = ftdi->line;
		probe.stop_bits = wanted->stop_bits;
		error = drv_ftdi_data_value(&probe, 0, &value);
		if (error == 0) {
			trial.stop_bits = wanted->stop_bits;
			accepted |= TTY_LINE_ITEM_STOP_BITS;
		}
	}
	if ((items & TTY_LINE_ITEM_PARITY) != 0U) {
		probe = ftdi->line;
		probe.parity = wanted->parity;
		error = drv_ftdi_data_value(&probe, 0, &value);
		if (error == 0) {
			trial.parity = wanted->parity;
			accepted |= TTY_LINE_ITEM_PARITY;
		}
	}

	/* Sends the data format once when any of its items was taken. */
	if (accepted != 0U) {
		error = usb_ftdi_send_data(ftdi, &trial, ftdi->break_on);
		if (error == 0) {
			ftdi->line.char_bits = trial.char_bits;
			ftdi->line.stop_bits = trial.stop_bits;
			ftdi->line.parity = trial.parity;
			changed |= accepted;
		} else {
			*failed = 1;
		}
	}

	/* The hardware flow control: RTS/CTS, or none for anything else. */
	if ((items & TTY_LINE_ITEM_FLOW) != 0U) {
		flow = TTY_LINE_FLOW_NONE;
		if (wanted->flow == TTY_LINE_FLOW_RTSCTS)
			flow = TTY_LINE_FLOW_RTSCTS;
		index = drv_ftdi_flow_index(flow, ftdi->channel);
		error = usb_ftdi_control_out(ftdi->device, DRV_FTDI_REQUEST_SET_FLOW, 0U, index);
		if (error == 0) {
			ftdi->line.flow = flow;
			changed |= TTY_LINE_ITEM_FLOW;
		} else {
			*failed = 1;
		}
	}

	/* Succeeded: the items the chip took. */
	return changed;
}

/*
 * Readies the chip on the first open: resets the UART and gives it the line.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_open (the reset of the channel before the line is set) and
 * ftdi_set_termios.
 */
static int
usb_ftdi_open(
	struct drv_usb_serial_port *port,
	const struct tty_line_settings *settings,
	struct tty_line_settings *actual)
{
	struct usb_ftdi *ftdi;
	unsigned all_items;
	int failed;
	int error;

	/* The chip of this port. */
	ftdi = drv_usb_serial_chip_data(port);

	/* Resets the channel's UART and its buffers; a break held before is gone. */
	error = usb_ftdi_control_out(ftdi->device, DRV_FTDI_REQUEST_RESET, DRV_FTDI_RESET_ALL, (uint16_t)ftdi->channel);
	if (error != 0)
		return EIO;
	ftdi->break_on = 0U;

	/* Gives the chip every item of the line. */
	all_items = TTY_LINE_ITEM_CHAR_BITS | TTY_LINE_ITEM_STOP_BITS | TTY_LINE_ITEM_PARITY | TTY_LINE_ITEM_BAUD | TTY_LINE_ITEM_FLOW;
	failed = 0;
	(void)usb_ftdi_apply(ftdi, settings, all_items, &failed);
	if (failed != 0)
		return EIO;

	/* Reports the line as the chip now has it. */
	*actual = ftdi->line;

	/* Succeeded: the chip is ready. */
	return 0;
}

/*
 * Quiets the chip after the last close: turns the hardware flow control off.
 *
 * The terminal drops DTR and RTS when the hang-up asks it to; with the
 * flow control still on, the chip would wait for CTS before it let the
 * lines go.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_dtr_rts (the flow control is cleared as the lines are dropped).
 */
static void
usb_ftdi_close(
	struct drv_usb_serial_port *port)
{
	struct usb_ftdi *ftdi;
	uint16_t index;
	int error;

	/* The chip of this port. */
	ftdi = drv_usb_serial_chip_data(port);

	/* Turns the flow control off. */
	index = drv_ftdi_flow_index(TTY_LINE_FLOW_NONE, ftdi->channel);
	error = usb_ftdi_control_out(ftdi->device, DRV_FTDI_REQUEST_SET_FLOW, 0U, index);
	if (error == 0)
		ftdi->line.flow = TTY_LINE_FLOW_NONE;
}

/* Changes the items of the line the terminal asks for and reports every item as the chip has it. */
static unsigned
usb_ftdi_set_line(
	struct drv_usb_serial_port *port,
	const struct tty_line_settings *wanted,
	unsigned items,
	struct tty_line_settings *actual)
{
	struct usb_ftdi *ftdi;
	unsigned changed;
	int failed;

	/* The chip of this port. */
	ftdi = drv_usb_serial_chip_data(port);

	/* Sends what the chip takes; a request that does not reach it leaves its item as it was. */
	failed = 0;
	changed = usb_ftdi_apply(ftdi, wanted, items, &failed);

	/* Reports every item as the chip has it now. */
	*actual = ftdi->line;

	/* Succeeded: the items that changed. */
	return changed;
}

/*
 * Drives DTR and RTS to the given lines, both in one request.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * update_mctrl (one modem control request writes both lines, with the
 * channel in wIndex).
 */
static int
usb_ftdi_set_modem(
	struct drv_usb_serial_port *port,
	unsigned lines)
{
	struct usb_ftdi *ftdi;
	uint16_t value;
	int error;

	/* The chip of this port. */
	ftdi = drv_usb_serial_chip_data(port);

	/* Codes the lines and sends them. */
	value = drv_ftdi_modem_value(lines);
	error = usb_ftdi_control_out(ftdi->device, DRV_FTDI_REQUEST_MODEM_CONTROL, value, (uint16_t)ftdi->channel);
	if (error != 0)
		return EIO;

	/* Succeeded: the lines are driven. */
	return 0;
}

/*
 * Starts or ends a break: sends the data format again with the break bit.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_break_ctl (the break is a bit of the data format request, sent
 * with the line as it stands).
 */
static int
usb_ftdi_set_break(
	struct drv_usb_serial_port *port,
	int on)
{
	struct usb_ftdi *ftdi;
	unsigned break_on;
	int error;

	/* The chip of this port. */
	ftdi = drv_usb_serial_chip_data(port);

	/* Sends the line with the break bit as asked. */
	break_on = 0U;
	if (on != 0)
		break_on = 1U;
	error = usb_ftdi_send_data(ftdi, &ftdi->line, break_on);
	if (error != 0)
		return EIO;

	/* The chip holds the break from now on, or has let it go. */
	ftdi->break_on = break_on;

	/* Succeeded: the break is as asked. */
	return 0;
}

/*
 * Waits until the chip's transmitter has sent what it holds.
 *
 * Asks the chip's status every few milliseconds and looks at the
 * transmitter-empty bit of its second byte, for at most the given time.
 * Returns 0, or ETIMEDOUT when the time ran out or the chip did not
 * answer.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_get_modem_status (the request and the two bytes it answers with).
 */
static int
usb_ftdi_drain(
	struct drv_usb_serial_port *port,
	unsigned milliseconds)
{
	uint8_t status[USB_FTDI_MODEM_STATUS_SIZE];
	struct usb_ftdi *ftdi;
	unsigned remaining;
	unsigned step;
	size_t actual;
	int outcome;
	int asking;
	int error;

	/* The chip of this port. */
	ftdi = drv_usb_serial_chip_data(port);

	/* Asks until the transmitter is empty, the chip is silent or the time is out; the time runs out unless an answer says otherwise. */
	remaining = milliseconds;
	outcome = ETIMEDOUT;
	asking = 1;
	while (asking != 0) {
		/* The chip's status: byte 0 holds the modem lines, byte 1 the line status. */
		kern_memset(status, 0, sizeof(status));
		actual = 0U;
		error = drv_usb_control(ftdi->device, DRV_FTDI_REQUEST_IN_TYPE, DRV_FTDI_REQUEST_GET_MODEM_STATUS, 0U, (uint16_t)ftdi->channel, status, sizeof(status), DRV_USB_SERIAL_CONTROL_MS, &actual);

		/* A chip that does not answer, or answers short, has not shown that it is empty. */
		if (error != 0 || actual < sizeof(status)) {
			asking = 0;
		} else if ((status[1] & DRV_FTDI_LINE_TRANSMITTER_EMPTY) != 0U) {
			/* Everything sent: the transmitter is empty. */
			outcome = 0;
			asking = 0;
		} else if (remaining == 0U) {
			/* The time is out with the transmitter not yet empty. */
			asking = 0;
		} else {
			/* Waits a few milliseconds before asking again, never past the time given. */
			step = USB_FTDI_DRAIN_POLL_MS;
			if (remaining < step)
				step = remaining;
			drv_usb_serial_sleep(step);
			remaining -= step;
		}
	}

	/* Reports whether the transmitter emptied in time. */
	if (outcome != 0)
		return outcome;

	/* Succeeded: the transmitter is empty. */
	return 0;
}

/*
 * Parses one completed bulk IN transfer: its packets, each with two status bytes and data.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_process_read_urb (the transfer is cut into packets of the
 * endpoint's size and each carries its status).
 */
static void
usb_ftdi_input(
	struct drv_usb_serial_port *port,
	const uint8_t *data,
	size_t length)
{
	struct drv_ftdi_packet packet;
	struct usb_ftdi *ftdi;
	size_t offset;
	unsigned lines;
	int more;

	/* The chip of this port. */
	ftdi = drv_usb_serial_chip_data(port);

	/* Takes the packets of the transfer one by one, from the start. */
	offset = 0U;
	more = drv_ftdi_packet_next(data, length, ftdi->packet_size, &offset, &packet);
	while (more != 0) {
		/* The modem lines every packet reports. */
		lines = drv_ftdi_status_lines(packet.modem);
		drv_usb_serial_status(port, lines);

		/* Hands the data of the packet on, with the errors the line status gives its bytes. */
		if (packet.length != 0U)
			usb_ftdi_input_data(port, &packet);

		more = drv_ftdi_packet_next(data, length, ftdi->packet_size, &offset, &packet);
	}
}

/* Hands the data bytes of one packet to the common part, in runs of bytes that share an error. */
static void
usb_ftdi_input_data(
	struct drv_usb_serial_port *port,
	const struct drv_ftdi_packet *packet)
{
	enum tty_line_error run_error;
	enum tty_line_error error;
	size_t run_start;
	size_t index;

	/* The first byte opens the first run. */
	run_start = 0U;
	run_error = drv_ftdi_byte_error(packet->line, 0U, packet->length, packet->data[0]);

	/* Closes a run where the error changes and opens the next. */
	for (index = 1U;
	     index < packet->length;
	     index++) {
		error = drv_ftdi_byte_error(packet->line, index, packet->length, packet->data[index]);
		if (error != run_error) {
			drv_usb_serial_input(port, packet->data + run_start, index - run_start, run_error);
			run_start = index;
			run_error = error;
		}
	}

	/* Hands on the last run. */
	drv_usb_serial_input(port, packet->data + run_start, packet->length - run_start, run_error);
}
