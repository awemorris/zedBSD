/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The operating system's part of shared images (share.h): the descriptors that
 * name their memory, copied and closed.  share-fd-posix.c is the one of the
 * POSIX systems and share-fd-win32.c that of Windows, which has none.
 */

#ifndef KEILAND_BROWSER_GPU_SHARE_FD_H
#define KEILAND_BROWSER_GPU_SHARE_FD_H

/* A copy of a descriptor that no child program keeps (0 or an errno value), and a descriptor's closing (nothing for -1). */
int gpu_share_duplicate(int descriptor, int *duplicate);
void gpu_share_discard(int descriptor);

#endif
