#!/bin/sh
# Checks that deeply nested CSS selectors, registered property values, rule
# models, and nested style rules do not crash, abort scripts, or drop rules
# within their supported limits, under both --run --async and --run --threads
# with an 8 MB stack limit.
# Last line: browser-css-depth-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-depth-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-depth}
python=${PYTHON:-/usr/bin/python3}
name=browser-css-depth-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, resource, subprocess, sys, time

work, browser = sys.argv[1], sys.argv[2]

HEADER = '<!DOCTYPE html><meta charset="utf-8"><title>css depth</title>'

def write_page(filename, body, script):
    path = os.path.join(work, filename)
    with open(path, 'w') as out:
        out.write(
            HEADER + '<body>' + body + '<script>\n'
            'var failed = 0;\n'
            'function check(label, ok, detail) {\n'
            '  if (ok) console.log("PASS " + label);\n'
            '  else { console.log("FAIL " + label + ": " + detail); failed = 1; }\n'
            '}\n'
            + script +
            '\nconsole.log("DONE " + (failed === 0 ? "PASS" : "FAIL"));\n'
            '</script></body>\n'
        )
    return path

cases = []

def add_case(case_name, body, script, max_seconds=None):
    path = write_page(case_name + '.html', body, script)
    cases.append((case_name, path, max_seconds))

# 1. Deeply nested :not() in a stylesheet: later rule still applies.
add_case('sel-not', '<div id="e" class="a"></div>', """
var s = document.createElement('style');
s.textContent = '.a' + ':not('.repeat(30000) + 'b' + ')'.repeat(30000) + '{color:blue} #e{color:red}';
document.head.appendChild(s);
var c = getComputedStyle(document.getElementById('e')).color;
check('sel-not', c === 'rgb(255, 0, 0)', c);
""")

# 2. Deeply nested :is(), :where(), :nth-child(1 of ...), ::slotted(), :host() in sheets.
for label, prefix in [
    ('sel-is', '.a' + ':is('),
    ('sel-where', '.a' + ':where('),
    ('sel-nth-of', '.a' + ':nth-child(1 of '),
    ('sel-slotted', '::slotted('),
    ('sel-host', ':host('),
]:
    if label in ('sel-is', 'sel-where', 'sel-nth-of'):
        rep = prefix[2:]
        head = '.a'
    else:
        rep = prefix
        head = ''
    add_case(label, '<div id="e" class="a"></div>', f"""
var s = document.createElement('style');
s.textContent = {head!r} + {rep!r}.repeat(30000) + 'b' + ')'.repeat(30000) + '{{color:blue}} #e{{color:red}}';
document.head.appendChild(s);
var c = getComputedStyle(document.getElementById('e')).color;
check({label!r}, c === 'rgb(255, 0, 0)', c);
""")

# 3. Deeply nested &:not(...) inside a nested style rule.
add_case('sel-nest-amp', '<div id="e" class="a"></div>', """
var s = document.createElement('style');
s.textContent = '.a{' + '&:not('.repeat(20000) + 'b' + ')'.repeat(20000) + '{color:blue}} #e{color:red}';
document.head.appendChild(s);
var c = getComputedStyle(document.getElementById('e')).color;
check('sel-nest-amp', c === 'rgb(255, 0, 0)', c);
""")

# 4. querySelector, matches, closest with deeply nested :not() throw catchable SyntaxError.
add_case('api-query', '<div id="e" class="a"></div>', """
var sel = ':not('.repeat(30000) + 'b' + ')'.repeat(30000);
var got = 'none';
try { document.querySelector(sel); } catch (err) { got = err.name; }
check('api-query', got === 'SyntaxError', got);
""")

add_case('api-matches', '<div id="e" class="a"></div>', """
var sel = ':not('.repeat(30000) + 'b' + ')'.repeat(30000);
var got = 'none';
try { document.getElementById('e').matches(sel); } catch (err) { got = err.name; }
check('api-matches', got === 'SyntaxError', got);
""")

add_case('api-closest', '<div id="e" class="a"></div>', """
var sel = ':not('.repeat(30000) + 'b' + ')'.repeat(30000);
var got = 'none';
try { document.getElementById('e').closest(sel); } catch (err) { got = err.name; }
check('api-closest', got === 'SyntaxError', got);
""")

# 5. CSS.supports('selector(...)') returns false; @scope (:not(...)) drops the rule.
add_case('supports-selector', '<div id="e"></div>', """
var sel = ':not('.repeat(30000) + 'b' + ')'.repeat(30000);
var ok = CSS.supports('selector(' + sel + ')');
check('supports-selector', ok === false, String(ok));
""")

add_case('at-scope-deep', '<div id="t"></div><div id="e"></div>', """
var s = document.createElement('style');
s.textContent = '#t{color:green} @scope (' + ':not('.repeat(30000) + 'b' + ')'.repeat(30000) + '){#t{color:blue}} #e{color:red}';
document.head.appendChild(s);
var ct = getComputedStyle(document.getElementById('t')).color;
var ce = getComputedStyle(document.getElementById('e')).color;
check('at-scope-dropped', ct === 'rgb(0, 128, 0)', ct);
check('at-scope-after', ce === 'rgb(255, 0, 0)', ce);
""")

# 6. CSS.registerProperty initialValue with deeply nested calc() throws SyntaxError.
add_case('prop-register', '<div id="e"></div>', """
var val = 'calc('.repeat(30000) + '1px' + ')'.repeat(30000);
var got = 'none';
try {
  CSS.registerProperty({ name: '--q', syntax: '<length>', inherits: false, initialValue: val });
} catch (err) {
  got = err.name;
}
check('prop-register', got === 'SyntaxError', got);
""")

# 7. @property initial-value and element declaration with deeply nested calc().
add_case('prop-at-initial', '<div id="e"></div>', """
var val = 'calc('.repeat(30000) + '1px' + ')'.repeat(30000);
var s = document.createElement('style');
s.textContent = '@property --bad { syntax: "<length>"; inherits: false; initial-value: ' + val + '; } #e{color:red}';
document.head.appendChild(s);
var v = getComputedStyle(document.getElementById('e')).getPropertyValue('--bad').trim();
var c = getComputedStyle(document.getElementById('e')).color;
check('prop-at-initial-unreg', v === '', JSON.stringify(v));
check('prop-at-initial-after', c === 'rgb(255, 0, 0)', c);
""")

add_case('prop-use-deep', '<div id="e"></div>', """
var val = 'calc('.repeat(30000) + '2px' + ')'.repeat(30000);
var listVal = '1px '.repeat(400) + '1px';
var s = document.createElement('style');
s.textContent =
  '@property --q { syntax: "<length>"; inherits: false; initial-value: 1px; } ' +
  '@property --u { syntax: "*"; inherits: false; initial-value: 1px; } ' +
  '@property --ls { syntax: "<length>+"; inherits: false; initial-value: 2px; } ' +
  '@property --lb { syntax: "<length>+"; inherits: false; initial-value: 3px; } ' +
  '#e { --q: ' + val + '; --u: ' + val + '; --ls: ' + listVal + '; --lb: 4px ' + val + '; }';
document.head.appendChild(s);
var cs = getComputedStyle(document.getElementById('e'));
var v = cs.getPropertyValue('--q').trim();
var u = cs.getPropertyValue('--u').trim();
var ls = cs.getPropertyValue('--ls').trim();
var lb = cs.getPropertyValue('--lb').trim();
check('prop-use-fallback', v === '1px', JSON.stringify(v));
check('prop-universal-kept', u.indexOf('calc(') === 0, JSON.stringify(u.slice(0, 32)));
check('prop-list-long', ls.split(' ').length === 401, String(ls.split(' ').length));
check('prop-list-deep-fallback', lb === '3px', JSON.stringify(lb));
""")

# 7b. Nested style rules accumulating & past selector depth 128 fail safely.
add_case('sel-nest-depth-cap', '<div id="e" class="a"></div>', """
var open = '.a' + ':not('.repeat(100) + 'b' + ')'.repeat(100) + '{';
var close = '}';
for (var i = 0; i < 40; i++) {
  open += '.k' + i + '{';
  close += '}';
}
var s = document.createElement('style');
s.textContent = open + 'color:blue' + close + ' #e{color:red}';
document.head.appendChild(s);
var c = getComputedStyle(document.getElementById('e')).color;
check('sel-nest-depth-cap', c === 'rgb(255, 0, 0)', c);
""")

# 8. Inside the limits: :not() x 100 and calc() x 100 still apply as before.
add_case('within-limit', '<div id="e" class="x"></div><div id="w"></div>', """
var sel = ':not('.repeat(100) + '.x' + ')'.repeat(100);
var calc100a = 'calc('.repeat(100) + '12px' + ')'.repeat(100);
var calc100b = 'calc('.repeat(100) + '15px' + ')'.repeat(100);
var s = document.createElement('style');
s.textContent =
  sel + '{color:red} ' +
  '@property --ok { syntax: "<length>"; inherits: false; initial-value: 1px; } ' +
  '#w { width: ' + calc100a + '; --ok: ' + calc100b + '; }';
document.head.appendChild(s);
var e = document.getElementById('e');
var w = document.getElementById('w');
check('not-100-style', getComputedStyle(e).color === 'rgb(255, 0, 0)', getComputedStyle(e).color);
check('not-100-query', document.querySelector(sel) === e, String(document.querySelector(sel)));
check('calc-100-width', getComputedStyle(w).width === '12px', getComputedStyle(w).width);
check('calc-100-regprop', getComputedStyle(w).getPropertyValue('--ok').trim() === '15px',
      JSON.stringify(getComputedStyle(w).getPropertyValue('--ok')));
""")

# 9. cssRules.length with 129 and 5000 nested parens and 129 nested braces does not abort script.
add_case('cssrules-paren-129', '<div id="e"></div>', """
var s = document.createElement('style');
s.textContent = '@media ' + '('.repeat(129) + 'all' + ')'.repeat(129) + '{} #e{color:red}';
document.head.appendChild(s);
var len = s.sheet.cssRules.length;
var after = 1;
check('cssrules-paren-129-len', len === 2 && after === 1, String(len));
check('cssrules-paren-129-color', getComputedStyle(document.getElementById('e')).color === 'rgb(255, 0, 0)',
      getComputedStyle(document.getElementById('e')).color);
""")

add_case('cssrules-paren-5000', '<div id="e"></div>', """
var s = document.createElement('style');
s.textContent = '@media ' + '('.repeat(5000) + 'all' + ')'.repeat(5000) + '{} #e{color:red}';
document.head.appendChild(s);
var len = s.sheet.cssRules.length;
var after = 1;
check('cssrules-paren-5000-len', len === 2 && after === 1, String(len));
check('cssrules-paren-5000-color', getComputedStyle(document.getElementById('e')).color === 'rgb(255, 0, 0)',
      getComputedStyle(document.getElementById('e')).color);
""")

add_case('cssrules-curly-129', '<div id="e"></div>', """
var s = document.createElement('style');
s.textContent = '.a' + '{'.repeat(129) + 'color:blue' + '}'.repeat(129) + ' #e{color:red}';
document.head.appendChild(s);
var len = s.sheet.cssRules.length;
var after = 1;
check('cssrules-curly-129-len', len === 2 && after === 1, String(len));
check('cssrules-curly-129-color', getComputedStyle(document.getElementById('e')).color === 'rgb(255, 0, 0)',
      getComputedStyle(document.getElementById('e')).color);
""")

# 10. Nested style rules 9, 32, and 64 levels deep apply color:red to the innermost rule.
add_case('nesting-depths', '<div id="host"></div>', """
var host = document.getElementById('host');
var css = '';
var targets = [];
[9, 32, 64].forEach(function (depth) {
  var cur = host;
  var open = '';
  var close = '';
  for (var i = 0; i <= depth; i++) {
    var d = document.createElement('div');
    var cls = 'n' + depth + '_' + i;
    d.className = cls;
    cur.appendChild(d);
    cur = d;
    open += '.' + cls + '{';
    close += '}';
  }
  css += open + 'color:red' + close + ' ';
  targets.push({ depth: depth, el: cur });
});
var s = document.createElement('style');
s.textContent = css;
document.head.appendChild(s);
targets.forEach(function (t) {
  var c = getComputedStyle(t.el).color;
  check('nesting-' + t.depth, c === 'rgb(255, 0, 0)', c);
});
""")

# 11. 60-level nesting with 10 :is() alternatives per level finishes within 5 seconds.
add_case('nesting-fanout-60', '<div id="host"></div>', """
var host = document.getElementById('host');
var cur = host;
var open = '';
var close = '';
for (var level = 0; level < 60; level++) {
  var d = document.createElement('div');
  d.className = 'f' + level + '_9';
  cur.appendChild(d);
  cur = d;
  var sels = [];
  for (var k = 0; k < 10; k++) sels.push('.f' + level + '_' + k);
  open += ':is(' + sels.join(',') + '){';
  close += '}';
}
var t0 = Date.now();
var s = document.createElement('style');
s.textContent = open + 'color:red' + close;
document.head.appendChild(s);
var c = getComputedStyle(cur).color;
var dt = Date.now() - t0;
check('nesting-fanout-color', c === 'rgb(255, 0, 0)', c);
check('nesting-fanout-time', dt < 5000, dt + 'ms');
""", max_seconds=5.0)

def limit_stack():
    soft, hard = resource.getrlimit(resource.RLIMIT_STACK)
    want = 8192 * 1024
    if hard == resource.RLIM_INFINITY or want <= hard:
        resource.setrlimit(resource.RLIMIT_STACK, (want, hard))

failed = 0
passed = 0
total = 0

for mode_name, mode_args in [('async', ['--run', '--async', '--settle-ms=300']),
                             ('threads', ['--run', '--threads', '--settle-ms=300'])]:
    for case_name, path, max_seconds in cases:
        total += 1
        out_path = os.path.join(work, f'{case_name}.{mode_name}.out')
        t0 = time.monotonic()
        try:
            proc = subprocess.run(
                [browser] + mode_args + [path],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                timeout=30,
                preexec_fn=limit_stack,
            )
            elapsed = time.monotonic() - t0
            output = proc.stdout.decode('utf-8', errors='replace')
            rc = proc.returncode
        except subprocess.TimeoutExpired as exc:
            elapsed = time.monotonic() - t0
            output = (exc.stdout or b'').decode('utf-8', errors='replace') + '\nTIMEOUT\n'
            rc = -999
        with open(out_path, 'w') as out:
            out.write(output)
        done_pass = any(line.strip() == 'DONE PASS' for line in output.splitlines())
        time_ok = (max_seconds is None) or (elapsed <= max_seconds)
        if rc == 0 and done_pass and time_ok:
            print(f'PASS {case_name} [{mode_name}] ({elapsed:.2f}s)')
            passed += 1
        else:
            reasons = []
            if rc != 0:
                reasons.append(f'rc={rc}')
            if not done_pass:
                reasons.append('missing DONE PASS')
            if not time_ok:
                reasons.append(f'elapsed={elapsed:.2f}s>{max_seconds:.1f}s')
            print(f'FAIL {case_name} [{mode_name}] ({elapsed:.2f}s): ' + ', '.join(reasons))
            for line in output.splitlines():
                if line.startswith(('FAIL ', 'InternalError', 'TIMEOUT')):
                    print('  ' + line)
            failed += 1

print(f'SUMMARY passed={passed} failed={failed} total={total}')
if failed == 0:
    print('browser-css-depth-host-test: PASS')
    sys.exit(0)
print('browser-css-depth-host-test: FAIL')
sys.exit(1)
PY
