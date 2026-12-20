/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * HPACK's static Huffman code (net/hpack.h): the length, the encoding and
 * the decoding of a string.
 */

#include "net/hpack.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

/* The shortest code of the table, in bits: no prefix shorter than this names a symbol. */
#define HUFFMAN_SHORTEST	5U

/* The longest code of the table, in bits (the EOS symbol's). */
#define HUFFMAN_LONGEST		30U

/* The number of symbols: the 256 octets and EOS. */
#define HUFFMAN_SYMBOLS		257U

/* The symbol that ends a string in the code, which a coded string must never hold. */
#define HUFFMAN_EOS		256U

/* The longest padding a coded string may end with, in bits (RFC 7541 5.2). */
#define HUFFMAN_PADDING_MAX	7U

/*
 * What one symbol is coded as: its bits, aligned on the least
 * significant end of code, and how many they are.
 */
struct huffman_code {
	uint32_t code;
	uint8_t bits;
};

/*
 * The code of every symbol, in the order of the symbols: index 0 to 255
 * are the octets and index 256 is EOS.
 *
 * Values referenced: RFC 7541 Appendix B (the Huffman code, the "code as
 * hex" and "len" columns).
 */
static const struct huffman_code huffman_codes[HUFFMAN_SYMBOLS] = {
	{ 0x00001ff8U, 13U },	/* 0 */
	{ 0x007fffd8U, 23U },	/* 1 */
	{ 0x0fffffe2U, 28U },	/* 2 */
	{ 0x0fffffe3U, 28U },	/* 3 */
	{ 0x0fffffe4U, 28U },	/* 4 */
	{ 0x0fffffe5U, 28U },	/* 5 */
	{ 0x0fffffe6U, 28U },	/* 6 */
	{ 0x0fffffe7U, 28U },	/* 7 */
	{ 0x0fffffe8U, 28U },	/* 8 */
	{ 0x00ffffeaU, 24U },	/* 9 */
	{ 0x3ffffffcU, 30U },	/* 10 */
	{ 0x0fffffe9U, 28U },	/* 11 */
	{ 0x0fffffeaU, 28U },	/* 12 */
	{ 0x3ffffffdU, 30U },	/* 13 */
	{ 0x0fffffebU, 28U },	/* 14 */
	{ 0x0fffffecU, 28U },	/* 15 */
	{ 0x0fffffedU, 28U },	/* 16 */
	{ 0x0fffffeeU, 28U },	/* 17 */
	{ 0x0fffffefU, 28U },	/* 18 */
	{ 0x0ffffff0U, 28U },	/* 19 */
	{ 0x0ffffff1U, 28U },	/* 20 */
	{ 0x0ffffff2U, 28U },	/* 21 */
	{ 0x3ffffffeU, 30U },	/* 22 */
	{ 0x0ffffff3U, 28U },	/* 23 */
	{ 0x0ffffff4U, 28U },	/* 24 */
	{ 0x0ffffff5U, 28U },	/* 25 */
	{ 0x0ffffff6U, 28U },	/* 26 */
	{ 0x0ffffff7U, 28U },	/* 27 */
	{ 0x0ffffff8U, 28U },	/* 28 */
	{ 0x0ffffff9U, 28U },	/* 29 */
	{ 0x0ffffffaU, 28U },	/* 30 */
	{ 0x0ffffffbU, 28U },	/* 31 */
	{ 0x00000014U,  6U },	/* 32 */
	{ 0x000003f8U, 10U },	/* 33 */
	{ 0x000003f9U, 10U },	/* 34 */
	{ 0x00000ffaU, 12U },	/* 35 */
	{ 0x00001ff9U, 13U },	/* 36 */
	{ 0x00000015U,  6U },	/* 37 */
	{ 0x000000f8U,  8U },	/* 38 */
	{ 0x000007faU, 11U },	/* 39 */
	{ 0x000003faU, 10U },	/* 40 */
	{ 0x000003fbU, 10U },	/* 41 */
	{ 0x000000f9U,  8U },	/* 42 */
	{ 0x000007fbU, 11U },	/* 43 */
	{ 0x000000faU,  8U },	/* 44 */
	{ 0x00000016U,  6U },	/* 45 */
	{ 0x00000017U,  6U },	/* 46 */
	{ 0x00000018U,  6U },	/* 47 */
	{ 0x00000000U,  5U },	/* 48 */
	{ 0x00000001U,  5U },	/* 49 */
	{ 0x00000002U,  5U },	/* 50 */
	{ 0x00000019U,  6U },	/* 51 */
	{ 0x0000001aU,  6U },	/* 52 */
	{ 0x0000001bU,  6U },	/* 53 */
	{ 0x0000001cU,  6U },	/* 54 */
	{ 0x0000001dU,  6U },	/* 55 */
	{ 0x0000001eU,  6U },	/* 56 */
	{ 0x0000001fU,  6U },	/* 57 */
	{ 0x0000005cU,  7U },	/* 58 */
	{ 0x000000fbU,  8U },	/* 59 */
	{ 0x00007ffcU, 15U },	/* 60 */
	{ 0x00000020U,  6U },	/* 61 */
	{ 0x00000ffbU, 12U },	/* 62 */
	{ 0x000003fcU, 10U },	/* 63 */
	{ 0x00001ffaU, 13U },	/* 64 */
	{ 0x00000021U,  6U },	/* 65 */
	{ 0x0000005dU,  7U },	/* 66 */
	{ 0x0000005eU,  7U },	/* 67 */
	{ 0x0000005fU,  7U },	/* 68 */
	{ 0x00000060U,  7U },	/* 69 */
	{ 0x00000061U,  7U },	/* 70 */
	{ 0x00000062U,  7U },	/* 71 */
	{ 0x00000063U,  7U },	/* 72 */
	{ 0x00000064U,  7U },	/* 73 */
	{ 0x00000065U,  7U },	/* 74 */
	{ 0x00000066U,  7U },	/* 75 */
	{ 0x00000067U,  7U },	/* 76 */
	{ 0x00000068U,  7U },	/* 77 */
	{ 0x00000069U,  7U },	/* 78 */
	{ 0x0000006aU,  7U },	/* 79 */
	{ 0x0000006bU,  7U },	/* 80 */
	{ 0x0000006cU,  7U },	/* 81 */
	{ 0x0000006dU,  7U },	/* 82 */
	{ 0x0000006eU,  7U },	/* 83 */
	{ 0x0000006fU,  7U },	/* 84 */
	{ 0x00000070U,  7U },	/* 85 */
	{ 0x00000071U,  7U },	/* 86 */
	{ 0x00000072U,  7U },	/* 87 */
	{ 0x000000fcU,  8U },	/* 88 */
	{ 0x00000073U,  7U },	/* 89 */
	{ 0x000000fdU,  8U },	/* 90 */
	{ 0x00001ffbU, 13U },	/* 91 */
	{ 0x0007fff0U, 19U },	/* 92 */
	{ 0x00001ffcU, 13U },	/* 93 */
	{ 0x00003ffcU, 14U },	/* 94 */
	{ 0x00000022U,  6U },	/* 95 */
	{ 0x00007ffdU, 15U },	/* 96 */
	{ 0x00000003U,  5U },	/* 97 */
	{ 0x00000023U,  6U },	/* 98 */
	{ 0x00000004U,  5U },	/* 99 */
	{ 0x00000024U,  6U },	/* 100 */
	{ 0x00000005U,  5U },	/* 101 */
	{ 0x00000025U,  6U },	/* 102 */
	{ 0x00000026U,  6U },	/* 103 */
	{ 0x00000027U,  6U },	/* 104 */
	{ 0x00000006U,  5U },	/* 105 */
	{ 0x00000074U,  7U },	/* 106 */
	{ 0x00000075U,  7U },	/* 107 */
	{ 0x00000028U,  6U },	/* 108 */
	{ 0x00000029U,  6U },	/* 109 */
	{ 0x0000002aU,  6U },	/* 110 */
	{ 0x00000007U,  5U },	/* 111 */
	{ 0x0000002bU,  6U },	/* 112 */
	{ 0x00000076U,  7U },	/* 113 */
	{ 0x0000002cU,  6U },	/* 114 */
	{ 0x00000008U,  5U },	/* 115 */
	{ 0x00000009U,  5U },	/* 116 */
	{ 0x0000002dU,  6U },	/* 117 */
	{ 0x00000077U,  7U },	/* 118 */
	{ 0x00000078U,  7U },	/* 119 */
	{ 0x00000079U,  7U },	/* 120 */
	{ 0x0000007aU,  7U },	/* 121 */
	{ 0x0000007bU,  7U },	/* 122 */
	{ 0x00007ffeU, 15U },	/* 123 */
	{ 0x000007fcU, 11U },	/* 124 */
	{ 0x00003ffdU, 14U },	/* 125 */
	{ 0x00001ffdU, 13U },	/* 126 */
	{ 0x0ffffffcU, 28U },	/* 127 */
	{ 0x000fffe6U, 20U },	/* 128 */
	{ 0x003fffd2U, 22U },	/* 129 */
	{ 0x000fffe7U, 20U },	/* 130 */
	{ 0x000fffe8U, 20U },	/* 131 */
	{ 0x003fffd3U, 22U },	/* 132 */
	{ 0x003fffd4U, 22U },	/* 133 */
	{ 0x003fffd5U, 22U },	/* 134 */
	{ 0x007fffd9U, 23U },	/* 135 */
	{ 0x003fffd6U, 22U },	/* 136 */
	{ 0x007fffdaU, 23U },	/* 137 */
	{ 0x007fffdbU, 23U },	/* 138 */
	{ 0x007fffdcU, 23U },	/* 139 */
	{ 0x007fffddU, 23U },	/* 140 */
	{ 0x007fffdeU, 23U },	/* 141 */
	{ 0x00ffffebU, 24U },	/* 142 */
	{ 0x007fffdfU, 23U },	/* 143 */
	{ 0x00ffffecU, 24U },	/* 144 */
	{ 0x00ffffedU, 24U },	/* 145 */
	{ 0x003fffd7U, 22U },	/* 146 */
	{ 0x007fffe0U, 23U },	/* 147 */
	{ 0x00ffffeeU, 24U },	/* 148 */
	{ 0x007fffe1U, 23U },	/* 149 */
	{ 0x007fffe2U, 23U },	/* 150 */
	{ 0x007fffe3U, 23U },	/* 151 */
	{ 0x007fffe4U, 23U },	/* 152 */
	{ 0x001fffdcU, 21U },	/* 153 */
	{ 0x003fffd8U, 22U },	/* 154 */
	{ 0x007fffe5U, 23U },	/* 155 */
	{ 0x003fffd9U, 22U },	/* 156 */
	{ 0x007fffe6U, 23U },	/* 157 */
	{ 0x007fffe7U, 23U },	/* 158 */
	{ 0x00ffffefU, 24U },	/* 159 */
	{ 0x003fffdaU, 22U },	/* 160 */
	{ 0x001fffddU, 21U },	/* 161 */
	{ 0x000fffe9U, 20U },	/* 162 */
	{ 0x003fffdbU, 22U },	/* 163 */
	{ 0x003fffdcU, 22U },	/* 164 */
	{ 0x007fffe8U, 23U },	/* 165 */
	{ 0x007fffe9U, 23U },	/* 166 */
	{ 0x001fffdeU, 21U },	/* 167 */
	{ 0x007fffeaU, 23U },	/* 168 */
	{ 0x003fffddU, 22U },	/* 169 */
	{ 0x003fffdeU, 22U },	/* 170 */
	{ 0x00fffff0U, 24U },	/* 171 */
	{ 0x001fffdfU, 21U },	/* 172 */
	{ 0x003fffdfU, 22U },	/* 173 */
	{ 0x007fffebU, 23U },	/* 174 */
	{ 0x007fffecU, 23U },	/* 175 */
	{ 0x001fffe0U, 21U },	/* 176 */
	{ 0x001fffe1U, 21U },	/* 177 */
	{ 0x003fffe0U, 22U },	/* 178 */
	{ 0x001fffe2U, 21U },	/* 179 */
	{ 0x007fffedU, 23U },	/* 180 */
	{ 0x003fffe1U, 22U },	/* 181 */
	{ 0x007fffeeU, 23U },	/* 182 */
	{ 0x007fffefU, 23U },	/* 183 */
	{ 0x000fffeaU, 20U },	/* 184 */
	{ 0x003fffe2U, 22U },	/* 185 */
	{ 0x003fffe3U, 22U },	/* 186 */
	{ 0x003fffe4U, 22U },	/* 187 */
	{ 0x007ffff0U, 23U },	/* 188 */
	{ 0x003fffe5U, 22U },	/* 189 */
	{ 0x003fffe6U, 22U },	/* 190 */
	{ 0x007ffff1U, 23U },	/* 191 */
	{ 0x03ffffe0U, 26U },	/* 192 */
	{ 0x03ffffe1U, 26U },	/* 193 */
	{ 0x000fffebU, 20U },	/* 194 */
	{ 0x0007fff1U, 19U },	/* 195 */
	{ 0x003fffe7U, 22U },	/* 196 */
	{ 0x007ffff2U, 23U },	/* 197 */
	{ 0x003fffe8U, 22U },	/* 198 */
	{ 0x01ffffecU, 25U },	/* 199 */
	{ 0x03ffffe2U, 26U },	/* 200 */
	{ 0x03ffffe3U, 26U },	/* 201 */
	{ 0x03ffffe4U, 26U },	/* 202 */
	{ 0x07ffffdeU, 27U },	/* 203 */
	{ 0x07ffffdfU, 27U },	/* 204 */
	{ 0x03ffffe5U, 26U },	/* 205 */
	{ 0x00fffff1U, 24U },	/* 206 */
	{ 0x01ffffedU, 25U },	/* 207 */
	{ 0x0007fff2U, 19U },	/* 208 */
	{ 0x001fffe3U, 21U },	/* 209 */
	{ 0x03ffffe6U, 26U },	/* 210 */
	{ 0x07ffffe0U, 27U },	/* 211 */
	{ 0x07ffffe1U, 27U },	/* 212 */
	{ 0x03ffffe7U, 26U },	/* 213 */
	{ 0x07ffffe2U, 27U },	/* 214 */
	{ 0x00fffff2U, 24U },	/* 215 */
	{ 0x001fffe4U, 21U },	/* 216 */
	{ 0x001fffe5U, 21U },	/* 217 */
	{ 0x03ffffe8U, 26U },	/* 218 */
	{ 0x03ffffe9U, 26U },	/* 219 */
	{ 0x0ffffffdU, 28U },	/* 220 */
	{ 0x07ffffe3U, 27U },	/* 221 */
	{ 0x07ffffe4U, 27U },	/* 222 */
	{ 0x07ffffe5U, 27U },	/* 223 */
	{ 0x000fffecU, 20U },	/* 224 */
	{ 0x00fffff3U, 24U },	/* 225 */
	{ 0x000fffedU, 20U },	/* 226 */
	{ 0x001fffe6U, 21U },	/* 227 */
	{ 0x003fffe9U, 22U },	/* 228 */
	{ 0x001fffe7U, 21U },	/* 229 */
	{ 0x001fffe8U, 21U },	/* 230 */
	{ 0x007ffff3U, 23U },	/* 231 */
	{ 0x003fffeaU, 22U },	/* 232 */
	{ 0x003fffebU, 22U },	/* 233 */
	{ 0x01ffffeeU, 25U },	/* 234 */
	{ 0x01ffffefU, 25U },	/* 235 */
	{ 0x00fffff4U, 24U },	/* 236 */
	{ 0x00fffff5U, 24U },	/* 237 */
	{ 0x03ffffeaU, 26U },	/* 238 */
	{ 0x007ffff4U, 23U },	/* 239 */
	{ 0x03ffffebU, 26U },	/* 240 */
	{ 0x07ffffe6U, 27U },	/* 241 */
	{ 0x03ffffecU, 26U },	/* 242 */
	{ 0x03ffffedU, 26U },	/* 243 */
	{ 0x07ffffe7U, 27U },	/* 244 */
	{ 0x07ffffe8U, 27U },	/* 245 */
	{ 0x07ffffe9U, 27U },	/* 246 */
	{ 0x07ffffeaU, 27U },	/* 247 */
	{ 0x07ffffebU, 27U },	/* 248 */
	{ 0x0ffffffeU, 28U },	/* 249 */
	{ 0x07ffffecU, 27U },	/* 250 */
	{ 0x07ffffedU, 27U },	/* 251 */
	{ 0x07ffffeeU, 27U },	/* 252 */
	{ 0x07ffffefU, 27U },	/* 253 */
	{ 0x07fffff0U, 27U },	/* 254 */
	{ 0x03ffffeeU, 26U },	/* 255 */
	{ 0x3fffffffU, 30U }	/* EOS */
};

/*
 * The first code of each code length, for decoding.  The code is
 * canonical: sorted by length and then by symbol, the codes of one length
 * follow one another and the first code of the next length is the code
 * after the last one, shifted by the difference of the lengths.  A prefix
 * of length n names a symbol when it is in the huffman_counts[n] codes
 * from huffman_firsts[n].  Derived from huffman_codes; huffman_codes is
 * what the tests check these four tables against.  Indexed by the length
 * in bits; lengths that no symbol has hold 0.
 */
static const uint32_t huffman_firsts[HUFFMAN_LONGEST + 1U] = {
	0x0U, 0x0U, 0x0U, 0x0U, 0x0U, 0x0U,
	0x14U, 0x5cU, 0xf8U, 0x0U, 0x3f8U, 0x7faU,
	0xffaU, 0x1ff8U, 0x3ffcU, 0x7ffcU, 0x0U, 0x0U,
	0x0U, 0x7fff0U, 0xfffe6U, 0x1fffdcU, 0x3fffd2U, 0x7fffd8U,
	0xffffeaU, 0x1ffffecU, 0x3ffffe0U, 0x7ffffdeU, 0xfffffe2U, 0x0U,
	0x3ffffffcU
};

/* How many symbols have each code length (see huffman_firsts). */
static const uint16_t huffman_counts[HUFFMAN_LONGEST + 1U] = {
	0x0U, 0x0U, 0x0U, 0x0U, 0x0U, 0xaU,
	0x1aU, 0x20U, 0x6U, 0x0U, 0x5U, 0x3U,
	0x2U, 0x6U, 0x2U, 0x3U, 0x0U, 0x0U,
	0x0U, 0x3U, 0x8U, 0xdU, 0x1aU, 0x1dU,
	0xcU, 0x4U, 0xfU, 0x13U, 0x1dU, 0x0U,
	0x4U
};

/*
 * The place in huffman_order of the first symbol of each code length
 * (see huffman_firsts).
 */
static const uint16_t huffman_starts[HUFFMAN_LONGEST + 1U] = {
	0x0U, 0x0U, 0x0U, 0x0U, 0x0U, 0x0U,
	0xaU, 0x24U, 0x44U, 0x4aU, 0x4aU, 0x4fU,
	0x52U, 0x54U, 0x5aU, 0x5cU, 0x5fU, 0x5fU,
	0x5fU, 0x5fU, 0x62U, 0x6aU, 0x77U, 0x91U,
	0xaeU, 0xbaU, 0xbeU, 0xcdU, 0xe0U, 0xfdU,
	0xfdU
};

/*
 * The symbols sorted by code length and then by value, which is the order
 * of the codes themselves: the symbol of a code of length n is
 * huffman_order[huffman_starts[n] + (code - huffman_firsts[n])].
 */
static const uint16_t huffman_order[HUFFMAN_SYMBOLS] = {
	48U, 49U, 50U, 97U, 99U, 101U, 105U, 111U, 115U, 116U, 32U, 37U,
	45U, 46U, 47U, 51U, 52U, 53U, 54U, 55U, 56U, 57U, 61U, 65U,
	95U, 98U, 100U, 102U, 103U, 104U, 108U, 109U, 110U, 112U, 114U, 117U,
	58U, 66U, 67U, 68U, 69U, 70U, 71U, 72U, 73U, 74U, 75U, 76U,
	77U, 78U, 79U, 80U, 81U, 82U, 83U, 84U, 85U, 86U, 87U, 89U,
	106U, 107U, 113U, 118U, 119U, 120U, 121U, 122U, 38U, 42U, 44U, 59U,
	88U, 90U, 33U, 34U, 40U, 41U, 63U, 39U, 43U, 124U, 35U, 62U,
	0U, 36U, 64U, 91U, 93U, 126U, 94U, 125U, 60U, 96U, 123U, 92U,
	195U, 208U, 128U, 130U, 131U, 162U, 184U, 194U, 224U, 226U, 153U, 161U,
	167U, 172U, 176U, 177U, 179U, 209U, 216U, 217U, 227U, 229U, 230U, 129U,
	132U, 133U, 134U, 136U, 146U, 154U, 156U, 160U, 163U, 164U, 169U, 170U,
	173U, 178U, 181U, 185U, 186U, 187U, 189U, 190U, 196U, 198U, 228U, 232U,
	233U, 1U, 135U, 137U, 138U, 139U, 140U, 141U, 143U, 147U, 149U, 150U,
	151U, 152U, 155U, 157U, 158U, 165U, 166U, 168U, 174U, 175U, 180U, 182U,
	183U, 188U, 191U, 197U, 231U, 239U, 9U, 142U, 144U, 145U, 148U, 159U,
	171U, 206U, 215U, 225U, 236U, 237U, 199U, 207U, 234U, 235U, 192U, 193U,
	200U, 201U, 202U, 205U, 210U, 213U, 218U, 219U, 238U, 240U, 242U, 243U,
	255U, 203U, 204U, 211U, 212U, 214U, 221U, 222U, 223U, 241U, 244U, 245U,
	246U, 247U, 248U, 250U, 251U, 252U, 253U, 254U, 2U, 3U, 4U, 5U,
	6U, 7U, 8U, 11U, 12U, 14U, 15U, 16U, 17U, 18U, 19U, 20U,
	21U, 23U, 24U, 25U, 26U, 27U, 28U, 29U, 30U, 31U, 127U, 220U,
	249U, 10U, 13U, 22U, 256U
};

/*
 * Counts the octets the Huffman code of a string takes.
 */
size_t
hpack_huffman_length(
	const uint8_t *bytes,
	size_t size)
{
	size_t bits;
	size_t index;

	/* A string of no octets takes none; a missing one is taken as that. */
	if (bytes == NULL)
		return 0;

	/* The code of each octet adds its bits. */
	bits = 0;
	for (index = 0; index < size; index++)
		bits += huffman_codes[bytes[index]].bits;

	/* The last octet is padded, so the bits are rounded up to whole octets. */
	return bits / 8U + ((bits % 8U) != 0U ? 1U : 0U);
}

/*
 * Appends the Huffman code of a string.
 */
int
hpack_huffman_encode(
	const uint8_t *bytes,
	size_t size,
	struct wb_buffer *out)
{
	size_t length;
	size_t index;
	size_t position;
	uint8_t *destination;
	uint64_t pending;
	unsigned pending_bits;
	int error;

	/* A missing buffer, or octets that are not there, break the contract. */
	if (out == NULL)
		return EINVAL;
	if (size > HPACK_INTEGER_LIMIT)
		return EINVAL;
	if (size != 0 && bytes == NULL)
		return EINVAL;

	/* No octets code to nothing. */
	if (size == 0)
		return 0;

	/* The room for the whole code, so that nothing can fail after this. */
	length = hpack_huffman_length(bytes, size);
	error = wb_buffer_reserve(out, length);
	if (error != 0)
		return error;

	/* Packs the codes one after another, the first bit of a code first. */
	destination = out->data + out->length;
	position = 0;
	pending = 0;
	pending_bits = 0;
	for (index = 0; index < size; index++) {
		/* The code goes after the bits still waiting. */
		pending = (pending << huffman_codes[bytes[index]].bits) | huffman_codes[bytes[index]].code;
		pending_bits += huffman_codes[bytes[index]].bits;

		/* Every whole octet that is complete goes out, the oldest bits first. */
		while (pending_bits >= 8U) {
			pending_bits -= 8U;
			destination[position] = (uint8_t)((pending >> pending_bits) & 0xffU);
			position++;
		}
	}

	/* The last octet is filled with the first bits of EOS, which are ones. */
	if (pending_bits != 0U) {
		destination[position] = (uint8_t)(((pending << (8U - pending_bits)) | (0xffU >> pending_bits)) & 0xffU);
		position++;
	}

	/* The octets are part of the buffer, and the buffer stays NUL-ended. */
	out->length += position;
	out->data[out->length] = '\0';
	return 0;
}

/*
 * Appends the octets a Huffman-coded string decodes to.
 */
int
hpack_huffman_decode(
	const uint8_t *bytes,
	size_t size,
	struct wb_buffer *out)
{
	size_t room;
	size_t produced;
	size_t index;
	unsigned shift;
	uint32_t code;
	unsigned length;
	unsigned all_ones;
	unsigned bit;
	uint32_t offset;
	unsigned symbol;
	uint8_t *destination;
	int error;

	/* A missing buffer breaks the contract; no octets decode to nothing. */
	if (out == NULL)
		return EINVAL;
	if (size == 0)
		return 0;
	if (bytes == NULL)
		return EINVAL;

	/*
	 * The most octets the string can decode to: each symbol takes at
	 * least 5 bits.  A size whose bit count does not fit is refused as
	 * memory.
	 */
	if (size > (size_t)SIZE_MAX / 8U)
		return ENOMEM;
	room = size * 8U / HUFFMAN_SHORTEST;
	error = wb_buffer_reserve(out, room);
	if (error != 0)
		return error;

	/* Reads the bits one at a time, the first bit of an octet first. */
	destination = out->data + out->length;
	produced = 0;
	code = 0;
	length = 0;
	all_ones = 1;
	for (index = 0; index < size; index++) {
		for (shift = 8; shift > 0; shift--) {
			/* The next bit lengthens the code being read. */
			bit = (bytes[index] >> (shift - 1U)) & 1U;
			code = (code << 1) | bit;
			length++;
			if (bit == 0U)
				all_ones = 0;

			/* A code shorter than the shortest one names nothing yet. */
			if (length < HUFFMAN_SHORTEST)
				continue;

			/* The code names a symbol when it is among those of its length. */
			if (code < huffman_firsts[length])
				continue;
			offset = code - huffman_firsts[length];
			if (offset >= huffman_counts[length]) {
				/* No symbol is longer than the longest code: the table is complete. */
				if (length >= HUFFMAN_LONGEST)
					goto broken;
				continue;
			}

			/* EOS inside a string is an error (RFC 7541 5.2). */
			symbol = huffman_order[huffman_starts[length] + offset];
			if (symbol == HUFFMAN_EOS)
				goto broken;

			/* The symbol is an octet of the result; the next code starts. */
			if (produced >= room)
				goto broken;
			destination[produced] = (uint8_t)symbol;
			produced++;
			code = 0;
			length = 0;
			all_ones = 1;
		}
	}

	/* What is left is padding: at most 7 bits, all ones (RFC 7541 5.2). */
	if (length > HUFFMAN_PADDING_MAX)
		goto broken;
	if (length != 0U && all_ones == 0U)
		goto broken;

	/* The octets are part of the buffer, and the buffer stays NUL-ended. */
	out->length += produced;
	out->data[out->length] = '\0';
	return 0;

broken:
	/* The result is not kept: the buffer is as it was, with its NUL back where the octets went. */
	out->data[out->length] = '\0';
	return EPROTO;
}
