/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Outbox of an account the resident keeps: the words that say why a
 * message was not sent and what can be done with it.
 */

#include "userland/desktop/mailer/mailer.h"
#include "userland/desktop/mailer/account-read.h"
#include "userland/desktop/libonline/words.h"

#include <string.h>

/* What Mail says in its own words for a reason a message was not sent. */
struct outbox_word {
	const char *word;
	const char *reason;
	const char *next;
};

/* The reasons Mail words itself; the others come from ol_word_find.  Constant. */
static const struct outbox_word outbox_words[] = {
	{ "address", "The address was refused.", "Check it in Drafts." },
	{ "large", "The message is too large for this service.", "Take out attachments in Drafts." },
	{ "unknown", "It is not known whether this was sent.", "If it is sent again, it may arrive twice." },
	{ "returned", "The account came back.", "Send this message?" }
};

/*
 * Says why a message to send was not sent, and what can be done with it.
 * The texts are constant.
 */
void
ml_send_reason(
	const struct mr_send *send,
	const char **reason,
	const char **next)
{
	const struct ol_word *word;
	size_t index;
	int differs;

	/* One Mail words itself. */
	for (index = 0U; index < sizeof(outbox_words) / sizeof(outbox_words[0]); index++) {
		differs = strcmp(send->word, outbox_words[index].word);
		if (differs != 0)
			continue;
		*reason = outbox_words[index].reason;
		*next = outbox_words[index].next;
		return;
	}

	/* The words every application says. */
	word = ol_word_find(send->word);
	*reason = word->reason;
	*next = word->next;
}
