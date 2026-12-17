/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The seam between the Intel ACE controller's driver and the drivers of the
 * SoundWire codecs and amplifiers it finds on its links.
 *
 * The controller code knows only the types of this header: a codec driver
 * and an amplifier driver each offer one operations record, and a table
 * names which record serves which manufacturer and part.  The controller
 * runs the order, the locking and the recovery; the drivers run the
 * registers.  The module is private to the driver.
 */

#ifndef ACE_FN_H
#define ACE_FN_H

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/lock.h>
#include <uapi/audio.h>

#include "ace-fw.h"
#include "ace-io.h"
#include "sdw-bus.h"

/*
 * Where playback goes: nothing, the headphone, the speaker or both.
 */
enum ace_out {
	ACE_OUT_NONE,
	ACE_OUT_HEADPHONE,
	ACE_OUT_SPEAKER,
	ACE_OUT_BOTH
};

/*
 * Where capture comes from: nothing, the machine's own microphone or the
 * microphone of a headset.
 */
enum ace_in {
	ACE_IN_NONE,
	ACE_IN_INTERNAL_MIC,
	ACE_IN_HEADSET_MIC
};

/*
 * What a codec reports about its jack.
 */
enum ace_jack {
	ACE_JACK_UNKNOWN,
	ACE_JACK_NONE,
	ACE_JACK_HEADPHONE,
	ACE_JACK_HEADSET
};

/*
 * The endpoints a data port of a codec can carry.
 *
 * The speaker is offered only when an amplifier is bound under the codec.
 */
#define ACE_FN_ENDPOINT_HEADPHONE	0x01U
#define ACE_FN_ENDPOINT_SPEAKER		0x02U
#define ACE_FN_ENDPOINT_HEADSET_MIC	0x04U
#define ACE_FN_ENDPOINT_INTERNAL_MIC	0x08U

/*
 * The most characters of a vendor property's name, including the NUL.
 */
#define ACE_FN_PROP_KEY_MAX	64U

/*
 * The most amplifiers one codec can have under it.
 */
#define ACE_FN_CHILDREN_MAX	4U

/*
 * One data port of a codec as the codec's driver declares it.
 *
 * The record lives in the driver's constant table; the controller reads it
 * and never keeps a copy.
 */
struct ace_fn_port {
	/* fields: begin */
	/* The data port number on the peripheral. */
	unsigned number;
	/* Nonzero for a capture port, 0 for a playback port. */
	unsigned capture;
	/* The channel count the port carries. */
	unsigned channels;
	/* The sample width in bits. */
	unsigned bits;
	/* The ACE_FN_ENDPOINT_* bits the port can carry. */
	unsigned endpoints;
	/* fields: end */
};

/*
 * One integer property of a vendor's ACPI object, kept with the function it
 * came from.
 *
 * The properties of one link live in one pool owned by the controller;
 * a record is a copy, so it lives as long as the pool.
 */
struct ace_fn_prop {
	/* fields: begin */
	/* The _ADR of the function the property belongs to. */
	unsigned function_adr;
	/* The property's name, NUL terminated. */
	char key[ACE_FN_PROP_KEY_MAX];
	/* The property's integer value. */
	uint64_t value;
	/* fields: end */
};

/*
 * One amplifier the firmware lists under a codec.
 *
 * The record is built by the codec's driver into an array on the caller's
 * stack and is lent for the call that fills it.
 */
struct ace_fn_child {
	/* fields: begin */
	/* The number the vendor's list gives it: its slot, side and log index. */
	unsigned number;
	/* The amplifier's type as the firmware states it. */
	uint32_t type;
	/* The chip select that reaches it through its parent. */
	unsigned select;
	/* The mask of the chip selects the firmware lists. */
	uint32_t select_mask;
	/* Nonzero when cal_index names a calibration entry. */
	unsigned cal_valid;
	/* The index of the amplifier's calibration entry. */
	unsigned cal_index;
	/* fields: end */
};

/*
 * What a driver may look at while it is created or asked for its children.
 *
 * The record and the property array it points into are lent for one call and
 * never kept.
 */
struct ace_fn_env {
	/* fields: begin */
	/* The SoundWire link the peripheral sits on. */
	unsigned link;
	/* The peripheral's address as the firmware gives it. */
	uint64_t adr;
	/* The vendor properties of the link, or NULL when there are none. */
	const struct ace_fn_prop *props;
	/* The number of records in props. */
	unsigned prop_count;
	/* The platform's subsystem vendor. */
	uint16_t ssid_vendor;
	/* The platform's subsystem device. */
	uint16_t ssid_device;
	/* fields: end */
};

/*
 * The way a codec's driver lets its child amplifiers reach their registers.
 *
 * The hooks take the codec's lock and reach the child through the codec's
 * own master.  The record lives as long as the codec's driver data.
 */
struct ace_ctrl_bus {
	/* fields: begin */
	void (*lock)(void *context);
	int (*trylock)(void *context);
	void (*unlock)(void *context);
	int (*transfer)(void *context, unsigned select, const uint8_t *tx, size_t tx_len,
	    uint8_t *rx, size_t rx_len);
	/* The clock and sleep port a child waits with; read when used, never kept. */
	const struct drv_ace_io *(*io)(void *context);
	void *context;
	/* fields: end */
};

/*
 * What a codec's driver offers the controller.
 *
 * Each operation takes the driver's own data, whose size is size; the
 * controller allocates it and passes it back.  The record is constant and
 * lives for the life of the driver.
 */
struct ace_codec_ops {
	/* fields: begin */
	const char *name;
	size_t size;
	const struct ace_fn_port *ports;
	unsigned port_count;
	unsigned has_jack;
	unsigned internal_route;
	uint8_t int1_extra;
	const char *patch_path;
	size_t patch_max;
	int (*create)(void *priv, const struct ace_fn_env *env);
	int (*children)(void *priv, struct ace_fn_child *out, unsigned max, unsigned *count);
	const struct ace_ctrl_bus *(*child_bus)(void *priv);
	void (*bind)(void *priv, struct sdw_bus *bus, unsigned dev_num);
	int (*probe)(void *priv);
	int (*children_init)(void *priv, unsigned count);
	int (*boot)(void *priv, const struct ace_fw_image *patch, const struct ace_cancel *cancel);
	int (*reset_seen)(void *priv, uint32_t *relid);
	int (*clock_get)(void *priv, const struct ace_cancel *cancel);
	void (*clock_put)(void *priv);
	int (*route_set)(void *priv, enum ace_out out, enum ace_in in, const struct ace_cancel *cancel);
	int (*mute)(void *priv, int mute);
	int (*volume_set)(void *priv, const struct audio_volume *volume);
	int (*speaker_level)(unsigned percent, int *quarter_db);
	int (*alert)(void *priv, unsigned *plug_changed);
	int (*jack_read)(void *priv, enum ace_jack *jack);
	void (*power_off)(void *priv);
	/* fields: end */
};

/*
 * What an amplifier's driver offers the controller.
 *
 * Each operation takes the driver's own data, whose size is size.  The
 * record is constant and lives for the life of the driver.
 */
struct ace_amp_ops {
	/* fields: begin */
	const char *name;
	size_t size;
	void (*bind)(void *priv, const struct ace_ctrl_bus *bus, const struct ace_fn_child *child,
	    struct mutex *amp_mutex);
	int (*probe)(void *priv);
	int (*start)(void *priv, const struct ace_fn_env *env, const struct ace_fn_prop *parent_props,
	    unsigned parent_prop_count, const struct ace_cancel *cancel, unsigned *ready);
	int (*verify)(void *priv);
	int (*play)(void *priv, int quarter_db);
	void (*give_up)(void *priv);
	int (*pause)(void *priv, int quick);
	int (*volume_set)(void *priv, int quarter_db);
	int (*check)(void *priv, uint32_t *events);
	int (*suspend)(void *priv);
	int (*shutdown)(void *priv);
	/* fields: end */
};

/*
 * One row of the table of codecs: the manufacturer and part a codec's driver
 * serves.
 *
 * A row whose operations are NULL names a codec the controller knows but
 * cannot yet drive.
 */
struct ace_fn_codec_entry {
	/* fields: begin */
	uint16_t mfg;
	uint16_t part;
	const struct ace_codec_ops *ops;
	/* fields: end */
};

/*
 * One row of the table of amplifiers: the manufacturer of the codec an
 * amplifier sits under and the amplifier's type, with the driver that serves
 * them.
 */
struct ace_fn_amp_entry {
	/* fields: begin */
	uint16_t parent_mfg;
	uint32_t type;
	const struct ace_amp_ops *ops;
	/* fields: end */
};

/*
 * The table of the codecs the driver serves and the count of its rows.
 *
 * It is constant and lives for the life of the driver.
 */
extern const struct ace_fn_codec_entry ace_fn_codecs[];
extern const unsigned ace_fn_codec_count;

/*
 * The table of the amplifiers the driver serves and the count of its rows.
 *
 * It is constant and lives for the life of the driver.
 */
extern const struct ace_fn_amp_entry ace_fn_amps[];
extern const unsigned ace_fn_amp_count;

/*
 * Finds the row of a codec table for a manufacturer and a part.
 *
 * Input: table has count rows (it may be NULL when count is 0); mfg and part
 * are the values of the peripheral's address.
 * Output: returns the first row that matches both, or NULL when none does.
 * The row stays valid as long as the table.
 * Precondition: none.
 * Errors: none; NULL means no row.
 * Spec: none.
 * Untrusted input: mfg and part come from firmware tables; any value is
 * allowed.
 * Locks: none; the function is pure.
 */
const struct ace_fn_codec_entry *
ace_fn_codec_find(
	const struct ace_fn_codec_entry *table,
	unsigned count,
	uint16_t mfg,
	uint16_t part);

/*
 * Finds the row of an amplifier table for a codec's manufacturer and an
 * amplifier type.
 *
 * Input: table has count rows (it may be NULL when count is 0); parent_mfg is
 * the manufacturer of the codec the amplifier sits under; type is the
 * amplifier's type as the firmware states it.
 * Output: returns the first row that matches both, or NULL when none does.
 * Precondition: none.
 * Errors: none; NULL means no row.
 * Spec: none.
 * Untrusted input: type comes from firmware tables; any value is allowed.
 * Locks: none; the function is pure.
 */
const struct ace_fn_amp_entry *
ace_fn_amp_find(
	const struct ace_fn_amp_entry *table,
	unsigned count,
	uint16_t parent_mfg,
	uint32_t type);

/*
 * Looks up one integer property of one function in a property array.
 *
 * Input: props has count records (it may be NULL when count is 0);
 * function_adr and key name the property; maximum is the largest value the
 * caller accepts; value and found are not NULL.
 * Output: on success *found is 1 and *value is the first matching record's
 * value, or *found is 0 and *value is untouched when no record matches.
 * Precondition: none.
 * Errors: EINVAL for a NULL key, value or found, or a table with a NULL props
 * and a nonzero count, or a matching record whose value is above maximum
 * (*found is 0 and *value is untouched then).
 * Spec: none.
 * Untrusted input: the records carry firmware values; the key is compared up
 * to its terminating NUL within ACE_FN_PROP_KEY_MAX bytes, never beyond.
 * Locks: none; the function is pure.
 */
int
ace_fn_prop_find(
	const struct ace_fn_prop *props,
	unsigned count,
	unsigned function_adr,
	const char *key,
	uint64_t maximum,
	uint64_t *value,
	unsigned *found);

/*
 * Checks that a codec table is consistent.
 *
 * Input: table has count rows (it may be NULL when count is 0).
 * Output: returns 0 when no two rows share a manufacturer and part and, for
 * every row that has operations, the port records are usable: at most 14
 * ports with distinct numbers from 1 to 14, a channel count from 1 to 32, a
 * width from 1 to 32 bits, each port's endpoints non-empty, known and in the
 * port's direction, and no endpoint offered by two ports of one codec.  A row
 * with NULL operations is not inspected further.
 * Precondition: none.
 * Errors: EINVAL for the first fault found.
 * Spec: none.
 * Untrusted input: none; the tables are compiled in.
 * Locks: none; the function is pure.
 */
int
ace_fn_table_check(
	const struct ace_fn_codec_entry *table,
	unsigned count);

#endif
