#!/bin/sh
# Mutation check of tests/sessiond-power-host-test.sh.
#
#   sh tests/sessiond-power-host-test-mutations.sh [WORKDIR]
#
# Each M mutation changes one thing in a copy of sessiond's power.c,
# power-rules.c or service.c, of account.c or of zsv1-client.c; the tests
# must run and FAIL for it.
# Each G mutation takes one mock out of a copy of the first test, or calls a
# program with no mock; the check of the objects must refuse it, and nothing
# is linked (the script is run with GATE_ONLY=1, so a check that does not work
# cannot run a program that would act on the host).  Prints `ID: KILLED` or
# `ID: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived, did not apply or did not build.  Nothing is removed: the copies
# stay under WORKDIR.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/sessiond-power-mut}
survived=0
n=0
power_c=$ROOT/userland/desktop/sessiond/power.c
rules_c=$ROOT/userland/desktop/sessiond/power-rules.c
client_c=$ROOT/userland/base/service/zsv1-client.c
service_c=$ROOT/userland/desktop/sessiond/service.c
account_c=$ROOT/userland/base/common/account.c
test_c=$ROOT/tests/sessiond-power-host-test.c

# copy_with ID SOURCE PERL-EXPRESSION: makes a changed copy; reports whether it changed.
copy_with() {
	mkdir -p "$WORK/$1" || exit 1
	cp "$2" "$WORK/$1/$(basename "$2")" || exit 1
	perl -0pi -e "$3" "$WORK/$1/$(basename "$2")" || exit 1
	! cmp -s "$2" "$WORK/$1/$(basename "$2")"
}

# verdict ID RESULT EXPECTED: the last line of the run must be the expected kind of failure.
verdict() {
	case $2 in
	$3) echo "$1: KILLED ($2)" ;;
	*) echo "$1: SURVIVED ($2)"; survived=$((survived + 1)) ;;
	esac
}

# mutate ID VARIABLE SOURCE PERL-EXPRESSION: a change the tests must fail for.
mutate() {
	n=$((n + 1))
	if ! copy_with "$1" "$3" "$4"; then
		echo "$1: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	result=$(cd "$ROOT" && env "$2=$WORK/$1/$(basename "$3")" sh tests/sessiond-power-host-test.sh "$WORK/$1/out" 2>&1 | tail -1)
	verdict "$1" "$result" 'FAIL'
}

# gate_mutate ID PERL-EXPRESSION: a test that lost a mock must be refused before it is linked.
gate_mutate() {
	n=$((n + 1))
	if ! copy_with "$1" "$test_c" "$2"; then
		echo "$1: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	result=$(cd "$ROOT" && GATE_ONLY=1 TEST_C="$WORK/$1/sessiond-power-host-test.c" sh tests/sessiond-power-host-test.sh "$WORK/$1/out" 2>&1 | tail -1)
	verdict "$1" "$result" 'FAIL (gate*'
}

# M1: a request init has scheduled is asked again.
mutate M1 SESSIOND_POWER_C "$power_c" 's/\tif \(power_scheduled\) \{\n.*?\treturn 0;\n\t\}\n//s'
# M2: stopping is not looked at.
mutate M2 SESSIOND_POWER_C "$power_c" 's/\tif \(sessiond_stopping\) \{\n.*?\treturn EBUSY;\n\t\}\n//s'
# M3: a session hears only ERROR while sessiond stops.
mutate M3 SESSIOND_POWER_C "$power_c" 's/\tif \(error == EBUSY\) \{\n\t\t\(void\)write\(control, "ERROR busy\\n", 11U\);\n\t\treturn;\n\t\}\n//'
# M4: no signal when the socket fails.
mutate M4 SESSIOND_POWER_C "$power_c" 's/result = kill\(1, way->signal_number\);/result = socket_error == 0 ? kill(1, way->signal_number) : -1;\n\t\terrno = socket_error;/'
# M5: the two signals are swapped.
mutate M5 SESSIOND_POWER_RULES_C "$rules_c" 's/signal_number = SIGUSR1;/signal_number = SIGWAIT;/; s/signal_number = SIGINT;/signal_number = SIGUSR1;/; s/signal_number = SIGWAIT;/signal_number = SIGINT;/'
# M6: init's refusal counts as done.
mutate M6 SESSIOND_POWER_C "$power_c" 's/return response\.error_number;/return 0;/; s/!response\.ended \|\| response\.error_present \|\| /!response.ended || /'
# M7: the token is not looked at.
mutate M7 SESSIOND_POWER_C "$power_c" 's/differs != 0 \|\| response\.service_count/(differs != 0 && differs == 0) || response.service_count/'
# M8: a request that reached nobody counts as taken.
mutate M8 SESSIOND_POWER_C "$power_c" 's/(\t\/\* Neither way reached init\. \*\/\n\tif \(signal_error != 0\))\n\t\treturn signal_error;/$1 {\n\t\tsessiond_power_started = 1;\n\t\treturn signal_error;\n\t}/'
# M9: the long deadline of the service requests is used.
mutate M9 SESSIOND_POWER_C "$power_c" 's/SESSIOND_POWER_WAIT_SECONDS\);/ZSV1_CLIENT_TIMEOUT_SECONDS);/'
# M10: the caller's deadline is not used.
mutate M10 ZSV1_CLIENT_C "$client_c" 's/make_deadline\(&deadline, seconds\)/make_deadline(&deadline, seconds * 0U + ZSV1_CLIENT_TIMEOUT_SECONDS)/'
# M11: stopping is looked at before what init has scheduled.
mutate M11 SESSIOND_POWER_C "$power_c" 's/(\t\/\* init has scheduled a request already\. \*\/\n\tif \(power_scheduled\) \{\n.*?\n\t\}\n)\n(.*?\tif \(sessiond_stopping\) \{\n.*?\n\t\}\n)/$2\n$1/s'
# M12: sessiond's log is written before init is asked.
mutate M12 SESSIOND_POWER_C "$power_c" 's/(\t\/\* init.s socket first, then its signal\. \*\/\n)/\tsessiond_log("SESSIOND POWER %s from=%s", what, from);\n$1/'
# M13: nothing goes to the system log before init is asked.
mutate M13 SESSIOND_POWER_C "$power_c" 's/\tsyslog\(LOG_NOTICE, "%s from %s", what, from\);\n//'
# M14: a request only the signal carried is not asked again.
mutate M14 SESSIOND_POWER_C "$power_c" 's/if \(power_scheduled\) \{/if (power_scheduled || sessiond_power_started) {/'
# M15: a request that is not sent leaves no line in sessiond's log.
mutate M15 SESSIOND_POWER_C "$power_c" 's/\t\tsessiond_log\("SESSIOND POWER %s from=%s asked=no reason=[a-z]*", what, from\);\n//g'
# M16: a user read as removed keeps the answer of the session's start.
mutate M16 SESSIOND_POWER_C "$power_c" 's/\tif \(unread == 0 && !in_wheel\)\n\t\taccount->wheel_at_start = 0;\n//'
# M17: the answer of the start decides even when the file was read.
mutate M17 SESSIOND_POWER_RULES_C "$rules_c" 's/(if \(error == 0\)\n\t\treturn )in_wheel;/$1at_start + in_wheel * 0;/'
# M18: the answer of the start adds to a read.
mutate M18 SESSIOND_POWER_RULES_C "$rules_c" 's/(if \(error == 0\)\n\t\treturn )in_wheel;/$1in_wheel || at_start;/'
# M19: any failure of the read leaves the start's answer to decide.
mutate M19 SESSIOND_POWER_RULES_C "$rules_c" 's/if \(error == ENXIO \|\| error == EIO\)/if (error != 0)/'
# M20: a start that cannot read the file counts the user as in wheel.
mutate M20 SESSIOND_POWER_C "$power_c" 's/wheel_at_start = error == 0 && in_wheel;/wheel_at_start = error != 0 || in_wheel;/'
# M21: a read during the session raises the start's answer.
mutate M21 SESSIOND_POWER_C "$power_c" 's/if \(unread == 0 && !in_wheel\)\n\t\taccount->wheel_at_start = 0;/if (unread == 0)\n\t\taccount->wheel_at_start = in_wheel;/'
# M22: what SERVICE, ADMIN and sudo ask keeps the last read answer.
mutate M22 ACCOUNT_C "$account_c" 's/\t\(void\)account_wheel_read\(name, primary, &in_wheel\);\n\treturn in_wheel;/\tstatic int last;\n\n\tif (account_wheel_read(name, primary, &in_wheel) == 0)\n\t\tlast = in_wheel;\n\treturn last;/'
# M23: SERVICE takes the start's answer too.
mutate M23 SESSIOND_SERVICE_C "$service_c" 's/in_wheel = account_in_wheel\(name, account->passwd.pw_gid\);/in_wheel = account_in_wheel(name, account->passwd.pw_gid) || account->wheel_at_start;/'
# M24: errno is not cleared, so a group not there looks like a failed read.
mutate M24 ACCOUNT_C "$account_c" 's/\terrno = 0;\n(\twheel = getgrnam)/$1/'
# M25: the line about the unread file is written before init is asked.
mutate M25 SESSIOND_POWER_C "$power_c" 's/(\terror = sessiond_power_ask\(&way, what, name\);\n)\n(\t\/\* Logged only after asking[^\n]*\n\tif \(unread != 0\)\n\t\tsessiond_log\([^\n]*\n)/$2$1/'
# M26: the user ID is taken for the group ID when the right is read.
mutate M26 SESSIOND_POWER_C "$power_c" 's/unread = account_wheel_read\(name, account->passwd\.pw_gid, &in_wheel\);/unread = account_wheel_read(name, account->passwd.pw_uid, &in_wheel);/'
# M27: a read that ran out of memory leaves the start's answer to decide.
mutate M27 SESSIOND_POWER_RULES_C "$rules_c" 's/if \(error == ENXIO \|\| error == EIO\)/if (error == ENXIO || error == EIO || error == ENOMEM)/'

# G1: kill reaches the real call.
gate_mutate G1 's/#define kill test_kill\n/#define kill(pid, number) ((void)test_kill, kill(pid, number))\n/'
# G2: a call that starts a shell, which has no mock at all.
gate_mutate G2 's/\z/\nFILE *probe_shell(void);\nFILE *probe_shell(void) { return popen("", "r"); }\n/'

echo "mutations: $n, survived: $survived"
[ "$survived" -eq 0 ]
