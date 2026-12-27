#!/bin/sh
# Builds and runs, for each driver that has them, tests/text-putc-try-host-test.c
# against text_try_lock() and tests/text-putc-try-wrapper-host-test.c against
# the function that draws one character the HAL printed, both cut out of the
# driver; then tests/text-putc-try-display-host-test.c against
# kern_text_kernel_putc_try() and the functions beside it (kern_text_try_dropped(),
# kern_text_fatal_draw_begin(), kern_text_reveal_fatal()) cut out of the text layer.  The limit of the
# lock's wait is the driver's own value.
# Usage: tests/text-putc-try-host-test.sh [workdir]
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
work=${1:-${TMPDIR:-$root/build/tmp}/text-putc-try-host-test}
mkdir -p "$work"

# cut SOURCE TYPE-LINE NAME OUT: the function's text, from its type line to the closing brace.
cut_function() {
	awk -v ret="$2" -v fn="$3" '
		$0 == ret { held = $0; next }
		held != "" && $0 == fn "(" { print held; held = ""; on = 1 }
		held != "" { held = "" }
		on { print }
		on && /^}$/ { exit }
	' "$root/$1" > "$4"
	test -s "$4"
}

# limit SOURCE: the value of TEXT_TRY_LOCK_SPINS the driver defines.
limit() {
	sed -n 's/^#define TEXT_TRY_LOCK_SPINS[[:space:]]*\([0-9]*\)U.*/\1/p' "$root/$1" | head -n 1
}

# driver SOURCE FLAG WRAPPER-TYPE-LINE WRAPPER-NAME
driver() {
	src=$1
	name=$(echo "$src" | tr '/.' '__')
	body="$work/$name.inc"
	wbody="$work/$name.wrapper.inc"
	spins=$(limit "$src")
	test -n "$spins"
	cut_function "$src" "static int" text_try_lock "$body"
	cc -std=gnu11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
	    -fno-sanitize-recover=all -DTEXT_TRY_LOCK_SPINS="${spins}U" \
	    -DTEXT_TRY_LOCK_BODY="\"$body\"" \
	    "$root/tests/text-putc-try-host-test.c" -o "$work/$name.bin"
	"$work/$name.bin"
	cut_function "$src" "$3" "$4" "$wbody"
	# The framebuffer console sends to the line through a function of its own.
	if [ "$2" = TEST_FB ]; then
		cut_function "$src" "static void" line_putc "$work/$name.line.inc"
		cat "$work/$name.line.inc" "$wbody" > "$work/$name.wrapper.all.inc"
		wbody="$work/$name.wrapper.all.inc"
	fi
	cc -std=gnu11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
	    -fno-sanitize-recover=all -D"$2" -DTEXT_PUTC_TRY_BODY="\"$wbody\"" \
	    "$root/tests/text-putc-try-wrapper-host-test.c" -o "$work/$name.wrapper.bin"
	"$work/$name.wrapper.bin"
}

driver src/drivers/generic/fb-text.c TEST_FB "static int" text_putc_try
driver src/drivers/platform/pcat/graphics/text.c TEST_PCAT "static int" text_putc_try
driver src/drivers/platform/pc98/graphics/text.c TEST_PC98 "static int" text_putc_try

body="$work/text-display.inc"
cut_function src/kern/tty/text-display.c "void" kern_text_kernel_putc_try "$body"
cut_function src/kern/tty/text-display.c "int" kern_text_try_dropped "$work/text-display-dropped.inc"
cut_function src/kern/tty/text-display.c "void" kern_text_fatal_draw_begin "$work/text-display-begin.inc"
cut_function src/kern/tty/text-display.c "void" kern_text_reveal_fatal "$work/text-display-reveal.inc"
cat "$work/text-display-dropped.inc" "$work/text-display-begin.inc" "$work/text-display-reveal.inc" >> "$body"
cc -std=gnu11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -I"$root/include" -DTEXT_TRY_DISPLAY_BODY="\"$body\"" \
    "$root/tests/text-putc-try-display-host-test.c" -o "$work/text-display.bin"
"$work/text-display.bin"
