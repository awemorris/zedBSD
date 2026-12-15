/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The overlay probe: drives libvulkan's display overlay with real
 * presents and NV12 pictures (the program's own in linear rows, and the
 * video decoder's in the layout the GPU gave them).
 *
 *   overlay-probe direct [--video FILE] [--hold-ms N]
 *       owns the first display (run with no compositor, as root or a
 *       member of video) and runs the overlay cases (direct.c)
 *   overlay-probe client --video FILE [--lost-wait-ms N]
 *       a full-screen Wayland client of the compositor showing two
 *       decoded pictures through kl_gpu_buffer_v1 (client.c)
 *
 * Each check is a line "OVERLAY ok|NG <what> (<values>)"; the last line is
 * "OVERLAY PASS" or "OVERLAY FAIL".  libmedia's own log lines go to stderr
 * as "overlay-probe: media: <line>".
 */

#include "probe.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int main_number(const char *text, unsigned *number);
static void main_log(void *context, const char *line);

/*
 * Parses the run and its options, and runs it.
 */
int
main(
	int argc,
	char **argv)
{
	const char *video;
	unsigned hold_ms;
	unsigned lost_wait_ms;
	int direct;
	int index;
	int match;
	int error;
	int failed;

	/* libmedia's diagnostics (why a decoder fell back to reading pictures back) go to stderr. */
	media_set_log(main_log, NULL);

	/* The run. */
	if (argc < 2) {
		fprintf(stderr, "usage: overlay-probe direct|client [--video FILE] [--hold-ms N] [--lost-wait-ms N]\n");
		return 2;
	}
	direct = 0;
	match = strcmp(argv[1], "direct");
	if (match == 0) {
		direct = 1;
	} else {
		match = strcmp(argv[1], "client");
		if (match != 0) {
			fprintf(stderr, "overlay-probe: no run %s\n", argv[1]);
			return 2;
		}
	}

	/* The options. */
	video = NULL;
	hold_ms = 1000U;
	lost_wait_ms = 10000U;
	error = 0;
	for (index = 2; index + 1 < argc && error == 0; index += 2) {
		/* Each option takes the word after it. */
		error = 1;
		match = strcmp(argv[index], "--video");
		if (match == 0) {
			video = argv[index + 1];
			error = 0;
		}
		match = strcmp(argv[index], "--hold-ms");
		if (match == 0)
			error = main_number(argv[index + 1], &hold_ms);
		match = strcmp(argv[index], "--lost-wait-ms");
		if (match == 0)
			error = main_number(argv[index + 1], &lost_wait_ms);
	}
	if (error != 0 || (index < argc) || (!direct && video == NULL)) {
		fprintf(stderr, "overlay-probe: bad options\n");
		return 2;
	}

	/* The run, and its verdict. */
	if (direct)
		failed = probe_direct_run(video, hold_ms);
	else
		failed = probe_client_run(video, lost_wait_ms);
	if (failed != 0) {
		printf("OVERLAY FAIL (%d failed)\n", probe_failures());
		return 1;
	}

	/* Succeeded: every check held. */
	printf("OVERLAY PASS\n");
	return 0;
}

/* Reads a decimal number below a minute's milliseconds times ten; nonzero for none. */
static int
main_number(
	const char *text,
	unsigned *number)
{
	char *end;
	unsigned long value;

	/* The digits, all of them. */
	value = strtoul(text, &end, 10);
	if (end == text || *end != '\0' || value > 600000UL)
		return 1;

	/* Succeeded: the number. */
	*number = (unsigned)value;
	return 0;
}

/* Writes one libmedia diagnostic line to stderr. */
static void
main_log(
	void *context,
	const char *line)
{
	/* The line, marked as the library's. */
	(void)context;
	fprintf(stderr, "overlay-probe: media: %s\n", line);
}
