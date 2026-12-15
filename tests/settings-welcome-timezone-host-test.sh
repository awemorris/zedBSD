#!/bin/sh
# The Welcome's time zone step on the host, through Settings' host renderer
# (plan/ws089/tests/host-build.sh builds the objects, as plan/bugs/BUG-576/
# host-welcome.sh does; this script links them with a stand-in system of its
# own, tests/settings-welcome-timezone-host-stubs.c).  Run from anywhere:
#   sh tests/settings-welcome-timezone-host-test.sh [OUTPUT]   (default build/tmp/welcome-timezone)
# Each run gets a new directory behind OUTPUT (plan/tools/fresh-out.sh); nothing is removed.
# Last line: settings-welcome-timezone-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/welcome-timezone}
. plan/tools/fresh-out.sh
fresh_out "$out"
host=build/ws089-host
status=0
expect() {
	if grep -q -- "$2" "$1"; then
		echo "ok $3"
	else
		echo "FAIL $3 (no line: $2)"
		status=1
	fi
}
refuse() {
	if grep -q -- "$2" "$1"; then
		echo "FAIL $3 (line present: $2)"
		status=1
	else
		echo "ok $3"
	fi
}

# sequence FILE: the Welcome's step numbers the log shows, in order, on one line.
sequence() {
	grep -o "WELCOME step=[0-9]*" "$1" | sed 's/WELCOME step=//' | tr '\n' ' '
}
# expect_sequence FILE EXPECTED NAME
expect_sequence() {
	got=$(sequence "$1")
	if [ "$got" = "$2" ]; then
		echo "ok $3"
	else
		echo "FAIL $3 (steps: $got; expected: $2)"
		status=1
	fi
}

# The zone file the card reads: a file of the test's own, and a compiler that names it (and leaves out one warning
# of the host's compiler that the base objects of the host build trip over without this change).
zonedir="$out/zone"
mkdir -p "$zonedir"
cat > "$out/cc.sh" <<CC
#!/bin/sh
exec cc -Wno-format-truncation -DSE_TIMEZONE_FILE='"$zonedir/timezone"' "\$@"
CC
chmod +x "$out/cc.sh"
outabs=$(cd "$out" && pwd)
CC="$outabs/cc.sh" sh plan/ws089/tests/host-build.sh > "$out/build.log" 2>&1 || true
# A source of Settings that does not compile leaves the objects of the run before in place; that must not pass as a run.
if grep -E '\.c:[0-9]+:[0-9]+: (fatal )?error' "$out/build.log" > "$out/compile-errors.txt"; then
	echo "FAIL a source did not compile (see $out/compile-errors.txt)"
	echo "settings-welcome-timezone-host-test: FAIL"
	exit 1
fi
[ -f $host/obj/host-render.o ] || { echo "FAIL host-build.sh made no objects (see $out/build.log)"; echo "settings-welcome-timezone-host-test: FAIL"; exit 1; }
flags="-O2 -g -std=gnu89 -Wall -Wextra -Werror -Wno-unused-parameter -D_GNU_SOURCE -I$host/include -Iuserland/desktop/settings -I."

# The stand-in system: the renderer's own and the Welcome test's, with the calls this one replaces renamed.
sed -e 's/^kl_system_capabilities(/host_ws089_capabilities(/' -e 's/^kl_system_displays_get(/host_ws089_displays_get(/' \
	-e 's/^kl_system_machine_users(/host_ws089_machine_users(/' -e 's/^kl_system_machine_serial(/host_ws089_machine_serial(/' -e 's/^kl_system_dispatch(/host_ws089_dispatch(/' \
	plan/ws089/tests/host-kl-system.c > "$out/host-kl-system-ws089.c"
sed -e 's/^kl_system_capabilities(/host_576_capabilities(/' plan/bugs/BUG-576/host-kl-system-576.c > "$out/host-kl-system-576.c"
/usr/bin/python3 - "$out/host-render-tz.c" <<'PY'
import sys
s = open('plan/ws089/tests/host-render.c').read()
old = "\tif (getenv(\"HOST_ACCOUNT_RESULT\") != NULL)\n\t\tapp.system = (struct kl_system *)&app;\n\tse_ui_draw(&app, &canvas);"
new = "\tif (getenv(\"HOST_ACCOUNT_RESULT\") != NULL || getenv(\"HOST_ADMIN\") != NULL)\n\t\tapp.system = (struct kl_system *)&app;\n\tif (getenv(\"HOST_ADMIN\") != NULL)\n\t\tapp.kl_app = (struct kl_app *)&app;\n\tse_ui_draw(&app, &canvas);"
assert s.count(old) == 1
s = s.replace(old, new)
# The fonts are in directories of their own now.
s = s.replace("userland/desktop/fonts/Mahora-", "userland/desktop/fonts/mahora/Mahora-")
s = s.replace("userland/desktop/fonts/JetBrainsMono-", "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-")
open(sys.argv[1], 'w').write(s)
PY
cc -O2 -g -Wall -Werror -D_GNU_SOURCE -I$host/include -c "$out/host-kl-system-ws089.c" -o "$out/host-kl-system-ws089.o"
cc -O2 -g -Wall -Werror -D_GNU_SOURCE -I$host/include -c "$out/host-kl-system-576.c" -o "$out/host-kl-system-576.o"
cc -O2 -g -Wall -Werror -D_GNU_SOURCE -I$host/include -c tests/settings-welcome-timezone-host-stubs.c -o "$out/host-stubs.o"
cc $flags -c "$out/host-render-tz.c" -o "$out/host-render-tz.o"
objects=
for object in $host/obj/*.o; do
	case $object in
	*/shared-host-kl-system.o|*/host-render.o) continue ;;
	esac
	objects="$objects $object"
done
cc -o "$out/settings-render" "$out/host-render-tz.o" "$out/host-kl-system-ws089.o" "$out/host-kl-system-576.o" "$out/host-stubs.o" $objects -lm -pthread ||
	{ echo "FAIL link"; echo "settings-welcome-timezone-host-test: FAIL"; exit 1; }
render="timeout 120 $out/settings-render"

# 1. An administrator, no zone set yet: Welcome, Languages, Time zone (Japanese would suggest Tokyo; the display language here is English, so UTC).
HOST_ADMIN=1 $render --page=about scroll=200 control=9003 control=9001 control=9001 draw="$out/1-timezone.ppm" control=9001 > "$out/admin.log" 2>&1 || status=1
expect "$out/admin.log" "WELCOME step=3 name=languages" "admin: the Languages step"
expect "$out/admin.log" "WELCOME step=7 name=timezone" "admin: the Time zone step follows Languages"
expect "$out/admin.log" "WELCOME step=1 name=network" "admin: Network follows the Time zone step"
expect_sequence "$out/admin.log" "0 3 7 1 " "admin: Welcome, Languages, Time zone, Network in that order"

# 2. The card's controls: Europe's button, London's switch, Apply starts the admin action with the request of the two lines.
HOST_ADMIN=1 $render --page=about scroll=200 control=9003 control=9001 control=9001 control=2 control=19 draw="$out/2-london.ppm" control=60 > "$out/apply.log" 2>&1 || status=1
expect "$out/apply.log" "TIMEZONE apply zone=Europe/London" "apply: the zone chosen is applied"
expect "$out/apply.log" "HOST admin action=system-timezone" "apply: the admin action is system-timezone"
expect "$out/apply.log" "HOST admin request=system-timezone|Europe/London|" "apply: the request is two lines"

# 3. The zone the system holds is chosen and its region listed; Apply on it does nothing (no change to ask).
printf 'Asia/Tokyo\n' > "$zonedir/timezone"
HOST_ADMIN=1 $render --page=about scroll=200 control=9003 control=9001 control=9001 draw="$out/3-tokyo.ppm" control=60 > "$out/now.log" 2>&1 && { echo "FAIL now: Apply is clickable on the zone now"; status=1; } || echo "ok now: no Apply on the zone the system holds"
expect "$out/now.log" "no control 60" "now: the renderer found no Apply control"
refuse "$out/now.log" "TIMEZONE apply" "now: nothing is applied"

# 4. Not an administrator: the step is passed over both ways, and the Date & Time page shows no control.
$render --page=about scroll=200 control=9003 control=9001 control=9001 > "$out/user.log" 2>&1 || status=1
refuse "$out/user.log" "name=timezone" "user: no Time zone step"
expect "$out/user.log" "WELCOME step=1 name=network" "user: Languages is followed by Network"
expect_sequence "$out/user.log" "0 3 1 " "user: Welcome, Languages, Network in that order"
$render --page=date-time draw="$out/4-user-page.ppm" > "$out/user-page.log" 2>&1 || status=1
$render --page=date-time control=60 > "$out/user-control.log" 2>&1 && { echo "FAIL user: Apply on the page"; status=1; } || echo "ok user: no Apply on the Date & Time page"
expect "$out/user-control.log" "no control 60" "user: the renderer found no Apply control"

for picture in "$out"/*.ppm; do
	convert "$picture" "${picture%.ppm}.png"
done
[ $status -eq 0 ] && echo "settings-welcome-timezone-host-test: PASS" || echo "settings-welcome-timezone-host-test: FAIL"
exit $status
