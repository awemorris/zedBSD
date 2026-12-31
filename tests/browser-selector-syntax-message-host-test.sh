#!/bin/sh
# Checks the message of the SyntaxError of a selector that cannot be parsed: the
# method, the interface it was called on, and the selector.
# Last line: browser-selector-syntax-message-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selector-syntax-message-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-selector-syntax-message}
name=browser-selector-syntax-message-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body><script>
const cases = [
  [() => document.querySelector("a["), "Failed to execute 'querySelector' on 'Document': 'a[' is not a valid selector."],
  [() => document.querySelectorAll(""), "Failed to execute 'querySelectorAll' on 'Document': The provided selector is empty."],
  [() => document.body.matches("a["), "Failed to execute 'matches' on 'Element': 'a[' is not a valid selector."],
  [() => document.body.closest("::"), "Failed to execute 'closest' on 'Element': '::' is not a valid selector."],
  [() => document.createDocumentFragment().querySelector("1"), "Failed to execute 'querySelector' on 'DocumentFragment': '1' is not a valid selector."]
];
for (const [run, want] of cases) {
  let got = "nothing";
  try { run(); } catch (error) { got = error.name === "SyntaxError" ? error.message : error.name; }
  if (got !== want)
    console.log("WRONG " + got);
}
console.log("DONE");
</script>
HTML

# The page says what is not as wanted.
timeout 60 "$browser" --run --settle-ms=500 "file://$work/page.html" > "$work/log" 2>&1
grep "WRONG" "$work/log"
if grep -q "DONE" "$work/log" && ! grep -q "WRONG" "$work/log"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
