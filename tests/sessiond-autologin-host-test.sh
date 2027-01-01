#!/bin/sh
# Builds and runs, from the top of the tree, tests/sessiond-autologin-host-test.c
# with sessiond's real main.c: the automatic login has one turn in each boot.
#
#   sh tests/sessiond-autologin-host-test.sh [BUILD_DIR]
#
# SESSIOND_MAIN_C and INIT_MAIN_C name other copies of the two main.c.  Last
# line: PASS or FAIL.
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
top=$(pwd)
out=${1:-build/tmp/sessiond-autologin}
mkdir -p "$out/include/sys" || exit 1
[ -e "$out/include/uapi" ] || ln -s "$top/include/uapi" "$out/include/uapi" || exit 1

# The host's C library has no sysctl; the test gives the call.
printf '#include <stddef.h>\nint sysctlbyname(const char *, void *, size_t *, const void *, size_t);\n' > "$out/include/sys/sysctl.h" || exit 1

main_flag=
if [ -n "${SESSIOND_MAIN_C:-}" ]; then
	main_flag="-DSESSIOND_MAIN_C=\"$SESSIOND_MAIN_C\""
fi

# The mark is made again at each boot only when init removes the last one's,
# and does so before it can start a service: the removal is in
# make_runtime_directories, and main calls that before it reads the services.
if ! awk '
	/^[a-z_0-9]+\($/ { name = substr($0, 1, length($0) - 1) }
	name == "make_runtime_directories" && /unlink\(KERN_AUTOLOGIN_DONE\)/ { removed = 1 }
	name == "main" && /make_runtime_directories\(\);/ && !made { made = NR }
	name == "main" && /(load_services|start_enabled_services|start_round|spawn_service|handle_request)\(/ && !started { started = NR }
	/^}/ { name = "" }
	END { exit !(removed && made && started && made < started) }
' "${INIT_MAIN_C:-userland/base/init/main.c}"; then
	echo "FAIL (init does not remove the mark before it can start a service)"
	exit 1
fi

flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -I. -I$out/include -Iuserland/desktop/sessiond"
${CC:-cc} $flags $main_flag tests/sessiond-autologin-host-test.c userland/desktop/sessiond/fallback-rules.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }

# The marks go into a directory of their own, new in every run.
mark_dir=$(mktemp -d "$out/run.XXXXXX") || { echo "FAIL (no directory for the marks)"; exit 1; }
if ! timeout 60 "$out/test" "$mark_dir" > "$out/log" 2>&1; then
	grep -E '^FAIL|checks' "$out/log"
	echo "FAIL"
	exit 1
fi

tail -1 "$out/log"
echo "PASS"
