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

#include "ace-fn.h"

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

/*
 * The most links a manager lists, the most peripherals one link keeps and
 * the most vendor properties one link's pool keeps.
 *
 * More peripherals than a link keeps are dropped, in the order of their
 * addresses, and more properties than a pool keeps are counted and dropped.
 */
#define ACE_ACPI_LINKS_MAX 4U
#define ACE_ACPI_PERIPHERALS_MAX 8U
#define ACE_ACPI_PROPS_MAX 96U

/*
 * The bit of a link's quirk mask that says the platform does not use the
 * link.
 *
 * Value(s) referenced: Linux 7.1 include/linux/soundwire/sdw_intel.h
 * (SDW_INTEL_QUIRK_MASK_BUS_DISABLE).
 */
#define ACE_ACPI_LINK_QUIRK_BUS_DISABLE 0x2U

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
 * One SoundWire peripheral a link lists, with what its device properties say
 * and where its vendor properties lie.
 *
 * One instance stands for one peripheral device of the manager.  adr is its
 * _ADR; the paging flag and the port masks come from its device properties
 * and are 0 when it has none.  prop_first and prop_count name the records of
 * the link's pool that came from the peripheral's functions.
 */
struct ace_acpi_peripheral {
	/* fields: begin */
	uint64_t adr;
	unsigned paging_supported;
	uint32_t source_ports;
	uint32_t sink_ports;
	unsigned prop_first;
	unsigned prop_count;
	/* fields: end */
};

/*
 * Everything the firmware says about one link of the manager.
 *
 * One instance stands for one link number.  listed is nonzero when the
 * manager's list has the link.  props are the link's own properties, with
 * every bit of present clear when the firmware gave none.  The peripherals
 * are those whose _ADR names the link, in the order of their addresses.  The
 * pool holds the integer vendor properties of the functions of all of them;
 * a record is a copy, so the pool needs no ACPI object.  prop_dropped counts
 * the properties that did not fit the pool or whose name was too long.
 */
struct ace_acpi_link_info {
	/* fields: begin */
	unsigned listed;
	struct ace_acpi_link props;
	unsigned peripheral_count;
	struct ace_acpi_peripheral peripheral[ACE_ACPI_PERIPHERALS_MAX];
	struct ace_fn_prop prop[ACE_ACPI_PROPS_MAX];
	unsigned prop_count;
	unsigned prop_dropped;
	/* fields: end */
};

/*
 * Everything the first stage of the driver reads from ACPI.
 *
 * One instance stands for the manager, its links and their peripherals at
 * the time of attach; the controller keeps it for its life.  The fields
 * link0, peripheral_adr, paging_supported, source_ports, sink_ports, the
 * sidecar fields, spk_id and other_quirk repeat what links[] holds for link
 * 0 and the first peripheral on it, for the code that has not moved to
 * links[] yet.  It holds no ACPI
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
	/* The links of the manager list, one entry per link number. */
	struct ace_acpi_link_info links[ACE_ACPI_LINKS_MAX];
	/* fields: end */
};

/*
 * Reads the SoundWire manager, its links, the peripherals of the links and
 * their vendor properties.
 *
 * Input: pci_adr is the _ADR of the controller (device and function packed
 * as ACPI defines); config is not NULL.
 * Output: on success config holds the properties; on error it is
 * unspecified.  Link 0's properties are required; those of the other listed
 * links are read when they can be and left empty otherwise.  Every device
 * child of the manager whose _ADR names a listed link is a peripheral of that
 * link.  A function of a peripheral that has an expansion package gives its
 * integer properties to the pool of the link; a function whose package cannot
 * be read is logged and skipped, and a property that does not fit the pool is
 * counted and reported once.  A listed link that has no peripheral and is not
 * disabled by its quirk is reported.  The namespace is walked first to collect candidate paths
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
