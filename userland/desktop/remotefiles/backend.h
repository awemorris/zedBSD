/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table a protocol of Remote Files implements: a set of functions that
 * wait, called from several threads at once, and the types they are called
 * with.  A protocol only turns a request into its server's words; the
 * framework keeps the mount, the caches, the sending and the reconnection
 * (docs/architecture/remote-files.md).
 *
 * The errno values a function answers with:
 *
 *   ENOENT, ENOTDIR, EISDIR, EEXIST, ENOTEMPTY, EINVAL, ENAMETOOLONG, EFBIG,
 *   EROFS, ELOOP     what the word says.
 *   EACCES           the server refused.
 *   ENOSPC, EDQUOT   the server is full.
 *   EBUSY            another user of the server holds it.
 *   EOPNOTSUPP       it cannot be done.
 *   ENOTCONN         the connection ended; the server object is of no more use.
 *   ETIMEDOUT,
 *   ECANCELED        what rf_call_ended said.
 *   EPERM            open only: the sign-in or the server's key was refused.
 *                    detail starts "password: ", "method: ", "key-changed: ",
 *                    "key-revoked: " or "key-unknown: ", by which the app
 *                    chooses its words.
 *   EAGAIN           open only: nobody is there to answer a question.
 *   EPROTONOSUPPORT  open only: no version or cipher in common.
 *
 * Anything else is taken as EIO.
 */

#ifndef REMOTEFILES_BACKEND_H
#define REMOTEFILES_BACKEND_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* What the app's form asks for a protocol. */
#define RF_FIELD_USER		0x01U
#define RF_FIELD_PASSWORD	0x02U
#define RF_FIELD_DOMAIN		0x04U
#define RF_FIELD_PLACE		0x08U
#define RF_FIELD_FOLDER		0x10U
#define RF_FIELD_KEY_FILE	0x20U
#define RF_FIELD_PORT		0x40U

/* What a name is.  Anything that is neither a file nor a folder nor a link is RF_KIND_OTHER, which the framework does not show. */
enum rf_kind {
	RF_KIND_NONE,
	RF_KIND_FILE,
	RF_KIND_FOLDER,
	RF_KIND_LINK,
	RF_KIND_OTHER
};

/* Which fields of struct rf_info the server told. */
#define RF_INFO_MODE		0x0001U
#define RF_INFO_MODIFIED	0x0002U
#define RF_INFO_CHANGED		0x0004U
#define RF_INFO_ACCESSED	0x0008U
#define RF_INFO_ID		0x0010U
#define RF_INFO_CHANGE		0x0020U

/* One file or folder as the server tells it. */
struct rf_info {
	enum rf_kind kind;
	unsigned known;		/* RF_INFO_* */
	uint64_t size;
	unsigned mode;		/* the permission bits */
	struct timespec modified;
	struct timespec changed;
	struct timespec accessed;
	uint64_t id;		/* the same for the same file under any name, for as long as it exists */
	uint64_t change;	/* differs whenever the bytes differ (an etag's or a change count's hash) */
};

/*
 * One call into a backend.  The framework makes it, the backend fills detail
 * and unsure.  A backend must return soon (within 500 ms) after
 * rf_call_ended says so: the deadline passed (ETIMEDOUT) or the framework
 * gave the call up (ECANCELED).
 */
struct rf_call {
	int64_t deadline_ms;	/* CLOCK_MONOTONIC; moved on by rf_call_progress */
	int64_t patience_ms;	/* how long without progress ends a read or a write */
	atomic_int *given_up;
	int unsure;		/* out: a change was sent and no answer came, so it may have happened */
	char detail[256];	/* out: the server's own words, UTF-8, for the app's details; never a secret */
};
int rf_call_ended(const struct rf_call *call);		/* 0, ETIMEDOUT or ECANCELED */
void rf_call_progress(struct rf_call *call);

/* Starts a call that ends after timeout_ms, moved on by progress when patience_ms is not 0. */
void rf_call_begin(struct rf_call *call, atomic_int *given_up, int64_t timeout_ms, int64_t patience_ms);
/* The errno a program sees for what a backend answered: ELOOP becomes ENOENT, one that no backend should give becomes EIO. */
int rf_error_shown(int error);

/* What the user is asked while a connection opens. */
enum rf_ask_kind {
	RF_ASK_PASSWORD,	/* subject: user@host; detail: the server's prompt */
	RF_ASK_PASSPHRASE,	/* subject: the key file */
	RF_ASK_NEW_KEY,		/* subject: host; detail: the key's type and SHA256 fingerprint; yes or no */
	RF_ASK_CERTIFICATE	/* subject: host; detail: why it is not trusted; yes or no */
};
struct rf_question {
	enum rf_ask_kind kind;
	const char *subject;
	const char *detail;
	int again;		/* the last answer was wrong */
	int echo;		/* the answer may be shown while typed */
};
struct rf_answer {
	int yes;
	char user[256];		/* "" keeps the target's */
	char secret[1025];	/* wiped by the backend after use */
};

/*
 * Asks the user.  Returns 0 (answered), ECANCELED (the user gave up) or
 * EAGAIN (nobody is there to answer: open returns EAGAIN, and the framework
 * tries again when somebody is).  May take minutes.
 */
struct rf_asker {
	int (*ask)(void *context, const struct rf_question *question, struct rf_answer *answer);
	void *context;
};

/* Where to go.  Every text is UTF-8 and never NULL. */
struct rf_target {
	const char *host;
	unsigned port;		/* 0: the backend's usual one */
	const char *user;	/* "": the backend's usual one, or a guest */
	const char *domain;	/* SMB's; "" elsewhere */
	const char *place;	/* the share (SMB) or the export (NFS); "" when there is none */
	const char *folder;	/* the folder in it that becomes the top; "" is the usual one */
	const char *key_file;	/* SSH's; "" uses the user's configuration */
	int guest;		/* SMB's: go on when the server lets the user in as a guest only */
};

/* What a connected server can do. */
#define RF_CAN_REPLACE		0x0001U	/* rename takes RF_RENAME_REPLACE, and no moment exists without the name */
#define RF_CAN_MODE		0x0002U	/* set keeps the permission bits */
#define RF_CAN_TIME		0x0004U	/* set keeps the modification time */
#define RF_CAN_SPACE		0x0008U
#define RF_CAN_FLUSH		0x0010U	/* flush reaches the server's disk, not only the server */
#define RF_CAN_FOLD		0x0020U	/* names that differ only in case are one name */
#define RF_CAN_FOLLOW_LINK	0x0040U	/* lists report links and read_link works */
#define RF_CAN_BROWSE		0x0080U
#define RF_CAN_LOCK		0x0100U	/* for later: byte ranges can be locked */
#define RF_CAN_WATCH		0x0200U	/* for later: the server tells of changes */
struct rf_abilities {
	unsigned can;
	unsigned long time_grain_ns;	/* 1000000000 for SFTP version 3, 100 for SMB */
	uint32_t read_best;		/* the size of one read that keeps the line full */
	uint32_t write_best;
	uint32_t name_max;		/* bytes of UTF-8, at most 255 */
	int read_only;
};

struct rf_file;		/* the backend's open file */

#define RF_OPEN_READ		0x1U
#define RF_OPEN_WRITE		0x2U
#define RF_OPEN_NEW		0x4U	/* make it; EEXIST when the name is taken */
#define RF_RENAME_REPLACE	0x1U
#define RF_SET_MODE		0x1U
#define RF_SET_MODIFIED		0x2U
#define RF_SET_ACCESSED		0x4U

/*
 * A protocol.  A path is relative to the top, without a leading or a trailing
 * "/", "" for the top itself; the framework has checked each part (1 to 255
 * bytes, not "." or "..", no NUL).  Every function returns 0 or one of the
 * errno values listed at the top of this file.  Everything but open and close
 * may be called from several threads at once, also for the same path or file.
 * close_file lets go of the file whatever it answers.
 */
struct rf_backend {
	const char *scheme;		/* "sftp" */
	const char *title;		/* "SFTP", not translated */
	unsigned port;
	unsigned fields;		/* RF_FIELD_*: what the app's form asks */

	/* Connects and signs in.  May ask; sets *server. */
	int (*open)(const struct rf_target *target, const struct rf_asker *asker, struct rf_call *call, void **server);
	/* Makes every call under way return ENOTCONN soon.  From any thread. */
	void (*stop)(void *server);
	/* Lets go of the connection and of every rf_file still open on it; no call is under way, and none is used after it. */
	void (*close)(void *server);
	/* 0 while the connection works, else why it ended.  Does not wait. */
	int (*state)(void *server);
	void (*abilities)(void *server, struct rf_abilities *abilities);
	/* The shares or exports of the host (target->place was ""); NULL without RF_CAN_BROWSE. */
	int (*browse)(void *server, struct rf_call *call, int (*each)(void *context, const char *name, const char *note), void *context);

	/* Tells each name of a folder but "." and "..", in any order; info->kind RF_KIND_NONE when the list did not tell it. */
	int (*list)(void *server, struct rf_call *call, const char *path,
		    int (*each)(void *context, const char *name, const struct rf_info *info), void *context);
	/* follow 0: the name itself; 1: what a link leads to (ELOOP). */
	int (*look)(void *server, struct rf_call *call, const char *path, int follow, struct rf_info *info);
	int (*read_link)(void *server, struct rf_call *call, const char *path, char *target, size_t size);

	int (*open_file)(void *server, struct rf_call *call, const char *path, unsigned flags, unsigned mode,
			 struct rf_info *info, struct rf_file **file);
	/*
	 * Gives length bytes from offset to sink, in pieces of at most 1 MiB, in any order, each once, from the
	 * calling thread; *end is set to the file's end when it was met first.  sink's error ends the read.
	 */
	int (*read)(void *server, struct rf_call *call, struct rf_file *file, uint64_t offset, uint64_t length,
		    int (*sink)(void *context, uint64_t offset, const void *bytes, size_t size), void *context, uint64_t *end);
	/* Writes all of it, or fails (how much is there is then not known).  Its requests are cut at multiples of RF_PIECE from offset. */
	int (*write)(void *server, struct rf_call *call, struct rf_file *file, uint64_t offset, const void *bytes, size_t size);
	int (*resize)(void *server, struct rf_call *call, struct rf_file *file, uint64_t size);
	int (*flush)(void *server, struct rf_call *call, struct rf_file *file);
	/* info: after the last write; its kind is RF_KIND_NONE when a file opened to write was closed and the server did not tell what it is now. */
	int (*close_file)(void *server, struct rf_call *call, struct rf_file *file, struct rf_info *info);
	/* What the open file is now, not what its name leads to; also when the name is gone. */
	int (*look_file)(void *server, struct rf_call *call, struct rf_file *file, struct rf_info *info);
	/* Sets which (RF_SET_*) of the open file; the caller writes nothing through it afterwards, and closes it. */
	int (*set_file)(void *server, struct rf_call *call, struct rf_file *file, unsigned which, const struct rf_info *info);

	int (*set)(void *server, struct rf_call *call, const char *path, unsigned which, const struct rf_info *info);
	int (*make_folder)(void *server, struct rf_call *call, const char *path, unsigned mode);
	int (*remove_file)(void *server, struct rf_call *call, const char *path);	/* a link: the link itself */
	int (*remove_folder)(void *server, struct rf_call *call, const char *path);
	int (*rename)(void *server, struct rf_call *call, const char *from, const char *to, unsigned flags);
	int (*space)(void *server, struct rf_call *call, uint64_t *total, uint64_t *left);
};

#endif
