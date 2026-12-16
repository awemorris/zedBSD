/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A fake of the audio framework the driver registers with.
 *
 * It keeps the rules the real framework has and the driver depends on: the
 * ring is the framework's, one 32 KiB buffer of eight 4 KiB fragments;
 * prepare and start are called one after the other with no lock between
 * them; close calls stop and only then frees the ring; the position of a
 * running stream is worked out from the interrupt count and position() with
 * the real framework's floor and lead; an unregister can be made to answer
 * EBUSY a number of times; a handle that was unregistered is gone, and a
 * second unregister, or an interrupt on it, is a failure.  A ring that was
 * freed is remembered so a DMA into it can be told.
 */

#ifndef ACE_TEST_FAKE_AUDIO_H
#define ACE_TEST_FAKE_AUDIO_H

#include <stdint.h>

#include <drivers/audio/audio.h>

#define FAKE_AUDIO_FRAGMENT_BYTES	4096U
#define FAKE_AUDIO_FRAGMENT_COUNT	8U
#define FAKE_AUDIO_RING_BYTES		(FAKE_AUDIO_FRAGMENT_BYTES * \
					 FAKE_AUDIO_FRAGMENT_COUNT)

/*
 * Forgets the registered device and every stream.
 */
void
fake_audio_reset(void);

/*
 * Makes the next count unregisters answer EBUSY.
 */
void
fake_audio_busy_unregisters(
	unsigned count);

/*
 * Tells whether a device is registered, and how many times it was
 * registered since the reset.
 */
int
fake_audio_registered(void);

unsigned
fake_audio_register_count(void);

/*
 * Opens a stream the way /dev/dsp does: prepare, then start.  Returns the
 * error of the backend.
 */
int
fake_audio_open(
	int capture);

/*
 * The two halves of an open: prepare with a fresh ring, then start.  A start
 * that fails frees the ring without calling stop.
 */
int
fake_audio_prepare(
	int capture);

int
fake_audio_start(
	int capture);

int
fake_audio_reprepare(
	int capture);

/*
 * The volume of the device through the backend's operations.
 */
int
fake_audio_volume_set(
	const struct audio_volume *volume);

int
fake_audio_volume_get(
	struct audio_volume *volume);

/*
 * Closes a stream the way the framework does: stop if it runs, then free the
 * ring.
 */
void
fake_audio_close(
	int capture);

/*
 * Delivers one fragment interrupt.
 */
void
fake_audio_interrupt(
	int capture);

/*
 * The fragment the hardware must start from after a restart: the number of
 * interrupts so far modulo the fragment count.  The ring's bus address.
 */
uint32_t
fake_audio_expected_fragment(
	int capture);

uint64_t
fake_audio_ring_bus(
	int capture);

/*
 * Compares the framework's position (the floor of whole fragments from the
 * interrupt count) with the backend's position() and fails when they are not
 * in the same fragment.  Call it after a stream is running again.
 */
void
fake_audio_check_position(
	int capture);

/*
 * The accounting of the framework: the hardware position it derived, the
 * interrupts it counted, the underruns it counted.  The application
 * position moves with fake_audio_application_advance(), for playback.
 */
uint64_t
fake_audio_hardware(
	int capture);

unsigned
fake_audio_interrupts(
	int capture);

unsigned
fake_audio_underruns(
	int capture);

void
fake_audio_application_advance(
	int capture,
	uint64_t bytes);

/*
 * Tells whether a bus address is inside a ring that is still allocated.  It
 * has the shape regmodel's DMA check wants.
 */
int
fake_audio_dma_live(
	void *context,
	uint64_t bus_address);

/*
 * Reads the first entry of a buffer list whose bus address is the address of
 * a test buffer that holds the entries; for regmodel's reader.
 */
int
fake_audio_bdl_reader(
	void *context,
	uint64_t bdl_bus,
	uint64_t *entry_address);

#endif
