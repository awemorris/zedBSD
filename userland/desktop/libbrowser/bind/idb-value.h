/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * An IndexedDB value's bytes (storage/indexed-value.h) from a structured
 * clone tape (bind/remote.c) and back.
 *
 * A stored value holds no message port, ImageBitmap or OffscreenCanvas: a
 * tape with one is refused, and the caller reports it as a DataCloneError.
 */

#ifndef KEILAND_BROWSER_BIND_IDB_VALUE_H
#define KEILAND_BROWSER_BIND_IDB_VALUE_H

#include "base/base.h"
#include "bind/bind.h"

#include <stddef.h>

int bind_idb_value_write(const struct bind_tape *tape, struct wb_buffer *out);
int bind_idb_value_read(const unsigned char *bytes, size_t length, struct bind_tape *tape);

#endif
