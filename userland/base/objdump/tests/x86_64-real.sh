#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Runs the x86_64 decoder of objdump on the code the zcc compiler makes and on
# a section that ends in the middle of an instruction.
#
# usage: sh x86_64-real.sh CC OBJDUMP AS REPO-ROOT WORK-DIRECTORY
#
# The programs are compiled with zcc (CC) against the headers of the checkout,
# which are laid out as a sysroot under the work directory.  Every object must
# be listed without a failure.  The number of rows written as data is printed.
# The rows are in runs; the runs that begin with an opcode of the 0F map or of
# x87 are counted apart, because the compiler's code holds instructions of
# those maps (SSE and x87), which the decoder reads.  A run of this kind whose
# first four bytes are a table entry (a byte and then three bytes of 00 or FF,
# as the offsets of a switch table are) is data in the code and is counted as
# a table; any other run of this kind is a failure, and its bytes are printed.
# The other runs (the tables of a switch and what follows them, which the
# decoder reads as if it were code) are only counted.
#
# The cut-off sections hold two bytes of a move (48 8B, which needs a ModRM
# byte), a lone 0F, and the first byte of a call (E8, which needs four more),
# each in a section of its own: each must be written as data, one byte at a time.
#
# The last line printed is "real N" with the number of objects listed.
#

set -u

cc=$1
objdump=$2
as=$3
root=$4
work=$5/real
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
		if "$cc" --sysroot="$work/sysroot" -I "$root" -c "$source" -o "$object" > "$work/compile.log" 2>&1; then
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

# Counts the rows of instructions and of data, and sorts each run of data by its first opcode.
awk -F'\t' '
	function flush(   i, b, opcode, first) {
		if (run == 0)
			return

		opcode = ""
		first = 0
		for (i = 1; i <= run; i++) {
			b = seq[i]
			if (b ~ /^(66|67|f0|f2|f3|2e|36|3e|26|64|65|4[0-9a-f])$/)
				continue

			opcode = b
			first = i
			break
		}

		if (opcode == "0f" || opcode ~ /^d[89a-f]$/) {
			if (first == 1 && ((seq[2] == "ff" && seq[3] == "ff" && seq[4] == "ff") || (seq[2] == "00" && seq[3] == "00" && seq[4] == "00"))) {
				tables++
			} else {
				later++
				printf "unread instruction bytes:"
				for (i = 1; i <= run; i++)
					printf " %s", seq[i]
				printf "\n"
			}
		} else {
			other++
		}

		run = 0
	}
	/^    [0-9a-f]+:\t/ && $3 != "" {
		rows++
		if ($3 !~ /^\.byte/) {
			flush()
			next
		}

		data++
		if (run < 6) {
			run++
			split($2, bytes, " ")
			seq[run] = bytes[1]
		}

		if (run == 1)
			started = 1
	}
	END {
		flush()
		printf "rows %d, data rows %d\n", rows, data
		printf "data rows are in runs; runs that begin with the 0F map or x87: %d unread, %d table entries; other runs (tables in the code and the rest): %d\n", later, tables, other
		printf "unread %d\n", later > "/dev/stderr"
	}
' "$work/all.dump" 2> "$work/unread.count"

# Instruction bytes of the 0F map or x87 that the decoder wrote as data are a failure.
unread=$(sed -n 's/^unread \([0-9][0-9]*\)$/\1/p' "$work/unread.count")
if [ "$unread" != "0" ]; then
	echo "real: FAIL ($unread runs of instruction bytes of the 0F map or x87 are written as data)"
	exit 1
fi

# A section that ends in the middle of an instruction.
cat > "$work/cut.s" <<'EOS'
.text
.byte 0x48, 0x8b
.section .cut2, "ax"
.byte 0x0f
.section .cut3, "ax"
.byte 0xe8
EOS
if ! "$as" -o "$work/cut.o" "$work/cut.s" > "$work/cut.log" 2>&1; then
	cat "$work/cut.log"
	echo "real: FAIL (assembling the cut-off section)"
	exit 1
fi

"$objdump" -d "$work/cut.o" | awk -F'\t' '/^    [0-9a-f]+:\t/ && $3 != "" { print $3 }' > "$work/cut.text"
printf '.byte 0x48\n.byte 0x8b\n.byte 0x0f\n.byte 0xe8\n' > "$work/cut.expected"
if ! cmp -s "$work/cut.text" "$work/cut.expected"; then
	echo "FAIL: the cut-off section is not written as data"
	diff "$work/cut.expected" "$work/cut.text"
	echo "real: FAIL"
	exit 1
fi

echo "real $count"
exit 0
