/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Full-screen screenshot capture triggered by Shift+Super+S: requests a
 * composed frame, copies the swapchain image via Vulkan transfer readback
 * into a host-visible buffer, and writes an 8-bit RGB PNG on a thread of
 * its own.
 *
 * Each display with a picture of its own is kept in a file of its own, with a
 * notification of its own.  The desktop's own display (the output the system
 * bar is on) is kept as ~/Pictures/screenshot-DATE-TIME.png (in /tmp without a
 * HOME) and, for tools that want the latest one, as
 * /tmp/keiland-screenshot.png, which the next screenshot replaces.  A display
 * that extends the desktop is kept beside it with its name added
 * (screenshot-DATE-TIME-HDMI-A-1.png), and gets no copy in /tmp.  A display
 * that mirrors the desktop shows the same picture, so a mirror gives the one
 * file.  A kept file never replaces another: when its name is taken, as by a
 * screenshot of the same second, it gets a number
 * (screenshot-DATE-TIME-2.png).
 *
 * A display that cannot be read, goes away, changes its mode or is not drawn
 * in time is told of by its name, and the other displays keep their files.  A
 * desktop the compositor turns for its panel is copied turned, and kept
 * upright, as it is seen on the turned display.  The lock screen and the login
 * screen take the key themselves, so neither can be captured.
 *
 * The files are readable by their owner alone, since a picture of the
 * screen shows whatever was on it: mail, messages, documents.  /tmp is
 * everybody's, so the copy there is written under a name nobody can foresee
 * and renamed into place, which follows no link another user left.
 *
 * A notification says how it went: the file it was saved as, or that it
 * was not saved and why.  Only the first file counts as saved; when only
 * the copy in /tmp could be written, the notification says it was not
 * saved and where the copy is.  It is posted after the picture was copied
 * from the frame, so a screenshot never shows its own notification, and it
 * follows the rules of every notification (notify-popup.c): it goes to the
 * log unseen while the screen is locked and under a fullscreen window.
 *
 * The thread is a lane (lane.h) that starts with the first screenshot and
 * writes the pictures one at a time; it touches only its job, and the main
 * thread takes the job back and posts the notification.
 */

#include "kwl.h"
#include "compose.h"
#include "displays.h"
#include "lane.h"
#include "notify.h"

#include "userland/desktop/paths.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SCREENSHOT_IDLE		0
#define SCREENSHOT_REQUESTED	1
#define SCREENSHOT_RECORDED	2

/* How long a display beside the output is waited for after the output's picture came (ms). */
#define SCREENSHOT_WAIT_MS	2000U

#define SCREENSHOT_STORED_MAX	65535U
#define SCREENSHOT_LATEST_DIRECTORY	"/tmp"
#define SCREENSHOT_LATEST_PATH	"/tmp/keiland-screenshot.png"
#define SCREENSHOT_LATEST_TEMPLATE	"/tmp/keiland-screenshot.XXXXXX"

/*
 * The names tried for one kept file: the plain one, then -2 up to this.  It
 * leaves room for a computer without a clock of its own, whose every start is
 * at the same second.
 */
#define SCREENSHOT_NAMES_MAX	999U

/* What a click on the notification of a saved picture starts, with the picture's path, and the most bytes of that command (a system action's). */
#define SCREENSHOT_VIEWER	KEILAND_BINDIR "/imageview"
#define SCREENSHOT_COMMAND	256U

/* What the capture holds for one display: how far its picture is, the buffer the frame copies it into, and that picture's shape. */
struct screenshot_state {
	int stage;
	VkBuffer buffer;
	VkDeviceMemory memory;
	VkDeviceSize size;
	uint32_t width;
	uint32_t height;
	/* The angle the image copied is turned by (KWL_ROTATE_*), set with the copy. */
	unsigned rotation;
	/* The head's name as its file and notification give it; empty for the output. */
	char name[KWL_COMPOSE_NAME];
};

/*
 * One picture on its way to its files: the lane's job, the pixels copied
 * from the frame (freed once encoded) and the angle they are turned by
 * (KWL_ROTATE_*, 0 once the thread set them upright), the directory it is kept in, the
 * file's name before its number and its .png, the whole path (the first name
 * until the thread has made the file, then the name it got), and what the
 * thread's work came to: the errno value of keeping it (0: saved) and that of
 * the latest copy in /tmp.  The main thread makes it and frees it; the thread
 * has it in between.
 */
struct screenshot_job {
	struct kwl_lane_job lane;
	uint8_t *pixels;
	uint32_t width;
	uint32_t height;
	unsigned rotation;
	int bgr;
	char directory[384];
	char stem[128];
	char name[KWL_COMPOSE_NAME];
	char path[512];
	int error;
	int latest_error;
};

/*
 * One state for the output (0) and one for each head (its number plus one).
 * Only the main thread touches them.  All zero is idle, with no buffer.
 */
static struct screenshot_state screenshots[KWL_COMPOSE_DISPLAYS];

/*
 * When the output's picture of the last screenshot came: the date the files of
 * all its displays are named by, and the clock the heads' wait is counted from.
 * Set when that picture is taken, and left as it is until the next one.
 */
static time_t screenshot_time;
static uint64_t screenshot_output_ms;

/*
 * The thread that encodes and writes the pictures, apart from the file I/O
 * thread because one picture may take seconds and would hold back the
 * settings and the programs started there.  Not started (all zero) until
 * the first screenshot; only the main thread starts, feeds and stops it.
 */
static struct kwl_lane screenshot_lane;

static int screenshot_upright(struct screenshot_job *job);
static int screenshot_name(struct screenshot_job *job, unsigned number);
static int screenshot_create_kept(struct screenshot_job *job, int *out_descriptor);
static int screenshot_write_latest(const struct screenshot_job *job, const uint8_t *stream, size_t stream_size);
static void screenshot_run(struct kwl_lane_job *lane);
static void screenshot_done(void *context, struct kwl_lane_job *lane);
static void screenshot_drop(struct kwl_lane_job *lane);
static void screenshot_submit(struct kwl_server *server, struct screenshot_job *job);
static void screenshot_log(const struct screenshot_job *job);
static void screenshot_tell_saved(struct kwl_server *server, const struct screenshot_job *job);
static void screenshot_tell_failed(struct kwl_server *server, const char *display, const char *reason);
static void screenshot_reason(const struct screenshot_job *job, char *out, size_t out_size);
static void screenshot_home_path(const char *path, char *out, size_t out_size);
static int screenshot_vulkan_error(VkResult result);
static void screenshot_buffer_free(struct kwl_compose *compose, struct screenshot_state *state);
static int screenshot_buffer(struct kwl_compose *compose, struct screenshot_state *state, uint32_t width, uint32_t height);
static void screenshot_copy(struct kwl_list *command, struct screenshot_state *state, VkImage image);
static void screenshot_finish_copy(struct kwl_server *server, struct screenshot_state *state);
static void screenshot_build_path(struct screenshot_job *job);
static void screenshot_head_name(const struct kwl_head *head, unsigned index, char *out, size_t out_size);
static int screenshot_head_ready(const struct kwl_compose *compose, unsigned index);
static void screenshot_expire(struct kwl_server *server);
static void screenshot_ask_head(struct kwl_server *server, unsigned index);

/* What the thread does with a picture, and what the main thread does after. */
static const struct kwl_lane_ops screenshot_ops = {
	screenshot_run,
	screenshot_done,
	screenshot_drop
};

static void
screenshot_put32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)(value >> 24U);
	bytes[1] = (uint8_t)(value >> 16U);
	bytes[2] = (uint8_t)(value >> 8U);
	bytes[3] = (uint8_t)value;
}

static uint32_t
screenshot_crc(
	uint32_t crc,
	const uint8_t *data,
	size_t size)
{
	size_t index;
	unsigned bit;

	for (index = 0U; index < size; index++) {
		crc ^= data[index];
		for (bit = 0U; bit < 8U; bit++)
			crc = (crc >> 1U) ^ (0xedb88320U & (0U - (crc & 1U)));
	}
	return crc;
}

static int
screenshot_chunk(
	FILE *file,
	const char *type,
	const uint8_t *data,
	size_t size)
{
	uint8_t word[4];
	uint32_t crc;

	screenshot_put32(word, (uint32_t)size);
	if (fwrite(word, 1U, 4U, file) != 4U)
		return EIO;
	if (fwrite(type, 1U, 4U, file) != 4U)
		return EIO;
	if (size != 0U && fwrite(data, 1U, size, file) != size)
		return EIO;
	crc = screenshot_crc(0xffffffffU, (const uint8_t *)type, 4U);
	if (size != 0U)
		crc = screenshot_crc(crc, data, size);
	screenshot_put32(word, crc ^ 0xffffffffU);
	if (fwrite(word, 1U, 4U, file) != 4U)
		return EIO;
	return 0;
}

static int
screenshot_encode_png(
	const uint8_t *pixels,
	uint32_t width,
	uint32_t height,
	int bgr,
	uint8_t **out_stream,
	size_t *out_size)
{
	uint8_t *raw;
	uint8_t *stream;
	size_t raw_size;
	size_t blocks;
	size_t stream_size;
	size_t offset;
	size_t at;
	size_t part;
	size_t row;
	size_t column;
	uint32_t a;
	uint32_t b;

	raw_size = (size_t)height * (1U + (size_t)width * 3U);
	raw = malloc(raw_size);
	if (raw == NULL)
		return ENOMEM;
	at = 0U;
	for (row = 0U; row < height; row++) {
		raw[at++] = 0U;
		for (column = 0U; column < width; column++) {
			offset = (row * width + column) * 4U;
			raw[at++] = pixels[offset + (bgr ? 2U : 0U)];
			raw[at++] = pixels[offset + 1U];
			raw[at++] = pixels[offset + (bgr ? 0U : 2U)];
		}
	}

	blocks = (raw_size + SCREENSHOT_STORED_MAX - 1U) / SCREENSHOT_STORED_MAX;
	stream_size = 2U + blocks * 5U + raw_size + 4U;
	stream = malloc(stream_size);
	if (stream == NULL) {
		free(raw);
		return ENOMEM;
	}
	stream[0] = 0x78U;
	stream[1] = 0x01U;
	at = 2U;
	for (offset = 0U; offset < raw_size; offset += part) {
		part = raw_size - offset;
		if (part > SCREENSHOT_STORED_MAX)
			part = SCREENSHOT_STORED_MAX;
		stream[at++] = (uint8_t)(offset + part == raw_size ? 1U : 0U);
		stream[at++] = (uint8_t)part;
		stream[at++] = (uint8_t)(part >> 8U);
		stream[at++] = (uint8_t)~part;
		stream[at++] = (uint8_t)(~part >> 8U);
		memcpy(stream + at, raw + offset, part);
		at += part;
	}
	a = 1U;
	b = 0U;
	for (offset = 0U; offset < raw_size; offset++) {
		a = (a + raw[offset]) % 65521U;
		b = (b + a) % 65521U;
	}
	screenshot_put32(stream + at, (b << 16U) | a);
	at += 4U;
	free(raw);

	*out_stream = stream;
	*out_size = at;
	return 0;
}

/*
 * Writes a picture to a file this thread has just made, and closes it.  The
 * path is the file's own, which is removed when the picture does not fit.
 */
static int
screenshot_write_file(
	int descriptor,
	const char *path,
	uint32_t width,
	uint32_t height,
	const uint8_t *stream,
	size_t stream_size)
{
	static const uint8_t signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
	uint8_t header[13];
	FILE *file;
	int error;

	/* The new file as a stream; without one it is not left behind empty. */
	file = fdopen(descriptor, "wb");
	if (file == NULL) {
		error = errno;
		(void)close(descriptor);
		(void)unlink(path);
		return error;
	}

	/* A short write leaves its reason (a full disk) in errno; EIO stands for one that left none. */
	errno = 0;
	screenshot_put32(header, width);
	screenshot_put32(header + 4U, height);
	header[8] = 8U;
	header[9] = 2U;
	header[10] = 0U;
	header[11] = 0U;
	header[12] = 0U;
	error = fwrite(signature, 1U, sizeof(signature), file) == sizeof(signature) ? 0 : EIO;
	if (error == 0)
		error = screenshot_chunk(file, "IHDR", header, sizeof(header));
	if (error == 0)
		error = screenshot_chunk(file, "IDAT", stream, stream_size);
	if (error == 0)
		error = screenshot_chunk(file, "IEND", NULL, 0U);
	if (error != 0 && errno != 0)
		error = errno;
	errno = 0;
	if (fclose(file) != 0 && error == 0) {
		error = EIO;
		if (errno != 0)
			error = errno;
	}

	/* A picture cut short is not left behind as if it were one. */
	if (error != 0)
		(void)unlink(path);
	return error;
}

/* Turns back the pixels of a picture copied from a turned image, so that it is as the desktop was drawn.  Returns 0 or ENOMEM. */
static int
screenshot_upright(
	struct screenshot_job *job)
{
	uint8_t *upright;
	uint32_t upright_width;
	uint32_t upright_height;
	uint32_t row;
	uint32_t column;
	int32_t x;
	int32_t y;

	/* Most displays are not turned. */
	if (job->rotation == KWL_ROTATE_0)
		return 0;

	/* Room for the upright picture, whose sides a quarter turn exchanges. */
	kwl_rotate_size(job->rotation, job->width, job->height, &upright_width, &upright_height);
	upright = malloc((size_t)upright_width * upright_height * 4U);
	if (upright == NULL)
		return ENOMEM;

	/* Each pixel to the place the desktop drew it at. */
	for (row = 0U; row < job->height; row++) {
		for (column = 0U; column < job->width; column++) {
			x = (int32_t)column;
			y = (int32_t)row;
			kwl_rotate_pixel_back(job->rotation, job->width, job->height, &x, &y);
			memcpy(upright + ((size_t)y * upright_width + (size_t)x) * 4U,
			       job->pixels + ((size_t)row * job->width + column) * 4U,
			       4U);
		}
	}

	/* The upright picture replaces the one copied. */
	free(job->pixels);
	job->pixels = upright;
	job->width = upright_width;
	job->height = upright_height;
	job->rotation = KWL_ROTATE_0;

	/* Succeeded: the picture is upright. */
	return 0;
}

/* Puts the path of the kept file's name of that number (1: without a number) in the job. */
static int
screenshot_name(
	struct screenshot_job *job,
	unsigned number)
{
	int length;

	/* The number stands before the extension. */
	if (number == 1U) {
		length = snprintf(job->path, sizeof(job->path), "%s/%s.png", job->directory, job->stem);
	} else {
		length = snprintf(job->path, sizeof(job->path), "%s/%s-%u.png", job->directory, job->stem, number);
	}

	/* A path cut short is another file's. */
	if (length < 0 || (size_t)length >= sizeof(job->path))
		return ENAMETOOLONG;

	/* Succeeded: the job has the path. */
	return 0;
}

/* Makes the kept file under the first name not taken, which is left in the job, and opens it. */
static int
screenshot_create_kept(
	struct screenshot_job *job,
	int *out_descriptor)
{
	unsigned number;
	int descriptor;
	int error;

	/* Tries the names in turn; O_EXCL makes a file or refuses, so no other file or link is ever written to. */
	for (number = 1U; number <= SCREENSHOT_NAMES_MAX; number++) {
		error = screenshot_name(job, number);
		if (error != 0)
			return error;

		/* Only the owner may read it (the file's head says why). */
		descriptor = open(job->path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		if (descriptor >= 0) {
			*out_descriptor = descriptor;
			return 0;
		}

		/* Another name helps only against one that is taken. */
		if (errno != EEXIST)
			return errno;
	}

	/* Every name is taken. */
	return EEXIST;
}

/* Writes the latest copy in /tmp, which replaces the one before it whole. */
static int
screenshot_write_latest(
	const struct screenshot_job *job,
	const uint8_t *stream,
	size_t stream_size)
{
	char temporary[] = SCREENSHOT_LATEST_TEMPLATE;
	int descriptor;
	int renamed;
	int error;

	/* A new file of this thread's own, with mode 0600, whatever else is in /tmp. */
	descriptor = mkstemp(temporary);
	if (descriptor < 0)
		return errno;

	/* The programs the compositor starts do not get it. */
	(void)fcntl(descriptor, F_SETFD, FD_CLOEXEC);

	/* The picture; the file is gone when this fails. */
	error = screenshot_write_file(descriptor, temporary, job->width, job->height, stream, stream_size);
	if (error != 0)
		return error;

	/* Its name that never changes; a link of that name is replaced, not followed. */
	renamed = rename(temporary, SCREENSHOT_LATEST_PATH);
	if (renamed != 0) {
		error = errno;
		(void)unlink(temporary);
		return error;
	}

	/* Succeeded: the copy is the latest picture. */
	return 0;
}

/* Encodes a picture and writes both of its files, on the lane's thread. */
static void
screenshot_run(
	struct kwl_lane_job *lane)
{
	struct screenshot_job *job;
	uint8_t *stream;
	size_t stream_size;
	int directory_error;
	int descriptor;
	int error;

	/* The picture upright, then as a PNG's data; its pixels are not needed after. */
	job = (struct screenshot_job *)lane;
	stream = NULL;
	stream_size = 0U;
	error = screenshot_upright(job);
	if (error == 0)
		error = screenshot_encode_png(job->pixels, job->width, job->height, job->bgr, &stream, &stream_size);
	free(job->pixels);
	job->pixels = NULL;
	if (error != 0) {
		job->error = error;
		job->latest_error = error;
		return;
	}

	/* The latest copy is the output's alone; another display's picture has none. */
	job->latest_error = ENOTSUP;

	/* The latest copy, whose failure is only logged when the kept file is written. */
	if (job->name[0] == '\0')
		job->latest_error = screenshot_write_latest(job, stream, stream_size);

	/* The directory of the kept file, made when it is missing. */
	directory_error = 0;
	error = mkdir(job->directory, 0755);
	if (error != 0 && errno != EEXIST)
		directory_error = errno;

	/* The kept file, which decides whether the screenshot is saved. */
	descriptor = -1;
	job->error = screenshot_create_kept(job, &descriptor);
	if (job->error == 0)
		job->error = screenshot_write_file(descriptor, job->path, job->width, job->height, stream, stream_size);

	/* Both files are done with the picture's data. */
	free(stream);

	/* A directory still missing says why it could not be made, which is the reason a person can act on. */
	if (job->error == ENOENT && directory_error != 0)
		job->error = directory_error;
}

/* Says how a written picture went, on the main thread, and frees its job. */
static void
screenshot_done(
	void *context,
	struct kwl_lane_job *lane)
{
	struct kwl_server *server;
	struct screenshot_job *job;
	char reason[KWL_NOTIFY_BODY_MAX + 1U];
	char body[KWL_NOTIFY_BODY_MAX + 1U];

	/* The log's line. */
	server = context;
	job = (struct screenshot_job *)lane;
	screenshot_log(job);

	/* Saved: the file's name. */
	if (job->error == 0) {
		screenshot_tell_saved(server, job);
		free(job);
		return;
	}

	/* Not saved: why, and where the copy is when that one was written (its directory only, so that a narrow board shows it whole). */
	screenshot_reason(job, reason, sizeof(reason));
	if (job->latest_error == 0) {
		(void)kl_tr_format(body, sizeof(body), kl_tr("{1} A copy is in {2}."), reason, SCREENSHOT_LATEST_DIRECTORY, (const char *)NULL);
		screenshot_tell_failed(server, job->name, body);
	} else {
		screenshot_tell_failed(server, job->name, reason);
	}
	free(job);
}

/* Frees a picture's job at the end of the session, when nobody is left to tell. */
static void
screenshot_drop(
	struct kwl_lane_job *lane)
{
	struct screenshot_job *job;

	/* The log still says how it went. */
	job = (struct screenshot_job *)lane;
	screenshot_log(job);
	free(job->pixels);
	free(job);
}

/* Gives a picture to the lane, which the first one starts; without the thread it is written here. */
static void
screenshot_submit(
	struct kwl_server *server,
	struct screenshot_job *job)
{
	int error;

	/* The thread, once. */
	if (!screenshot_lane.started) {
		error = kwl_lane_start(&screenshot_lane, "screenshot", 1U, server->wake[1]);
		if (error != 0) {
			printf("KWL SCREENSHOT thread errno=%d the picture is written in the event loop\n", error);
			screenshot_run(&job->lane);
			screenshot_done(server, &job->lane);
			return;
		}
	}

	/* The thread has the picture until kwl_screenshot_take. */
	kwl_lane_submit(&screenshot_lane, &job->lane, &screenshot_ops, 0U);
}

/* Logs what became of a picture's two files. */
static void
screenshot_log(
	const struct screenshot_job *job)
{
	const char *latest;

	/* Another display than the output has no latest copy. */
	latest = SCREENSHOT_LATEST_PATH;
	if (job->name[0] != '\0')
		latest = "-";

	/* Saved, or the errno values of both files. */
	if (job->error == 0) {
		printf("KWL SCREENSHOT saved=%s latest=%s latest_error=%d width=%u height=%u\n",
		       job->path,
		       latest,
		       job->latest_error,
		       job->width,
		       job->height);
	} else {
		printf("KWL SCREENSHOT path=%s error=%d latest=%s latest_error=%d width=%u height=%u\n",
		       job->path,
		       job->error,
		       latest,
		       job->latest_error,
		       job->width,
		       job->height);
	}

	/* The line is out before the next event is waited for. */
	fflush(stdout);
}

/* Posts the notification of a saved screenshot, with the file it was saved as; a click on it opens the picture. */
static void
screenshot_tell_saved(
	struct kwl_server *server,
	const struct screenshot_job *job)
{
	char shown[sizeof(job->path)];
	char command[SCREENSHOT_COMMAND];
	const char *opens;
	const char *quote;
	int length;

	/* The file as a person writes it, from the home directory. */
	screenshot_home_path(job->path, shown, sizeof(shown));

	/* What a click starts; a path the shell's quotes cannot hold, or too long a one, has no click. */
	opens = command;
	quote = strchr(job->path, '\'');
	length = snprintf(command, sizeof(command), "%s '%s'", SCREENSHOT_VIEWER, job->path);
	if (quote != NULL || length < 0 || (size_t)length >= sizeof(command))
		opens = NULL;
	(void)kwl_notify_system_post(server, kl_tr("Screenshot saved"), shown, 0U, opens);
}

/* Posts the notification of a screenshot that was not saved, with the reason, named by its display when that is not the output. */
static void
screenshot_tell_failed(
	struct kwl_server *server,
	const char *display,
	const char *reason)
{
	char body[KWL_NOTIFY_BODY_MAX + 1U];

	/* The output's words stand alone; another display's name goes before them. */
	if (display[0] == '\0') {
		(void)snprintf(body, sizeof(body), "%s", reason);
	} else {
		(void)snprintf(body, sizeof(body), "%.63s: %.440s", display, reason);
	}

	/* As any other of the compositor's own notifications. */
	(void)kwl_notify_post_system(server, kl_tr("Screenshot not saved"), body, 0U);
}

/* Words why a picture could not be kept. */
static void
screenshot_reason(
	const struct screenshot_job *job,
	char *out,
	size_t out_size)
{
	int differs;
	int error;

	/* Without a HOME the file goes to /tmp: a refusal there is not the Pictures folder's, and takes the system's words. */
	error = job->error;
	differs = strcmp(job->directory, SCREENSHOT_LATEST_DIRECTORY);

	/* The causes a person can do something about have words of their own. */
	switch (error) {
	case ENOMEM:
		(void)snprintf(out, out_size, "%s", kl_tr("There is not enough memory."));
		break;
	case ENOSPC:
	case EDQUOT:
		(void)snprintf(out, out_size, "%s", kl_tr("The disk is full."));
		break;
	case EROFS:
		(void)snprintf(out, out_size, "%s", kl_tr("The disk is read-only."));
		break;
	case EACCES:
	case EPERM:
		/* The words name the Pictures folder; another folder has the system's. */
		if (differs != 0)
			(void)snprintf(out, out_size, "%s", kl_tr("The Pictures folder cannot be written to."));
		else
			(void)kl_tr_format(out, out_size, kl_tr("Could not write the file ({1})."), strerror(error), (const char *)NULL);
		break;
	default:
		(void)kl_tr_format(out, out_size, kl_tr("Could not write the file ({1})."), strerror(error), (const char *)NULL);
		break;
	}
}

/* Shortens a path in the home directory to one that starts with a tilde; another path is copied. */
static void
screenshot_home_path(
	const char *path,
	char *out,
	size_t out_size)
{
	const char *home;
	size_t length;
	int differs;

	/* The home directory, when there is one. */
	home = getenv("HOME");
	length = 0U;
	if (home != NULL)
		length = strlen(home);

	/* A path below it. */
	if (length != 0U) {
		differs = strncmp(path, home, length);
		if (differs == 0 && path[length] == '/') {
			(void)snprintf(out, out_size, "~%s", path + length);
			return;
		}
	}

	/* Any other. */
	(void)snprintf(out, out_size, "%s", path);
}

/* Turns a failed Vulkan call into an errno value: ENOMEM for memory, EIO for the rest. */
static int
screenshot_vulkan_error(
	VkResult result)
{
	/* The computer's memory or the GPU's. */
	if (result == VK_ERROR_OUT_OF_HOST_MEMORY)
		return ENOMEM;
	if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY)
		return ENOMEM;

	/* Anything else. */
	return EIO;
}

/* Lets go of the buffer of one display's state, if the device is still there. */
static void
screenshot_buffer_free(
	struct kwl_compose *compose,
	struct screenshot_state *state)
{
	/* Without a device there is nothing to let go of. */
	if (compose == NULL || compose->device == VK_NULL_HANDLE)
		return;

	/* The buffer and its memory. */
	if (state->buffer != VK_NULL_HANDLE)
		vkDestroyBuffer(compose->device, state->buffer, NULL);
	if (state->memory != VK_NULL_HANDLE)
		vkFreeMemory(compose->device, state->memory, NULL);

	/* The state holds none now. */
	state->buffer = VK_NULL_HANDLE;
	state->memory = VK_NULL_HANDLE;
	state->size = 0;
	state->width = 0U;
	state->height = 0U;
}

/* Gives a display's state a host-visible buffer for a picture of that size; one it has of the same size is kept.  Returns 0 or an errno value. */
static int
screenshot_buffer(
	struct kwl_compose *compose,
	struct screenshot_state *state,
	uint32_t width,
	uint32_t height)
{
	VkBufferCreateInfo create;
	VkMemoryRequirements requirements;
	VkPhysicalDeviceMemoryProperties memory;
	VkMemoryAllocateInfo allocate;
	VkDeviceSize size;
	uint32_t wanted;
	uint32_t index;
	VkResult result;

	/* The one already there, when it fits. */
	size = (VkDeviceSize)width * height * 4U;
	if (state->buffer != VK_NULL_HANDLE &&
	    state->width == width &&
	    state->height == height)
		return 0;

	/* A new one of this size. */
	screenshot_buffer_free(compose, state);
	state->width = width;
	state->height = height;
	state->size = size;

	/* The buffer the frame copies into. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	create.size = size;
	create.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	result = vkCreateBuffer(compose->device, &create, NULL, &state->buffer);
	if (result != VK_SUCCESS) {
		state->buffer = VK_NULL_HANDLE;
		return screenshot_vulkan_error(result);
	}

	/* Memory the computer can read without a flush. */
	vkGetBufferMemoryRequirements(compose->device, state->buffer, &requirements);
	vkGetPhysicalDeviceMemoryProperties(compose->physical, &memory);
	wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	for (index = 0U; index < memory.memoryTypeCount; index++) {
		if ((requirements.memoryTypeBits & (1U << index)) != 0U &&
		    (memory.memoryTypes[index].propertyFlags & wanted) == wanted)
			break;
	}
	if (index == memory.memoryTypeCount) {
		screenshot_buffer_free(compose, state);
		return EIO;
	}

	/* The buffer takes it. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = index;
	result = vkAllocateMemory(compose->device, &allocate, NULL, &state->memory);
	if (result == VK_SUCCESS)
		result = vkBindBufferMemory(compose->device, state->buffer, state->memory, 0U);
	if (result != VK_SUCCESS) {
		screenshot_buffer_free(compose, state);
		return screenshot_vulkan_error(result);
	}

	/* Succeeded: the state has its buffer. */
	return 0;
}

/* Names the directory and the file a picture is to be kept as: by the time now, in ~/Pictures, or in /tmp without a HOME. */
static void
screenshot_build_path(
	struct screenshot_job *job)
{
	const char *home;
	const struct tm *broken;
	struct tm tm_now;
	char stamp[32];

	/* The local date and time, or the seconds when they cannot be had. */
	broken = localtime_r(&screenshot_time, &tm_now);
	if (broken == NULL) {
		(void)snprintf(stamp, sizeof(stamp), "%llu", (unsigned long long)screenshot_time);
	} else {
		(void)strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm_now);
	}

	/* The directory, which the thread makes when it is missing. */
	home = getenv("HOME");
	if (home != NULL && home[0] != '\0') {
		(void)snprintf(job->directory, sizeof(job->directory), "%s/Pictures", home);
	} else {
		(void)snprintf(job->directory, sizeof(job->directory), SCREENSHOT_LATEST_DIRECTORY);
	}

	/* The file in it, by its first name (a display beside the output adds its own); the thread adds a number when that one is taken. */
	if (job->name[0] == '\0') {
		(void)snprintf(job->stem, sizeof(job->stem), "screenshot-%s", stamp);
	} else {
		(void)snprintf(job->stem, sizeof(job->stem), "screenshot-%.31s-%.63s", stamp, job->name);
	}
	(void)screenshot_name(job, 1U);
}

/* Records the copy of a finished image, as it is presented, into a state's buffer. */
static void
screenshot_copy(
	struct kwl_list *command,
	struct screenshot_state *state,
	VkImage image)
{
	VkImageMemoryBarrier barrier;
	VkBufferMemoryBarrier visible;
	VkBufferImageCopy copy;

	/* The image leaves its presented layout to be read. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	kwl_list_pipeline_barrier(command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
	    VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);

	/* The whole picture into the buffer. */
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = state->width;
	copy.imageExtent.height = state->height;
	copy.imageExtent.depth = 1U;
	kwl_list_copy_image_to_buffer(command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
	    state->buffer, 1U, &copy);

	/* The computer may read the buffer once the copy is done. */
	memset(&visible, 0, sizeof(visible));
	visible.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	visible.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	visible.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	visible.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	visible.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	visible.buffer = state->buffer;
	visible.size = VK_WHOLE_SIZE;
	kwl_list_pipeline_barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
	    VK_PIPELINE_STAGE_HOST_BIT, 0U, 0U, NULL, 1U, &visible, 0U, NULL);

	/* The image goes back to be presented. */
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.dstAccessMask = 0U;
	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	kwl_list_pipeline_barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
	    VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);

	/* The frame carries the copy. */
	state->stage = SCREENSHOT_RECORDED;
}

/* Takes the picture of a finished frame out of a state's buffer and gives it to the writer. */
static void
screenshot_finish_copy(
	struct kwl_server *server,
	struct screenshot_state *state)
{
	struct screenshot_job *job;
	void *map;
	VkResult result;
	VkFormat format;
	int bgr;

	/* Only the formats the writer knows. */
	format = server->compose->format;
	if (format != VK_FORMAT_R8G8B8A8_UNORM && format != VK_FORMAT_R8G8B8A8_SRGB &&
	    format != VK_FORMAT_B8G8R8A8_UNORM && format != VK_FORMAT_B8G8R8A8_SRGB) {
		printf("KWL SCREENSHOT error=format %d\n", (int)format);
		screenshot_tell_failed(server, state->name, kl_tr("This display cannot be captured."));
		return;
	}
	bgr = (format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB);

	/* The buffer in the computer's address space. */
	result = vkMapMemory(server->compose->device, state->memory, 0U, state->size, 0U, &map);
	if (result != VK_SUCCESS) {
		printf("KWL SCREENSHOT error=map %d\n", (int)result);
		screenshot_tell_failed(server, state->name, kl_tr("The screen could not be read."));
		return;
	}

	/* The writer's job and its own copy of the pixels. */
	job = calloc(1U, sizeof(*job));
	if (job != NULL)
		job->pixels = malloc((size_t)state->size);
	if (job == NULL || job->pixels == NULL) {
		vkUnmapMemory(server->compose->device, state->memory);
		if (job != NULL) {
			free(job->pixels);
			free(job);
		}
		printf("KWL SCREENSHOT error=nomem\n");
		screenshot_tell_failed(server, state->name, kl_tr("There is not enough memory."));
		return;
	}

	/* The picture and what the writer needs of it. */
	memcpy(job->pixels, map, (size_t)state->size);
	vkUnmapMemory(server->compose->device, state->memory);
	job->width = state->width;
	job->height = state->height;
	job->rotation = state->rotation;
	job->bgr = bgr;
	(void)snprintf(job->name, sizeof(job->name), "%s", state->name);
	screenshot_build_path(job);

	/* The thread writes it; kwl_screenshot_take says how it went. */
	screenshot_submit(server, job);
}

/* Makes the name a head's picture is filed and told by, of letters a file name can have. */
static void
screenshot_head_name(
	const struct kwl_head *head,
	unsigned index,
	char *out,
	size_t out_size)
{
	size_t length;
	char letter;
	int kept;

	/* A display without a name is told apart by its number: the output is the first, head 0 the second. */
	if (head->name[0] == '\0') {
		(void)snprintf(out, out_size, "display-%u", index + 2U);
		return;
	}

	/* Each byte of its name, or a dash for one that does not belong in a file name. */
	for (length = 0U; length + 1U < out_size; length++) {
		letter = head->name[length];
		if (letter == '\0')
			break;

		/* Compared by range, so that the locale has no say. */
		kept = 0;
		if (letter >= '0' && letter <= '9') {
			kept = 1;
		} else if (letter >= 'A' && letter <= 'Z') {
			kept = 1;
		} else if (letter >= 'a' && letter <= 'z') {
			kept = 1;
		} else if (letter == '-' || letter == '_' || letter == '.') {
			kept = 1;
		}

		/* The byte as it is, or a dash. */
		if (!kept)
			letter = '-';
		out[length] = letter;
	}

	/* The name ends here. */
	out[length] = '\0';
}

/* Tells whether a head shows a picture of its own that can be waited for. */
static int
screenshot_head_ready(
	const struct kwl_compose *compose,
	unsigned index)
{
	const struct kwl_head *head;

	/* A mirror shows the output's picture. */
	if (compose->display_mode != KWL_DISPLAYS_EXTENDED)
		return 0;

	/* A head closed, or whose display went. */
	head = &compose->heads[index];
	if (!head->open)
		return 0;
	if (head->lost)
		return 0;

	/* Succeeded: it shows its own part of the desktop. */
	return 1;
}

/* Gives up the heads that are waited for and can no longer give their picture, and tells of each. */
static void
screenshot_expire(
	struct kwl_server *server)
{
	struct screenshot_state *state;
	struct kwl_compose *compose;
	const struct kwl_head *head;
	unsigned index;
	uint64_t now;
	int ready;
	int failed;

	/* Without a compositing there are no heads to look at. */
	compose = server->compose;
	if (compose == NULL)
		return;

	/* Each head still waited for. */
	for (index = 1U; index < KWL_COMPOSE_DISPLAYS; index++) {
		state = &screenshots[index];
		if (state->stage != SCREENSHOT_REQUESTED)
			continue;

		/* Gone, of another size, or not drawn long after the output's picture came. */
		head = &compose->heads[index - 1U];
		failed = 0;
		ready = screenshot_head_ready(compose, index - 1U);
		if (!ready) {
			failed = 1;
		} else if (head->output.width != state->width) {
			failed = 1;
		} else if (head->output.height != state->height) {
			failed = 1;
		} else if (screenshots[0].stage == SCREENSHOT_IDLE) {
			now = kwl_milliseconds();
			if (now - screenshot_output_ms > SCREENSHOT_WAIT_MS)
				failed = 1;
		}

		/* Still to come. */
		if (!failed)
			continue;

		/* Told by its name; its buffer goes, as no frame holds it while it is only asked for. */
		printf("KWL SCREENSHOT error=display name=%s\n", state->name);
		screenshot_tell_failed(server, state->name, kl_tr("The screen could not be read."));
		screenshot_buffer_free(compose, state);
		state->stage = SCREENSHOT_IDLE;
	}
}

/* Asks for the picture of a head that shows its own part of the desktop, or tells why it cannot be had. */
static void
screenshot_ask_head(
	struct kwl_server *server,
	unsigned index)
{
	struct screenshot_state *state;
	struct kwl_compose *compose;
	const struct kwl_head *head;
	int ready;
	int error;

	/* A head with no picture of its own is left out without a word. */
	compose = server->compose;
	ready = screenshot_head_ready(compose, index);
	if (!ready)
		return;

	/* The name its file and notification give it. */
	head = &compose->heads[index];
	state = &screenshots[index + 1U];
	screenshot_head_name(head, index, state->name, sizeof(state->name));

	/* A display whose images cannot be copied from. */
	if (head->unreadable) {
		printf("KWL SCREENSHOT error=unreadable name=%s\n", state->name);
		screenshot_tell_failed(server, state->name, kl_tr("This display cannot be captured."));
		return;
	}

	/* Its buffer, at its own size. */
	error = screenshot_buffer(compose, state, head->output.width, head->output.height);
	if (error != 0) {
		printf("KWL SCREENSHOT error=buffer name=%s errno=%d\n", state->name, error);
		if (error == ENOMEM) {
			screenshot_tell_failed(server, state->name, kl_tr("There is not enough memory."));
		} else {
			screenshot_tell_failed(server, state->name, kl_tr("The screen could not be read."));
		}
		return;
	}

	/* Waited for until a frame draws it. */
	state->stage = SCREENSHOT_REQUESTED;
}

/*
 * Tells whether a screenshot waits for a frame to draw a display's picture.
 */
int
kwl_screenshot_waiting(void)
{
	unsigned index;

	/* Any display still to be copied. */
	for (index = 0U; index < KWL_COMPOSE_DISPLAYS; index++) {
		if (screenshots[index].stage == SCREENSHOT_REQUESTED)
			return 1;
	}

	/* None. */
	return 0;
}

/*
 * Asks for a picture of each display that shows its own part of the desktop,
 * which the next frames copy.
 */
void
kwl_screenshot_trigger(
	struct kwl_server *server)
{
	unsigned index;
	int error;

	if (server == NULL)
		return;

	/* No GPU to read from (it was lost and is not back). */
	if (server->compose == NULL || server->compose->device == VK_NULL_HANDLE) {
		printf("KWL SCREENSHOT error=no-device\n");
		screenshot_tell_failed(server, "", kl_tr("The screen could not be read."));
		return;
	}

	/* A display whose images cannot be copied from. */
	if (!server->compose->readback) {
		printf("KWL SCREENSHOT error=unreadable\n");
		screenshot_tell_failed(server, "", kl_tr("This display cannot be captured."));
		return;
	}

	/* A head that can no longer give its picture does not hold up this one. */
	screenshot_expire(server);

	/* One asked for already is on its way, and says itself how it went. */
	for (index = 0U; index < KWL_COMPOSE_DISPLAYS; index++) {
		if (screenshots[index].stage != SCREENSHOT_IDLE)
			return;
	}

	/* The output's buffer first: without it there is nothing to take. */
	error = screenshot_buffer(server->compose, &screenshots[0], server->compose->output.width, server->compose->output.height);
	if (error != 0) {
		printf("KWL SCREENSHOT error=buffer errno=%d\n", error);
		if (error == ENOMEM) {
			screenshot_tell_failed(server, "", kl_tr("There is not enough memory."));
		} else {
			screenshot_tell_failed(server, "", kl_tr("The screen could not be read."));
		}
		return;
	}

	/* Waited for until a frame draws it. */
	screenshots[0].stage = SCREENSHOT_REQUESTED;

	/* The displays beside it, each in a file of its own. */
	for (index = 0U; index < KWL_HEADS; index++)
		screenshot_ask_head(server, index);

	/* A frame is drawn for them. */
	server->dirty = 1;
	printf("KWL SCREENSHOT requested width=%u height=%u\n", screenshots[0].width, screenshots[0].height);
}

/*
 * Records the copy of the output's finished image, when a screenshot waits for
 * it.
 */
void
kwl_screenshot_record(
	struct kwl_server *server,
	struct kwl_list *command,
	VkImage image)
{
	/* Only when the output is waited for. */
	if (screenshots[0].stage != SCREENSHOT_REQUESTED)
		return;

	/* The copy of the finished image. */
	screenshot_copy(command, &screenshots[0], image);

	/* The image is the panel's: a desktop the compositor turns is in it turned. */
	screenshots[0].rotation = KWL_ROTATE_0;
	if (server->compose->turn.image != VK_NULL_HANDLE)
		screenshots[0].rotation = server->compose->turn.rotation;
}

/*
 * Records the copy of a head's finished picture, when a screenshot waits for
 * it.  heads.c calls it just after it drew the head in this command list.
 */
void
kwl_screenshot_record_head(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned index)
{
	struct screenshot_state *state;
	const struct kwl_head *head;

	/* Only a head that is waited for. */
	state = &screenshots[index + 1U];
	if (state->stage != SCREENSHOT_REQUESTED)
		return;

	/* A copy of another size would read past the image; screenshot_expire tells it as failed. */
	head = &server->compose->heads[index];
	if (head->output.width != state->width)
		return;
	if (head->output.height != state->height)
		return;

	/* Its image, which the compositor never turns. */
	screenshot_copy(command, state, head->output.images[head->image]);
	state->rotation = KWL_ROTATE_0;
}

/*
 * Takes the pictures the finished frame copied, and gives up the heads that
 * are waited for in vain.
 */
void
kwl_screenshot_complete(
	struct kwl_server *server)
{
	struct screenshot_state *state;
	unsigned index;

	/* The date and the clock of the output's picture, which the heads' pictures share. */
	if (screenshots[0].stage == SCREENSHOT_RECORDED) {
		screenshot_time = time(NULL);
		screenshot_output_ms = kwl_milliseconds();
	}

	/* Each display the frame copied, the output first. */
	for (index = 0U; index < KWL_COMPOSE_DISPLAYS; index++) {
		state = &screenshots[index];
		if (state->stage != SCREENSHOT_RECORDED)
			continue;

		/* Its picture, to the writer. */
		screenshot_finish_copy(server, state);
		state->stage = SCREENSHOT_IDLE;

		/* A head's buffer is let go; the output's is kept for the next one. */
		if (index != 0U)
			screenshot_buffer_free(server->compose, state);
	}

	/* A head that went, changed or never drew. */
	screenshot_expire(server);
}

/*
 * Takes the pictures the thread has written, on the event loop's thread
 * after its wake pipe, and posts a notification for each.
 */
void
kwl_screenshot_take(
	struct kwl_server *server)
{
	/* Nothing before the first screenshot. */
	(void)kwl_lane_take(&screenshot_lane, server);
}

/*
 * Lets go of what the capture holds of the GPU, before the device goes
 * (the GPU's loss or the end of the session).  A screenshot whose frame
 * did not come is told as failed.
 */
void
kwl_screenshot_close(
	struct kwl_server *server)
{
	unsigned index;
	unsigned waiting;

	/* The buffers the frames are copied to. */
	if (server != NULL && server->compose != NULL) {
		for (index = 0U; index < KWL_COMPOSE_DISPLAYS; index++)
			screenshot_buffer_free(server->compose, &screenshots[index]);
	}

	/* Nothing asked for will be taken. */
	waiting = 0U;
	for (index = 0U; index < KWL_COMPOSE_DISPLAYS; index++) {
		if (screenshots[index].stage != SCREENSHOT_IDLE)
			waiting = 1U;
		screenshots[index].stage = SCREENSHOT_IDLE;
	}

	/* Told once, however many displays were waited for. */
	if (server != NULL && waiting != 0U) {
		printf("KWL SCREENSHOT error=closed\n");
		screenshot_tell_failed(server, "", kl_tr("The screen could not be read."));
	}
}

/*
 * Ends the thread at the end of the session, after the event loop: the
 * pictures given to it are written first, and nobody is told of them.
 */
void
kwl_screenshot_finish(void)
{
	/* Every picture is in its file, then the thread ends. */
	kwl_lane_wait(&screenshot_lane);
	kwl_lane_stop(&screenshot_lane);
}
