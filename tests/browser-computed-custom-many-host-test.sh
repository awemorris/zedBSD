#!/bin/sh
# Checks that a script reads the names of a style with many custom properties
# (16000, half of them the parent's) in time that grows with their number and
# not with its square: by length and item(), the names in their order, and
# again after one more property is set.
# Last line: browser-computed-custom-many-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-computed-custom-many-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-computed-custom-many}
name=browser-computed-custom-many-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

/usr/bin/python3 -I - "$browser" "$work/page.html" <<'PY'
import resource, subprocess, sys

browser, path = sys.argv[1:3]

PAGE = '''<!DOCTYPE html><meta charset=utf-8><style id=s></style><div id=p><div id=q></div></div><script>
const half = 8000;
let own = '', parent = '';
for (let i = 0; i < half; i++) {
	own += '--own' + i + ':' + i + ';';
	parent += '--parent' + i + ':' + i + ';';
}
s.textContent = '#p{' + parent + '}#q{' + own + '--parent3:q}';
const style = getComputedStyle(q);
function read() {
	const names = new Set();
	let count = 0;
	for (let i = 0; i < style.length; i++) {
		const name = style.item(i);
		if (name.startsWith('--')) { names.add(name); count++; }
	}
	return count + ' ' + names.size;
}
let told = style.length > 0 ? 'some' : 'none';
if (READ) {
	told = read();
	q.style.setProperty('--more', '1');
	told += ' ' + read() + ' ' + style.getPropertyValue('--parent3');
}
console.log('GOT ' + told);
</script>'''

# The processor's time a page takes, and what it said.
def run(read):
	with open(path, 'w') as out:
		out.write(PAGE.replace('READ', read))
	before = resource.getrusage(resource.RUSAGE_CHILDREN)
	result = subprocess.run([browser, '--run', '--settle-ms=10', path], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300)
	after = resource.getrusage(resource.RUSAGE_CHILDREN)
	text = result.stdout.decode('utf-8', 'replace')
	said = [line.split('GOT ', 1)[1].strip() for line in text.splitlines() if 'GOT ' in line]
	return after.ru_utime + after.ru_stime - before.ru_utime - before.ru_stime, said

still, said_still = run('false')
reading, said = run('true')
print('%.2f s without the reading, %.2f s with it' % (still, reading))
if said_still != ['some'] or said != ['16000 16000 16001 16001 q']:
	print(' got', said_still, said)
	sys.exit(1)
sys.exit(0 if reading - still < 2.0 else 1)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
