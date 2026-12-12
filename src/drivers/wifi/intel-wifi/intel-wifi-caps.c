/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi radio capabilities.
 *
 * Every band the NVM enables gets HT when the module allows 802.11n; the
 * 5 GHz band gets VHT when it allows 802.11ac, and either band HE when it
 * allows 802.11ax.  The MCS sets cover one or two streams as the chains
 * and the MIMO setting allow.  The 2.4 GHz band announces 20 MHz only, so
 * the 20/40 MHz coexistence rules never apply.  VHT announces 160 MHz only
 * when the adapter supports it.  Receive A-MSDU stays at the smallest size,
 * because a receive buffer holds 4 KiB.  Beamformee is not announced.
 *
 * The radio flags follow the firmware: WMM and receive block-ack always;
 * host-started transmit sessions and the host reorder timer when the host
 * chooses rates, the firmware's reorder word when the firmware does; and
 * transmit completion when the driver reports every frame.
 */

#include "intel-wifi-caps.h"
#include <kern/kcrt.h>

#include <stdint.h>

/* Marks a parameter the body does not read. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Builds the description of a radio for the common WLAN layer.
 *
 * Reports INVALID for a missing NVM or a width other than 80 or 160 MHz,
 * and UNSUPPORTED when the NVM enables no band.
 */
int
drv_intel_wifi_caps_build(
	const struct intel_wifi_caps_input *input,
	struct wlan_radio_capabilities *capabilities)
{
	UNUSED_PARAMETER(input);
	UNUSED_PARAMETER(capabilities);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_CAPS_UNSUPPORTED;
}
