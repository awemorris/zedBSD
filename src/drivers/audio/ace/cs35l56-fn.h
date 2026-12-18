/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS35L56 amplifier as the controller's amplifier driver sees it, and the
 * binding of an amplifier to a control bus that is not the CS42L43's own.
 *
 * The module is private to the driver.
 */

#ifndef ACE_CS35L56_FN_H
#define ACE_CS35L56_FN_H

#include <stdint.h>

#include "ace-fn.h"
#include "cs35l56.h"

/*
 * The data of one amplifier: the amplifier itself and what the codec's list
 * said of it.
 *
 * One instance stands for one amplifier.  The controller holds it, with the
 * size the operations record states.  The list's values are copied at bind,
 * so the record that held them is not kept.
 */
struct cs35l56_fn {
	/* fields: begin */
	struct cs35l56 amp;
	unsigned number;
	uint32_t type;
	uint32_t select_mask;
	/* fields: end */
};

/*
 * The operations of the CS35L56 amplifier's driver.
 *
 * Every operation takes the driver's own data, which is a struct cs35l56_fn
 * whose size the record states, and is called with amp_mutex held except
 * where the record says the caller tried the lock without waiting.  The
 * record is constant and lives for the life of the driver.
 */
extern const struct ace_amp_ops cs35l56_fn_ops;

/*
 * Binds the amplifier to a control bus and a chip select.
 *
 * Input: amp, bus and amp_mutex are not NULL; the bus's lock, trylock, unlock,
 * transfer and io hooks are not NULL; index is the amplifier's side (0 the
 * left, 1 the right); cs is the chip select that reaches it on the bus.
 * Output: the amplifier is initialised, the state is ABSENT, and the codec
 * field is NULL.  The bus record must outlive the amplifier; it is not
 * copied.
 * Precondition: called once from attach, without any lock.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: none; called without any lock.
 */
void
cs35l56_bind_ctrl(
	struct cs35l56 *amp,
	const struct ace_ctrl_bus *bus,
	unsigned index,
	unsigned cs,
	struct mutex *amp_mutex);

#endif
