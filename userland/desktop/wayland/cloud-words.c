/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The words of the Cloud Storage work under way: a list of the service, and
 * the files sent and fetched.  The status panel's row and the popup both say
 * them, so the same work reads the same in both places.  The percents are
 * those the backend gives; none is worked out here.
 */

#include "kwl.h"

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <keiland/keiland_tr.h>

#include <stdio.h>
#include <string.h>

/*
 * Writes a count with a comma before each group of three digits; a count
 * below zero is written as 0.
 */
void
kwl_cloud_number(
	int64_t number,
	char *text,
	size_t size)
{
	char digits[32];
	size_t length;
	size_t used;
	size_t at;

	/* A buffer of no length takes nothing. */
	if (size == 0U)
		return;

	/* Writes the digits by themselves first. */
	if (number < 0)
		number = 0;
	(void)snprintf(digits, sizeof(digits), "%lld", (long long)number);
	length = strlen(digits);

	/* Copies them, with a comma before each group of three from the end. */
	used = 0U;
	for (at = 0U; at < length && used + 2U < size; at++) {
		if (at != 0U && (length - at) % 3U == 0U)
			text[used++] = ',';
		text[used++] = digits[at];
	}

	text[used] = '\0';
}

/*
 * Writes what is being sent, fetched or both (an enum kwl_cloud_way): the
 * files through, all of them and the percent.  brief gives the shorter form
 * for a narrow place.  Without a count of files only the way is said.
 */
void
kwl_cloud_way_words(
	const struct kl_backend_online_work *work,
	unsigned way,
	unsigned brief,
	char *text,
	size_t size)
{
	const char *counted;
	const char *measured;
	const char *shortened;
	const char *bare;
	char files_text[32];
	char all_text[32];
	char percent_text[16];
	int64_t files;
	int64_t all;
	int percent;

	/* Takes the counts and the words of the way asked. */
	switch (way) {
	case KWL_CLOUD_WAY_UP:
		files = work->up_files;
		all = work->up_all;
		percent = work->up_percent;
		measured = kl_tr("Uploading {1} of {2} ({3}%)");
		counted = kl_tr("Uploading {1} of {2}");
		shortened = kl_tr("Uploading {1}%");
		bare = kl_tr("Uploading");
		break;
	case KWL_CLOUD_WAY_DOWN:
		files = work->down_files;
		all = work->down_all;
		percent = work->down_percent;
		measured = kl_tr("Downloading {1} of {2} ({3}%)");
		counted = kl_tr("Downloading {1} of {2}");
		shortened = kl_tr("Downloading {1}%");
		bare = kl_tr("Downloading");
		break;
	default:
		files = work->up_files + work->down_files;
		all = work->up_all + work->down_all;
		percent = work->percent;
		measured = kl_tr("Syncing {1} of {2} ({3}%)");
		counted = kl_tr("Syncing {1} of {2}");
		shortened = kl_tr("Syncing {1}%");
		bare = kl_tr("Syncing...");
		break;
	}

	/* Writes the numbers the words take. */
	kwl_cloud_number(files, files_text, sizeof(files_text));
	kwl_cloud_number(all, all_text, sizeof(all_text));
	(void)snprintf(percent_text, sizeof(percent_text), "%d", percent);

	/* The long form counts the files, with the percent when the bytes give one. */
	if (brief == 0U && all > 0) {
		if (percent >= 0) {
			(void)kl_tr_format(text, size, measured, files_text, all_text, percent_text, (const char *)NULL);
		} else {
			(void)kl_tr_format(text, size, counted, files_text, all_text, (const char *)NULL);
		}

		return;
	}

	/* The shorter form keeps the percent and drops the counts. */
	if (percent >= 0) {
		(void)kl_tr_format(text, size, shortened, percent_text, (const char *)NULL);
		return;
	}

	/* Neither is known: the way alone. */
	(void)snprintf(text, size, "%s", bare);
}

/*
 * Writes how far a list of the service is.  brief gives the status panel's
 * row's words, a count or a percent; without it the popup's, which say both
 * and the whole when the last whole list is known.
 */
void
kwl_cloud_list_words(
	const struct kl_backend_online_work *work,
	unsigned brief,
	char *text,
	size_t size)
{
	char done_text[32];
	char total_text[32];
	char percent_text[16];

	/* Writes the numbers the words take. */
	kwl_cloud_number(work->list_done, done_text, sizeof(done_text));
	kwl_cloud_number(work->list_total, total_text, sizeof(total_text));
	(void)snprintf(percent_text, sizeof(percent_text), "%d", work->list_percent);

	/* Without a percent there is only the count of the items known so far. */
	if (work->list_percent < 0) {
		(void)kl_tr_format(text, size, kl_tr("Listing {1} items"), done_text, (const char *)NULL);
		return;
	}

	/* The row has room for the percent alone. */
	if (brief != 0U) {
		(void)kl_tr_format(text, size, kl_tr("Listing items ({1}%)"), percent_text, (const char *)NULL);
		return;
	}

	/* The popup says how many of about how many. */
	(void)kl_tr_format(text, size, kl_tr("Listing {1} of about {2} items ({3}%)"), done_text, total_text, percent_text, (const char *)NULL);
}
