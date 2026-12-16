/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * USB hub port power supervision: the decision of what to do about a port
 * whose power is off
 *
 * A hub turns a port's power off by itself when it sees an over-current
 * condition on the port, and the port then reports nothing until power is
 * turned on again: a device plugged in later raises no connection change.
 * The hub driver turns every port on once when it attaches, so a port that
 * lost its power afterwards stays dead.  The driver reads each port's
 * status periodically and asks the function below what to do with it.  The
 * function holds no lock and touches no hardware; the caller owns the state
 * of each port.
 */

#ifndef KERN_DRIVERS_USB_USB_HUB_POWER_H
#define KERN_DRIVERS_USB_USB_HUB_POWER_H

#include <stdint.h>

/* The over-current bit of wPortStatus (USB 2.0 Table 11-21). */
#define USB_HUB_STATUS_OVER_CURRENT 0x0008U

/*
 * The power bit of wPortStatus (USB 2.0 Table 11-21).  Bit 9 is the low
 * speed bit on a USB 2.0 hub and is not the power bit.
 */
#define USB_HUB_STATUS_POWER 0x0100U

/* How many times power is turned on again before the port is given up. */
#define USB_HUB_POWER_TRIES 5U

/*
 * How many checks in a row must find the power on before the count of
 * tries is forgotten, so that a port that holds its power is not charged
 * for old attempts.
 */
#define USB_HUB_POWER_HOLD 5U

/*
 * What the supervision remembers about one port.
 *
 * The caller keeps one for each port of a hub, zeroed when the hub attaches,
 * and it lives as long as the hub's driver state does.
 */
struct usb_hub_port_power {
	/* How many times power was turned on again since it last held. */
	uint8_t tries;

	/* How many checks in a row found the power on since the last try. */
	uint8_t held;

	/* Non-zero once the current over-current condition was reported. */
	uint8_t over_current_told;

	/* Non-zero once the port was given up and reported. */
	uint8_t given_up;
};

/* What the caller does after a check of one port. */
enum usb_hub_power_step {
	/* Nothing to do. */
	USB_HUB_POWER_NONE,

	/* Report that the hub cut the port's power on over-current. */
	USB_HUB_POWER_OVER_CURRENT,

	/* Turn the port's power on again. */
	USB_HUB_POWER_ON,

	/* Report that the port is left without power. */
	USB_HUB_POWER_GIVE_UP
};

/*
 * Decides what to do about a port from its wPortStatus.
 *
 * status is the low sixteen bits of the status the hub reported; the change
 * bits above them are not looked at.  A port with power needs nothing, and
 * after enough such checks in a row its tries are forgotten.  A port in
 * over-current is reported once and its power is left off while the
 * condition lasts, because turning it on into a short only trips the hub
 * again.  Any other port without power is turned on again, up to
 * USB_HUB_POWER_TRIES times, and then given up once.
 */
static inline enum usb_hub_power_step
usb_hub_power_step(
	struct usb_hub_port_power *port,
	uint32_t status)
{
	/* A port with power ends its over-current and its give-up. */
	if ((status & USB_HUB_STATUS_POWER) != 0) {
		port->over_current_told = 0;
		port->given_up = 0;

		/* Forgets the tries once the power has held long enough. */
		if (port->tries != 0) {
			port->held++;
			if (port->held >= USB_HUB_POWER_HOLD) {
				port->tries = 0;
				port->held = 0;
			}
		}

		return USB_HUB_POWER_NONE;
	}

	/* A port without power has not held it. */
	port->held = 0;

	/* An over-current port is reported once and left off. */
	if ((status & USB_HUB_STATUS_OVER_CURRENT) != 0) {
		if (port->over_current_told == 0) {
			port->over_current_told = 1;
			return USB_HUB_POWER_OVER_CURRENT;
		}

		return USB_HUB_POWER_NONE;
	}

	/* A port already given up stays so. */
	if (port->given_up != 0)
		return USB_HUB_POWER_NONE;

	/* A port that used up its tries is given up and reported once. */
	if (port->tries >= USB_HUB_POWER_TRIES) {
		port->given_up = 1;
		return USB_HUB_POWER_GIVE_UP;
	}

	/* Otherwise its power is turned on again. */
	port->tries++;
	return USB_HUB_POWER_ON;
}

#endif /* KERN_DRIVERS_USB_USB_HUB_POWER_H */
