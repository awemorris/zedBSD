/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The services of mail as the resident sees them.  Each service has one table
 * of functions; a line carries what one thread needs to call them for one
 * account.
 */

#ifndef MAILSYNC_REMOTE_H
#define MAILSYNC_REMOTE_H

#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/sync.h"

#include <stdint.h>

/* The longest message that is taken whole. */
#define MAIL_BODY_MAX	(256ULL * 1024ULL * 1024ULL)

struct mb_folder;

/*
 * What one thread needs to speak for one account.  The thread's own: only
 * state may be shared by several lines of the same account.
 */
struct mail_line {
	struct ol_session *session;	/* NULL for a service that has a conversation of its own */
	struct ol_http *http;		/* NULL likewise */
	struct ol_cancel *cancel;	/* NULL: none */
	struct ol_db *db;		/* the account's table, open to write */
	const char *directory;		/* the account's directory */
	void *state;			/* what open made */
	int64_t (*now)(void);		/* seconds since 1970; NULL: the clock */
};

/*
 * What differs between the services of mail.  Every call sets
 * outcome->kind; on anything but OL_DONE the table is as it was.
 */
struct mail_remote {
	const char *name;
	int (*open)(const char *base, void **state);			/* base NULL: the service's own */
	void (*close)(void *state);
	void (*folders)(struct mail_line *line, struct ol_outcome *outcome);	/* makes the table's folders those of the service */
	const char *scope;	/* what page asks for; a new one makes everything be read again */
	void (*page)(struct mail_line *line, const struct mb_folder *folder, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);	/* as ol_page_fn; page is empty unless OL_DONE */

	/*
	 * The whole message as it was sent (RFC 5322), from the start of the
	 * file output, whose length becomes that of the message.  OL_MISSING: the
	 * service has it no more.
	 */
	void (*body)(struct mail_line *line, const char *id, int output, struct ol_outcome *outcome);

	/*
	 * Looks for text in the whole mailbox: puts at most 50 records under
	 * k/found/<serial>/ into the batch, which the caller commits.  more: the
	 * service has others.  NULL: the service cannot search.
	 */
	void (*search)(struct mail_line *line, const char *text, int64_t serial, struct ol_batch *batch, int *more, struct ol_outcome *outcome);
};

int64_t mail_line_now(const struct mail_line *line);

#endif
