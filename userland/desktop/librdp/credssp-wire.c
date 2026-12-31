/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * CredSSP (MS-CSSP) ASN.1 DER helpers, TSRequest and TSCredentials codecs,
 * SPNEGO NTLM wrapping, X.509 SubjectPublicKey extraction, and SHA-256
 * binding hash over libcrypto EVP.
 */

#include "rdp-internal.h"

#include <crypto/crypto.h>
#include <crypto/evp.h>

#include <string.h>

/* CredSSP v5/v6 binding hash magic strings (MS-CSSP 3.1.5, NUL included). */
static const char CSSP_CS_MAGIC[] = "CredSSP Client-To-Server Binding Hash";
static const char CSSP_SC_MAGIC[] = "CredSSP Server-To-Client Binding Hash";

/* NTLMSSP mechanism OID 1.3.6.1.4.1.311.2.2.10 in DER content bytes. */
static const uint8_t NTLM_OID[10] = {
	0x2BU, 0x06U, 0x01U, 0x04U, 0x01U, 0x82U, 0x37U, 0x02U, 0x02U, 0x0AU
};

/*
 * X.509 signature algorithm OID to RFC 5929 section 4.1 digest mapping.
 *
 * Digest selector values: 256 = SHA-256 (also used for MD5 and SHA-1
 * signatures per RFC 5929 section 4.1), 384 = SHA-384, 512 = SHA-512.
 */
struct sig_oid_entry {
	uint8_t oid[10];
	size_t oid_len;
	unsigned digest_bits;
};

/* Signature OIDs recognized for tls-server-end-point channel bindings. */
static const struct sig_oid_entry CERT_SIG_OIDS[] = {
	/* md5WithRSAEncryption: 1.2.840.113549.1.1.4 */
	{ { 0x2AU, 0x86U, 0x48U, 0x86U, 0xF7U, 0x0DU, 0x01U, 0x01U, 0x04U }, 9U, 256U },
	/* sha1WithRSAEncryption: 1.2.840.113549.1.1.5 */
	{ { 0x2AU, 0x86U, 0x48U, 0x86U, 0xF7U, 0x0DU, 0x01U, 0x01U, 0x05U }, 9U, 256U },
	/* sha256WithRSAEncryption: 1.2.840.113549.1.1.11 */
	{ { 0x2AU, 0x86U, 0x48U, 0x86U, 0xF7U, 0x0DU, 0x01U, 0x01U, 0x0BU }, 9U, 256U },
	/* sha384WithRSAEncryption: 1.2.840.113549.1.1.12 */
	{ { 0x2AU, 0x86U, 0x48U, 0x86U, 0xF7U, 0x0DU, 0x01U, 0x01U, 0x0CU }, 9U, 384U },
	/* sha512WithRSAEncryption: 1.2.840.113549.1.1.13 */
	{ { 0x2AU, 0x86U, 0x48U, 0x86U, 0xF7U, 0x0DU, 0x01U, 0x01U, 0x0DU }, 9U, 512U },
	/* ecdsa-with-SHA1: 1.2.840.10045.4.1 */
	{ { 0x2AU, 0x86U, 0x48U, 0xCEU, 0x3DU, 0x04U, 0x01U }, 7U, 256U },
	/* ecdsa-with-SHA256: 1.2.840.10045.4.3.2 */
	{ { 0x2AU, 0x86U, 0x48U, 0xCEU, 0x3DU, 0x04U, 0x03U, 0x02U }, 8U, 256U },
	/* ecdsa-with-SHA384: 1.2.840.10045.4.3.3 */
	{ { 0x2AU, 0x86U, 0x48U, 0xCEU, 0x3DU, 0x04U, 0x03U, 0x03U }, 8U, 384U },
	/* ecdsa-with-SHA512: 1.2.840.10045.4.3.4 */
	{ { 0x2AU, 0x86U, 0x48U, 0xCEU, 0x3DU, 0x04U, 0x03U, 0x04U }, 8U, 512U },
	/* dsa-with-sha1: 1.2.840.10040.4.3 */
	{ { 0x2AU, 0x86U, 0x48U, 0xCEU, 0x38U, 0x04U, 0x03U }, 7U, 256U },
	/* dsa-with-sha256: 2.16.840.1.101.3.4.3.2 */
	{ { 0x60U, 0x86U, 0x48U, 0x01U, 0x65U, 0x03U, 0x04U, 0x03U, 0x02U }, 9U, 256U }
};

/* Prefix of RFC 5929 tls-server-end-point application data (21 bytes, no NUL). */
static const uint8_t CB_ENDPOINT_PREFIX[21] = {
	't', 'l', 's', '-', 's', 'e', 'r', 'v', 'e', 'r', '-',
	'e', 'n', 'd', '-', 'p', 'o', 'i', 'n', 't', ':'
};

static uint64_t rotr64(uint64_t x, unsigned n);
static void sha384_compress(uint64_t state[8], const uint8_t block[128]);
static void sha384_digest(const uint8_t *data, size_t len, uint8_t out[48]);
static unsigned lookup_sig_digest_bits(const uint8_t *oid, size_t oid_len);
static int der_read_len(struct rdp_reader *r, size_t *out_len);
static int der_read_tlv(struct rdp_reader *r, uint8_t expected_tag, const uint8_t **val, size_t *val_len);
static int der_read_any(struct rdp_reader *r, uint8_t *out_tag, const uint8_t **val, size_t *val_len);
static int der_read_u32(const uint8_t *val, size_t val_len, int allow_signed, uint32_t *out_val);
static int der_append_len(struct rdp_buf *out, size_t len);
static int der_append_tlv(struct rdp_buf *out, uint8_t tag, const uint8_t *val, size_t len);
static int der_append_int_u32(struct rdp_buf *out, uint32_t v);

/*
 * Checks if a complete DER SEQUENCE PDU is buffered and returns its total byte length.
 *
 * Returns 1 when complete (writing *out_pdu_len), 0 when more bytes are needed,
 * or a negative error code on malformed framing.
 */
int
rdp_credssp_pdu_len(
	const uint8_t *data,
	size_t len,
	size_t *out_pdu_len)
{
	size_t hdr_len;
	size_t body_len;
	size_t nbytes;
	size_t i;

	/* Rejects missing output pointer or data pointer with nonzero length. */
	if (out_pdu_len == NULL || (data == NULL && len > 0U))
		return RDP_ERR_INVAL;

	/* Waits until the tag and first length octet have arrived. */
	if (len < 2U)
		return 0;

	/* Rejects frames that do not begin with an ASN.1 SEQUENCE tag. */
	if (data[0] != 0x30U)
		return RDP_ERR_PROTO;

	/* Decodes the definite short-form or 1..3-byte long-form length. */
	body_len = 0U;
	if ((data[1] & 0x80U) == 0U) {
		hdr_len = 2U;
		body_len = (size_t)data[1];
	} else {
		nbytes = (size_t)(data[1] & 0x7FU);
		if (nbytes == 0U || nbytes > 3U)
			return RDP_ERR_PROTO;

		/* Waits until the length octets have arrived. */
		hdr_len = 2U + nbytes;
		if (len < hdr_len)
			return 0;

		/* Joins the length octets, most significant first. */
		for (i = 0U; i < nbytes; i++)
			body_len = (body_len << 8) | (size_t)data[2U + i];
	}

	/* Rejects declared lengths exceeding RDP_CREDSSP_PDU_MAX before buffering the body. */
	if (body_len > RDP_CREDSSP_PDU_MAX - hdr_len)
		return RDP_ERR_PROTO;

	/* Waits until the full body is present in the buffer. */
	if (len - hdr_len < body_len)
		return 0;

	/* Gives the length of the whole PDU. */
	*out_pdu_len = hdr_len + body_len;

	/* Succeeded: one complete DER SEQUENCE PDU is buffered. */
	return 1;
}

/*
 * Extracts the leaf subjectPublicKey BIT STRING payload from a DER X.509 certificate.
 */
int
rdp_credssp_extract_pubkey(
	const uint8_t *cert_der,
	size_t cert_len,
	const uint8_t **out_pk,
	size_t *out_pk_len)
{
	struct rdp_reader r;
	struct rdp_reader tr;
	struct rdp_reader spki;
	const uint8_t *cert_body;
	const uint8_t *tbs;
	const uint8_t *val;
	const uint8_t *spki_val;
	const uint8_t *bits;
	size_t cert_blen;
	size_t tbs_len;
	size_t vlen;
	size_t spki_len;
	size_t bits_len;
	uint8_t tag;
	uint8_t field;
	size_t rest;
	int error;

	/* Validates input pointers and non-empty certificate encoding. */
	if (cert_der == NULL || cert_len == 0U || out_pk == NULL || out_pk_len == NULL)
		return RDP_ERR_INVAL;

	/* Unwraps the outer Certificate SEQUENCE and TBSCertificate SEQUENCE. */
	rdp_reader_init(&r, cert_der, cert_len);
	error = der_read_any(&r, &tag, &cert_body, &cert_blen);
	if (error != RDP_OK || tag != 0x30U)
		return RDP_ERR_PROTO;

	/* Looks inside the Certificate. */
	rdp_reader_init(&r, cert_body, cert_blen);
	error = der_read_any(&r, &tag, &tbs, &tbs_len);
	if (error != RDP_OK || tag != 0x30U)
		return RDP_ERR_PROTO;

	/* Looks inside the TBSCertificate. */
	rdp_reader_init(&tr, tbs, tbs_len);

	/* Skips optional explicit [0] version when present. */
	rest = rdp_reader_rem(&tr);
	if (rest > 0U && tr.data[tr.pos] == 0xA0U) {
		error = der_read_any(&tr, &tag, &val, &vlen);
		if (error != RDP_OK)
			return error;
	}

	/* Skips serialNumber, signature, issuer, validity, and subject. */
	for (field = 0U; field < 5U; field++) {
		error = der_read_any(&tr, &tag, &val, &vlen);
		if (error != RDP_OK)
			return error;
	}

	/* Reads SubjectPublicKeyInfo SEQUENCE, skips AlgorithmIdentifier, and extracts the BIT STRING. */
	error = der_read_any(&tr, &tag, &spki_val, &spki_len);
	if (error != RDP_OK || tag != 0x30U)
		return RDP_ERR_PROTO;

	/* Looks inside SubjectPublicKeyInfo. */
	rdp_reader_init(&spki, spki_val, spki_len);
	error = der_read_any(&spki, &tag, &val, &vlen);
	if (error != RDP_OK || tag != 0x30U)
		return RDP_ERR_PROTO;

	/* Reads the BIT STRING of the key. */
	error = der_read_any(&spki, &tag, &bits, &bits_len);
	if (error != RDP_OK || tag != 0x03U || bits_len < 2U || bits[0] != 0x00U)
		return RDP_ERR_PROTO;

	/* Strips the leading unused-bits octet from the BIT STRING payload. */
	*out_pk = bits + 1U;
	*out_pk_len = bits_len - 1U;

	/* Succeeded: subjectPublicKey bytes located. */
	return RDP_OK;
}

/*
 * Extracts a raw NTLMSSP token from a SPNEGO wrapper or passes raw NTLMSSP through.
 */
int
rdp_spnego_unwrap_ntlm(
	const uint8_t *spnego,
	size_t len,
	const uint8_t **out_ntlm,
	size_t *out_len)
{
	struct rdp_reader r;
	struct rdp_reader ir;
	struct rdp_reader or_cur;
	uint8_t tag;
	const uint8_t *val;
	const uint8_t *inner;
	size_t vlen;
	size_t ilen;
	size_t rest;
	int differs;
	int found;
	int error;

	/* Validates arguments and enforces the token size ceiling. */
	if (spnego == NULL || out_ntlm == NULL || out_len == NULL)
		return RDP_ERR_INVAL;

	/* A token over the ceiling is refused. */
	if (len > RDP_CREDSSP_TOKEN_MAX)
		return RDP_ERR_PROTO;

	/* Passes raw NTLMSSP tokens straight through when not SPNEGO-wrapped. */
	differs = 1;
	if (len >= 8U)
		differs = memcmp(spnego, "NTLMSSP\0", 8U);

	/* A raw token is the answer itself. */
	if (differs == 0) {
		*out_ntlm = spnego;
		*out_len = len;
		return RDP_OK;
	}

	/* Reads the outer GSS-API InitialContextToken or SPNEGO NegTokenInit/NegTokenResp. */
	rdp_reader_init(&r, spnego, len);
	error = der_read_any(&r, &tag, &val, &vlen);
	if (error != RDP_OK)
		return error;

	/* A GSS-API wrapper is opened first. */
	if (tag == 0x60U) {
		/* Unwraps GSS-API InitialContextToken: mechanism OID + [0] NegTokenInit. */
		rdp_reader_init(&r, val, vlen);
		error = der_read_any(&r, &tag, &inner, &ilen);
		if (error != RDP_OK || tag != 0x06U)
			return RDP_ERR_PROTO;

		/* Reads the NegTokenInit after the mechanism's OID. */
		error = der_read_any(&r, &tag, &val, &vlen);
		if (error != RDP_OK)
			return error;
	}

	/* Anything else is not a negotiation token. */
	if (tag != 0xA0U && tag != 0xA1U)
		return RDP_ERR_PROTO;

	/* Walks the NegTokenInit/NegTokenResp SEQUENCE to locate [2] mechToken/responseToken. */
	rdp_reader_init(&r, val, vlen);
	error = der_read_any(&r, &tag, &inner, &ilen);
	if (error != RDP_OK || tag != 0x30U)
		return RDP_ERR_PROTO;

	/* Reads the fields of the SEQUENCE one after another. */
	rdp_reader_init(&ir, inner, ilen);
	found = 0;
	rest = rdp_reader_rem(&ir);
	while (rest > 0U) {
		error = der_read_any(&ir, &tag, &val, &vlen);
		if (error != RDP_OK)
			return error;

		/* Looks for the token's field. */
		if (tag == 0xA2U) {
			rdp_reader_init(&or_cur, val, vlen);
			error = der_read_any(&or_cur, &tag, out_ntlm, out_len);
			if (error != RDP_OK || tag != 0x04U || *out_len > RDP_CREDSSP_TOKEN_MAX)
				return RDP_ERR_PROTO;

			/* The token is found. */
			found = 1;
			break;
		}

		/* Takes what is left for the next turn. */
		rest = rdp_reader_rem(&ir);
	}

	/* No token field was found in the SPNEGO envelope. */
	if (found == 0)
		return RDP_ERR_PROTO;

	/* Succeeded: the NTLM token is located. */
	return RDP_OK;
}

/*
 * Wraps an NTLM CHALLENGE message inside a SPNEGO NegTokenResp (accept-incomplete).
 */
int
rdp_spnego_wrap_challenge(
	struct rdp_buf *out,
	const uint8_t *ntlm,
	size_t ntlm_len)
{
	static const uint8_t enum_val[3] = { 0x0AU, 0x01U, 0x01U };
	struct rdp_buf seq;
	struct rdp_buf tmp;
	int error;

	/* Validates arguments and enforces the token size ceiling. */
	if (out == NULL || (ntlm == NULL && ntlm_len > 0U) || ntlm_len > RDP_CREDSSP_TOKEN_MAX)
		return RDP_ERR_INVAL;

	/* Initializes temporary encoding buffers. */
	rdp_buf_init(&seq);
	rdp_buf_init(&tmp);

	/* Appends [0] negState = accept-incomplete (1). */
	error = der_append_tlv(&seq, 0xA0U, enum_val, sizeof(enum_val));
	if (error != RDP_OK)
		goto fail;

	/* Appends [1] supportedMech = NTLMSSP OID. */
	error = der_append_tlv(&tmp, 0x06U, NTLM_OID, sizeof(NTLM_OID));
	if (error != RDP_OK)
		goto fail;

	/* Wraps the OID in [1]. */
	error = der_append_tlv(&seq, 0xA1U, tmp.data, tmp.len);
	if (error != RDP_OK)
		goto fail;

	/* Appends [2] responseToken = OCTET STRING(ntlm). */
	rdp_buf_clear(&tmp);
	error = der_append_tlv(&tmp, 0x04U, ntlm, ntlm_len);
	if (error != RDP_OK)
		goto fail;

	/* Wraps the token in [2]. */
	error = der_append_tlv(&seq, 0xA2U, tmp.data, tmp.len);
	if (error != RDP_OK)
		goto fail;

	/* Wraps the NegTokenResp SEQUENCE inside context tag [1]. */
	rdp_buf_clear(&tmp);
	error = der_append_tlv(&tmp, 0x30U, seq.data, seq.len);
	if (error != RDP_OK)
		goto fail;

	/* Wraps the whole in [1]. */
	error = der_append_tlv(out, 0xA1U, tmp.data, tmp.len);
	if (error != RDP_OK)
		goto fail;

	/* Releases temporary buffers and reports success. */
	rdp_buf_free(&seq);
	rdp_buf_free(&tmp);

	/* Succeeded: SPNEGO challenge token written to out. */
	return RDP_OK;

fail:
	rdp_buf_free(&seq);
	rdp_buf_free(&tmp);
	return error;
}

/*
 * Decodes a CredSSP TSRequest PDU into request (MS-CSSP 2.2.1).
 */
int
rdp_ts_request_decode(
	const uint8_t *data,
	size_t len,
	struct rdp_ts_request *request)
{
	struct rdp_reader r;
	struct rdp_reader sr;
	struct rdp_reader inner;
	struct rdp_reader n1;
	struct rdp_reader n2;
	const uint8_t *seq;
	const uint8_t *val;
	const uint8_t *s1;
	const uint8_t *s2;
	const uint8_t *iv;
	size_t slen;
	size_t vlen;
	size_t l1;
	size_t l2;
	size_t ilen;
	uint8_t tag;
	int has_version;
	size_t rest;
	int error;

	/* Validates arguments and enforces the maximum PDU length. */
	if (data == NULL || request == NULL)
		return RDP_ERR_INVAL;

	/* A PDU over the ceiling is refused. */
	if (len > RDP_CREDSSP_PDU_MAX)
		return RDP_ERR_PROTO;

	/* Clears output fields before decoding the outer SEQUENCE. */
	memset(request, 0, sizeof(*request));
	has_version = 0;
	rdp_reader_init(&r, data, len);
	error = der_read_any(&r, &tag, &seq, &slen);
	rest = rdp_reader_rem(&r);
	if (error != RDP_OK || tag != 0x30U || rest != 0U)
		return RDP_ERR_PROTO;

	/* Parses each context-tagged field inside the TSRequest SEQUENCE. */
	rdp_reader_init(&sr, seq, slen);
	rest = rdp_reader_rem(&sr);
	while (rest > 0U) {
		error = der_read_any(&sr, &tag, &val, &vlen);
		if (error != RDP_OK)
			return error;

		/* Picks the field by its tag. */
		if (tag == 0xA0U) {
			/* [0] version INTEGER. */
			rdp_reader_init(&inner, val, vlen);
			error = der_read_tlv(&inner, 0x02U, &iv, &ilen);
			rest = rdp_reader_rem(&inner);
			if (error != RDP_OK || rest != 0U)
				return RDP_ERR_PROTO;

			/* Takes the version's number. */
			error = der_read_u32(iv, ilen, 0, &request->version);
			if (error != RDP_OK)
				return error;

			/* The version has been seen. */
			has_version = 1;
		} else if (tag == 0xA1U) {
			/* [1] negoTokens ::= SEQUENCE OF SEQUENCE { [0] OCTET STRING }. */
			rdp_reader_init(&inner, val, vlen);
			error = der_read_tlv(&inner, 0x30U, &s1, &l1);
			rest = rdp_reader_rem(&inner);
			if (error != RDP_OK || rest != 0U)
				return RDP_ERR_PROTO;

			/* Looks inside the SEQUENCE OF. */
			rdp_reader_init(&n1, s1, l1);
			error = der_read_tlv(&n1, 0x30U, &s2, &l2);
			if (error != RDP_OK)
				return error;

			/* Looks inside the first entry. */
			rdp_reader_init(&n2, s2, l2);
			error = der_read_tlv(&n2, 0xA0U, &s1, &l1);
			rest = rdp_reader_rem(&n2);
			if (error != RDP_OK || rest != 0U)
				return RDP_ERR_PROTO;

			/* Looks inside [0]. */
			rdp_reader_init(&n1, s1, l1);
			error = der_read_tlv(&n1, 0x04U, &request->nego_token, &request->nego_token_len);
			rest = rdp_reader_rem(&n1);
			if (error != RDP_OK || rest != 0U)
				return RDP_ERR_PROTO;

			/* A token over the ceiling is refused. */
			if (request->nego_token_len > RDP_CREDSSP_TOKEN_MAX)
				return RDP_ERR_PROTO;
		} else if (tag == 0xA2U) {
			/* [2] authInfo OCTET STRING. */
			rdp_reader_init(&inner, val, vlen);
			error = der_read_tlv(&inner, 0x04U, &request->auth_info, &request->auth_info_len);
			rest = rdp_reader_rem(&inner);
			if (error != RDP_OK || rest != 0U)
				return RDP_ERR_PROTO;
		} else if (tag == 0xA3U) {
			/* [3] pubKeyAuth OCTET STRING. */
			rdp_reader_init(&inner, val, vlen);
			error = der_read_tlv(&inner, 0x04U, &request->pub_key_auth, &request->pub_key_auth_len);
			rest = rdp_reader_rem(&inner);
			if (error != RDP_OK || rest != 0U)
				return RDP_ERR_PROTO;
		} else if (tag == 0xA4U) {
			/* [4] errorCode INTEGER (NTSTATUS may be signed or unsigned 32-bit). */
			rdp_reader_init(&inner, val, vlen);
			error = der_read_tlv(&inner, 0x02U, &iv, &ilen);
			rest = rdp_reader_rem(&inner);
			if (error != RDP_OK || rest != 0U)
				return RDP_ERR_PROTO;

			/* Takes the status' number. */
			error = der_read_u32(iv, ilen, 1, &request->error_code);
			if (error != RDP_OK)
				return error;

			/* An error code was sent. */
			request->has_error_code = 1;
		} else if (tag == 0xA5U) {
			/* [5] clientNonce OCTET STRING (must be exactly 32 bytes). */
			rdp_reader_init(&inner, val, vlen);
			error = der_read_tlv(&inner, 0x04U, &iv, &ilen);
			rest = rdp_reader_rem(&inner);
			if (error != RDP_OK || rest != 0U || ilen != 32U)
				return RDP_ERR_PROTO;

			/* Keeps the nonce. */
			request->client_nonce = iv;
		}

		/* Takes what is left for the next turn. */
		rest = rdp_reader_rem(&sr);
	}

	/* Requires the mandatory version field. */
	if (has_version == 0)
		return RDP_ERR_PROTO;

	/* Succeeded: TSRequest fields populated. */
	return RDP_OK;
}

/*
 * Encodes a CredSSP TSRequest PDU into out in MS-CSSP 2.2.1 field order.
 */
int
rdp_ts_request_encode(
	const struct rdp_ts_request *request,
	struct rdp_buf *out)
{
	struct rdp_buf body;
	struct rdp_buf tmp;
	struct rdp_buf n1;
	struct rdp_buf n2;
	int error;

	/* Validates arguments and enforces the token length ceiling. */
	if (request == NULL || out == NULL)
		return RDP_ERR_INVAL;

	/* A token over the ceiling is refused. */
	if (request->nego_token != NULL && request->nego_token_len > RDP_CREDSSP_TOKEN_MAX)
		return RDP_ERR_INVAL;

	/* Initializes temporary buffers used to compose nested DER TLVs. */
	rdp_buf_init(&body);
	rdp_buf_init(&tmp);
	rdp_buf_init(&n1);
	rdp_buf_init(&n2);

	/* [0] version. */
	error = der_append_int_u32(&tmp, request->version);
	if (error != RDP_OK)
		goto fail;

	/* Wraps it in [0]. */
	error = der_append_tlv(&body, 0xA0U, tmp.data, tmp.len);
	if (error != RDP_OK)
		goto fail;

	/* [1] negoTokens (omitted when NULL). */
	if (request->nego_token != NULL) {
		rdp_buf_clear(&tmp);
		error = der_append_tlv(&tmp, 0x04U, request->nego_token, request->nego_token_len);
		if (error != RDP_OK)
			goto fail;

		/* Wraps the token in [0]. */
		error = der_append_tlv(&n1, 0xA0U, tmp.data, tmp.len);
		if (error != RDP_OK)
			goto fail;

		/* Wraps it in the entry's SEQUENCE. */
		error = der_append_tlv(&n2, 0x30U, n1.data, n1.len);
		if (error != RDP_OK)
			goto fail;

		/* Empties the buffer for the outer SEQUENCE. */
		rdp_buf_clear(&n1);
		error = der_append_tlv(&n1, 0x30U, n2.data, n2.len);
		if (error != RDP_OK)
			goto fail;

		/* Wraps it in [1]. */
		error = der_append_tlv(&body, 0xA1U, n1.data, n1.len);
		if (error != RDP_OK)
			goto fail;
	}

	/* [2] authInfo (omitted when NULL). */
	if (request->auth_info != NULL) {
		rdp_buf_clear(&tmp);
		error = der_append_tlv(&tmp, 0x04U, request->auth_info, request->auth_info_len);
		if (error != RDP_OK)
			goto fail;

		/* Wraps it in [2]. */
		error = der_append_tlv(&body, 0xA2U, tmp.data, tmp.len);
		if (error != RDP_OK)
			goto fail;
	}

	/* [3] pubKeyAuth (omitted when NULL). */
	if (request->pub_key_auth != NULL) {
		rdp_buf_clear(&tmp);
		error = der_append_tlv(&tmp, 0x04U, request->pub_key_auth, request->pub_key_auth_len);
		if (error != RDP_OK)
			goto fail;

		/* Wraps it in [3]. */
		error = der_append_tlv(&body, 0xA3U, tmp.data, tmp.len);
		if (error != RDP_OK)
			goto fail;
	}

	/* [4] errorCode (omitted when has_error_code is zero). */
	if (request->has_error_code != 0) {
		rdp_buf_clear(&tmp);
		error = der_append_int_u32(&tmp, request->error_code);
		if (error != RDP_OK)
			goto fail;

		/* Wraps it in [4]. */
		error = der_append_tlv(&body, 0xA4U, tmp.data, tmp.len);
		if (error != RDP_OK)
			goto fail;
	}

	/* [5] clientNonce (always 32 bytes; omitted when NULL). */
	if (request->client_nonce != NULL) {
		rdp_buf_clear(&tmp);
		error = der_append_tlv(&tmp, 0x04U, request->client_nonce, 32U);
		if (error != RDP_OK)
			goto fail;

		/* Wraps it in [5]. */
		error = der_append_tlv(&body, 0xA5U, tmp.data, tmp.len);
		if (error != RDP_OK)
			goto fail;
	}

	/* Wraps all encoded fields in the outer TSRequest SEQUENCE. */
	error = der_append_tlv(out, 0x30U, body.data, body.len);
	if (error != RDP_OK)
		goto fail;

	/* Releases temporary buffers and reports success. */
	rdp_buf_wipe(&body);
	rdp_buf_wipe(&tmp);
	rdp_buf_wipe(&n1);
	rdp_buf_wipe(&n2);

	/* Succeeded: TSRequest PDU appended to out. */
	return RDP_OK;

fail:
	rdp_buf_wipe(&body);
	rdp_buf_wipe(&tmp);
	rdp_buf_wipe(&n1);
	rdp_buf_wipe(&n2);
	return error;
}

/*
 * Decodes a CredSSP TSCredentials structure containing TSPasswordCreds (MS-CSSP 2.2.1.2).
 */
int
rdp_ts_credentials_decode(
	const uint8_t *data,
	size_t len,
	char *domain,
	size_t domain_cap,
	char *user,
	size_t user_cap,
	char *password,
	size_t pass_cap)
{
	struct rdp_reader r;
	struct rdp_reader cr;
	struct rdp_reader pr;
	struct rdp_reader or_cur;
	const uint8_t *seq;
	const uint8_t *val;
	const uint8_t *creds;
	const uint8_t *ov;
	size_t slen;
	size_t vlen;
	size_t creds_len;
	size_t olen;
	uint32_t cred_type;
	uint8_t tag;
	int has_type;
	size_t rest;
	int error;

	/* Validates output buffers and initializes them to empty strings. */
	if (data == NULL || domain == NULL || domain_cap == 0U ||
	    user == NULL || user_cap == 0U || password == NULL || pass_cap == 0U)
		return RDP_ERR_INVAL;
	domain[0] = '\0';
	user[0] = '\0';
	password[0] = '\0';

	/* Reads the outer TSCredentials SEQUENCE. */
	creds = NULL;
	creds_len = 0U;
	has_type = 0;
	cred_type = 0U;
	rdp_reader_init(&r, data, len);
	error = der_read_any(&r, &tag, &seq, &slen);
	if (error != RDP_OK || tag != 0x30U)
		return RDP_ERR_PROTO;

	/* Extracts [0] credType and [1] credentials OCTET STRING. */
	rdp_reader_init(&cr, seq, slen);
	rest = rdp_reader_rem(&cr);
	while (rest > 0U) {
		error = der_read_any(&cr, &tag, &val, &vlen);
		if (error != RDP_OK)
			return error;

		/* Takes the field of the tag. */
		if (tag == 0xA0U) {
			rdp_reader_init(&or_cur, val, vlen);
			error = der_read_tlv(&or_cur, 0x02U, &ov, &olen);
			rest = rdp_reader_rem(&or_cur);
			if (error != RDP_OK || rest != 0U)
				return RDP_ERR_PROTO;

			/* Takes the type's number. */
			error = der_read_u32(ov, olen, 0, &cred_type);
			if (error != RDP_OK)
				return error;

			/* The type has been seen. */
			has_type = 1;
		} else if (tag == 0xA1U) {
			rdp_reader_init(&or_cur, val, vlen);
			error = der_read_tlv(&or_cur, 0x04U, &creds, &creds_len);
			if (error != RDP_OK)
				return error;
		}

		/* Takes what is left for the next turn. */
		rest = rdp_reader_rem(&cr);
	}

	/* Refuses credentials that are not a password. */
	if (creds == NULL || (has_type != 0 && cred_type != 1U))
		return RDP_ERR_PROTO;

	/* Unwraps the inner TSPasswordCreds SEQUENCE. */
	rdp_reader_init(&r, creds, creds_len);
	error = der_read_any(&r, &tag, &seq, &slen);
	if (error != RDP_OK || tag != 0x30U)
		return RDP_ERR_PROTO;

	/* Decodes domainName [0], userName [1], and password [2] from UTF-16LE to UTF-8. */
	rdp_reader_init(&pr, seq, slen);
	rest = rdp_reader_rem(&pr);
	while (rest > 0U) {
		error = der_read_any(&pr, &tag, &val, &vlen);
		if (error != RDP_OK)
			goto fail;

		/* Looks inside the field. */
		rdp_reader_init(&or_cur, val, vlen);
		error = der_read_tlv(&or_cur, 0x04U, &ov, &olen);
		if (error != RDP_OK)
			goto fail;

		/* Decodes the field into its output. */
		if (tag == 0xA0U)
			error = rdp_utf16le_to_utf8(ov, olen, domain, domain_cap);
		else if (tag == 0xA1U)
			error = rdp_utf16le_to_utf8(ov, olen, user, user_cap);
		else if (tag == 0xA2U)
			error = rdp_utf16le_to_utf8(ov, olen, password, pass_cap);

		/* Gives up on a field that does not decode. */
		if (error != RDP_OK)
			goto fail;

		/* Takes what is left for the next turn. */
		rest = rdp_reader_rem(&pr);
	}

	/* Succeeded: decoded domain, user, and password strings written to outputs. */
	return RDP_OK;

fail:
	OPENSSL_cleanse(domain, domain_cap);
	OPENSSL_cleanse(user, user_cap);
	OPENSSL_cleanse(password, pass_cap);
	return error;
}

/*
 * Encodes domain, user, and password into a CredSSP TSCredentials DER PDU (MS-CSSP 2.2.1.2).
 */
int
rdp_ts_credentials_encode(
	const char *domain,
	const char *user,
	const char *password,
	struct rdp_buf *out)
{
	struct rdp_buf u16;
	struct rdp_buf tlv;
	struct rdp_buf pw_body;
	struct rdp_buf pw_seq;
	struct rdp_buf outer_body;
	size_t dlen;
	size_t ulen;
	size_t plen;
	size_t max_one;
	size_t total_u16;
	int error;

	/* Validates output buffer and bounds the UTF-8 input lengths. */
	if (out == NULL)
		return RDP_ERR_INVAL;

	/* Takes the length of each of the three strings. */
	dlen = 0U;
	if (domain != NULL)
		dlen = strlen(domain);

	/* Takes the user name's length. */
	ulen = 0U;
	if (user != NULL)
		ulen = strlen(user);

	/* Takes the password's length. */
	plen = 0U;
	if (password != NULL)
		plen = strlen(password);

	/* Refuses strings too long for one PDU. */
	if (dlen > RDP_CREDSSP_PDU_MAX / 4U ||
	    ulen > RDP_CREDSSP_PDU_MAX / 4U ||
	    plen > RDP_CREDSSP_PDU_MAX / 4U)
		return RDP_ERR_INVAL;

	/* Computes upper bounds so secret-bearing buffers never reallocate while filled. */
	max_one = dlen;
	if (ulen > max_one)
		max_one = ulen;

	/* The longest of the three sizes the working buffer. */
	if (plen > max_one)
		max_one = plen;

	/* All three together size the others. */
	total_u16 = (dlen + ulen + plen) * 2U;

	/* Pre-reserves every working buffer and the caller output buffer before touching secrets. */
	rdp_buf_init(&u16);
	rdp_buf_init(&tlv);
	rdp_buf_init(&pw_body);
	rdp_buf_init(&pw_seq);
	rdp_buf_init(&outer_body);
	error = rdp_buf_reserve(&u16, max_one * 2U + 4U);
	if (error != RDP_OK)
		goto fail;

	/* Takes the room of the field's buffer. */
	error = rdp_buf_reserve(&tlv, total_u16 + 64U);
	if (error != RDP_OK)
		goto fail;

	/* Takes the room of TSPasswordCreds' body. */
	error = rdp_buf_reserve(&pw_body, total_u16 + 64U);
	if (error != RDP_OK)
		goto fail;

	/* Takes the room of TSPasswordCreds. */
	error = rdp_buf_reserve(&pw_seq, total_u16 + 80U);
	if (error != RDP_OK)
		goto fail;

	/* Takes the room of TSCredentials' body. */
	error = rdp_buf_reserve(&outer_body, total_u16 + 112U);
	if (error != RDP_OK)
		goto fail;

	/* Takes the room of the output. */
	error = rdp_buf_reserve(out, total_u16 + 128U);
	if (error != RDP_OK)
		goto fail;

	/* Encodes [0] domainName OCTET STRING (UTF-16LE without NUL). */
	if (dlen > 0U) {
		error = rdp_utf8_to_utf16le(&u16, domain);
		if (error != RDP_OK)
			goto fail;
	}

	/* Makes the field's OCTET STRING. */
	error = der_append_tlv(&tlv, 0x04U, u16.data, u16.len);
	if (error != RDP_OK)
		goto fail;

	/* Wraps it in [0]. */
	error = der_append_tlv(&pw_body, 0xA0U, tlv.data, tlv.len);
	if (error != RDP_OK)
		goto fail;

	/* Encodes [1] userName OCTET STRING (UTF-16LE without NUL). */
	rdp_buf_clear(&u16);
	rdp_buf_clear(&tlv);
	if (ulen > 0U) {
		error = rdp_utf8_to_utf16le(&u16, user);
		if (error != RDP_OK)
			goto fail;
	}

	/* Makes the field's OCTET STRING. */
	error = der_append_tlv(&tlv, 0x04U, u16.data, u16.len);
	if (error != RDP_OK)
		goto fail;

	/* Wraps it in [1]. */
	error = der_append_tlv(&pw_body, 0xA1U, tlv.data, tlv.len);
	if (error != RDP_OK)
		goto fail;

	/* Encodes [2] password OCTET STRING (UTF-16LE without NUL). */
	rdp_buf_clear(&u16);
	rdp_buf_clear(&tlv);
	if (plen > 0U) {
		error = rdp_utf8_to_utf16le(&u16, password);
		if (error != RDP_OK)
			goto fail;
	}

	/* Makes the field's OCTET STRING. */
	error = der_append_tlv(&tlv, 0x04U, u16.data, u16.len);
	if (error != RDP_OK)
		goto fail;

	/* Wraps it in [2]. */
	error = der_append_tlv(&pw_body, 0xA2U, tlv.data, tlv.len);
	if (error != RDP_OK)
		goto fail;

	/* Wraps TSPasswordCreds in SEQUENCE. */
	error = der_append_tlv(&pw_seq, 0x30U, pw_body.data, pw_body.len);
	if (error != RDP_OK)
		goto fail;

	/* Encodes TSCredentials: [0] INTEGER 1 and [1] OCTET STRING(TSPasswordCreds). */
	rdp_buf_clear(&tlv);
	error = der_append_int_u32(&tlv, 1U);
	if (error != RDP_OK)
		goto fail;

	/* Wraps the type in [0]. */
	error = der_append_tlv(&outer_body, 0xA0U, tlv.data, tlv.len);
	if (error != RDP_OK)
		goto fail;

	/* Empties the buffer for [1]. */
	rdp_buf_clear(&tlv);
	error = der_append_tlv(&tlv, 0x04U, pw_seq.data, pw_seq.len);
	if (error != RDP_OK)
		goto fail;

	/* Wraps the OCTET STRING in [1]. */
	error = der_append_tlv(&outer_body, 0xA1U, tlv.data, tlv.len);
	if (error != RDP_OK)
		goto fail;

	/* Wraps TSCredentials in the outer SEQUENCE. */
	error = der_append_tlv(out, 0x30U, outer_body.data, outer_body.len);
	if (error != RDP_OK)
		goto fail;

	/* Wipes all temporary buffers that held the password or credentials. */
	rdp_buf_wipe(&u16);
	rdp_buf_wipe(&tlv);
	rdp_buf_wipe(&pw_body);
	rdp_buf_wipe(&pw_seq);
	rdp_buf_wipe(&outer_body);

	/* Succeeded: TSCredentials PDU appended to out. */
	return RDP_OK;

fail:
	rdp_buf_wipe(&u16);
	rdp_buf_wipe(&tlv);
	rdp_buf_wipe(&pw_body);
	rdp_buf_wipe(&pw_seq);
	rdp_buf_wipe(&outer_body);
	return error;
}

/*
 * Computes the CredSSP v5/v6 SHA-256 binding hash (MS-CSSP 3.1.5).
 */
int
rdp_credssp_binding(
	int from_server,
	const uint8_t nonce[32],
	const uint8_t *key,
	size_t key_len,
	uint8_t out[32])
{
	EVP_MD_CTX *ctx;
	const char *magic;
	size_t magic_len;
	unsigned int digest_len;
	const EVP_MD *md;
	int ok;

	/* Validates required pointers. */
	if (nonce == NULL || out == NULL || (key == NULL && key_len > 0U))
		return RDP_ERR_INVAL;

	/* Selects the client-to-server or server-to-client magic string (including NUL). */
	if (from_server != 0) {
		magic = CSSP_SC_MAGIC;
		magic_len = sizeof(CSSP_SC_MAGIC);
	} else {
		magic = CSSP_CS_MAGIC;
		magic_len = sizeof(CSSP_CS_MAGIC);
	}

	/* Allocates an EVP digest context for SHA-256. */
	ctx = EVP_MD_CTX_new();
	if (ctx == NULL)
		return RDP_ERR_NOMEM;

	/* Computes SHA-256(magic || nonce || key). */
	md = EVP_sha256();
	ok = EVP_DigestInit_ex(ctx, md, NULL);
	if (ok != 1) {
		EVP_MD_CTX_free(ctx);
		return RDP_ERR_NOMEM;
	}

	/* Hashes the magic string. */
	ok = EVP_DigestUpdate(ctx, magic, magic_len);
	if (ok != 1) {
		EVP_MD_CTX_free(ctx);
		return RDP_ERR_NOMEM;
	}

	/* Hashes the nonce. */
	ok = EVP_DigestUpdate(ctx, nonce, 32U);
	if (ok != 1) {
		EVP_MD_CTX_free(ctx);
		return RDP_ERR_NOMEM;
	}

	/* Hashes the key. */
	if (key_len > 0U) {
		ok = EVP_DigestUpdate(ctx, key, key_len);
		if (ok != 1) {
			EVP_MD_CTX_free(ctx);
			return RDP_ERR_NOMEM;
		}
	}

	/* Finishes the digest. */
	digest_len = 0U;
	ok = EVP_DigestFinal_ex(ctx, out, &digest_len);
	EVP_MD_CTX_free(ctx);
	if (ok != 1 || digest_len != 32U)
		return RDP_ERR_NOMEM;

	/* Succeeded: 32-byte binding hash written to out. */
	return RDP_OK;
}

/*
 * Computes the 16-byte GSS channel bindings MD5 hash (RFC 5929 section 4.1)
 * from a DER-encoded X.509 server certificate.
 *
 * Returns 1 when out was computed, or 0 if the certificate cannot be parsed
 * or uses an unsupported signature algorithm OID.
 */
int
rdp_credssp_channel_binding(
	const uint8_t *certificate,
	size_t len,
	uint8_t out[16])
{
	static const uint8_t addr_zeros[16] = { 0U };
	struct rdp_reader r;
	struct rdp_reader cr;
	struct rdp_reader ar;
	const uint8_t *cert_body;
	const uint8_t *tbs;
	const uint8_t *alg;
	const uint8_t *oid;
	size_t cert_blen;
	size_t tbs_len;
	size_t alg_len;
	size_t oid_len;
	uint8_t tag;
	unsigned digest_bits;
	uint8_t cert_hash[64];
	unsigned int hash_len;
	uint8_t app_len_le[4];
	uint32_t app_len;
	struct rdp_ntlm_part parts[4];
	int ok;
	size_t rest;
	const EVP_MD *md;
	int error;

	/* Rejects missing inputs. */
	if (certificate == NULL || len == 0U || out == NULL)
		return 0;

	/* Unwraps Certificate ::= SEQUENCE { tbsCertificate, signatureAlgorithm, ... }. */
	rdp_reader_init(&r, certificate, len);
	error = der_read_any(&r, &tag, &cert_body, &cert_blen);
	rest = rdp_reader_rem(&r);
	if (error != RDP_OK || tag != 0x30U || rest != 0U)
		return 0;

	/* Looks inside the Certificate. */
	rdp_reader_init(&cr, cert_body, cert_blen);
	error = der_read_any(&cr, &tag, &tbs, &tbs_len);
	if (error != RDP_OK || tag != 0x30U)
		return 0;

	/* Reads the signature algorithm. */
	error = der_read_any(&cr, &tag, &alg, &alg_len);
	if (error != RDP_OK || tag != 0x30U)
		return 0;

	/* Extracts the signature AlgorithmIdentifier OID and selects the RFC 5929 hash. */
	rdp_reader_init(&ar, alg, alg_len);
	error = der_read_any(&ar, &tag, &oid, &oid_len);
	if (error != RDP_OK || tag != 0x06U)
		return 0;

	/* Picks the digest of the signature algorithm. */
	digest_bits = lookup_sig_digest_bits(oid, oid_len);
	if (digest_bits == 0U)
		return 0;

	/* Hashes the entire DER certificate with the selected digest algorithm. */
	hash_len = 0U;
	if (digest_bits == 256U) {
		md = EVP_sha256();
		ok = EVP_Digest(certificate, len, cert_hash, &hash_len, md, NULL);
		if (ok != 1 || hash_len != 32U)
			return 0;
	} else if (digest_bits == 384U) {
		sha384_digest(certificate, len, cert_hash);
		hash_len = 48U;
	} else if (digest_bits == 512U) {
		md = EVP_sha512();
		ok = EVP_Digest(certificate, len, cert_hash, &hash_len, md, NULL);
		if (ok != 1 || hash_len != 64U)
			return 0;
	} else {
		return 0;
	}

	/* Computes MD5(0x00*16 || u32_le(app_len) || "tls-server-end-point:" || cert_hash). */
	app_len = (uint32_t)(sizeof(CB_ENDPOINT_PREFIX) + (size_t)hash_len);
	app_len_le[0] = (uint8_t)(app_len & 0xFFU);
	app_len_le[1] = (uint8_t)((app_len >> 8) & 0xFFU);
	app_len_le[2] = (uint8_t)((app_len >> 16) & 0xFFU);
	app_len_le[3] = (uint8_t)((app_len >> 24) & 0xFFU);
	parts[0].data = addr_zeros;
	parts[0].len = sizeof(addr_zeros);
	parts[1].data = app_len_le;
	parts[1].len = sizeof(app_len_le);
	parts[2].data = CB_ENDPOINT_PREFIX;
	parts[2].len = sizeof(CB_ENDPOINT_PREFIX);
	parts[3].data = cert_hash;
	parts[3].len = (size_t)hash_len;
	rdp_md5(parts, 4U, out);
	OPENSSL_cleanse(cert_hash, sizeof(cert_hash));

	/* Succeeded: 16-byte channel binding digest computed. */
	return 1;
}

/* Rotates a 64-bit word right by n bits. */
static uint64_t
rotr64(
	uint64_t x,
	unsigned n)
{
	/* Combines shifted low bits with wrapped high bits. */
	return (x >> n) | (x << (64U - n));
}

/* Processes one 128-byte SHA-384/SHA-512 compression block (FIPS 180-4 6.4.2). */
static void
sha384_compress(
	uint64_t state[8],
	const uint8_t block[128])
{
	static const uint64_t k[80] = {
		0x428A2F98D728AE22ULL, 0x7137449123EF65CDULL, 0xB5C0FBCFEC4D3B2FULL, 0xE9B5DBA58189DBBCULL,
		0x3956C25BF348B538ULL, 0x59F111F1B605D019ULL, 0x923F82A4AF194F9BULL, 0xAB1C5ED5DA6D8118ULL,
		0xD807AA98A3030242ULL, 0x12835B0145706FBEULL, 0x243185BE4EE4B28CULL, 0x550C7DC3D5FFB4E2ULL,
		0x72BE5D74F27B896FULL, 0x80DEB1FE3B1696B1ULL, 0x9BDC06A725C71235ULL, 0xC19BF174CF692694ULL,
		0xE49B69C19EF14AD2ULL, 0xEFBE4786384F25E3ULL, 0x0FC19DC68B8CD5B5ULL, 0x240CA1CC77AC9C65ULL,
		0x2DE92C6F592B0275ULL, 0x4A7484AA6EA6E483ULL, 0x5CB0A9DCBD41FBD4ULL, 0x76F988DA831153B5ULL,
		0x983E5152EE66DFABULL, 0xA831C66D2DB43210ULL, 0xB00327C898FB213FULL, 0xBF597FC7BEEF0EE4ULL,
		0xC6E00BF33DA88FC2ULL, 0xD5A79147930AA725ULL, 0x06CA6351E003826FULL, 0x142929670A0E6E70ULL,
		0x27B70A8546D22FFCULL, 0x2E1B21385C26C926ULL, 0x4D2C6DFC5AC42AEDULL, 0x53380D139D95B3DFULL,
		0x650A73548BAF63DEULL, 0x766A0ABB3C77B2A8ULL, 0x81C2C92E47EDAEE6ULL, 0x92722C851482353BULL,
		0xA2BFE8A14CF10364ULL, 0xA81A664BBC423001ULL, 0xC24B8B70D0F89791ULL, 0xC76C51A30654BE30ULL,
		0xD192E819D6EF5218ULL, 0xD69906245565A910ULL, 0xF40E35855771202AULL, 0x106AA07032BBD1B8ULL,
		0x19A4C116B8D2D0C8ULL, 0x1E376C085141AB53ULL, 0x2748774CDF8EEB99ULL, 0x34B0BCB5E19B48A8ULL,
		0x391C0CB3C5C95A63ULL, 0x4ED8AA4AE3418ACBULL, 0x5B9CCA4F7763E373ULL, 0x682E6FF3D6B2B8A3ULL,
		0x748F82EE5DEFB2FCULL, 0x78A5636F43172F60ULL, 0x84C87814A1F0AB72ULL, 0x8CC702081A6439ECULL,
		0x90BEFFFA23631E28ULL, 0xA4506CEBDE82BDE9ULL, 0xBEF9A3F7B2C67915ULL, 0xC67178F2E372532BULL,
		0xCA273ECEEA26619CULL, 0xD186B8C721C0C207ULL, 0xEADA7DD6CDE0EB1EULL, 0xF57D4F7FEE6ED178ULL,
		0x06F067AA72176FBAULL, 0x0A637DC5A2C898A6ULL, 0x113F9804BEF90DAEULL, 0x1B710B35131C471BULL,
		0x28DB77F523047D84ULL, 0x32CAAB7B40C72493ULL, 0x3C9EBE0A15C9BEBCULL, 0x431D67C49C100D4CULL,
		0x4CC5D4BECB3E42B6ULL, 0x597F299CFC657E2AULL, 0x5FCB6FAB3AD6FAECULL, 0x6C44198C4A475817ULL
	};
	uint64_t w[80];
	uint64_t a;
	uint64_t b;
	uint64_t c;
	uint64_t d;
	uint64_t e;
	uint64_t f;
	uint64_t g;
	uint64_t h;
	uint64_t s0;
	uint64_t s1;
	uint64_t t1;
	uint64_t t2;
	size_t i;

	/* Unpacks the 16 big-endian 64-bit words and expands the 80-word schedule. */
	for (i = 0U; i < 16U; i++) {
		w[i] = ((uint64_t)block[i * 8U] << 56) |
		       ((uint64_t)block[i * 8U + 1U] << 48) |
		       ((uint64_t)block[i * 8U + 2U] << 40) |
		       ((uint64_t)block[i * 8U + 3U] << 32) |
		       ((uint64_t)block[i * 8U + 4U] << 24) |
		       ((uint64_t)block[i * 8U + 5U] << 16) |
		       ((uint64_t)block[i * 8U + 6U] << 8) |
		       (uint64_t)block[i * 8U + 7U];
	}

	/* Expands the rest of the message schedule. */
	for (i = 16U; i < 80U; i++) {
		s0 = rotr64(w[i - 15U], 1U) ^ rotr64(w[i - 15U], 8U) ^ (w[i - 15U] >> 7);
		s1 = rotr64(w[i - 2U], 19U) ^ rotr64(w[i - 2U], 61U) ^ (w[i - 2U] >> 6);
		w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
	}

	/* Initializes working registers and runs all 80 compression rounds. */
	a = state[0];
	b = state[1];
	c = state[2];
	d = state[3];
	e = state[4];
	f = state[5];
	g = state[6];
	h = state[7];
	for (i = 0U; i < 80U; i++) {
		s1 = rotr64(e, 14U) ^ rotr64(e, 18U) ^ rotr64(e, 41U);
		t1 = h + s1 + ((e & f) ^ ((~e) & g)) + k[i] + w[i];
		s0 = rotr64(a, 28U) ^ rotr64(a, 34U) ^ rotr64(a, 39U);
		t2 = s0 + ((a & b) ^ (a & c) ^ (b & c));
		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}

	/* Adds compressed working registers back into the chaining state. */
	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
	state[4] += e;
	state[5] += f;
	state[6] += g;
	state[7] += h;
	OPENSSL_cleanse(w, sizeof(w));
}

/* Computes the 48-byte FIPS 180-4 SHA-384 digest of data[0..len). */
static void
sha384_digest(
	const uint8_t *data,
	size_t len,
	uint8_t out[48])
{
	uint64_t state[8];
	uint8_t blk[128];
	uint64_t hi_bits;
	uint64_t lo_bits;
	size_t off;
	size_t rem;
	size_t i;

	/* Sets the FIPS 180-4 section 5.3.4 SHA-384 initial hash values. */
	state[0] = 0xCBBB9D5DC1059ED8ULL;
	state[1] = 0x629A292A367CD507ULL;
	state[2] = 0x9159015A3070DD17ULL;
	state[3] = 0x152FECD8F70E5939ULL;
	state[4] = 0x67332667FFC00B31ULL;
	state[5] = 0x8EB44A8768581511ULL;
	state[6] = 0xDB0C2E0D64F98FA7ULL;
	state[7] = 0x47B5481DBEFA4FA4ULL;

	/* Compresses every complete 128-byte block. */
	off = 0U;
	while (len - off >= 128U) {
		sha384_compress(state, data + off);
		off += 128U;
	}

	/* Pads the final partial block and appends the 128-bit big-endian bit length. */
	memset(blk, 0, sizeof(blk));
	rem = len - off;
	if (rem > 0U)
		memcpy(blk, data + off, rem);

	/* The one bit of the padding follows the message. */
	blk[rem] = 0x80U;
	if (rem >= 112U) {
		sha384_compress(state, blk);
		memset(blk, 0, sizeof(blk));
	}

	/* The length in bits takes 128 bits. */
	hi_bits = ((uint64_t)len) >> 61;
	lo_bits = ((uint64_t)len) << 3;
	for (i = 0U; i < 8U; i++) {
		blk[112U + i] = (uint8_t)((hi_bits >> (56U - i * 8U)) & 0xFFU);
		blk[120U + i] = (uint8_t)((lo_bits >> (56U - i * 8U)) & 0xFFU);
	}

	/* Compresses the last block. */
	sha384_compress(state, blk);

	/* Serializes the first 6 state words (48 bytes) in big-endian order. */
	for (i = 0U; i < 6U; i++) {
		out[i * 8U] = (uint8_t)((state[i] >> 56) & 0xFFU);
		out[i * 8U + 1U] = (uint8_t)((state[i] >> 48) & 0xFFU);
		out[i * 8U + 2U] = (uint8_t)((state[i] >> 40) & 0xFFU);
		out[i * 8U + 3U] = (uint8_t)((state[i] >> 32) & 0xFFU);
		out[i * 8U + 4U] = (uint8_t)((state[i] >> 24) & 0xFFU);
		out[i * 8U + 5U] = (uint8_t)((state[i] >> 16) & 0xFFU);
		out[i * 8U + 6U] = (uint8_t)((state[i] >> 8) & 0xFFU);
		out[i * 8U + 7U] = (uint8_t)(state[i] & 0xFFU);
	}

	/* Erases the state and the block. */
	OPENSSL_cleanse(state, sizeof(state));
	OPENSSL_cleanse(blk, sizeof(blk));
}

/* Maps a DER signature algorithm OID to its RFC 5929 digest size in bits, or 0 if unknown. */
static unsigned
lookup_sig_digest_bits(
	const uint8_t *oid,
	size_t oid_len)
{
	size_t i;
	size_t count;
	int differs;

	/* Searches the fixed table of known X.509 signature algorithm OIDs. */
	count = sizeof(CERT_SIG_OIDS) / sizeof(CERT_SIG_OIDS[0]);
	for (i = 0U; i < count; i++) {
		if (CERT_SIG_OIDS[i].oid_len != oid_len)
			continue;

		/* The OID's bytes name the algorithm. */
		differs = memcmp(CERT_SIG_OIDS[i].oid, oid, oid_len);
		if (differs == 0)
			return CERT_SIG_OIDS[i].digest_bits;
	}

	/* Succeeded: the algorithm is not in the table. */
	return 0U;
}

/* Decodes a definite ASN.1 DER length up to 3 long-form octets, refusing indefinite form. */
static int
der_read_len(
	struct rdp_reader *r,
	size_t *out_len)
{
	uint8_t len0;
	uint8_t b;
	size_t len;
	size_t nbytes;
	size_t i;
	int error;

	/* Reads the initial length octet. */
	error = rdp_read_u8(r, &len0);
	if (error != RDP_OK)
		return error;

	/* Short-form length fits directly in the low 7 bits. */
	if ((len0 & 0x80U) == 0U) {
		*out_len = (size_t)len0;
		return RDP_OK;
	}

	/* Long-form length: rejects indefinite (0x80) and more than 3 length octets. */
	nbytes = (size_t)(len0 & 0x7FU);
	if (nbytes == 0U || nbytes > 3U)
		return RDP_ERR_PROTO;

	/* Starts the length at zero. */
	len = 0U;
	for (i = 0U; i < nbytes; i++) {
		error = rdp_read_u8(r, &b);
		if (error != RDP_OK)
			return error;

		/* Adds the octet. */
		len = (len << 8) | (size_t)b;
	}

	/* Gives the length. */
	*out_len = len;

	/* Succeeded: decoded DER content length. */
	return RDP_OK;
}

/* Reads one DER TLV element whose tag matches expected_tag (or any tag when 0). */
static int
der_read_tlv(
	struct rdp_reader *r,
	uint8_t expected_tag,
	const uint8_t **val,
	size_t *val_len)
{
	uint8_t tag;
	size_t len;
	size_t rem;
	int error;

	/* Reads and verifies the tag byte. */
	error = rdp_read_u8(r, &tag);
	if (error != RDP_OK)
		return error;

	/* Refuses another tag. */
	if (expected_tag != 0U && tag != expected_tag)
		return RDP_ERR_PROTO;

	/* Reads the definite length and extracts the payload slice. */
	error = der_read_len(r, &len);
	if (error != RDP_OK)
		return error;

	/* Refuses a value longer than what is left. */
	rem = rdp_reader_rem(r);
	if (rem < len)
		return RDP_ERR_PROTO;

	/* Gives the value's length. */
	*val_len = len;
	error = rdp_read_bytes(r, val, len);
	if (error != RDP_OK)
		return error;

	/* Succeeded: TLV value slice read. */
	return RDP_OK;
}

/* Reads one DER TLV element and returns its tag, value pointer, and length. */
static int
der_read_any(
	struct rdp_reader *r,
	uint8_t *out_tag,
	const uint8_t **val,
	size_t *val_len)
{
	uint8_t tag;
	size_t len;
	size_t rem;
	int error;

	/* Reads the tag byte. */
	error = rdp_read_u8(r, &tag);
	if (error != RDP_OK)
		return error;

	/* Gives the tag to the caller. */
	*out_tag = tag;

	/* Reads the definite length and extracts the payload slice. */
	error = der_read_len(r, &len);
	if (error != RDP_OK)
		return error;

	/* Refuses a value longer than what is left. */
	rem = rdp_reader_rem(r);
	if (rem < len)
		return RDP_ERR_PROTO;

	/* Gives the value's length. */
	*val_len = len;
	error = rdp_read_bytes(r, val, len);
	if (error != RDP_OK)
		return error;

	/* Succeeded: TLV element read. */
	return RDP_OK;
}

/* Decodes a DER INTEGER payload into a 32-bit unsigned value. */
static int
der_read_u32(
	const uint8_t *val,
	size_t val_len,
	int allow_signed,
	uint32_t *out_val)
{
	uint32_t v;
	size_t i;

	/* Rejects empty or oversized integers. */
	if (val_len == 0U || val_len > 5U)
		return RDP_ERR_PROTO;

	/* A 5-byte integer fits in uint32_t only when the leading octet is a sign-padding zero. */
	if (val_len == 5U && val[0] != 0x00U)
		return RDP_ERR_PROTO;

	/* Rejects negative integers when unsigned values are required. */
	if (allow_signed == 0 && (val[0] & 0x80U) != 0U)
		return RDP_ERR_PROTO;

	/* Accumulates the big-endian integer octets. */
	v = 0U;
	for (i = 0U; i < val_len; i++)
		v = (v << 8) | (uint32_t)val[i];

	/* Gives the number. */
	*out_val = v;

	/* Succeeded: decoded 32-bit integer value. */
	return RDP_OK;
}

/* Appends a DER length encoding (short form or 1..3-byte long form) to out. */
static int
der_append_len(
	struct rdp_buf *out,
	size_t len)
{
	int error;

	/* Refuses lengths that need more than 3 length octets. */
	if (len > 0xFFFFFFU)
		return RDP_ERR_INVAL;

	/* Lengths under 128 take one octet, longer ones a count and 1 to 3 octets. */
	if (len < 0x80U) {
		error = rdp_buf_append_u8(out, (uint8_t)len);
		if (error != RDP_OK)
			return error;
	} else if (len <= 0xFFU) {
		error = rdp_buf_append_u8(out, 0x81U);
		if (error != RDP_OK)
			return error;

		/* Writes the one length octet. */
		error = rdp_buf_append_u8(out, (uint8_t)len);
		if (error != RDP_OK)
			return error;
	} else if (len <= 0xFFFFU) {
		error = rdp_buf_append_u8(out, 0x82U);
		if (error != RDP_OK)
			return error;

		/* Writes the high length octet. */
		error = rdp_buf_append_u8(out, (uint8_t)(len >> 8));
		if (error != RDP_OK)
			return error;

		/* Writes the low length octet. */
		error = rdp_buf_append_u8(out, (uint8_t)(len & 0xFFU));
		if (error != RDP_OK)
			return error;
	} else {
		error = rdp_buf_append_u8(out, 0x83U);
		if (error != RDP_OK)
			return error;

		/* Writes the high length octet. */
		error = rdp_buf_append_u8(out, (uint8_t)(len >> 16));
		if (error != RDP_OK)
			return error;

		/* Writes the middle length octet. */
		error = rdp_buf_append_u8(out, (uint8_t)((len >> 8) & 0xFFU));
		if (error != RDP_OK)
			return error;

		/* Writes the low length octet. */
		error = rdp_buf_append_u8(out, (uint8_t)(len & 0xFFU));
		if (error != RDP_OK)
			return error;
	}

	/* Succeeded: the length is appended. */
	return RDP_OK;
}

/* Appends a DER tag, definite length, and value bytes to out. */
static int
der_append_tlv(
	struct rdp_buf *out,
	uint8_t tag,
	const uint8_t *val,
	size_t len)
{
	int error;

	/* Appends the tag octet and definite length. */
	error = rdp_buf_append_u8(out, tag);
	if (error != RDP_OK)
		return error;

	/* Appends the length. */
	error = der_append_len(out, len);
	if (error != RDP_OK)
		return error;

	/* Appends value bytes when present. */
	if (len > 0U) {
		error = rdp_buf_append(out, val, len);
		if (error != RDP_OK)
			return error;
	}

	/* Succeeded: DER TLV appended to out. */
	return RDP_OK;
}

/* Appends an unsigned 32-bit value as a minimal non-negative DER INTEGER TLV. */
static int
der_append_int_u32(
	struct rdp_buf *out,
	uint32_t v)
{
	uint8_t b[5];
	size_t n;
	int error;

	/* Chooses the minimal big-endian two's-complement representation. */
	if (v <= 0x7FU) {
		b[0] = (uint8_t)v;
		n = 1U;
	} else if (v <= 0x7FFFU) {
		b[0] = (uint8_t)(v >> 8);
		b[1] = (uint8_t)(v & 0xFFU);
		n = 2U;
	} else if (v <= 0x7FFFFFU) {
		b[0] = (uint8_t)(v >> 16);
		b[1] = (uint8_t)((v >> 8) & 0xFFU);
		b[2] = (uint8_t)(v & 0xFFU);
		n = 3U;
	} else if (v <= 0x7FFFFFFFU) {
		b[0] = (uint8_t)(v >> 24);
		b[1] = (uint8_t)((v >> 16) & 0xFFU);
		b[2] = (uint8_t)((v >> 8) & 0xFFU);
		b[3] = (uint8_t)(v & 0xFFU);
		n = 4U;
	} else {
		b[0] = 0x00U;
		b[1] = (uint8_t)(v >> 24);
		b[2] = (uint8_t)((v >> 16) & 0xFFU);
		b[3] = (uint8_t)((v >> 8) & 0xFFU);
		b[4] = (uint8_t)(v & 0xFFU);
		n = 5U;
	}

	/* Wraps the integer octets with ASN.1 INTEGER tag 0x02. */
	error = der_append_tlv(out, 0x02U, b, n);
	if (error != RDP_OK)
		return error;

	/* Succeeded: DER INTEGER appended to out. */
	return RDP_OK;
}
