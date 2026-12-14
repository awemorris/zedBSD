/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The core of the mail delivery helper: the form a message takes in a
 * mailbox and the safe append of one message to a mailbox file.
 *
 * Only POSIX interfaces are used, so that the core builds on a host and its
 * tests run there.  The caller passes the user and group a mailbox is to
 * belong to; nothing here looks up a name.
 */

#ifndef MAIL_DELIVER_H
#define MAIL_DELIVER_H

#include <stddef.h>
#include <sys/types.h>
#include <time.h>

/* The largest message the helper accepts, so that one caller cannot exhaust memory or the spool's file system. */
#define DELIVER_MESSAGE_MAX (16UL * 1024 * 1024)

/* The longest login name the helper delivers to, in bytes. */
#define DELIVER_LOGIN_MAX 32

/* How many times a delivery starts over after the mailbox changed under it. */
#define DELIVER_RETRY_MAX 3

/* Seconds to wait for the mailbox lock; the host test lowers it. */
#ifndef DELIVER_LOCK_SECONDS
#define DELIVER_LOCK_SECONDS 60
#endif

/* Why a delivery to one mailbox did not happen. */
enum deliver_error {
	DELIVER_OK = 0,
	DELIVER_UNSAFE,       /* The kind, link count, owner or mode of the file is wrong. */
	DELIVER_IO,           /* Open, lock, write or fsync failed; errno is kept. */
	DELIVER_PARTIAL,      /* A write failed and so did the ftruncate that undoes it; errno is the write's. */
};

/*
 * Formats one message for appending to a mailbox.
 *
 * Writes the From line in UTC, the message with From-quoting and the
 * trailing empty line.  Returns the number of bytes the form takes; nothing
 * is written when out is NULL or capacity is smaller than that number.
 */
size_t deliver_format(const char *sender, time_t when, const char *message, size_t length, char *out, size_t capacity);

/*
 * Appends one formatted message to the mailbox name in directory.
 *
 * The mailbox belongs to uid and gid.  Returns DELIVER_OK, or the reason
 * nothing, or not all of the message, was appended.
 */
enum deliver_error deliver_one(int directory, const char *name, uid_t uid, gid_t gid, const char *text, size_t length);

/*
 * Tells whether name is a login name this program will deliver to.
 *
 * Returns 1 if it is, 0 if not.
 */
int deliver_name_valid(const char *name);

#endif
