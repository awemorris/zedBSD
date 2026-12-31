/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pictures of the user's own that the Wallpaper page keeps
 * (wallpaper-own.c): the folder they are copied into, and the copying of a
 * chosen one, so that moving or removing the original leaves the wallpaper
 * as it is.
 */

#ifndef SE_WALLPAPER_OWN_H
#define SE_WALLPAPER_OWN_H

#include <stddef.h>

int se_wallpaper_own_folder(char *path, size_t size);
int se_wallpaper_own_keep(const char *from, char *kept, size_t size);

#endif
