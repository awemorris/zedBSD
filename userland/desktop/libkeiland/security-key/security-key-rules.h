/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure rules of a request of the security keys and of its answer
 * (security-key-rules.c): what an application may ask, how a long name is
 * cut, and the attestation object made of a registration's parts.  Every
 * system's side of the keys uses them, and the host tests run them alone.
 */

#ifndef KEIUI_SECURITY_KEY_RULES_H
#define KEIUI_SECURITY_KEY_RULES_H

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>

/* A run of bytes the library keeps for an answer. */
struct keiui_key_bytes {
	unsigned char *data;
	size_t size;
};

int keiui_key_request_take(const struct kl_security_key_request *given, struct kl_security_key_request *request);
int keiui_key_request_valid(const struct kl_security_key_request *request);
size_t keiui_key_name_length(const char *name);
int keiui_key_attestation_object(const char *format, const struct keiui_key_bytes *statement, const struct keiui_key_bytes *data, struct keiui_key_bytes *object);

#endif
