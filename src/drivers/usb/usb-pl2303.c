/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PL2303 USB serial adapter driver: it binds to the adapter's
 * interface, readies the chip, and hands the UART to the common part of
 * the USB serial drivers.
 *
 * This file keeps what the chip does by control transfers: the startup
 * at the attach, the line coding, the flow control register, the modem
 * lines and the break.  The reading of the line, the speed and the status
 * bytes is the pure part (usb-pl2303-proto.c); the transfers of data and
 * the terminal are usb-serial's.
 *
 * Locking: the operations that sleep (open, close, set_line, set_modem,
 * set_break, drain) are called one at a time with the terminal's port
 * mutex held, so the line, the break and the last coding sent need no
 * lock of their own.  The two parsing operations (input and interrupt) run
 * on the port's worker thread, one after the other, and touch only the
 * line errors gathered for the next data and the fields fixed at the
 * attach.
 */

#include <drivers/usb/usb-pl2303.h>
#include <drivers/usb/usb-serial.h>
#include <drivers/usb/usb-serial-ids.h>
#include <drivers/usb/usb.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/tty.h>
#include <uapi/errno.h>

/* The score of an interface the driver takes. */
#define USB_PL2303_MATCH_SCORE		100

/* The time limit of the probe, the startup requests and GET_LINE at the attach, in milliseconds. */
#define USB_PL2303_STARTUP_MS		100U

/* The bytes of the control buffer: the longest data of a request is the 7 bytes of the line coding. */
#define USB_PL2303_CONTROL_SIZE		16U

/* The bytes of one bulk IN transfer asked of usb-serial: a whole number of the 64 and 512 byte packets. */
#define USB_PL2303_IN_SIZE		512U

/* The items of a line that SET_LINE carries. */
#define USB_PL2303_LINE_ITEMS \
	(TTY_LINE_ITEM_CHAR_BITS | TTY_LINE_ITEM_STOP_BITS | TTY_LINE_ITEM_PARITY | TTY_LINE_ITEM_BAUD)

/* The speed the chip is taken to run at before the first line is set. */
#define USB_PL2303_INITIAL_BAUD		9600U

/* The bit of the flow register's read value that selects the register for a read, for the generations before G. */
#define USB_PL2303_READ_REGISTER_FLAG	0x80U

/*
 * One adapter's state, owned by the chip driver.
 *
 * It is allocated at the attach and freed after a successful detach of the
 * port, and it is the port's chip data.  The control buffer is first so
 * that it starts where the allocator's block starts.
 */
struct usb_pl2303 {
	/* The data of a control transfer; control transfers are made one at a time. */
	uint8_t control[USB_PL2303_CONTROL_SIZE];

	/* The USB serial port, set once the common part has attached. */
	struct drv_usb_serial_port *port;

	/* The device the control transfers go to. */
	struct drv_usb_device *device;

	/* The chip generation, fixed at the attach. */
	enum drv_pl2303_type type;

	/* DRV_PL2303_QUIRK_ bits: the entry's and the one found at the attach. */
	unsigned quirks;

	/* The line the chip has, as the terminal was told. */
	struct tty_line_settings line;

	/* The 7 bytes of the last SET_LINE that succeeded; meaningful only while sent_valid is nonzero. */
	uint8_t sent[DRV_PL2303_LINE_CODING_SIZE];

	/* Nonzero once a SET_LINE has been sent. */
	unsigned sent_valid;

	/* The line errors of the status bytes seen since the last data, taken by the next input. */
	uint8_t line_errors;

	/* Nonzero while a break is on. */
	unsigned break_on;

	/* What the adapter is and where, as the terminal's description names it. */
	char detail[48];
};

/* Forward declarations. */
static int usb_pl2303_match(struct drv_usb_interface *interface, const struct drv_usb_id *id);
static int usb_pl2303_attach(struct drv_usb_interface *interface, const struct drv_usb_id *id);
static int usb_pl2303_detach(struct drv_usb_interface *interface, unsigned flags);
static struct drv_usb_endpoint *usb_pl2303_find_endpoint(struct drv_usb_interface *interface, enum drv_usb_transfer_type type, int input);
static int usb_pl2303_find_interrupt(struct drv_usb_interface *interface, unsigned quirks, struct drv_usb_endpoint **interrupt_in, struct drv_usb_interface **claim_target);
static int usb_pl2303_control(struct usb_pl2303 *chip, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index, size_t length, unsigned timeout, size_t *actual);
static int usb_pl2303_vendor_read(struct usb_pl2303 *chip, uint8_t request, uint16_t value, unsigned timeout, uint8_t *byte);
static int usb_pl2303_vendor_write(struct usb_pl2303 *chip, uint8_t request, uint16_t value, uint16_t index, unsigned timeout);
static int usb_pl2303_detect(struct usb_pl2303 *chip, const struct drv_usb_device_descriptor *descriptor);
static int usb_pl2303_run_startup(struct usb_pl2303 *chip);
static int usb_pl2303_apply_line(struct usb_pl2303 *chip, const struct tty_line_settings *wanted, unsigned items, unsigned *taken);
static int usb_pl2303_set_flow(struct usb_pl2303 *chip, enum tty_line_flow flow);
static size_t usb_pl2303_in_size(const struct drv_usb_endpoint *bulk_in);
static int usb_pl2303_chip_open(struct drv_usb_serial_port *port, const struct tty_line_settings *settings, struct tty_line_settings *actual);
static void usb_pl2303_chip_close(struct drv_usb_serial_port *port);
static unsigned usb_pl2303_chip_set_line(struct drv_usb_serial_port *port, const struct tty_line_settings *wanted, unsigned items, struct tty_line_settings *actual);
static int usb_pl2303_chip_set_modem(struct drv_usb_serial_port *port, unsigned lines);
static int usb_pl2303_chip_set_break(struct drv_usb_serial_port *port, int on);
static int usb_pl2303_chip_drain(struct drv_usb_serial_port *port, unsigned milliseconds);
static void usb_pl2303_chip_input(struct drv_usb_serial_port *port, const uint8_t *data, size_t length);
static void usb_pl2303_chip_interrupt(struct drv_usb_serial_port *port, const uint8_t *data, size_t length);

/*
 * What this driver does for usb-serial.
 *
 * It is constant and shared by every adapter; usb-serial keeps the pointer
 * from the attach to the detach.
 */
static const struct drv_usb_serial_chip usb_pl2303_chip_table = {
	usb_pl2303_chip_open,
	usb_pl2303_chip_close,
	usb_pl2303_chip_set_line,
	usb_pl2303_chip_set_modem,
	usb_pl2303_chip_set_break,
	usb_pl2303_chip_drain,
	usb_pl2303_chip_input,
	usb_pl2303_chip_interrupt
};

/*
 * The driver, registered once at boot.
 *
 * The ID table is another file's data whose length is a variable, so
 * drv_usb_pl2303_driver_register() puts the table in before the USB core
 * sees the driver.
 */
static struct drv_usb_driver usb_pl2303_driver = {
	.name = "usb-pl2303",
	.match = usb_pl2303_match,
	.attach = usb_pl2303_attach,
	.detach = usb_pl2303_detach
};

/*
 * Registers the PL2303 driver with the USB core.
 *
 * The core matches the driver against every interface from now on.
 */
int
drv_usb_pl2303_driver_register(
	void)
{
	int error;

	/* The table of vendor and product numbers the driver binds to. */
	usb_pl2303_driver.ids = drv_pl2303_ids;
	usb_pl2303_driver.id_count = drv_pl2303_id_count;

	/* The core matches it against every interface from now on. */
	error = drv_usb_driver_register(&usb_pl2303_driver);
	if (error != 0)
		return error;

	/* Succeeded: the driver is registered. */
	return 0;
}

/*
 * Takes an interface of a known adapter that has a bulk pair and a host
 * controller that runs several transfers at once.
 *
 * Matching is observational, so no transfer is made here.
 */
static int
usb_pl2303_match(
	struct drv_usb_interface *interface,
	const struct drv_usb_id *id)
{
	const struct drv_usb_device_descriptor *descriptor;
	const struct drv_usb_id *entry;
	struct drv_usb_device *device;
	struct drv_usb_endpoint *bulk_in;
	struct drv_usb_endpoint *bulk_out;
	unsigned capabilities;

	(void)id;

	/* The device's vendor and product numbers, which the table is keyed by. */
	device = drv_usb_interface_device(interface);
	descriptor = drv_usb_device_descriptor(device);
	if (descriptor == NULL)
		return 0;

	/* An adapter that is not in the table is not this driver's. */
	entry = drv_usb_serial_id_find(drv_pl2303_ids, drv_pl2303_id_count, descriptor->vendor, descriptor->product);
	if (entry == NULL)
		return 0;

	/* The bulk IN, bulk OUT and interrupt IN transfers run at once, which needs a host controller that allows it. */
	capabilities = drv_usb_device_hcd_capabilities(device);
	if ((capabilities & DRV_USB_HCD_CAP_CONCURRENT_URBS) == 0U)
		return 0;

	/* The bulk pair of the interface. */
	bulk_in = usb_pl2303_find_endpoint(interface, DRV_USB_TRANSFER_BULK, 1);
	if (bulk_in == NULL)
		return 0;

	bulk_out = usb_pl2303_find_endpoint(interface, DRV_USB_TRANSFER_BULK, 0);
	if (bulk_out == NULL)
		return 0;

	/* This driver takes it. */
	return USB_PL2303_MATCH_SCORE;
}

/*
 * Binds an adapter: finds its endpoints and generation, runs the chip's
 * startup and gives the UART to usb-serial.
 */
static int
usb_pl2303_attach(
	struct drv_usb_interface *interface,
	const struct drv_usb_id *id)
{
	struct drv_usb_serial_config config;
	const struct drv_usb_device_descriptor *descriptor;
	const struct drv_pl2303_type_info *info;
	struct drv_usb_interface *claim_target;
	struct drv_usb_endpoint *bulk_in;
	struct drv_usb_endpoint *bulk_out;
	struct drv_usb_endpoint *interrupt_in;
	struct drv_usb_device *device;
	struct usb_pl2303 *chip;
	struct drv_usb_serial_port *port;
	struct drv_usb_bus *bus;
	unsigned bus_number;
	unsigned port_number;
	size_t actual;
	int error;

	/* The table entry the core matched gives the quirks. */
	if (id == NULL)
		return EINVAL;

	/* The device and what it says it is. */
	device = drv_usb_interface_device(interface);
	descriptor = drv_usb_device_descriptor(device);
	if (descriptor == NULL)
		return ENODEV;

	/* The state of the adapter, empty but for what is known already. */
	chip = kern_malloc(sizeof(*chip));
	if (chip == NULL)
		return ENOMEM;

	kern_memset(chip, 0, sizeof(*chip));
	chip->device = device;
	chip->quirks = (unsigned)id->driver_data & (DRV_PL2303_QUIRK_STATUS_FIRST | DRV_PL2303_QUIRK_SPLIT_INTERRUPT);
	chip->line.char_bits = 8U;
	chip->line.stop_bits = 1U;
	chip->line.parity = TTY_LINE_PARITY_NONE;
	chip->line.baud = USB_PL2303_INITIAL_BAUD;
	chip->line.flow = TTY_LINE_FLOW_NONE;

	/* The bulk pair of the interface. */
	bulk_in = usb_pl2303_find_endpoint(interface, DRV_USB_TRANSFER_BULK, 1);
	bulk_out = usb_pl2303_find_endpoint(interface, DRV_USB_TRANSFER_BULK, 0);
	if (bulk_in == NULL || bulk_out == NULL) {
		error = ENODEV;
		goto fail;
	}

	/* The interrupt endpoint, which some adapters keep on interface 0. */
	interrupt_in = NULL;
	claim_target = NULL;
	error = usb_pl2303_find_interrupt(interface, chip->quirks, &interrupt_in, &claim_target);
	if (error != 0)
		goto fail;

	/*
	 * The interface that holds the interrupt endpoint becomes this
	 * driver's too.  The USB core lets go of it when the binding ends, so
	 * the detach does not release it.
	 */
	if (claim_target != NULL) {
		error = drv_usb_interface_claim(interface, claim_target);
		if (error != 0)
			goto fail;
	}

	/* The chip generation, probing the chip for the two releases the descriptors cannot tell apart. */
	error = usb_pl2303_detect(chip, descriptor);
	if (error != 0)
		goto fail;

	/*
	 * A clone of the newest generation that stalls the read of the line
	 * cannot send a break either.
	 */
	if (chip->type == DRV_PL2303_TYPE_HXD) {
		actual = 0U;
		error = usb_pl2303_control(chip,
					   DRV_PL2303_REQUEST_GET_LINE_TYPE,
					   DRV_PL2303_REQUEST_GET_LINE,
					   0U,
					   0U,
					   DRV_PL2303_LINE_CODING_SIZE,
					   USB_PL2303_STARTUP_MS,
					   &actual);
		if (error == ENODEV)
			goto fail;

		if (error == EPIPE)
			chip->quirks |= DRV_PL2303_QUIRK_NO_BREAK;
	}

	/* The chip's startup requests. */
	error = usb_pl2303_run_startup(chip);
	if (error != 0)
		goto fail;

	/* What the generation can do, for the description the terminal logs. */
	info = drv_pl2303_type_info(chip->type);
	if (info == NULL) {
		error = ENODEV;
		goto fail;
	}

	/* The place of the adapter on the bus, for the log. */
	bus = drv_usb_device_bus(device);
	bus_number = drv_usb_bus_number(bus);
	port_number = drv_usb_device_port(device);
	kern_snprintf(chip->detail, sizeof(chip->detail), "PL2303 %s at usb%u port %u", info->name, bus_number, port_number);

	/* The configuration usb-serial attaches the UART with. */
	kern_memset(&config, 0, sizeof(config));
	config.chip = &usb_pl2303_chip_table;
	config.chip_data = chip;
	config.bulk_in = bulk_in;
	config.bulk_out = bulk_out;
	config.interrupt_in = interrupt_in;
	config.in_size = usb_pl2303_in_size(bulk_in);
	config.description.driver = "usb-pl2303";
	config.description.detail = chip->detail;
	config.description.baud_min = DRV_PL2303_BAUD_MIN;
	config.description.baud_max = info->baud_max;
	config.description.capabilities = TTY_PORT_CAN_RTSCTS;
	if ((chip->quirks & DRV_PL2303_QUIRK_NO_BREAK) == 0U)
		config.description.capabilities |= TTY_PORT_CAN_BREAK;

	/* Hands the UART to usb-serial, which registers the terminal. */
	port = NULL;
	error = drv_usb_serial_attach(interface, &config, &port);
	if (error != 0)
		goto fail;

	/* The detach finds the adapter's state through the interface. */
	chip->port = port;
	error = drv_usb_interface_set_driver_data(interface, chip);
	if (error != 0) {
		(void)drv_usb_serial_detach(port);
		goto fail;
	}

	/* Succeeded: the adapter is a terminal. */
	return 0;

fail:
	/* The state is of no use: nothing else holds it. */
	kern_free(chip);

	/* Reports why the adapter was not taken. */
	return error;
}

/*
 * Gives the adapter up: the terminal goes and then the state.  A port
 * that is still busy keeps the state, and the core calls again.
 */
static int
usb_pl2303_detach(
	struct drv_usb_interface *interface,
	unsigned flags)
{
	struct usb_pl2303 *chip;
	int error;

	(void)flags;

	/* An interface whose attach failed has no state to give up. */
	chip = drv_usb_interface_driver_data(interface);
	if (chip == NULL)
		return 0;

	/* The common part stops the port and frees it. */
	error = drv_usb_serial_detach(chip->port);
	if (error != 0)
		return error;

	/* The port no longer calls the chip, so its state goes. */
	kern_free(chip);

	/* Succeeded: the adapter is released. */
	return 0;
}

/* Finds the first endpoint of an interface of the given type and direction. */
static struct drv_usb_endpoint *
usb_pl2303_find_endpoint(
	struct drv_usb_interface *interface,
	enum drv_usb_transfer_type type,
	int input)
{
	struct drv_usb_endpoint *endpoint;
	unsigned count;
	unsigned index;
	bool is_input;

	/* Looks at each endpoint of the interface in order. */
	count = drv_usb_interface_endpoint_count(interface);
	for (index = 0U;
	     index < count;
	     index++) {
		endpoint = drv_usb_interface_endpoint(interface, index);
		if (endpoint == NULL)
			continue;

		/* The kind of transfer the endpoint carries. */
		if (drv_usb_endpoint_type(endpoint) != type)
			continue;

		/* The direction. */
		is_input = drv_usb_endpoint_is_input(endpoint);
		if (is_input && input == 0)
			continue;

		if (!is_input && input != 0)
			continue;

		/* Succeeded: the first endpoint of the kind. */
		return endpoint;
	}

	/* The interface has none. */
	return NULL;
}

/*
 * Finds the interrupt IN endpoint: on the interface attached, or for the
 * adapters of the split quirk on interface 0 (then the interface is to be
 * claimed).
 */
static int
usb_pl2303_find_interrupt(
	struct drv_usb_interface *interface,
	unsigned quirks,
	struct drv_usb_endpoint **interrupt_in,
	struct drv_usb_interface **claim_target)
{
	struct drv_usb_configuration *configuration;
	struct drv_usb_interface *first;
	struct drv_usb_device *device;
	struct drv_usb_endpoint *endpoint;

	/* The interface's own interrupt endpoint is the one to use. */
	endpoint = usb_pl2303_find_endpoint(interface, DRV_USB_TRANSFER_INTERRUPT, 1);
	if (endpoint != NULL) {
		*interrupt_in = endpoint;
		*claim_target = NULL;

		/* Succeeded: the endpoint is on this interface. */
		return 0;
	}

	/* An adapter without the split has no other place to look. */
	if ((quirks & DRV_PL2303_QUIRK_SPLIT_INTERRUPT) == 0U)
		return ENODEV;

	/* The attached interface is interface 0 already: there is no other. */
	if (drv_usb_interface_number(interface) == 0U)
		return ENODEV;

	/* Interface 0 of the configuration in use. */
	device = drv_usb_interface_device(interface);
	configuration = drv_usb_device_active_configuration(device);
	if (configuration == NULL)
		return ENODEV;

	first = drv_usb_configuration_find_interface(configuration, 0U);
	if (first == NULL)
		return ENODEV;

	/* Its interrupt endpoint. */
	endpoint = usb_pl2303_find_endpoint(first, DRV_USB_TRANSFER_INTERRUPT, 1);
	if (endpoint == NULL)
		return ENODEV;

	/* Succeeded: the endpoint is on interface 0, which the caller claims. */
	*interrupt_in = endpoint;
	*claim_target = first;
	return 0;
}

/*
 * Makes one control transfer to the device with the chip's buffer.
 *
 * An OUT transfer's data is in chip->control before the call, an IN
 * transfer's is there after it.
 */
static int
usb_pl2303_control(
	struct usb_pl2303 *chip,
	uint8_t request_type,
	uint8_t request,
	uint16_t value,
	uint16_t index,
	size_t length,
	unsigned timeout,
	size_t *actual)
{
	int error;

	/* The transfer on the device's control pipe. */
	error = drv_usb_control(chip->device, request_type, request, value, index, chip->control, length, timeout, actual);
	if (error != 0)
		return error;

	/* Succeeded: the device answered. */
	return 0;
}

/*
 * Reads one byte of a vendor register.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_vendor_read (a read of one byte, the register in wValue).
 */
static int
usb_pl2303_vendor_read(
	struct usb_pl2303 *chip,
	uint8_t request,
	uint16_t value,
	unsigned timeout,
	uint8_t *byte)
{
	size_t actual;
	int error;

	/* The register's byte comes back in the buffer. */
	actual = 0U;
	error = usb_pl2303_control(chip,
				   DRV_PL2303_REQUEST_VENDOR_READ_TYPE,
				   request,
				   value,
				   0U,
				   1U,
				   timeout,
				   &actual);
	if (error != 0)
		return error;

	/* A device that sent nothing did not answer. */
	if (actual < 1U)
		return EIO;

	/* Succeeded: the register's byte. */
	*byte = chip->control[0];
	return 0;
}

/*
 * Writes a value to a vendor register.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_vendor_write (no data, the register in wValue and the value in
 * wIndex).
 */
static int
usb_pl2303_vendor_write(
	struct usb_pl2303 *chip,
	uint8_t request,
	uint16_t value,
	uint16_t index,
	unsigned timeout)
{
	int error;

	/* The register takes the value. */
	error = usb_pl2303_control(chip,
				   DRV_PL2303_REQUEST_VENDOR_WRITE_TYPE,
				   request,
				   value,
				   index,
				   0U,
				   timeout,
				   NULL);
	if (error != 0)
		return error;

	/* Succeeded: the register was written. */
	return 0;
}

/*
 * Works out the chip generation from the device descriptor, asking the
 * chip once for the two releases the descriptor does not decide.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_detect_type and pl2303_supports_hx_status (the probe read).
 */
static int
usb_pl2303_detect(
	struct usb_pl2303 *chip,
	const struct drv_usb_device_descriptor *descriptor)
{
	struct drv_pl2303_identity identity;
	enum drv_pl2303_type type;
	uint8_t byte;
	int hx_status;
	int error;

	/* The descriptor fields the generation is told by. */
	identity.device_class = descriptor->device_class;
	identity.control_packet_size = descriptor->endpoint0_max_packet_size;
	identity.usb_release = descriptor->usb_release;
	identity.device_release = descriptor->device_release;

	/* The first try, without the probe. */
	type = DRV_PL2303_TYPE_H;
	error = drv_pl2303_classify(&identity, -1, &type);
	if (error == EAGAIN) {
		/* The chip is asked whether it answers the register of the HX class. */
		error = usb_pl2303_vendor_read(chip,
					       DRV_PL2303_REQUEST_VENDOR_READ,
					       DRV_PL2303_PROBE_HX_REGISTER,
					       USB_PL2303_STARTUP_MS,
					       &byte);
		if (error == ENODEV)
			return ENODEV;

		/* An answer makes it the HX class; a refusal makes it the G class. */
		hx_status = 0;
		if (error == 0)
			hx_status = 1;

		/* The second try, with the answer of the probe. */
		error = drv_pl2303_classify(&identity, hx_status, &type);
	}

	/* An adapter of an unknown generation is not taken. */
	if (error != 0) {
		kern_logf("usb-pl2303: unknown chip (bcdUSB 0x%04x, bcdDevice 0x%04x)\n",
			  (unsigned)descriptor->usb_release,
			  (unsigned)descriptor->device_release);
		return ENODEV;
	}

	/* Succeeded: the generation. */
	chip->type = type;
	return 0;
}

/*
 * Sends the vendor requests of the chip's startup, none for the G
 * generation.  The answers are not looked at, but a device that is gone
 * stops the attach.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_startup (the order of the register reads and writes).
 */
static int
usb_pl2303_run_startup(
	struct usb_pl2303 *chip)
{
	const struct drv_pl2303_vendor_step *steps;
	uint8_t byte;
	unsigned count;
	unsigned index;
	int error;

	/* The steps of the generation. */
	count = 0U;
	steps = drv_pl2303_startup_steps(chip->type, &count);
	if (steps == NULL)
		return 0;

	/* Sends each step in order. */
	for (index = 0U;
	     index < count;
	     index++) {
		if (steps[index].write == 0U) {
			error = usb_pl2303_vendor_read(chip,
						       DRV_PL2303_REQUEST_VENDOR_READ,
						       steps[index].value,
						       USB_PL2303_STARTUP_MS,
						       &byte);
		} else {
			error = usb_pl2303_vendor_write(chip,
							DRV_PL2303_REQUEST_VENDOR_WRITE,
							steps[index].value,
							steps[index].index,
							USB_PL2303_STARTUP_MS);
		}

		/* A device that is gone ends the startup; any other answer is not looked at. */
		if (error == ENODEV)
			return ENODEV;
	}

	/* Succeeded: the chip is started. */
	return 0;
}

/*
 * Sends the line the chip takes of what is wanted, unless the same 7
 * bytes were sent last.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_set_termios (SET_LINE sent only when the 7 bytes changed, since
 * a chip may lose bytes when the same line is sent again).
 */
static int
usb_pl2303_apply_line(
	struct usb_pl2303 *chip,
	const struct tty_line_settings *wanted,
	unsigned items,
	unsigned *taken)
{
	uint8_t coding[DRV_PL2303_LINE_CODING_SIZE];
	struct tty_line_settings result;
	unsigned done;
	size_t actual;
	int different;
	int error;

	/* What the chip takes of the wanted line, and how it is coded. */
	*taken = 0U;
	done = drv_pl2303_line_coding(chip->type, &chip->line, wanted, items, coding, &result);

	/* Whether these bytes are the ones the chip already has. */
	different = 1;
	if (chip->sent_valid != 0U) {
		if (kern_memcmp(coding, chip->sent, DRV_PL2303_LINE_CODING_SIZE) == 0)
			different = 0;
	}

	/* The chip is told only when the line changed. */
	if (different != 0) {
		kern_memcpy(chip->control, coding, DRV_PL2303_LINE_CODING_SIZE);
		actual = 0U;
		error = usb_pl2303_control(chip,
					   DRV_PL2303_REQUEST_SET_LINE_TYPE,
					   DRV_PL2303_REQUEST_SET_LINE,
					   0U,
					   0U,
					   DRV_PL2303_LINE_CODING_SIZE,
					   DRV_USB_SERIAL_CONTROL_MS,
					   &actual);
		if (error != 0)
			return error;

		kern_memcpy(chip->sent, coding, DRV_PL2303_LINE_CODING_SIZE);
		chip->sent_valid = 1U;
	}

	/* Succeeded: the chip has the line, and the terminal is told which items were taken. */
	chip->line = result;
	*taken = done;
	return 0;
}

/*
 * Sets the hardware flow control: reads the flow register, changes the
 * bits of the flow and writes it back.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_update_reg (the read, the masked change and the write).
 */
static int
usb_pl2303_set_flow(
	struct usb_pl2303 *chip,
	enum tty_line_flow flow)
{
	const struct drv_pl2303_type_info *info;
	uint16_t read_value;
	uint16_t reg;
	uint8_t read_request;
	uint8_t write_request;
	uint8_t mask;
	uint8_t value;
	uint8_t old_byte;
	uint8_t new_byte;
	int error;

	/* The register, the bits and the value of the flow. */
	error = drv_pl2303_flow_request(chip->type, flow, &reg, &mask, &value);
	if (error != 0)
		return error;

	/* The G generation reads and writes its register by requests of its own; the others read the register with the top bit set. */
	info = drv_pl2303_type_info(chip->type);
	if (info == NULL)
		return EINVAL;

	if (info->register_g != 0U) {
		read_request = DRV_PL2303_REQUEST_VENDOR_READ_G;
		write_request = DRV_PL2303_REQUEST_VENDOR_WRITE_G;
		read_value = reg;
	} else {
		read_request = DRV_PL2303_REQUEST_VENDOR_READ;
		write_request = DRV_PL2303_REQUEST_VENDOR_WRITE;
		read_value = (uint16_t)(reg | USB_PL2303_READ_REGISTER_FLAG);
	}

	/* The register as it is. */
	error = usb_pl2303_vendor_read(chip, read_request, read_value, DRV_USB_SERIAL_CONTROL_MS, &old_byte);
	if (error != 0)
		return error;

	/* The bits of the flow change, the rest stay. */
	new_byte = (uint8_t)((old_byte & (uint8_t)~mask) | value);

	/* The register takes the new byte. */
	error = usb_pl2303_vendor_write(chip, write_request, reg, new_byte, DRV_USB_SERIAL_CONTROL_MS);
	if (error != 0)
		return error;

	/* Succeeded: the flow is set. */
	return 0;
}

/*
 * Reports the bytes of one bulk IN transfer: the most usb-serial takes
 * that is a whole number of the endpoint's packets.
 */
static size_t
usb_pl2303_in_size(
	const struct drv_usb_endpoint *bulk_in)
{
	size_t packet;

	/* The packet size is the low 11 bits of the descriptor's field. */
	packet = (size_t)(drv_usb_endpoint_max_packet_size(bulk_in) & 0x7ffU);

	/* A packet of 0 or above the most is left for usb-serial to refuse. */
	if (packet == 0U || packet > USB_PL2303_IN_SIZE)
		return USB_PL2303_IN_SIZE;

	/* Succeeded: the largest whole number of packets that fits. */
	return (USB_PL2303_IN_SIZE / packet) * packet;
}

/*
 * The first open: resets the chip's pipes, sets the line and the flow.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_open (the reset of the upstream and downstream pipes, then the
 * line and the flow).
 */
static int
usb_pl2303_chip_open(
	struct drv_usb_serial_port *port,
	const struct tty_line_settings *settings,
	struct tty_line_settings *actual)
{
	const struct drv_pl2303_type_info *info;
	struct usb_pl2303 *chip;
	unsigned taken;
	int error;

	/* The adapter this port belongs to. */
	chip = drv_usb_serial_chip_data(port);
	info = drv_pl2303_type_info(chip->type);

	/* A new open starts with no break and no line errors. */
	chip->break_on = 0U;
	chip->line_errors = 0U;

	/* The pipes are reset; the chip's answer is not looked at, as the Linux driver does not. */
	if (info != NULL && info->register_g != 0U) {
		(void)usb_pl2303_vendor_write(chip,
					      DRV_PL2303_REQUEST_VENDOR_WRITE_G,
					      DRV_PL2303_G_RESET_REGISTER,
					      DRV_PL2303_G_RESET_PIPES,
					      DRV_USB_SERIAL_CONTROL_MS);
	} else {
		(void)usb_pl2303_vendor_write(chip,
					      DRV_PL2303_REQUEST_VENDOR_WRITE,
					      DRV_PL2303_RESET_UP_REGISTER,
					      0U,
					      DRV_USB_SERIAL_CONTROL_MS);
		(void)usb_pl2303_vendor_write(chip,
					      DRV_PL2303_REQUEST_VENDOR_WRITE,
					      DRV_PL2303_RESET_DOWN_REGISTER,
					      0U,
					      DRV_USB_SERIAL_CONTROL_MS);
	}

	/* The line: a chip that does not take it does not answer. */
	error = usb_pl2303_apply_line(chip, settings, USB_PL2303_LINE_ITEMS, &taken);
	if (error != 0)
		return EIO;

	/* The flow; one the chip does not take stays as it was. */
	error = usb_pl2303_set_flow(chip, settings->flow);
	if (error == 0)
		chip->line.flow = settings->flow;

	/* Succeeded: the terminal is told the line the chip has. */
	*actual = chip->line;
	return 0;
}

/*
 * Quiets the chip after the last close: a break that is on is ended.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_close (the break is ended); the modem lines are dropped by the
 * terminal.
 */
static void
usb_pl2303_chip_close(
	struct drv_usb_serial_port *port)
{
	struct usb_pl2303 *chip;
	int error;

	/* The adapter this port belongs to. */
	chip = drv_usb_serial_chip_data(port);

	/* A break left on would hold the line low after the terminal is gone. */
	if (chip->break_on == 0U)
		return;

	/* Ends the break; the device may be gone, and then there is nothing to end. */
	error = usb_pl2303_control(chip,
				   DRV_PL2303_REQUEST_BREAK_TYPE,
				   DRV_PL2303_REQUEST_BREAK,
				   DRV_PL2303_BREAK_OFF,
				   0U,
				   0U,
				   DRV_USB_SERIAL_CONTROL_MS,
				   NULL);
	if (error != 0)
		kern_logf("usb-pl2303: the break could not be ended (%d)\n", error);

	chip->break_on = 0U;
}

/* Changes the items of the line the chip takes, and reports the line it has. */
static unsigned
usb_pl2303_chip_set_line(
	struct drv_usb_serial_port *port,
	const struct tty_line_settings *wanted,
	unsigned items,
	struct tty_line_settings *actual)
{
	struct usb_pl2303 *chip;
	unsigned changed;
	unsigned taken;
	int error;

	/* The adapter this port belongs to. */
	chip = drv_usb_serial_chip_data(port);

	/* The speed, the character size, the stop bits and the parity go in one SET_LINE. */
	changed = 0U;
	if ((items & USB_PL2303_LINE_ITEMS) != 0U) {
		error = usb_pl2303_apply_line(chip, wanted, items, &taken);
		if (error == 0)
			changed |= taken;
	}

	/* The flow goes by its own register. */
	if ((items & TTY_LINE_ITEM_FLOW) != 0U) {
		error = usb_pl2303_set_flow(chip, wanted->flow);
		if (error == 0) {
			chip->line.flow = wanted->flow;
			changed |= TTY_LINE_ITEM_FLOW;
		}
	}

	/* Succeeded: the terminal is told every item as the chip has it, and which ones changed. */
	*actual = chip->line;
	return changed;
}

/*
 * Drives DTR and RTS.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_set_control_lines (SET_CONTROL with the lines in wValue).
 */
static int
usb_pl2303_chip_set_modem(
	struct drv_usb_serial_port *port,
	unsigned lines)
{
	struct usb_pl2303 *chip;
	unsigned value;
	int error;

	/* The adapter this port belongs to. */
	chip = drv_usb_serial_chip_data(port);

	/* The lines raised, as the chip numbers them. */
	value = 0U;
	if ((lines & TTY_MODEM_DTR) != 0U)
		value |= DRV_PL2303_CONTROL_DTR;

	if ((lines & TTY_MODEM_RTS) != 0U)
		value |= DRV_PL2303_CONTROL_RTS;

	/* The chip drives them. */
	error = usb_pl2303_control(chip,
				   DRV_PL2303_REQUEST_SET_CONTROL_TYPE,
				   DRV_PL2303_REQUEST_SET_CONTROL,
				   (uint16_t)value,
				   0U,
				   0U,
				   DRV_USB_SERIAL_CONTROL_MS,
				   NULL);
	if (error != 0)
		return EIO;

	/* Succeeded: the lines are as asked. */
	return 0;
}

/*
 * Starts or ends a break.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_break_ctl (BREAK with 0xffff to start and 0 to end).
 */
static int
usb_pl2303_chip_set_break(
	struct drv_usb_serial_port *port,
	int on)
{
	struct usb_pl2303 *chip;
	uint16_t value;
	int error;

	/* The adapter this port belongs to. */
	chip = drv_usb_serial_chip_data(port);

	/* A clone that stalls the read of the line cannot send a break. */
	if ((chip->quirks & DRV_PL2303_QUIRK_NO_BREAK) != 0U)
		return ENOTSUP;

	/* The value that starts or ends the break. */
	value = DRV_PL2303_BREAK_OFF;
	if (on != 0)
		value = DRV_PL2303_BREAK_ON;

	/* The chip starts or ends it. */
	error = usb_pl2303_control(chip,
				   DRV_PL2303_REQUEST_BREAK_TYPE,
				   DRV_PL2303_REQUEST_BREAK,
				   value,
				   0U,
				   0U,
				   DRV_USB_SERIAL_CONTROL_MS,
				   NULL);
	if (error != 0)
		return EIO;

	/* Succeeded: the break is as asked, and close knows whether to end it. */
	chip->break_on = 0U;
	if (on != 0)
		chip->break_on = 1U;

	return 0;
}

/*
 * Waits for the characters the chip may still hold to leave the wire: the
 * time they take at the present line, within the time left.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_port_probe (the chip's transmitter holds about 256 characters).
 */
static int
usb_pl2303_chip_drain(
	struct drv_usb_serial_port *port,
	unsigned milliseconds)
{
	struct usb_pl2303 *chip;
	unsigned needed;
	unsigned wait;

	/* The adapter this port belongs to. */
	chip = drv_usb_serial_chip_data(port);

	/* The time the held characters take, and how much of it there is time for. */
	needed = drv_pl2303_drain_ms(&chip->line);
	wait = needed;
	if (wait > milliseconds)
		wait = milliseconds;

	/* Waits for them. */
	drv_usb_serial_sleep(wait);

	/* There was not time to wait for all of them. */
	if (needed > milliseconds)
		return ETIMEDOUT;

	/* Succeeded: the chip has sent what it held. */
	return 0;
}

/*
 * Hands the bytes of one bulk IN transfer to usb-serial, in runs of one
 * error each; the line errors the status bytes gave since the last data
 * belong to these bytes.
 */
static void
usb_pl2303_chip_input(
	struct drv_usb_serial_port *port,
	const uint8_t *data,
	size_t length)
{
	struct usb_pl2303 *chip;
	enum tty_line_error run_error;
	enum tty_line_error error;
	uint8_t line_errors;
	size_t run_start;
	size_t index;

	/* An empty transfer carries nothing, and the errors wait for data. */
	if (length == 0U)
		return;

	/* The adapter this port belongs to, and the errors gathered for this data. */
	chip = drv_usb_serial_chip_data(port);
	line_errors = chip->line_errors;
	chip->line_errors = 0U;

	/* Goes through the bytes, handing on each run that has the one error. */
	run_start = 0U;
	run_error = drv_pl2303_byte_error(line_errors, 0U, length, data[0]);
	for (index = 1U;
	     index < length;
	     index++) {
		error = drv_pl2303_byte_error(line_errors, index, length, data[index]);
		if (error == run_error)
			continue;

		/* The run before this byte ends here. */
		drv_usb_serial_input(port, data + run_start, index - run_start, run_error);
		run_start = index;
		run_error = error;
	}

	/* The last run. */
	drv_usb_serial_input(port, data + run_start, length - run_start, run_error);
}

/*
 * Reads the status byte of one interrupt transfer: the modem lines go to
 * the terminal and the line errors wait for the next data.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_read_int_callback and pl2303_update_line_status (where the status
 * byte is, and what its bits mean).
 */
static void
usb_pl2303_chip_interrupt(
	struct drv_usb_serial_port *port,
	const uint8_t *data,
	size_t length)
{
	struct usb_pl2303 *chip;
	unsigned lines;
	uint8_t status;
	int error;

	/* The adapter this port belongs to. */
	chip = drv_usb_serial_chip_data(port);

	/* A transfer too short to reach the status byte says nothing. */
	error = drv_pl2303_status_byte(chip->quirks, data, length, &status);
	if (error != 0)
		return;

	/* The errors of the data that follows are kept for the next input. */
	chip->line_errors |= (uint8_t)(status & DRV_PL2303_STATUS_LINE_ERRORS);

	/* The modem lines as the chip reports them now. */
	lines = drv_pl2303_status_lines(status);
	drv_usb_serial_status(port, lines);
}
