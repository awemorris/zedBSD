#!/bin/sh
# Builds and runs tests/text-putc-try-host-test.c against text_try_lock() cut
# out of each driver that has it, and tests/text-putc-try-display-host-test.c
# against kern_text_kernel_putc_try() cut out of the text layer.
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

for src in src/drivers/generic/fb-text.c src/drivers/platform/pcat/graphics/text.c \
    src/drivers/platform/pc98/graphics/text.c; do
	name=$(echo "$src" | tr '/.' '__')
	body="$work/$name.inc"
	cut_function "$src" "static int" text_try_lock "$body"
	cc -std=gnu11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
	    -fno-sanitize-recover=all -DTEXT_TRY_LOCK_BODY="\"$body\"" \
	    "$root/tests/text-putc-try-host-test.c" -o "$work/$name.bin"
	"$work/$name.bin"
done

body="$work/text-display.inc"
cut_function src/kern/tty/text-display.c "void" kern_text_kernel_putc_try "$body"
cc -std=gnu11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -I"$root/include" -DTEXT_TRY_DISPLAY_BODY="\"$body\"" \
    "$root/tests/text-putc-try-display-host-test.c" -o "$work/text-display.bin"
"$work/text-display.bin"
