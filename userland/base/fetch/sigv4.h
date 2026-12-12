/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * AWS Signature Version 4 for the fetch program.
 *
 * It signs one request with the Authorization header (AWS "Signature Version
 * 4 signing process", and for S3 "Authenticating Requests: Using the
 * Authorization Header (AWS Signature Version 4)").  The signed headers are
 * host, x-amz-content-sha256, x-amz-date and, with a session token,
 * x-amz-security-token.  The hash is SHA-256 (RFC 6234) and the keyed hash
 * HMAC (RFC 2104), both from the TLS library's EVP and HMAC interfaces.
 */

#ifndef FETCH_SIGV4_H
#define FETCH_SIGV4_H

#include <time.h>

/* The size of a SHA-256 value written in hexadecimal, with its terminator. */
#define SIGV4_HASH_SIZE		65U

/* The size of the date a request is stamped with (YYYYMMDDTHHMMSSZ), with its terminator. */
#define SIGV4_DATE_SIZE		17U

/* The size of the Authorization field's value, with its terminator. */
#define SIGV4_AUTHORIZATION_SIZE	1024U

/* The SHA-256 of an empty body, which a request without a body is signed with. */
#define SIGV4_EMPTY_HASH	"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"

/*
 * One request to be signed.  The strings belong to the caller and only
 * need to live through the call.  host is the value of the Host field as it
 * is sent, and target the request target as it is sent (the path, with its
 * query when there is one).
 */
struct sigv4_request {
	const char *method;
	const char *host;
	const char *target;
	const char *service;
	const char *region;
	const char *access_key;
	const char *secret_key;
	const char *session_token;
	const char *payload_hash;
	time_t now;
};

/*
 * What a signature adds to a request: the stamp of its x-amz-date field and
 * the value of its Authorization field.
 */
struct sigv4_signature {
	char date[SIGV4_DATE_SIZE];
	char authorization[SIGV4_AUTHORIZATION_SIZE];
};

int sigv4_sign(const struct sigv4_request *request, struct sigv4_signature *signature);
int sigv4_payload_hash(int fd, char hex[SIGV4_HASH_SIZE], unsigned long long *size);
int sigv4_valid_region(const char *region);
int sigv4_valid_value(const char *value);

#endif
