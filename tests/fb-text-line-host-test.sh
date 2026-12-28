#!/bin/sh
# Builds and runs tests/fb-text-line-host-test.c against the functions of
# src/drivers/generic/fb-text.c that write the board's serial line, cut out of
# the driver.  Usage: tests/fb-text-line-host-test.sh [workdir]
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
work=${1:-${TMPDIR:-$root/build/tmp}/fb-text-line-host-test}
mkdir -p "$work"
body="$work/fb-text-line.inc"
: > "$body"

# cut TYPE-LINE NAME: appends the function's text, from its type line to the closing brace.
cut_function() {
	awk -v ret="$1" -v fn="$2" '
		$0 == ret { held = $0; next }
		held != "" && $0 == fn "(" { print held; held = ""; on = 1 }
		held != "" { held = "" }
		on { print }
		on && /^}$/ { exit }
	' "$root/src/drivers/generic/fb-text.c" > "$work/one.inc"
	test -s "$work/one.inc"
	cat "$work/one.inc" >> "$body"
}

cut_function "static void" line_putc
cut_function "static void" putc_locked
cut_function "static int" text_line_write
cut_function "static void" text_draw
cut_function "static void" text_putc
cut_function "static void" text_putc_fatal
cc -std=c99 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -DTEXT_LINE_BODY="\"$body\"" \
    "$root/tests/fb-text-line-host-test.c" -o "$work/test"
"$work/test"
