#!/bin/sh
#
# Builds and runs the host test of the window of Remote Files: the window's own
# source with stand-ins for the compositor's side, the desktop's settings and
# the daemon's client.
#
#   sh tests/remotefiles-window-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: remotefiles-window-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
. "$root/tests/remotefiles-view-build.sh"

files=$desktop/remotefiles
# shellcheck disable=SC2086
"$cc" $flags -o "$out/remotefiles-window-host-test" \
	"$root/tests/remotefiles-window-host-test.c" "$files/act.c" "$files/view.c" "$files/view-list.c" \
	"$files/view-detail.c" "$files/view-text.c" "$files/form.c" "$files/ask.c" "$files/apply.c" "$desktop/panes/panes-keep.c" \
	$sources -lpthread -lm

status=0
# shellcheck disable=SC2086
timeout 120 "$out/remotefiles-window-host-test" "$out" $fonts > "$out/window.log" 2>&1 || status=$?
grep -v -e '^note:' -e 'the fonts could not be read' "$out/window.log" || true

if [ $status -ne 0 ] && ! grep -q '^remotefiles-window: FAIL' "$out/window.log"; then
	echo "remotefiles-window: FAIL (1): status $status"
	exit 1
fi
exit $status
