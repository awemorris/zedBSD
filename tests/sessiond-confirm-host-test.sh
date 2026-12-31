#!/bin/sh
# Builds and runs, under ASan and UBSan from the top of the tree, the host test
# of sessiond's changes for the person at the screen:
# tests/sessiond-confirm-host-test.c with userland/desktop/sessiond/confirm.c,
# confirm-rules.c, auth.c, auth-policy.c and userland/base/common/account.c, and a passkey of the test's own (a
# shell script) in place of /usr/sbin/passkey.  The compiler is $CC, cc by
# default.  The last line is the test's PASS or FAIL; exits 2 if it cannot
# build.
#   sh tests/sessiond-confirm-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/sessiond-confirm-host}
mkdir -p "$out/db" || exit 2
out=$(cd "$out" && pwd) || exit 2
chmod 0700 "$out/db" || exit 2
TMPDIR=$out
export TMPDIR
uid=$(id -u)

# The passkey of the test: the styles are what the file "styles" beside it says,
# a secret is right when it is "right-" and its style, and the fields of a
# set-pin are kept in "setpin".
cat > "$out/passkey" <<SCRIPT
#!/bin/sh
dir=\${0%/*}
read -r operation
read -r name
case "\$operation" in
styles)
	listed=\$(/bin/cat "\$dir/styles")
	case "\$listed" in
	FAIL) echo "fail internal"; exit 1 ;;
	HANG) exec /bin/sleep 100 ;;
	esac
	echo "ok uid=$uid styles=\$listed"
	;;
auth)
	read -r style
	read -r secret
	case "\$secret" in
	"right-\$style") echo "ok uid=$uid" ;;
	hang) exec /bin/sleep 100 ;;
	*) echo "fail bad-secret"; exit 1 ;;
	esac
	;;
set-pin)
	read -r pin
	read -r password
	printf 'set-pin\n%s\n%s\n%s\n' "\$name" "\$pin" "\$password" > "\$dir/setpin"
	case "\$pin" in
	term-ok)
		trap 'echo "ok uid=$uid"; exit 0' TERM
		echo up > "\$dir/started"
		/bin/sleep 100 &
		wait \$!
		exit 3
		;;
	term-silent)
		echo up > "\$dir/started"
		exec /bin/sleep 100
		;;
	refused-pin) echo "fail bad-request"; exit 1 ;;
	esac
	echo "ok uid=$uid"
	;;
*) echo "fail bad-request"; exit 1 ;;
esac
SCRIPT
chmod 0700 "$out/passkey" || exit 2

${CC:-cc} -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I. \
    -DSESSIOND_PASSKEY="\"$out/passkey\"" -DSESSIOND_PASSKEY_MS=3000LL -DSESSIOND_PASSKEY_KEY_MS=3000LL \
    -DSESSIOND_PASSKEY_GRACE_MS=500LL -DSESSIOND_PIN_TRIES_DIRECTORY="\"$out/db\"" \
    -DSESSIOND_PIN_TRIES_PATH="\"$out/db/pin-tries\"" -DTEST_DIRECTORY="\"$out\"" \
    -o "$out/test" tests/sessiond-confirm-host-test.c userland/desktop/sessiond/confirm.c \
    userland/desktop/sessiond/confirm-rules.c userland/desktop/sessiond/auth.c userland/desktop/sessiond/auth-policy.c \
    userland/base/common/account.c -lcrypt ||
	{ echo "sessiond-confirm-host-test: FAIL (build)"; exit 2; }
timeout 150 "$out/test" 2> "$out/log"
status=$?
if [ "$status" -ne 0 ]; then
	echo "sessiond-confirm-host-test: FAIL (status $status, see $out/log)"
	exit 1
fi
