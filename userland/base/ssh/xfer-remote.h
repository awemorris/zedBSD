/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requests of scp and sftp that are answered one at a time, the
 * listing of a directory and the wildcards of the remote side.  Every
 * call returns 0 or an errno value; a status from the server is turned
 * into one, and its text is kept on the connection for the message
 * (xfer_remote_detail).  EPIPE means the connection ended, EINTR that a
 * second signal gave up the wait.
 *
 * Call these only while no other request of the connection is in flight.
 */

#ifndef SSH_XFER_REMOTE_H
#define SSH_XFER_REMOTE_H

#include "xfer-link.h"

/* The longest handle a server may give (the client refuses longer ones). */
#define XFER_HANDLE_MAX		256U

/* The most entries of one listing, and the most bytes of their names. */
#define XFER_LIST_ENTRIES_MAX	1048576U
#define XFER_LIST_BYTES_MAX	(64U * 1024U * 1024U)

/*
 * One entry of a listing or one match of a pattern: the name (or the
 * matched path), the server's long name when a listing gave it, and the
 * attributes.  The strings are owned by the list.
 */
struct xfer_entry {
	char *name;
	size_t name_size;
	char *long_name;
	size_t long_size;
	struct ssh_sftp_attrs attrs;
};

/*
 * A list of entries in the order found.  refused is set when a name a
 * server sent could not be taken.  A zeroed list is empty;
 * xfer_list_free empties it again.
 */
struct xfer_list {
	struct xfer_entry *entries;
	size_t count;
	size_t capacity;
	size_t name_bytes;
	int refused;
};

/* Frees the entries of a list and leaves it empty. */
void xfer_list_free(struct xfer_list *list);

/* Appends one entry.  Returns 0, ENOMEM or E2BIG (a limit above was reached). */
int xfer_list_add(struct xfer_list *list, const uint8_t *name, size_t name_size, const uint8_t *long_name, size_t long_size, const struct ssh_sftp_attrs *attrs);

/* Reads the attributes of path, following a symbolic link when follow is set. */
int xfer_remote_stat(struct xfer_link *link, const char *path, int follow, struct ssh_sftp_attrs *attrs);

/* Makes a directory with the permission bits of mode. */
int xfer_remote_mkdir(struct xfer_link *link, const char *path, uint32_t mode);

/* Sets attributes of path. */
int xfer_remote_setstat(struct xfer_link *link, const char *path, const struct ssh_sftp_attrs *attrs);

/* Gives the server's absolute form of path. */
int xfer_remote_realpath(struct xfer_link *link, const char *path, char *resolved, size_t capacity);

/* Opens a file with SSH_FXF_* flags and attributes (NULL for none); the handle has *handle_size bytes. */
int xfer_remote_open(struct xfer_link *link, const char *path, uint32_t pflags, const struct ssh_sftp_attrs *attrs, uint8_t *handle, size_t *handle_size);

/* Reads the attributes of an open file. */
int xfer_remote_fstat(struct xfer_link *link, const uint8_t *handle, size_t handle_size, struct ssh_sftp_attrs *attrs);

/* Sets attributes of an open file. */
int xfer_remote_fsetstat(struct xfer_link *link, const uint8_t *handle, size_t handle_size, const struct ssh_sftp_attrs *attrs);

/* Closes a handle. */
int xfer_remote_close(struct xfer_link *link, const uint8_t *handle, size_t handle_size);

/* Removes a file of the server. */
int xfer_remote_remove(struct xfer_link *link, const char *path);

/* Removes an empty directory of the server. */
int xfer_remote_rmdir(struct xfer_link *link, const char *path);

/* Gives a file or directory of the server a new name. */
int xfer_remote_rename(struct xfer_link *link, const char *old_path, const char *new_path);

/* Makes a symbolic link on the server at link_path that says target. */
int xfer_remote_symlink(struct xfer_link *link, const char *target, const char *link_path);

/*
 * Lists every entry of a directory, "." and ".." among them, into an
 * empty list.  Returns 0, E2BIG (too many) or another errno value.
 */
int xfer_remote_list(struct xfer_link *link, const char *path, struct xfer_list *list);

/*
 * Finds the paths that pattern names: the path itself when it is there,
 * or else each component with "*", "?" or "[" matched against its
 * directory (a leading "." only by a "."; "\" quotes).  The matches are
 * sorted.  Returns 0 with at least one match, ENOENT for none, or another
 * errno value.
 */
int xfer_remote_match(struct xfer_link *link, const char *pattern, struct xfer_list *list);

/* The same, but a pattern with wildcards is matched even when a name is written so. */
int xfer_remote_glob(struct xfer_link *link, const char *pattern, struct xfer_list *list);

/*
 * Turns the status of a reply into an errno value (0 for SSH_FX_OK) and
 * keeps its text.  A reply of another kind is EPROTO.
 */
int xfer_remote_status(struct xfer_link *link, const struct sftp_client_reply *reply);

/* Returns the server's text for the failure error on link, when there is one worth showing. */
const uint8_t *xfer_remote_detail(struct xfer_link *link, int error, size_t *size);

#endif
