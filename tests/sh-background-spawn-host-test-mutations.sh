#!/bin/sh
# Mutation check of tests/sh-background-spawn-host-test.sh.
#
#   sh tests/sh-background-spawn-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of exec.c or jobs.c of the sh; the
# test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line
# with the count; exits 1 if any mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/sh-background-spawn-mut}
mkdir -p "$WORK" || exit 2
survived=0

# mutate ID FILE PERL-EXPRESSION: applies the expression to a copy of FILE and runs the test.
mutate() {
	id=$1
	file=$2
	expr=$3
	mkdir -p "$WORK/$id/src"
	cp "$ROOT"/userland/base/sh/*.c "$WORK/$id/src/"
	perl -0pe "$expr" "$ROOT/userland/base/sh/$file" > "$WORK/$id/src/$file"
	if cmp -s "$ROOT/userland/base/sh/$file" "$WORK/$id/src/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/sh-background-spawn-host-test.sh" "$WORK/$id/src" "$WORK/$id/work" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id.log") checks failed)"
	fi
}

# M1: a background command is never spawned.
mutate M1 exec.c 's/child = background_spawn\(body, job\);/child = -1;/'
# M2: the program gets the shell's input, not /dev/null.
mutate M2 exec.c 's/if \(!flags && !stdin_given\) \{/if (0) {/'
# M3: /dev/null replaces an input the command redirects itself.
mutate M3 exec.c 's/if \(!flags && !stdin_given\) \{/if (!flags) {/'
# M4: the shell's own SIGINT and SIGQUIT are not put back.
mutate M4 jobs.c 's/\t\(void\)sigaction\(SIGINT, &old_interrupt, NULL\);\n\t\t\(void\)sigaction\(SIGQUIT, &old_quit, NULL\);\n//'
# M5: the program does not ignore the two signals.
mutate M5 jobs.c 's/quiet = background && !job_control;/quiet = 0;/'
# M6: a here-document is spawned.
mutate M6 exec.c 's/\t\tif \(redirection->op == SH_REDIR_HEREDOC \|\|\n\t\t    redirection->op == SH_REDIR_HERESTRING\)\n\t\t\treturn -1;\n//'
# M7: a failed redirection ends the stand-in job with success.
mutate M7 exec.c 's/sh_exit\(status\);\n\t\treturn child;/sh_exit(0);\n\t\treturn child;/'
# M8: the assignments stay in the shell.
mutate M8 exec.c 's/\tchild = sh_spawn_background\(entry\.path, arguments\.words, job, given\);\n\tsh_var_local_unwind\(saved\);/\tchild = sh_spawn_background(entry.path, arguments.words, job, given);/'
# M9: the redirections stay in the shell.
mutate M9 exec.c 's/(sh_var_local_unwind\(saved\);\n)\tsh_redirect_pop\(\);\n(\tif \(given)/$1$2/'
# M10: a read-only assignment is not left to the subshell.
mutate M10 exec.c 's/\t\tif \(assignment_is_readonly\(assignments\[index\]\)\) \{\n\t\t\tsh_temp_release\(mark\);\n\t\t\treturn -1;\n\t\t\}\n//'
# M11: the program gets the shell's mask with the two signals blocked.
mutate M11 jobs.c 's/\t\tflags \|= POSIX_SPAWN_SETSIGMASK;\n//'
# M12: a word with a substitution is spawned.
mutate M12 exec.c 's/(\tfor \(index = 0; index < node->u\.simple\.word_count; index\+\+\) \{\n)\t\tpure = word_is_pure\(node->u\.simple\.words\[index\]\);\n\t\tif \(!pure\)\n\t\t\treturn -1;\n(\t\}\n\tfor \(index = 0; index < assignment_count)/$1$2/'

if [ "$survived" -eq 0 ]; then
	echo "mutations: all killed"
	exit 0
fi
echo "mutations: $survived survived or not applied"
exit 1
