/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Generic USB host bus and built-in driver interface
 *
 * Host-controller-specific objects such as UHCI TD/QH, EHCI qTD/QH, and
 * xHCI TRB/rings must remain private to their respective HCDs.
 */

#ifndef KERN_DRIVERS_USB_H
#define KERN_DRIVERS_USB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/generic/dma.h>

#define DRV_USB_ANY_ID			((uint16_t)0xffffU)
#define DRV_USB_ANY_CLASS		((uint8_t)0xffU)
#define DRV_USB_MAX_ADDRESS		127U
#define DRV_USB_MAX_CONFIGURATIONS	8U
#define DRV_USB_MAX_ENDPOINTS		32U
#define DRV_USB_MAX_INTERFACES		32U
#define DRV_USB_MAX_ALTERNATES		32U
#define DRV_USB_MAX_IADS		32U

#define DRV_USB_DIR_OUT			0x00U
#define DRV_USB_DIR_IN			0x80U

#define DRV_USB_REQUEST_STANDARD	0x00U
#define DRV_USB_REQUEST_CLASS		0x20U
#define DRV_USB_REQUEST_VENDOR		0x40U
#define DRV_USB_RECIP_DEVICE		0x00U
#define DRV_USB_RECIP_INTERFACE		0x01U
#define DRV_USB_RECIP_ENDPOINT		0x02U
#define DRV_USB_RECIP_OTHER		0x03U

#define DRV_USB_DESCRIPTOR_DEVICE				1U
#define DRV_USB_DESCRIPTOR_CONFIGURATION			2U
#define DRV_USB_DESCRIPTOR_STRING				3U
#define DRV_USB_DESCRIPTOR_INTERFACE				4U
#define DRV_USB_DESCRIPTOR_ENDPOINT				5U
#define DRV_USB_DESCRIPTOR_INTERFACE_ASSOCIATION		11U
#define DRV_USB_DESCRIPTOR_BOS					15U
#define DRV_USB_DESCRIPTOR_SUPERSPEED_ENDPOINT_COMPANION	48U

#define DRV_USB_ID_VENDOR		(1U << 0)
#define DRV_USB_ID_PRODUCT		(1U << 1)
#define DRV_USB_ID_RELEASE_RANGE	(1U << 2)
#define DRV_USB_ID_DEVICE_CLASS		(1U << 3)
#define DRV_USB_ID_DEVICE_SUBCLASS	(1U << 4)
#define DRV_USB_ID_DEVICE_PROTOCOL	(1U << 5)
#define DRV_USB_ID_IF_CLASS		(1U << 6)
#define DRV_USB_ID_IF_SUBCLASS		(1U << 7)
#define DRV_USB_ID_IF_PROTOCOL		(1U << 8)
#define DRV_USB_ID_IF_NUMBER		(1U << 9)

#define DRV_USB_URB_SHORT_OK		(1U << 0)
#define DRV_USB_URB_ZERO_PACKET		(1U << 1)
#define DRV_USB_URB_NO_DMA_MAP		(1U << 2)
#define DRV_USB_URB_ISO_ASAP		(1U << 3)

/*
 * Eligibility hint for HCDs which advertise a bounded reclaim
 * reserve.  The complete transfer path may run while VM reclaim has
 * no free page, so a supporting HCD uses preallocated request/DMA
 * storage.  HCDs without that capability retain their existing
 * behavior, the flag alone is not a portable no-allocation guarantee.
 */
#define DRV_USB_URB_RECLAIM_SAFE		(1U << 4)
#define DRV_USB_URB_RECLAIM_SAFE_MAX_SIZE	8192U

/* The HCD accepts one active URB per endpoint instead of one per controller. */
#define DRV_USB_HCD_CAP_CONCURRENT_URBS		(1U << 0)
#define DRV_USB_HCD_CAP_TRANSFER_RESERVE	(1U << 1)
#define DRV_USB_HCD_CAP_SHARED_STAGING		(1U << 2)
/* Advertise only with configured stream rings, completion and checked cancel. */
#define DRV_USB_HCD_CAP_BULK_STREAMS		(1U << 3)
/*
 * The HCD keeps several URBs of one bulk endpoint on the bus at once, up to
 * the endpoint's queue depth (drv_usb_endpoint_set_queue_depth).
 */
#define DRV_USB_HCD_CAP_QUEUED_BULK		(1U << 4)
/* The most URBs a class driver may ask one bulk endpoint to queue. */
#define DRV_USB_ENDPOINT_QUEUE_MAX		4U
#define DRV_USB_TRANSFER_RESERVE_MAX_SIZE	(64U * 1024U)

#define DRV_USB_DETACH_FORCE			(1U << 0)
#define DRV_USB_DETACH_QUIET			(1U << 1)
#define DRV_USB_DETACH_ATTACH_FAILED		(1U << 2)

/*
 * The bus, device, interface, endpoint and URB objects and the host-side
 * driver conventions.
 *
 * Procedure referenced: the Linux USB subsystem's driver model (the object
 * hierarchy, the URB model and its terminology); the code is independent.
 */
struct drv_usb_bus;

struct drv_usb_device;
struct drv_usb_configuration;
struct drv_usb_interface;
struct drv_usb_host_interface;
struct drv_usb_endpoint;
struct drv_usb_urb;
struct drv_usb_driver;
struct drv_usb_hcd;

enum drv_usb_speed {
	DRV_USB_SPEED_UNKNOWN,
	DRV_USB_SPEED_LOW,
	DRV_USB_SPEED_FULL,
	DRV_USB_SPEED_HIGH,
	DRV_USB_SPEED_SUPER,
	DRV_USB_SPEED_SUPER_PLUS
};

enum drv_usb_device_state {
	DRV_USB_STATE_NOT_ATTACHED,
	DRV_USB_STATE_ATTACHED,
	DRV_USB_STATE_POWERED,
	DRV_USB_STATE_DEFAULT,
	DRV_USB_STATE_ADDRESS,
	DRV_USB_STATE_CONFIGURED,
	DRV_USB_STATE_SUSPENDED
};

enum drv_usb_transfer_type {
	DRV_USB_TRANSFER_CONTROL,
	DRV_USB_TRANSFER_ISOCHRONOUS,
	DRV_USB_TRANSFER_BULK,
	DRV_USB_TRANSFER_INTERRUPT
};

enum drv_usb_urb_status {
	DRV_USB_URB_IDLE,
	DRV_USB_URB_PENDING,
	DRV_USB_URB_COMPLETE,
	DRV_USB_URB_CANCELLED,
	DRV_USB_URB_STALL,
	DRV_USB_URB_TIMEOUT,
	DRV_USB_URB_DISCONNECTED,
	DRV_USB_URB_IO_ERROR
};

struct drv_usb_device_descriptor {
	uint8_t length;
	uint8_t descriptor_type;
	uint16_t usb_release;
	uint8_t device_class;
	uint8_t device_subclass;
	uint8_t device_protocol;
	uint8_t endpoint0_max_packet_size;
	uint16_t vendor;
	uint16_t product;
	uint16_t device_release;
	uint8_t manufacturer_string;
	uint8_t product_string;
	uint8_t serial_string;
	uint8_t configuration_count;
} __attribute__((packed));

struct drv_usb_configuration_descriptor {
	uint8_t length;
	uint8_t descriptor_type;
	uint16_t total_length;
	uint8_t interface_count;
	uint8_t configuration_value;
	uint8_t configuration_string;
	uint8_t attributes;
	uint8_t maximum_power;
} __attribute__((packed));

struct drv_usb_interface_descriptor {
	uint8_t length;
	uint8_t descriptor_type;
	uint8_t interface_number;
	uint8_t alternate_setting;
	uint8_t endpoint_count;
	uint8_t interface_class;
	uint8_t interface_subclass;
	uint8_t interface_protocol;
	uint8_t interface_string;
} __attribute__((packed));

struct drv_usb_interface_association_descriptor {
	uint8_t length;
	uint8_t descriptor_type;
	uint8_t first_interface;
	uint8_t interface_count;
	uint8_t function_class;
	uint8_t function_subclass;
	uint8_t function_protocol;
	uint8_t function_string;
} __attribute__((packed));

struct drv_usb_endpoint_descriptor {
	uint8_t length;
	uint8_t descriptor_type;
	uint8_t address;
	uint8_t attributes;
	uint16_t maximum_packet_size;
	uint8_t interval;
} __attribute__((packed));

struct drv_usb_superspeed_endpoint_companion_descriptor {
	uint8_t length;
	uint8_t descriptor_type;
	uint8_t maximum_burst;
	uint8_t attributes;
	uint16_t bytes_per_interval;
} __attribute__((packed));

int
drv_usb_decode_superspeed_endpoint_companion(
	const void *raw,
	size_t length,
	struct drv_usb_superspeed_endpoint_companion_descriptor *result);

struct drv_usb_control_request {
	uint8_t request_type;
	uint8_t request;
	uint16_t value;
	uint16_t index;
	uint16_t length;
} __attribute__((packed));

/*
 * One packet of an isochronous transfer: where it is in the URB's buffer,
 * its length, and, when the transfer ends, how many bytes moved and how
 * it went.  A packet the controller could
 * not serve in its interval is MISSED; the URB's own status is COMPLETE
 * unless the whole transfer was cancelled, disconnected or ended by a
 * halt's recovery (IO_ERROR), and its actual length is the packets' sum.
 */
enum drv_usb_iso_status {
	DRV_USB_ISO_PENDING,
	DRV_USB_ISO_OK,
	DRV_USB_ISO_SHORT,
	DRV_USB_ISO_MISSED,
	DRV_USB_ISO_ERROR,
	DRV_USB_ISO_CANCELLED
};

struct drv_usb_iso_packet {
	size_t offset;
	size_t length;
	size_t actual_length;
	enum drv_usb_iso_status status;
};

struct drv_usb_id {
	uint32_t match_flags;
	uint16_t vendor;
	uint16_t product;
	uint16_t release_minimum;
	uint16_t release_maximum;
	uint8_t device_class;
	uint8_t device_subclass;
	uint8_t device_protocol;
	uint8_t interface_class;
	uint8_t interface_subclass;
	uint8_t interface_protocol;
	uint8_t interface_number;
	uintptr_t driver_data;
};

typedef void (
	*drv_usb_urb_callback_t)(
	struct drv_usb_urb *,
	void *);
typedef int (
	*drv_usb_bus_iterator_t)(
	struct drv_usb_bus *,
	void *);
typedef int (
	*drv_usb_device_iterator_t)(
	struct drv_usb_device *,
	void *);
typedef int (
	*drv_usb_interface_iterator_t)(
	struct drv_usb_interface *,
	void *);

/*
 * A function driver binds to one interface in the active configuration.
 * A composite device may therefore be served by several different drivers.
 */
struct drv_usb_driver {
	const char *name;
	const struct drv_usb_id *ids;
	size_t id_count;
	/* Matching is observational and may run against a retained inactive
	 * configuration while the core chooses which configuration to select. */
	int (
		*match)(
		struct drv_usb_interface *,
		const struct drv_usb_id *);
	int (
		*attach)(
		struct drv_usb_interface *,
		const struct drv_usb_id *);
	int (
		*detach)(
		struct drv_usb_interface *,
		unsigned);
	int (
		*suspend)(
		struct drv_usb_interface *);
	int (
		*resume)(
		struct drv_usb_interface *);
	void (
		*shutdown)(
		struct drv_usb_interface *);
	/* Checked terminal stop, without destroying referenced class/media objects.
	 * Called after admission closes and before device/HCD DMA quiescence.
	 * Must join class workers and finish callbacks; errors retain all owners.
	 * Unlike detach, successful quiesce keeps the binding until reset. */
	int (
		*quiesce)(
		struct drv_usb_interface *);
	uintptr_t private_data[4];
};

/*
 * Host controller contract.  The USB core owns enumeration, descriptor
 * parsing, address assignment, driver binding, timeouts, and completion
 * delivery.  The HCD owns hardware scheduling and root-hub operations.
 */
struct drv_usb_hcd_ops {
	int (*start)(struct drv_usb_hcd *);

	/*
	 * Optional checked stop barrier.  A failure keeps the registered bus and
	 * all HCD-owned resources so the driver can retry or remain quarantined.
	 */
	int (*quiesce)(struct drv_usb_hcd *);

	/*
	 * Release resources after quiesce, or perform the legacy unchecked stop
	 * for controllers which do not provide a quiesce callback.
	 */
	void (*stop)(struct drv_usb_hcd *);

	int (*device_enable)(struct drv_usb_hcd *, struct drv_usb_device *);
	int (*device_set_address)(struct drv_usb_hcd *, struct drv_usb_device *, unsigned);

	/*
	 * Optional checked device-DMA barrier.  On failure the USB core keeps
	 * the device and every HCD-owned resource quarantined for a later retry.
	 */
	int (*device_quiesce)(struct drv_usb_hcd *, struct drv_usb_device *);

	/*
	 * Release resources only after device_quiesce succeeds, or perform the
	 * legacy unchecked teardown when device_quiesce is not implemented.
	 */
	void (*device_disable)(struct drv_usb_hcd *, struct drv_usb_device *);

	/*
	 * Zero accepts HCD ownership and requires exactly one call to
	 * drv_usb_hcd_complete(); completion may be synchronous but an accepted
	 * enqueue must still return zero.  A nonzero return leaves ownership with
	 * the core and forbids completion for that enqueue attempt.
	 */
	int (*urb_enqueue)(struct drv_usb_hcd *, struct drv_usb_urb *);

	/*
	 * Zero retires the HCD request and transfers terminal publication and
	 * ownership release to the core, so the HCD must not complete it afterward.
	 * A nonzero return leaves the accepted request under the normal completion
	 * contract.  On an endpoint with a queue depth above one, a dequeue
	 * retires every URB queued there: the HCD completes the others itself
	 * (CANCELLED, or DISCONNECTED in a teardown), and the core publishes
	 * the one asked for after them.
	 */
	int (*urb_dequeue)(struct drv_usb_hcd *, struct drv_usb_urb *);

	/*
	 * Endpoint callbacks are a pair: both must be supplied, or both omitted
	 * by HCDs whose schedules need no endpoint-level programming.  A failed
	 * enable must leave the endpoint disabled and without HCD-owned resources;
	 * the USB core compensates only endpoints whose enable returned success.
	 */
	int (*endpoint_streams)(struct drv_usb_hcd *, struct drv_usb_endpoint *, unsigned maximum_stream_id, unsigned *changed);

	int (*endpoint_enable)(struct drv_usb_hcd *, struct drv_usb_endpoint *);

	/*
	 * A checked disable is required for safe alternate/configuration
	 * transitions.  Failure means the endpoint and all of its HCD-owned
	 * resources remain enabled and reachable by the old setting.
	 */
	int (*endpoint_disable)(struct drv_usb_hcd *, struct drv_usb_endpoint *);

	/*
	 * Reset host-side ring/toggle state only after the USB core has proved a
	 * device-side endpoint reset.  Every HCD must provide this operation.
	 */
	int (*endpoint_reset)(struct drv_usb_hcd *, struct drv_usb_endpoint *);

	uint32_t (*frame_number)(struct drv_usb_hcd *);
	int (*root_hub_status)(struct drv_usb_hcd *, void *, size_t, size_t *);
	int (*root_hub_control)(struct drv_usb_hcd *,const struct drv_usb_control_request *, void *, size_t, size_t *);

	/*
	 * Optional controller-specific synchronous root-port reset.  The callback
	 * returns only after the port is enabled at its usable link state.
	 */
	int (*root_port_reset)(struct drv_usb_hcd *, unsigned);

	/*
	 * Optional: makes a root port report that its connection changed, so
	 * that the core takes the device on it away and enumerates the port
	 * again (a logical disconnect and connect).  The port is 1..the root
	 * port count.  It only records the change and wakes the thread that
	 * serves the root hub; it does not sleep, so it may be called from any
	 * context.
	 */
	int (*root_port_relink)(struct drv_usb_hcd *, unsigned);

	/*
	 * Paired optional callbacks: reserve while idle, release only after retirement.
	 * The core owns the returned opaque reservation until the last URB reference.
	 */
	int (*urb_reserve)(struct drv_usb_hcd *, struct drv_usb_urb *, size_t, void **);
	void (*urb_unreserve)(struct drv_usb_hcd *, void *);

	/*
	 * Optional CPU view owned by the opaque reservation through final retirement.
	 * The core borrows this pointer; it must never free it independently.
	 */
	void *(*urb_reserve_buffer)(struct drv_usb_hcd *, void *, size_t *);

	/*
	 * Optional: tells the controller that a device is a hub with this many
	 * downstream ports, whether its transaction translators are one per
	 * port, and their think time (0..3, in units of 8 FS bit times), so
	 * that it can reach the devices below it.  Called by the core before
	 * any of those devices is enumerated.
	 */
	int (*hub_configure)(struct drv_usb_hcd *, struct drv_usb_device *, unsigned ports, unsigned multi_tt, unsigned think_time);

	/*
	 * Optional: reports the address a device answers to on the wire.  A
	 * controller that picks the address itself when it addresses the
	 * device (an xHC's Address Device command) provides it; the address
	 * the core numbered the device with is then not the one on the bus.
	 * A request that names the device to a hub (Clear_TT_Buffer) needs
	 * the wire address.  Without this op the core's address is the wire
	 * address.  Returns 0 and stores the address (1..127) in *address,
	 * or an error when the controller cannot tell.  Called from a
	 * process context.
	 */
	int (*device_bus_address)(struct drv_usb_hcd *, struct drv_usb_device *, unsigned *address);
};

struct drv_usb_hcd {
	const char *name;
	const struct drv_usb_hcd_ops *ops;
	struct drv_dma_device *dma;
	unsigned root_port_count;
	unsigned capabilities;
	uintptr_t private_data[6];
};

/*
 * Core and host-controller lifecycle.
 */

int
drv_usb_init(void);

void
drv_usb_shutdown(void);

int
drv_usb_hcd_register(
	struct drv_usb_hcd *hcd,
	struct drv_usb_bus **result);

int
drv_usb_hcd_unregister(
	struct drv_usb_hcd *hcd);

int
drv_usb_hcd_root_hub_changed(
	struct drv_usb_hcd *hcd);

void
drv_usb_hcd_complete(
	struct drv_usb_hcd *hcd,
	struct drv_usb_urb *urb,
	enum drv_usb_urb_status status,
	size_t actual);

/*
 * Completes a transfer whose error stopped its endpoint in the host
 * controller.  The endpoint takes no transfer until
 * drv_usb_endpoint_clear_halt resets it, so the core latches a bulk or
 * interrupt endpoint as halted before it publishes the end, and the next
 * submit is refused with EPIPE as after a STALL.
 */
void
drv_usb_hcd_complete_halted(
	struct drv_usb_hcd *hcd,
	struct drv_usb_urb *urb,
	enum drv_usb_urb_status status,
	size_t actual);

/*
 * Hubs below the root.
 *
 * A hub class driver reads its hub's ports through these operations, in
 * the form of the hub class requests: port_status returns wPortStatus in
 * the low 16 bits and wPortChange in the high 16, clear_feature clears one
 * port feature (such as C_PORT_CONNECTION), and port_reset resets a port
 * and returns once it is enabled or has failed.
 */
struct drv_usb_hub_ops {
	int (*port_status)(void *context, unsigned port, uint32_t *status);
	int (*clear_feature)(void *context, unsigned port, uint16_t feature);
	int (*port_reset)(void *context, unsigned port);
};

/*
 * Makes a hub device's ports known to the core, tells the controller, and
 * enumerates what is already connected.  The operations and context stay
 * borrowed until the hub device is destroyed; the core destroys the
 * devices below a hub before it detaches the hub's own driver.
 *
 * This and drv_usb_hub_changed() only try to take the core's topology
 * lock: EBUSY means the core is busy (possibly destroying this hub), and
 * the caller retries later from its own thread.  ENODEV means the hub is
 * going away.  Neither may be called from a driver's attach or detach.
 */
int
drv_usb_hub_attach_ports(
	struct drv_usb_device *hub,
	const struct drv_usb_hub_ops *ops,
	void *context,
	unsigned port_count,
	unsigned multi_tt,
	unsigned think_time);

/* Rescans a hub's ports after it reported a change. */
int
drv_usb_hub_changed(
	struct drv_usb_device *hub);

/*
 * Bus, device, and interface enumeration.
 */

int
drv_usb_foreach_bus(
	drv_usb_bus_iterator_t fn,
	void *argument);

int
drv_usb_foreach_device(
	drv_usb_device_iterator_t fn,
	void *a);

int
drv_usb_bus_foreach_device(
	struct drv_usb_bus *b,
	drv_usb_device_iterator_t fn,
	void *a);

int
drv_usb_device_foreach_interface(
	struct drv_usb_device *d,
	drv_usb_interface_iterator_t fn,
	void *a);

struct drv_usb_device *
drv_usb_find_device(
	unsigned bus,
	unsigned address);

/*
 * Describes the device at one position of the enumeration for /dev/system.
 * Reports ENOENT past the last device.
 */
struct system_usb_device_info;
int
drv_usb_system_describe(
	uint32_t index,
	struct system_usb_device_info *info);

unsigned
drv_usb_bus_number(
	const struct drv_usb_bus *b);

struct drv_usb_hcd *
drv_usb_bus_hcd(
	const struct drv_usb_bus *b);

struct drv_usb_device *
drv_usb_bus_root_hub(
	const struct drv_usb_bus *b);

/*
 * Device identity, topology, state, and standard requests.
 */

struct drv_usb_bus *
drv_usb_device_bus(
	const struct drv_usb_device *d);

struct drv_usb_device *
drv_usb_device_parent(
	const struct drv_usb_device *d);

unsigned
drv_usb_device_address(
	const struct drv_usb_device *d);

unsigned
drv_usb_device_port(
	const struct drv_usb_device *d);

enum drv_usb_speed
drv_usb_device_speed(
	const struct drv_usb_device *d);

enum drv_usb_device_state
drv_usb_device_state(
	const struct drv_usb_device *d);

const struct drv_usb_device_descriptor *
drv_usb_device_descriptor(
	const struct drv_usb_device *d);

/*
 * HCD teardown barrier: nonzero while an accepted URB is still owned by the
 * controller or is between HCD dequeue and USB-core terminal publication.
 */

unsigned
drv_usb_device_hcd_urb_count(
	const struct drv_usb_device *d);

/*
 * HCD-only lifecycle observation.  A true result means USB-core admission is
 * permanently closed and an endpoint cancelled by teardown must not be
 * restarted merely to release its retired request.  The device remains alive
 * through the accepted URB's HCD ownership while this accessor is used.
 */

int
drv_usb_device_is_tearing_down(
	const struct drv_usb_device *d);

/*
 * Public HCD behavior only; callers must not inspect an opaque controller's
 * name, ops table, or private data to infer concurrency support.
 */

unsigned
drv_usb_device_hcd_capabilities(
	const struct drv_usb_device *d);

/*
 * Host-controller-private association.  USB lifecycle ownership, not this
 * raw value, keeps the associated object alive.
 */

uintptr_t
drv_usb_device_hcd_data(
	const struct drv_usb_device *d,
	unsigned n);

int
drv_usb_device_set_hcd_data(
	struct drv_usb_device *d,
	unsigned n,
	uintptr_t value);

struct drv_dma_device *
drv_usb_device_dma(
	struct drv_usb_device *d);

int
drv_usb_device_reset(
	struct drv_usb_device *d);

/*
 * Takes a device on a root port away and enumerates the port again, as if
 * it were unplugged and plugged in: the class drivers bound to it are
 * detached and attached again to the new device.  It only asks and does not
 * wait.  It takes the locks of the host controller, so a caller must not
 * hold any lock of the controller; it takes spinlocks only, so any other
 * context may call it.  Zero means the request was made, or an earlier one
 * for the port is still on its way and takes the device too.  ENOTSUP: the
 * device is not on a root port, or the controller cannot do it.  ENODEV: the
 * device is already going away.  EBUSY: the port was relinked too often
 * lately and the device is left out of use until it is plugged in again.
 */
int
drv_usb_device_relink(
	struct drv_usb_device *d);

/* Select by bConfigurationValue, zero returns the device to Address state. */
int
drv_usb_device_set_configuration(
	struct drv_usb_device *d,
	unsigned configuration_value);

/*
 * language_id zero discovers the first advertised LANGID.  The result is
 * bounded, NUL-terminated UTF-8.
 */
int
drv_usb_device_get_string(
	struct drv_usb_device *d,
	unsigned string_index,
	unsigned language_id,
	char *buffer,
	size_t capacity);

int
drv_usb_control(
	struct drv_usb_device *d,
	uint8_t rt,
	uint8_t r,
	uint16_t v,
	uint16_t i,
	void *b,
	size_t n,
	unsigned t,
	size_t *a);

/*
 * Configuration and interface descriptor access.
 */

const struct drv_usb_configuration_descriptor *
drv_usb_configuration_descriptor(
	const struct drv_usb_configuration *c);

unsigned
drv_usb_device_configuration_count(
	const struct drv_usb_device *d);

struct drv_usb_configuration *
drv_usb_device_configuration(
	struct drv_usb_device *d,
	unsigned i);

struct drv_usb_configuration *
drv_usb_device_active_configuration(
	struct drv_usb_device *d);

const void *
drv_usb_configuration_raw_descriptors(
	const struct drv_usb_configuration *c,
	size_t *length);

unsigned
drv_usb_configuration_interface_count(
	const struct drv_usb_configuration *c);

struct drv_usb_interface *
drv_usb_configuration_interface(
	struct drv_usb_configuration *c,
	unsigned index);

struct drv_usb_interface *
drv_usb_configuration_find_interface(
	struct drv_usb_configuration *c,
	unsigned interface_number);

unsigned
drv_usb_configuration_iad_count(
	const struct drv_usb_configuration *c);

const struct drv_usb_interface_association_descriptor *
drv_usb_configuration_iad(
	const struct drv_usb_configuration *c,
	unsigned index);

struct drv_usb_device *
drv_usb_interface_device(
	const struct drv_usb_interface *i);

const struct drv_usb_interface_descriptor *
drv_usb_interface_descriptor(
	const struct drv_usb_interface *i);

unsigned
drv_usb_interface_number(
	const struct drv_usb_interface *i);

unsigned
drv_usb_interface_alternate_count(
	const struct drv_usb_interface *i);

const struct drv_usb_host_interface *
drv_usb_interface_active_alternate(
	const struct drv_usb_interface *i);

const struct drv_usb_host_interface *
drv_usb_interface_alternate(
	const struct drv_usb_interface *i,
	unsigned index);

const struct drv_usb_host_interface *
drv_usb_interface_find_alternate(
	const struct drv_usb_interface *i,
	unsigned alternate_setting);

int
drv_usb_interface_set_alternate(
	struct drv_usb_interface *i,
	unsigned alternate_setting);

int
drv_usb_interface_claim(
	struct drv_usb_interface *owner,
	struct drv_usb_interface *target);

int
drv_usb_interface_release(
	struct drv_usb_interface *owner,
	struct drv_usb_interface *target);

struct drv_usb_interface *
drv_usb_interface_claimed_by(
	const struct drv_usb_interface *i);

struct drv_usb_driver *
drv_usb_interface_driver(
	const struct drv_usb_interface *i);

void *
drv_usb_interface_driver_data(
	const struct drv_usb_interface *i);

int
drv_usb_interface_set_driver_data(
	struct drv_usb_interface *i,
	void *d);

/*
 * Alternate-setting descriptor access.  Extra descriptors are retained in
 * their original byte representation and order, excluding the interface,
 * endpoint, SuperSpeed companion, and IAD descriptors represented by typed
 * accessors elsewhere in this interface.
 */

const struct drv_usb_interface_descriptor *
drv_usb_host_interface_descriptor(
	const struct drv_usb_host_interface *h);

unsigned
drv_usb_host_interface_endpoint_count(
	const struct drv_usb_host_interface *h);

struct drv_usb_endpoint *
drv_usb_host_interface_endpoint(
	const struct drv_usb_host_interface *h,
	unsigned index);

unsigned
drv_usb_host_interface_extra_count(
	const struct drv_usb_host_interface *h);

int
drv_usb_host_interface_extra(
	const struct drv_usb_host_interface *h,
	unsigned index,
	const void **descriptor,
	size_t *length);

/*
 * Endpoint discovery and properties.
 */

unsigned
drv_usb_interface_endpoint_count(
	const struct drv_usb_interface *i);

struct drv_usb_endpoint *
drv_usb_interface_endpoint(
	struct drv_usb_interface *i,
	unsigned n);

struct drv_usb_endpoint *
drv_usb_interface_find_endpoint(
	struct drv_usb_interface *i,
	enum drv_usb_transfer_type t,
	uint8_t dir,
	struct drv_usb_endpoint *after);

struct drv_usb_device *
drv_usb_endpoint_device(
	const struct drv_usb_endpoint *endpoint);

const struct drv_usb_endpoint_descriptor *
drv_usb_endpoint_descriptor(
	const struct drv_usb_endpoint *e);

enum drv_usb_transfer_type
drv_usb_endpoint_type(
	const struct drv_usb_endpoint *e);

uint8_t
drv_usb_endpoint_address(
	const struct drv_usb_endpoint *e);

uint16_t
drv_usb_endpoint_max_packet_size(
	const struct drv_usb_endpoint *e);

uint8_t
drv_usb_endpoint_maximum_burst(
	const struct drv_usb_endpoint *e);

const struct drv_usb_superspeed_endpoint_companion_descriptor *
drv_usb_endpoint_superspeed_companion(
	const struct drv_usb_endpoint *e);

bool
drv_usb_endpoint_is_input(
	const struct drv_usb_endpoint *e);

uintptr_t
drv_usb_endpoint_hcd_data(
	const struct drv_usb_endpoint *e,
	unsigned n);

int
drv_usb_endpoint_set_hcd_data(
	struct drv_usb_endpoint *e,
	unsigned n,
	uintptr_t value);

int drv_usb_endpoint_configure_streams(struct drv_usb_endpoint *endpoint,
    unsigned maximum_stream_id);

/*
 * Lets a bound class driver keep up to depth URBs of one bulk endpoint on
 * the bus at once (1 to DRV_USB_ENDPOINT_QUEUE_MAX).  An HCD with
 * DRV_USB_HCD_CAP_QUEUED_BULK completes them in submission order; a STALL
 * or other halt of one ends those behind it, and a cancel of one cancels
 * them all (see urb_dequeue).  *granted receives the depth the HCD gives,
 * 1 without that capability.  The depth returns to 1 when the interface's
 * driver is unbound.
 */
int
drv_usb_endpoint_set_queue_depth(
	struct drv_usb_endpoint *endpoint,
	unsigned depth,
	unsigned *granted);

unsigned
drv_usb_endpoint_queue_depth(
	const struct drv_usb_endpoint *endpoint);

/*
 * Clears a bulk or interrupt endpoint's halt on the device and the host
 * controller, with its transfers drained.  An endpoint the core has not
 * latched halted (neither a STALL nor a transfer error the host controller
 * stopped the endpoint on, reported by drv_usb_hcd_complete_halted, was
 * seen) is left as it is and 0 is reported, so that the device's data
 * toggle or sequence number and the controller's stay in step.
 */
int
drv_usb_endpoint_clear_halt(
	struct drv_usb_endpoint *endpoint);

/*
 * Asynchronous USB Request Block (URB) allocation and submission.
 */

struct drv_usb_urb *
drv_usb_urb_alloc(
	struct drv_usb_device *d,
	struct drv_usb_endpoint *e,
	unsigned iso_count);

/*
 * Synchronous staging remains alive under the HCD reference after a failed
 * cancel. Reserve outside reclaim/driver locks; setup rejects oversized data,
 * and callbacks except for a transfer in the staging itself. Failed wait may retain ownership and setup then returns EBUSY.
 * Caller memory is never touched by a late completion.
 */
int
drv_usb_urb_reserve_sync(struct drv_usb_urb *urb, size_t capacity);

/*
 * Reserves both synchronous core staging and HCD request/DMA atomically.
 * Requires exclusive idle caller ownership; failure retains the prior reservation.
 * A reserved URB is set up with a callback only for a transfer in its
 * reserved staging (drv_usb_urb_reserved_buffer), which then needs neither an
 * allocation nor a copy at each submission.
 */
int
drv_usb_urb_reserve_transfer(struct drv_usb_urb *urb, size_t capacity);

/*
 * Lends a reserved URB's staging and its capacity to the URB's owner, which
 * may fill or read it while the URB is idle; NULL without a reservation.
 * The staging lives as long as the URB.
 */
void *
drv_usb_urb_reserved_buffer(const struct drv_usb_urb *urb, size_t *capacity);

/*
 * HCD accessor: valid only while the caller holds the URB's ownership/reference.
 */
void *
drv_usb_urb_transfer_reservation(const struct drv_usb_urb *urb);

void
drv_usb_urb_free(
	struct drv_usb_urb *u);

/*
 * Describes a transfer of bulk, interrupt or control data (and the buffer
 * of an isochronous one).  Only an idle URB its owner holds: EBUSY while
 * the host controller, or the core's time-limit thread, still has it.
 *
 * t is the transfer's time limit in milliseconds, 0 for none.  A URB with a
 * callback is ended by the core once the limit has passed: a thread of the
 * core cancels it and it completes DRV_USB_URB_TIMEOUT.  The limit counts from
 * drv_usb_urb_submit, so a transfer queued behind others on its endpoint
 * spends it waiting too, and the end may come later than the limit while the
 * thread cancels other transfers or waits on a controller (one thread serves
 * every bus).  A transfer that ends DRV_USB_URB_TIMEOUT reports no data, even
 * when part or all of it was moved.  On a controller that cancels a whole
 * endpoint at once (xHCI), the other transfers queued there end
 * DRV_USB_URB_CANCELLED.  A URB without a callback is timed by
 * drv_usb_urb_wait instead.  An isochronous URB with a callback takes no
 * limit: t must be 0, or this returns EINVAL.
 *
 * After a limited transfer ends, drv_usb_urb_drain and
 * drv_usb_urb_retired may say it is still in use for a little while,
 * until the time-limit thread has let it go.  A thread that sleeps until
 * drv_usb_urb_retired says 1 must also wake on a timer.
 */
int
drv_usb_urb_setup(
	struct drv_usb_urb *u,
	void *b,
	size_t n,
	unsigned f,
	unsigned t,
	drv_usb_urb_callback_t cb,
	void *a);

/*
 * Exclusive idle owner only, as for setup. Nonzero streams require SuperSpeed
 * bulk and HCD capability. The HCD must additionally validate the configured
 * stream context at enqueue. Ordinary setup always returns to stream zero.
 */
int
drv_usb_urb_setup_stream(
	struct drv_usb_urb *u,
	unsigned stream_id,
	void *b,
	size_t n,
	unsigned f,
	unsigned t,
	drv_usb_urb_callback_t cb,
	void *a);

unsigned
drv_usb_urb_stream_id(
	const struct drv_usb_urb *u);

int
drv_usb_urb_setup_control(
	struct drv_usb_urb *u,
	const struct drv_usb_control_request *r,
	void *b,
	size_t n,
	unsigned t,
	drv_usb_urb_callback_t cb,
	void *a);

int
drv_usb_urb_setup_control_flags(
	struct drv_usb_urb *u,
	const struct drv_usb_control_request *r,
	void *b,
	size_t n,
	unsigned f,
	unsigned t,
	drv_usb_urb_callback_t cb,
	void *a);

/*
 * Describes the packets of an isochronous transfer whose buffer
 * drv_usb_urb_setup gave: each within the buffer and not empty.
 *
 * The isochronous contract: the URB's callback
 * may run while the host controller's command gate is held, so it only
 * wakes a thread (it never submits, cancels or calls into the HCD).
 * Cancelling one URB of an isochronous endpoint ends every URB queued on
 * it: the others' callbacks come before the cancel returns, each
 * CANCELLED; EALREADY from a cancel still means the endpoint was emptied.
 * Their order is not to be relied on; count the URBs in flight.
 */
int
drv_usb_urb_setup_isochronous(
	struct drv_usb_urb *u,
	struct drv_usb_iso_packet *p,
	unsigned n);

/* The packets of an isochronous URB, for its host controller driver. */
unsigned
drv_usb_urb_iso_count(
	const struct drv_usb_urb *u);

int
drv_usb_urb_iso_packet(
	const struct drv_usb_urb *u,
	unsigned index,
	size_t *offset,
	size_t *length);

/* The host controller driver gives a packet its result before it completes the URB. */
void
drv_usb_urb_iso_result_set(
	struct drv_usb_urb *u,
	unsigned index,
	size_t actual,
	enum drv_usb_iso_status status);

/* A finished packet's result, for the class driver. */
int
drv_usb_urb_iso_result(
	const struct drv_usb_urb *u,
	unsigned index,
	size_t *actual,
	enum drv_usb_iso_status *status);

int
drv_usb_urb_submit(
	struct drv_usb_urb *u);

int
drv_usb_urb_cancel(
	struct drv_usb_urb *u);

int
drv_usb_urb_wait(
	struct drv_usb_urb *u);

/*
 * Join an asynchronous URB without initiating cancellation.  Success means
 * it is terminal, HCD ownership was dropped after any callback returned, and
 * the core's time-limit thread no longer holds it.
 * timeout_ms zero waits indefinitely.  A timed-out caller retains the whole
 * URB/callback graph and may retry.  A callback must not drain its own URB.
 */
int
drv_usb_urb_drain(
	struct drv_usb_urb *u,
	unsigned timeout_ms);

/*
 * Tells, without waiting, whether drv_usb_urb_drain would return 0 now:
 * the URB is terminal, the HCD has dropped it and the core's time-limit thread
 * no longer holds it.  A thread above the default priority waits on it asleep
 * instead of draining, which yields in a loop.
 */
int
drv_usb_urb_retired(
	const struct drv_usb_urb *u);

/*
 * Synchronous URBs have no callback. Success includes HCD retirement.
 * With reserve_sync (or zero data), failed cancellation returns finitely:
 * caller memory is isolated, but setup remains EBUSY until checked retirement.
 * Unbuffered callers must retain their buffer through the ownership barrier.
 */
int
drv_usb_urb_wait_reusable(
	struct drv_usb_urb *u);

enum drv_usb_urb_status
drv_usb_urb_status(
	const struct drv_usb_urb *u);

size_t
drv_usb_urb_actual_length(
	const struct drv_usb_urb *u);

void *
drv_usb_urb_buffer(
	const struct drv_usb_urb *u);

/*
 * The times of one transfer while hw.usb.trace is on, in nanoseconds of the
 * monotonic counter: when it was handed to the host controller, when the
 * controller reported it finished (0 when the controller's driver does not
 * say), and when the USB core published its end.  All are 0 for a transfer
 * submitted while tracing was off.
 */
struct drv_usb_urb_trace {
	uint64_t submitted_ns;
	uint64_t event_ns;
	uint64_t completed_ns;
};

/*
 * Reports whether hw.usb.trace has any of the given HW_USB_TRACE_ bits.
 */
int
drv_usb_trace_enabled(
	uint64_t bits);

/*
 * Reads the monotonic counter in nanoseconds, the clock of the traces.
 */
uint64_t
drv_usb_trace_now_ns(void);

/*
 * Notes, for a traced transfer, that its controller reported it finished;
 * a host controller driver calls it when it takes the transfer's event.
 */
void
drv_usb_urb_trace_event(
	struct drv_usb_urb *u);

/*
 * Copies the times of a transfer's last submission.
 */
void
drv_usb_urb_trace_read(
	const struct drv_usb_urb *u,
	struct drv_usb_urb_trace *trace);

size_t
drv_usb_urb_length(
	const struct drv_usb_urb *u);

unsigned
drv_usb_urb_flags(
	const struct drv_usb_urb *u);

const struct drv_usb_control_request *
drv_usb_urb_control_request(
	const struct drv_usb_urb *u);

void *
drv_usb_urb_hcd_data(
	const struct drv_usb_urb *u);

int
drv_usb_urb_set_hcd_data(
	struct drv_usb_urb *u,
	void *d);

struct drv_usb_device *
drv_usb_urb_device(
	const struct drv_usb_urb *u);

struct drv_usb_endpoint *
drv_usb_urb_endpoint(
	const struct drv_usb_urb *u);

/*
 * Convenient synchronous transfers implemented on top of URBs.
 */
int
drv_usb_bulk(
	struct drv_usb_device *d,
	struct drv_usb_endpoint *e,
	void *b,
	size_t n,
	unsigned t,
	size_t *a);

int
drv_usb_interrupt(
	struct drv_usb_device *d,
	struct drv_usb_endpoint *e,
	void *b,
	size_t n,
	unsigned t,
	size_t *a);

/*
 * Built-in interface-driver registry and matching.
 */
int
drv_usb_driver_register(
	struct drv_usb_driver *d);

int
drv_usb_driver_unregister(
	struct drv_usb_driver *d);

int
drv_usb_interface_probe(
	struct drv_usb_interface *i);

int
drv_usb_interface_detach(
	struct drv_usb_interface *i,
	unsigned f);

int
drv_usb_id_match(
	const struct drv_usb_id *id,
	const struct drv_usb_interface *i);

const struct drv_usb_id *
drv_usb_driver_find_id(
	const struct drv_usb_driver *d,
	const struct drv_usb_interface *i);

void
drv_usb_dump(void);

#endif
