/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Subresource Integrity: the SHA-256, SHA-384 and SHA-512 digests of a resource against an integrity attribute's metadata. */

#include "page/page.h"

#include <stdint.h>
#include <string.h>

/*
 * Tells whether a resource matches an integrity attribute's metadata (space separated "algorithm-digest" tokens, an
 * option after '?' ignored): only the strongest of the supported algorithms named counts, and any of its digests matching
 * is enough; metadata with no supported token matches anything.
 */
int
page_integrity_matches(
	const char *metadata,
	const unsigned char *data,
	size_t length)
{
	static const char *const names[3] = { "sha256", "sha384", "sha512" };
	static const size_t sizes[3] = { 32, 48, 64 };
	unsigned char digest[64];
	char encoded[100];
	const char *cursor;
	const char *end;
	const char *dash;
	const char *stop;
	size_t span;
	size_t made;
	size_t digits;
	int algorithm;
	int best;
	int pass;

	/* The strongest supported algorithm named. */
	best = -1;
	for (pass = 0; pass < 2; pass++) {
		cursor = metadata;
		while (*cursor != '\0') {
			while (*cursor == ' ' || *cursor == '\t' || *cursor == '\n' || *cursor == '\r' || *cursor == '\f')
				cursor++;
			end = cursor;
			while (*end != '\0' && *end != ' ' && *end != '\t' && *end != '\n' && *end != '\r' && *end != '\f')
				end++;
			if (end == cursor)
				break;
			dash = memchr(cursor, '-', (size_t)(end - cursor));
			if (dash != NULL) {
				span = (size_t)(dash - cursor);
				for (algorithm = 0; algorithm < 3; algorithm++) {
					if (strlen(names[algorithm]) != span || strncmp(cursor, names[algorithm], span) != 0)
						continue;
					if (pass == 0 && algorithm > best)
						best = algorithm;
					if (pass == 1 && algorithm == best) {
						/* The digest: up to an option, in either base64 alphabet, padding optional. */
						stop = memchr(dash + 1, '?', (size_t)(end - dash - 1));
						if (stop == NULL)
							stop = end;
						if (algorithm == 0)
							wb_sha256(data, length, digest);
						else
							wb_sha512(data, length, algorithm == 1, digest);
						made = wb_base64(digest, sizes[algorithm], encoded);
						digits = 0;
						while (digits < made && encoded[digits] != '=')
							digits++;
						span = (size_t)(stop - dash - 1);
						while (span > 0 && dash[span] == '=')
							span--;
						if (span == digits) {
							for (made = 0; made < digits; made++) {
								char c;

								c = dash[1U + made];
								if (c == '-')
									c = '+';
								else if (c == '_')
									c = '/';
								if (c != encoded[made])
									break;
							}
							if (made == digits)
								return 1;
						}
					}
				}
			}
			cursor = end;
		}
		if (pass == 0 && best < 0)
			return 1;
	}
	return 0;
}
