#!/bin/sh
# Regenerates libbrotli's committed table (dictionary.c) from the text of RFC 7932.  The
# RFC is downloaded into build/browser-lists/ (not the source tree), checked against the
# SHA-256 pinned here, and turned into the table by gen-brotli-dict.py next to this script
# (which also checks the length and the CRC-32 the RFC states for each table).  The notice of
# the licence is installed with the library (userland/desktop/libbrotli/RFC7932-BSD-2-Clause).
#
#   sh userland/desktop/libbrotli/tools/regenerate.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/../../../.."
src=userland/desktop/libbrotli
lists=build/browser-lists
python=${PYTHON:-/usr/bin/python3}
mkdir -p "$lists"

# fetch URL SHA256 FILE: downloads a list unless it is there already, and checks its SHA-256.
fetch() {
	if [ ! -f "$lists/$3" ]; then
		curl --fail --location --silent --show-error --output "$lists/$3.part" "$1"
		mv "$lists/$3.part" "$lists/$3"
	fi
	actual=$(sha256sum "$lists/$3" | cut -d' ' -f1)
	if [ "$actual" != "$2" ]; then
		echo "regenerate: $lists/$3 has SHA-256 $actual, not the pinned $2" >&2
		exit 1
	fi
}

fetch https://www.rfc-editor.org/rfc/rfc7932.txt \
	394abd1879e016f4eac89512c2acaf92f7b2d67feb8ab58b6b118c213be07146 rfc7932.txt

"$python" "$src/tools/gen-brotli-dict.py" "$lists/rfc7932.txt" "$src/dictionary.c"
echo "regenerate: $src/dictionary.c"
