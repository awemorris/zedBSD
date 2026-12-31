#!/bin/sh
#
# Builds and runs the host test of the list and the details of Remote Files'
# window with libkeiland's drawing, text and widgets, the window's act.c and a
# fake client of the daemon; the buttons, switches and text are read through
# the linker's --wrap.  The pictures are left in OUTDIR as PPM files, and as
# PNG files when python3 has PIL.
#
#   sh tests/remotefiles-detail-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: remotefiles-detail-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
. "$root/tests/remotefiles-view-build.sh"

files=$desktop/remotefiles
wrap=-Wl,--wrap=kl_button,--wrap=keiui_button,--wrap=kl_switch,--wrap=kl_text_draw,--wrap=kl_text_draw_fit
# shellcheck disable=SC2086
"$cc" $flags -o "$out/remotefiles-detail-host-test" $wrap \
	"$root/tests/remotefiles-detail-host-test.c" "$files/act.c" "$files/view.c" "$files/view-list.c" "$files/view-detail.c" \
	"$files/view-text.c" "$files/form.c" "$files/ask.c" "$files/apply.c" $sources -lpthread -lm

status=0
# shellcheck disable=SC2086
timeout 300 "$out/remotefiles-detail-host-test" "$out" $fonts > "$out/detail.log" 2>&1 || status=$?
grep -v '^note:' "$out/detail.log" || true
remotefiles_pictures "$out"

if [ $status -ne 0 ] && ! grep -q '^remotefiles-detail: FAIL' "$out/detail.log"; then
	echo "remotefiles-detail: FAIL (1): status $status"
	exit 1
fi
exit $status
