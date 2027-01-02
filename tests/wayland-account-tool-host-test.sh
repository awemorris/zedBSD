#!/bin/sh
# Builds and runs, from the top of the tree,
# tests/wayland-account-tool-host-test.c: a change of an account while the
# compositor's event loop collects its ended children.  Last line: PASS or FAIL.
#   sh tests/wayland-account-tool-host-test.sh [BUILD_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/wayland-account-tool}
mkdir -p "$out/include" || exit 1
[ -e "$out/include/keiland" ] || ln -s "$PWD/include/libc/keiland" "$out/include/keiland" || exit 1

# The tools: they read the request, answer, and end a moment later.
cat > "$out/account-admin" <<'EOF' || exit 1
#!/bin/sh
read -r password
read -r operation
if [ "$operation" = refuse ]; then echo "error no-such-user"; exit 1; fi
echo ok
exec >&-
sleep 0.02
EOF
cat > "$out/passwd" <<'EOF' || exit 1
#!/bin/sh
read -r current
read -r fresh
sleep 0.02
EOF
chmod 755 "$out/account-admin" "$out/passwd" || exit 1

# MAIN_C names another copy of main.c.
main_flag=
if [ -n "${MAIN_C:-}" ]; then
	main_flag="-DMAIN_C=\"$MAIN_C\""
fi

# The parts of the compositor the checked paths do not reach are left unresolved.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    -I. -I"$out/include" -Iuserland/desktop/wayland -Iapps/keiland/include \
    -DACCOUNT_ADMIN_PATH="\"$out/account-admin\"" -DACCOUNT_PASSWD_PATH="\"$out/passwd\"" $main_flag \
    tests/wayland-account-tool-host-test.c userland/desktop/wayland/system.c \
    userland/desktop/wayland/threads.c userland/desktop/wayland/backend/zedbsd/account-zedbsd.c -o "$out/test" -pthread ||
	{ echo "FAIL (build)"; exit 1; }
if ! timeout 60 "$out/test" > "$out/run.log" 2>&1; then
	grep -E '^(FAIL|wayland-account-tool)' "$out/run.log" | sort | uniq -c | head -20
	echo "FAIL"
	exit 1
fi
tail -1 "$out/run.log"
echo "PASS"
