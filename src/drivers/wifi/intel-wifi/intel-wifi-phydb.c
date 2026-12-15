/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi PHY database of the two-image firmware (8000 and 9000
 * families): the calibration sections the initialization image reports, kept
 * in a fixed pool until the runtime image takes them back.
 */

#include "intel-wifi-phydb.h"
#include <drivers/kapi/kcrt.h>

#include <stddef.h>
#include <stdint.h>

static struct intel_wifi_phydb_entry *iwifi_phydb_entry(struct intel_wifi_phydb *db, uint16_t type, uint16_t group);
static void iwifi_phydb_remove(struct intel_wifi_phydb *db, struct intel_wifi_phydb_entry *entry);
static void iwifi_phydb_shift(struct intel_wifi_phydb_entry *entry, uint32_t offset, uint32_t size);
static uint16_t iwifi_phydb_le16(const uint8_t *bytes);
static void iwifi_phydb_put_le16(uint8_t *bytes, uint16_t value);

/*
 * Empties the store.
 */
void
drv_intel_wifi_phydb_reset(
	struct intel_wifi_phydb *db)
{
	/* Nothing to empty. */
	if (db == NULL)
		return;

	/* Forgets every section; the pool's bytes are not cleared. */
	kern_memset(&db->cfg, 0, sizeof(db->cfg));
	kern_memset(&db->nch, 0, sizeof(db->nch));
	kern_memset(db->papd, 0, sizeof(db->papd));
	kern_memset(db->txp, 0, sizeof(db->txp));
	db->papd_count = 0U;
	db->txp_count = 0U;
	db->used = 0U;
	db->stored = 0U;
	db->last_type = 0U;
	db->last_length = 0U;
}

/*
 * Keeps the section of one PHY database notification.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/
 * iwl-phy-db.c (iwl_phy_db_set_section: the type and length words, the
 * group word that opens a channel-group section, and the replacement of an
 * earlier section of the same type and group).  Unlike Linux, which sizes
 * the group lists by the first group the firmware sends, the lists here have
 * a fixed limit and grow with the highest group kept.
 */
int
drv_intel_wifi_phydb_store(
	struct intel_wifi_phydb *db,
	const uint8_t *payload,
	size_t length)
{
	struct intel_wifi_phydb_entry *entry;
	uint16_t type;
	uint16_t size;
	uint16_t group;
	uint32_t needed;

	/* Refuses missing objects. */
	if (db == NULL || payload == NULL)
		return INTEL_WIFI_PHYDB_INVALID;

	/* Refuses a payload shorter than its header. */
	db->last_type = 0U;
	db->last_length = 0U;
	if (length < INTEL_WIFI_PHYDB_HEADER_SIZE)
		return INTEL_WIFI_PHYDB_MALFORMED;

	/* Reads the type and length; the data may be followed by padding. */
	type = iwifi_phydb_le16(payload);
	size = iwifi_phydb_le16(payload + 2U);
	db->last_type = type;
	db->last_length = size;
	if ((size_t)size > length - INTEL_WIFI_PHYDB_HEADER_SIZE)
		return INTEL_WIFI_PHYDB_MALFORMED;

	/* A channel-group section opens with its group. */
	group = 0U;
	if (type == INTEL_WIFI_PHYDB_TYPE_CALIB_CHG_PAPD ||
	    type == INTEL_WIFI_PHYDB_TYPE_CALIB_CHG_TXP) {
		/* Refuses a section without its group. */
		if (size < 2U)
			return INTEL_WIFI_PHYDB_MALFORMED;
		group = iwifi_phydb_le16(payload + INTEL_WIFI_PHYDB_HEADER_SIZE);
	}

	/* Refuses an unknown type and a group past the limit. */
	entry = iwifi_phydb_entry(db, type, group);
	if (entry == NULL)
		return INTEL_WIFI_PHYDB_MALFORMED;

	/* Refuses a section the pool cannot hold, keeping the earlier copy. */
	needed = db->used + size;
	if (entry->present)
		needed -= entry->size;
	if (needed > INTEL_WIFI_PHYDB_POOL_SIZE)
		return INTEL_WIFI_PHYDB_FULL;

	/* Drops the earlier copy, then appends the new one. */
	if (entry->present)
		iwifi_phydb_remove(db, entry);
	if (size != 0U)
		kern_memcpy(db->pool + db->used, payload + INTEL_WIFI_PHYDB_HEADER_SIZE, size);
	entry->offset = db->used;
	entry->size = size;
	entry->present = 1U;
	db->used += size;

	/* Counts the groups up to the highest one kept. */
	if (type == INTEL_WIFI_PHYDB_TYPE_CALIB_CHG_PAPD && group >= db->papd_count)
		db->papd_count = (uint16_t)(group + 1U);
	if (type == INTEL_WIFI_PHYDB_TYPE_CALIB_CHG_TXP && group >= db->txp_count)
		db->txp_count = (uint16_t)(group + 1U);

	/* Succeeded: the section is kept. */
	db->stored++;
	return INTEL_WIFI_PHYDB_OK;
}

/*
 * Finds the kept section of a type and group.
 */
int
drv_intel_wifi_phydb_section(
	const struct intel_wifi_phydb *db,
	uint16_t type,
	uint16_t group,
	const uint8_t **data,
	uint16_t *size)
{
	struct intel_wifi_phydb_entry *entry;

	/* Refuses missing objects. */
	if (db == NULL || data == NULL || size == NULL)
		return INTEL_WIFI_PHYDB_INVALID;

	/* Reports a section that is not kept. */
	entry = iwifi_phydb_entry((struct intel_wifi_phydb *)db, type, group);
	if (entry == NULL || !entry->present)
		return INTEL_WIFI_PHYDB_MISSING;

	/* Succeeded: the section's data in the pool. */
	*data = db->pool + entry->offset;
	*size = entry->size;
	return INTEL_WIFI_PHYDB_OK;
}

/*
 * Encodes the command that hands one kept section to the runtime image.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/
 * iwl-phy-db.c (iwl_send_phy_db_cmd: the type and the length, then the
 * section's data as it was kept).
 */
int
drv_intel_wifi_phydb_command(
	const struct intel_wifi_phydb *db,
	uint16_t type,
	uint16_t group,
	uint8_t *bytes,
	size_t capacity,
	size_t *length)
{
	const uint8_t *data;
	uint16_t size;
	int result;

	/* Refuses missing objects. */
	if (db == NULL || bytes == NULL || length == NULL)
		return INTEL_WIFI_PHYDB_INVALID;

	/* Finds the section; one that is not kept has no command. */
	result = drv_intel_wifi_phydb_section(db, type, group, &data, &size);
	if (result != INTEL_WIFI_PHYDB_OK)
		return result;

	/* Refuses a command larger than the caller's buffer. */
	if ((size_t)size > capacity || capacity - (size_t)size < INTEL_WIFI_PHYDB_HEADER_SIZE)
		return INTEL_WIFI_PHYDB_FULL;

	/* Writes the type and the length, then the data. */
	iwifi_phydb_put_le16(bytes, type);
	iwifi_phydb_put_le16(bytes + 2U, size);
	if (size != 0U)
		kern_memcpy(bytes + INTEL_WIFI_PHYDB_HEADER_SIZE, data, size);

	/* Succeeded: the command is the header and the data. */
	*length = INTEL_WIFI_PHYDB_HEADER_SIZE + (size_t)size;
	return INTEL_WIFI_PHYDB_OK;
}

/* Finds the slot of a type and group, or NULL for an unknown one. */
static struct intel_wifi_phydb_entry *
iwifi_phydb_entry(
	struct intel_wifi_phydb *db,
	uint16_t type,
	uint16_t group)
{
	/* The two sections without a group. */
	if (type == INTEL_WIFI_PHYDB_TYPE_CFG && group == 0U)
		return &db->cfg;
	if (type == INTEL_WIFI_PHYDB_TYPE_CALIB_NCH && group == 0U)
		return &db->nch;

	/* The channel-group sections up to the limit. */
	if (group >= INTEL_WIFI_PHYDB_GROUP_LIMIT)
		return NULL;
	if (type == INTEL_WIFI_PHYDB_TYPE_CALIB_CHG_PAPD)
		return &db->papd[group];
	if (type == INTEL_WIFI_PHYDB_TYPE_CALIB_CHG_TXP)
		return &db->txp[group];

	/* Any other type. */
	return NULL;
}

/*
 * Drops a kept section from the pool, moving the bytes behind it down and
 * the sections that start there with them.
 */
static void
iwifi_phydb_remove(
	struct intel_wifi_phydb *db,
	struct intel_wifi_phydb_entry *entry)
{
	uint32_t offset;
	uint32_t size;
	unsigned index;

	/* Closes the gap the section leaves. */
	offset = entry->offset;
	size = entry->size;
	entry->present = 0U;
	entry->size = 0U;
	entry->offset = 0U;
	if (size == 0U)
		return;
	kern_memmove(db->pool + offset, db->pool + offset + size, db->used - offset - size);
	db->used -= size;

	/* Moves the sections behind the gap. */
	iwifi_phydb_shift(&db->cfg, offset, size);
	iwifi_phydb_shift(&db->nch, offset, size);
	for (index = 0U; index < INTEL_WIFI_PHYDB_GROUP_LIMIT; index++) {
		iwifi_phydb_shift(&db->papd[index], offset, size);
		iwifi_phydb_shift(&db->txp[index], offset, size);
	}
}

/* Moves a section that starts behind a removed one down by its size. */
static void
iwifi_phydb_shift(
	struct intel_wifi_phydb_entry *entry,
	uint32_t offset,
	uint32_t size)
{
	/* Only a kept section behind the gap moves. */
	if (entry->present && entry->offset > offset)
		entry->offset -= size;
}

/* Reads a little-endian 16-bit word. */
static uint16_t
iwifi_phydb_le16(
	const uint8_t *bytes)
{
	/* The low byte comes first. */
	return (uint16_t)(bytes[0] | (uint16_t)bytes[1] << 8);
}

/* Writes a little-endian 16-bit word. */
static void
iwifi_phydb_put_le16(
	uint8_t *bytes,
	uint16_t value)
{
	/* The low byte comes first. */
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}
