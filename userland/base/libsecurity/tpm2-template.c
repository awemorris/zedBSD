/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libsecurity's two keys (tpm2.h): their templates, their public parts taken
 * apart and named, and the signatures.  Nothing here touches a device.
 *
 * A public part is accepted only when every byte in front of its point is the
 * template's, so a key with other attributes, algorithms or a policy never
 * passes, and the name is computed from the bytes the chip sent.
 */

#include "userland/base/libsecurity/tpm2.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

/*
 * The algorithms and the curve of the templates and the signatures.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, sections 6.3 and
 * 6.4.
 */
#define ALG_AES			0x0006U
#define ALG_SHA256		0x000bU
#define ALG_NULL		0x0010U
#define ALG_ECDSA		0x0018U
#define ALG_ECC			0x0023U
#define ALG_CFB			0x0043U
#define ECC_NIST_P256		0x0003U

/* The parent's symmetric cipher takes a key of 128 bits. */
#define PARENT_AES_BITS		128U

/*
 * The attributes of the two keys (tpm2.h names them).
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, section 8.3.
 */
#define PARENT_ATTRIBUTES	0x00030472U
#define KEY_ATTRIBUTES		0x00040072U

/* The longest TPMT_PUBLIC of either template, both coordinates full. */
#define AREA_MAX		96U

/*
 * The DER tags of the signature's form.
 *
 * Procedure referenced: RFC 3279, section 2.2.3 (Ecdsa-Sig-Value).
 */
#define DER_INTEGER		0x02U
#define DER_SEQUENCE		0x30U

/* The longest DER form: a sequence of two integers of 33 bytes, each with its tag and length. */
#define DER_SIGNATURE_MAX	72U

static int template_write_fields(struct tpm2_writer *writer, int template_kind);
static void pad_number(uint8_t *out, const uint8_t *number, size_t size);
static size_t der_integer(uint8_t *out, const uint8_t *number);

/*
 * Writes a key's template.
 */
void
tpm2_template_write(
	struct tpm2_writer *writer,
	int template_kind)
{
	/* The parent's point is 32 zero bytes for each coordinate. */
	static const uint8_t zeros[PK_P256_SIZE];
	struct tpm2_writer area;
	uint8_t data[AREA_MAX];
	int error;

	/* The TPMT_PUBLIC is written aside, to be written as a sized buffer. */
	area.data = data;
	area.capacity = sizeof(data);
	area.size = 0U;
	area.error = 0;

	/* The fields up to the point. */
	error = template_write_fields(&area, template_kind);
	if (error != 0) {
		writer->error = error;
		return;
	}

	/* The point: the parent's zeros, or nothing for the signing key. */
	if (template_kind == TPM2_TEMPLATE_PARENT) {
		tpm2_write_sized(&area, zeros, sizeof(zeros));
		tpm2_write_sized(&area, zeros, sizeof(zeros));
	} else {
		tpm2_write_sized(&area, NULL, 0U);
		tpm2_write_sized(&area, NULL, 0U);
	}

	/* A template that did not fit writes nothing. */
	if (area.error != 0) {
		writer->error = area.error;
		return;
	}

	/* The whole TPM2B_PUBLIC. */
	tpm2_write_sized(writer, data, area.size);
}

/*
 * Takes a key's public part apart and computes its name.
 */
int
tpm2_public_read(
	const uint8_t *bytes,
	size_t size,
	int template_kind,
	struct tpm2_public *result)
{
	struct tpm2_public found;
	struct tpm2_writer expected;
	struct tpm2_reader outer;
	struct tpm2_reader point;
	struct pk_crypto_part part;
	uint8_t fields[AREA_MAX];
	const uint8_t *area;
	const uint8_t *x;
	const uint8_t *y;
	size_t area_size;
	size_t x_size;
	size_t y_size;
	int different;
	int on_curve;
	int error;

	/* The template's fields in front of the point. */
	expected.data = fields;
	expected.capacity = sizeof(fields);
	expected.size = 0U;
	expected.error = 0;
	error = template_write_fields(&expected, template_kind);
	if (error != 0)
		return error;

	/* Longer than any public part that is kept. */
	if (size > TPM2_PUBLIC_MAX)
		return EBADMSG;

	/* A TPM2B_PUBLIC that fills the bytes and no more. */
	outer.data = bytes;
	outer.size = size;
	outer.offset = 0U;
	outer.error = 0;
	area = tpm2_read_sized(&outer, TPM2_PUBLIC_MAX, &area_size);
	if (outer.error != 0)
		return EBADMSG;
	if (outer.offset != size)
		return EBADMSG;

	/* Every field but the point is the template's. */
	if (area_size < expected.size)
		return EBADMSG;
	different = memcmp(area, fields, expected.size);
	if (different != 0)
		return EBADMSG;

	/* The point: two coordinates of at most 32 bytes, and nothing behind them. */
	point.data = area;
	point.size = area_size;
	point.offset = expected.size;
	point.error = 0;
	x = tpm2_read_sized(&point, PK_P256_SIZE, &x_size);
	y = tpm2_read_sized(&point, PK_P256_SIZE, &y_size);
	if (point.error != 0)
		return EBADMSG;
	if (point.offset != area_size)
		return EBADMSG;

	/* The whole as it came, and the coordinates filled to 32 bytes. */
	memset(&found, 0, sizeof(found));
	memcpy(found.bytes, bytes, size);
	found.size = size;
	pad_number(found.x, x, x_size);
	pad_number(found.y, y, y_size);

	/* A point off the curve is not a key. */
	on_curve = pk_crypto_p256_valid(found.x, found.y);
	if (!on_curve)
		return EBADMSG;

	/* The name: the hash's algorithm and the hash of the TPMT_PUBLIC as it came. */
	found.name[0] = (uint8_t)(ALG_SHA256 >> 8);
	found.name[1] = (uint8_t)ALG_SHA256;
	part.data = area;
	part.size = area_size;
	error = pk_crypto_sha256(&part, 1U, found.name + 2U);
	if (error != 0)
		return error;

	/* Succeeded: the result is written last, so bytes may lie inside it. */
	*result = found;
	return 0;
}

/*
 * Reads a signature.
 */
int
tpm2_signature_read(
	struct tpm2_reader *reader,
	struct tpm2_signature *signature)
{
	const uint8_t *r;
	const uint8_t *s;
	uint16_t scheme;
	uint16_t hash;
	size_t r_size;
	size_t s_size;

	/* The TPMT_SIGNATURE of an ECC key: scheme, hash, r and s. */
	scheme = tpm2_read_u16(reader);
	hash = tpm2_read_u16(reader);
	r = tpm2_read_sized(reader, PK_P256_SIZE, &r_size);
	s = tpm2_read_sized(reader, PK_P256_SIZE, &s_size);
	if (reader->error != 0)
		return EBADMSG;

	/* Only the scheme the signing key was made for. */
	if (scheme != ALG_ECDSA || hash != ALG_SHA256) {
		reader->error = EBADMSG;
		return EBADMSG;
	}

	/* Succeeded: both numbers filled to 32 bytes. */
	pad_number(signature->r, r, r_size);
	pad_number(signature->s, s, s_size);
	return 0;
}

/*
 * Checks a signature of a hash under a key.
 */
int
tpm2_signature_check(
	const struct tpm2_public *key,
	const uint8_t *hash,
	const struct tpm2_signature *signature)
{
	uint8_t der[DER_SIGNATURE_MAX];
	size_t size;
	int error;

	/* The two numbers, behind the room for the sequence's tag and length. */
	size = 2U;
	size += der_integer(der + size, signature->r);
	size += der_integer(der + size, signature->s);

	/* The sequence around them; its length is below 128, one byte. */
	der[0] = DER_SEQUENCE;
	der[1] = (uint8_t)(size - 2U);

	/* The check against the hash the caller made. */
	error = pk_crypto_p256_verify(key->x, key->y, hash, der, size);

	return error;
}

/* Writes a template's fields in front of the point; EINVAL for an unknown kind. */
static int
template_write_fields(
	struct tpm2_writer *writer,
	int template_kind)
{
	uint32_t attributes;

	/* Which of the two keys. */
	if (template_kind == TPM2_TEMPLATE_PARENT)
		attributes = PARENT_ATTRIBUTES;
	else if (template_kind == TPM2_TEMPLATE_KEY)
		attributes = KEY_ATTRIBUTES;
	else
		return EINVAL;

	/* Type, name algorithm, attributes and an empty policy. */
	tpm2_write_u16(writer, ALG_ECC);
	tpm2_write_u16(writer, ALG_SHA256);
	tpm2_write_u32(writer, attributes);
	tpm2_write_sized(writer, NULL, 0U);

	/* The parent protects its children with AES-128-CFB; the signing key protects none. */
	if (template_kind == TPM2_TEMPLATE_PARENT) {
		tpm2_write_u16(writer, ALG_AES);
		tpm2_write_u16(writer, PARENT_AES_BITS);
		tpm2_write_u16(writer, ALG_CFB);
	} else {
		tpm2_write_u16(writer, ALG_NULL);
	}

	/* The parent has no scheme; the signing key signs with ECDSA and SHA-256. */
	if (template_kind == TPM2_TEMPLATE_PARENT) {
		tpm2_write_u16(writer, ALG_NULL);
	} else {
		tpm2_write_u16(writer, ALG_ECDSA);
		tpm2_write_u16(writer, ALG_SHA256);
	}

	/* The curve, and no key derivation. */
	tpm2_write_u16(writer, ECC_NIST_P256);
	tpm2_write_u16(writer, ALG_NULL);

	/* Written; the writer keeps a buffer that was too small. */
	return 0;
}

/* Puts a number of at most 32 bytes into 32, zeros on the left. */
static void
pad_number(
	uint8_t *out,
	const uint8_t *number,
	size_t size)
{
	/* Zeros, then the number at the right. */
	memset(out, 0, PK_P256_SIZE);
	if (size != 0U)
		memcpy(out + (PK_P256_SIZE - size), number, size);
}

/* Writes a number of 32 bytes as a DER INTEGER and gives the bytes written. */
static size_t
der_integer(
	uint8_t *out,
	const uint8_t *number)
{
	size_t skip;
	size_t length;
	size_t size;

	/* DER drops leading zeros but keeps one byte of a zero. */
	for (skip = 0U; skip < PK_P256_SIZE - 1U; skip++) {
		if (number[skip] != 0U)
			break;
	}
	length = PK_P256_SIZE - skip;

	/* A set top bit would read as negative, so a zero goes in front. */
	size = 2U;
	if ((number[skip] & 0x80U) != 0U) {
		out[size] = 0U;
		size++;
	}

	/* The tag, the length of what follows, and the number. */
	memcpy(out + size, number + skip, length);
	size += length;
	out[0] = DER_INTEGER;
	out[1] = (uint8_t)(size - 2U);

	/* The whole integer's size. */
	return size;
}
