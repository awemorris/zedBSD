/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keys of the keypad and the typed characters, turned into what the
 * calculator does.
 */

#ifndef CALCULATOR_INPUT_H
#define CALCULATOR_INPUT_H

#include "engine.h"
#include "layout.h"

/* What an input did. */
enum calc_did {
	CALC_DID_NOTHING,	/* Not an input of the calculator, or refused. */
	CALC_DID_CHANGE,
	CALC_DID_ANSWER		/* "=" made a calculation, which belongs in the history. */
};

/* Enters a key of the keypad; inverse turns sin into its inverse and the like. */
enum calc_did calc_input_key(struct calc_engine *engine, enum calc_key key, int inverse);

/* Enters a typed character (UTF-8, as the window's key gives it); letters are taken only for Scientific. */
enum calc_did calc_input_text(struct calc_engine *engine, const char *text, int scientific);

#endif
