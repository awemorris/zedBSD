#!/bin/sh
# Builds and runs tests/keiland-chrome-edit-host-test.c, the editing of a box
# of the title bar of the layer for a plain Wayland compositor
# (apps/libkeiland/linux/chrome-edit.c) with libkeiland's text input, under
# ASan+UBSan, from the top of the tree.  Of ui.c and input.c only the field's
# commands, the words, the text's cut and the characters are taken; the rest
# is the test's.  Last line: PASS or FAIL.
#
#   sh tests/keiland-chrome-edit-host-test.sh [OUTDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=keiland-chrome-edit-host-test
out=${1:-build/tmp/keiland-chrome-edit}
mkdir -p "$out"
flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all --param asan-globals=0 -ffunction-sections -fdata-sections -Iapps/keiland/include -I."

build() {
	for source in "tests/$name.c" apps/libkeiland/linux/chrome-edit.c userland/desktop/libkeiland/ui/text-input.c \
		apps/libkeiland/linux/edit-text.c userland/desktop/libkeiland/ui/ui.c userland/desktop/libkeiland/ui/input.c; do
		${CC:-cc} $flags -c "$source" -o "$out/$(basename "$source" .c).o" || return 1
	done
	objcopy --keep-global-symbol=keiui_edit_command --keep-global-symbol=keiui_edit_word --keep-global-symbol=keiui_text_cut "$out/ui.o" "$out/ui-part.o" || return 1
	objcopy --keep-global-symbol=kl_key_character "$out/input.o" "$out/input-part.o" || return 1
	${CC:-cc} $flags -Wl,--gc-sections "$out/$name.o" "$out/chrome-edit.o" "$out/edit-text.o" "$out/text-input.o" "$out/ui-part.o" \
		"$out/input-part.o" -lm -o "$out/test"
}

build > "$out/build.log" 2>&1 || {
	cat "$out/build.log"
	echo "$name: FAIL (build)"
	exit 1
}

timeout 60 "$out/test" > "$out/run.log" 2>&1 || {
	cat "$out/run.log"
	echo "$name: FAIL (run)"
	exit 1
}

cat "$out/run.log"
