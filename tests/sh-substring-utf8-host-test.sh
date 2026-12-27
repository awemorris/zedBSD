#!/bin/sh
# Builds zedBSD sh on the host and verifies ${#x} and ${x:offset:length}
# with empty values, negative offsets and lengths, invalid UTF-8 byte
# sequences, combining characters, long multibyte strings across checkpoint
# compaction, and cache invalidation on value, positional, and locale changes.
#
#   sh tests/sh-substring-utf8-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp" || exit 2
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir -p "$WORK" || exit 2
else
	WORK=$(mktemp -d "$ROOT/build/tmp/sh-substr-utf8.XXXXXX") || exit 2
fi
WORK=$(cd "$WORK" && pwd) || exit 2
SH="$WORK/sh"
mkdir -p "$WORK/shim/uapi" "$WORK/obj" || exit 2

printf '#define KERN_CONSOLE_CLEAR 0\n' > "$WORK/shim/uapi/console.h"
printf '#include <stdio_ext.h>\n#define fpurge __fpurge\n' > "$WORK/shim/compat.h"

objects=
for source in "$ROOT/userland/base/sh"/*.c; do
	object="$WORK/obj/$(basename "$source" .c).o"
	"$CC" -g -O2 -Wall -Wextra -Werror -std=gnu11 -D_GNU_SOURCE \
		-include stdio.h -include stddef.h -include "$WORK/shim/compat.h" \
		-I"$WORK/shim" -I"$ROOT" -c "$source" -o "$object" || exit 2
	objects="$objects $object"
done
"$CC" $objects -lreadline -o "$SH" || exit 2

bad=0
all=0
check() {
	name=$1
	want=$2
	got=$3
	all=$((all + 1))
	if [ "$want" != "$got" ]; then
		bad=$((bad + 1))
		echo "FAIL $name: want [$want] got [$got]"
	fi
}

run_utf8() {
	timeout 20 env -i PATH=/usr/bin:/bin LANG=C.UTF-8 "$SH" -c "$1" 2>&1
}

run_c() {
	timeout 20 env -i PATH=/usr/bin:/bin LANG=C "$SH" -c "$1" 2>&1
}

# 1. Empty value: length, positive/zero/negative offsets and lengths.
check "empty-utf8" "0:[][][][][]" "$(run_utf8 'x=""; printf "%s:[%s][%s][%s][%s][%s]" "${#x}" "${x:0:1}" "${x:0:0}" "${x:5:1}" "${x: -1:1}" "${x: -5:2}"')"
check "empty-c" "0:[][][][][]" "$(run_c 'x=""; printf "%s:[%s][%s][%s][%s][%s]" "${#x}" "${x:0:1}" "${x:0:0}" "${x:5:1}" "${x: -1:1}" "${x: -5:2}"')"

# 2. Negative offsets, negative lengths, and out-of-range bounds on UTF-8.
check "neg-bounds-utf8" "5:[お][えお][いう][][][え]" "$(run_utf8 'x="あいうえお"; printf "%s:[%s][%s][%s][%s][%s][%s]" "${#x}" "${x: -1:1}" "${x: -2}" "${x:1:-2}" "${x: -99:1}" "${x:99:1}" "${x: -2:-1}"')"

# 3. Negative length ending before offset is an expansion error.
check "neg-len-err" "substring expression < 0" "$(run_utf8 'x="あいうえお"; echo "${x:3:-3}"')"

# 4. Invalid UTF-8 byte sequences (short and >64 bytes across checkpoints).
check "invalid-utf8-short" "6:1:3:1:1:1" "$(run_utf8 '
x=$(printf "a\200あ\377\343\201")
n=${#x}
a=${x:1:1}; b=${x:2:1}; c=${x:3:1}; d=${x:4:1}; e=${x:5:1}
LC_ALL=C
printf "%s:%s:%s:%s:%s:%s" "$n" "${#a}" "${#b}" "${#c}" "${#d}" "${#e}"
')"

check "invalid-utf8-long" "83:1:3:1:1:1" "$(run_utf8 '
p=""
i=0
while [ "$i" -lt 25 ]; do p="${p}あいう"; i=$((i + 1)); done
x=$(printf "%s\200え\377\343\201%s" "$p" "おaZ")
n=${#x}
c0=${x:75:1}; c1=${x:76:1}; c2=${x:77:1}; c3=${x:78:1}; c4=${x:79:1}
LC_ALL=C
printf "%s:%s:%s:%s:%s:%s" "$n" "${#c0}" "${#c1}" "${#c2}" "${#c3}" "${#c4}"
')"

# 5. Combining characters (code-point counting in UTF-8, >64 bytes).
check "combining-utf8" "65:[e][3][か][6][Z]" "$(run_utf8 '
p=""
i=0
while [ "$i" -lt 30 ]; do p="${p}あ"; i=$((i + 1)); done
e_comb=$(printf "e\314\201")
ka_comb=$(printf "か\343\202\231")
x="${p}${e_comb}${p}${ka_comb}Z"
n=${#x}
c_base=${x:30:1}
c_comb=${x:31:1}
c_kbase=${x:62:1}
c_kcomb=${x:63:1}
c_end=${x: -1:1}
s1="${c_base}${c_comb}"
s2="${c_kbase}${c_kcomb}"
LC_ALL=C
printf "%s:[%s][%s][%s][%s][%s]" "$n" "$c_base" "${#s1}" "$c_kbase" "${#s2}" "$c_end"
')"

# 6. Cache invalidation on variable reassignment, unset, and local scope.
check "invalidate-reassign" "40:[あ]:40:[い]:0" "$(run_utf8 '
a=""; b=""; i=0
while [ "$i" -lt 40 ]; do a="${a}あ"; b="${b}い"; i=$((i + 1)); done
x=$a
r1="${#x}:[${x:35:1}]"
x=$b
r2="${#x}:[${x:35:1}]"
unset x
printf "%s:%s:%s" "$r1" "$r2" "${#x}"
')"

check "invalidate-local" "40:[あ]:40:[い]:40:[あ]" "$(run_utf8 '
a=""; b=""; i=0
while [ "$i" -lt 40 ]; do a="${a}あ"; b="${b}い"; i=$((i + 1)); done
x=$a
r1="${#x}:[${x:30:1}]"
f() {
	local x
	x=$b
	r2="${#x}:[${x:30:1}]"
}
f
r3="${#x}:[${x:30:1}]"
printf "%s:%s:%s" "$r1" "$r2" "$r3"
')"

# 7. Cache invalidation on positional parameter replacement.
check "invalidate-positional" "40:[あ]:40:[い]" "$(run_utf8 '
a=""; b=""; i=0
while [ "$i" -lt 40 ]; do a="${a}あ"; b="${b}い"; i=$((i + 1)); done
set -- "$a"
r1="${#1}:[${1:30:1}]"
set -- "$b"
r2="${#1}:[${1:30:1}]"
printf "%s:%s" "$r1" "$r2"
')"

# 8. Cache invalidation on locale switch (C.UTF-8 -> C -> C.UTF-8).
check "invalidate-locale" "40:[あ]:120:1:40:[あ]" "$(run_utf8 '
x=""; i=0
while [ "$i" -lt 40 ]; do x="${x}あ"; i=$((i + 1)); done
r1="${#x}:[${x:30:1}]"
LC_ALL=C
c_one=${x:30:1}
r2="${#x}:${#c_one}"
unset LC_ALL
r3="${#x}:[${x:30:1}]"
printf "%s:%s:%s" "$r1" "$r2" "$r3"
')"

# 9. Two long variables interleaved + forward and reverse iteration.
check "two-vars-fwd-rev" "ok" "$(run_utf8 '
x=""; y=""; i=0
while [ "$i" -lt 80 ]; do x="${x}あ"; y="${y}い"; i=$((i + 1)); done
x="${x}終"; y="${y}末"
i=0; n=${#x}; ok=1
while [ "$i" -lt "$n" ]; do
	cx=${x:$i:1}; cy=${y:$i:1}
	if [ "$i" -eq 80 ]; then
		[ "$cx" = "終" ] && [ "$cy" = "末" ] || ok=0
	else
		[ "$cx" = "あ" ] && [ "$cy" = "い" ] || ok=0
	fi
	i=$((i + 1))
done
[ "${x: -1:1}" = "終" ] && [ "${y: -1:1}" = "末" ] || ok=0
[ "$ok" -eq 1 ] && echo ok || echo bad
')"

# 10. Checkpoint compaction (>4096 characters) with forward and backward jumps.
check "checkpoint-compaction" "4200:[頭][甲][乙][尾][尾][甲乙][頭]" "$(run_utf8 '
c10="ああああああああああ"
c100="${c10}${c10}${c10}${c10}${c10}${c10}${c10}${c10}${c10}${c10}"
c1000="${c100}${c100}${c100}${c100}${c100}${c100}${c100}${c100}${c100}${c100}"
c4000="${c1000}${c1000}${c1000}${c1000}"
c94="${c10}${c10}${c10}${c10}${c10}${c10}${c10}${c10}${c10}ああああ"
c102="${c100}ああ"
x="頭${c4000}${c94}甲乙${c102}尾"
# Jump forward past 4096, then backward, then to end via negative offset.
printf "%s:[%s][%s][%s][%s][%s][%s][%s]" \
	"${#x}" "${x:0:1}" "${x:4095:1}" "${x:4096:1}" "${x:4199:1}" \
	"${x: -1:1}" "${x: -105:2}" "${x:0:1}"
')"

if [ "$bad" -ne 0 ]; then
	echo "sh-substring-utf8-host-test: FAIL ($bad/$all)"
	exit 1
fi
echo "sh-substring-utf8-host-test: PASS ($all/$all)"
exit 0
