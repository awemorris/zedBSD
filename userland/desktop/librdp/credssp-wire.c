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
		hdr_len = 2U + nbytes;
		if (len < hdr_len)
			return 0;
		for (i = 0U; i < nbytes; i++)
			body_len = (body_len << 8) | (size_t)data[2U + i];
	}

	/* Rejects declared lengths exceeding RDP_CREDSSP_PDU_MAX before buffering the body. */
	if (body_len > RDP_CREDSSP_PDU_MAX - hdr_len)
		return RDP_ERR_PROTO;

	/* Waits until the full body is present in the buffer. */
	if (len - hdr_len < body_len)
		return 0;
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
	int error;

	/* Validates input pointers and non-empty certificate encoding. */
	if (cert_der == NULL || cert_len == 0U || out_pk == NULL || out_pk_len == NULL)
		return RDP_ERR_INVAL;

	/* Unwraps the outer Certificate SEQUENCE and TBSCertificate SEQUENCE. */
	rdp_reader_init(&r, cert_der, cert_len);
	error = der_read_any(&r, &tag, &cert_body, &cert_blen);
	if (error != RDP_OK || tag != 0x30U)
		return RDP_ERR_PROTO;
	rdp_reader_init(&r, cert_body, cert_blen);
	error = der_read_any(&r, &tag, &tbs, &tbs_len);
	if (error != RDP_OK || tag != 0x30U)
		return RDP_ERR_PROTO;
	rdp_reader_init(&tr, tbs, tbs_len);

	/* Skips optional explicit [0] version when present. */
	if (rdp_reader_rem(&tr) > 0U && tr.data[tr.pos] == 0xA0U) {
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
	rdp_reader_init(&spki, spki_val, spki_len);
	error = der_read_any(&spki, &tag, &val, &vlen);
	if (error != RDP_OK || tag != 0x30U)
		return RDP_ERR_PROTO;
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
	int error;

	/* Validates arguments and enforces the token size ceiling. */
	if (spnego == NULL || out_ntlm == NULL || out_len == NULL)
		return RDP_ERR_INVAL;
	if (len > RDP_CREDSSP_TOKEN_MAX)
		return RDP_ERR_PROTO;

	/* Passes raw NTLMSSP tokens straight through when not SPNEGO-wrapped. */
	if (len >= 8U && memcmp(spnego, "NTLMSSP\0", 8U) == 0) {
		*out_ntlm = spnego;
		*out_len = len;
		return RDP_OK;
	}

	/* Reads the outer GSS-API InitialContextToken or SPNEGO NegTokenInit/NegTokenResp. */
	rdp_reader_init(&r, spnego, len);
	error = der_read_any(&r, &tag, &val, &vlen);
	if (error != RDP_OK)
		return error;
	if (tag == 0x60U) {
		/* Unwraps GSS-API InitialContextToken: mechanism OID + [0] NegTokenInit. */
		rdp_reader_init(&r, val, vlen);
		error = der_read_any(&r, &tag, &inner, &ilen);
		if (error != RDP_OK || tag != 0x06U)
			return RDP_ERR_PROTO;
		error = der_read_any(&r, &tag, &val, &vlen);
		if (error != RDP_OK)
			return error;
	}
	if (tag != 0xA0U && tag != 0xA1U)
		return RDP_ERR_PROTO;

	/* Walks the NegTokenInit/NegTokenResp SEQUENCE to locate [2] mechToken/responseToken. */
	rdp_reader_init(&r, val, vlen);
	error = der_read_any(&r, &tag, &inner, &ilen);
	if (error != RDP_OK || tag != 0x30U)
		return RDP_ERR_PROTO;
	rdp_reader_init(&ir, inner, ilen);
	while (rdp_reader_rem(&ir) > 0U) {
		error = der_read_any(&ir, &tag, &val, &vlen);
		if (error != RDP_OK)
			return error;
		if (tag == 0xA2U) {
			rdp_reader_init(&or_cur, val, vlen);
			error = der_read_any(&or_cur, &tag, out_ntlm, out_len);
			if (error != RDP_OK || tag != 0x04U || *out_len > RDP_CREDSSP_TOKEN_MAX)
				return RDP_ERR_PROTO;
			return RDP_OK;
		}
	}

	/* No token field was found in the SPNEGO envelope. */
	return RDP_ERR_PROTO;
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
	error = der_append_tlv(&seq, 0xA1U, tmp.data, tmp.len);
	if (error != RDP_OK)
		goto fail;

	/* Appends [2] responseToken = OCTET STRING(ntlm). */
	rdp_buf_clear(&tmp);
	error = der_append_tlv(&tmp, 0x04U, ntlm, ntlm_len);
	if (error != RDP_OK)
		goto fail;
	error = der_append_tlv(&seq, 0xA2U, tmp.data, tmp.len);
	if (error != RDP_OK)
		goto fail;

	/* Wraps the NegTokenResp SEQUENCE inside context tag [1]. */
	rdp_buf_clear(&tmp);
	error = der_append_tlv(&tmp, 0x30U, seq.data, seq.len);
	if (error != RDP_OK)
		goto fail;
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
	int error;

	/* Validates arguments and enforces the maximum PDU length. */
	if (data == NULL || request == NULL)
		return RDP_ERR_INVAL;
	if (len > RDP_CREDSSP_PDU_MAX)
		return RDP_ERR_PROTO;

	/* Clears output fields before decoding the outer SEQUENCE. */
	memset(request, 0, sizeof(*request));
	has_version = 0;
	rdp_reader_init(&r, data, len);
	error = der_read_any(&r, &tag, &seq, &slen);
	if (error != RDP_OK || tag != 0x30U || rdp_reader_rem(&r) != 0U)
		return RDP_ERR_PROTO;

	/* Parses each context-tagged field inside the TSRequest SEQUENCE. */
	rdp_reader_init(&sr, seq, slen);
	while (rdp_reader_rem(&sr) > 0U) {
		error = der_read_any(&sr, &tag, &val, &vlen);
		if (error != RDP_OK)
			return error;
		if (tag == 0xA0U) {
			/* [0] version INTEGER. */
			rdp_reader_init(&inner, val, vlen);
			error = der_read_tlv(&inner, 0x02U, &iv, &ilen);
			if (error != RDP_OK || rdp_reader_rem(&inner) != 0U)
				return RDP_ERR_PROTO;
			error = der_read_u32(iv, ilen, 0, &request->version);
			if (error != RDP_OK)
				return error;
			has_version = 1;
		} else if (tag == 0xA1U) {
			/* [1] negoTokens ::= SEQUENCE OF SEQUENCE { [0] OCTET STRING }. */
			rdp_reader_init(&inner, val, vlen);
			error = der_read_tlv(&inner, 0x30U, &s1, &l1);
			if (error != RDP_OK || rdp_reader_rem(&inner) != 0U)
				return RDP_ERR_PROTO;
			rdp_reader_init(&n1, s1, l1);
			error = der_read_tlv(&n1, 0x30U, &s2, &l2);
			if (error != RDP_OK)
				return error;
			rdp_reader_init(&n2, s2, l2);
			error = der_read_tlv(&n2, 0xA0U, &s1, &l1);
			if (error != RDP_OK || rdp_reader_rem(&n2) != 0U)
				return RDP_ERR_PROTO;
			rdp_reader_init(&n1, s1, l1);
			error = der_read_tlv(&n1, 0x04U, &request->nego_token, &request->nego_token_len);
			if (error != RDP_OK || rdp_reader_rem(&n1) != 0U)
				return RDP_ERR_PROTO;
			if (request->nego_token_len > RDP_CREDSSP_TOKEN_MAX)
				return RDP_ERR_PROTO;
		} else if (tag == 0xA2U) {
			/* [2] authInfo OCTET STRING. */
			rdp_reader_init(&inner, val, vlen);
			error = der_read_tlv(&inner, 0x04U, &request->auth_info, &request->auth_info_len);
			if (error != RDP_OK || rdp_reader_rem(&inner) != 0U)
				return RDP_ERR_PROTO;
		} else if (tag == 0xA3U) {
			/* [3] pubKeyAuth OCTET STRING. */
			rdp_reader_init(&inner, val, vlen);
			error = der_read_tlv(&inner, 0x04U, &request->pub_key_auth, &request->pub_key_auth_len);
			if (error != RDP_OK || rdp_reader_rem(&inner) != 0U)
				return RDP_ERR_PROTO;
		} else if (tag == 0xA4U) {
			/* [4] errorCode INTEGER (NTSTATUS may be signed or unsigned 32-bit). */
			rdp_reader_init(&inner, val, vlen);
			error = der_read_tlv(&inner, 0x02U, &iv, &ilen);
			if (error != RDP_OK || rdp_reader_rem(&inner) != 0U)
				return RDP_ERR_PROTO;
			error = der_read_u32(iv, ilen, 1, &request->error_code);
			if (error != RDP_OK)
				return error;
			request->has_error_code = 1;
		} else if (tag == 0xA5U) {
			/* [5] clientNonce OCTET STRING (must be exactly 32 bytes). */
			rdp_reader_init(&inner, val, vlen);
			error = der_read_tlv(&inner, 0x04U, &iv, &ilen);
			if (error != RDP_OK || rdp_reader_rem(&inner) != 0U || ilen != 32U)
				return RDP_ERR_PROTO;
			request->client_nonce = iv;
		}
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
	error = der_append_tlv(&body, 0xA0U, tmp.data, tmp.len);
	if (error != RDP_OK)
		goto fail;

	/* [1] negoTokens (omitted when NULL). */
	if (request->nego_token != NULL) {
		rdp_buf_clear(&tmp);
		error = der_append_tlv(&tmp, 0x04U, request->nego_token, request->nego_token_len);
		if (error != RDP_OK)
			goto fail;
		error = der_append_tlv(&n1, 0xA0U, tmp.data, tmp.len);
		if (error != RDP_OK)
			goto fail;
		error = der_append_tlv(&n2, 0x30U, n1.data, n1.len);
		if (error != RDP_OK)
			goto fail;
		rdp_buf_clear(&n1);
		error = der_append_tlv(&n1, 0x30U, n2.data, n2.len);
		if (error != RDP_OK)
			goto fail;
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
	while (rdp_reader_rem(&cr) > 0U) {
		error = der_read_any(&cr, &tag, &val, &vlen);
		if (error != RDP_OK)
			return error;
		if (tag == 0xA0U) {
			rdp_reader_init(&or_cur, val, vlen);
			error = der_read_tlv(&or_cur, 0x02U, &ov, &olen);
			if (error != RDP_OK || rdp_reader_rem(&or_cur) != 0U)
				return RDP_ERR_PROTO;
			error = der_read_u32(ov, olen, 0, &cred_type);
			if (error != RDP_OK)
				return error;
			has_type = 1;
		} else if (tag == 0xA1U) {
			rdp_reader_init(&or_cur, val, vlen);
			error = der_read_tlv(&or_cur, 0x04U, &creds, &creds_len);
			if (error != RDP_OK)
				return error;
		}
	}
	if (creds == NULL || (has_type != 0 && cred_type != 1U))
		return RDP_ERR_PROTO;

	/* Unwraps the inner TSPasswordCreds SEQUENCE. */
	rdp_reader_init(&r, creds, creds_len);
	error = der_read_any(&r, &tag, &seq, &slen);
	if (error != RDP_OK || tag != 0x30U)
		return RDP_ERR_PROTO;

	/* Decodes domainName [0], userName [1], and password [2] from UTF-16LE to UTF-8. */
	rdp_reader_init(&pr, seq, slen);
	while (rdp_reader_rem(&pr) > 0U) {
		error = der_read_any(&pr, &tag, &val, &vlen);
		if (error != RDP_OK)
			goto fail;
		rdp_reader_init(&or_cur, val, vlen);
		error = der_read_tlv(&or_cur, 0x04U, &ov, &olen);
		if (error != RDP_OK)
			goto fail;
		if (tag == 0xA0U)
			error = rdp_utf16le_to_utf8(ov, olen, domain, domain_cap);
		else if (tag == 0xA1U)
			error = rdp_utf16le_to_utf8(ov, olen, user, user_cap);
		else if (tag == 0xA2U)
			error = rdp_utf16le_to_utf8(ov, olen, password, pass_cap);
		if (error != RDP_OK)
			goto fail;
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
	dlen = 0U;
	if (domain != NULL)
		dlen = strlen(domain);
	ulen = 0U;
	if (user != NULL)
		ulen = strlen(user);
	plen = 0U;
	if (password != NULL)
		plen = strlen(password);
	if (dlen > RDP_CREDSSP_PDU_MAX / 4U ||
	    ulen > RDP_CREDSSP_PDU_MAX / 4U ||
	    plen > RDP_CREDSSP_PDU_MAX / 4U)
		return RDP_ERR_INVAL;

	/* Computes upper bounds so secret-bearing buffers never reallocate while filled. */
	max_one = dlen;
	if (ulen > max_one)
		max_one = ulen;
	if (plen > max_one)
		max_one = plen;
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
	error = rdp_buf_reserve(&tlv, total_u16 + 64U);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_reserve(&pw_body, total_u16 + 64U);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_reserve(&pw_seq, total_u16 + 80U);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_reserve(&outer_body, total_u16 + 112U);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_reserve(out, total_u16 + 128U);
	if (error != RDP_OK)
		goto fail;

	/* Encodes [0] domainName OCTET STRING (UTF-16LE without NUL). */
	if (dlen > 0U) {
		error = rdp_utf8_to_utf16le(&u16, domain);
		if (error != RDP_OK)
			goto fail;
	}
	error = der_append_tlv(&tlv, 0x04U, u16.data, u16.len);
	if (error != RDP_OK)
		goto fail;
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
	error = der_append_tlv(&tlv, 0x04U, u16.data, u16.len);
	if (error != RDP_OK)
		goto fail;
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
	error = der_append_tlv(&tlv, 0x04U, u16.data, u16.len);
	if (error != RDP_OK)
		goto fail;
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
	error = der_append_tlv(&outer_body, 0xA0U, tlv.data, tlv.len);
	if (error != RDP_OK)
		goto fail;
	rdp_buf_clear(&tlv);
	error = der_append_tlv(&tlv, 0x04U, pw_seq.data, pw_seq.len);
	if (error != RDP_OK)
		goto fail;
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
	ok = EVP_DigestInit_ex(ctx, EVP_sha256(), NULL);
	if (ok != 1) {
		EVP_MD_CTX_free(ctx);
		return RDP_ERR_NOMEM;
	}
	ok = EVP_DigestUpdate(ctx, magic, magic_len);
	if (ok != 1) {
		EVP_MD_CTX_free(ctx);
		return RDP_ERR_NOMEM;
	}
	ok = EVP_DigestUpdate(ctx, nonce, 32U);
	if (ok != 1) {
		EVP_MD_CTX_free(ctx);
		return RDP_ERR_NOMEM;
	}
	if (key_len > 0U) {
		ok = EVP_DigestUpdate(ctx, key, key_len);
		if (ok != 1) {
			EVP_MD_CTX_free(ctx);
			return RDP_ERR_NOMEM;
		}
	}
	digest_len = 0U;
	ok = EVP_DigestFinal_ex(ctx, out, &digest_len);
	EVP_MD_CTX_free(ctx);
	if (ok != 1 || digest_len != 32U)
		return RDP_ERR_NOMEM;

	/* Succeeded: 32-byte binding hash written to out. */
	return RDP_OK;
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
	len = 0U;
	for (i = 0U; i < nbytes; i++) {
		error = rdp_read_u8(r, &b);
		if (error != RDP_OK)
			return error;
		len = (len << 8) | (size_t)b;
	}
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
	if (expected_tag != 0U && tag != expected_tag)
		return RDP_ERR_PROTO;

	/* Reads the definite length and extracts the payload slice. */
	error = der_read_len(r, &len);
	if (error != RDP_OK)
		return error;
	rem = rdp_reader_rem(r);
	if (rem < len)
		return RDP_ERR_PROTO;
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
	*out_tag = tag;

	/* Reads the definite length and extracts the payload slice. */
	error = der_read_len(r, &len);
	if (error != RDP_OK)
		return error;
	rem = rdp_reader_rem(r);
	if (rem < len)
		return RDP_ERR_PROTO;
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

	/* Encodes lengths under 128 in one octet. */
	if (len < 0x80U) {
		error = rdp_buf_append_u8(out, (uint8_t)len);
		if (error != RDP_OK)
			return error;
		return RDP_OK;
	}

	/* Encodes 1-byte long-form lengths up to 255. */
	if (len <= 0xFFU) {
		error = rdp_buf_append_u8(out, 0x81U);
		if (error != RDP_OK)
			return error;
		error = rdp_buf_append_u8(out, (uint8_t)len);
		if (error != RDP_OK)
			return error;
		return RDP_OK;
	}

	/* Encodes 2-byte long-form lengths up to 65535. */
	if (len <= 0xFFFFU) {
		error = rdp_buf_append_u8(out, 0x82U);
		if (error != RDP_OK)
			return error;
		error = rdp_buf_append_u8(out, (uint8_t)(len >> 8));
		if (error != RDP_OK)
			return error;
		error = rdp_buf_append_u8(out, (uint8_t)(len & 0xFFU));
		if (error != RDP_OK)
			return error;
		return RDP_OK;
	}

	/* Encodes 3-byte long-form lengths up to 16777215. */
	if (len <= 0xFFFFFFU) {
		error = rdp_buf_append_u8(out, 0x83U);
		if (error != RDP_OK)
			return error;
		error = rdp_buf_append_u8(out, (uint8_t)(len >> 16));
		if (error != RDP_OK)
			return error;
		error = rdp_buf_append_u8(out, (uint8_t)((len >> 8) & 0xFFU));
		if (error != RDP_OK)
			return error;
		error = rdp_buf_append_u8(out, (uint8_t)(len & 0xFFU));
		if (error != RDP_OK)
			return error;
		return RDP_OK;
	}

	/* Refuses lengths that need more than 3 length octets. */
	return RDP_ERR_INVAL;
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
