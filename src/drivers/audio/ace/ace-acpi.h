/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ACPI side of the audio controller: the SoundWire manager, its link
 * properties and the peripheral device found under the controller.
 *
 * The values are copied out of the namespace into a plain structure, so the
 * rest of the driver never holds an ACPI object.
 */

#ifndef ACE_ACPI_H
#define ACE_ACPI_H

#include <stdint.h>

/*
 * The bits of ace_acpi_link.present, one per property the firmware may leave
 * out.
 *
 * A clear bit means the property was not provided and the platform default
 * applies; the active-management bits are used to build the register value.
 */
#define ACE_ACPI_LINK_HAS_IP_CLOCK	0x0001U
#define ACE_ACPI_LINK_HAS_QUIRKS	0x0002U
#define ACE_ACPI_LINK_HAS_CLOCKS	0x0004U
#define ACE_ACPI_LINK_HAS_FRAME_RATE	0x0008U
#define ACE_ACPI_LINK_HAS_ROWS		0x0010U
#define ACE_ACPI_LINK_HAS_CLDE		0x0020U
#define ACE_ACPI_LINK_HAS_DOAISE2	0x0040U
#define ACE_ACPI_LINK_HAS_DODSE2	0x0080U
#define ACE_ACPI_LINK_HAS_CLDS		0x0100U
#define ACE_ACPI_LINK_HAS_CLSS		0x0200U
#define ACE_ACPI_LINK_HAS_DOAISE	0x0400U
#define ACE_ACPI_LINK_HAS_DOAIS		0x0800U
#define ACE_ACPI_LINK_HAS_DODSE		0x1000U
#define ACE_ACPI_LINK_HAS_DODS		0x2000U

/*
 * The most clock frequencies a link may list.
 *
 * A longer list is truncated when it is read.
 */
#define ACE_ACPI_CLOCKS_MAX 4U

/* The value of a quirk mask the firmware did not give. */
#define ACE_ACPI_QUIRK_UNKNOWN 0xFFFFFFFFU

/*
 * The properties of one SoundWire link that the hardware modules need.
 *
 * One instance stands for the properties of one link; it is filled by
 * ace_acpi_read and copied into the controller.  A property the firmware
 * does not provide has its bit clear in present and its value is 0.  The
 * clock values are in Hz, the frame rate is in frames per second, and the
 * active-management values are the raw field values of the register.
 */
struct ace_acpi_link {
	/* fields: begin */
	unsigned present;
	uint32_t ip_clock_hz;
	uint32_t quirk_mask;
	uint32_t clock_hz[ACE_ACPI_CLOCKS_MAX];
	unsigned clock_count;
	uint32_t frame_rate;
	unsigned rows;
	unsigned clde;
	unsigned doaise2;
	unsigned dodse2;
	unsigned clds;
	unsigned clss;
	unsigned doaise;
	unsigned doais;
	unsigned dodse;
	unsigned dods;
	/* fields: end */
};

/*
 * Everything the first stage of the driver reads from ACPI.
 *
 * One instance stands for the manager, link 0 and the peripheral at the
 * time of attach; the controller keeps it for its life.  It holds no ACPI
 * object and no pointer into the namespace.  The manager list is the bit
 * mask of links the firmware says exist, the peripheral address is its _ADR,
 * and the port lists are bit masks of data port numbers.
 */
struct ace_acpi_config {
	/* fields: begin */
	uint32_t manager_list;
	unsigned master_count;
	struct ace_acpi_link link0;
	uint64_t peripheral_adr;
	unsigned paging_supported;
	uint32_t source_ports;
	uint32_t sink_ports;
	/*
	 * The sidecar amplifiers the peripheral's smart-amplifier function
	 * lists, at most four.  Each has its type, the chip select mask it is
	 * wired to and, when the firmware gives one, its calibration index
	 * (cal_valid says so).  spk_id_valid says the firmware gave a speaker
	 * identifier.
	 */
	unsigned sidecar_count;
	uint32_t sidecar_type[4];
	uint32_t sidecar_spi_mask[4];
	unsigned sidecar_cal_valid[4];
	unsigned sidecar_cal_index[4];
	unsigned spk_id_valid;
	unsigned spk_id;
	/*
	 * The vendor quirk mask the firmware gives links 1 to 3, in that order,
	 * or ACE_ACPI_QUIRK_UNKNOWN when it gives none or the manager does not
	 * list the link.  The driver only reports them: it leaves those links
	 * off.
	 */
	uint32_t other_quirk[3];
	/* fields: end */
};

/*
 * Reads the SoundWire manager, link 0 and peripheral properties.
 *
 * Input: pci_adr is the _ADR of the controller (device and function packed
 * as ACPI defines); config is not NULL.
 * Output: on success config holds the properties; on error it is
 * unspecified.  The namespace is walked first to collect candidate paths
 * without evaluating anything, then each candidate is looked up again and
 * evaluated; a lookup that fails is retried from the walk once.
 * Precondition: the ACPI namespace is loaded.
 * Errors: ENODEV when no SoundWire manager lies under the controller, EINVAL
 * when a property has the wrong type or a required property is absent,
 * ENOMEM on allocation failure.
 * Spec: ACPI Specification (_ADR, _DSD); UEFI Forum Device Properties UUID
 * for _DSD and Hierarchical Data Extension UUID for _DSD.
 * Untrusted input: property content comes from firmware; it is checked for
 * type and length before it is stored, and the walk collects at most a fixed
 * number of candidates.
 * Locks: ctl_mutex may be held; the ACPI interpreter locks are taken inside
 * the calls it makes.
 */
int
ace_acpi_read(
	uint32_t pci_adr,
	struct ace_acpi_config *config);

#endif
