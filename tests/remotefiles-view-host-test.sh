#!/bin/sh
#
# Builds and runs the host test of the view of Remote Files' window with
# libkeiland's drawing, text and widgets, and a fake client of the daemon.
# The pictures are left in OUTDIR as PPM files, and as PNG files when python3
# has PIL.
#
#   sh tests/remotefiles-view-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: remotefiles-view-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
. "$root/tests/remotefiles-view-build.sh"

files=$desktop/remotefiles
# shellcheck disable=SC2086
"$cc" $flags -o "$out/remotefiles-view-host-test" \
	"$root/tests/remotefiles-view-host-test.c" "$files/view.c" "$files/view-list.c" "$files/view-detail.c" \
	"$files/view-text.c" "$files/form.c" "$files/ask.c" $sources -lpthread -lm

status=0
# shellcheck disable=SC2086
timeout 120 "$out/remotefiles-view-host-test" "$out" $fonts > "$out/view.log" 2>&1 || status=$?
grep -v '^note:' "$out/view.log" || true
remotefiles_pictures "$out"

if [ $status -ne 0 ] && ! grep -q '^remotefiles-view: FAIL' "$out/view.log"; then
	echo "remotefiles-view: FAIL (1): status $status"
	exit 1
fi
exit $status
