/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The recorder's file: ~/Videos/recording-YYYYMMDD-HHMMSS.mp4 of the
 * pictures and, when recorded, one track of sound, written by libmedia's MP4
 * writer and made durable every ten seconds by a thread of its
 * own, so that no picture waits for the disk.
 */

#ifndef RECORDER_OUTPUT_H
#define RECORDER_OUTPUT_H

#include "userland/desktop/mediafile/mp4-write.h"

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* The most bytes of a file's path, and the names tried for one time. */
#define RECORD_PATH_MAX		1024U
#define RECORD_NAMES_MAX	999U

/*
 * The file of one recording.  It lives from record_output_open to
 * record_output_finish.  lock guards ending and sync_error, which the sync
 * thread shares; everything else is the caller's thread's.  head_size is the
 * file without pictures.  The encoder's times are taken as they are and
 * base_us, the first picture's, is taken from each; written_us is where the
 * fragments on disk end, last_us the last picture's time.  error is the first
 * failed write, after which the writer takes nothing more.
 */
struct record_output {
	int descriptor;
	char directory[RECORD_PATH_MAX];
	char path[RECORD_PATH_MAX];
	struct media_writer *writer;
	pthread_t thread;
	pthread_mutex_t lock;
	pthread_cond_t wake;
	int ending;
	int sync_error;
	uint64_t head_size;
	int timed;
	int64_t base_us;
	int64_t last_us;
	int64_t written_us;
	uint32_t pictures;
	int error;
};

/*
 * What became of a recording: 0 or why it ended, the RECORD_DONE_* bits of its
 * file's name, its length, and the file kept (path empty: none, or one moved
 * or removed while it was written).
 */
struct record_result {
	int error;
	uint32_t flags;
	int64_t duration_us;
	uint64_t bytes;
	char path[RECORD_PATH_MAX];
};

/* The progress of a recording. */
struct record_progress {
	uint64_t bytes;
	int64_t duration_us;
	uint32_t pictures;
	uint64_t disk_free;
};

/*
 * Makes the file of a recording started at now under home, and its writer
 * with config's pictures.  Returns 0 or an errno value (no file is left),
 * ENOSPC when the disk has less than RECORD_DISK_STOP_BYTES free.
 */
int record_output_open(struct record_output *output, const char *home, time_t now, const struct media_writer_config *config);

/* Writes one encoded picture at the encoder's time_us.  Returns 0 or the errno value of the failed write. */
int record_output_picture(struct record_output *output, const void *data, size_t size, int64_t time_us, int key);

/* Writes one AAC access unit of the sound.  Returns 0 or the errno value of the failed write. */
int record_output_sound(struct record_output *output, const void *data, size_t size);

/* The time on the file's clock the last picture lasts to when the recording ends at the encoder's end_us (negative: none given). */
int64_t record_output_end(const struct record_output *output, int64_t end_us);

/* The errno value of a write or a sync that failed, 0 while all went well. */
int record_output_error(struct record_output *output);

/* Reads how far the recording got. */
void record_output_progress(struct record_output *output, struct record_progress *progress);

/*
 * Ends the recording and closes the file.  end_us is the encoder's time the
 * last picture lasts to (negative: a thirtieth of a second), reason why it
 * ends (0: as asked).  A file with no picture is removed; one that could not
 * be written is cut to its last whole fragment.
 */
void record_output_finish(struct record_output *output, int64_t end_us, int reason, struct record_result *result);

#endif
