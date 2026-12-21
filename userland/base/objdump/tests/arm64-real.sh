#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Runs the arm64 decoder of objdump on the code the zcc compiler makes and on
# sections that end in the middle of an instruction.
#
# usage: sh arm64-real.sh CC OBJDUMP AS REPO-ROOT WORK-DIRECTORY
#
# The programs are compiled with zcc (CC) for arm64 against the headers of the
# checkout, which are laid out as a sysroot under the work directory.  Every
# object must be listed without a failure.  The word rows ".word" of the listing
# are counted.  The compiler puts the entries of a switch table in the code
# section; they are offsets (a value of a small size, positive or negative), and
# are counted as table entries.  Any other word row is an instruction the
# decoder did not read, and is a failure; its word is printed.
#
# The cut-off sections hold one to three bytes, and a return followed by one
# byte: the bytes that do not make a whole word must be written as data, one
# byte at a time.
#
# The last line printed is "real N" with the number of objects listed.
#

set -u

cc=$1
objdump=$2
as=$3
root=$4
work=$5/real-arm64
rm -rf "$work"
mkdir -p "$work/sysroot/usr/include" "$work/objects"

# Lays out the headers of the checkout as a sysroot.
for entry in "$root"/include/libc/*; do
	ln -s "$entry" "$work/sysroot/usr/include/$(basename "$entry")"
done
ln -s "$root/include/uapi" "$work/sysroot/usr/include/uapi"

# The programs to compile; each one that compiles is listed.
programs="cat echo ls wc head tail sort uniq cut tr grep sed awk diff ed cp mv rm mkdir date dd od tee"
count=0
for program in $programs; do
	for source in "$root"/userland/base/$program/*.c; do
		[ -f "$source" ] || continue
		object="$work/objects/$program-$(basename "$source" .c).o"
		if "$cc" --target=aarch64 --sysroot="$work/sysroot" -I "$root" -c "$source" -o "$object" > "$work/compile.log" 2>&1; then
			count=$((count + 1))
		else
			rm -f "$object"
		fi
	done
done

if [ "$count" -lt 10 ]; then
	echo "real: FAIL (only $count objects compiled)"
	exit 1
fi

# Lists every object.
: > "$work/all.dump"
for object in "$work"/objects/*.o; do
	if ! "$objdump" -d "$object" >> "$work/all.dump" 2> "$work/objdump.err"; then
		cat "$work/objdump.err"
		echo "real: FAIL (objdump -d failed on $object)"
		exit 1
	fi
done

# Counts the rows of instructions and of words, and sorts the words by their size.
awk -F'\t' '
	/^    [0-9a-f]+:\t/ && $3 != "" {
		rows++
		if ($3 !~ /^\.word /)
			next

		words++
		if ($3 ~ /^\.word 0xffff[0-9a-f][0-9a-f][0-9a-f][0-9a-f]$/ || $3 ~ /^\.word 0x0000[0-9a-f][0-9a-f][0-9a-f][0-9a-f]$/) {
			tables++
		} else {
			unread++
			print "unread word: " $3
		}
	}
	END {
		printf "rows %d, word rows %d (%d table entries)\n", rows, words, tables
		printf "unread %d\n", unread > "/dev/stderr"
	}
' "$work/all.dump" 2> "$work/unread.count"

# A word that is not an offset is an instruction that was not read.
unread=$(sed -n 's/^unread \([0-9][0-9]*\)$/\1/p' "$work/unread.count")
if [ "$unread" != "0" ]; then
	echo "real: FAIL ($unread words of the compiler's code are written as data)"
	exit 1
fi

# Sections that end in the middle of an instruction.
cat > "$work/cut.s" <<'EOS'
.text
.byte 0x01, 0x02
.section .cut2, "ax"
.byte 0x1f, 0x20, 0x03
.section .cut3, "ax"
.byte 0xc0, 0x03, 0x5f, 0xd6, 0x7f
EOS
if ! "$as" --target=aarch64 -o "$work/cut.o" "$work/cut.s" > "$work/cut.log" 2>&1; then
	cat "$work/cut.log"
	echo "real: FAIL (assembling the cut-off sections)"
	exit 1
fi

"$objdump" -d "$work/cut.o" | awk -F'\t' '/^    [0-9a-f]+:\t/ && $3 != "" { print $3 }' > "$work/cut.text"
printf '.byte 0x01\n.byte 0x02\n.byte 0x1f\n.byte 0x20\n.byte 0x03\nret\n.byte 0x7f\n' > "$work/cut.expected"
if ! cmp -s "$work/cut.text" "$work/cut.expected"; then
	echo "FAIL: the cut-off sections are not written as data"
	diff "$work/cut.expected" "$work/cut.text"
	echo "real: FAIL"
	exit 1
fi

echo "real $count"
exit 0
