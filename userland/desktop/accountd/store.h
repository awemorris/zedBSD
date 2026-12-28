/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * accountd's store process: the clients' socket, the users' files and the
 * machine key.  The clients speak the protocol of protocol.h.
 */

#ifndef ACCOUNTD_STORE_H
#define ACCOUNTD_STORE_H

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Serves the clients of the listening socket until the process is told to
 * end.  channel leads to the parent of the network workers, users is the
 * directory of the users' files, key the 32 bytes of the machine key, which
 * the caller keeps while the store runs.
 */
void ac_store_run(int listener, int channel, int users, const unsigned char *key);

#ifdef __cplusplus
}
#endif

#endif
