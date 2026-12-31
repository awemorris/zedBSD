/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The client side of SMB 2.1 and 3.x, as a state machine that does no I/O,
 * starts no thread and keeps no clock.
 *
 * The caller owns the connection: it sends what smb_client_output returns and
 * reports it with smb_client_written, feeds received bytes to
 * smb_client_input, and takes each answer with smb_client_next until it
 * answers EAGAIN, giving the rest of what it received again.  A client is
 * used from one thread.  The dialects are 2.1 to 3.1.1; there is no SMB1.
 *
 * Paths are UTF-8 with "/", without a leading "/", and the top is "".
 */

#ifndef LIBSMBCLIENT_SMB_CLIENT_H
#define LIBSMBCLIENT_SMB_CLIENT_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* The dialects (the values of SMB2 NEGOTIATE). */
#define SMB_DIALECT_210		0x0210U
#define SMB_DIALECT_300		0x0300U
#define SMB_DIALECT_302		0x0302U
#define SMB_DIALECT_311		0x0311U

/* The flags of struct smb_client_options. */
#define SMB_CLIENT_ANONYMOUS	0x1U	/* use no account; user and password are not read */
#define SMB_CLIENT_GUEST	0x2U	/* go on when the server lets the account in as a guest only */
#define SMB_CLIENT_ENCRYPT	0x4U	/* send nothing unencrypted after the session is set up */

/* The most bytes one read or write carries. */
#define SMB_CLIENT_IO_MAX	(1024U * 1024U)

/* The most requests in flight at once; the parts of a compound count one each. */
#define SMB_CLIENT_REQUESTS	128U

/*
 * What a connection is opened with.  Everything is copied; the password is
 * hashed at once and is not kept.
 *
 * user may be "name", "DOMAIN\\name" (with domain NULL or "") or
 * "name@realm".  Exactly one of password and nt_hash (16 bytes) is given,
 * neither with SMB_CLIENT_ANONYMOUS.  client_guid is 16 bytes, the same for
 * every connection of one process, or NULL for a random one.
 * previous_session is the session id of the connection this one replaces, or
 * 0: the server then ends the old session, and its open files, at once.
 * dialect_min and dialect_max are two of SMB_DIALECT_*, the first not newer
 * than the second.
 * random fills size bytes and returns 0 or an errno value; NULL is the
 * system's.  wall_time is the time of day, used only when the server sends none.
 */
struct smb_client_options {
	const char *host;
	const char *user;
	const char *domain;
	const char *password;
	const uint8_t *nt_hash;
	const uint8_t *client_guid;
	uint64_t previous_session;
	uint16_t dialect_min;
	uint16_t dialect_max;
	unsigned flags;
	struct timespec wall_time;
	int (*random)(void *context, uint8_t *bytes, size_t size);
	void *random_context;
};

/* One open file or folder: valid on the connection that opened it. */
struct smb_handle {
	uint8_t id[16];
	uint32_t tree;
};

/* The members of struct smb_info that hold something. */
#define SMB_INFO_SIZE		0x01U	/* size and allocation */
#define SMB_INFO_TIMES		0x02U	/* the four times; a time the server does not keep is 0.0 */
#define SMB_INFO_ATTRIBUTES	0x04U
#define SMB_INFO_ID		0x08U	/* file_id is not 0 and names the file on its volume */
#define SMB_INFO_LINKS		0x10U
#define SMB_INFO_TAG		0x20U	/* reparse_tag */

/* File attributes (MS-FSCC 2.6). */
#define SMB_ATTRIBUTE_READ_ONLY	0x0001U
#define SMB_ATTRIBUTE_HIDDEN	0x0002U
#define SMB_ATTRIBUTE_SYSTEM	0x0004U
#define SMB_ATTRIBUTE_DIRECTORY	0x0010U
#define SMB_ATTRIBUTE_ARCHIVE	0x0020U
#define SMB_ATTRIBUTE_NORMAL	0x0080U
#define SMB_ATTRIBUTE_REPARSE	0x0400U

enum smb_kind {
	SMB_KIND_FILE,
	SMB_KIND_FOLDER,
	SMB_KIND_OTHER		/* a link, a junction, or a special file kept as a reparse point */
};

struct smb_info {
	unsigned have;
	enum smb_kind kind;
	uint64_t size;
	uint64_t allocation;
	struct timespec created;
	struct timespec accessed;
	struct timespec modified;
	struct timespec changed;
	uint32_t attributes;
	uint32_t reparse_tag;
	uint32_t links;
	uint64_t file_id;
};

struct smb_space {
	uint64_t total;
	uint64_t available;	/* for this account */
	uint64_t free;
	uint32_t block_size;
};

/* What smb_client_set changes. */
#define SMB_SET_SIZE		0x1U
#define SMB_SET_ACCESSED	0x2U
#define SMB_SET_MODIFIED	0x4U
#define SMB_SET_ATTRIBUTES	0x8U	/* all of them at once; SMB_ATTRIBUTE_NORMAL alone clears the others */

struct smb_change {
	unsigned set;
	uint64_t size;
	struct timespec accessed;
	struct timespec modified;
	uint32_t attributes;
};

/* The flags of smb_client_create. */
#define SMB_OPEN_READ		0x1U
#define SMB_OPEN_WRITE		0x2U
#define SMB_OPEN_NEW		0x4U	/* make it; the name must be free */
#define SMB_OPEN_FOLDER		0x8U	/* a folder; without it a folder is refused */

/* The facts of a tree. */
#define SMB_TREE_ENCRYPTED	0x1U	/* the share asks for encryption */
#define SMB_TREE_DFS		0x2U
#define SMB_TREE_DISK		0x4U
#define SMB_TREE_PIPE		0x8U

enum smb_reply_type {
	SMB_REPLY_READY,	/* the session is set up (id 0) */
	SMB_REPLY_TREE,
	SMB_REPLY_TREE_END,
	SMB_REPLY_CREATE,
	SMB_REPLY_CLOSE,
	SMB_REPLY_READ,
	SMB_REPLY_WRITE,
	SMB_REPLY_FLUSH,
	SMB_REPLY_TRANSACT,
	SMB_REPLY_LIST,
	SMB_REPLY_LOOK,
	SMB_REPLY_SET,
	SMB_REPLY_REMOVE,
	SMB_REPLY_RENAME,
	SMB_REPLY_SPACE,
	SMB_REPLY_ECHO,
	SMB_REPLY_LOGOFF
};

/*
 * One answer.  status is the NTSTATUS the request ended with, 0 for success
 * (the end of a file and of a listing are successes with end set).  error is
 * 0, or EPROTO when the answer was framed well and its fields were not (only
 * this request failed).  Only the members its type names below are set; data
 * stays valid until the next call of smb_client_next, smb_client_input or
 * smb_client_close.
 */
struct smb_client_reply {
	enum smb_reply_type type;
	uint32_t id;
	uint32_t status;
	int error;
	uint32_t tree;			/* TREE */
	unsigned tree_flags;		/* TREE */
	uint32_t maximal_access;	/* TREE */
	int has_handle;			/* CREATE, LIST (of smb_client_list only): handle must be closed, whatever status says */
	struct smb_handle handle;
	struct smb_info info;		/* CREATE, CLOSE, LOOK */
	const uint8_t *data;		/* READ, TRANSACT, LIST */
	size_t size;			/* READ, TRANSACT, LIST: of data; WRITE: the bytes written */
	int end;			/* READ, LIST: there is nothing after this */
	int more;			/* TRANSACT, READ of a pipe: the pipe holds the rest of the message */
	struct smb_space space;		/* SPACE */
};

/* Why a connection ended (the errno of smb_client_next is in brackets). */
enum smb_failure_reason {
	SMB_FAILURE_NONE,
	SMB_FAILURE_PROTOCOL,		/* the server's bytes make no sense (EPROTO) */
	SMB_FAILURE_SIGNATURE,		/* a signature or a tag is wrong or missing (EPROTO) */
	SMB_FAILURE_DOWNGRADE,		/* the negotiation was tampered with (EPROTO) */
	SMB_FAILURE_DIALECT,		/* no common dialect (EPROTONOSUPPORT) */
	SMB_FAILURE_MECHANISM,		/* the server does not take NTLM (EPROTONOSUPPORT) */
	SMB_FAILURE_ENCRYPTION,		/* encryption is wanted and there is no common cipher (EPROTONOSUPPORT) */
	SMB_FAILURE_LOGIN,		/* the server refused the account; status says how (EPERM) */
	SMB_FAILURE_GUEST,		/* the server lets the account in as a guest only (EPERM) */
	SMB_FAILURE_ENDED,		/* the server ended the session or it expired (ENOTCONN) */
	SMB_FAILURE_MEMORY		/* (ENOMEM) */
};

struct smb_client_failure {
	enum smb_failure_reason reason;
	uint32_t status;
};

/* What was agreed; zero before SMB_REPLY_READY. */
struct smb_client_facts {
	uint16_t dialect;
	uint16_t cipher;		/* 0, 1 128-CCM, 2 128-GCM, 3 256-CCM, 4 256-GCM */
	uint16_t signing;		/* 0 HMAC-SHA256, 1 AES-CMAC, 2 AES-GMAC */
	int guest;
	int anonymous;
	int encrypted;			/* every message of the session is encrypted */
	uint64_t session;
	uint32_t read_max;		/* the largest read of the server, at most SMB_CLIENT_IO_MAX */
	uint32_t write_max;
};

struct smb_client;

/* Makes a client and queues the first request.  Returns 0, EINVAL (an option), ENAMETOOLONG, ENOMEM, or the error of random. */
int smb_client_open(const struct smb_client_options *options, struct smb_client **client);

/* Frees the client and wipes its secrets.  NULL is allowed. */
void smb_client_close(struct smb_client *client);

/*
 * Takes bytes the server sent.  *taken may be less than size: the client
 * holds one whole message at a time, so call smb_client_next until it
 * answers EAGAIN and give the rest again.  Returns 0, or the value
 * smb_client_next will end with.
 */
int smb_client_input(struct smb_client *client, const uint8_t *bytes, size_t size, size_t *taken);

/* The bytes to send now; NULL and 0 when there are none.  Valid until the next call that queues or reports. */
const uint8_t *smb_client_output(struct smb_client *client, size_t *size);

/* Tells that the first size bytes of the output were sent. */
void smb_client_written(struct smb_client *client, size_t size);

/*
 * Takes the next answer.  Returns 0, EAGAIN when there is none, or the errno
 * the connection ended with; that one is final, comes after every answer that
 * arrived before it, and the requests without an answer have none.
 */
int smb_client_next(struct smb_client *client, struct smb_client_reply *reply);

/* Why the connection ended; reason is SMB_FAILURE_NONE while it has not. */
void smb_client_failure(const struct smb_client *client, struct smb_client_failure *failure);

void smb_client_facts(const struct smb_client *client, struct smb_client_facts *facts);

/*
 * How many bytes a read or a write queued now would carry; 0 when no request
 * can be queued.  It grows only through smb_client_next and
 * smb_client_written, so one who got EAGAIN tries again after these.
 */
size_t smb_client_room(const struct smb_client *client);

/*
 * The requests.  Each queues one request (or one compound) and gives its id,
 * never 0; its answer comes from smb_client_next.  Each returns 0; EAGAIN
 * (not ready, no credit, too many in flight, too much unsent); EINVAL (an
 * argument, or a name SMB cannot hold); ENAMETOOLONG; ENOMEM; or the errno
 * the connection ended with.  Nothing is queued unless 0 is returned.
 */
/* One tree that is on its way may hold back the next (EAGAIN); ENOMEM also when 32 trees are open. */
int smb_client_tree(struct smb_client *client, const char *share, uint32_t *id);
int smb_client_tree_end(struct smb_client *client, uint32_t tree, uint32_t *id);
int smb_client_create(struct smb_client *client, uint32_t tree, const char *path, unsigned flags, uint32_t attributes, uint32_t *id);
int smb_client_close_handle(struct smb_client *client, const struct smb_handle *handle, uint32_t *id);

/* *size is what is wanted, and on return what the request asks for: at least 1 byte, less when credits are short. */
int smb_client_read(struct smb_client *client, const struct smb_handle *handle, uint64_t offset, size_t *size, uint32_t *id);
int smb_client_write(struct smb_client *client, const struct smb_handle *handle, uint64_t offset, const uint8_t *data, size_t *size, uint32_t *id);

int smb_client_flush(struct smb_client *client, const struct smb_handle *handle, uint32_t *id);
int smb_client_set(struct smb_client *client, const struct smb_handle *handle, const struct smb_change *change, uint32_t *id);
/* Asks for the facts of an open file (LOOK); also when its name is gone.  Without the reparse tag. */
int smb_client_look_handle(struct smb_client *client, const struct smb_handle *handle, uint32_t *id);
int smb_client_transact(struct smb_client *client, const struct smb_handle *handle, const uint8_t *data, size_t size, size_t answer_max, uint32_t *id);

/* Opens the folder and gives its first entries; the rest comes with smb_client_list_next until end is set. */
int smb_client_list(struct smb_client *client, uint32_t tree, const char *path, uint32_t *id);
int smb_client_list_next(struct smb_client *client, const struct smb_handle *handle, uint32_t *id);

/* These name a path and leave nothing open.  A link is taken itself, not followed. */
int smb_client_look(struct smb_client *client, uint32_t tree, const char *path, uint32_t *id);
int smb_client_set_path(struct smb_client *client, uint32_t tree, const char *path, const struct smb_change *change, uint32_t *id);
int smb_client_remove(struct smb_client *client, uint32_t tree, const char *path, int folder, uint32_t *id);
int smb_client_rename(struct smb_client *client, uint32_t tree, const char *from, const char *to, int replace, uint32_t *id);
int smb_client_space(struct smb_client *client, uint32_t tree, uint32_t *id);

int smb_client_echo(struct smb_client *client, uint32_t *id);
/* When its answer is given, the connection has ended: smb_client_next then gives ENOTCONN. */
int smb_client_logoff(struct smb_client *client, uint32_t *id);

/*
 * Asks the server to give a request up.  The answer still comes, with
 * whatever status the server gives it.  An unknown id is ignored.
 */
void smb_client_cancel(struct smb_client *client, uint32_t id);

/* The same, and the answer is not given out; what it opened is closed.  The id of a tree or of a LOGOFF is ignored. */
void smb_client_abandon(struct smb_client *client, uint32_t id);

/*
 * Takes one entry of a listing from data (*offset starts at 0).  name has
 * room for 256 bytes and gets a NUL.  "." and ".." are left out, and so are
 * the names a file here cannot have; *skipped (may be NULL) counts those.
 * Returns 0, EAGAIN at the end, or EPROTO.
 */
int smb_list_entry(const uint8_t *data, size_t size, size_t *offset, char *name, struct smb_info *info, size_t *skipped);

/* The errno value for a status (0 for success, EIO for one that is not known), and its name for a log or NULL. */
int smb_status_errno(uint32_t status);
const char *smb_status_name(uint32_t status);

#endif
