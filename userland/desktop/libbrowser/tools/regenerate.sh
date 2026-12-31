#!/bin/sh
# Regenerates browser's committed tables from the published lists they are made from
# (the generated tables are committed, so the base build needs no network).  Each list is
# downloaded into build/browser-lists/ (not the source tree), checked against the SHA-256
# pinned here, and turned into its table by the generator next to this script:
#
#   html/entities-table.c        the WHATWG HTML Standard's named character references (CC BY 4.0)
#   base/encoding-table.c        the WHATWG Encoding Standard's labels and indexes (CC BY 4.0)
#   base/unicode-case-table.c    the Unicode Character Database 16.0.0's case mappings (Unicode License V3)
#   base/unicode-normalize-table.c  the Unicode Character Database 17.0.0's decompositions, compositions and combining classes (Unicode License V3)
#   base/collate-table.c         the Unicode Collation Algorithm 17.0.0's DUCET (Unicode License V3)
#   js/unicode-props-table.c     the Unicode Character Database 17.0.0's properties of \p{...} (Unicode License V3)
#   text/grapheme-table.c        the Unicode Character Database 17.0.0's grapheme cluster breaks (Unicode License V3)
#   text/segment-table.c         the Unicode Character Database 17.0.0's word and sentence breaks and scripts (Unicode License V3; LineBreak.txt is read from /usr/share/unicode)
#   page/find-fold-table.c       the Unicode Character Database 16.0.0's decompositions and small letters, as find in a page takes letters alike (Unicode License V3)
#   text/arabic-table.c          the Unicode Character Database 16.0.0's forms of Arabic letters (Unicode License V3)
#   text/orientation-table.c     the Unicode Character Database's Vertical_Orientation (Unicode License V3; read from /usr/share/unicode, not fetched)
#   text/linebreak-table.c       the Unicode Character Database's Line_Break and East_Asian_Width (Unicode License V3; read from /usr/share/unicode, not fetched)
#   ../website/psl-table.c       Mozilla's Public Suffix List, at a pinned revision of its repository (MPL-2.0)
#
# The notices of the licences are installed with the program (userland/base/licenses/browser/).
# Changing a list means changing its URL and SHA-256 here and committing the regenerated table.
#
#   sh userland/desktop/libbrowser/tools/regenerate.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/../../../.."
src=userland/desktop/libbrowser
lists=build/browser-lists
python=${PYTHON:-/usr/bin/python3}
mkdir -p "$lists"

# The Vertical_Orientation and Line_Break lists are the host's (not fetched yet): without them nothing is regenerated.
orientation=/usr/share/unicode/VerticalOrientation.txt
linebreak=/usr/share/unicode/LineBreak.txt
eaw=/usr/share/unicode/EastAsianWidth.txt
for local_list in "$orientation" "$linebreak" "$eaw"; do
	if [ ! -f "$local_list" ]; then
		echo "regenerate: $local_list is missing (install the Unicode Character Database, e.g. Debian's unicode-data)" >&2
		exit 1
	fi
done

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

fetch https://html.spec.whatwg.org/entities.json \
	d741d877ac77c4194c4ad526b5b4a19aef8dfe411ab840a466891cdbb9f362e6 entities.json
fetch https://encoding.spec.whatwg.org/encodings.json \
	078212b3697f60b81225b6671bd9da2604497abff0aa8e96e4d46605c02ac9e7 encodings.json
fetch https://encoding.spec.whatwg.org/indexes.json \
	b7c8961095f0b4cae8f4a16a5011e7c84047a60c1277e28ee8df9e56074ee509 indexes.json
fetch https://www.unicode.org/Public/16.0.0/ucd/UnicodeData.txt \
	ff58e5823bd095166564a006e47d111130813dcf8bf234ef79fa51a870edb48f UnicodeData-16.0.0.txt
fetch https://www.unicode.org/Public/16.0.0/ucd/SpecialCasing.txt \
	8d5de354eef79f2395a54c9c7dcebbaf3d30fc962d0f85611ea97aa973a0c451 SpecialCasing-16.0.0.txt

fetch https://www.unicode.org/Public/17.0.0/uca/allkeys.txt \
	2503d09367c2639a4fb8fd55e81aaacb0d9fb4ea26600333329bd12456b99ecd allkeys-17.0.0.txt

ucd=https://www.unicode.org/Public/17.0.0/ucd
fetch $ucd/UnicodeData.txt \
	2e1efc1dcb59c575eedf5ccae60f95229f706ee6d031835247d843c11d96470c UnicodeData-17.0.0.txt
fetch $ucd/PropList.txt \
	130dcddcaadaf071008bdfce1e7743e04fdfbc910886f017d9f9ac931d8c64dd PropList-17.0.0.txt
fetch $ucd/DerivedCoreProperties.txt \
	24c7fed1195c482faaefd5c1e7eb821c5ee1fb6de07ecdbaa64b56a99da22c08 DerivedCoreProperties-17.0.0.txt
fetch $ucd/DerivedNormalizationProps.txt \
	71fd6a206a2c0cdd41feb6b7f656aa31091db45e9cedc926985d718397f9e488 DerivedNormalizationProps-17.0.0.txt
fetch $ucd/extracted/DerivedBinaryProperties.txt \
	13dd09d35a9377e33eb388a01e6581d4bfec6b2685316078c341982fa444071a DerivedBinaryProperties-17.0.0.txt
fetch $ucd/auxiliary/GraphemeBreakProperty.txt \
	d6b51d1d2ae5c33b451b7ed994b48f1f4dc62b2272a5831e7fd418514a6bae89 GraphemeBreakProperty-17.0.0.txt
fetch $ucd/auxiliary/WordBreakProperty.txt \
	72274cac1e6b919507db35655c3e175aa27274668a1ece95c28d2069f2ad9852 WordBreakProperty-17.0.0.txt
fetch $ucd/auxiliary/SentenceBreakProperty.txt \
	871c0c985ad95125e25b302414065a10839d068970bceb383ecec138f22a0a18 SentenceBreakProperty-17.0.0.txt
fetch $ucd/emoji/emoji-data.txt \
	2cb2bb9455cda83e8481541ecf5b6dfda66a3bb89efa3fa7c5297eccf607b72b emoji-data-17.0.0.txt
fetch $ucd/Scripts.txt \
	9f5e50d3abaee7d6ce09480f325c706f485ae3240912527e651954d2d6b035bf Scripts-17.0.0.txt
fetch $ucd/ScriptExtensions.txt \
	ec2107e58825a1586acee8e0911ce18260394ac8b87e535ca325f1ccbeb06bc6 ScriptExtensions-17.0.0.txt
fetch $ucd/PropertyValueAliases.txt \
	64e9a5f76f7a1e8b5a47d6a1f9a26522a251208f5276bdfa1559dac7cf2e827a PropertyValueAliases-17.0.0.txt
fetch https://www.unicode.org/Public/17.0.0/emoji/emoji-sequences.txt \
	12cc8267dc33cbd11ed32bcf6fc5dc2ad9c7a77bae1bdfba2f41b1b9b3ead8dd emoji-sequences-17.0.0.txt
fetch https://www.unicode.org/Public/17.0.0/emoji/emoji-zwj-sequences.txt \
	5b25441daed2322b068c5e70cda522946a4f0274df864445a1965a92e5fc5cad emoji-zwj-sequences-17.0.0.txt

# The Public Suffix List: the file of a revision of https://github.com/publicsuffix/list (2026-12-18).
psl=https://raw.githubusercontent.com/publicsuffix/list/12c041cdee5e0c1f58bbb79e9b5bb8866d556023
fetch $psl/public_suffix_list.dat \
	4354ae7182c0999108c563b45831db34692a7deb5c1721cff458be0be115eb0e public_suffix_list.dat
fetch $psl/LICENSE \
	66a3107d5ad6a058aab753eaac2047ccb2ed0e39465dd0fe5844da3e300d5172 public_suffix_list-LICENSE

"$python" "$src/tools/gen-entities.py" "$lists/entities.json" "$src/html/entities-table.c"
"$python" "$src/tools/gen-encodings.py" "$lists/encodings.json" "$lists/indexes.json" "$src/base/encoding-table.c"
"$python" "$src/tools/gen-unicode-case.py" "$lists/UnicodeData-16.0.0.txt" "$lists/SpecialCasing-16.0.0.txt" \
	"$src/base/unicode-case-table.c"
"$python" "$src/tools/gen-unicode-normalize.py" "$lists/UnicodeData-17.0.0.txt" "$lists/DerivedNormalizationProps-17.0.0.txt" \
	"$src/base/unicode-normalize-table.c"
"$python" "$src/tools/gen-unicode-collation.py" "$lists/allkeys-17.0.0.txt" "$lists/UnicodeData-17.0.0.txt" \
	"$src/base/collate-table.c"
"$python" "$src/tools/gen-unicode-props.py" "$lists/UnicodeData-17.0.0.txt" "$lists/PropList-17.0.0.txt" \
	"$lists/DerivedCoreProperties-17.0.0.txt" "$lists/DerivedNormalizationProps-17.0.0.txt" \
	"$lists/DerivedBinaryProperties-17.0.0.txt" "$lists/emoji-data-17.0.0.txt" "$lists/Scripts-17.0.0.txt" \
	"$lists/ScriptExtensions-17.0.0.txt" "$lists/PropertyValueAliases-17.0.0.txt" \
	"$lists/emoji-sequences-17.0.0.txt" "$lists/emoji-zwj-sequences-17.0.0.txt" \
	"$src/js/unicode-props-table.c" "$src/js/unicode-props.h"
"$python" "$src/tools/gen-unicode-arabic.py" "$lists/UnicodeData-16.0.0.txt" "$src/text/arabic-table.c"
"$python" "$src/tools/gen-find-fold.py" "$lists/UnicodeData-16.0.0.txt" "$src/page/find-fold-table.c"
"$python" "$src/tools/gen-unicode-grapheme.py" "$lists/GraphemeBreakProperty-17.0.0.txt" "$lists/emoji-data-17.0.0.txt" \
	"$lists/DerivedCoreProperties-17.0.0.txt" "$src/text/grapheme-table.c"
"$python" "$src/tools/gen-unicode-segment.py" "$lists/WordBreakProperty-17.0.0.txt" "$lists/SentenceBreakProperty-17.0.0.txt" \
	"$lists/Scripts-17.0.0.txt" "$linebreak" "$src/text/segment-table.c"
"$python" "$src/tools/gen-unicode-orientation.py" "$orientation" "$src/text/orientation-table.c"
"$python" "$src/tools/gen-unicode-linebreak.py" "$linebreak" "$eaw" "$src/text/linebreak-table.c"
"$python" "$src/../website/gen-psl.py" "$lists/public_suffix_list.dat" "$src/../website/psl-table.c"
echo "regenerate: $src/html/entities-table.c, $src/base/encoding-table.c, $src/base/unicode-case-table.c, $src/base/unicode-normalize-table.c, $src/base/collate-table.c, $src/js/unicode-props-table.c, $src/page/find-fold-table.c, $src/text/arabic-table.c, $src/text/grapheme-table.c, $src/text/segment-table.c, $src/text/orientation-table.c, $src/text/linebreak-table.c and $src/../website/psl-table.c"
