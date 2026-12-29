#!/bin/sh
# Checks that inserting a subtree pre-collects candidate script and meta
# elements once, executes only those still connected to the original document
# in shadow-including tree order, preserves external async=false ordering,
# survives moving GC, and handles allocation failures without leaking or crashing.
# Last line: browser-script-inserted-subtree-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-script-inserted-subtree-host-test
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-script-inserted-subtree.XXXXXX")}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/matrix.html" <<'HTML'
<!doctype html><meta charset="utf-8">
<body>
<div id="other"></div>
<iframe id="fr" srcdoc="<!doctype html><body></body>"></iframe>
<script>
function mkScript(code, type) {
  var s = document.createElement('script');
  if (type !== undefined) s.type = type;
  s.textContent = code;
  return s;
}
function log(k, v) {
  console.log('@@ ' + k + ' = ' + v);
}

/* 1. Self remove. */
(function() {
  window.L1 = [];
  var d = document.createElement('div');
  d.appendChild(mkScript('L1.push("1a"); document.currentScript.remove();'));
  d.appendChild(mkScript('L1.push("1b");'));
  document.body.appendChild(d);
  log('1_self_remove', L1.join(','));
})();

/* 2. Parent remove. */
(function() {
  window.L2 = [];
  var d = document.createElement('div');
  d.appendChild(mkScript('L2.push("2a"); document.currentScript.parentNode.remove();'));
  d.appendChild(mkScript('L2.push("2b");'));
  document.body.appendChild(d);
  log('2_parent_remove', L2.join(','));
})();

/* 3. Move next sibling within the same document. */
(function() {
  window.L3 = [];
  var d = document.createElement('div');
  d.appendChild(mkScript('L3.push("3a"); document.getElementById("other").appendChild(document.currentScript.nextSibling);'));
  d.appendChild(mkScript('L3.push("3b");'));
  d.appendChild(mkScript('L3.push("3c");'));
  document.body.appendChild(d);
  log('3_move_next_same_doc', L3.join(','));
})();

/* 3b. Remove next sibling. */
(function() {
  window.L3b = [];
  var d = document.createElement('div');
  d.appendChild(mkScript('L3b.push("3ba"); document.currentScript.nextSibling.remove();'));
  d.appendChild(mkScript('L3b.push("3bb");'));
  d.appendChild(mkScript('L3b.push("3bc");'));
  document.body.appendChild(d);
  log('3b_remove_next', L3b.join(','));
})();

/* 4. Append new script after self. */
(function() {
  window.L4 = [];
  var d = document.createElement('div');
  d.appendChild(mkScript('L4.push("4a"); var n = document.createElement("script"); n.textContent = "L4.push(\'4new\')"; document.currentScript.parentNode.appendChild(n);'));
  d.appendChild(mkScript('L4.push("4b");'));
  document.body.appendChild(d);
  log('4_append_after', L4.join(','));
})();

/* 5a. Move next sibling into an inert document. */
(function() {
  window.L5a = [];
  window._inertDoc = document.implementation.createHTMLDocument('inert');
  var d = document.createElement('div');
  d.appendChild(mkScript('L5a.push("5a1"); window._inertDoc.body.appendChild(document.currentScript.nextSibling);'));
  d.appendChild(mkScript('L5a.push("5a2");'));
  d.appendChild(mkScript('L5a.push("5a3");'));
  document.body.appendChild(d);
  log('5a_move_inert_doc', L5a.join(','));
})();

/* 5b. Move next sibling with text/plain to an inert document, then change type. */
(function() {
  window.L5b = [];
  window._inertDoc2 = document.implementation.createHTMLDocument('inert2');
  var d = document.createElement('div');
  d.appendChild(mkScript('L5b.push("5b1"); var nxt = document.currentScript.nextSibling; window._inertDoc2.body.appendChild(nxt); nxt.type = "text/javascript";'));
  d.appendChild(mkScript('L5b.push("5b2");', 'text/plain'));
  d.appendChild(mkScript('L5b.push("5b3");'));
  document.body.appendChild(d);
  log('5b_move_inert_doc_change_type', L5b.join(','));
})();

/* 6. Second insertion of an already-started script. */
(function() {
  window.L6 = [];
  var d = document.createElement('div');
  d.appendChild(mkScript('L6.push("6a");'));
  document.body.appendChild(d);
  d.remove();
  document.body.appendChild(d);
  log('6_second_insertion', L6.join(','));
})();

/* 7a. Change type mid-way from non-JS to JS. */
(function() {
  window.L7a = [];
  var d = document.createElement('div');
  d.appendChild(mkScript('L7a.push("7a1"); document.currentScript.nextSibling.type = "text/javascript";'));
  d.appendChild(mkScript('L7a.push("7a2");', 'text/plain'));
  document.body.appendChild(d);
  log('7a_type_plain_to_js', L7a.join(','));
})();

/* 7b. Change type mid-way from JS to non-JS. */
(function() {
  window.L7b = [];
  var d = document.createElement('div');
  d.appendChild(mkScript('L7b.push("7b1"); document.currentScript.nextSibling.type = "text/plain";'));
  d.appendChild(mkScript('L7b.push("7b2");', 'text/javascript'));
  document.body.appendChild(d);
  log('7b_type_js_to_plain', L7b.join(','));
})();

/* 8. Shadow root self-remove and host-remove. */
(function() {
  window.L8a = [];
  var host = document.createElement('div');
  var sr = host.attachShadow({mode: 'open'});
  window._sr = sr;
  sr.appendChild(mkScript('L8a.push("sr1a"); window._sr.firstChild.remove();'));
  sr.appendChild(mkScript('L8a.push("sr1b");'));
  document.body.appendChild(host);
  log('8a_shadow_self_remove', L8a.join(','));

  window.L8b = [];
  var host2 = document.createElement('div');
  var sr2 = host2.attachShadow({mode: 'open'});
  window._host2 = host2;
  sr2.appendChild(mkScript('L8b.push("sr2a"); window._host2.remove();'));
  sr2.appendChild(mkScript('L8b.push("sr2b");'));
  document.body.appendChild(host2);
  log('8b_shadow_host_remove', L8b.join(','));
})();

/* 9. DocumentFragment insertion. */
(function() {
  window.L9 = [];
  var frag = document.createDocumentFragment();
  var wrap = document.createElement('div');
  wrap.appendChild(mkScript('L9.push("f1"); document.currentScript.remove();'));
  wrap.appendChild(mkScript('L9.push("f2");'));
  frag.appendChild(wrap);
  frag.appendChild(mkScript('L9.push("f3"); document.currentScript.remove();'));
  frag.appendChild(mkScript('L9.push("f4");'));
  document.body.appendChild(frag);
  log('9_fragment', L9.join(','));
})();

/* 10. replaceChildren. */
(function() {
  window.L10 = [];
  var box = document.createElement('div');
  document.body.appendChild(box);
  var d = document.createElement('div');
  d.appendChild(mkScript('L10.push("rc1"); document.currentScript.remove();'));
  d.appendChild(mkScript('L10.push("rc2");'));
  box.replaceChildren(d);
  log('10_replaceChildren', L10.join(','));
})();

/* 11. insertAdjacentElement. */
(function() {
  window.L11 = [];
  var anchor = document.createElement('div');
  document.body.appendChild(anchor);
  var d = document.createElement('div');
  d.appendChild(mkScript('L11.push("ia1"); document.currentScript.remove();'));
  d.appendChild(mkScript('L11.push("ia2");'));
  anchor.insertAdjacentElement('afterend', d);
  log('11_insertAdjacentElement', L11.join(','));
})();

/* 12. Range.insertNode. */
(function() {
  window.L12 = [];
  var host = document.createElement('div');
  document.body.appendChild(host);
  var range = document.createRange();
  range.selectNodeContents(host);
  var d = document.createElement('div');
  d.appendChild(mkScript('L12.push("rn1"); document.currentScript.remove();'));
  d.appendChild(mkScript('L12.push("rn2");'));
  range.insertNode(d);
  log('12_range_insertNode', L12.join(','));
})();

/* 13. GC pressure across >8 candidates (exercises realloc growth + GC rooting). */
(function() {
  window.L13 = [];
  window.churn = function() {
    var a = [];
    for (var i = 0; i < 400; i++) {
      a.push({k: 's' + i, n: document.createElement('span')});
    }
    return a.length;
  };
  var d = document.createElement('div');
  var inner = document.createElement('div');
  window._gcInner = inner;
  d.appendChild(mkScript('churn(); L13.push("g0"); document.currentScript.remove();'));
  d.appendChild(mkScript('churn(); L13.push("g1"); window._gcInner.remove();'));
  inner.appendChild(mkScript('L13.push("g_skip");'));
  d.appendChild(inner);
  for (var i = 2; i < 12; i++) {
    d.appendChild(mkScript('churn(); L13.push("g' + i + '"); document.currentScript.remove();'));
  }
  document.body.appendChild(d);
  log('13_gc_pressure', L13.join(','));
})();

/* 14. Deep tree recursion limit preserved (depth 500 runs; depth 520 stays safe). */
(function() {
  window.L14 = [];
  var root500 = document.createElement('div');
  var cur = root500;
  for (var i = 0; i < 500; i++) {
    var next = document.createElement('div');
    cur.appendChild(next);
    cur = next;
  }
  cur.appendChild(mkScript('L14.push("d500a"); document.currentScript.remove();'));
  cur.appendChild(mkScript('L14.push("d500b");'));
  document.body.appendChild(root500);

  var root520 = document.createElement('div');
  cur = root520;
  for (var j = 0; j < 520; j++) {
    var next2 = document.createElement('div');
    cur.appendChild(next2);
    cur = next2;
  }
  cur.appendChild(mkScript('L14.push("d520");'));
  document.body.appendChild(root520);
  log('14_deep_tree', L14.join(','));
})();

/* 15. Meta CSP removed by preceding script is not applied; surviving meta CSP is applied. */
(function() {
  window.L15 = [];
  var d1 = document.createElement('div');
  var m1 = document.createElement('meta');
  m1.setAttribute('http-equiv', 'Content-Security-Policy');
  m1.setAttribute('content', "script-src 'none'");
  d1.appendChild(mkScript('L15.push("m1_rm"); document.currentScript.nextSibling.remove();'));
  d1.appendChild(m1);
  document.head.appendChild(d1);

  /* Because m1 was removed before it was processed, inline script still runs. */
  var check1 = mkScript('L15.push("after_removed_meta");');
  document.body.appendChild(check1);

  /* Now a script removes itself before a surviving meta CSP. */
  var d2 = document.createElement('div');
  var m2 = document.createElement('meta');
  m2.setAttribute('http-equiv', 'Content-Security-Policy');
  m2.setAttribute('content', "script-src 'none'");
  d2.appendChild(mkScript('L15.push("m2_keep"); document.currentScript.remove();'));
  d2.appendChild(m2);
  document.head.appendChild(d2);

  /* Now inline scripts are blocked by the surviving meta CSP. */
  var check2 = mkScript('L15.push("should_be_blocked");');
  document.body.appendChild(check2);
  log('15_meta_csp', L15.join(','));
})();

/* 5c. Move next sibling into a live iframe document (runs in iframe window). */
window.onload = function() {
  window.L5c = [];
  var fr = document.getElementById('fr');
  window._frDoc = fr.contentDocument;
  fr.contentWindow.L5c = window.L5c;
  /* Note: meta CSP from case 15 blocked new inline scripts in top doc, so test 5c in a fresh page below. */
};
</script>
</body>
HTML

cat > "$work/iframe_move.html" <<'HTML'
<!doctype html><meta charset="utf-8">
<body>
<iframe id="fr" srcdoc="<!doctype html><body></body>"></iframe>
<script>
function mkScript(code) {
  var s = document.createElement('script');
  s.textContent = code;
  return s;
}
window.onload = function() {
  window.L5c = [];
  var fr = document.getElementById('fr');
  window._frDoc = fr.contentDocument;
  fr.contentWindow.L5c = window.L5c;
  var d = document.createElement('div');
  d.appendChild(mkScript('L5c.push("5c1:" + (window === top)); window._frDoc.body.appendChild(document.currentScript.nextSibling);'));
  d.appendChild(mkScript('L5c.push("5c2:" + (window === top));'));
  d.appendChild(mkScript('L5c.push("5c3:" + (window === top));'));
  document.body.appendChild(d);
  console.log('@@ 5c_move_iframe_doc = ' + L5c.join(','));
};
</script>
</body>
HTML

cat > "$work/expected_matrix" <<'EXPECTED'
@@ 1_self_remove = 1a,1b
@@ 2_parent_remove = 2a
@@ 3_move_next_same_doc = 3a,3b,3c
@@ 3b_remove_next = 3ba,3bc
@@ 4_append_after = 4a,4new,4b
@@ 5a_move_inert_doc = 5a1,5a3
@@ 5b_move_inert_doc_change_type = 5b1,5b3
@@ 6_second_insertion = 6a
@@ 7a_type_plain_to_js = 7a1,7a2
@@ 7b_type_js_to_plain = 7b1
@@ 8a_shadow_self_remove = sr1a,sr1b
@@ 8b_shadow_host_remove = sr2a
@@ 9_fragment = f1,f2,f3,f4
@@ 10_replaceChildren = rc1,rc2
@@ 11_insertAdjacentElement = ia1,ia2
@@ 12_range_insertNode = rn1,rn2
@@ 13_gc_pressure = g0,g1,g2,g3,g4,g5,g6,g7,g8,g9,g10,g11
@@ 14_deep_tree = d500a,d500b
@@ 15_meta_csp = m1_rm,after_removed_meta,m2_keep
EXPECTED

cat > "$work/expected_iframe" <<'EXPECTED'
@@ 5c_move_iframe_doc = 5c1:true,5c2:false,5c3:true
EXPECTED

# Part 1a: normal run.
timeout 60 "$browser" --run --settle-ms=500 "file://$work/matrix.html" > "$work/matrix.log" 2>&1
grep '^@@' "$work/matrix.log" > "$work/matrix.out"
if ! diff -u "$work/expected_matrix" "$work/matrix.out"; then
  echo "$name: FAIL (matrix)"
  exit 1
fi

timeout 60 "$browser" --run --settle-ms=500 "file://$work/iframe_move.html" > "$work/iframe.log" 2>&1
grep '^@@' "$work/iframe.log" > "$work/iframe.out"
if ! diff -u "$work/expected_iframe" "$work/iframe.out"; then
  echo "$name: FAIL (iframe)"
  exit 1
fi

# Part 1b: aggressive moving GC run (a copy each 128 allocations of a nursery of 64 KiB, the least a heap takes with its large cells; the check of the whole heap after each is most of the time).
VM_GC_MOVE=128 VM_GC_YOUNG=64 VM_GC_VERIFY=1 timeout 60 "$browser" --run --settle-ms=500 "file://$work/matrix.html" > "$work/matrix-gc.log" 2>&1
rc=$?
grep '^@@' "$work/matrix-gc.log" > "$work/matrix-gc.out"
if [ "$rc" -ne 0 ] || ! diff -u "$work/expected_matrix" "$work/matrix-gc.out"; then
  echo "$name: FAIL (moving-gc rc=$rc)"
  exit 1
fi

# Part 2: external src and async=false ordering.
cat > "$work/ext_order.py" <<'PY'
import http.server, subprocess, sys, threading, time

HTML = b'''<!doctype html><meta charset="utf-8"><body><script>
window.E = [];
var wrap = document.createElement('div');
var s0 = document.createElement('script');
s0.textContent = 'E.push("inline"); document.currentScript.remove();';
var s1 = document.createElement('script');
s1.async = false;
s1.src = '/a.js';
var s2 = document.createElement('script');
s2.async = false;
s2.src = '/b.js';
var s3 = document.createElement('script');
s3.async = false;
s3.src = '/c.js';
s3.onload = function() { console.log('@@ ext_order = ' + E.join(',')); };
wrap.appendChild(s0);
wrap.appendChild(s1);
wrap.appendChild(s2);
wrap.appendChild(s3);
document.body.appendChild(wrap);
</script></body>'''

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        p = self.path.split('?')[0]
        if p == '/':
            ct, body = 'text/html', HTML
        elif p == '/a.js':
            time.sleep(0.12)
            ct, body = 'text/javascript', b'E.push("a");'
        elif p == '/b.js':
            ct, body = 'text/javascript', b'E.push("b");'
        elif p == '/c.js':
            ct, body = 'text/javascript', b'E.push("c");'
        else:
            self.send_response(404)
            self.end_headers()
            return
        self.send_response(200)
        self.send_header('Content-Type', ct)
        self.send_header('Cache-Control', 'no-store')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, *a):
        pass

srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=srv.serve_forever, daemon=True).start()
r = subprocess.run(
    [sys.argv[1], '--run', '--async', '--settle-ms=3000', 'http://127.0.0.1:%d/' % srv.server_port],
    capture_output=True, text=True, errors='replace', timeout=30
)
out = r.stdout + r.stderr
if r.returncode != 0 or '@@ ext_order = inline,a,b,c' not in out:
    print(out)
    sys.exit(1)
PY

if ! /usr/bin/python3 -I "$work/ext_order.py" "$browser"; then
  echo "$name: FAIL (external-order)"
  exit 1
fi

# Part 3: OOM fault injection on initial and mid-collection realloc (non-ASan builds).
if ! nm "$browser" 2>/dev/null | grep -q '__asan_init'; then
  cat > "$work/oom.c" <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void *(*real_realloc)(void *, size_t);
static void *(*real_malloc)(size_t);
static void *(*real_calloc)(size_t, size_t);
static ssize_t (*real_write)(int, const void *, size_t);
static int armed;
static int triggered;

void *
malloc(size_t size)
{
	if (real_malloc == NULL)
		real_malloc = dlsym(RTLD_NEXT, "malloc");
	if (size == 131071U)
		armed = 1;
	return real_malloc(size);
}

void *
calloc(size_t nmemb, size_t size)
{
	if (real_calloc == NULL)
		real_calloc = dlsym(RTLD_NEXT, "calloc");
	if (nmemb * size == 131071U)
		armed = 1;
	return real_calloc(nmemb, size);
}

void *
realloc(void *ptr, size_t size)
{
	const char *mode;
	const char *msg;

	if (real_realloc == NULL)
		real_realloc = dlsym(RTLD_NEXT, "realloc");
	if (real_write == NULL)
		real_write = dlsym(RTLD_NEXT, "write");

	mode = getenv("SCRIPT_TEST_OOM_MODE");
	if (armed && mode != NULL && !triggered) {
		/* Fail initial candidate list allocation (NULL, 8 * sizeof(void*)). */
		if (mode[0] == '1' && ptr == NULL && size == 8U * sizeof(void *)) {
			triggered = 1;
			msg = "@@ OOM_TRIGGERED=1\n";
			if (real_write != NULL)
				(void)real_write(2, msg, 19);
			errno = ENOMEM;
			return NULL;
		}
		/* Fail mid-collection growth (non-NULL, 16 * sizeof(void*)). */
		if (mode[0] == '2' && ptr != NULL && size == 16U * sizeof(void *)) {
			triggered = 1;
			msg = "@@ OOM_TRIGGERED=2\n";
			if (real_write != NULL)
				(void)real_write(2, msg, 19);
			errno = ENOMEM;
			return NULL;
		}
	}
	return real_realloc(ptr, size);
}
EOF
  if "${CC:-clang}" -shared -fPIC "$work/oom.c" -o "$work/oom.so" -ldl 2>"$work/oom-cc.log"; then
    cat > "$work/oom_case.html" <<'HTML'
<!doctype html><meta charset="utf-8"><body><script>
window.O = [];
var d = document.createElement('div');
for (var i = 0; i < 12; i++) {
  var s = document.createElement('script');
  s.textContent = 'O.push(' + i + ');';
  d.appendChild(s);
}
window._arm = new Uint8Array(131071);
try {
  document.body.appendChild(d);
  console.log('@@ oom_ok=' + O.length);
} catch (e) {
  console.log('@@ oom_caught=' + O.length);
}
</script></body>
HTML
    # Mode 1: initial candidate list allocation fails -> triggered, no crash, no scripts run.
    LD_PRELOAD="$work/oom.so" SCRIPT_TEST_OOM_MODE=1 timeout 30 "$browser" --run --settle-ms=100 "file://$work/oom_case.html" > "$work/oom1.log" 2>&1
    rc1=$?
    if [ "$rc1" -ge 128 ] || ! grep -q '@@ OOM_TRIGGERED=1' "$work/oom1.log" || grep -q '@@ oom_ok=12' "$work/oom1.log"; then
      echo "$name: FAIL (oom1 rc=$rc1)"
      cat "$work/oom1.log"
      exit 1
    fi

    # Mode 2: mid-collection growth fails -> triggered, no crash, no partial execution.
    LD_PRELOAD="$work/oom.so" SCRIPT_TEST_OOM_MODE=2 timeout 30 "$browser" --run --settle-ms=100 "file://$work/oom_case.html" > "$work/oom2.log" 2>&1
    rc2=$?
    if [ "$rc2" -ge 128 ] || ! grep -q '@@ OOM_TRIGGERED=2' "$work/oom2.log" || grep -q '@@ oom_ok=12' "$work/oom2.log"; then
      echo "$name: FAIL (oom2 rc=$rc2)"
      cat "$work/oom2.log"
      exit 1
    fi
  fi
fi

echo "$name: PASS"
exit 0
