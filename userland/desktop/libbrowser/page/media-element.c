/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The state machine of a media element (HTMLMediaElement): the load
 * algorithm, the choice of a resource, the network and ready states, the
 * events, play and pause, the seek and the errors.
 *
 * Not written yet: the page's media (media.c) still plays an element on
 * its own.
 */

#include "page/page.h"
