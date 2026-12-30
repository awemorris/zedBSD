/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mounted file systems as the desktop told them:
 * a walk over a copy of the last answer, which main.c puts in place.
 */
#ifndef FM_MOUNTS_H
#define FM_MOUNTS_H

#include <stddef.h>

struct fm_mounts;
struct kl_machine_mount;

/* One current mount record borrows strings until the next iterator read or final close. */
struct fm_mount {
	const char *path;
	const char *type;
};

/* Open publishes an owned iterator on success zero; failure returns a positive errno unchanged. */
int fm_mounts_open(struct fm_mounts **mounts);
/* Next returns one record, zero at end, or -1/errno; refusal/end leaves the record unchanged. */
int fm_mounts_next(struct fm_mounts *mounts, struct fm_mount *mount);
/* Close tolerates NULL and retires only this iterator's native ownership. */
void fm_mounts_close(struct fm_mounts *mounts);
/* Puts the desktop's last answer (libkeiland's kl_system_machine_mounts) in place of the mounts known. */
void fm_mounts_set(const struct kl_machine_mount *list, size_t count);
/* Updates known cloud mount prefixes so Trash skips scanning or creating .Trash-$uid on them. */
void fm_mounts_set_cloud(const char *const *paths, size_t count);
/* Reports whether path equals or lies inside a known cloud mount prefix. */
int fm_mounts_is_cloud(const char *path);
/* Writes the path of the mount (never the root) that holds a path, or "" when the computer's own disk does; asks no file system. */
void fm_mounts_of(const char *path, char *mount, size_t size);
/*
 * Tells whether asking about a path may wait for another machine or a
 * program: a mount of such a kind or a cloud drive holds it, or the desktop
 * has not told the mounts yet.  Asks no file system.
 */
int fm_mounts_served(const char *path);
/* Tells whether a move between two paths stays on one file system: 1 or 0, or -1 when only the file system can tell (both on this computer, or no mounts told yet). */
int fm_mounts_same(const char *first, const char *second);
/* Tells once whether a walk found the mounts old and wants a new reading (main.c asks the desktop). */
int fm_mounts_wanted(void);

#endif
