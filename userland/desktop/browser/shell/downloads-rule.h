/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * When the card of the downloads shows and goes, and how a size is written on
 * it (downloads-rule.c): the rule alone, with nothing of the window, so that a
 * host test runs it on a clock of its own.
 *
 * The card opens by itself when a download starts or ends, for
 * SHELL_DOWNLOADS_CARD_MS; it stays while the pointer is over it, and for
 * that long after it left.  One the person opened stays until they close it.
 * Where the page has the whole screen the card goes, and another card over
 * the page takes its place.
 */

#ifndef KEILAND_BROWSER_SHELL_DOWNLOADS_RULE_H
#define KEILAND_BROWSER_SHELL_DOWNLOADS_RULE_H

#include <stddef.h>
#include <stdint.h>

/* How long a card that opened by itself shows, in milliseconds. */
#define SHELL_DOWNLOADS_CARD_MS		4000U

/* What keeps the card away: nothing, the page's full screen, or another card over the page, which has the card's picture. */
enum shell_downloads_block {
	SHELL_DOWNLOADS_FREE,
	SHELL_DOWNLOADS_FULLSCREEN,
	SHELL_DOWNLOADS_COVERED
};

/*
 * What a step changed: nothing, the card to show, to take away, or gone under
 * another card, which has taken its picture's place (nothing is to be taken
 * off the frame).
 */
enum shell_downloads_change {
	SHELL_DOWNLOADS_NONE,
	SHELL_DOWNLOADS_SHOW,
	SHELL_DOWNLOADS_HIDE,
	SHELL_DOWNLOADS_GIVE_WAY
};

/*
 * The rule's state: whether the card shows, whether the person asked for it,
 * since when the time of a card that opened by itself counts, and whether the
 * pointer was over it at the last step.
 */
struct shell_downloads_rule {
	int showing;
	int asked;
	uint64_t since;
	int over;
};

enum shell_downloads_change shell_downloads_step(struct shell_downloads_rule *rule, int started, int finished, int toggled,
    enum shell_downloads_block block, int over, uint64_t now_ms, int *timeout);
void shell_downloads_size(uint64_t bytes, char *out, size_t size);

#endif
