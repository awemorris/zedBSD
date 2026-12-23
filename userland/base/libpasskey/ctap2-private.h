/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of libpasskey's CTAP2 (ctap2.c) that the commands in other files
 * of the library use: a command sent and its answer read, the pieces of a
 * request and of an answer.  Inside the library, but for the touch asked of a
 * key before its PIN, which the compositor's security key engine uses too.
 */

#ifndef LIBPASSKEY_CTAP2_PRIVATE_H
#define LIBPASSKEY_CTAP2_PRIVATE_H

#include <stddef.h>
#include <stdint.h>

#include "cbor.h"
#include "ctap2.h"

int pk_ctap2_call(struct pk_device *device, uint8_t command, const struct pk_cbor_writer *request, uint8_t *reply, size_t capacity, struct pk_cbor_reader *answer);
int pk_ctap2_read_map(struct pk_cbor_reader *answer, uint64_t *count);
int pk_ctap2_read_key(struct pk_cbor_reader *answer, uint64_t *key);
int pk_ctap2_text_is(const struct pk_cbor_item *item, const char *text);
void pk_ctap2_copy_text(const struct pk_cbor_item *item, char *text, size_t size);
void pk_ctap2_put_descriptor(struct pk_cbor_writer *request, const uint8_t *id, size_t id_size);
int pk_ctap2_read_descriptor(struct pk_cbor_reader *answer, uint8_t *id, size_t capacity, size_t *id_size);
int pk_ctap2_read_user(struct pk_cbor_reader *answer, char *name, char *display_name, uint8_t *handle, size_t *handle_size);
int pk_ctap2_select_by_pin(struct pk_device *device, unsigned protocol);

#endif
