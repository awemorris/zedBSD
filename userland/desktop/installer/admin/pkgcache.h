/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The package cache of the new root, cleaned once the default packages
 * are installed.  sysinst keeps what it downloads (the INDEX and each package
 * file) in ROOT/var/pkg/cache/ARCH/; the installed files do not need them,
 * and a package file such as Chromium's takes about 200 MiB of the new
 * root, so the helper unlinks them when sysinst is done.  Only the regular
 * files directly in a directory of the cache are unlinked; the
 * directories stay, as sysinst makes them again when it needs them.
 */

#ifndef USERLAND_DESKTOP_INSTALLER_ADMIN_PKGCACHE_H
#define USERLAND_DESKTOP_INSTALLER_ADMIN_PKGCACHE_H

/* The most directories of the cache (one an architecture) and the most entries of one that are looked at. */
#define PKGCACHE_DIRECTORIES_MAX	16U
#define PKGCACHE_ENTRIES_MAX		1024U

/* The most times a directory is read again after names were unlinked from it. */
#define PKGCACHE_PASSES_MAX		8U

int pkgcache_clean(const char *cache, unsigned *removed);

#endif
