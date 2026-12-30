#!/bin/sh
# Builds and runs tests/ime-across-host-test.c with the Japanese engine
# sources on the host under AddressSanitizer and UndefinedBehaviorSanitizer,
# with a small table of words built from tests/ime-across-model.txt.
# Last line: ime-across-host-test: PASS or FAIL.
#
#   sh tests/ime-across-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
name=ime-across-host-test

mkdir -p "$ROOT/build/tmp"
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir -p "$WORK"
else
	WORK=$(mktemp -d "$ROOT/build/tmp/ime-across.XXXXXX")
fi

cd "$ROOT"
D=userland/desktop/ime
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"

# The table of words: version 2 as written, version 1 without its particle and across lines.
/usr/bin/python3 -I "$D/dict/ja-model.py" tests/ime-across-model.txt "$WORK/v2.model"
grep -v -e '^particle' -e '^across' tests/ime-across-model.txt > "$WORK/v1.txt"
/usr/bin/python3 -I "$D/dict/ja-model.py" "$WORK/v1.txt" "$WORK/v1.model"
printf ';; okuri-ari entries.\n;; okuri-nasi entries.\n\343\201\265\343\201\217 /\345\211\257/\347\246\217/\n' > "$WORK/dict.skk"
printf ';; okuri-ari entries.\n\343\202\210m /\350\252\255;\344\272\224\346\256\265/\n\343\202\204k /\347\204\274;\344\272\224\346\256\265/\n\343\201\277r /\350\246\213;\344\270\200\346\256\265/\n\343\201\237\343\201\271r /\351\243\237\343\201\271;\344\270\200\346\256\265/\n\343\201\215k /\350\201\236;\344\272\224\346\256\265/\n\343\201\213k /\346\233\270;\344\272\224\346\256\265/\n\343\201\212k /\347\275\256;\344\272\224\346\256\265/\n\343\201\204k /\350\241\214;\344\272\224\346\256\265/\n;; okuri-nasi entries.\n\343\201\202\343\202\213 /\343\201\202\343\202\213/\n\343\201\213\343\201\221\343\202\213 /\351\247\206\343\201\221\343\202\213/\n\343\201\215\343\202\213 /\345\210\207\343\202\213/\347\235\200\343\202\213/\n\343\201\215\343\202\213\343\201\253 /\347\235\200\343\202\213\350\215\267/\n\343\201\227\343\202\213 /\346\261\201/\n\343\201\204\343\201\254 /\343\201\204\343\201\254/\347\212\254/\n\343\201\255\343\201\223 /\346\240\271\345\255\220/\n\343\202\200\343\201\213\343\201\210 /\345\220\221\343\201\213\343\201\210/\350\277\216\343\201\210/\n\343\201\257\343\201\230\343\202\201\343\201\246 /\345\210\235\343\202\201\343\201\246/\n\343\201\204\343\201\210 /\345\256\266/\n\343\201\202\343\202\201 /\351\233\250/\n\343\201\213\343\201\234 /\351\242\250/\n\343\201\202\343\201\215 /\347\247\213/\n\343\201\235\343\202\211 /\347\251\272/\n' > "$WORK/supplement.skk"
# A noun the system dictionary alone has, for the noun cases.
printf 'かべ /河辺/\n' >> "$WORK/dict.skk"
# The words of the honorific, noun and する cases, added to the supplement dictionary.
cat >> "$WORK/supplement.skk" <<'EOF_HONORIFIC'
;; okuri-ari entries.
きめr /決め;一段/
とr /取;五段/
うけr /受け;一段/
はらw /払;五段/
となr /隣;五段/
はなs /話;五段/
おくr /送;五段/
てんきs /転記;サ変/
あそびm /遊;サ変/
いすをきr /椅子を着;一段/
;; okuri-nasi entries.
おとな /大人/
おはなし /お話/お話し/
よやく /予約/
かくにん /確認/
いん /員/
じかん /時間/
じゅう /十/
ごじゅう /五十/
ごじゆう /ご自由/
おとり /お取り/囮/
おうけ /王家/お受け/
おはらい /お払い/お祓い/
まど /窓/
つくえ /机/
いす /椅子/
かべ /壁/
やま /山/
はし /橋/
てんき /天気/
EOF_HONORIFIC

$CC -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $SAN \
	-Iapps/keiland/include \
	-c userland/desktop/libkeiland/platform/thread-posix.c \
	-o "$WORK/thread-posix.o"

$CC -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wdeclaration-after-statement $SAN \
	-I"$D" -Iapps/keiland/include \
	"tests/$name.c" \
	"$D/output.c" "$D"/ja-*.c \
	"$WORK/thread-posix.o" -pthread -o "$WORK/test"

if ASAN_OPTIONS=detect_leaks=0 timeout 120 "$WORK/test" "$WORK"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
