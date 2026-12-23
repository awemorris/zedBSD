#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Counts the section types and relocation types of every member of the
# given archives (and of the given object files) with the independent ELF
# dump, to compare the inputs the linker must accept with its acceptance
# table.
#
# usage: sh tests/ld/count-inputs.sh ELFDUMP FILE...
#
# Each FILE is an archive ("!<arch>" at its start) or an ELF relocatable
# object.  The members of an archive are written to numbered files below
# $COUNT_INPUTS_DIR (default build/tmp/count-inputs) so that two members
# with one name stay apart.  The output lists, with counts: section type
# and flag pairs, relocation types, section groups, TLS symbols and TLS
# relocation types, init-array sections, common symbols, undefined symbol
# types and the member names that occur more than once.
#

set -u

# Refuses a call without arguments with the usage line.
if [ $# -lt 2 ]; then
	echo "usage: sh tests/ld/count-inputs.sh ELFDUMP FILE..." >&2
	exit 2
fi
dump=$1
shift
if [ ! -x "$dump" ]; then
	echo "count-inputs: $dump is not an executable" >&2
	exit 2
fi
work=${COUNT_INPUTS_DIR:-build/tmp/count-inputs}
mkdir -p "$work" || exit 2

# Writes the members of one archive to numbered files under DIR and prints
# "NUMBER NAME" per member (the long names of the "//" table and the BSD
# "#1/length" form are resolved; the bookkeeping members are skipped).
split_archive() {
	"${PYTHON:-/usr/bin/python3}" -I - "$1" "$2" <<'PYTHON'
import sys

path, outdir = sys.argv[1], sys.argv[2]
data = open(path, "rb").read()
position = 8
table = b""
number = 0
while position + 60 <= len(data):
    header = data[position:position + 60]
    name = header[0:16].decode("latin-1").rstrip()
    size = int(header[48:58].decode("latin-1").strip())
    body = data[position + 60:position + 60 + size]
    position += 60 + size + (size & 1)
    if name.startswith("#1/"):
        length = int(name[3:])
        name = body[:length].split(b"\0")[0].decode("latin-1")
        body = body[length:]
    elif name == "//":
        table = body
        continue
    elif name in ("/", "/SYM64/", "__.SYMDEF", "__.SYMDEF SORTED"):
        continue
    elif name.startswith("/") and name[1:].isdigit():
        start = int(name[1:])
        end = table.index(b"\n", start)
        name = table[start:end].decode("latin-1").rstrip("/")
    else:
        name = name.rstrip("/")
    number += 1
    open("%s/%05d.o" % (outdir, number), "wb").write(body)
    print("%05d %s" % (number, name))
PYTHON
}

names=$work/names.txt
dumps=$work/dumps.txt
: > "$names"
: > "$dumps"
index=0
for file in "$@"; do
	index=$((index + 1))
	directory=$work/input$index
	mkdir -p "$directory" || exit 2
	if [ "$(head -c 7 "$file")" = '!<arch>' ]; then
		split_archive "$file" "$directory" | sed "s|^|$index |" >> "$names"
		for member in "$directory"/*.o; do
			echo "== $member" >> "$dumps"
			"$dump" -S -s -r "$member" >> "$dumps" || echo "count-inputs: bad member $member" >&2
		done
	else
		echo "== $file" >> "$dumps"
		"$dump" -S -s -r "$file" >> "$dumps" || echo "count-inputs: bad file $file" >&2
	fi
done

echo "members: $(wc -l < "$names")"
echo
echo "section type and flags (count):"
grep '^section ' "$dumps" | sed 's/^section [0-9]* [^ ]* type=\([A-Za-z0-9_+x]*\) flags=\([^ ]*\) .*/\1 \2/' | sort | uniq -c | sort -rn
echo
echo "relocation type (count):"
grep '^reloc ' "$dumps" | sed 's/^reloc [^ ]* offset=[^ ]* type=\([A-Za-z0-9_]*([0-9]*)\).*/\1/' | sort | uniq -c | sort -rn
echo
echo "SHT_GROUP sections: $(grep -c '^section [0-9]* [^ ]* type=GROUP' "$dumps")"
echo "TLS symbols (defined or referenced): $(grep -c '^symbol .* type=TLS ' "$dumps")"
echo "TLS relocation types (count):"
grep '^reloc ' "$dumps" | grep -E 'TLS|TPOFF|DTP' | sed 's/^reloc [^ ]* offset=[^ ]* type=\([A-Za-z0-9_]*([0-9]*)\).*/\1/' | sort | uniq -c | sort -rn
echo "init-array style sections:"
grep '^section ' "$dumps" | grep -E 'type=(INIT_ARRAY|FINI_ARRAY|PREINIT_ARRAY)' | sed 's/^section [0-9]* \([^ ]*\) type=\([A-Za-z_]*\).*/\1 \2/' | sort | uniq -c
echo "common symbols: $(grep -c '^symbol .* shndx=COMMON' "$dumps")"
echo "undefined symbol types (count):"
grep '^symbol ' "$dumps" | grep 'shndx=UNDEF' | grep -v 'bind=LOCAL' | sed 's/.* type=\([A-Z_]*\) .*/\1/' | sort | uniq -c
echo "duplicate member names:"
sed 's/^[0-9]* [0-9]* //' "$names" | sort | uniq -d | head
echo "(end)"
