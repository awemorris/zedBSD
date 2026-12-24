/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Blowfish, encryption only, and the key derivation bcrypt_pbkdf.
 *
 * Every word built from bytes here is big-endian; the one place that is
 * not, the output of the 32-byte hash, says so.  Bytes and words are
 * converted with shifts, so the host's byte order does not matter.
 */

#include <string.h>

#include "ssh-bcrypt.h"
#include "ssh-crypto.h"

/* The words of one SHA-512 value, which stir the first key schedule of a hash. */
#define BCRYPT_STIR_WORDS	(SSH_SHA512_SIZE / 4U)

/* The pairs of key schedules, salt then passphrase, after a hash's first one. */
#define BCRYPT_KEY_PASSES	64U

/* The words of the fixed text a hash encrypts, and how often each block of it is encrypted. */
#define BCRYPT_TEXT_WORDS	(SSH_BCRYPT_HASH / 4U)
#define BCRYPT_TEXT_PASSES	64U

/* How many output blocks are computed side by side: two, as many as the _pair functions take. */
#define BCRYPT_LANES		2U

/*
 * What one output block of a derivation needs while it is computed.
 *
 * All of it is secret.  It lives inside struct bcrypt_work and is wiped
 * with it.
 */
struct bcrypt_lane {
	/* The Blowfish state the current hash builds. */
	struct ssh_blowfish state;

	/*
	 * The hash's salt side, SHA-512 as words: all 16 stir the first
	 * key schedule, and as a key it gives 18 words, cycling after the 16th.
	 */
	uint32_t salt_words[SSH_BLOWFISH_P];

	/* The block the key schedule chains through. */
	uint32_t chain[2];

	/* The fixed text while it is encrypted. */
	uint32_t text[BCRYPT_TEXT_WORDS];

	/* The latest hash h, and the XOR t of all of them so far. */
	uint8_t hash[SSH_BCRYPT_HASH];
	uint8_t sum[SSH_BCRYPT_HASH];
};

/*
 * The working memory of one derivation.
 *
 * Keeping it in one object lets a single wipe cover every secret on every
 * path out of the derivation.
 */
struct bcrypt_work {
	struct bcrypt_lane lane[BCRYPT_LANES];

	/*
	 * SHA-512 of the passphrase as the 18 words it gives as a key.  The
	 * same for every hash, so it is turned into words only once.
	 */
	uint32_t pass_words[SSH_BLOWFISH_P];

	/* The latest SHA-512 value. */
	uint8_t digest[SSH_SHA512_SIZE];

	/* The salt followed by the four bytes of a block number. */
	uint8_t message[SSH_BCRYPT_SALT_MAX + 4U];
};

/*
 * Blowfish's state before any key: the first 1042 words of the fractional
 * part of pi.  Constant; userland/base/ssh/tools/make-pi-table.py computes
 * it and checks this copy.
 *
 * Values referenced: B. Schneier, "Description of a New Variable-Length
 * Key, 64-Bit Block Cipher (Blowfish)", Fast Software Encryption, 1993.
 */
static const struct ssh_blowfish blowfish_initial = {
	{
		0x243f6a88U, 0x85a308d3U, 0x13198a2eU, 0x03707344U, 0xa4093822U, 0x299f31d0U,
		0x082efa98U, 0xec4e6c89U, 0x452821e6U, 0x38d01377U, 0xbe5466cfU, 0x34e90c6cU,
		0xc0ac29b7U, 0xc97c50ddU, 0x3f84d5b5U, 0xb5470917U, 0x9216d5d9U, 0x8979fb1bU
	},
	{
		{
			0xd1310ba6U, 0x98dfb5acU, 0x2ffd72dbU, 0xd01adfb7U, 0xb8e1afedU, 0x6a267e96U,
			0xba7c9045U, 0xf12c7f99U, 0x24a19947U, 0xb3916cf7U, 0x0801f2e2U, 0x858efc16U,
			0x636920d8U, 0x71574e69U, 0xa458fea3U, 0xf4933d7eU, 0x0d95748fU, 0x728eb658U,
			0x718bcd58U, 0x82154aeeU, 0x7b54a41dU, 0xc25a59b5U, 0x9c30d539U, 0x2af26013U,
			0xc5d1b023U, 0x286085f0U, 0xca417918U, 0xb8db38efU, 0x8e79dcb0U, 0x603a180eU,
			0x6c9e0e8bU, 0xb01e8a3eU, 0xd71577c1U, 0xbd314b27U, 0x78af2fdaU, 0x55605c60U,
			0xe65525f3U, 0xaa55ab94U, 0x57489862U, 0x63e81440U, 0x55ca396aU, 0x2aab10b6U,
			0xb4cc5c34U, 0x1141e8ceU, 0xa15486afU, 0x7c72e993U, 0xb3ee1411U, 0x636fbc2aU,
			0x2ba9c55dU, 0x741831f6U, 0xce5c3e16U, 0x9b87931eU, 0xafd6ba33U, 0x6c24cf5cU,
			0x7a325381U, 0x28958677U, 0x3b8f4898U, 0x6b4bb9afU, 0xc4bfe81bU, 0x66282193U,
			0x61d809ccU, 0xfb21a991U, 0x487cac60U, 0x5dec8032U, 0xef845d5dU, 0xe98575b1U,
			0xdc262302U, 0xeb651b88U, 0x23893e81U, 0xd396acc5U, 0x0f6d6ff3U, 0x83f44239U,
			0x2e0b4482U, 0xa4842004U, 0x69c8f04aU, 0x9e1f9b5eU, 0x21c66842U, 0xf6e96c9aU,
			0x670c9c61U, 0xabd388f0U, 0x6a51a0d2U, 0xd8542f68U, 0x960fa728U, 0xab5133a3U,
			0x6eef0b6cU, 0x137a3be4U, 0xba3bf050U, 0x7efb2a98U, 0xa1f1651dU, 0x39af0176U,
			0x66ca593eU, 0x82430e88U, 0x8cee8619U, 0x456f9fb4U, 0x7d84a5c3U, 0x3b8b5ebeU,
			0xe06f75d8U, 0x85c12073U, 0x401a449fU, 0x56c16aa6U, 0x4ed3aa62U, 0x363f7706U,
			0x1bfedf72U, 0x429b023dU, 0x37d0d724U, 0xd00a1248U, 0xdb0fead3U, 0x49f1c09bU,
			0x075372c9U, 0x80991b7bU, 0x25d479d8U, 0xf6e8def7U, 0xe3fe501aU, 0xb6794c3bU,
			0x976ce0bdU, 0x04c006baU, 0xc1a94fb6U, 0x409f60c4U, 0x5e5c9ec2U, 0x196a2463U,
			0x68fb6fafU, 0x3e6c53b5U, 0x1339b2ebU, 0x3b52ec6fU, 0x6dfc511fU, 0x9b30952cU,
			0xcc814544U, 0xaf5ebd09U, 0xbee3d004U, 0xde334afdU, 0x660f2807U, 0x192e4bb3U,
			0xc0cba857U, 0x45c8740fU, 0xd20b5f39U, 0xb9d3fbdbU, 0x5579c0bdU, 0x1a60320aU,
			0xd6a100c6U, 0x402c7279U, 0x679f25feU, 0xfb1fa3ccU, 0x8ea5e9f8U, 0xdb3222f8U,
			0x3c7516dfU, 0xfd616b15U, 0x2f501ec8U, 0xad0552abU, 0x323db5faU, 0xfd238760U,
			0x53317b48U, 0x3e00df82U, 0x9e5c57bbU, 0xca6f8ca0U, 0x1a87562eU, 0xdf1769dbU,
			0xd542a8f6U, 0x287effc3U, 0xac6732c6U, 0x8c4f5573U, 0x695b27b0U, 0xbbca58c8U,
			0xe1ffa35dU, 0xb8f011a0U, 0x10fa3d98U, 0xfd2183b8U, 0x4afcb56cU, 0x2dd1d35bU,
			0x9a53e479U, 0xb6f84565U, 0xd28e49bcU, 0x4bfb9790U, 0xe1ddf2daU, 0xa4cb7e33U,
			0x62fb1341U, 0xcee4c6e8U, 0xef20cadaU, 0x36774c01U, 0xd07e9efeU, 0x2bf11fb4U,
			0x95dbda4dU, 0xae909198U, 0xeaad8e71U, 0x6b93d5a0U, 0xd08ed1d0U, 0xafc725e0U,
			0x8e3c5b2fU, 0x8e7594b7U, 0x8ff6e2fbU, 0xf2122b64U, 0x8888b812U, 0x900df01cU,
			0x4fad5ea0U, 0x688fc31cU, 0xd1cff191U, 0xb3a8c1adU, 0x2f2f2218U, 0xbe0e1777U,
			0xea752dfeU, 0x8b021fa1U, 0xe5a0cc0fU, 0xb56f74e8U, 0x18acf3d6U, 0xce89e299U,
			0xb4a84fe0U, 0xfd13e0b7U, 0x7cc43b81U, 0xd2ada8d9U, 0x165fa266U, 0x80957705U,
			0x93cc7314U, 0x211a1477U, 0xe6ad2065U, 0x77b5fa86U, 0xc75442f5U, 0xfb9d35cfU,
			0xebcdaf0cU, 0x7b3e89a0U, 0xd6411bd3U, 0xae1e7e49U, 0x00250e2dU, 0x2071b35eU,
			0x226800bbU, 0x57b8e0afU, 0x2464369bU, 0xf009b91eU, 0x5563911dU, 0x59dfa6aaU,
			0x78c14389U, 0xd95a537fU, 0x207d5ba2U, 0x02e5b9c5U, 0x83260376U, 0x6295cfa9U,
			0x11c81968U, 0x4e734a41U, 0xb3472dcaU, 0x7b14a94aU, 0x1b510052U, 0x9a532915U,
			0xd60f573fU, 0xbc9bc6e4U, 0x2b60a476U, 0x81e67400U, 0x08ba6fb5U, 0x571be91fU,
			0xf296ec6bU, 0x2a0dd915U, 0xb6636521U, 0xe7b9f9b6U, 0xff34052eU, 0xc5855664U,
			0x53b02d5dU, 0xa99f8fa1U, 0x08ba4799U, 0x6e85076aU
		},
		{
			0x4b7a70e9U, 0xb5b32944U, 0xdb75092eU, 0xc4192623U, 0xad6ea6b0U, 0x49a7df7dU,
			0x9cee60b8U, 0x8fedb266U, 0xecaa8c71U, 0x699a17ffU, 0x5664526cU, 0xc2b19ee1U,
			0x193602a5U, 0x75094c29U, 0xa0591340U, 0xe4183a3eU, 0x3f54989aU, 0x5b429d65U,
			0x6b8fe4d6U, 0x99f73fd6U, 0xa1d29c07U, 0xefe830f5U, 0x4d2d38e6U, 0xf0255dc1U,
			0x4cdd2086U, 0x8470eb26U, 0x6382e9c6U, 0x021ecc5eU, 0x09686b3fU, 0x3ebaefc9U,
			0x3c971814U, 0x6b6a70a1U, 0x687f3584U, 0x52a0e286U, 0xb79c5305U, 0xaa500737U,
			0x3e07841cU, 0x7fdeae5cU, 0x8e7d44ecU, 0x5716f2b8U, 0xb03ada37U, 0xf0500c0dU,
			0xf01c1f04U, 0x0200b3ffU, 0xae0cf51aU, 0x3cb574b2U, 0x25837a58U, 0xdc0921bdU,
			0xd19113f9U, 0x7ca92ff6U, 0x94324773U, 0x22f54701U, 0x3ae5e581U, 0x37c2dadcU,
			0xc8b57634U, 0x9af3dda7U, 0xa9446146U, 0x0fd0030eU, 0xecc8c73eU, 0xa4751e41U,
			0xe238cd99U, 0x3bea0e2fU, 0x3280bba1U, 0x183eb331U, 0x4e548b38U, 0x4f6db908U,
			0x6f420d03U, 0xf60a04bfU, 0x2cb81290U, 0x24977c79U, 0x5679b072U, 0xbcaf89afU,
			0xde9a771fU, 0xd9930810U, 0xb38bae12U, 0xdccf3f2eU, 0x5512721fU, 0x2e6b7124U,
			0x501adde6U, 0x9f84cd87U, 0x7a584718U, 0x7408da17U, 0xbc9f9abcU, 0xe94b7d8cU,
			0xec7aec3aU, 0xdb851dfaU, 0x63094366U, 0xc464c3d2U, 0xef1c1847U, 0x3215d908U,
			0xdd433b37U, 0x24c2ba16U, 0x12a14d43U, 0x2a65c451U, 0x50940002U, 0x133ae4ddU,
			0x71dff89eU, 0x10314e55U, 0x81ac77d6U, 0x5f11199bU, 0x043556f1U, 0xd7a3c76bU,
			0x3c11183bU, 0x5924a509U, 0xf28fe6edU, 0x97f1fbfaU, 0x9ebabf2cU, 0x1e153c6eU,
			0x86e34570U, 0xeae96fb1U, 0x860e5e0aU, 0x5a3e2ab3U, 0x771fe71cU, 0x4e3d06faU,
			0x2965dcb9U, 0x99e71d0fU, 0x803e89d6U, 0x5266c825U, 0x2e4cc978U, 0x9c10b36aU,
			0xc6150ebaU, 0x94e2ea78U, 0xa5fc3c53U, 0x1e0a2df4U, 0xf2f74ea7U, 0x361d2b3dU,
			0x1939260fU, 0x19c27960U, 0x5223a708U, 0xf71312b6U, 0xebadfe6eU, 0xeac31f66U,
			0xe3bc4595U, 0xa67bc883U, 0xb17f37d1U, 0x018cff28U, 0xc332ddefU, 0xbe6c5aa5U,
			0x65582185U, 0x68ab9802U, 0xeecea50fU, 0xdb2f953bU, 0x2aef7dadU, 0x5b6e2f84U,
			0x1521b628U, 0x29076170U, 0xecdd4775U, 0x619f1510U, 0x13cca830U, 0xeb61bd96U,
			0x0334fe1eU, 0xaa0363cfU, 0xb5735c90U, 0x4c70a239U, 0xd59e9e0bU, 0xcbaade14U,
			0xeecc86bcU, 0x60622ca7U, 0x9cab5cabU, 0xb2f3846eU, 0x648b1eafU, 0x19bdf0caU,
			0xa02369b9U, 0x655abb50U, 0x40685a32U, 0x3c2ab4b3U, 0x319ee9d5U, 0xc021b8f7U,
			0x9b540b19U, 0x875fa099U, 0x95f7997eU, 0x623d7da8U, 0xf837889aU, 0x97e32d77U,
			0x11ed935fU, 0x16681281U, 0x0e358829U, 0xc7e61fd6U, 0x96dedfa1U, 0x7858ba99U,
			0x57f584a5U, 0x1b227263U, 0x9b83c3ffU, 0x1ac24696U, 0xcdb30aebU, 0x532e3054U,
			0x8fd948e4U, 0x6dbc3128U, 0x58ebf2efU, 0x34c6ffeaU, 0xfe28ed61U, 0xee7c3c73U,
			0x5d4a14d9U, 0xe864b7e3U, 0x42105d14U, 0x203e13e0U, 0x45eee2b6U, 0xa3aaabeaU,
			0xdb6c4f15U, 0xfacb4fd0U, 0xc742f442U, 0xef6abbb5U, 0x654f3b1dU, 0x41cd2105U,
			0xd81e799eU, 0x86854dc7U, 0xe44b476aU, 0x3d816250U, 0xcf62a1f2U, 0x5b8d2646U,
			0xfc8883a0U, 0xc1c7b6a3U, 0x7f1524c3U, 0x69cb7492U, 0x47848a0bU, 0x5692b285U,
			0x095bbf00U, 0xad19489dU, 0x1462b174U, 0x23820e00U, 0x58428d2aU, 0x0c55f5eaU,
			0x1dadf43eU, 0x233f7061U, 0x3372f092U, 0x8d937e41U, 0xd65fecf1U, 0x6c223bdbU,
			0x7cde3759U, 0xcbee7460U, 0x4085f2a7U, 0xce77326eU, 0xa6078084U, 0x19f8509eU,
			0xe8efd855U, 0x61d99735U, 0xa969a7aaU, 0xc50c06c2U, 0x5a04abfcU, 0x800bcadcU,
			0x9e447a2eU, 0xc3453484U, 0xfdd56705U, 0x0e1e9ec9U, 0xdb73dbd3U, 0x105588cdU,
			0x675fda79U, 0xe3674340U, 0xc5c43465U, 0x713e38d8U, 0x3d28f89eU, 0xf16dff20U,
			0x153e21e7U, 0x8fb03d4aU, 0xe6e39f2bU, 0xdb83adf7U
		},
		{
			0xe93d5a68U, 0x948140f7U, 0xf64c261cU, 0x94692934U, 0x411520f7U, 0x7602d4f7U,
			0xbcf46b2eU, 0xd4a20068U, 0xd4082471U, 0x3320f46aU, 0x43b7d4b7U, 0x500061afU,
			0x1e39f62eU, 0x97244546U, 0x14214f74U, 0xbf8b8840U, 0x4d95fc1dU, 0x96b591afU,
			0x70f4ddd3U, 0x66a02f45U, 0xbfbc09ecU, 0x03bd9785U, 0x7fac6dd0U, 0x31cb8504U,
			0x96eb27b3U, 0x55fd3941U, 0xda2547e6U, 0xabca0a9aU, 0x28507825U, 0x530429f4U,
			0x0a2c86daU, 0xe9b66dfbU, 0x68dc1462U, 0xd7486900U, 0x680ec0a4U, 0x27a18deeU,
			0x4f3ffea2U, 0xe887ad8cU, 0xb58ce006U, 0x7af4d6b6U, 0xaace1e7cU, 0xd3375fecU,
			0xce78a399U, 0x406b2a42U, 0x20fe9e35U, 0xd9f385b9U, 0xee39d7abU, 0x3b124e8bU,
			0x1dc9faf7U, 0x4b6d1856U, 0x26a36631U, 0xeae397b2U, 0x3a6efa74U, 0xdd5b4332U,
			0x6841e7f7U, 0xca7820fbU, 0xfb0af54eU, 0xd8feb397U, 0x454056acU, 0xba489527U,
			0x55533a3aU, 0x20838d87U, 0xfe6ba9b7U, 0xd096954bU, 0x55a867bcU, 0xa1159a58U,
			0xcca92963U, 0x99e1db33U, 0xa62a4a56U, 0x3f3125f9U, 0x5ef47e1cU, 0x9029317cU,
			0xfdf8e802U, 0x04272f70U, 0x80bb155cU, 0x05282ce3U, 0x95c11548U, 0xe4c66d22U,
			0x48c1133fU, 0xc70f86dcU, 0x07f9c9eeU, 0x41041f0fU, 0x404779a4U, 0x5d886e17U,
			0x325f51ebU, 0xd59bc0d1U, 0xf2bcc18fU, 0x41113564U, 0x257b7834U, 0x602a9c60U,
			0xdff8e8a3U, 0x1f636c1bU, 0x0e12b4c2U, 0x02e1329eU, 0xaf664fd1U, 0xcad18115U,
			0x6b2395e0U, 0x333e92e1U, 0x3b240b62U, 0xeebeb922U, 0x85b2a20eU, 0xe6ba0d99U,
			0xde720c8cU, 0x2da2f728U, 0xd0127845U, 0x95b794fdU, 0x647d0862U, 0xe7ccf5f0U,
			0x5449a36fU, 0x877d48faU, 0xc39dfd27U, 0xf33e8d1eU, 0x0a476341U, 0x992eff74U,
			0x3a6f6eabU, 0xf4f8fd37U, 0xa812dc60U, 0xa1ebddf8U, 0x991be14cU, 0xdb6e6b0dU,
			0xc67b5510U, 0x6d672c37U, 0x2765d43bU, 0xdcd0e804U, 0xf1290dc7U, 0xcc00ffa3U,
			0xb5390f92U, 0x690fed0bU, 0x667b9ffbU, 0xcedb7d9cU, 0xa091cf0bU, 0xd9155ea3U,
			0xbb132f88U, 0x515bad24U, 0x7b9479bfU, 0x763bd6ebU, 0x37392eb3U, 0xcc115979U,
			0x8026e297U, 0xf42e312dU, 0x6842ada7U, 0xc66a2b3bU, 0x12754cccU, 0x782ef11cU,
			0x6a124237U, 0xb79251e7U, 0x06a1bbe6U, 0x4bfb6350U, 0x1a6b1018U, 0x11caedfaU,
			0x3d25bdd8U, 0xe2e1c3c9U, 0x44421659U, 0x0a121386U, 0xd90cec6eU, 0xd5abea2aU,
			0x64af674eU, 0xda86a85fU, 0xbebfe988U, 0x64e4c3feU, 0x9dbc8057U, 0xf0f7c086U,
			0x60787bf8U, 0x6003604dU, 0xd1fd8346U, 0xf6381fb0U, 0x7745ae04U, 0xd736fcccU,
			0x83426b33U, 0xf01eab71U, 0xb0804187U, 0x3c005e5fU, 0x77a057beU, 0xbde8ae24U,
			0x55464299U, 0xbf582e61U, 0x4e58f48fU, 0xf2ddfda2U, 0xf474ef38U, 0x8789bdc2U,
			0x5366f9c3U, 0xc8b38e74U, 0xb475f255U, 0x46fcd9b9U, 0x7aeb2661U, 0x8b1ddf84U,
			0x846a0e79U, 0x915f95e2U, 0x466e598eU, 0x20b45770U, 0x8cd55591U, 0xc902de4cU,
			0xb90bace1U, 0xbb8205d0U, 0x11a86248U, 0x7574a99eU, 0xb77f19b6U, 0xe0a9dc09U,
			0x662d09a1U, 0xc4324633U, 0xe85a1f02U, 0x09f0be8cU, 0x4a99a025U, 0x1d6efe10U,
			0x1ab93d1dU, 0x0ba5a4dfU, 0xa186f20fU, 0x2868f169U, 0xdcb7da83U, 0x573906feU,
			0xa1e2ce9bU, 0x4fcd7f52U, 0x50115e01U, 0xa70683faU, 0xa002b5c4U, 0x0de6d027U,
			0x9af88c27U, 0x773f8641U, 0xc3604c06U, 0x61a806b5U, 0xf0177a28U, 0xc0f586e0U,
			0x006058aaU, 0x30dc7d62U, 0x11e69ed7U, 0x2338ea63U, 0x53c2dd94U, 0xc2c21634U,
			0xbbcbee56U, 0x90bcb6deU, 0xebfc7da1U, 0xce591d76U, 0x6f05e409U, 0x4b7c0188U,
			0x39720a3dU, 0x7c927c24U, 0x86e3725fU, 0x724d9db9U, 0x1ac15bb4U, 0xd39eb8fcU,
			0xed545578U, 0x08fca5b5U, 0xd83d7cd3U, 0x4dad0fc4U, 0x1e50ef5eU, 0xb161e6f8U,
			0xa28514d9U, 0x6c51133cU, 0x6fd5c7e7U, 0x56e14ec4U, 0x362abfceU, 0xddc6c837U,
			0xd79a3234U, 0x92638212U, 0x670efa8eU, 0x406000e0U
		},
		{
			0x3a39ce37U, 0xd3faf5cfU, 0xabc27737U, 0x5ac52d1bU, 0x5cb0679eU, 0x4fa33742U,
			0xd3822740U, 0x99bc9bbeU, 0xd5118e9dU, 0xbf0f7315U, 0xd62d1c7eU, 0xc700c47bU,
			0xb78c1b6bU, 0x21a19045U, 0xb26eb1beU, 0x6a366eb4U, 0x5748ab2fU, 0xbc946e79U,
			0xc6a376d2U, 0x6549c2c8U, 0x530ff8eeU, 0x468dde7dU, 0xd5730a1dU, 0x4cd04dc6U,
			0x2939bbdbU, 0xa9ba4650U, 0xac9526e8U, 0xbe5ee304U, 0xa1fad5f0U, 0x6a2d519aU,
			0x63ef8ce2U, 0x9a86ee22U, 0xc089c2b8U, 0x43242ef6U, 0xa51e03aaU, 0x9cf2d0a4U,
			0x83c061baU, 0x9be96a4dU, 0x8fe51550U, 0xba645bd6U, 0x2826a2f9U, 0xa73a3ae1U,
			0x4ba99586U, 0xef5562e9U, 0xc72fefd3U, 0xf752f7daU, 0x3f046f69U, 0x77fa0a59U,
			0x80e4a915U, 0x87b08601U, 0x9b09e6adU, 0x3b3ee593U, 0xe990fd5aU, 0x9e34d797U,
			0x2cf0b7d9U, 0x022b8b51U, 0x96d5ac3aU, 0x017da67dU, 0xd1cf3ed6U, 0x7c7d2d28U,
			0x1f9f25cfU, 0xadf2b89bU, 0x5ad6b472U, 0x5a88f54cU, 0xe029ac71U, 0xe019a5e6U,
			0x47b0acfdU, 0xed93fa9bU, 0xe8d3c48dU, 0x283b57ccU, 0xf8d56629U, 0x79132e28U,
			0x785f0191U, 0xed756055U, 0xf7960e44U, 0xe3d35e8cU, 0x15056dd4U, 0x88f46dbaU,
			0x03a16125U, 0x0564f0bdU, 0xc3eb9e15U, 0x3c9057a2U, 0x97271aecU, 0xa93a072aU,
			0x1b3f6d9bU, 0x1e6321f5U, 0xf59c66fbU, 0x26dcf319U, 0x7533d928U, 0xb155fdf5U,
			0x03563482U, 0x8aba3cbbU, 0x28517711U, 0xc20ad9f8U, 0xabcc5167U, 0xccad925fU,
			0x4de81751U, 0x3830dc8eU, 0x379d5862U, 0x9320f991U, 0xea7a90c2U, 0xfb3e7bceU,
			0x5121ce64U, 0x774fbe32U, 0xa8b6e37eU, 0xc3293d46U, 0x48de5369U, 0x6413e680U,
			0xa2ae0810U, 0xdd6db224U, 0x69852dfdU, 0x09072166U, 0xb39a460aU, 0x6445c0ddU,
			0x586cdecfU, 0x1c20c8aeU, 0x5bbef7ddU, 0x1b588d40U, 0xccd2017fU, 0x6bb4e3bbU,
			0xdda26a7eU, 0x3a59ff45U, 0x3e350a44U, 0xbcb4cdd5U, 0x72eacea8U, 0xfa6484bbU,
			0x8d6612aeU, 0xbf3c6f47U, 0xd29be463U, 0x542f5d9eU, 0xaec2771bU, 0xf64e6370U,
			0x740e0d8dU, 0xe75b1357U, 0xf8721671U, 0xaf537d5dU, 0x4040cb08U, 0x4eb4e2ccU,
			0x34d2466aU, 0x0115af84U, 0xe1b00428U, 0x95983a1dU, 0x06b89fb4U, 0xce6ea048U,
			0x6f3f3b82U, 0x3520ab82U, 0x011a1d4bU, 0x277227f8U, 0x611560b1U, 0xe7933fdcU,
			0xbb3a792bU, 0x344525bdU, 0xa08839e1U, 0x51ce794bU, 0x2f32c9b7U, 0xa01fbac9U,
			0xe01cc87eU, 0xbcc7d1f6U, 0xcf0111c3U, 0xa1e8aac7U, 0x1a908749U, 0xd44fbd9aU,
			0xd0dadecbU, 0xd50ada38U, 0x0339c32aU, 0xc6913667U, 0x8df9317cU, 0xe0b12b4fU,
			0xf79e59b7U, 0x43f5bb3aU, 0xf2d519ffU, 0x27d9459cU, 0xbf97222cU, 0x15e6fc2aU,
			0x0f91fc71U, 0x9b941525U, 0xfae59361U, 0xceb69cebU, 0xc2a86459U, 0x12baa8d1U,
			0xb6c1075eU, 0xe3056a0cU, 0x10d25065U, 0xcb03a442U, 0xe0ec6e0eU, 0x1698db3bU,
			0x4c98a0beU, 0x3278e964U, 0x9f1f9532U, 0xe0d392dfU, 0xd3a0342bU, 0x8971f21eU,
			0x1b0a7441U, 0x4ba3348cU, 0xc5be7120U, 0xc37632d8U, 0xdf359f8dU, 0x9b992f2eU,
			0xe60b6f47U, 0x0fe3f11dU, 0xe54cda54U, 0x1edad891U, 0xce6279cfU, 0xcd3e7e6fU,
			0x1618b166U, 0xfd2c1d05U, 0x848fd2c5U, 0xf6fb2299U, 0xf523f357U, 0xa6327623U,
			0x93a83531U, 0x56cccd02U, 0xacf08162U, 0x5a75ebb5U, 0x6e163697U, 0x88d273ccU,
			0xde966292U, 0x81b949d0U, 0x4c50901bU, 0x71c65614U, 0xe6c6c7bdU, 0x327a140aU,
			0x45e1d006U, 0xc3f27b9aU, 0xc9aa53fdU, 0x62a80f00U, 0xbb25bfe2U, 0x35bdd2f6U,
			0x71126905U, 0xb2040222U, 0xb6cbcf7cU, 0xcd769c2bU, 0x53113ec0U, 0x1640e3d3U,
			0x38abbd60U, 0x2547adf0U, 0xba38209cU, 0xf746ce76U, 0x77afa1c5U, 0x20756060U,
			0x85cbfe4eU, 0x8ae88dd8U, 0x7aaaf9b0U, 0x4cf9aa7eU, 0x1948c25cU, 0x02fb8a8cU,
			0x01c36ae4U, 0xd6ebe1f9U, 0x90d4f869U, 0xa65cdea0U, 0x3f09252dU, 0xc208e69fU,
			0xb74e6132U, 0xce77e25bU, 0x578fdfe3U, 0x3ac372e6U
		}
	}
};

/* The stirring words of a key schedule that is not stirred: all zero.  Constant. */
static const uint32_t blowfish_no_stir[BCRYPT_STIR_WORDS];

/*
 * The text a hash encrypts, "OxychromaticBlowfishSwatDynamite", as
 * big-endian words.  Constant.
 *
 * Value referenced: the 32-byte text in bcrypt_hash of OpenBSD
 * lib/libutil/bcrypt_pbkdf.c, revision 1.17 (2022/12/27), as found in
 * OpenSSH portable commit fa4b2a82be7df9768272cfabc2d78e4a12c2b3c0,
 * openbsd-compat/bcrypt_pbkdf.c.
 */
static const uint32_t bcrypt_text[BCRYPT_TEXT_WORDS] = {
	0x4f787963U, 0x68726f6dU, 0x61746963U, 0x426c6f77U,
	0x66697368U, 0x53776174U, 0x44796e61U, 0x6d697465U
};

static uint32_t blowfish_round_function(const struct ssh_blowfish *state, uint32_t word);
static void blowfish_key_words(const uint8_t *key, size_t key_size, uint32_t *words);
static void blowfish_add_key(struct ssh_blowfish *state, const uint32_t *key_words);
static void blowfish_replace(struct ssh_blowfish *state, uint32_t *words, unsigned first, unsigned count, const uint32_t *stir, uint32_t *chain);
static void blowfish_schedule(struct ssh_blowfish *state, const uint32_t *key_words, const uint32_t *stir, uint32_t *chain);
static void blowfish_encrypt_pair(const struct ssh_blowfish *first_state, const struct ssh_blowfish *second_state, uint32_t *first_block, uint32_t *second_block);
static void blowfish_replace_pair(struct bcrypt_lane *lanes, uint32_t *first_words, uint32_t *second_words, unsigned count);
static void blowfish_schedule_pair(struct bcrypt_lane *lanes, const uint32_t *first_key, const uint32_t *second_key);
static void bcrypt_encrypt_text(struct bcrypt_lane *lane);
static void bcrypt_hash_lanes(struct bcrypt_work *work, unsigned lanes);
static int bcrypt_blocks(struct bcrypt_work *work, size_t salt_size, unsigned first, unsigned lanes, unsigned rounds);
static int bcrypt_derive(struct bcrypt_work *work, const uint8_t *passphrase, size_t passphrase_size, const uint8_t *salt, size_t salt_size, unsigned rounds, uint8_t *out, size_t out_size);

/*
 * Sets up Blowfish with a key of 1 to 56 bytes.
 *
 * The state is K(Pi, key, none): the digits of pi with the key, read
 * cyclically, XORed into the P-array, then every word replaced by the
 * chain of encryptions described at blowfish_schedule.
 */
int
ssh_blowfish_init(
	struct ssh_blowfish *state,
	const uint8_t *key,
	size_t key_size)
{
	uint32_t key_words[SSH_BLOWFISH_P];
	uint32_t chain[2];

	/* Refuses a missing key and a key outside the range of Blowfish. */
	if (key == NULL)
		return EINVAL;
	if (key_size == 0U)
		return EINVAL;
	if (key_size > SSH_BLOWFISH_KEY_MAX)
		return EINVAL;

	/* Expands the key into the initial state. */
	blowfish_key_words(key, key_size, key_words);
	*state = blowfish_initial;
	blowfish_schedule(state, key_words, blowfish_no_stir, chain);

	/* Wipes the copies of the key and of the last block. */
	ssh_wipe(key_words, sizeof(key_words));
	ssh_wipe(chain, sizeof(chain));

	/* Succeeded: the state encrypts with the key. */
	return 0;
}

/*
 * Encrypts one block of two words with Blowfish.
 *
 * With A the P-array and g the round function, the sixteen rounds are one
 * recurrence on the words that enter g:
 *
 *     w[-2] = left, w[-1] = right,
 *     w[i] = w[i-2] ^ g(w[i-1]) ^ A[i]     for i = 0 .. 16,
 *
 * where g(w[-1]) is left out at i = 0.  The result is (w[15] ^ A[17], w[16]).
 * The words of even and of odd index each stay in one variable, so no
 * halves are swapped, and the rounds are written out so that no loop
 * counter or test stands between them.
 *
 * Procedure referenced: B. Schneier, "Description of a New Variable-Length
 * Key, 64-Bit Block Cipher (Blowfish)", Fast Software Encryption, 1993; and
 * OpenBSD blowfish.c, revision 1.20 (2021/11/29), as found in OpenSSH
 * portable commit fa4b2a82be7df9768272cfabc2d78e4a12c2b3c0,
 * openbsd-compat/blowfish.c (Blowfish_encipher).
 */
void
ssh_blowfish_encrypt(
	const struct ssh_blowfish *state,
	uint32_t *left,
	uint32_t *right)
{
	uint32_t even;
	uint32_t odd;

	/* Forms w[0] from the left half; the right half is w[-1]. */
	even = *left ^ state->p[0];
	odd = *right;

	/* Runs the recurrence from w[1] to w[16]. */
	odd ^= blowfish_round_function(state, even) ^ state->p[1];
	even ^= blowfish_round_function(state, odd) ^ state->p[2];
	odd ^= blowfish_round_function(state, even) ^ state->p[3];
	even ^= blowfish_round_function(state, odd) ^ state->p[4];
	odd ^= blowfish_round_function(state, even) ^ state->p[5];
	even ^= blowfish_round_function(state, odd) ^ state->p[6];
	odd ^= blowfish_round_function(state, even) ^ state->p[7];
	even ^= blowfish_round_function(state, odd) ^ state->p[8];
	odd ^= blowfish_round_function(state, even) ^ state->p[9];
	even ^= blowfish_round_function(state, odd) ^ state->p[10];
	odd ^= blowfish_round_function(state, even) ^ state->p[11];
	even ^= blowfish_round_function(state, odd) ^ state->p[12];
	odd ^= blowfish_round_function(state, even) ^ state->p[13];
	even ^= blowfish_round_function(state, odd) ^ state->p[14];
	odd ^= blowfish_round_function(state, even) ^ state->p[15];
	even ^= blowfish_round_function(state, odd) ^ state->p[16];

	/* Gives the result: w[15] with the last key word, then w[16]. */
	*left = odd ^ state->p[17];
	*right = even;
}

/*
 * Wipes a Blowfish state.
 */
void
ssh_blowfish_clear(
	struct ssh_blowfish *state)
{
	/* Removes everything that came from the key. */
	ssh_wipe(state, sizeof(*state));
}

/*
 * Derives key bytes from a passphrase and a salt with bcrypt_pbkdf.
 *
 * With p = SHA512(passphrase), H the 32-byte hash of bcrypt_hash_lanes, and
 * INT(b) the block number b = 1, 2, ... as four big-endian bytes, output
 * block b is
 *
 *     h[1] = H(p, SHA512(salt || INT(b))),
 *     h[i] = H(p, SHA512(h[i-1]))          for i = 2 .. rounds,
 *     t[b] = h[1] ^ h[2] ^ ... ^ h[rounds].
 *
 * The shape is PBKDF2's (RFC 8018, 5.2), but the blocks are not placed one
 * after another: with n = ceil(out_size / 32) blocks,
 *
 *     out[k] = t[(k mod n) + 1][floor(k / n)]     for k < out_size.
 *
 * Blocks do not depend on each other, so two are computed at a time to let
 * the processor overlap their table lookups.
 */

/*
 * Procedure referenced: OpenBSD lib/libutil/bcrypt_pbkdf.c, revision 1.17
 * (2022/12/27), as found in OpenSSH portable commit
 * fa4b2a82be7df9768272cfabc2d78e4a12c2b3c0, openbsd-compat/bcrypt_pbkdf.c
 * (bcrypt_pbkdf and bcrypt_hash): a description of the algorithm was taken
 * from it, and this code was written from that description.
 */
int
ssh_bcrypt_pbkdf(
	const uint8_t *passphrase,
	size_t passphrase_size,
	const uint8_t *salt,
	size_t salt_size,
	unsigned rounds,
	uint8_t *out,
	size_t out_size)
{
	struct bcrypt_work work;
	int error;

	/* Refuses a missing or empty passphrase. */
	if (passphrase == NULL)
		return EINVAL;
	if (passphrase_size == 0U)
		return EINVAL;

	/* Refuses a salt that is missing, empty or longer than the limit. */
	if (salt == NULL)
		return EINVAL;
	if (salt_size == 0U)
		return EINVAL;
	if (salt_size > SSH_BCRYPT_SALT_MAX)
		return EINVAL;

	/* Refuses a derivation of no rounds. */
	if (rounds == 0U)
		return EINVAL;

	/* Refuses an output that is missing, empty or longer than 32 blocks. */
	if (out == NULL)
		return EINVAL;
	if (out_size == 0U)
		return EINVAL;
	if (out_size > SSH_BCRYPT_OUTPUT_MAX)
		return EINVAL;

	/* Derives the output, then removes every secret of the work. */
	error = bcrypt_derive(&work, passphrase, passphrase_size, salt, salt_size, rounds, out, out_size);
	ssh_wipe(&work, sizeof(work));

	/* Leaves nothing of a partial derivation in the output. */
	if (error != 0) {
		ssh_wipe(out, out_size);
		return EIO;
	}

	/* Succeeded: out holds the derived bytes. */
	return 0;
}

/* The round function g(x) = ((S0[a] + S1[b]) ^ S2[c]) + S3[d] of the bytes a, b, c, d of x. */
static uint32_t
blowfish_round_function(
	const struct ssh_blowfish *state,
	uint32_t word)
{
	uint32_t mixed;

	/* Combines one entry of each S-box; the order of the three operations matters. */
	mixed = state->s[0][word >> 24] + state->s[1][(word >> 16) & 0xffU];
	mixed ^= state->s[2][(word >> 8) & 0xffU];
	mixed += state->s[3][word & 0xffU];

	/* Reports the value of g. */
	return mixed;
}

/* Reads a key of at least one byte, cyclically, into 18 big-endian words. */
static void
blowfish_key_words(
	const uint8_t *key,
	size_t key_size,
	uint32_t *words)
{
	size_t position;
	uint32_t word;
	unsigned number;
	unsigned byte;

	/* Fills the words from the key, going back to its start at its end. */
	position = 0;
	for (number = 0; number < SSH_BLOWFISH_P; number++) {
		/* Takes four bytes, the first as the high byte. */
		word = 0;
		for (byte = 0; byte < 4U; byte++) {
			word = (word << 8) | (uint32_t)key[position];
			position++;

			/* Starts the key again, also inside a word. */
			if (position == key_size)
				position = 0;
		}

		words[number] = word;
	}
}

/* Mixes a key into a state: each word of the P-array takes one key word. */
static void
blowfish_add_key(
	struct ssh_blowfish *state,
	const uint32_t *key_words)
{
	unsigned number;

	/* XORs the key words into the P-array; the S-boxes stay. */
	for (number = 0; number < SSH_BLOWFISH_P; number++)
		state->p[number] ^= key_words[number];
}

/*
 * Replaces count words of the state, which are words first and up of the
 * state taken as one list of P-array and S-boxes.  first and count are even.
 */
static void
blowfish_replace(
	struct ssh_blowfish *state,
	uint32_t *words,
	unsigned first,
	unsigned count,
	const uint32_t *stir,
	uint32_t *chain)
{
	unsigned number;
	unsigned stir_number;

	/*
	 * Encrypts the chained block with the state as it now is and stores it
	 * before the next encryption, which already uses it.  The stirring
	 * words are taken at the number of the word being replaced, modulo 16.
	 */
	for (number = 0; number < count; number += 2U) {
		stir_number = (first + number) % BCRYPT_STIR_WORDS;
		chain[0] ^= stir[stir_number];
		chain[1] ^= stir[stir_number + 1U];
		ssh_blowfish_encrypt(state, &chain[0], &chain[1]);
		words[number] = chain[0];
		words[number + 1U] = chain[1];
	}
}

/*
 * The key schedule K(state, key, stir).
 *
 * The key is XORed into the P-array.  Then, starting from the block (0, 0),
 * for n = 0 .. 520 the block is XORed with words 2n and 2n+1 of the cycled
 * stirring data, encrypted with the current state, and written over words
 * 2n and 2n+1 of the state (P-array first, then the four S-boxes).  The
 * chain and the stirring position run on from each part into the next.
 */

/*
 * Procedure referenced: OpenBSD blowfish.c, revision 1.20 (2021/11/29), as
 * found in OpenSSH portable commit
 * fa4b2a82be7df9768272cfabc2d78e4a12c2b3c0, openbsd-compat/blowfish.c
 * (Blowfish_expandstate and Blowfish_expand0state): a description of the
 * algorithm was taken from it, and this code was written from that
 * description.
 */
static void
blowfish_schedule(
	struct ssh_blowfish *state,
	const uint32_t *key_words,
	const uint32_t *stir,
	uint32_t *chain)
{
	unsigned box;
	unsigned first;

	/* Mixes the key into the P-array. */
	blowfish_add_key(state, key_words);

	/* Starts the chain at the zero block and replaces the P-array. */
	chain[0] = 0;
	chain[1] = 0;
	blowfish_replace(state, state->p, 0U, SSH_BLOWFISH_P, stir, chain);

	/* Carries the chain on through each S-box. */
	first = SSH_BLOWFISH_P;
	for (box = 0; box < SSH_BLOWFISH_SBOXES; box++) {
		blowfish_replace(state, state->s[box], first, SSH_BLOWFISH_ENTRIES, stir, chain);
		first += SSH_BLOWFISH_ENTRIES;
	}
}

/*
 * ssh_blowfish_encrypt on two independent blocks under two states at once.
 *
 * Each round of Blowfish waits for table loads indexed by the round before.
 * Alternating the rounds of two blocks gives the processor work from one
 * while the loads of the other are under way.
 */
static void
blowfish_encrypt_pair(
	const struct ssh_blowfish *first_state,
	const struct ssh_blowfish *second_state,
	uint32_t *first_block,
	uint32_t *second_block)
{
	uint32_t first_even;
	uint32_t first_odd;
	uint32_t second_even;
	uint32_t second_odd;
	unsigned round;

	/* Forms w[0] and w[-1] of both blocks. */
	first_even = first_block[0] ^ first_state->p[0];
	first_odd = first_block[1];
	second_even = second_block[0] ^ second_state->p[0];
	second_odd = second_block[1];

	/* Runs both recurrences from w[1] to w[16], two words a turn. */
	for (round = 1; round < SSH_BLOWFISH_P - 1U; round += 2U) {
		first_odd ^= blowfish_round_function(first_state, first_even) ^ first_state->p[round];
		second_odd ^= blowfish_round_function(second_state, second_even) ^ second_state->p[round];
		first_even ^= blowfish_round_function(first_state, first_odd) ^ first_state->p[round + 1U];
		second_even ^= blowfish_round_function(second_state, second_odd) ^ second_state->p[round + 1U];
	}

	/* Gives both results. */
	first_block[0] = first_odd ^ first_state->p[SSH_BLOWFISH_P - 1U];
	first_block[1] = first_even;
	second_block[0] = second_odd ^ second_state->p[SSH_BLOWFISH_P - 1U];
	second_block[1] = second_even;
}

/* blowfish_replace, unstirred, on the same count words of two lanes' states. */
static void
blowfish_replace_pair(
	struct bcrypt_lane *lanes,
	uint32_t *first_words,
	uint32_t *second_words,
	unsigned count)
{
	unsigned number;

	/* Replaces the words of both states two at a time, each from its own chain. */
	for (number = 0; number < count; number += 2U) {
		blowfish_encrypt_pair(&lanes[0].state, &lanes[1].state, lanes[0].chain, lanes[1].chain);
		first_words[number] = lanes[0].chain[0];
		first_words[number + 1U] = lanes[0].chain[1];
		second_words[number] = lanes[1].chain[0];
		second_words[number + 1U] = lanes[1].chain[1];
	}
}

/* K(state, key, none) on the states of two lanes, each with its own key. */
static void
blowfish_schedule_pair(
	struct bcrypt_lane *lanes,
	const uint32_t *first_key,
	const uint32_t *second_key)
{
	unsigned box;

	/* Mixes each key into its P-array. */
	blowfish_add_key(&lanes[0].state, first_key);
	blowfish_add_key(&lanes[1].state, second_key);

	/* Starts both chains at the zero block and replaces the P-arrays. */
	lanes[0].chain[0] = 0;
	lanes[0].chain[1] = 0;
	lanes[1].chain[0] = 0;
	lanes[1].chain[1] = 0;
	blowfish_replace_pair(lanes, lanes[0].state.p, lanes[1].state.p, SSH_BLOWFISH_P);

	/* Carries the chains on through each S-box. */
	for (box = 0; box < SSH_BLOWFISH_SBOXES; box++)
		blowfish_replace_pair(lanes, lanes[0].state.s[box], lanes[1].state.s[box], SSH_BLOWFISH_ENTRIES);
}

/*
 * The last step of the hash: encrypts each two-word block of the fixed text
 * 64 times with the lane's state, without chaining between blocks, and
 * writes the eight words to the lane's hash as little-endian bytes.
 *
 * Procedure referenced: OpenBSD lib/libutil/bcrypt_pbkdf.c, revision 1.17
 * (2022/12/27), as found in OpenSSH portable commit
 * fa4b2a82be7df9768272cfabc2d78e4a12c2b3c0, openbsd-compat/bcrypt_pbkdf.c
 * (bcrypt_hash): a description of the algorithm was taken from it, and this
 * code was written from that description.
 */
static void
bcrypt_encrypt_text(
	struct bcrypt_lane *lane)
{
	uint32_t word;
	unsigned block;
	unsigned pass;
	unsigned number;

	/* Encrypts the four blocks of the text over and over. */
	memcpy(lane->text, bcrypt_text, sizeof(lane->text));
	for (block = 0; block < BCRYPT_TEXT_WORDS; block += 2U) {
		for (pass = 0; pass < BCRYPT_TEXT_PASSES; pass++)
			ssh_blowfish_encrypt(&lane->state, &lane->text[block], &lane->text[block + 1U]);
	}

	/* Stores each word with its low byte first. */
	for (number = 0; number < BCRYPT_TEXT_WORDS; number++) {
		word = lane->text[number];
		lane->hash[4U * number] = (uint8_t)word;
		lane->hash[4U * number + 1U] = (uint8_t)(word >> 8);
		lane->hash[4U * number + 2U] = (uint8_t)(word >> 16);
		lane->hash[4U * number + 3U] = (uint8_t)(word >> 24);
	}
}

/*
 * The hash H(p, q) of each of the first lanes lanes, 1 or 2, into its hash:
 *
 *     state = K(Pi, p, q),
 *     64 times: state = K(K(state, q, none), p, none),
 *     hash = the fixed text encrypted under state.
 *
 * p is the work's pass_words and q the lane's salt_words.
 *
 * Procedure referenced: OpenBSD lib/libutil/bcrypt_pbkdf.c, revision 1.17
 * (2022/12/27), as found in OpenSSH portable commit
 * fa4b2a82be7df9768272cfabc2d78e4a12c2b3c0, openbsd-compat/bcrypt_pbkdf.c
 * (bcrypt_hash): a description of the algorithm was taken from it, and this
 * code was written from that description.
 */
static void
bcrypt_hash_lanes(
	struct bcrypt_work *work,
	unsigned lanes)
{
	struct bcrypt_lane *lane;
	unsigned number;
	unsigned pass;

	/* Builds each lane's first state: the passphrase as key, the salt side stirred in. */
	for (number = 0; number < lanes; number++) {
		lane = &work->lane[number];
		lane->state = blowfish_initial;
		blowfish_schedule(&lane->state, work->pass_words, lane->salt_words, lane->chain);
	}

	/* Expands each state with the salt side and then the passphrase, over and over. */
	for (pass = 0; pass < BCRYPT_KEY_PASSES; pass++) {
		if (lanes == BCRYPT_LANES) {
			blowfish_schedule_pair(work->lane, work->lane[0].salt_words, work->lane[1].salt_words);
			blowfish_schedule_pair(work->lane, work->pass_words, work->pass_words);
		} else {
			blowfish_schedule(&work->lane[0].state, work->lane[0].salt_words, blowfish_no_stir, work->lane[0].chain);
			blowfish_schedule(&work->lane[0].state, work->pass_words, blowfish_no_stir, work->lane[0].chain);
		}
	}

	/* Encrypts the fixed text under each final state. */
	for (number = 0; number < lanes; number++)
		bcrypt_encrypt_text(&work->lane[number]);
}

/*
 * Computes output blocks first + 1 to first + lanes (lanes is 1 or 2) over
 * all rounds, leaving each t in its lane's sum.  Returns 0 or the error of
 * ssh_sha512.
 *
 * Procedure referenced: FIPS 180-4 (SHA-512), through ssh_sha512.
 */
static int
bcrypt_blocks(
	struct bcrypt_work *work,
	size_t salt_size,
	unsigned first,
	unsigned lanes,
	unsigned rounds)
{
	struct bcrypt_lane *lane;
	unsigned round;
	unsigned number;
	unsigned byte;
	uint32_t block_number;
	int error;

	/* Empties the XOR of each lane. */
	for (number = 0; number < lanes; number++)
		memset(work->lane[number].sum, 0, sizeof(work->lane[number].sum));

	/* Runs the rounds, the lanes in step with each other. */
	for (round = 0; round < rounds; round++) {
		/* Makes each lane's salt side from its block number or its last hash. */
		for (number = 0; number < lanes; number++) {
			lane = &work->lane[number];

			/* The first round hashes the salt and the block number, a later one the last hash. */
			if (round == 0U) {
				block_number = (uint32_t)(first + number + 1U);
				work->message[salt_size] = (uint8_t)(block_number >> 24);
				work->message[salt_size + 1U] = (uint8_t)(block_number >> 16);
				work->message[salt_size + 2U] = (uint8_t)(block_number >> 8);
				work->message[salt_size + 3U] = (uint8_t)block_number;
				error = ssh_sha512(work->message, salt_size + 4U, work->digest);
			} else {
				error = ssh_sha512(lane->hash, sizeof(lane->hash), work->digest);
			}

			/* Gives up when the hash could not be computed. */
			if (error != 0)
				return error;

			/* Turns the hash into the words of the salt side. */
			blowfish_key_words(work->digest, sizeof(work->digest), lane->salt_words);
		}

		/* Hashes, and folds each new hash into its lane's XOR. */
		bcrypt_hash_lanes(work, lanes);
		for (number = 0; number < lanes; number++) {
			lane = &work->lane[number];
			for (byte = 0; byte < SSH_BCRYPT_HASH; byte++)
				lane->sum[byte] ^= lane->hash[byte];
		}
	}

	/* Succeeded: each lane's sum is its output block. */
	return 0;
}

/*
 * The derivation itself, in work, for arguments already checked.  Returns 0
 * or the error of ssh_sha512; out may then be partly written.
 *
 * Procedure referenced: FIPS 180-4 (SHA-512), through ssh_sha512.
 */
static int
bcrypt_derive(
	struct bcrypt_work *work,
	const uint8_t *passphrase,
	size_t passphrase_size,
	const uint8_t *salt,
	size_t salt_size,
	unsigned rounds,
	uint8_t *out,
	size_t out_size)
{
	size_t position;
	unsigned blocks;
	unsigned first;
	unsigned lanes;
	unsigned number;
	unsigned byte;
	int error;

	/* Hashes the passphrase once and turns the result into key words. */
	error = ssh_sha512(passphrase, passphrase_size, work->digest);
	if (error != 0)
		return error;

	/* Keeps the words the passphrase gives as a key. */
	blowfish_key_words(work->digest, sizeof(work->digest), work->pass_words);

	/* Puts the salt where the block numbers are appended to it. */
	memcpy(work->message, salt, salt_size);

	/* Computes the blocks, two at a time and a last odd one alone, and scatters them. */
	blocks = (unsigned)((out_size + SSH_BCRYPT_HASH - 1U) / SSH_BCRYPT_HASH);
	for (first = 0; first < blocks; first += lanes) {
		/* Takes one lane when only one block is left. */
		lanes = BCRYPT_LANES;
		if (blocks - first < BCRYPT_LANES)
			lanes = 1;

		/* Computes the blocks of this turn. */
		error = bcrypt_blocks(work, salt_size, first, lanes, rounds);
		if (error != 0)
			return error;

		/* Byte j of block b + 1 is output byte j * blocks + b. */
		for (number = 0; number < lanes; number++) {
			byte = 0;
			for (position = first + number; position < out_size; position += blocks) {
				out[position] = work->lane[number].sum[byte];
				byte++;
			}
		}
	}

	/* Succeeded: every output byte is written. */
	return 0;
}
