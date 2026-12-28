/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The two files of the Remote Desktop program, in one folder: the saved
 * connections (rdp-hosts) and the remembered server certificates
 * (rdp-known-hosts).  Neither holds a password.
 *
 * A missing file reads as empty.  Any other failure to read it is an error, so
 * a server whose certificate is remembered is never taken for a new one.
 */

#ifndef RDP_STORE_H
#define RDP_STORE_H

#include "apps/terminal/common/rdp-hosts.h"

#include <stddef.h>
#include <stdint.h>

/* The room of the folder's path. */
#define RDP_STORE_PATH	1024U

/* Makes the folder $HOME/.config/keiland (0700) when missing and gives its path; ENOENT without HOME. */
int rdp_store_folder(char *path, size_t size);

/* Reads and writes the saved connections; a list that dropped blocks is not written (E2BIG). */
int rdp_store_hosts_load(const char *folder, struct rdp_host_list *list);
int rdp_store_hosts_save(const char *folder, const struct rdp_host_list *list);

/* Reads ("" when the server is not remembered) and writes a server's certificate fingerprint. */
int rdp_store_known_load(const char *folder, const char *host, uint16_t port, char *fingerprint, size_t size);
int rdp_store_known_save(const char *folder, const char *host, uint16_t port, const char *fingerprint);

#endif
