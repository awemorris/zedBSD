/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi PHY database of the two-image firmware (8000 and 9000
 * families).
 *
 * While the initialization image calibrates the radio it reports the
 * results as PHY database notifications, one section each.  The driver keeps
 * every section until the runtime image is up and then hands them back to
 * it, section by section.  A section is a configuration section, a section
 * that holds for every channel, or a section of one channel group (power
 * amplifier predistortion or transmit power); a later section of the same
 * type and group replaces the earlier one.
 *
 * The store is a fixed pool: replacing a section moves the sections behind
 * it down, so the pool holds only the newest copy of each.  The store is not
 * locked; its owner serializes every call.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_PHYDB_H
#define KERN_DRIVERS_INTEL_WIFI_PHYDB_H

#include <stddef.h>
#include <stdint.h>

/*
 * The opcodes of the PHY database notification (sent by the initialization
 * image) and of the command that hands a section to the runtime image, both
 * of the classic group, and the section types.  A notification and the
 * command carry the type (le16), the length of the data (le16) and the data;
 * the data of a channel-group section begins with its group (le16).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * commands.h (CALIB_RES_NOTIF_PHY_DB), fw/api/cmdhdr.h (struct
 * iwl_calib_res_notif_phy_db) and iwl-phy-db.c (PHY_DB_CMD, enum
 * iwl_phy_db_section_type).
 */
#define INTEL_WIFI_PHYDB_NOTIFICATION_OPCODE	0x6bU
#define INTEL_WIFI_PHYDB_COMMAND_OPCODE		0x6cU
#define INTEL_WIFI_PHYDB_HEADER_SIZE		4U
#define INTEL_WIFI_PHYDB_TYPE_CFG		1U
#define INTEL_WIFI_PHYDB_TYPE_CALIB_NCH		2U
#define INTEL_WIFI_PHYDB_TYPE_CALIB_CHG_PAPD	4U
#define INTEL_WIFI_PHYDB_TYPE_CALIB_CHG_TXP	5U

/*
 * The most channel groups of each kind and the bytes of all sections
 * together.  The 8000 family's firmware uses four predistortion groups (one
 * per band range) and fewer transmit power groups than the limit.
 */
#define INTEL_WIFI_PHYDB_GROUP_LIMIT		16U
#define INTEL_WIFI_PHYDB_POOL_SIZE		32768U

/* The results of the store. */
enum intel_wifi_phydb_result {
	INTEL_WIFI_PHYDB_OK = 0,
	INTEL_WIFI_PHYDB_INVALID = 1,
	INTEL_WIFI_PHYDB_MALFORMED = 2,
	INTEL_WIFI_PHYDB_FULL = 3,
	INTEL_WIFI_PHYDB_MISSING = 4
};

/* One kept section: where its data starts in the pool and how long it is. */
struct intel_wifi_phydb_entry {
	uint32_t offset;
	uint16_t size;
	uint8_t present;
};

/*
 * The kept sections.
 *
 * cfg and nch are the configuration and the all-channel sections; papd and
 * txp the channel-group sections by group, papd_count and txp_count one more
 * than the highest group kept.  used counts the pool's bytes in use; stored
 * counts the notifications taken, and last_type and last_length describe the
 * last notification offered, also a refused one.
 */
struct intel_wifi_phydb {
	struct intel_wifi_phydb_entry cfg;
	struct intel_wifi_phydb_entry nch;
	struct intel_wifi_phydb_entry papd[INTEL_WIFI_PHYDB_GROUP_LIMIT];
	struct intel_wifi_phydb_entry txp[INTEL_WIFI_PHYDB_GROUP_LIMIT];
	uint16_t papd_count;
	uint16_t txp_count;
	uint32_t used;
	uint32_t stored;
	uint16_t last_type;
	uint16_t last_length;
	uint8_t pool[INTEL_WIFI_PHYDB_POOL_SIZE];
};

/* Empties the store. */
void drv_intel_wifi_phydb_reset(struct intel_wifi_phydb *db);

/*
 * Keeps the section of one PHY database notification (its payload), in
 * place of an earlier section of the same type and group.
 *
 * Reports MALFORMED for a payload shorter than its header or its data, a
 * type that is none of the four, a channel-group section without its group
 * or with a group at or above the limit, FULL when the pool cannot hold
 * the section (the earlier copy is kept), and INVALID for a missing object.
 * An empty configuration or all-channel section is kept as empty.
 */
int drv_intel_wifi_phydb_store(struct intel_wifi_phydb *db, const uint8_t *payload, size_t length);

/*
 * Finds the kept section of a type and group (0 for the configuration and
 * all-channel sections).  Reports MISSING when none is kept.
 */
int drv_intel_wifi_phydb_section(const struct intel_wifi_phydb *db, uint16_t type, uint16_t group, const uint8_t **data, uint16_t *size);

/*
 * Encodes the command that hands the kept section of a type and group to the
 * runtime image into bytes (capacity of them): the type (le16), the length of
 * the data (le16) and the data.  *length is the command's length.
 *
 * Reports MISSING when the section is not kept and FULL when the command does
 * not fit capacity.
 */
int drv_intel_wifi_phydb_command(const struct intel_wifi_phydb *db, uint16_t type, uint16_t group, uint8_t *bytes, size_t capacity, size_t *length);

#endif
