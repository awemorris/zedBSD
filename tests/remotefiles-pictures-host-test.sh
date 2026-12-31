#!/bin/sh
#
# Draws Remote Files' window in each language into pictures to look at, with
# libkeiland's drawing, text and widgets, the catalogs of
# userland/desktop/locale and a fake client of the daemon.  Texts that had to
# be cut and buttons narrower than their labels are printed.  The pictures are
# left in OUTDIR as PPM files, and as PNG files when python3 has PIL.
#
#   sh tests/remotefiles-pictures-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: remotefiles-pictures-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
. "$root/tests/remotefiles-view-build.sh"

files=$desktop/remotefiles
wrap=-Wl,--wrap=kl_button,--wrap=keiui_button,--wrap=kl_text_draw_fit

# The form's source is read into the test, so it is not built apart.
# shellcheck disable=SC2086
"$cc" $flags -o "$out/remotefiles-pictures-host-test" $wrap \
	"$root/tests/remotefiles-pictures-host-test.c" "$files/view.c" "$files/view-list.c" "$files/view-detail.c" \
	"$files/view-text.c" "$files/ask.c" $sources -lpthread -lm

status=0
# shellcheck disable=SC2086
timeout 600 "$out/remotefiles-pictures-host-test" "$out" "$desktop/locale" $fonts > "$out/pictures.log" 2>&1 || status=$?
grep -v '^note:' "$out/pictures.log" || true
remotefiles_pictures "$out"

if [ $status -ne 0 ]; then
	echo "remotefiles-pictures: FAIL (1): status $status"
	exit 1
fi
