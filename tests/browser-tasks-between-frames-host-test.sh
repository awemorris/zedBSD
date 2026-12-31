#!/bin/sh
# # Checks that a page whose endless animations make each frame slow still runs
# # its tasks: a chain of messages goes on many times between two frames, and
# # the frames go on too.
# Last line: browser-tasks-between-frames-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-tasks-between-frames-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-tasks-between-frames.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-tasks-between-frames-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>
@keyframes s{to{background-position:200% 0}}
i{display:block;height:6px;margin:1px;border-radius:3px;background:linear-gradient(90deg,#ccc,#eee,#ccc);background-size:200% 100%;animation:s 1s infinite linear}
</style><body><script>
for (let i = 0; i < 2000; i++) document.body.append(document.createElement('i'));
addEventListener('load', () => setTimeout(() => {
	let messages = 0, frames = 0, ended = false;
	const channel = new MessageChannel();
	channel.port1.onmessage = () => { messages++; if (!ended) channel.port2.postMessage(0); };
	channel.port2.postMessage(0);
	const frame = () => { frames++; if (!ended) requestAnimationFrame(frame); };
	requestAnimationFrame(frame);
	setTimeout(() => {
		ended = true;
		console.log((messages >= 20 * frames ? 'PASS ' : 'FAIL ') + 'messages between slow frames' + (messages >= 20 * frames ? '' : ': ' + messages + ' in ' + frames + ' frames'));
		console.log((frames >= 1 ? 'PASS ' : 'FAIL ') + 'the frames go on' + (frames >= 1 ? '' : ': ' + frames));
		console.log('done');
	}, 1500);
}, 300));
</script>
HTML

# The page writes a line for each check, and "done" after the last.
timeout 60 "$browser" --run --width=800 --height=600  --threads --settle-ms=5000 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
