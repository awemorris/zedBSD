/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shared NTLMv2 cryptographic primitives (MD4, MD5, HMAC-MD5, RC4),
 * NTOWFv2 derivation, NTLM2 session sealing/unsealing, and security buffer
 * parsing.
 */

#include "rdp-internal.h"

#include <crypto/crypto.h>
#include <crypto/rand.h>

#include <string.h>

/* Chunk size in bytes for in-place UTF-16LE uppercasing on the stack. */
#define NTLM_UPPER_CHUNK		64U

/*
 * Incremental MD5 digest state (RFC 1321).
 */
struct ntlm_md5_ctx {
	uint32_t st[4];
	uint8_t buf[64];
	size_t buf_len;
	uint64_t total_len;
};

/* Magic constants for NTLM2 signing and sealing key derivation (MS-NLMP 3.4.5). */
static const char NTLM_MAGIC_C_SIGN[] = "session key to client-to-server signing key magic constant";
static const char NTLM_MAGIC_S_SIGN[] = "session key to server-to-client signing key magic constant";
static const char NTLM_MAGIC_C_SEAL[] = "session key to client-to-server sealing key magic constant";
static const char NTLM_MAGIC_S_SEAL[] = "session key to server-to-client sealing key magic constant";

static uint32_t rotl32(uint32_t x, uint32_t n);
static uint32_t load32_le(const uint8_t *p);
static void store32_le(uint8_t *p, uint32_t v);
static void md4_block(uint32_t st[4], const uint8_t blk[64]);
static void md5_block(uint32_t st[4], const uint8_t blk[64]);
static void md5_init(struct ntlm_md5_ctx *c);
static void md5_update(struct ntlm_md5_ctx *c, const uint8_t *data, size_t len);
static void md5_final(struct ntlm_md5_ctx *c, uint8_t out[16]);

/*
 * Computes the 16-byte MD4 digest of data (RFC 1320).
 */
void
rdp_md4(
	const uint8_t *data,
	size_t len,
	uint8_t out[16])
{
	uint32_t st[4];
	uint8_t blk[64];
	size_t off;
	size_t rem;
	uint64_t bits;

	/* Initializes the MD4 chaining registers. */
	st[0] = 0x67452301U;
	st[1] = 0xEFCDAB89U;
	st[2] = 0x98BADCFEU;
	st[3] = 0x10325476U;
	off = 0U;
	bits = (uint64_t)len * 8ULL;

	/* Processes every complete 64-byte input block. */
	while (len - off >= 64U) {
		md4_block(st, data + off);
		off += 64U;
	}

	/* Pads the trailing partial block and appends the bit length. */
	memset(blk, 0, sizeof(blk));
	rem = len - off;
	if (rem > 0U)
		memcpy(blk, data + off, rem);
	blk[rem] = 0x80U;

	/* Flushes an extra block when the length field does not fit in this block. */
	if (rem >= 56U) {
		md4_block(st, blk);
		memset(blk, 0, sizeof(blk));
	}

	/* Appends the 64-bit little-endian message bit length and compresses. */
	store32_le(blk + 56, (uint32_t)(bits & 0xFFFFFFFFULL));
	store32_le(blk + 60, (uint32_t)(bits >> 32));
	md4_block(st, blk);

	/* Serializes the final digest in little-endian order. */
	for (off = 0U; off < 4U; off++)
		store32_le(out + off * 4U, st[off]);

	/* Clears intermediate digest state that may reflect a password. */
	OPENSSL_cleanse(st, sizeof(st));
	OPENSSL_cleanse(blk, sizeof(blk));
}

/*
 * Computes the 16-byte MD5 digest over count input slices (RFC 1321).
 */
void
rdp_md5(
	const struct rdp_ntlm_part *parts,
	size_t count,
	uint8_t out[16])
{
	struct ntlm_md5_ctx ctx;
	size_t i;

	/* Initializes the MD5 digest state. */
	md5_init(&ctx);

	/* Absorbs every non-empty slice in caller order. */
	for (i = 0U; i < count; i++) {
		if (parts[i].len > 0U && parts[i].data != NULL)
			md5_update(&ctx, parts[i].data, parts[i].len);
	}

	/* Finalizes the digest and wipes the internal state. */
	md5_final(&ctx, out);
	OPENSSL_cleanse(&ctx, sizeof(ctx));
}

/*
 * Computes the 16-byte HMAC-MD5 over count input slices (RFC 2104).
 */
void
rdp_hmac_md5(
	const uint8_t *key,
	size_t key_len,
	const struct rdp_ntlm_part *parts,
	size_t count,
	uint8_t out[16])
{
	uint8_t k0[64];
	uint8_t ipad[64];
	uint8_t opad[64];
	uint8_t inner[16];
	struct ntlm_md5_ctx ctx;
	size_t i;

	/* Reduces keys longer than one block and zero-pads shorter ones. */
	memset(k0, 0, sizeof(k0));
	if (key_len > 64U) {
		md5_init(&ctx);
		md5_update(&ctx, key, key_len);
		md5_final(&ctx, k0);
	} else if (key_len > 0U && key != NULL) {
		memcpy(k0, key, key_len);
	}

	/* Derives inner and outer padded key blocks. */
	for (i = 0U; i < 64U; i++) {
		ipad[i] = (uint8_t)(k0[i] ^ 0x36U);
		opad[i] = (uint8_t)(k0[i] ^ 0x5CU);
	}

	/* Computes the inner hash over ipad followed by all input slices. */
	md5_init(&ctx);
	md5_update(&ctx, ipad, 64U);
	for (i = 0U; i < count; i++) {
		if (parts[i].len > 0U && parts[i].data != NULL)
			md5_update(&ctx, parts[i].data, parts[i].len);
	}
	md5_final(&ctx, inner);

	/* Computes the outer hash over opad followed by the inner digest. */
	md5_init(&ctx);
	md5_update(&ctx, opad, 64U);
	md5_update(&ctx, inner, 16U);
	md5_final(&ctx, out);

	/* Wipes all key material and intermediate digests on the stack. */
	OPENSSL_cleanse(k0, sizeof(k0));
	OPENSSL_cleanse(ipad, sizeof(ipad));
	OPENSSL_cleanse(opad, sizeof(opad));
	OPENSSL_cleanse(inner, sizeof(inner));
	OPENSSL_cleanse(&ctx, sizeof(ctx));
}

/*
 * Initializes an RC4 stream cipher state from key.
 */
void
rdp_rc4_init(
	struct rdp_rc4 *rc4,
	const uint8_t *key,
	size_t key_len)
{
	uint32_t i;
	uint8_t j;
	uint8_t tmp;

	/* Initializes the identity permutation. */
	for (i = 0U; i < 256U; i++)
		rc4->s[i] = (uint8_t)i;
	rc4->i = 0U;
	rc4->j = 0U;

	/* Leaves the identity permutation intact if no key bytes were supplied. */
	if (key == NULL || key_len == 0U)
		return;

	/* Runs the RC4 key-scheduling algorithm. */
	j = 0U;
	for (i = 0U; i < 256U; i++) {
		j = (uint8_t)(j + rc4->s[i] + key[i % key_len]);
		tmp = rc4->s[i];
		rc4->s[i] = rc4->s[j];
		rc4->s[j] = tmp;
	}
}

/*
 * Applies the RC4 keystream to len bytes from in into out (may alias in).
 */
void
rdp_rc4_crypt(
	struct rdp_rc4 *rc4,
	const uint8_t *in,
	uint8_t *out,
	size_t len)
{
	size_t k;
	uint8_t tmp;

	/* Generates one keystream byte per input byte. */
	for (k = 0U; k < len; k++) {
		rc4->i = (uint8_t)(rc4->i + 1U);
		rc4->j = (uint8_t)(rc4->j + rc4->s[rc4->i]);
		tmp = rc4->s[rc4->i];
		rc4->s[rc4->i] = rc4->s[rc4->j];
		rc4->s[rc4->j] = tmp;
		out[k] = (uint8_t)(in[k] ^ rc4->s[(uint8_t)(rc4->s[rc4->i] + rc4->s[rc4->j])]);
	}
}

/*
 * Erases an RC4 cipher state in memory.
 */
void
rdp_rc4_wipe(
	struct rdp_rc4 *rc4)
{
	/* Clears the permutation array and indices. */
	if (rc4 != NULL)
		OPENSSL_cleanse(rc4, sizeof(*rc4));
}

/*
 * Converts lowercase letters in a UTF-16LE buffer to uppercase in place.
 *
 * Covers ASCII, Latin-1, Latin Extended-A, Greek, Cyrillic, and fullwidth
 * Latin lowercase ranges; all other code units are left unchanged.
 */
void
rdp_ntlm_upper_utf16(
	uint8_t *utf16,
	size_t len)
{
	size_t i;
	uint16_t ch;
	uint16_t up;

	/* Rejects a missing buffer. */
	if (utf16 == NULL)
		return;

	/* Converts each complete UTF-16LE code unit in place. */
	for (i = 0U; len - i >= 2U; i += 2U) {
		ch = (uint16_t)utf16[i] | ((uint16_t)utf16[i + 1U] << 8);
		up = ch;
		if (ch >= 0x0061U && ch <= 0x007AU) {
			/* ASCII lowercase a..z. */
			up = (uint16_t)(ch - 0x0020U);
		} else if (ch >= 0x00E0U && ch <= 0x00FEU && ch != 0x00F7U) {
			/* Latin-1 lowercase letters excluding division sign U+00F7. */
			up = (uint16_t)(ch - 0x0020U);
		} else if (ch == 0x00FFU) {
			/* Latin small letter y with diaeresis -> U+0178. */
			up = 0x0178U;
		} else if (((ch >= 0x0101U && ch <= 0x0137U && ch != 0x0131U) ||
			    (ch >= 0x014BU && ch <= 0x0177U)) &&
			   (ch & 1U) != 0U) {
			/* Latin Extended-A odd lowercase letters excluding dotless i U+0131. */
			up = (uint16_t)(ch - 1U);
		} else if (((ch >= 0x013AU && ch <= 0x0148U) ||
			    (ch >= 0x017AU && ch <= 0x017EU)) &&
			   (ch & 1U) == 0U) {
			/* Latin Extended-A even lowercase letters. */
			up = (uint16_t)(ch - 1U);
		} else if (ch >= 0x03B1U && ch <= 0x03C9U && ch != 0x03C2U) {
			/* Greek lowercase letters excluding final sigma U+03C2. */
			up = (uint16_t)(ch - 0x0020U);
		} else if (ch == 0x03ACU) {
			/* Greek small letter alpha with tonos -> U+0386. */
			up = 0x0386U;
		} else if (ch >= 0x03ADU && ch <= 0x03AFU) {
			/* Greek small letters epsilon/eta/iota with tonos -> U+0388..038A. */
			up = (uint16_t)(ch - 0x0025U);
		} else if (ch == 0x03CAU || ch == 0x03CBU) {
			/* Greek small letters iota/upsilon with dialytika -> U+03AA..03AB. */
			up = (uint16_t)(ch - 0x0020U);
		} else if (ch == 0x03CCU) {
			/* Greek small letter omicron with tonos -> U+038C. */
			up = 0x038CU;
		} else if (ch == 0x03CDU || ch == 0x03CEU) {
			/* Greek small letters upsilon/omega with tonos -> U+038E..038F. */
			up = (uint16_t)(ch - 0x003FU);
		} else if (ch >= 0x0430U && ch <= 0x044FU) {
			/* Basic Cyrillic lowercase letters. */
			up = (uint16_t)(ch - 0x0020U);
		} else if (ch >= 0x0450U && ch <= 0x045FU) {
			/* Cyrillic extended lowercase letters U+0450..045F. */
			up = (uint16_t)(ch - 0x0050U);
		} else if (ch >= 0xFF41U && ch <= 0xFF5AU) {
			/* Fullwidth Latin lowercase letters. */
			up = (uint16_t)(ch - 0x0020U);
		}
		if (up != ch) {
			utf16[i] = (uint8_t)(up & 0xFFU);
			utf16[i + 1U] = (uint8_t)(up >> 8);
		}
	}
}

/*
 * Computes NTOWFv2 = HMAC-MD5(nt_hash, Upper(user_utf16) || domain_utf16).
 */
void
rdp_ntlm_ntowf_v2(
	const uint8_t nt_hash[16],
	const uint8_t *user_utf16,
	size_t user_len,
	const uint8_t *domain_utf16,
	size_t domain_len,
	uint8_t out[16])
{
	uint8_t k0[64];
	uint8_t ipad[64];
	uint8_t opad[64];
	uint8_t inner[16];
	uint8_t chunk[NTLM_UPPER_CHUNK];
	struct ntlm_md5_ctx ctx;
	size_t off;
	size_t take;
	size_t i;

	/* Prepares the 16-byte NT hash as the HMAC-MD5 key block. */
	memset(k0, 0, sizeof(k0));
	memcpy(k0, nt_hash, 16U);
	for (i = 0U; i < 64U; i++) {
		ipad[i] = (uint8_t)(k0[i] ^ 0x36U);
		opad[i] = (uint8_t)(k0[i] ^ 0x5CU);
	}

	/* Computes the inner hash while uppercasing user_utf16 in bounded stack chunks. */
	md5_init(&ctx);
	md5_update(&ctx, ipad, 64U);
	off = 0U;
	while (user_utf16 != NULL && off < user_len) {
		take = user_len - off;
		if (take > sizeof(chunk))
			take = sizeof(chunk);
		memcpy(chunk, user_utf16 + off, take);
		rdp_ntlm_upper_utf16(chunk, take);
		md5_update(&ctx, chunk, take);
		off += take;
	}
	if (domain_utf16 != NULL && domain_len > 0U)
		md5_update(&ctx, domain_utf16, domain_len);
	md5_final(&ctx, inner);

	/* Computes the outer HMAC-MD5 hash. */
	md5_init(&ctx);
	md5_update(&ctx, opad, 64U);
	md5_update(&ctx, inner, 16U);
	md5_final(&ctx, out);

	/* Wipes all stack copies of the key and user identity. */
	OPENSSL_cleanse(k0, sizeof(k0));
	OPENSSL_cleanse(ipad, sizeof(ipad));
	OPENSSL_cleanse(opad, sizeof(opad));
	OPENSSL_cleanse(inner, sizeof(inner));
	OPENSSL_cleanse(chunk, sizeof(chunk));
	OPENSSL_cleanse(&ctx, sizeof(ctx));
}

/*
 * Derives NTLM2 signing and sealing keys for one traffic direction (MS-NLMP 3.4.5).
 */
void
rdp_ntlm_derive_keys(
	const uint8_t exported_key[16],
	enum rdp_ntlm_direction direction,
	uint8_t sign_key[16],
	uint8_t seal_key[16])
{
	struct rdp_ntlm_part parts[2];
	const char *sign_magic;
	size_t sign_magic_len;
	const char *seal_magic;
	size_t seal_magic_len;

	/* Selects the direction-specific magic strings (including their trailing NUL). */
	if (direction == RDP_NTLM_CLIENT_TO_SERVER) {
		sign_magic = NTLM_MAGIC_C_SIGN;
		sign_magic_len = sizeof(NTLM_MAGIC_C_SIGN);
		seal_magic = NTLM_MAGIC_C_SEAL;
		seal_magic_len = sizeof(NTLM_MAGIC_C_SEAL);
	} else {
		sign_magic = NTLM_MAGIC_S_SIGN;
		sign_magic_len = sizeof(NTLM_MAGIC_S_SIGN);
		seal_magic = NTLM_MAGIC_S_SEAL;
		seal_magic_len = sizeof(NTLM_MAGIC_S_SEAL);
	}

	/* Derives the signing key as MD5(exported_key || sign_magic). */
	parts[0].data = exported_key;
	parts[0].len = 16U;
	parts[1].data = (const uint8_t *)sign_magic;
	parts[1].len = sign_magic_len;
	rdp_md5(parts, 2U, sign_key);

	/* Derives the sealing key as MD5(exported_key || seal_magic). */
	parts[1].data = (const uint8_t *)seal_magic;
	parts[1].len = seal_magic_len;
	rdp_md5(parts, 2U, seal_key);
}

/*
 * Initializes one direction of a sealed NTLM2 session from exported_key.
 */
void
rdp_ntlm_seal_init(
	struct rdp_ntlm_seal *seal,
	const uint8_t exported_key[16],
	enum rdp_ntlm_direction direction)
{
	uint8_t seal_key[16];

	/* Derives signing and sealing keys for the chosen direction. */
	rdp_ntlm_derive_keys(exported_key, direction, seal->sign_key, seal_key);

	/* Initializes the RC4 stream and resets the sequence counter. */
	rdp_rc4_init(&seal->rc4, seal_key, sizeof(seal_key));
	seal->seq = 0U;
	seal->key_exch = 1;

	/* Wipes the temporary sealing key on the stack. */
	OPENSSL_cleanse(seal_key, sizeof(seal_key));
}

/*
 * Seals plain with NTLM2 confidentiality and integrity (MS-NLMP 3.4.4.2).
 */
int
rdp_ntlm_seal_message(
	struct rdp_ntlm_seal *seal,
	const uint8_t *plain,
	size_t len,
	struct rdp_buf *out)
{
	uint8_t seq_le[4];
	uint8_t mac[16];
	uint8_t enc_mac[8];
	uint8_t sig[16];
	struct rdp_ntlm_part parts[2];
	int error;

	/* Validates required arguments and prevents size wrap-around. */
	if (seal == NULL || out == NULL || (plain == NULL && len > 0U))
		return RDP_ERR_INVAL;
	if (len > RDP_MAX_PDU_SIZE - 16U)
		return RDP_ERR_NOMEM;

	/* Reserves room for the 16-byte signature plus ciphertext up front. */
	rdp_buf_clear(out);
	error = rdp_buf_reserve(out, 16U + len);
	if (error != RDP_OK)
		return error;
	error = rdp_buf_append_zeros(out, 16U + len);
	if (error != RDP_OK)
		return error;

	/* Encrypts the payload first so the checksum uses the subsequent keystream bytes. */
	if (len > 0U)
		rdp_rc4_crypt(&seal->rc4, plain, out->data + 16U, len);

	/* Computes HMAC-MD5(sign_key, seq_le || plain) and encrypts the first 8 bytes when KEY_EXCH is set. */
	store32_le(seq_le, seal->seq);
	parts[0].data = seq_le;
	parts[0].len = sizeof(seq_le);
	parts[1].data = plain;
	parts[1].len = len;
	rdp_hmac_md5(seal->sign_key, sizeof(seal->sign_key), parts, 2U, mac);
	if (seal->key_exch != 0) {
		rdp_rc4_crypt(&seal->rc4, mac, enc_mac, sizeof(enc_mac));
	} else {
		memcpy(enc_mac, mac, sizeof(enc_mac));
	}

	/* Writes the 16-byte NTLMSSP_MESSAGE_SIGNATURE header and advances the sequence number. */
	store32_le(sig, 1U);
	memcpy(sig + 4U, enc_mac, sizeof(enc_mac));
	memcpy(sig + 12U, seq_le, sizeof(seq_le));
	memcpy(out->data, sig, sizeof(sig));
	seal->seq++;

	/* Wipes intermediate MAC bytes on the stack. */
	OPENSSL_cleanse(mac, sizeof(mac));
	OPENSSL_cleanse(enc_mac, sizeof(enc_mac));

	/* Succeeded: sealed message written to out. */
	return RDP_OK;
}

/*
 * Unseals and authenticates an NTLM2 sealed message into plain.
 *
 * Callers should pass a freshly initialized rdp_buf (rdp_buf_init) and erase
 * it with rdp_buf_wipe after use so no growth leaves prior plaintext behind.
 */
int
rdp_ntlm_unseal_message(
	struct rdp_ntlm_seal *seal,
	const uint8_t *sealed,
	size_t len,
	struct rdp_buf *plain)
{
	uint8_t seq_le[4];
	uint8_t mac[16];
	uint8_t enc_mac[8];
	struct rdp_ntlm_part parts[2];
	const uint8_t *sig;
	const uint8_t *ct;
	size_t ct_len;
	uint32_t sig_ver;
	uint32_t sig_seq;
	int diff;
	int error;

	/* Validates arguments and verifies the signature header length, version, and sequence. */
	if (seal == NULL || sealed == NULL || plain == NULL)
		return RDP_ERR_INVAL;
	if (len < 16U)
		return RDP_ERR_PROTO;
	sig = sealed;
	ct = sealed + 16U;
	ct_len = len - 16U;
	sig_ver = load32_le(sig);
	sig_seq = load32_le(sig + 12U);
	if (sig_ver != 1U || sig_seq != seal->seq)
		return RDP_ERR_PROTO;

	/* Clears any prior bytes and allocates exact plaintext room up front so no growth leaves copies behind. */
	if (plain->data != NULL)
		OPENSSL_cleanse(plain->data, plain->cap);
	rdp_buf_clear(plain);
	if (ct_len > 0U) {
		error = rdp_buf_reserve(plain, ct_len);
		if (error != RDP_OK)
			return error;
		error = rdp_buf_append_zeros(plain, ct_len);
		if (error != RDP_OK)
			return error;
		rdp_rc4_crypt(&seal->rc4, ct, plain->data, ct_len);
	}

	/* Computes the expected checksum over seq_le || plaintext. */
	store32_le(seq_le, seal->seq);
	parts[0].data = seq_le;
	parts[0].len = sizeof(seq_le);
	parts[1].data = plain->data;
	parts[1].len = plain->len;
	rdp_hmac_md5(seal->sign_key, sizeof(seal->sign_key), parts, 2U, mac);
	if (seal->key_exch != 0) {
		rdp_rc4_crypt(&seal->rc4, mac, enc_mac, sizeof(enc_mac));
	} else {
		memcpy(enc_mac, mac, sizeof(enc_mac));
	}

	/* Verifies the 8-byte checksum in constant time and wipes plaintext on mismatch. */
	diff = CRYPTO_memcmp(enc_mac, sig + 4U, sizeof(enc_mac));
	OPENSSL_cleanse(mac, sizeof(mac));
	OPENSSL_cleanse(enc_mac, sizeof(enc_mac));
	if (diff != 0) {
		if (plain->data != NULL)
			OPENSSL_cleanse(plain->data, plain->cap);
		rdp_buf_clear(plain);
		return RDP_ERR_AUTH;
	}

	/* Advances the sequence number after verification succeeds. */
	seal->seq++;

	/* Succeeded: authenticated plaintext written to plain. */
	return RDP_OK;
}

/*
 * Erases all secret keys and stream state in an NTLM2 seal context.
 */
void
rdp_ntlm_seal_wipe(
	struct rdp_ntlm_seal *seal)
{
	/* Clears the entire seal state structure. */
	if (seal != NULL)
		OPENSSL_cleanse(seal, sizeof(*seal));
}

/*
 * Parses an 8-byte NTLM security buffer descriptor (len, maxlen, offset) inside msg.
 */
int
rdp_ntlm_read_secbuf(
	const uint8_t *msg,
	size_t msg_len,
	size_t hdr_off,
	const uint8_t **out_ptr,
	size_t *out_len)
{
	uint16_t slen;
	uint32_t soff;

	/* Validates outputs and bounds-checks the descriptor using subtraction. */
	if (msg == NULL || out_ptr == NULL || out_len == NULL)
		return RDP_ERR_INVAL;
	if (msg_len < 8U || hdr_off > msg_len - 8U)
		return RDP_ERR_PROTO;

	/* Decodes the payload length and offset and verifies they stay inside msg. */
	slen = (uint16_t)msg[hdr_off] | ((uint16_t)msg[hdr_off + 1U] << 8);
	soff = load32_le(msg + hdr_off + 4U);
	if ((size_t)soff > msg_len || (size_t)slen > msg_len - (size_t)soff)
		return RDP_ERR_PROTO;
	*out_ptr = msg + soff;
	*out_len = (size_t)slen;

	/* Succeeded: slice located inside msg. */
	return RDP_OK;
}

/*
 * Validates an NTLMSSP AV_PAIR list up to MsvAvEOL within 16 KiB and 64 pairs.
 */
int
rdp_ntlm_validate_av_pairs(
	const uint8_t *av,
	size_t av_len,
	size_t *out_consumed)
{
	size_t off;
	size_t count;
	uint16_t av_id;
	uint16_t pair_len;

	/* Rejects missing buffer or oversized list. */
	if (av == NULL)
		return RDP_ERR_INVAL;
	if (av_len > RDP_NTLM_AV_MAX_BYTES)
		return RDP_ERR_PROTO;

	/* Walks pairs using subtraction bounds checks until MsvAvEOL. */
	off = 0U;
	count = 0U;
	while (av_len - off >= 4U) {
		av_id = (uint16_t)av[off] | ((uint16_t)av[off + 1U] << 8);
		pair_len = (uint16_t)av[off + 2U] | ((uint16_t)av[off + 3U] << 8);
		off += 4U;
		if (av_len - off < (size_t)pair_len)
			return RDP_ERR_PROTO;
		off += (size_t)pair_len;
		if (av_id == RDP_NTLM_AV_EOL) {
			if (pair_len != 0U)
				return RDP_ERR_PROTO;
			if (out_consumed != NULL)
				*out_consumed = off;

			/* Succeeded: well-formed AV_PAIR list ending at MsvAvEOL. */
			return RDP_OK;
		}
		count++;
		if (count > RDP_NTLM_AV_MAX_COUNT)
			return RDP_ERR_PROTO;
	}

	/* Missing MsvAvEOL terminator. */
	return RDP_ERR_PROTO;
}

/*
 * Computes the 16-byte NTLM NT hash = MD4(UTF16LE(password)).
 */
void
rdp_ntlm_nt_hash(
	const char *password,
	uint8_t out[16])
{
	struct rdp_buf u16;
	size_t plen;
	int rand_ok;
	int error;

	/* Reserves the full UTF-16LE upper bound at once so no growth leaves a copy behind. */
	plen = 0U;
	if (password != NULL)
		plen = strlen(password);
	rdp_buf_init(&u16);
	if (plen > (RDP_MAX_PDU_SIZE - 2U) / 2U) {
		error = RDP_ERR_INVAL;
	} else {
		error = rdp_buf_reserve(&u16, plen * 2U + 2U);
		if (error == RDP_OK && password != NULL)
			error = rdp_utf8_to_utf16le(&u16, password);
	}

	/* A password that is not valid UTF-8 yields an unmatchable CSPRNG hash. */
	if (error != RDP_OK) {
		rand_ok = RAND_bytes(out, 16);
		if (rand_ok != 1)
			memset(out, 0, 16U);
	} else {
		rdp_md4(u16.data, u16.len, out);
	}

	/* Wipes and frees the UTF-16LE password buffer. */
	rdp_buf_wipe(&u16);
}

/* Rotates a 32-bit word left by n bits. */
static uint32_t
rotl32(
	uint32_t x,
	uint32_t n)
{
	/* Combines shifted high and wrapped low bits. */
	return (x << n) | (x >> (32U - n));
}

/* Loads a 32-bit little-endian integer from p. */
static uint32_t
load32_le(
	const uint8_t *p)
{
	/* Reconstructs the word in little-endian order. */
	return (uint32_t)p[0] |
	       ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

/* Stores a 32-bit integer in little-endian byte order at p. */
static void
store32_le(
	uint8_t *p,
	uint32_t v)
{
	/* Writes bytes from least significant to most significant. */
	p[0] = (uint8_t)(v & 0xFFU);
	p[1] = (uint8_t)((v >> 8) & 0xFFU);
	p[2] = (uint8_t)((v >> 16) & 0xFFU);
	p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

/* Processes one 64-byte MD4 compression block. */
static void
md4_block(
	uint32_t st[4],
	const uint8_t blk[64])
{
	static const uint32_t r1[16] = {
		3, 7, 11, 19, 3, 7, 11, 19, 3, 7, 11, 19, 3, 7, 11, 19
	};
	static const uint32_t idx2[16] = {
		0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15
	};
	static const uint32_t r2[16] = {
		3, 5, 9, 13, 3, 5, 9, 13, 3, 5, 9, 13, 3, 5, 9, 13
	};
	static const uint32_t idx3[16] = {
		0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15
	};
	static const uint32_t r3[16] = {
		3, 9, 11, 15, 3, 9, 11, 15, 3, 9, 11, 15, 3, 9, 11, 15
	};
	uint32_t x[16];
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;
	uint32_t i;
	uint32_t f;
	uint32_t t;

	/* Unpacks the 16 little-endian message words. */
	for (i = 0U; i < 16U; i++)
		x[i] = load32_le(blk + i * 4U);

	/* Loads the working chaining registers. */
	a = st[0];
	b = st[1];
	c = st[2];
	d = st[3];

	/* Runs MD4 round 1. */
	for (i = 0U; i < 16U; i++) {
		f = (b & c) | ((~b) & d);
		t = rotl32(a + f + x[i], r1[i]);
		a = d;
		d = c;
		c = b;
		b = t;
	}

	/* Runs MD4 round 2. */
	for (i = 0U; i < 16U; i++) {
		f = (b & c) | (b & d) | (c & d);
		t = rotl32(a + f + x[idx2[i]] + 0x5A827999U, r2[i]);
		a = d;
		d = c;
		c = b;
		b = t;
	}

	/* Runs MD4 round 3. */
	for (i = 0U; i < 16U; i++) {
		f = b ^ c ^ d;
		t = rotl32(a + f + x[idx3[i]] + 0x6ED9EBA1U, r3[i]);
		a = d;
		d = c;
		c = b;
		b = t;
	}

	/* Adds the compressed state back into the chaining variables. */
	st[0] += a;
	st[1] += b;
	st[2] += c;
	st[3] += d;

	/* Clears message words on the stack. */
	OPENSSL_cleanse(x, sizeof(x));
}

/* Processes one 64-byte MD5 compression block. */
static void
md5_block(
	uint32_t st[4],
	const uint8_t blk[64])
{
	static const uint32_t k[64] = {
		0xD76AA478U, 0xE8C7B756U, 0x242070DBU, 0xC1BDCEEEU,
		0xF57C0FAFU, 0x4787C62AU, 0xA8304613U, 0xFD469501U,
		0x698098D8U, 0x8B44F7AFU, 0xFFFF5BB1U, 0x895CD7BEU,
		0x6B901122U, 0xFD987193U, 0xA679438EU, 0x49B40821U,
		0xF61E2562U, 0xC040B340U, 0x265E5A51U, 0xE9B6C7AAU,
		0xD62F105DU, 0x02441453U, 0xD8A1E681U, 0xE7D3FBC8U,
		0x21E1CDE6U, 0xC33707D6U, 0xF4D50D87U, 0x455A14EDU,
		0xA9E3E905U, 0xFCEFA3F8U, 0x676F02D9U, 0x8D2A4C8AU,
		0xFFFA3942U, 0x8771F681U, 0x6D9D6122U, 0xFDE5380CU,
		0xA4BEEA44U, 0x4BDECFA9U, 0xF6BB4B60U, 0xBEBFBC70U,
		0x289B7EC6U, 0xEAA127FAU, 0xD4EF3085U, 0x04881D05U,
		0xD9D4D039U, 0xE6DB99E5U, 0x1FA27CF8U, 0xC4AC5665U,
		0xF4292244U, 0x432AFF97U, 0xAB9423A7U, 0xFC93A039U,
		0x655B59C3U, 0x8F0CCC92U, 0xFFEFF47DU, 0x85845DD1U,
		0x6FA87E4FU, 0xFE2CE6E0U, 0xA3014314U, 0x4E0811A1U,
		0xF7537E82U, 0xBD3AF235U, 0x2AD7D2BBU, 0xEB86D391U
	};
	static const uint32_t s[64] = {
		7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
		5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
		4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
		6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21
	};
	uint32_t m[16];
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;
	uint32_t i;
	uint32_t f;
	uint32_t g;
	uint32_t t;

	/* Unpacks the 16 little-endian message words. */
	for (i = 0U; i < 16U; i++)
		m[i] = load32_le(blk + i * 4U);

	/* Loads the working chaining registers. */
	a = st[0];
	b = st[1];
	c = st[2];
	d = st[3];

	/* Runs all 64 MD5 compression steps. */
	for (i = 0U; i < 64U; i++) {
		if (i < 16U) {
			f = (b & c) | ((~b) & d);
			g = i;
		} else if (i < 32U) {
			f = (d & b) | ((~d) & c);
			g = (5U * i + 1U) & 15U;
		} else if (i < 48U) {
			f = b ^ c ^ d;
			g = (3U * i + 5U) & 15U;
		} else {
			f = c ^ (b | (~d));
			g = (7U * i) & 15U;
		}
		t = d;
		d = c;
		c = b;
		b = b + rotl32(a + f + k[i] + m[g], s[i]);
		a = t;
	}

	/* Adds the compressed state back into the chaining variables. */
	st[0] += a;
	st[1] += b;
	st[2] += c;
	st[3] += d;

	/* Clears message words on the stack. */
	OPENSSL_cleanse(m, sizeof(m));
}

/* Initializes an incremental MD5 context. */
static void
md5_init(
	struct ntlm_md5_ctx *c)
{
	/* Sets the RFC 1321 initial chaining values and clears counters. */
	c->st[0] = 0x67452301U;
	c->st[1] = 0xEFCDAB89U;
	c->st[2] = 0x98BADCFEU;
	c->st[3] = 0x10325476U;
	c->buf_len = 0U;
	c->total_len = 0ULL;
}

/* Feeds len bytes of data into an incremental MD5 context. */
static void
md5_update(
	struct ntlm_md5_ctx *c,
	const uint8_t *data,
	size_t len)
{
	size_t off;
	size_t take;

	/* Advances total byte count and fills any buffered partial block first. */
	off = 0U;
	c->total_len += (uint64_t)len;
	if (c->buf_len > 0U && len >= 64U - c->buf_len) {
		take = 64U - c->buf_len;
		memcpy(c->buf + c->buf_len, data, take);
		md5_block(c->st, c->buf);
		c->buf_len = 0U;
		off = take;
	}

	/* Compresses full 64-byte blocks directly from the input slice. */
	while (len - off >= 64U) {
		md5_block(c->st, data + off);
		off += 64U;
	}

	/* Saves remaining trailing bytes for the next update or finalization. */
	if (off < len) {
		memcpy(c->buf + c->buf_len, data + off, len - off);
		c->buf_len += len - off;
	}
}

/* Finalizes an MD5 context and writes the 16-byte digest to out. */
static void
md5_final(
	struct ntlm_md5_ctx *c,
	uint8_t out[16])
{
	uint64_t bits;
	size_t i;

	/* Appends the 0x80 padding byte and flushes an overflowed final block. */
	bits = c->total_len * 8ULL;
	c->buf[c->buf_len++] = 0x80U;
	if (c->buf_len > 56U) {
		while (c->buf_len < 64U)
			c->buf[c->buf_len++] = 0U;
		md5_block(c->st, c->buf);
		c->buf_len = 0U;
	}

	/* Zero-pads to byte 56, appends the 64-bit little-endian length, and compresses. */
	while (c->buf_len < 56U)
		c->buf[c->buf_len++] = 0U;

	/* Stores the total bit count and compresses the final block. */
	store32_le(c->buf + 56, (uint32_t)(bits & 0xFFFFFFFFULL));
	store32_le(c->buf + 60, (uint32_t)(bits >> 32));
	md5_block(c->st, c->buf);

	/* Serializes the final digest in little-endian order. */
	for (i = 0U; i < 4U; i++)
		store32_le(out + i * 4U, c->st[i]);
}
