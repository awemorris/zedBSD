/* -*- tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Sound for Keiland
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 2026 Awe Morris
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

/*
 * The sound of the Keiland platform: not made yet.  No sound is played, and
 * every stream reports that it has finished.
 */

#include <strato/strato.h>

/*
 * Plays a wave on a stream (no sound is played yet).
 */
bool
hal_play_sound(
	int stream,
	struct hal_wave *w)
{
	UNUSED_PARAMETER(stream);
	UNUSED_PARAMETER(w);

	/* Nothing is playing. */
	return false;
}

/*
 * Stops a stream.
 */
bool
hal_stop_sound(
	int stream)
{
	UNUSED_PARAMETER(stream);

	/* Succeeded: nothing was playing. */
	return true;
}

/*
 * Sets a stream's volume (not kept yet).
 */
bool
hal_set_sound_volume(
	int stream,
	float vol)
{
	UNUSED_PARAMETER(stream);
	UNUSED_PARAMETER(vol);

	/* Nothing is kept. */
	return false;
}

/*
 * Returns whether a stream has finished.
 */
bool
hal_is_sound_finished(
	int stream)
{
	UNUSED_PARAMETER(stream);

	/* Nothing is ever playing. */
	return true;
}
