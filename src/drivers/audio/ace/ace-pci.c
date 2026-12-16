/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PCI entry of the Intel ACE audio driver.
 *
 * The driver binds to the audio controller of the Lunar Lake platform in the
 * mode in which the firmware does not run on the DSP.  Playback and recording
 * go through the controller's DMA streams to a CS42L43 codec on a SoundWire
 * link, which in turn feeds two CS35L56 speaker amplifiers over its SPI
 * master.  The modules are:
 *
 *   ace-pci       PCI attach, detach, suspend, resume, interrupts, worker
 *   ace-setup     the worker's step machine and the readiness wait
 *   ace-audio     the audio framework operations and stream parking
 *   ace-stream    the controller's DMA streams
 *   ace-ctrl      controller reset, link power, interrupt enables
 *   ace-caps      capability list and multiple-link capability
 *   ace-sdwshim   the platform's SoundWire block
 *   ace-acpi      ACPI properties (ace-dsd parses _DSD, ace-nhlt the table)
 *   ace-fw        firmware files
 *   sdw-cdns      the SoundWire manager
 *   sdw-bus       the SoundWire bus (sdw-cmd, sdw-alloc, sdw-port)
 *   cs42l43       the codec (cs42l43-seq, cs42l43-spi)
 *   cs35l56       the amplifiers (cs35l56-cal, cs35l56-wmfw)
 *
 * The driver's private header ace-internal.h defines the controller and the
 * lock order.
 */

#include <stddef.h>

#include <drivers/audio/pci-ace.h>
#include <uapi/errno.h>

#include "ace-internal.h"

/*
 * Registers the driver with the PCI core.
 *
 * The function has no implementation yet and does nothing.
 */
int
drv_pci_ace_driver_register(void)
{
	/* Reports that the driver cannot be registered. */
	return ENOSYS;
}
