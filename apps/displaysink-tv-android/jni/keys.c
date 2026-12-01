/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The key hook: tells a remote control's Back and its confirming keys from the
 * other keys before libkeiland maps them.
 *
 * libkeiland maps Back and Escape to the same key, and a remote control's
 * centre key to nothing the program sees.  The app needs them apart (Back
 * refuses, leaves or counts toward a disconnect; Escape is the PC's; the centre
 * key allows a PC and then is the PC's Enter), so the hook looks at the
 * Android key code and answers with a private key code for these, or lets
 * the key go to libkeiland, or leaves it to the system (so that Back on the
 * waiting screen leaves the app).
 *
 * The hook only decides what the key is, by the state it reads; the machine
 * acts on the key later, in the order of the events (displaysink.c).  A key's
 * press and its release must be the same kind of key, even if the state
 * changes between them, so the answer given at the press is remembered for
 * each of the four keys until its release.
 */

#include "apps/displaysink-tv-android/jni/displaysink.h"

#include <android/input.h>
#include <android/keycodes.h>

/* The keys of the two kinds: Back and a gamepad's B, the centre key and a gamepad's A. */
#define KEYS_REMEMBERED		4U

/* The state the hook reads, set once: the hook has no argument to carry it. */
static const struct ds *keys_state;

/* The Android key codes whose answers are remembered, in the order Back, B, centre, A. */
static const int32_t keys_codes[KEYS_REMEMBERED] = {
	AKEYCODE_BACK,
	AKEYCODE_BUTTON_B,
	AKEYCODE_DPAD_CENTER,
	AKEYCODE_BUTTON_A
};

/* The answer given when each of those keys was pressed, and whether one is remembered (between its press and its release). */
static uint32_t keys_answers[KEYS_REMEMBERED];
static int keys_remembered[KEYS_REMEMBERED];

static uint32_t keys_hook(int32_t keycode, int32_t scancode, int32_t action, int32_t repeat);
static int keys_slot(int32_t keycode);
static uint32_t keys_decide(int slot);

/*
 * Installs the hook, which reads the state it is given (and nothing else of it).
 */
void
keys_install(
	const struct ds *ds)
{
	/* The state the hook reads. */
	keys_state = ds;

	/* libkeiland calls the hook for every key from now on. */
	keiland_android_set_key_hook(keys_hook);
}

/*
 * Answers for one key event: what the key is (a private key code), that
 * libkeiland maps it as it does without a hook, or that it is the system's.
 */
static uint32_t
keys_hook(
	int32_t keycode,
	int32_t scancode,
	int32_t action,
	int32_t repeat)
{
	uint32_t answer;
	int slot;

	(void)scancode;

	/* Every key but the four is libkeiland's. */
	slot = keys_slot(keycode);
	if (slot < 0)
		return KEILAND_ANDROID_KEY_PASS;

	/* A press decides, from the state now, and the answer is remembered. */
	if (action == AKEY_EVENT_ACTION_DOWN && repeat == 0) {
		answer = keys_decide(slot);
		keys_answers[slot] = answer;
		keys_remembered[slot] = 1;
		return answer;
	}

	/* A release answers as the press did, and forgets it; a release with no press before it is the system's. */
	if (action == AKEY_EVENT_ACTION_UP) {
		if (!keys_remembered[slot])
			return KEILAND_ANDROID_KEY_SYSTEM;
		keys_remembered[slot] = 0;
		return keys_answers[slot];
	}

	/* A held key's repeats answer as its press did; one whose press was not seen is the system's. */
	if (keys_remembered[slot])
		return keys_answers[slot];

	/* A repeat with no press before it. */
	return KEILAND_ANDROID_KEY_SYSTEM;
}

/* Reports which of the four remembered keys a key code is, -1 for any other. */
static int
keys_slot(
	int32_t keycode)
{
	unsigned index;

	/* Looks the key code up. */
	for (index = 0U;
	     index < KEYS_REMEMBERED;
	     index++) {
		if (keys_codes[index] == keycode)
			return (int)index;
	}

	/* Not one of the four. */
	return -1;
}

/* Decides what a key of the four is for the state now (Back and B are slots 0 and 1, the centre key and A are 2 and 3). */
static uint32_t
keys_decide(
	int slot)
{
	enum ds_state state;
	int back;

	/* The state the machine is in. */
	state = keys_state->state;
	back = (slot < 2);

	/* Back leaves the app from the waiting screens (the system's); elsewhere it is the app's. */
	if (back) {
		if (state == DS_HIDDEN || state == DS_STARTING || state == DS_WAIT)
			return KEILAND_ANDROID_KEY_SYSTEM;
		return DS_KEY_BACK;
	}

	/* The confirming key allows a PC and in a session is the PC's Enter; elsewhere it is the system's. */
	if (state == DS_CONFIRM || state == DS_SESSION)
		return DS_KEY_SELECT;

	/* Nothing for it to do. */
	return KEILAND_ANDROID_KEY_SYSTEM;
}
