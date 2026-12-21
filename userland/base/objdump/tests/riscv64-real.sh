#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Runs the riscv64 decoder of objdump on the code the zcc compiler makes and on
# sections that end in the middle of an instruction.
#
# usage: sh riscv64-real.sh CC OBJDUMP AS REPO-ROOT WORK-DIRECTORY
#
# The programs are compiled with zcc (CC) for riscv64 against the headers of the
# checkout, which are laid out as a sysroot under the work directory.  Every
# object must be listed without a failure.  The word rows ".word" of the listing
# and the parcel rows ".short" of the listing are counted.  The compiler puts the
# entries of a switch table in the code section; they are offsets (a value of a
# small size, positive or negative), so the upper half of an entry is a parcel
# 0xffff or 0x0000 (its lower half is read as an instruction, which cannot be
# told from the bytes) and a whole entry that is a word of a small size is a
# word row; both are counted as table entries.  Any other word or parcel row is
# an instruction the decoder did not read, and is a failure; it is printed.
#
# The cut-off sections end in the middle of an instruction: one byte of a
# compressed instruction, three bytes of a 32-bit instruction (each of which starts another 32-bit one), a return followed
# by one byte that starts a longer instruction, and a compressed nop followed by
# one byte, and three bytes of a 32-bit instruction whose second and third bytes
# would be a compressed instruction if they were read from an odd address.  The
# bytes that do not make a whole instruction must be written as data, one byte at
# a time.
#
# The last line printed is "real N" with the number of objects listed.
#

set -u

cc=$1
objdump=$2
as=$3
root=$4
work=$5/real-riscv64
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
		if "$cc" --target=riscv64 --sysroot="$work/sysroot" -I "$root" -c "$source" -o "$object" > "$work/compile.log" 2>&1; then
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
		if ($3 ~ /^\.short /) {
			words++
			if ($3 == ".short 0xffff" || $3 == ".short 0x0000") {
				tables++
			} else {
				unread++
				print "unread parcel: " $3
			}

			next
		}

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
.byte 0x01
.section .cut2, "ax"
.byte 0x13, 0x03, 0x03
.section .cut3, "ax"
.byte 0x67, 0x80, 0x00, 0x00, 0x7f
.section .cut4, "ax"
.byte 0x01, 0x00, 0x13
.section .cut5, "ax"
.byte 0x13, 0x14, 0x15
EOS
if ! "$as" --target=riscv64 -o "$work/cut.o" "$work/cut.s" > "$work/cut.log" 2>&1; then
	cat "$work/cut.log"
	echo "real: FAIL (assembling the cut-off sections)"
	exit 1
fi

"$objdump" -d "$work/cut.o" | awk -F'\t' '/^    [0-9a-f]+:\t/ && $3 != "" { print $3 }' > "$work/cut.text"
printf '.byte 0x01\n.byte 0x13\n.byte 0x03\n.byte 0x03\nret\n.byte 0x7f\nnop\n.byte 0x13\n.byte 0x13\n.byte 0x14\n.byte 0x15\n' > "$work/cut.expected"
if ! cmp -s "$work/cut.text" "$work/cut.expected"; then
	echo "FAIL: the cut-off sections are not written as data"
	diff "$work/cut.expected" "$work/cut.text"
	echo "real: FAIL"
	exit 1
fi

echo "real $count"
exit 0
