/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lookups of the codec and amplifier tables, of the vendor properties and
 * the check that a table is consistent.
 *
 * Everything here is pure: no function touches hardware, takes a lock or
 * keeps a pointer past its return.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "ace-fn.h"

/*
 * The highest data port number a SoundWire peripheral has, and the most data
 * ports a codec's table may declare (ports 1 to 14).
 */
#define ACE_FN_PORT_NUMBER_MAX	14U
#define ACE_FN_PORTS_MAX	14U

/*
 * The largest channel count and sample width a port record may declare.
 */
#define ACE_FN_CHANNELS_MAX	32U
#define ACE_FN_BITS_MAX		32U

/*
 * The endpoints that belong to a playback port and to a capture port.
 */
#define ACE_FN_PLAYBACK_ENDPOINTS	(ACE_FN_ENDPOINT_HEADPHONE | ACE_FN_ENDPOINT_SPEAKER)
#define ACE_FN_CAPTURE_ENDPOINTS	(ACE_FN_ENDPOINT_HEADSET_MIC | ACE_FN_ENDPOINT_INTERNAL_MIC)

static int ace_fn_key_same(const char *record_key, const char *key);
static int ace_fn_ports_check(const struct ace_codec_ops *ops);

/*
 * Finds the row of a codec table for a manufacturer and a part.
 *
 * The first row that matches wins; a table is checked for duplicates by
 * ace_fn_table_check.
 */
const struct ace_fn_codec_entry *
ace_fn_codec_find(
	const struct ace_fn_codec_entry *table,
	unsigned count,
	uint16_t mfg,
	uint16_t part)
{
	unsigned index;

	/* Walks the rows in order until one names this manufacturer and part. */
	for (index = 0;
	     index < count && table != NULL;
	     index++) {
		if (table[index].mfg != mfg)
			continue;
		if (table[index].part != part)
			continue;

		/* Succeeded: this row serves the codec. */
		return &table[index];
	}

	/* No row serves the codec. */
	return NULL;
}

/*
 * Finds the row of an amplifier table for a codec's manufacturer and an
 * amplifier type.
 *
 * The first row that matches wins.
 */
const struct ace_fn_amp_entry *
ace_fn_amp_find(
	const struct ace_fn_amp_entry *table,
	unsigned count,
	uint16_t parent_mfg,
	uint32_t type)
{
	unsigned index;

	/* Walks the rows in order until one names this parent and type. */
	for (index = 0;
	     index < count && table != NULL;
	     index++) {
		if (table[index].parent_mfg != parent_mfg)
			continue;
		if (table[index].type != type)
			continue;

		/* Succeeded: this row serves the amplifier. */
		return &table[index];
	}

	/* No row serves the amplifier. */
	return NULL;
}

/*
 * Looks up one integer property of one function in a property array.
 *
 * The first record of the function with the key is the answer; a value above
 * the caller's maximum is refused rather than clipped.
 */
int
ace_fn_prop_find(
	const struct ace_fn_prop *props,
	unsigned count,
	unsigned function_adr,
	const char *key,
	uint64_t maximum,
	uint64_t *value,
	unsigned *found)
{
	unsigned index;
	int same;

	/* Refuses arguments the lookup cannot answer. */
	if (key == NULL || value == NULL || found == NULL)
		return EINVAL;
	if (props == NULL && count != 0U)
		return EINVAL;

	/* Starts with nothing found. */
	*found = 0;

	/* Walks the records to the first one of this function with this key. */
	for (index = 0;
	     index < count;
	     index++) {
		if (props[index].function_adr != function_adr)
			continue;

		/* Compares the record's name with the wanted one. */
		same = ace_fn_key_same(props[index].key, key);
		if (same == 0)
			continue;

		/* Refuses a value the caller cannot accept. */
		if (props[index].value > maximum)
			return EINVAL;

		/* Hands back the value. */
		*value = props[index].value;
		*found = 1;

		/* Succeeded: the property exists and is in range. */
		return 0;
	}

	/* Succeeded: no record matches, which is not an error. */
	return 0;
}

/*
 * Checks that a codec table is consistent.
 *
 * The rows are compared pairwise for the manufacturer and part, then each row
 * that has operations has its port records checked.
 */
int
ace_fn_table_check(
	const struct ace_fn_codec_entry *table,
	unsigned count)
{
	unsigned index;
	unsigned other;
	int error;

	/* Refuses a table that has rows but no storage. */
	if (table == NULL && count != 0U)
		return EINVAL;

	/* Walks the rows, comparing each with the rows after it. */
	for (index = 0;
	     index < count;
	     index++) {
		for (other = index + 1U;
		     other < count;
		     other++) {
			if (table[index].mfg != table[other].mfg)
				continue;
			if (table[index].part != table[other].part)
				continue;

			/* Refuses two rows for one codec. */
			return EINVAL;
		}

		/* A row that is only a name has no port records to check. */
		if (table[index].ops == NULL)
			continue;

		/* Checks the row's port records. */
		error = ace_fn_ports_check(table[index].ops);
		if (error != 0)
			return error;
	}

	/* Succeeded: the table is consistent. */
	return 0;
}

/*
 * Tells whether a record's key is the wanted name.
 *
 * The record's key is a fixed array that must hold a NUL; a record whose key
 * has none is never the wanted name.  Returns 1 when the names are equal and
 * 0 when they are not.  No byte of the wanted name beyond its first difference
 * or its NUL is read.
 */
static int
ace_fn_key_same(
	const char *record_key,
	const char *key)
{
	unsigned index;

	/* Compares the two names byte by byte within the record's array. */
	for (index = 0;
	     index < ACE_FN_PROP_KEY_MAX;
	     index++) {
		if (record_key[index] != key[index])
			return 0;
		if (record_key[index] == '\0')
			return 1;
	}

	/* The record's key has no terminator: it is never the wanted name. */
	return 0;
}

/*
 * Checks the port records of one codec's operations.
 *
 * The numbers must be distinct and in range, the sizes sane, each port's
 * endpoints non-empty, known and of the port's direction, and no endpoint may
 * be offered by two ports.
 */
static int
ace_fn_ports_check(
	const struct ace_codec_ops *ops)
{
	unsigned index;
	unsigned other;
	unsigned allowed;
	unsigned seen;
	const struct ace_fn_port *port;

	/* Refuses more ports than a peripheral has. */
	if (ops->port_count > ACE_FN_PORTS_MAX)
		return EINVAL;

	/* Refuses ports that have no storage. */
	if (ops->port_count != 0U && ops->ports == NULL)
		return EINVAL;

	/* Checks each port record and gathers the endpoints already offered. */
	seen = 0;
	for (index = 0;
	     index < ops->port_count;
	     index++) {
		port = &ops->ports[index];

		/* Refuses a port number outside 1 to 14. */
		if (port->number < 1U || port->number > ACE_FN_PORT_NUMBER_MAX)
			return EINVAL;

		/* Refuses a channel count or width outside the supported range. */
		if (port->channels < 1U || port->channels > ACE_FN_CHANNELS_MAX)
			return EINVAL;
		if (port->bits < 1U || port->bits > ACE_FN_BITS_MAX)
			return EINVAL;

		/* Refuses a port with no endpoint. */
		if (port->endpoints == 0U)
			return EINVAL;

		/* Selects the endpoints the port's direction allows. */
		allowed = ACE_FN_PLAYBACK_ENDPOINTS;
		if (port->capture != 0U)
			allowed = ACE_FN_CAPTURE_ENDPOINTS;

		/* Refuses an endpoint of the other direction or an unknown one. */
		if ((port->endpoints & ~allowed) != 0U)
			return EINVAL;

		/* Refuses an endpoint that an earlier port already offers. */
		if ((port->endpoints & seen) != 0U)
			return EINVAL;
		seen |= port->endpoints;

		/* Refuses a port number an earlier port already uses. */
		for (other = 0;
		     other < index;
		     other++) {
			if (ops->ports[other].number == port->number)
				return EINVAL;
		}
	}

	/* Succeeded: the port records are usable. */
	return 0;
}
