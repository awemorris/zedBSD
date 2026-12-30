/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <errno.h>
#include <string.h>

#include "smb-wire.h"

uint16_t smb_get16(const uint8_t *bytes) { (void)bytes; return 0; }
uint32_t smb_get32(const uint8_t *bytes) { (void)bytes; return 0; }
uint64_t smb_get64(const uint8_t *bytes) { (void)bytes; return 0; }
void smb_put16(uint8_t *bytes, uint16_t value) { (void)bytes; (void)value; }
void smb_put32(uint8_t *bytes, uint32_t value) { (void)bytes; (void)value; }
void smb_put64(uint8_t *bytes, uint64_t value) { (void)bytes; (void)value; }
void smb_header_write(uint8_t *message, const struct smb_header *header) { (void)header; memset(message, 0, SMB_HEADER_SIZE); }
int smb_header_read(const uint8_t *message, size_t size, struct smb_header *header) { (void)message; (void)size; memset(header, 0, sizeof(*header)); return EINVAL; }
int smb_wire_body(const uint8_t *message, size_t size, uint16_t structure_size, size_t fixed, const uint8_t **body) { (void)size; (void)structure_size; (void)fixed; *body = message; return EINVAL; }
int smb_wire_slice(const uint8_t *message, size_t size, uint64_t offset, uint64_t length, size_t minimum, const uint8_t **bytes) { (void)message; (void)size; (void)offset; (void)length; (void)minimum; *bytes = NULL; return EINVAL; }
