/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* XXX: Need coding style fitting. */

/*
 * Integrated USB CDC ECM network driver
 *
 * Each transfer runs in the staging its host controller reserved for it
 * at attach where the controller reserves staging, so putting a transfer
 * back on the bus allocates nothing.  A rearm refused for want of
 * resources (memory, a busy controller) is not a failure of the device:
 * the transfer waits, and the adapter's worker asks a poll to try again
 * each second until it goes.  Only a failure of the device quarantines
 * the adapter, and a stop that takes every transfer back (the interface
 * taken down) ends the quarantine.
 *
 * A transfer that stays refused after a halt, in either direction or on
 * the notification endpoint, is not left to the interface being taken down
 * and up: while the interface is up, the worker stops the adapter, clears
 * the halt of every endpoint and starts it again, and tries once more every
 * DRV_USB_NET_RECOVERY_MS when that fails.
 */

#include <drivers/usb/usb-cdc-ecm.h>
#include <drivers/usb/usb-cdc-notification.h>
#include <drivers/usb/usb-net-recovery.h>
#include <drivers/usb/usb.h>
#include <uapi/errno.h>
#include <drivers/kapi/atomic.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/net/net-device.h>
#include <drivers/kapi/net/packet-buf.h>
#include <drivers/kapi/thread.h>
#include <limits.h>
#include "drivers/kapi/klog.h"
#include "drivers/kapi/kmem.h"
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/sched-priority.h>

#define ECM_COMMUNICATION_CLASS 0x02U
#define ECM_COMMUNICATION_SUBCLASS 0x06U
#define ECM_COMMUNICATION_PROTOCOL 0x00U
#define ECM_DATA_CLASS 0x0aU
#define ECM_DATA_SUBCLASS 0x00U
#define ECM_DATA_PROTOCOL 0x00U

#define ECM_CS_INTERFACE 0x24U
#define ECM_HEADER_DESCRIPTOR 0x00U
#define ECM_UNION_DESCRIPTOR 0x06U
#define ECM_ETHERNET_DESCRIPTOR 0x0fU

#define ECM_SET_ETHERNET_PACKET_FILTER 0x43U
#define ECM_FILTER_ALL_MULTICAST 0x0002U
#define ECM_FILTER_DIRECTED 0x0004U
#define ECM_FILTER_BROADCAST 0x0008U

#define ECM_NOTIFICATION_SIZE DRV_USB_CDC_NOTIFICATION_TRANSFER
#define ECM_ETHERNET_HEADER_SIZE 14U
#define ECM_MTU 1500U
#define ECM_FRAME_SIZE (ECM_ETHERNET_HEADER_SIZE + ECM_MTU)
#define ECM_FRAME_MAX (ECM_ETHERNET_HEADER_SIZE + NET_MTU_MAX)

/*
 * Frames held while the one transmit transfer is busy.  The packet pool is
 * small and shared by the whole stack, so the queue stays short; a burst
 * of acknowledgements fits, and only a longer one is dropped.
 */
#define ECM_TX_QUEUE_MAX 8U
#define ECM_TRANSFER_TIMEOUT_MS 5000U
#define ECM_CONTROL_TIMEOUT_MS 1000U
#define ECM_REARM_WAIT_MS 1000U

/* How many times a clear of a halt is tried while the interface still has a transfer on the bus. */
#define ECM_CLEAR_TRIES 10U

/* How long to wait between two tries of a clear, in milliseconds. */
#define ECM_CLEAR_STEP_MS 5U
#define ECM_COMPLETION_KINDS 3U

#define ECM_COMPLETION_TX 0U
#define ECM_COMPLETION_NOTIFICATION 1U
#define ECM_COMPLETION_RX 2U

struct ecm_binding {
	struct drv_usb_device *device;
	struct drv_usb_interface *control;
	struct drv_usb_interface *data;
	struct drv_usb_endpoint *notification;
	struct drv_usb_endpoint *bulk_in;
	struct drv_usb_endpoint *bulk_out;
	unsigned data_alternate;
	uint8_t mac_string;
	uint16_t max_segment_size;
};

struct ecm_adapter {
	struct drv_usb_device *usb_device;
	struct drv_usb_interface *control;
	struct drv_usb_interface *data;
	struct drv_usb_endpoint *notification_endpoint;
	struct drv_usb_endpoint *bulk_in;
	struct drv_usb_endpoint *bulk_out;
	struct drv_usb_urb *notification_urb;
	struct drv_usb_urb *rx_urb;
	struct drv_usb_urb *tx_urb;
	struct net_device *net_device;
	struct spinlock lock;
	/*
	 * The buffers the transfers run in: each transfer's own reserved
	 * staging when the host controller reserves it (buffers_reserved),
	 * which goes with the transfer and needs no allocation at a
	 * submission, and otherwise blocks of the driver's.
	 */
	uint8_t *notification_buffer;
	uint8_t *rx_buffer;
	uint8_t *tx_buffer;
	unsigned buffers_reserved;
	unsigned data_alternate;
	uint16_t bulk_out_max_packet_size;
	/*
	 * The longest frame either way: the descriptor's wMaxSegmentSize,
	 * within what the packet pool holds.  The receive transfer is armed
	 * for it rounded up to whole packets and one packet more, whatever
	 * the MTU, so a frame that fills its last packet and the
	 * zero-length packet after it end in one transfer.
	 */
	size_t frame_max;
	size_t rx_length;
	unsigned ready;
	unsigned starts_active;
	unsigned polls_active;
	unsigned poll_cursor;
	unsigned opened;
	unsigned closing;
	unsigned stopping;
	/*
	 * Set when a transfer failed for a fault of the device, or a stop
	 * could not take every transfer back; it keeps the adapter down until
	 * a stop that takes them all back: the worker's recovery, or the
	 * interface taken down and up.
	 */
	unsigned quarantined;
	/*
	 * Under the lock: want_open is set from the open of the interface to
	 * its close, so the worker never opens an interface the stack took
	 * down.  recovery says whether the transfers stopped and the worker
	 * must stop the adapter, clear the halt of its endpoints and start it
	 * again, and when the next attempt is due.
	 */
	unsigned want_open;
	struct drv_usb_net_recovery recovery;
	unsigned notification_ready;
	unsigned rx_ready;
	unsigned tx_ready;
	unsigned notification_rearm;
	unsigned rx_rearm;
	unsigned notification_rearm_active;
	unsigned rx_rearm_active;
	/*
	 * Under the lock: *_rearm_wait is set while a rearm refused for want
	 * of resources waits for the worker, which clears it and asks a poll
	 * a second later (a poll does not spin on it); *_starved, while such
	 * a refusal has been told and the transfer is not back on.
	 */
	unsigned notification_rearm_wait;
	unsigned rx_rearm_wait;
	unsigned notification_starved;
	unsigned rx_starved;
	/*
	 * Under the lock: the link the device told last (its NetworkConnection
	 * notification), and whether the driver took the carrier away for a
	 * quarantine; the next open gives the device's word back.
	 */
	unsigned link_reported;
	unsigned carrier_cleared;
	/*
	 * The worker that asks the waiting rearms again, from attach to
	 * detach; worker_stopping, under the lock, ends it.
	 */
	struct thread *worker;
	unsigned worker_stopping;
	unsigned tx_busy;
	/*
	 * Frames waiting for the transmit transfer, linked through their
	 * next field and owned by the adapter.  The adapter lock guards the
	 * list; each transmit completion sends the head, and stop frees what
	 * is left.
	 */
	struct packet_buf *tx_queue_head;
	struct packet_buf *tx_queue_tail;
	unsigned tx_queue_count;
	int stop_error;
	uint32_t upstream_bps;
	uint32_t downstream_bps;
	/*
	 * The notification transfer's length (one packet of an endpoint of
	 * short packets, BUG-222) and the start of a notification whose rest
	 * is still to come; the poll that takes the notification completion
	 * owns the reader, and open empties it before the transfer starts.
	 */
	size_t notification_length;
	struct drv_usb_cdc_notification_reader notification_reader;
};

static uint16_t ecm_le16(const uint8_t *bytes);
static size_t ecm_rx_length(size_t frame_max, unsigned max_packet_size);
static struct drv_usb_configuration * ecm_interface_configuration(struct drv_usb_interface *interface);
static int ecm_iad_covers(const struct drv_usb_interface_association_descriptor *iad, unsigned interface_number);
static int ecm_iad_consistent(struct drv_usb_configuration *configuration, unsigned control_number, unsigned data_number);
static int ecm_control_descriptors(const struct drv_usb_host_interface *alternate, unsigned control_number, unsigned *data_number, uint8_t *mac_string, uint16_t *max_segment_size);
static int ecm_find_notification(const struct drv_usb_host_interface *alternate, struct drv_usb_endpoint **result);
static int ecm_find_data_alternate(struct drv_usb_interface *data, struct drv_usb_endpoint **bulk_in, struct drv_usb_endpoint **bulk_out, unsigned *alternate_result);
static int ecm_binding_parse(struct drv_usb_interface *control, struct ecm_binding *binding);
static int ecm_hex(unsigned char character);
static int ecm_get_mac(const struct ecm_binding *binding, uint8_t mac[6]);
static int ecm_control(struct ecm_adapter *adapter, uint8_t request_type, uint8_t request, uint16_t value, void *buffer, size_t length, size_t *actual);
static int ecm_program_packet_filter(struct ecm_adapter *adapter);
static int ecm_clear_halt(struct drv_usb_endpoint *endpoint);
static void ecm_clear_halts(struct ecm_adapter *adapter);
static int ecm_start(struct ecm_adapter *adapter, struct net_device *device);
static void ecm_request_recover(struct ecm_adapter *adapter, const char *what, int error);
static int ecm_restart(struct ecm_adapter *adapter);
static void ecm_recover(struct ecm_adapter *adapter);
static int ecm_urb_status_error(enum drv_usb_urb_status status);
static int ecm_tx_status_is_error(enum drv_usb_urb_status status);
static void ecm_completion(struct drv_usb_urb *urb, void *argument);
static int ecm_start_urb(struct ecm_adapter *adapter, struct drv_usb_urb *urb, void *buffer, size_t length, unsigned flags);
static int ecm_cancel_and_drain(struct drv_usb_urb *urb);
static void ecm_wait_activity(struct ecm_adapter *adapter);
static int ecm_stop(struct ecm_adapter *adapter);
static int ecm_open(struct net_device *device);
static void ecm_close(struct net_device *device);
static int ecm_transmit(struct net_device *device, struct packet_buf *packet);
static int ecm_tx_submit(struct ecm_adapter *adapter, struct packet_buf *packet);
static void ecm_tx_queue_free(struct ecm_adapter *adapter);
static void ecm_notification_process(struct ecm_adapter *adapter);
static void ecm_notification_take(struct ecm_adapter *adapter, const struct drv_usb_cdc_notification *notification);
static int ecm_rearm(struct ecm_adapter *adapter, int notification);
static void ecm_sleep_ms(unsigned milliseconds);
static void ecm_worker(void *argument);
static int ecm_worker_start(struct ecm_adapter *adapter);
static int ecm_worker_join(struct ecm_adapter *adapter);
static int ecm_poll_enter(struct ecm_adapter *adapter);
static void ecm_poll_exit(struct ecm_adapter *adapter);
static int ecm_take_pending(struct ecm_adapter *adapter, unsigned *pending);
static void ecm_restore_pending(struct ecm_adapter *adapter, unsigned *pending);
static int ecm_take_rearm(struct ecm_adapter *adapter, int notification);
static int ecm_poll_tx_completion(struct ecm_adapter *adapter);
static int ecm_poll_notification_completion(struct ecm_adapter *adapter);
static int ecm_poll_rx_completion(struct net_device *device, struct ecm_adapter *adapter);
static int ecm_has_poll_work(struct ecm_adapter *adapter);
static unsigned ecm_poll_receive(struct net_device *device, unsigned budget);
static void ecm_release(void *driver_data);
static void ecm_set_ready(struct ecm_adapter *adapter, int ready);
static void ecm_urbs_free(struct ecm_adapter *adapter);
static int ecm_urbs_alloc(struct ecm_adapter *adapter);
static void ecm_buffers_free(struct ecm_adapter *adapter);
static int ecm_buffers_alloc(struct ecm_adapter *adapter);
static int ecm_buffers_reserve(struct ecm_adapter *adapter);
static int ecm_net_device_create(struct ecm_adapter *adapter, const uint8_t mac[6]);
static int ecm_attach(struct drv_usb_interface *interface, const struct drv_usb_id *id);
static int ecm_detach(struct drv_usb_interface *interface, unsigned flags);
static void ecm_shutdown(struct drv_usb_interface *interface);
static int ecm_match(struct drv_usb_interface *interface, const struct drv_usb_id *id);

static const struct net_device_ops ecm_net_ops = {
	.open = ecm_open,
	.close = ecm_close,
	.transmit = ecm_transmit,
	.poll_receive =
	ecm_poll_receive,
	.release = ecm_release
};

static const struct drv_usb_id ecm_ids[] = {
	{
		.match_flags = DRV_USB_ID_IF_CLASS | DRV_USB_ID_IF_SUBCLASS | DRV_USB_ID_IF_PROTOCOL,
		.interface_class = ECM_COMMUNICATION_CLASS,
		.interface_subclass = ECM_COMMUNICATION_SUBCLASS,
		.interface_protocol = ECM_COMMUNICATION_PROTOCOL
	}
};

static struct drv_usb_driver ecm_driver = {
	.name = "usb-cdc-ecm",
	.ids = ecm_ids,
	.id_count = sizeof(ecm_ids) / sizeof(ecm_ids[0]),
	.match = ecm_match,
	.attach = ecm_attach,
	.detach = ecm_detach,
	.shutdown = ecm_shutdown
};

/*
 * Registers this driver with the USB subsystem.
 */
int
drv_usb_cdc_ecm_driver_register(
	void)
{
	int error;

	/* Obtains the drv usb driver register result. */
	error = drv_usb_driver_register(&ecm_driver);

	/* Returns the computed result. */
	return error;
}

/* Reads a 16-bit field, least significant byte first. */
static uint16_t
ecm_le16(
	const uint8_t *bytes)
{
	/* Returns the computed result. */
	return (uint16_t)((uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8));
}

/*
 * The receive transfer's length for frames up to frame_max: whole packets
 * of the bulk-in endpoint and one packet more, so the zero-length packet
 * after a frame that fills its last packet ends the same transfer.
 */
static size_t
ecm_rx_length(
	size_t frame_max,
	unsigned max_packet_size)
{
	size_t packets;

	/* An endpoint that reports no packet size takes the frame as it is. */
	if (max_packet_size == 0)
		return frame_max;

	/* Whole packets for the frame, and the one after. */
	packets = (frame_max + max_packet_size - 1U) / max_packet_size;
	return (packets + 1U) * max_packet_size;
}

/* Reports the configuration an interface belongs to. */
static struct drv_usb_configuration *
ecm_interface_configuration(
	struct drv_usb_interface *interface)
{
	struct drv_usb_configuration *configuration;
	unsigned interface_index;
	struct drv_usb_device *device = drv_usb_interface_device(interface);
	unsigned configuration_index;

	/* Process each remaining element. */
	for (configuration_index = 0;
	     configuration_index < drv_usb_device_configuration_count(device);
	     configuration_index++) {
		configuration = drv_usb_device_configuration(
			device, configuration_index);

		/* Process each remaining element. */
		for (interface_index = 0;
		     interface_index <
		     drv_usb_configuration_interface_count(configuration);
		     interface_index++) {
			/* Checks the drv usb configuration interface result. */
			if (drv_usb_configuration_interface(configuration,
							    interface_index) ==
			    interface) {
				/* Returns the computed result. */
				return configuration;
			}
		}
	}

	/* Reports that no result is available. */
	return NULL;
}

/* Asks whether an association covers a given interface. */
static int
ecm_iad_covers(
	const struct drv_usb_interface_association_descriptor *iad,
	unsigned interface_number)
{
	/* Returns the computed result. */
	return iad->interface_count != 0U &&
	       interface_number >= iad->first_interface &&
	       interface_number - iad->first_interface < iad->interface_count;
}

/* Refuses an association that does not describe this function. */
static int
ecm_iad_consistent(
	struct drv_usb_configuration *configuration,
	unsigned control_number,
	unsigned data_number)
{
	const struct drv_usb_interface_association_descriptor *iad;
	unsigned index;
	int association = 0;

	/* Process each remaining element. */
	for (index = 0; index < drv_usb_configuration_iad_count(configuration);
	     index++) {
		/* Handles the iad availability. */
		iad = drv_usb_configuration_iad(configuration, index);
		if (iad == NULL)
			return 0;

		/* Checks the ecm iad covers result. */
		if (!ecm_iad_covers(iad, control_number) &&
		    !ecm_iad_covers(iad, data_number) &&
		    iad->first_interface != control_number &&
		    iad->first_interface != data_number)
			continue;

		/* Handles the association condition. */
		if (association || iad->first_interface != control_number ||
		    iad->interface_count != 2U ||
		    iad->function_class != ECM_COMMUNICATION_CLASS ||
		    iad->function_subclass != ECM_COMMUNICATION_SUBCLASS ||
		    iad->function_protocol != ECM_COMMUNICATION_PROTOCOL ||
		    data_number != control_number + 1U) {
			/* Succeeded. */
			return 0;
		}
		association = 1;
	}

	/* Reports operation failure. */
	return 1;
}

/* Finds the class descriptors the control interface carries. */
static int
ecm_control_descriptors(
	const struct drv_usb_host_interface *alternate,
	unsigned control_number,
	unsigned *data_number,
	uint8_t *mac_string,
	uint16_t *max_segment_size)
{
	const uint8_t *descriptor;
	size_t length;
	unsigned index, header = 0, union_descriptor = 0, ethernet = 0;

	/* Process each remaining element. */
	for (index = 0; index < drv_usb_host_interface_extra_count(alternate);
	     index++) {
		/* Checks the drv usb host interface extra result. */
		if (drv_usb_host_interface_extra(alternate, index,
						 (const void **)&descriptor,
						 &length) != 0 ||
		    descriptor == NULL || length < 2U) {
			/* Succeeded. */
			return 0;
		}

		/* Checks the file descriptor. */
		if (descriptor[1] != ECM_CS_INTERFACE)
			continue;

		/* Checks the current data length. */
		if (length < 3U || descriptor[0] != length)
			return 0;
		/* Dispatch the selected operation case. */
		switch (descriptor[2]) {
		case ECM_HEADER_DESCRIPTOR:
			/* Checks the ecm le16 result. */
			if (length != 5U || ++header != 1U ||
			    ecm_le16(descriptor + 3U) == 0) {
				/* Succeeded. */
				return 0;
			}
			break;
		case ECM_UNION_DESCRIPTOR:
			/* Handles the header condition. */
			if (header != 1U || length != 5U ||
			    ++union_descriptor != 1U ||
			    descriptor[3] != control_number ||
			    descriptor[4] == control_number) {
				/* Succeeded. */
				return 0;
			}
			*data_number = descriptor[4];
			break;
		case ECM_ETHERNET_DESCRIPTOR:
			/* Checks the ecm le16 result. */
			if (header != 1U || length != 13U || ++ethernet != 1U ||
			    descriptor[3] == 0 ||
			    ecm_le16(descriptor + 8U) < ECM_FRAME_SIZE) {
				/* Succeeded. */
				return 0;
			}
			*mac_string = descriptor[3];
			*max_segment_size = ecm_le16(descriptor + 8U);
			break;
		default:
			break;
		}
	}

	/* Returns the computed result. */
	return header == 1U && union_descriptor == 1U && ethernet == 1U;
}

/* Finds the interrupt endpoint notifications arrive on. */
static int
ecm_find_notification(
	const struct drv_usb_host_interface *alternate,
	struct drv_usb_endpoint **result)
{
	struct drv_usb_endpoint *endpoint;
	unsigned index;
	struct drv_usb_endpoint *notification = NULL;

	/* Process each remaining element. */
	for (index = 0;
	     index < drv_usb_host_interface_endpoint_count(alternate);
	     index++) {
		/* Checks the drv usb endpoint type result. */
		endpoint = drv_usb_host_interface_endpoint(alternate, index);
		if (drv_usb_endpoint_type(endpoint) !=
			    DRV_USB_TRANSFER_INTERRUPT ||
		    !drv_usb_endpoint_is_input(endpoint) ||
		    notification != NULL) {
			/* Succeeded. */
			return 0;
		}
		notification = endpoint;
	}

	/* Handles the notification availability. */
	if (notification == NULL)
		return 0;
	*result = notification;
	/* Reports operation failure. */
	return 1;
}

/* Finds the data setting that actually carries packets. */
static int
ecm_find_data_alternate(
	struct drv_usb_interface *data,
	struct drv_usb_endpoint **bulk_in,
	struct drv_usb_endpoint **bulk_out,
	unsigned *alternate_result)
{
	struct drv_usb_endpoint *endpoint;
	const struct drv_usb_host_interface *alternate;
	const struct drv_usb_interface_descriptor *descriptor;
	struct drv_usb_endpoint *input, *output;
	unsigned endpoint_index;
	unsigned index;
	int empty_found = 0, bulk_found = 0;

	/* Process each remaining element. */
	for (index = 0; index < drv_usb_interface_alternate_count(data);
	     index++) {
		alternate = drv_usb_interface_alternate(data, index);
		descriptor = drv_usb_host_interface_descriptor(alternate);
		input = NULL;
		output = NULL;

		/* Handles the descriptor availability. */
		if (descriptor == NULL ||
		    descriptor->interface_class != ECM_DATA_CLASS ||
		    descriptor->interface_subclass != ECM_DATA_SUBCLASS ||
		    descriptor->interface_protocol != ECM_DATA_PROTOCOL) {
			/* Succeeded. */
			return 0;
		}

		/* Checks the file descriptor. */
		if (descriptor->alternate_setting == 0U) {
			/* Checks the file descriptor. */
			if (descriptor->endpoint_count != 0U || empty_found)
				return 0;
			empty_found = 1;
			continue;
		}

		/* Checks the file descriptor. */
		if (descriptor->endpoint_count != 2U || bulk_found)
			return 0;
		/* Process each remaining element. */
		for (endpoint_index = 0; endpoint_index < 2U;
		     endpoint_index++) {
			/* Checks the drv usb endpoint type result. */
			endpoint = drv_usb_host_interface_endpoint(
				alternate, endpoint_index);
			if (drv_usb_endpoint_type(endpoint) !=
			    DRV_USB_TRANSFER_BULK) {
				/* Succeeded. */
				return 0;
			}

			/* Handles the drv usb endpoint is input condition. */
			if (drv_usb_endpoint_is_input(endpoint)) {
				/* Handles the input availability. */
				if (input != NULL)
					return 0;
				input = endpoint;
			} else {
				/* Handles the output availability. */
				if (output != NULL)
					return 0;
				output = endpoint;
			}
		}

		/* Handles the input availability. */
		if (input == NULL || output == NULL)
			return 0;
		bulk_found = 1;
		*bulk_in = input;
		*bulk_out = output;
		*alternate_result = descriptor->alternate_setting;
	}

	/* Returns the computed result. */
	return empty_found && bulk_found;
}

/* Reads everything this driver needs out of the interface. */
static int
ecm_binding_parse(
	struct drv_usb_interface *control,
	struct ecm_binding *binding)
{
	struct drv_usb_configuration *configuration;
	const struct drv_usb_interface_descriptor *control_descriptor;
	const struct drv_usb_host_interface *control_alternate;
	unsigned control_number, data_number = UINT_MAX;
	uint8_t mac_string = 0;
	uint16_t max_segment_size = 0;

	kern_memset(binding, 0, sizeof(*binding));

	/* Checks the drv usb interface alternate count result. */
	control_descriptor = drv_usb_interface_descriptor(control);
	if (control_descriptor == NULL ||
	    control_descriptor->interface_class != ECM_COMMUNICATION_CLASS ||
	    control_descriptor->interface_subclass !=
		    ECM_COMMUNICATION_SUBCLASS ||
	    control_descriptor->interface_protocol !=
		    ECM_COMMUNICATION_PROTOCOL ||
	    drv_usb_interface_alternate_count(control) != 1U) {
		/* Succeeded. */
		return 0;
	}

	/* Checks the drv usb device hcd capabilities result. */
	if ((drv_usb_device_hcd_capabilities(
		     drv_usb_interface_device(control)) &
	     DRV_USB_HCD_CAP_CONCURRENT_URBS) == 0) {
		/* Succeeded. */
		return 0;
	}

	/* Handles the configuration availability. */
	configuration = ecm_interface_configuration(control);
	if (configuration == NULL)
		return 0;
	control_alternate = drv_usb_interface_alternate(control, 0);

	/* Checks the ecm control descriptors result. */
	control_number = control_descriptor->interface_number;
	if (control_alternate == NULL ||
	    !ecm_control_descriptors(control_alternate, control_number,
				     &data_number, &mac_string,
				     &max_segment_size) ||
	    !ecm_find_notification(control_alternate, &binding->notification)) {
		/* Succeeded. */
		return 0;
	}
	binding->data = drv_usb_configuration_find_interface(configuration,
							     data_number);

	/* Checks the ecm iad consistent result. */
	if (binding->data == NULL ||
	    !ecm_iad_consistent(configuration, control_number, data_number) ||
	    !ecm_find_data_alternate(binding->data, &binding->bulk_in,
				     &binding->bulk_out,
				     &binding->data_alternate)) {
		/* Succeeded. */
		return 0;
	}

	/*
	 * Descriptor decoding has already applied the speed-specific
	 * packet-size rules.  Keep these local checks because ECM later divides
	 * by bulk-OUT MPS and requires a complete eight-byte notification
	 * header.
	 */
	if (drv_usb_endpoint_max_packet_size(binding->notification) < 8U ||
	    drv_usb_endpoint_max_packet_size(binding->bulk_in) == 0U ||
	    drv_usb_endpoint_max_packet_size(binding->bulk_out) == 0U) {
		/* Succeeded. */
		return 0;
	}
	binding->device = drv_usb_interface_device(control);
	binding->control = control;
	binding->mac_string = mac_string;
	binding->max_segment_size = max_segment_size;

	/* Reports operation failure. */
	return 1;
}

/* Renders one hexadecimal character as its value. */
static int
ecm_hex(
	unsigned char character)
{
	/* Classifies the current input character. */
	if (character >= '0' && character <= '9')
		return character - '0';

	/* Classifies the current input character. */
	if (character >= 'a' && character <= 'f')
		return character - 'a' + 10;

	/* Classifies the current input character. */
	if (character >= 'A' && character <= 'F')
		return character - 'A' + 10;

	/* Reports operation failure. */
	return -1;
}

/* Reads the hardware address out of a string descriptor. */
static int
ecm_get_mac(
	const struct ecm_binding *binding,
	uint8_t mac[6])
{
	int high;
	int low;
	char string[13];
	unsigned index;
	int all_zero = 1;

	/* Checks the drv usb device get string result. */
	if (drv_usb_device_get_string(binding->device, binding->mac_string, 0,
				      string, sizeof(string)) != 0 ||
	    kern_strlen(string) != 12U) {
		/* Failed. */
		return EINVAL;
	}
	/* Process each remaining element. */
	for (index = 0; index < 6U; index++) {
		high = ecm_hex((unsigned char)string[index * 2U]);

		/* Handles the high condition. */
		low = ecm_hex((unsigned char)string[index * 2U + 1U]);
		if (high < 0 || low < 0)
			return EINVAL;
		mac[index] = (uint8_t)((high << 4) | low);

		/* Handles the mac condition. */
		if (mac[index] != 0)
			all_zero = 0;
	}

	/* Handles the all zero condition. */
	if (all_zero || (mac[0] & 1U) != 0)
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/* Runs one class control request against the device. */
static int
ecm_control(
	struct ecm_adapter *adapter,
	uint8_t request_type,
	uint8_t request,
	uint16_t value,
	void *buffer,
	size_t length,
	size_t *actual)
{
	int error;

	/* Obtains the drv usb control result. */
	error = drv_usb_control(
		adapter->usb_device, request_type, request, value,
		(uint16_t)drv_usb_interface_number(adapter->control), buffer,
		length, ECM_CONTROL_TIMEOUT_MS, actual);

	/* Returns the computed result. */
	return error;
}

/* Tells the device which packets to pass up. */
static int
ecm_program_packet_filter(
	struct ecm_adapter *adapter)
{
	size_t actual = 0;
	unsigned long irq;
	int error;

	/* Handles the adapter condition. */
	irq = spin_lock_irqsave(&adapter->lock);
	if (!adapter->ready || !adapter->opened || adapter->closing ||
	    adapter->quarantined) {
		spin_unlock_irqrestore(&adapter->lock, irq);

		/* Failed. */
		return ENETDOWN;
	}

	adapter->starts_active++;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Checks the operation status. */
	error = ecm_control(adapter,
			    DRV_USB_DIR_OUT | DRV_USB_REQUEST_CLASS |
				    DRV_USB_RECIP_INTERFACE,
			    ECM_SET_ETHERNET_PACKET_FILTER,
			    ECM_FILTER_DIRECTED | ECM_FILTER_ALL_MULTICAST |
				    ECM_FILTER_BROADCAST,
			    NULL, 0, &actual);
	if (error != 0 || actual != 0)
		error = error != 0 ? error : EIO;
	irq = spin_lock_irqsave(&adapter->lock);

	/* Handles the adapter condition. */
	if (adapter->starts_active == 0)
		__builtin_trap();

	/* Checks the operation status. */
	if (error == 0 && (adapter->closing || !adapter->opened))
		error = ENETDOWN;
	adapter->starts_active--;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Renders a transfer status as the error it stands for. */
static int
ecm_urb_status_error(
	enum drv_usb_urb_status status)
{
	/* Checks the operation status. */
	if (status == DRV_USB_URB_COMPLETE)
		return 0;

	/* Checks the operation status. */
	if (status == DRV_USB_URB_TIMEOUT)
		return ETIMEDOUT;

	/* Checks the operation status. */
	if (status == DRV_USB_URB_STALL)
		return EPIPE;

	/* Checks the operation status. */
	if (status == DRV_USB_URB_DISCONNECTED)
		return ENODEV;

	/* Failed. */
	return EIO;
}

/*
 * Asks whether a transmit status is a genuine failure to count (ws004-p034,
 * as CDC NCM counts it): a stall, a timeout, a disconnection or an I/O
 * error; a cancellation by close, detach or shutdown is not one.
 */
static int
ecm_tx_status_is_error(
	enum drv_usb_urb_status status)
{
	/* A stall or a timeout of the endpoint. */
	if (status == DRV_USB_URB_STALL)
		return 1;
	if (status == DRV_USB_URB_TIMEOUT)
		return 1;

	/* The device gone, or the controller's I/O error. */
	if (status == DRV_USB_URB_DISCONNECTED)
		return 1;
	if (status == DRV_USB_URB_IO_ERROR)
		return 1;

	/* Succeeded: a completion or an administrative cancellation is no failure. */
	return 0;
}

/*
 * Takes one finished transfer.  A transmit that ended in a genuine failure
 * adds one tx_errors (ws004-p034) before the poll is scheduled, so a close
 * or detach after it cannot lose it; the frame's packets and bytes, counted
 * when it was accepted, stay, and tx_dropped is not touched.
 */
static void
ecm_completion(
	struct drv_usb_urb *urb,
	void *argument)
{
	struct ecm_adapter *adapter = argument;
	unsigned long irq = spin_lock_irqsave(&adapter->lock);
	int tx_error = 0;

	/* Handles the urb condition. */
	if (urb == adapter->notification_urb) {
		adapter->notification_ready = 1;
	} else if (urb == adapter->rx_urb) {
		adapter->rx_ready = 1;
	} else if (urb == adapter->tx_urb) {
		adapter->tx_ready = 1;
		tx_error = ecm_tx_status_is_error(drv_usb_urb_status(urb));
	}

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* A genuine transmit failure, counted once outside the lock. */
	if (tx_error)
		net_device_tx_error(adapter->net_device);
	net_device_schedule_poll(adapter->net_device);
}

/* Puts one transfer back on its endpoint. */
static int
ecm_start_urb(
	struct ecm_adapter *adapter,
	struct drv_usb_urb *urb,
	void *buffer,
	size_t length,
	unsigned flags)
{
	unsigned long irq;
	int error;

	/* Handles the adapter condition. */
	irq = spin_lock_irqsave(&adapter->lock);
	if (!adapter->ready || !adapter->opened || adapter->closing ||
	    adapter->quarantined) {
		spin_unlock_irqrestore(&adapter->lock, irq);

		/* Failed. */
		return ENETDOWN;
	}

	adapter->starts_active++;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Checks the operation status. */
	error = drv_usb_urb_setup(urb, buffer, length, flags, 0, ecm_completion,
				  adapter);
	if (error == 0)
		error = drv_usb_urb_submit(urb);
	irq = spin_lock_irqsave(&adapter->lock);

	/* Handles the adapter condition. */
	if (adapter->starts_active == 0)
		__builtin_trap();
	adapter->starts_active--;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Cancels a transfer and waits for it to leave. */
static int
ecm_cancel_and_drain(
	struct drv_usb_urb *urb)
{
	int error;
	enum drv_usb_urb_status status;

	/* Handles the urb availability. */
	if (urb == NULL)
		return 0;

	/* Checks the operation status. */
	status = drv_usb_urb_status(urb);
	if (status == DRV_USB_URB_PENDING)
		(void)drv_usb_urb_cancel(urb);

	/* Obtains the drv usb urb drain result. */
	error = drv_usb_urb_drain(urb, ECM_TRANSFER_TIMEOUT_MS);

	/* Returns the computed result. */
	return error;
}

/* Waits for everything this device has in flight to finish. */
static void
ecm_wait_activity(
	struct ecm_adapter *adapter)
{
	unsigned long irq;
	unsigned active;

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		irq = spin_lock_irqsave(&adapter->lock);
		active = adapter->starts_active + adapter->polls_active;

		spin_unlock_irqrestore(&adapter->lock, irq);

		/* Handles the active condition. */
		if (active == 0)
			return;
		kern_thread_yield();
	}
}

/* Stops the interface carrying traffic. */
static int
ecm_stop(
	struct ecm_adapter *adapter)
{
	unsigned long irq;
	int error = 0, candidate;

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		/* Handles the adapter condition. */
		irq = spin_lock_irqsave(&adapter->lock);
		if (!adapter->stopping)
			break;
		spin_unlock_irqrestore(&adapter->lock, irq);
		kern_thread_yield();
	}

	adapter->stopping = 1;
	adapter->closing = 1;
	adapter->opened = 0;

	spin_unlock_irqrestore(&adapter->lock, irq);

	ecm_wait_activity(adapter);

	/* Checks the operation status. */
	candidate = ecm_cancel_and_drain(adapter->notification_urb);
	if (error == 0)
		error = candidate;

	/* Checks the operation status. */
	candidate = ecm_cancel_and_drain(adapter->rx_urb);
	if (error == 0)
		error = candidate;

	/* Checks the operation status. */
	candidate = ecm_cancel_and_drain(adapter->tx_urb);
	if (error == 0)
		error = candidate;
	irq = spin_lock_irqsave(&adapter->lock);

	/* Checks the operation status. */
	if (error == 0) {
		adapter->notification_ready = 0;
		adapter->rx_ready = 0;
		adapter->tx_ready = 0;
		adapter->notification_rearm = 0;
		adapter->rx_rearm = 0;
		adapter->notification_rearm_active = 0;
		adapter->rx_rearm_active = 0;
		adapter->notification_rearm_wait = 0;
		adapter->rx_rearm_wait = 0;
		adapter->notification_starved = 0;
		adapter->rx_starved = 0;
		adapter->tx_busy = 0;

		/* Every transfer is the driver's again: a quarantine ends with the stop. */
		adapter->quarantined = 0;
	} else {
		adapter->quarantined = 1;
		adapter->carrier_cleared = 1;
	}

	adapter->stop_error = error;
	adapter->closing = 0;
	adapter->stopping = 0;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Drops the frames still waiting; no transfer refers to them. */
	ecm_tx_queue_free(adapter);

	/*
	 * The carrier is the device's last word on its link and stays as it
	 * was across an administrative close: the device tells a link only
	 * when it changes (its NetworkConnection notification), so a carrier
	 * cleared here was never set again when the interface came back up
	 * with the cable still in, and Settings said "No cable" over a
	 * working link (BUG-277: a cable that went and came back before
	 * networkd took the interface down and up).  A cable pulled while the
	 * interface is down is told by the notification the device holds for
	 * the next open.  A stop that failed leaves the device quarantined,
	 * without a link.
	 */
	if (error != 0 && adapter->net_device != NULL)
		(void)net_device_set_carrier(adapter->net_device, 0);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Clears the halt of one endpoint.
 *
 * The core refuses while a transfer of the interface is still on the bus,
 * which is a short wait when the caller has just taken them back, so a
 * refusal for being busy is tried again a few times.  An endpoint that is
 * not halted is left as it is.  Returns 0 or the core's error.
 */
static int
ecm_clear_halt(
	struct drv_usb_endpoint *endpoint)
{
	unsigned attempt;
	int error;

	/* Tries the clear until the core stops answering that it is busy. */
	error = 0;
	for (attempt = 0;
	     attempt < ECM_CLEAR_TRIES;
	     attempt++) {
		error = drv_usb_endpoint_clear_halt(endpoint);
		if (error != EBUSY)
			break;

		/* Gives the transfers still leaving the bus a moment. */
		ecm_sleep_ms(ECM_CLEAR_STEP_MS);
	}

	/* Reports what the last try said. */
	if (error != 0)
		return error;

	/* Succeeded: the endpoint takes transfers. */
	return 0;
}

/*
 * Clears the halt of each endpoint the adapter uses.  A transfer that
 * ended in a STALL, or in an error that stopped the endpoint in the host
 * controller, leaves the endpoint refusing transfers until it is cleared,
 * so the stop and open of the interface bring it back.  An endpoint that
 * is not halted is left as it is.  Called with every transfer taken back.
 */
static void
ecm_clear_halts(
	struct ecm_adapter *adapter)
{
	int error;

	/* The notification endpoint. */
	error = ecm_clear_halt(adapter->notification_endpoint);
	if (error != 0) {
		kern_logf("usb-cdc-ecm: notification endpoint halt not cleared (%d)\n",
			  error);
	}

	/* The bulk IN endpoint. */
	error = ecm_clear_halt(adapter->bulk_in);
	if (error != 0) {
		kern_logf("usb-cdc-ecm: receive endpoint halt not cleared (%d)\n",
			  error);
	}

	/* The bulk OUT endpoint. */
	error = ecm_clear_halt(adapter->bulk_out);
	if (error != 0) {
		kern_logf("usb-cdc-ecm: transmit endpoint halt not cleared (%d)\n",
			  error);
	}
}

/*
 * Starts the adapter's transfers once the interface is marked open.
 *
 * Clears a halt a stop left on the endpoints, programs the packet filter,
 * puts the notification and the receive transfers on the bus and gives the
 * carrier back.  The caller has set opened and takes the adapter down with
 * a stop when this fails; this function never stops it.
 */
static int
ecm_start(
	struct ecm_adapter *adapter,
	struct net_device *device)
{
	unsigned long irq;
	unsigned restore;
	unsigned link;
	int error;

	/* Clears a halt a stop left on the endpoints, before any transfer goes on. */
	ecm_clear_halts(adapter);

	/* Checks the operation status. */
	error = ecm_program_packet_filter(adapter);
	if (error == 0) {
		drv_usb_cdc_notification_reset(&adapter->notification_reader);
		error = ecm_start_urb(adapter, adapter->notification_urb,
				      adapter->notification_buffer,
				      adapter->notification_length, 0);
	}
	if (error == 0) {
		error = ecm_start_urb(adapter, adapter->rx_urb,
				      adapter->rx_buffer, adapter->rx_length, 0);
	}
	if (error != 0)
		return error;

	/*
	 * A carrier the driver took away for a quarantine is the device's
	 * last word again, now that its transfers run; a link that changed
	 * meanwhile is told by the notification the device holds.
	 */
	irq = spin_lock_irqsave(&adapter->lock);

	restore = adapter->carrier_cleared;
	adapter->carrier_cleared = 0;
	link = adapter->link_reported;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Gives the carrier back. */
	if (restore)
		(void)net_device_set_carrier(device, (int)link);

	/* Succeeded: the transfers are on the bus. */
	return 0;
}

/* Brings the interface up and starts its transfers. */
static int
ecm_open(
	struct net_device *device)
{
	struct ecm_adapter *adapter = device->driver_data;
	unsigned long irq;
	int error;

	irq = spin_lock_irqsave(&adapter->lock);

	/* Handles the adapter condition. */
	if (!adapter->ready || adapter->opened || adapter->closing ||
	    adapter->stopping || adapter->quarantined) {
		error = !adapter->ready ? ENETDOWN
					: (adapter->quarantined ? EIO : EBUSY);
		spin_unlock_irqrestore(&adapter->lock, irq);

		/* Failed. */
		return error;
	}

	/*
	 * The interface is up from here until its close: the worker may
	 * restore the transfers meanwhile, and a recovery of an earlier run
	 * is forgotten.
	 */
	adapter->opened = 1;
	adapter->want_open = 1;
	drv_usb_net_recovery_reset(&adapter->recovery);
	adapter->stop_error = 0;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Starts the transfers. */
	error = ecm_start(adapter, device);
	if (error != 0) {
		/* A failed open leaves nothing for the worker to restore. */
		irq = spin_lock_irqsave(&adapter->lock);

		adapter->want_open = 0;

		spin_unlock_irqrestore(&adapter->lock, irq);

		/* Takes back what the start put on the bus. */
		(void)ecm_stop(adapter);

		/* Failed. */
		return error;
	}

	/* Succeeded: the transfers are on the bus. */
	return 0;
}

/* Takes the interface down. */
static void
ecm_close(
	struct net_device *device)
{
	struct ecm_adapter *adapter = device->driver_data;
	unsigned long irq;

	/* The interface is down: the worker must not start the adapter again. */
	irq = spin_lock_irqsave(&adapter->lock);

	adapter->want_open = 0;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Takes every transfer back. */
	(void)ecm_stop(adapter);
}

/*
 * Sends one packet on the data endpoint, or queues it while the transmit
 * transfer is busy.
 */
static int
ecm_transmit(
	struct net_device *device,
	struct packet_buf *packet)
{
	struct ecm_adapter *adapter = device->driver_data;
	unsigned long irq;
	size_t length;
	int error;

	/* Handles the packet availability. */
	if (packet == NULL)
		return EINVAL;
	length = packet->length;

	/* Handles the adapter condition. */
	irq = spin_lock_irqsave(&adapter->lock);
	if (!adapter->ready || !adapter->opened || adapter->closing ||
	    adapter->quarantined) {
		spin_unlock_irqrestore(&adapter->lock, irq);
		packet_buf_free(packet);

		/* Failed. */
		return ENETDOWN;
	}

	/* Checks the current data length. */
	if (length < ECM_ETHERNET_HEADER_SIZE || length > adapter->frame_max) {
		spin_unlock_irqrestore(&adapter->lock, irq);
		packet_buf_free(packet);

		/* Failed. */
		return EMSGSIZE;
	}

	/* Queues the frame behind a busy transfer; only a full queue drops it. */
	if (adapter->tx_busy) {
		if (adapter->tx_queue_count >= ECM_TX_QUEUE_MAX) {
			spin_unlock_irqrestore(&adapter->lock, irq);
			packet_buf_free(packet);

			/* Failed. */
			return ENOBUFS;
		}

		packet->next = NULL;
		if (adapter->tx_queue_tail != NULL)
			adapter->tx_queue_tail->next = packet;
		else
			adapter->tx_queue_head = packet;
		adapter->tx_queue_tail = packet;
		adapter->tx_queue_count++;
		spin_unlock_irqrestore(&adapter->lock, irq);

		/* Succeeded: a transmit completion sends it. */
		return 0;
	}

	/* tx_busy makes this caller the transfer's owner; starts_active holds off teardown. */
	adapter->tx_busy = 1;
	adapter->starts_active++;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Sends the frame. */
	error = ecm_tx_submit(adapter, packet);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Copies one frame into the transmit buffer and submits the transfer.
 *
 * The caller has set tx_busy and counted itself in starts_active under the
 * adapter lock.  The packet is consumed.  On failure tx_busy is cleared.
 */
static int
ecm_tx_submit(
	struct ecm_adapter *adapter,
	struct packet_buf *packet)
{
	enum drv_usb_net_refusal refusal;
	unsigned long irq;
	unsigned flags = 0;
	size_t length;
	int submit_error = 0;
	int recover;
	int error = 0;

	/* Copies the frame; the transfer never refers to the packet. */
	length = packet->length;
	kern_memcpy(adapter->tx_buffer, packet->data, length);
	packet_buf_free(packet);

	/* Handles the adapter condition. */
	irq = spin_lock_irqsave(&adapter->lock);
	if (adapter->closing || !adapter->opened)
		error = ENETDOWN;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* A frame that fills its last packet exactly ends with a zero-length one. */
	if (error == 0 && length != 0 &&
	    length % adapter->bulk_out_max_packet_size == 0)
		flags |= DRV_USB_URB_ZERO_PACKET;

	/* Checks the operation status. */
	if (error == 0) {
		error = drv_usb_urb_setup(
			adapter->tx_urb, adapter->tx_buffer, length, flags,
			ECM_TRANSFER_TIMEOUT_MS, ecm_completion, adapter);
	}
	if (error == 0) {
		/* Puts the frame on the bus; only this refusal can mean stopped transfers. */
		submit_error = drv_usb_urb_submit(adapter->tx_urb);
		error = submit_error;
	}

	/* Classifies the refusal of the bus: a short resource or a going down is no halt. */
	refusal = drv_usb_net_refusal(submit_error);

	irq = spin_lock_irqsave(&adapter->lock);

	/* Handles the adapter condition. */
	if (adapter->starts_active == 0)
		__builtin_trap();
	adapter->starts_active--;

	/* Checks the operation status. */
	if (error != 0)
		adapter->tx_busy = 0;

	/* A refusal while the interface is up and not being stopped says the transmit endpoint is stuck. */
	recover = 0;
	if (refusal == DRV_USB_NET_REFUSAL_RECOVER &&
	    adapter->opened &&
	    !adapter->closing)
		recover = 1;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Asks the worker to stop the adapter and start it again. */
	if (recover)
		ecm_request_recover(adapter, "transmit transfer", submit_error);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Frees every frame still waiting for the transmit transfer. */
static void
ecm_tx_queue_free(
	struct ecm_adapter *adapter)
{
	struct packet_buf *packets;
	struct packet_buf *packet;
	unsigned long irq;

	/* Takes the whole list under the lock. */
	irq = spin_lock_irqsave(&adapter->lock);

	packets = adapter->tx_queue_head;
	adapter->tx_queue_head = NULL;
	adapter->tx_queue_tail = NULL;
	adapter->tx_queue_count = 0;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Frees it outside the lock. */
	for (;;) {
		packet = packets;
		if (packet == NULL)
			break;
		packets = packet->next;
		packet_buf_free(packet);
	}
}

/*
 * Takes the notifications the device has sent.
 *
 * The transfer's bytes join what the reader kept of an earlier one, and
 * each whole notification is taken in turn (BUG-222: a speed's
 * notification may come split over two transfers, or behind another).
 */
static void
ecm_notification_process(
	struct ecm_adapter *adapter)
{
	struct drv_usb_cdc_notification notification;
	enum drv_usb_urb_status status;
	size_t length;
	int whole;

	/* A transfer that failed leaves a gap: what was kept cannot be joined to what comes next. */
	status = drv_usb_urb_status(adapter->notification_urb);
	if (status != DRV_USB_URB_COMPLETE) {
		drv_usb_cdc_notification_reset(&adapter->notification_reader);
		return;
	}

	/* Adds the transfer's bytes to the reader. */
	length = drv_usb_urb_actual_length(adapter->notification_urb);
	drv_usb_cdc_notification_add(&adapter->notification_reader, adapter->notification_buffer, length);

	/* Takes every whole notification the reader holds. */
	for (;;) {
		whole = drv_usb_cdc_notification_next(&adapter->notification_reader, &notification);
		if (!whole)
			break;
		ecm_notification_take(adapter, &notification);
	}
}

/* Acts on one notification: the link's coming and going, and its speed. */
static void
ecm_notification_take(
	struct ecm_adapter *adapter,
	const struct drv_usb_cdc_notification *notification)
{
	unsigned long irq;
	uint32_t fastest;
	uint32_t mbps;
	unsigned control_number;
	unsigned data_number;
	int connected;

	/* Passes over a notification of another interface: the control or the data one is this function's. */
	control_number = drv_usb_interface_number(adapter->control);
	data_number = drv_usb_interface_number(adapter->data);
	if (notification->interface_number != control_number && notification->interface_number != data_number)
		return;

	/* The link came or went: the carrier follows the cable. */
	if (notification->code == DRV_USB_CDC_NETWORK_CONNECTION && notification->data_length == 0U) {
		/* Whether the device says the cable is in. */
		connected = 0;
		if (notification->value != 0U)
			connected = 1;

		/* Keeps the device's word, which supersedes a carrier a quarantine took away. */
		irq = spin_lock_irqsave(&adapter->lock);

		adapter->link_reported = (unsigned)connected;
		adapter->carrier_cleared = 0;

		spin_unlock_irqrestore(&adapter->lock, irq);

		/* The carrier follows the device's word. */
		(void)net_device_set_carrier(adapter->net_device, connected);

		/* A link that went has no speed until the device tells the next one. */
		if (!connected && adapter->net_device != NULL)
			adapter->net_device->link_mbps = 0U;
		return;
	}

	/* Passes over anything but the speed's notification. */
	if (notification->code != DRV_USB_CDC_CONNECTION_SPEED_CHANGE || notification->data_length != 8U)
		return;

	/* Keeps both directions' speeds. */
	irq = spin_lock_irqsave(&adapter->lock);

	adapter->downstream_bps = notification->downstream_bps;
	adapter->upstream_bps = notification->upstream_bps;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* The interface reports the faster direction as its link's speed, in Mb/s, which ifconfig and Settings show. */
	fastest = notification->downstream_bps;
	if (notification->upstream_bps > fastest)
		fastest = notification->upstream_bps;
	mbps = fastest / 1000000U;

	/* An adapter without its interface yet has nowhere to show it. */
	if (adapter->net_device == NULL)
		return;

	/* Logs a speed that changed, for a look at the link without the desktop. */
	if (adapter->net_device->link_mbps != mbps) {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"usb-cdc-ecm: %s link %u Mb/s\n",
			adapter->net_device->name,
			(unsigned)mbps);
	}

	/* The speed ifconfig and Settings read (SIOCGIFSTATS). */
	adapter->net_device->link_mbps = mbps;
}

/*
 * Puts the receive or the notification transfer back on, for the holder
 * of the right.  A refusal for want of resources (memory for the
 * transfer, a busy controller) is not a failure of the device: the
 * transfer waits, and the worker asks a poll to try again a second later,
 * as long as it takes.  Any other failure quarantines the adapter.
 */
static int
ecm_rearm(
	struct ecm_adapter *adapter,
	int notification)
{
	struct drv_usb_urb *urb;
	struct thread *worker;
	const char *kind;
	unsigned long irq;
	unsigned *pending;
	unsigned *active;
	unsigned *wait;
	unsigned *starved;
	size_t length;
	void *buffer;
	int quarantine;
	int retryable;
	int stopping;
	int starving;
	int retry;
	int fed;
	int error;

	/* The transfer, its buffer and its state. */
	if (notification) {
		urb = adapter->notification_urb;
		buffer = adapter->notification_buffer;
		length = adapter->notification_length;
		pending = &adapter->notification_rearm;
		active = &adapter->notification_rearm_active;
		wait = &adapter->notification_rearm_wait;
		starved = &adapter->notification_starved;
		kind = "notification";
	} else {
		urb = adapter->rx_urb;
		buffer = adapter->rx_buffer;
		length = adapter->rx_length;
		pending = &adapter->rx_rearm;
		active = &adapter->rx_rearm_active;
		wait = &adapter->rx_rearm_wait;
		starved = &adapter->rx_starved;
		kind = "receive";
	}

	/* Puts the transfer back on the bus. */
	error = ecm_start_urb(adapter, urb, buffer, length, 0);

	/* A refusal for want of resources, which a later try may get past. */
	retryable = 0;
	if (error == EBUSY || error == ENOMEM || error == EAGAIN || error == ENOBUFS)
		retryable = 1;

	/* Settles the rearm: a new request when it waits, and the right. */
	irq = spin_lock_irqsave(&adapter->lock);

	stopping = 0;
	if (!adapter->ready || !adapter->opened || adapter->closing || adapter->stopping)
		stopping = 1;
	quarantine = 0;
	starving = 0;
	retry = 0;
	fed = 0;
	if (*active == 0)
		__builtin_trap();
	if (error == 0) {
		/* On the bus: a wait that ran ends. */
		*wait = 0;
		if (*starved) {
			*starved = 0;
			fed = 1;
		}
	} else if (stopping) {
		/* A rearm racing a close is an orderly end, not a failure. */
		error = 0;
	} else if (retryable) {
		/* The transfer waits for the worker; the first refusal of a run is told. */
		*pending = 1;
		*wait = 1;
		if (!*starved) {
			*starved = 1;
			starving = 1;
		}
		retry = 1;
	} else {
		/* A fault of the device: the adapter stays down until a stop takes every transfer back. */
		*pending = 0;
		*wait = 0;
		adapter->quarantined = 1;
		adapter->opened = 0;
		adapter->carrier_cleared = 1;
		quarantine = 1;
	}

	/* Gives the right to rearm up. */
	*active = 0;
	worker = adapter->worker;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Tells a run of refusals and its end, and a quarantine. */
	if (adapter->net_device != NULL) {
		if (starving) {
			kern_logf("usb-cdc-ecm: %s %s transfer waits for resources (%d)\n",
				  adapter->net_device->name, kind, error);
		}
		if (fed) {
			kern_logf_debug(KERN_LOG_CLASS_NET,
				"usb-cdc-ecm: %s %s transfer back on\n",
				adapter->net_device->name, kind);
		}
	}

	/* A waiting transfer is asked again by the worker. */
	if (retry && worker != NULL)
		kern_thread_wakeup(worker);

	/* A quarantined adapter carries no traffic. */
	if (quarantine && adapter->net_device != NULL)
		(void)net_device_set_carrier(adapter->net_device, 0);

	/* The worker stops the adapter, clears the halts and starts it again. */
	if (quarantine) {
		ecm_request_recover(adapter,
				    notification ? "notification transfer" : "receive transfer",
				    error);
	}

	/* A retry is asked of the worker. */
	if (retry)
		return EAGAIN;

	/* Reports a rearm that failed for good. */
	if (error != 0)
		return error;

	/* Succeeded: the transfer is on the bus. */
	return 0;
}

/* Sleeps the calling thread for about the milliseconds given. */
static void
ecm_sleep_ms(
	unsigned milliseconds)
{
	uint64_t ticks;
	uint64_t now;

	/* At least one tick. */
	ticks = kern_ms_to_ticks(milliseconds);
	if (ticks == 0U)
		ticks = 1U;

	/* Until the tick count passes the deadline. */
	now = clock_ticks();
	kern_thread_sleep_until(now + ticks);
}

/*
 * Asks the worker to stop the adapter and start it again.
 *
 * Any context may call it, and it never sleeps.  what says which transfer
 * stopped and error why; the first ask of a recovery is written to the log.
 */
static void
ecm_request_recover(
	struct ecm_adapter *adapter,
	const char *what,
	int error)
{
	struct thread *worker;
	unsigned long irq;
	uint64_t now;
	int newly;

	/* Reads the clock before the lock is taken. */
	now = clock_ticks();

	/* Records the ask and finds the worker to wake. */
	irq = spin_lock_irqsave(&adapter->lock);

	newly = drv_usb_net_recovery_ask(&adapter->recovery, now);
	worker = adapter->worker;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Tells the first ask of a recovery. */
	if (newly && adapter->net_device != NULL) {
		kern_logf("usb-cdc-ecm: %s %s failed (%d); starting the device again\n",
			  adapter->net_device->name, what, error);
	}

	/* The worker does the restart. */
	if (worker != NULL)
		kern_thread_wakeup(worker);
}

/*
 * Stops the adapter and starts it again with every halt cleared.
 *
 * Called by the worker.  The stop takes back every transfer and ends a
 * quarantine; the start runs only when the interface is still up and the
 * adapter is still there.  Returns 0 when the transfers are on the bus again
 * or the interface has gone down meanwhile, or the error of the step that
 * failed; a failed start is stopped again.
 */
static int
ecm_restart(
	struct ecm_adapter *adapter)
{
	unsigned long irq;
	unsigned wanted;
	int error;

	/* Takes every transfer back; a stop that fails keeps the adapter quarantined. */
	error = ecm_stop(adapter);
	if (error != 0)
		return error;

	/* Marks the interface open again, unless it went down or the adapter is going. */
	irq = spin_lock_irqsave(&adapter->lock);

	wanted = 0;
	if (adapter->want_open &&
	    adapter->ready &&
	    !adapter->opened &&
	    !adapter->closing &&
	    !adapter->stopping &&
	    !adapter->quarantined)
		wanted = 1;
	if (wanted) {
		adapter->opened = 1;
		adapter->stop_error = 0;
	}

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* The interface went down or the adapter is going: nothing to start. */
	if (!wanted)
		return 0;

	/* Clears the halts and puts the transfers back on the bus. */
	error = ecm_start(adapter, adapter->net_device);
	if (error != 0) {
		if (adapter->net_device != NULL) {
			kern_logf("usb-cdc-ecm: %s restart failed (%d)\n",
				  adapter->net_device->name, error);
		}

		/* Takes back what the start put on the bus. */
		(void)ecm_stop(adapter);

		/* Failed. */
		return error;
	}

	/* Succeeded: the transfers are on the bus again. */
	return 0;
}

/*
 * Makes one attempt to restore stopped transfers, if one is due.
 *
 * Called by the worker.  The attempt ends the recovery when it works and
 * nobody asked again meanwhile; otherwise the next one is due after
 * DRV_USB_NET_RECOVERY_MS.
 */
static void
ecm_recover(
	struct ecm_adapter *adapter)
{
	unsigned long irq;
	unsigned tries;
	unsigned open_wanted;
	uint64_t now;
	int tell;
	int run;
	int error;

	/* Reads the clock before the lock is taken. */
	now = clock_ticks();

	/* Decides whether an attempt is due and still wanted. */
	tries = 0;

	irq = spin_lock_irqsave(&adapter->lock);

	open_wanted = 0;
	if (adapter->want_open && adapter->ready)
		open_wanted = 1;
	run = drv_usb_net_recovery_take(&adapter->recovery, open_wanted, now, &tries);

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* No attempt is due, or the interface is down. */
	if (!run)
		return;

	/* Tells the first attempt and every tenth after it. */
	tell = drv_usb_net_recovery_tell(tries);
	if (tell && adapter->net_device != NULL) {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"usb-cdc-ecm: %s recovering the transfers (try %u)\n",
			adapter->net_device->name, tries);
	}

	/* Stops the adapter and starts it again. */
	error = ecm_restart(adapter);

	/* Records the result, and the pause before another attempt if it failed. */
	now = clock_ticks();

	irq = spin_lock_irqsave(&adapter->lock);

	(void)drv_usb_net_recovery_settle(&adapter->recovery, error, now,
					  kern_ms_to_ticks(DRV_USB_NET_RECOVERY_MS));

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Tells that the transfers are back. */
	if (error == 0 && adapter->net_device != NULL) {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"usb-cdc-ecm: %s recovered\n",
			adapter->net_device->name);
	}
}

/*
 * Runs the adapter's worker: while a rearm waits for resources, it asks a
 * poll to try again each second; while transfers stay stopped, it restores
 * them; otherwise it sleeps until one of those is wanted or the detach ends
 * it.  It allocates nothing.
 */
static void
ecm_worker(
	void *argument)
{
	enum drv_usb_net_recovery_state recovery_state;
	struct ecm_adapter *adapter;
	unsigned long irq;
	unsigned stopping;
	uint64_t wake;
	uint64_t now;
	uint64_t due;
	int waiting;

	/* Until the detach. */
	adapter = argument;
	for (;;) {
		/* Whether a rearm waits, whether a restore is due, and whether the detach asked the worker to end. */
		now = clock_ticks();

		irq = spin_lock_irqsave(&adapter->lock);

		stopping = adapter->worker_stopping;
		waiting = 0;
		if (adapter->notification_rearm_wait || adapter->rx_rearm_wait)
			waiting = 1;
		recovery_state = drv_usb_net_recovery_state(&adapter->recovery, now);
		due = adapter->recovery.due;

		spin_unlock_irqrestore(&adapter->lock, irq);

		/* The detach ends the worker. */
		if (stopping)
			return;

		/* Stopped transfers are restored, then everything is looked at again. */
		if (recovery_state == DRV_USB_NET_RECOVERY_DUE) {
			ecm_recover(adapter);
			continue;
		}

		/*
		 * Nothing waits for a poll: sleeps until the next restore is due, but
		 * no longer than a second (a wake that came before the sleep is not
		 * seen by it, and the detach must not wait for long), or until a
		 * rearm that waits or a restore wakes it (a wake just before is kept).
		 */
		if (!waiting) {
			if (recovery_state == DRV_USB_NET_RECOVERY_LATER) {
				wake = now + kern_ms_to_ticks(ECM_REARM_WAIT_MS);
				if (due < wake)
					wake = due;
				kern_thread_sleep_until(wake);
			} else {
				kern_thread_block();
			}
			continue;
		}

		/* Gives the resources a second to come back. */
		ecm_sleep_ms(ECM_REARM_WAIT_MS);

		/* Ends the waits; a rearm that is refused again waits again. */
		irq = spin_lock_irqsave(&adapter->lock);

		waiting = 0;
		if (adapter->notification_rearm_wait || adapter->rx_rearm_wait)
			waiting = 1;
		adapter->notification_rearm_wait = 0;
		adapter->rx_rearm_wait = 0;

		spin_unlock_irqrestore(&adapter->lock, irq);

		/* A poll tries the waiting rearms again. */
		if (waiting)
			net_device_schedule_poll(adapter->net_device);
	}
}

/* Starts the adapter's worker; the attach does it, never a rearm under pressure. */
static int
ecm_worker_start(
	struct ecm_adapter *adapter)
{
	struct thread *worker;
	unsigned long irq;
	int error;

	/* Creates the thread while memory for its stack is to be had. */
	error = kthread_create(ecm_worker, adapter, SCHED_PRIORITY_DEFAULT, &worker);
	if (error != 0)
		return error;

	/* Publishes it before it runs, so a rearm can wake it. */
	irq = spin_lock_irqsave(&adapter->lock);

	adapter->worker = worker;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Runs it. */
	thread_start(worker);

	/* Succeeded: the worker waits for a rearm that waits. */
	return 0;
}

/* Ends the adapter's worker and collects it. */
static int
ecm_worker_join(
	struct ecm_adapter *adapter)
{
	struct thread *worker;
	unsigned long irq;
	int error;

	/* Asks it to end. */
	irq = spin_lock_irqsave(&adapter->lock);

	adapter->worker_stopping = 1;
	worker = adapter->worker;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* No worker was started. */
	if (worker == NULL)
		return 0;

	/* Wakes it; it sees worker_stopping and leaves. */
	kern_thread_wakeup(worker);

	/* Waits until it has ended (a zombie waits for thread_wait). */
	kern_thread_wait_exit(worker);

	/* Its end is collected. */
	error = thread_wait(worker, NULL);
	if (error != 0)
		return error;

	/* Takes the worker out of the adapter once it has ended. */
	irq = spin_lock_irqsave(&adapter->lock);

	adapter->worker = NULL;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Succeeded: the worker is gone. */
	return 0;
}

/* Joins the gate that serializes polling. */
static int
ecm_poll_enter(
	struct ecm_adapter *adapter)
{
	unsigned long irq = spin_lock_irqsave(&adapter->lock);
	int admitted = adapter->ready && adapter->opened && !adapter->closing &&
		       !adapter->stopping && !adapter->quarantined;

	/* Handles the admitted condition. */
	if (admitted)
		adapter->polls_active++;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Returns the computed result. */
	return admitted;
}

/* Leaves that gate. */
static void
ecm_poll_exit(
	struct ecm_adapter *adapter)
{
	unsigned long irq = spin_lock_irqsave(&adapter->lock);

	/* Handles the adapter condition. */
	if (adapter->polls_active == 0)
		__builtin_trap();
	adapter->polls_active--;

	spin_unlock_irqrestore(&adapter->lock, irq);
}

/* Takes whatever the poll has to deal with. */
static int
ecm_take_pending(
	struct ecm_adapter *adapter,
	unsigned *pending)
{
	unsigned long irq = spin_lock_irqsave(&adapter->lock);
	int taken = *pending != 0;

	/* Handles the taken condition. */
	if (taken)
		*pending = 0;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Returns the computed result. */
	return taken;
}

/* Puts back what the poll could not deal with yet. */
static void
ecm_restore_pending(
	struct ecm_adapter *adapter,
	unsigned *pending)
{
	unsigned long irq = spin_lock_irqsave(&adapter->lock);

	*pending = 1;

	spin_unlock_irqrestore(&adapter->lock, irq);
}

/*
 * Claims the right to re-arm a transfer.  A rearm that waits for
 * resources is not taken until the worker ends the wait, so a poll for
 * other work does not try it again within the second.
 */
static int
ecm_take_rearm(
	struct ecm_adapter *adapter,
	int notification)
{
	unsigned long irq;
	unsigned *pending;
	unsigned *active;
	unsigned *wait;
	int taken;

	/* The rearm's state. */
	if (notification) {
		pending = &adapter->notification_rearm;
		active = &adapter->notification_rearm_active;
		wait = &adapter->notification_rearm_wait;
	} else {
		pending = &adapter->rx_rearm;
		active = &adapter->rx_rearm_active;
		wait = &adapter->rx_rearm_wait;
	}

	/* Takes a pending rearm no one else holds and no wait holds back. */
	irq = spin_lock_irqsave(&adapter->lock);

	taken = 0;
	if (*pending != 0 && *active == 0 && *wait == 0) {
		*pending = 0;
		*active = 1;
		taken = 1;
	}

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Whether this caller holds the right. */
	return taken;
}

/* Takes the transmit completion the poll found. */
static int
ecm_poll_tx_completion(
	struct ecm_adapter *adapter)
{
	struct packet_buf *packet;
	unsigned long irq;
	int error;

	/* Checks the ecm take pending result. */
	if (!ecm_take_pending(adapter, &adapter->tx_ready))
		return 0;

	/* Handles the adapter condition. */
	irq = spin_lock_irqsave(&adapter->lock);
	if (adapter->starts_active != 0) {
		spin_unlock_irqrestore(&adapter->lock, irq);
		ecm_restore_pending(adapter, &adapter->tx_ready);

		/* Succeeded. */
		return 0;
	}

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Checks the drv usb urb drain result. */
	if (drv_usb_urb_drain(adapter->tx_urb, ECM_TRANSFER_TIMEOUT_MS) != 0) {
		ecm_restore_pending(adapter, &adapter->tx_ready);

		/* Succeeded. */
		return 0;
	}

	/*
	 * Hands the transfer to the next waiting frame, keeping tx_busy, or
	 * frees it when none waits.  A frame whose submit fails is dropped
	 * and the next one is tried, so the queue never stalls behind it.
	 */
	for (;;) {
		irq = spin_lock_irqsave(&adapter->lock);

		packet = adapter->tx_queue_head;
		if (packet != NULL) {
			adapter->tx_queue_head = packet->next;
			if (adapter->tx_queue_head == NULL)
				adapter->tx_queue_tail = NULL;
			adapter->tx_queue_count--;
			packet->next = NULL;
			adapter->tx_busy = 1;
			adapter->starts_active++;
		} else {
			adapter->tx_busy = 0;
		}

		spin_unlock_irqrestore(&adapter->lock, irq);

		if (packet == NULL)
			break;

		error = ecm_tx_submit(adapter, packet);
		if (error == 0)
			break;

		if (adapter->net_device != NULL)
			adapter->net_device->tx_dropped++;
	}

	/* Reports operation failure. */
	return 1;
}

/* Takes the notification completion the poll found. */
static int
ecm_poll_notification_completion(
	struct ecm_adapter *adapter)
{
	/* Checks the ecm take pending result. */
	if (!ecm_take_pending(adapter, &adapter->notification_ready))
		return 0;

	/* Checks the drv usb urb drain result. */
	if (drv_usb_urb_drain(adapter->notification_urb,
			      ECM_TRANSFER_TIMEOUT_MS) != 0) {
		ecm_restore_pending(adapter, &adapter->notification_ready);

		/* Succeeded. */
		return 0;
	}

	ecm_notification_process(adapter);
	ecm_restore_pending(adapter, &adapter->notification_rearm);

	/* Reports operation failure. */
	return 1;
}

/* Takes the receive completion the poll found. */
static int
ecm_poll_rx_completion(
	struct net_device *device,
	struct ecm_adapter *adapter)
{
	struct packet_buf *packet = NULL;
	void *destination;
	size_t length;
	int error;

	/* Checks the ecm take pending result. */
	if (!ecm_take_pending(adapter, &adapter->rx_ready))
		return 0;

	/* Checks the drv usb urb drain result. */
	if (drv_usb_urb_drain(adapter->rx_urb, ECM_TRANSFER_TIMEOUT_MS) != 0) {
		ecm_restore_pending(adapter, &adapter->rx_ready);

		/* Succeeded. */
		return 0;
	}

	error = ecm_urb_status_error(drv_usb_urb_status(adapter->rx_urb));

	/* Checks the operation status. */
	length = drv_usb_urb_actual_length(adapter->rx_urb);
	if (error == 0 &&
	    (length < ECM_ETHERNET_HEADER_SIZE || length > adapter->frame_max))
		error = EMSGSIZE;
	if (error == 0) {
		/* A packet of the class the frame needs (a driver's receive may take the reserved jumbo ones). */
		packet = packet_buf_alloc_for(0, length, PACKET_BUF_ALLOC_RECEIVE, &error);
	}
	if (error == 0) {
		/* Handles the destination availability. */
		destination = packet_buf_append(packet, length);
		if (destination == NULL)
			error = EMSGSIZE;
		else
			kern_memcpy(destination, adapter->rx_buffer, length);
	}
	if (error == 0) {
		net_device_receive(device, packet);
	} else {
		/* Counts a frame the pool had no packet for as dropped, any other as an error. */
		if (packet != NULL)
			packet_buf_free(packet);
		if (error == ENOBUFS)
			device->rx_dropped++;
		else
			device->rx_errors++;
	}

	ecm_restore_pending(adapter, &adapter->rx_rearm);

	/* Reports operation failure. */
	return 1;
}

/* Asks whether the poll has anything left to do. */
static int
ecm_has_poll_work(
	struct ecm_adapter *adapter)
{
	unsigned long irq = spin_lock_irqsave(&adapter->lock);
	int pending = adapter->ready && adapter->opened && !adapter->closing &&
		      !adapter->stopping && !adapter->quarantined &&
		      (adapter->notification_ready || adapter->rx_ready ||
		       adapter->tx_ready ||
		       (adapter->notification_rearm &&
			!adapter->notification_rearm_active &&
			!adapter->notification_rearm_wait) ||
		       (adapter->rx_rearm && !adapter->rx_rearm_active &&
			!adapter->rx_rearm_wait));

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Returns the computed result. */
	return pending;
}

/* Serves one round of polling for this device. */
static unsigned
ecm_poll_receive(
	struct net_device *device,
	unsigned budget)
{
	unsigned kind;
	int completed;
	struct ecm_adapter *adapter = device->driver_data;
	unsigned cursor, index, work = 0;
	unsigned long irq;
	int notification_completed = 0, rx_completed = 0;

	/* Checks the ecm poll enter result. */
	if (!ecm_poll_enter(adapter))
		return 0;
	irq = spin_lock_irqsave(&adapter->lock);

	cursor = adapter->poll_cursor % ECM_COMPLETION_KINDS;

	spin_unlock_irqrestore(&adapter->lock, irq);

	/* Process each remaining element. */
	for (index = 0; index < ECM_COMPLETION_KINDS && work < budget;
	     index++) {
		/* Handles the kind condition. */
		kind = (cursor + index) % ECM_COMPLETION_KINDS;
		if (kind == ECM_COMPLETION_TX)
			completed = ecm_poll_tx_completion(adapter);
		else if (kind == ECM_COMPLETION_NOTIFICATION)
			completed = ecm_poll_notification_completion(adapter);
		else
			completed = ecm_poll_rx_completion(device, adapter);

		/* Handles the completed condition. */
		if (!completed)
			continue;

		/* Handles the kind condition. */
		if (kind == ECM_COMPLETION_NOTIFICATION)
			notification_completed = 1;
		else if (kind == ECM_COMPLETION_RX)
			rx_completed = 1;
		work++;
		irq = spin_lock_irqsave(&adapter->lock);
		adapter->poll_cursor = (kind + 1U) % ECM_COMPLETION_KINDS;
		spin_unlock_irqrestore(&adapter->lock, irq);
	}

	/* Handles the notification completed condition. */
	if (notification_completed) {
		/* Handles the ecm take rearm condition. */
		if (ecm_take_rearm(adapter, 1))
			(void)ecm_rearm(adapter, 1);
	} else if (work < budget && ecm_take_rearm(adapter, 1)) {
		(void)ecm_rearm(adapter, 1);
		work++;
	}

	/* Handles the rx completed condition. */
	if (rx_completed) {
		/* Handles the ecm take rearm condition. */
		if (ecm_take_rearm(adapter, 0))
			(void)ecm_rearm(adapter, 0);
	} else if (work < budget && ecm_take_rearm(adapter, 0)) {
		(void)ecm_rearm(adapter, 0);
		work++;
	}

	/* Handles the ecm has poll work condition. */
	if (ecm_has_poll_work(adapter))
		net_device_schedule_poll(device);
	ecm_poll_exit(adapter);

	/* Returns the computed result. */
	return work;
}

/* Gives every resource this device held back. */
static void
ecm_release(
	void *driver_data)
{
	kern_free(driver_data);
}

/* Marks the device as ready to carry traffic. */
static void
ecm_set_ready(
	struct ecm_adapter *adapter,
	int ready)
{
	unsigned long irq = spin_lock_irqsave(&adapter->lock);

	adapter->ready = ready != 0;

	spin_unlock_irqrestore(&adapter->lock, irq);
}

/* Gives the transfers this device used back. */
static void
ecm_urbs_free(
	struct ecm_adapter *adapter)
{
	drv_usb_urb_free(adapter->tx_urb);
	drv_usb_urb_free(adapter->rx_urb);
	drv_usb_urb_free(adapter->notification_urb);
	adapter->tx_urb = NULL;
	adapter->rx_urb = NULL;
	adapter->notification_urb = NULL;
}

/* Takes the transfers this device needs. */
static int
ecm_urbs_alloc(
	struct ecm_adapter *adapter)
{
	adapter->notification_urb = drv_usb_urb_alloc(
		adapter->usb_device, adapter->notification_endpoint, 0);
	adapter->rx_urb =
		drv_usb_urb_alloc(adapter->usb_device, adapter->bulk_in, 0);
	adapter->tx_urb =
		drv_usb_urb_alloc(adapter->usb_device, adapter->bulk_out, 0);

	/* Handles the notification urb availability. */
	if (adapter->notification_urb != NULL && adapter->rx_urb != NULL &&
	    adapter->tx_urb != NULL) {
		/* Succeeded. */
		return 0;
	}
	ecm_urbs_free(adapter);

	/* Failed. */
	return ENOMEM;
}

/* Gives the buffers this device used back. */
static void
ecm_buffers_free(
	struct ecm_adapter *adapter)
{
	/* Reserved staging goes with its transfer; only the pointers are forgotten. */
	if (!adapter->buffers_reserved) {
		kern_free(adapter->tx_buffer);
		kern_free(adapter->rx_buffer);
		kern_free(adapter->notification_buffer);
	}

	adapter->tx_buffer = NULL;
	adapter->rx_buffer = NULL;
	adapter->notification_buffer = NULL;
	adapter->buffers_reserved = 0;
}

/*
 * Takes the buffers this device needs: each transfer's reserved staging
 * where the host controller reserves it, and otherwise a block for each.
 * The transfers exist already.
 */
static int
ecm_buffers_alloc(
	struct ecm_adapter *adapter)
{
	int error;

	/* The transfers' own staging, when the host controller reserves it. */
	error = ecm_buffers_reserve(adapter);
	if (error == 0)
		return 0;

	/* A host controller without reservations leaves the buffers to the driver. */
	if (error != EOPNOTSUPP && error != ENOTSUP)
		return error;

	/* The notification transfer's. */
	adapter->notification_buffer = kern_malloc(ECM_NOTIFICATION_SIZE);
	if (adapter->notification_buffer == NULL) {
		ecm_buffers_free(adapter);
		return ENOMEM;
	}

	/* The receive transfer's. */
	adapter->rx_buffer = kern_malloc(adapter->rx_length);
	if (adapter->rx_buffer == NULL) {
		ecm_buffers_free(adapter);
		return ENOMEM;
	}

	/* The transmit transfer's. */
	adapter->tx_buffer = kern_malloc(adapter->frame_max);
	if (adapter->tx_buffer == NULL) {
		ecm_buffers_free(adapter);
		return ENOMEM;
	}

	/* Succeeded: each transfer has a block of the driver's. */
	return 0;
}

/*
 * Reserves each transfer's DMA staging once and makes it the transfer's
 * buffer, so that no submission allocates or copies.  EOPNOTSUPP or
 * ENOTSUP from the first reservation says the host controller has none.
 * The buffers are published only when every transfer has its staging.
 */
static int
ecm_buffers_reserve(
	struct ecm_adapter *adapter)
{
	uint8_t *notification_buffer;
	uint8_t *rx_buffer;
	uint8_t *tx_buffer;
	size_t capacity;
	int error;

	/* The notification transfer's. */
	error = drv_usb_urb_reserve_transfer(adapter->notification_urb, ECM_NOTIFICATION_SIZE);
	if (error != 0)
		return error;

	notification_buffer = drv_usb_urb_reserved_buffer(adapter->notification_urb, &capacity);
	if (notification_buffer == NULL)
		return EIO;

	/* The receive transfer's. */
	error = drv_usb_urb_reserve_transfer(adapter->rx_urb, adapter->rx_length);
	if (error != 0)
		return error;

	rx_buffer = drv_usb_urb_reserved_buffer(adapter->rx_urb, &capacity);
	if (rx_buffer == NULL)
		return EIO;

	/* The transmit transfer's. */
	error = drv_usb_urb_reserve_transfer(adapter->tx_urb, adapter->frame_max);
	if (error != 0)
		return error;

	tx_buffer = drv_usb_urb_reserved_buffer(adapter->tx_urb, &capacity);
	if (tx_buffer == NULL)
		return EIO;

	/* Every transfer runs in its own staging. */
	adapter->notification_buffer = notification_buffer;
	adapter->rx_buffer = rx_buffer;
	adapter->tx_buffer = tx_buffer;
	adapter->buffers_reserved = 1;

	/* Succeeded: no submission allocates. */
	return 0;
}

/* Publishes this device as a network interface. */
static int
ecm_net_device_create(
	struct ecm_adapter *adapter,
	const uint8_t mac[6])
{
	struct net_device *device = net_device_alloc();
	unsigned index;
	int error = ENOSPC;

	/* Handles the device availability. */
	if (device == NULL)
		return ENOSPC;
	device->flags = NET_DEVICE_BROADCAST | NET_DEVICE_MULTICAST;
	device->mtu = ECM_MTU;
	device->mtu_max = (unsigned)(adapter->frame_max - ECM_ETHERNET_HEADER_SIZE);
	kern_memcpy(device->hwaddr, mac, 6U);
	device->hwaddr_len = 6U;
	device->ops = &ecm_net_ops;
	device->driver_data = adapter;
	/* Process each remaining element. */
	for (index = 0; index < NET_DEVICE_MAX; index++) {
		device->name[0] = 'u';
		device->name[1] = 'e';
		device->name[2] = (char)('0' + index);
		device->name[3] = '\0';

		/* Checks the operation status. */
		error = net_device_create(device);
		if (error != EEXIST)
			break;
	}
	if (error != 0) {
		device->driver_data = NULL;
		net_device_destroy(device);

		/* Failed. */
		return error;
	}

	adapter->net_device = device;

	/* Succeeded. */
	return 0;
}

/* Binds this driver to an interface the bus has matched. */
static int
ecm_attach(
	struct drv_usb_interface *interface,
	const struct drv_usb_id *id)
{
	struct ecm_binding binding;
	struct ecm_adapter *adapter;
	uint8_t mac[6];
	int error;

	(void)id;

	/* Checks the ecm binding parse result. */
	if (!ecm_binding_parse(interface, &binding))
		return ENODEV;

	/* Handles the adapter availability. */
	adapter = kern_malloc(sizeof(*adapter));
	if (adapter == NULL)
		return ENOMEM;
	kern_memset(adapter, 0, sizeof(*adapter));
	adapter->usb_device = binding.device;
	adapter->control = binding.control;
	adapter->data = binding.data;
	adapter->notification_endpoint = binding.notification;
	adapter->bulk_in = binding.bulk_in;
	adapter->bulk_out = binding.bulk_out;
	adapter->data_alternate = binding.data_alternate;
	adapter->bulk_out_max_packet_size =
		drv_usb_endpoint_max_packet_size(binding.bulk_out);
	adapter->frame_max = binding.max_segment_size;
	if (adapter->frame_max > ECM_FRAME_MAX)
		adapter->frame_max = ECM_FRAME_MAX;
	adapter->rx_length = ecm_rx_length(adapter->frame_max,
					   drv_usb_endpoint_max_packet_size(binding.bulk_in));
	adapter->notification_length = drv_usb_cdc_notification_transfer_length(
		drv_usb_endpoint_max_packet_size(binding.notification));
	spin_init(&adapter->lock, LOCK_RANK_DEVICE, "usb-cdc-ecm");

	/* Checks the operation status. */
	error = drv_usb_interface_set_driver_data(interface, adapter);
	if (error != 0) {
		kern_free(adapter);

		/* Failed. */
		return error;
	}

	/* Checks the operation status. */
	error = drv_usb_interface_claim(interface, binding.data);
	if (error != 0)
		return error;

	/* Checks the operation status. */
	error = ecm_get_mac(&binding, mac);
	if (error != 0)
		return error;

	/* Takes the transfers. */
	error = ecm_urbs_alloc(adapter);
	if (error != 0)
		return error;

	/* Gives each transfer its buffer, its reserved staging where there is one. */
	error = ecm_buffers_alloc(adapter);
	if (error != 0)
		return error;

	/* Publishes the network interface. */
	error = ecm_net_device_create(adapter, mac);
	if (error != 0)
		return error;

	/* Starts the worker now, while memory for its stack is to be had. */
	error = ecm_worker_start(adapter);
	if (error != 0)
		return error;

	/* Checks the operation status. */
	error = drv_usb_interface_set_alternate(binding.data,
						binding.data_alternate);
	if (error != 0)
		return error;
	ecm_set_ready(adapter, 1);
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"usb-cdc-ecm: %s mac=%02x:%02x:%02x:%02x:%02x:%02x "
		"segment=%u mtu_max=%u rx_urb=%zu reserved=%u\n",
		adapter->net_device->name, mac[0], mac[1], mac[2], mac[3],
		mac[4], mac[5], binding.max_segment_size,
		adapter->net_device->mtu_max, adapter->rx_length,
		adapter->buffers_reserved);

	/* Succeeded. */
	return 0;
}

/* Gives that interface up and everything held for it. */
static int
ecm_detach(
	struct drv_usb_interface *interface,
	unsigned flags)
{
	struct ecm_adapter *adapter = drv_usb_interface_driver_data(interface);
	int error;

	/* Handles the adapter availability. */
	if (adapter == NULL)
		return 0;
	ecm_set_ready(adapter, 0);

	/* Ends the worker before the interface it polls goes. */
	error = ecm_worker_join(adapter);
	if (error != 0)
		return error;

	/* Checks the operation status. */
	error = ecm_stop(adapter);
	if (error != 0)
		return error;

	/* Checks the operation status. */
	if ((flags & (DRV_USB_DETACH_FORCE | DRV_USB_DETACH_ATTACH_FAILED)) ==
	    0) {
		/* Checks the operation status. */
		error = drv_usb_interface_set_alternate(adapter->data, 0);
		if (error != 0)
			return error;
	}

	/* Checks the operation status. */
	error = adapter->net_device != NULL
			? net_device_gone(adapter->net_device)
			: 0;
	if (error != 0)
		return error;
	ecm_urbs_free(adapter);
	ecm_buffers_free(adapter);

	/* Handles the net device availability. */
	if (adapter->net_device != NULL)
		net_device_destroy(adapter->net_device);
	else
		kern_free(adapter);

	/* Succeeded. */
	return 0;
}

/* Takes the device out of service at system shutdown. */
static void
ecm_shutdown(
	struct drv_usb_interface *interface)
{
	struct ecm_adapter *adapter = drv_usb_interface_driver_data(interface);

	/* Handles the adapter availability. */
	if (adapter != NULL) {
		ecm_set_ready(adapter, 0);
		(void)ecm_stop(adapter);
	}
}

/* Reports whether this driver can drive an interface. */
static int
ecm_match(
	struct drv_usb_interface *interface,
	const struct drv_usb_id *id)
{
	int error;
	struct ecm_binding binding;

	(void)id;

	/*
	 * NCM returns 100.  A function offering both standards configurations
	 * retains the richer NCM choice while an ECM-only configuration remains
	 * eligible.
	 */
	error = ecm_binding_parse(interface, &binding) ? 80 : 0;

	/* Returns the computed result. */
	return error;
}
