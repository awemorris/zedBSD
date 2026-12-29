#!/bin/sh
# Checks Trusted Types' values and policies on the Linux host: window.trustedTypes,
# the policy factory and the policies, the values, eval, Function and a
# timer's string of a TrustedScript, a frame's factory, a page that replaces
# the built-ins, and the Content-Security-Policy directive trusted-types.  A
# local server on 127.0.0.1 gives the pages with their policy headers.  Each
# page prints "TT <name> = <value>" lines and "TT DONE"; the lines are compared
# with the ones written here.
# Last line: browser-trusted-types-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-trusted-types-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-trusted-types-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
	work=$(cd "$work" && pwd) || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-trusted-types.XXXXXX") || exit 1
fi
server=
finish() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap finish EXIT
failures=0

# The helpers every page starts with.
cat > "$work/head.js" <<'JS'
function show(v) {
	return v && typeof v == 'object' ? Object.prototype.toString.call(v) + String(v) : String(v) + ' (' + typeof v + ')';
}
function P(n, v) { console.log('TT ' + n + ' = ' + show(v)); }
function T(n, f) {
	try { P(n, f()); } catch (e) { P(n, 'THROW ' + e.name + ': ' + e.message); }
}
var V = [];
addEventListener('securitypolicyviolation', function (e) {
	V.push([e.violatedDirective, e.blockedURI, e.sample, e.disposition].join('|'));
});
function done() {
	setTimeout(function () {
		console.log('TT violations = ' + V.length);
		V.forEach(function (line) { console.log('TT violation ' + line); });
		console.log('TT DONE');
	}, 200);
}
JS

cat > "$work/api.html" <<'HTML'
<!DOCTYPE html><div id=d></div><script src=head.js></script><script>
const t = trustedTypes, a = t.createPolicy('a', {createHTML: x => x, createScript: x => x, createScriptURL: x => x});
T('dup', () => t.createPolicy('a', {}).name);
T('badname', () => t.createPolicy('a b', {}).name);
T('empty', () => t.createPolicy('', {}).name);
T('noopts', () => t.createPolicy('c').name);
T('noargs', () => t.createPolicy());
T('nonfn', () => t.createPolicy('c', {createHTML: 3}));
T('eval', () => eval(a.createScript('1+1')));
T('eval local', () => { let q = 5; return eval(a.createScript('q')); });
T('indirect', () => (0, eval)(a.createScript('2+2')));
T('Function', () => new Function(a.createScript('return 7'))());
T('Function2', () => new Function(a.createScript('x'), a.createScript('return x'))(8));
T('html', () => { d.innerHTML = a.createHTML('<i>'); return d.innerHTML; });
T('null html', () => { d.innerHTML = null; return d.innerHTML; });
T('undef', () => String(t.createPolicy('u', {createHTML: () => undefined}).createHTML('x')));
T('nullres', () => String(t.createPolicy('n', {createHTML: () => null}).createHTML('x')));
T('num', () => String(t.createPolicy('m', {createHTML: () => 5}).createHTML('x')));
T('this', () => String(t.createPolicy('th', {createHTML() { return String(this); }}).createHTML('x')));
T('throws', () => t.createPolicy('tw', {createHTML() { throw new RangeError('r'); }}).createHTML('x'));
T('noarg', () => a.createHTML());
T('def1', () => t.createPolicy('default', {createHTML: x => 'D'}).name);
T('def2', () => t.createPolicy('default', {}).name);
T('def innerHTML unenforced', () => { d.innerHTML = 'z'; return d.innerHTML; });
P('emptyHTML same', t.emptyHTML === t.emptyHTML);
P('fromLiteral', typeof TrustedHTML.fromLiteral);
const map = t.getTypeMapping();
const on = Object.keys(map['*'].attributes);
P('mapelements', Object.keys(map).join());
P('handlers', [on.length, on[0], on[on.length - 1], on.join() === on.slice().sort().join(),
	on.every(n => map['*'].attributes[n] === 'TrustedScript')].join());
delete map['*'].attributes;
P('maprest', JSON.stringify(map));
P('attrcase', [t.getAttributeType('SCRIPT', 'SRC'), t.getAttributeType('embed', 'src'), t.getAttributeType('object', 'data'),
	t.getAttributeType('div', 'onfoo'), t.getPropertyType('SCRIPT', 'innerHTML'), t.getPropertyType('iframe', 'srcdoc'),
	t.getAttributeType('script', 'src', 'x')]);
P('gat', [t.getAttributeType('script', 'src'), t.getAttributeType('div', 'onclick'), t.getAttributeType('iframe', 'srcdoc'),
	t.getAttributeType('a', 'href'), t.getAttributeType('script', 'href', 'http://www.w3.org/2000/svg'),
	t.getPropertyType('div', 'innerHTML'), t.getPropertyType('script', 'text'), t.getPropertyType('script', 'src'),
	t.getPropertyType('a', 'href')]);
T('replace', () => { window.trustedTypes = 1; return String(window.trustedTypes); });
T('strcoerce', () => 'a' + a.createHTML('b'));
T('settimeout', () => typeof setTimeout(a.createScript('1'), 1e6));
T('attrs', () => { let s = document.createElement('script'); s.src = a.createScriptURL('/x'); return s.getAttribute('src'); });
P('names', [TrustedTypePolicyFactory, TrustedTypePolicy, TrustedHTML, TrustedScript, TrustedScriptURL].map(
	c => c.name + c.length + ':' + Object.getOwnPropertyNames(c.prototype)).join(' '));
P('statics', Object.getOwnPropertyNames(TrustedHTML));
P('desc', JSON.stringify(Object.keys(Object.getOwnPropertyDescriptor(window, 'trustedTypes'))));
done();
</script>
HTML

# The expected lines of api.html, as a browser with no policy header gives them.
cat > "$work/api.want" <<'WANT'
TT dup = a (string)
TT badname = a b (string)
TT empty =  (string)
TT noopts = c (string)
TT noargs = THROW TypeError: Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': 1 argument required, but only 0 present. (string)
TT nonfn = THROW TypeError: Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': Failed to read the 'createHTML' property from 'TrustedTypePolicyOptions': The given value is not a function. (string)
TT eval = 2 (number)
TT eval local = 5 (number)
TT indirect = 4 (number)
TT Function = 7 (number)
TT Function2 = 8 (number)
TT html = <i></i> (string)
TT null html =  (string)
TT undef =  (string)
TT nullres =  (string)
TT num = 5 (string)
TT this = [object Window] (string)
TT throws = THROW RangeError: r (string)
TT noarg = THROW TypeError: Failed to execute 'createHTML' on 'TrustedTypePolicy': 1 argument required, but only 0 present. (string)
TT def1 = default (string)
TT def2 = THROW TypeError: Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': Policy with name "default" already exists. (string)
TT def innerHTML unenforced = z (string)
TT emptyHTML same = true (boolean)
TT fromLiteral = undefined (string)
TT mapelements = embed,iframe,object,script,* (string)
TT handlers = 363,onabort,onzoomlevelchange,true,true (string)
TT maprest = {"embed":{"attributes":{"src":"TrustedScriptURL"},"properties":{"src":"TrustedScriptURL"}},"iframe":{"attributes":{"srcdoc":"TrustedHTML"},"properties":{"srcdoc":"TrustedHTML"}},"object":{"attributes":{"codebase":"TrustedScriptURL","data":"TrustedScriptURL"},"properties":{"codeBase":"TrustedScriptURL","data":"TrustedScriptURL"}},"script":{"attributes":{"src":"TrustedScriptURL","href":"TrustedScriptURL"},"properties":{"innerText":"TrustedScript","src":"TrustedScriptURL","text":"TrustedScript","textContent":"TrustedScript","href":"TrustedScriptURL"}},"*":{"properties":{"innerHTML":"TrustedHTML","outerHTML":"TrustedHTML"}}} (string)
TT attrcase = [object Array]TrustedScriptURL,TrustedScriptURL,TrustedScriptURL,,TrustedHTML,TrustedHTML,
TT gat = [object Array]TrustedScriptURL,TrustedScript,TrustedHTML,,TrustedScriptURL,TrustedHTML,TrustedScript,TrustedScriptURL,
TT replace = [object TrustedTypePolicyFactory] (string)
TT strcoerce = ab (string)
TT settimeout = number (string)
TT attrs = /x (string)
TT names = TrustedTypePolicyFactory0:emptyHTML,emptyScript,defaultPolicy,createPolicy,getAttributeType,getPropertyType,getTypeMapping,isHTML,isScript,isScriptURL,constructor TrustedTypePolicy0:name,createHTML,createScript,createScriptURL,constructor TrustedHTML0:toJSON,toString,constructor TrustedScript0:toJSON,toString,constructor TrustedScriptURL0:toJSON,toString,constructor (string)
TT statics = [object Array]length,name,prototype
TT desc = ["get","set","enumerable","configurable"] (string)
TT violations = 0
TT DONE
WANT

# Under "trusted-types a b default": the names it lists, and no second of a name.
cat > "$work/listed.html" <<'HTML'
<!DOCTYPE html><div id=d></div><script src=head.js></script><script>
const t = trustedTypes;
T('policy bad name', () => t.createPolicy('zz', {}));
const a = t.createPolicy('a', {createHTML: (x, ...r) => x + '!' + r, createScript: x => x, createScriptURL: x => x});
T('dup', () => t.createPolicy('a', {}));
P('a', a.name);
const h = a.createHTML('<b>', 1, 2);
P('h', h);
P('hJSON', JSON.stringify(h));
P('isHTML', [t.isHTML(h), t.isHTML('x'), t.isScript(h), t.isHTML({__proto__: TrustedHTML.prototype})]);
T('setHTML', () => { d.innerHTML = h; return d.innerHTML; });
const b = t.createPolicy('b', {});
T('b none', () => b.createHTML('x'));
T('ctor', () => { try { new TrustedHTML('x'); } catch (e) { return e.name; } });
T('tostring bad', () => TrustedHTML.prototype.toString.call({}));
P('empty', [t.emptyHTML, t.emptyScript].map(show));
P('default0', t.defaultPolicy);
T('eval ts', () => eval(a.createScript('1+1')));
const s = document.createElement('script');
T('src ts', () => { s.src = a.createScriptURL('/b.js'); return s.getAttribute('src'); });
const df = t.createPolicy('default', {createHTML: x => x, createScript: x => x});
P('default1', t.defaultPolicy === df);
T('eval html', () => eval(h) === h);
done();
</script>
HTML
cat > "$work/listed.want" <<'WANT'
TT policy bad name = THROW TypeError: Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': Policy "zz" disallowed. (string)
TT dup = THROW TypeError: Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': Policy with name "a" already exists. (string)
TT a = a (string)
TT h = [object TrustedHTML]<b>!1,2
TT hJSON = "<b>!1,2" (string)
TT isHTML = [object Array]true,false,false,false
TT setHTML = <b>!1,2</b> (string)
TT b none = THROW TypeError: Failed to execute 'createHTML' on 'TrustedTypePolicy': Policy b's TrustedTypePolicyOptions did not specify a 'createHTML' member. (string)
TT ctor = TypeError (string)
TT tostring bad = THROW TypeError: Illegal invocation (string)
TT empty = [object Array][object TrustedHTML],[object TrustedScript]
TT default0 = null (object)
TT eval ts = 2 (number)
TT src ts = /b.js (string)
TT default1 = true (boolean)
TT eval html = true (boolean)
TT violations = 2
TT violation trusted-types|trusted-types-policy|zz|enforce
TT violation trusted-types|trusted-types-policy|a|enforce
WANT
echo 'TT DONE' >> "$work/listed.want"

# A page that replaces the built-ins before it first asks for trustedTypes, and a second realm.
cat > "$work/hostile.html" <<'HTML'
<!DOCTYPE html><div id=d></div><iframe id=f></iframe><script src=head.js></script><script>
const code_text = 'window.ran = (window.ran || 0) + 1; 4';
String.prototype.toString = () => 'replaced';
WeakMap.prototype.get = () => undefined;
WeakMap.prototype.set = () => {};
window.WeakMap = function () { throw new Error('replaced'); };
Object.defineProperty(Object.prototype, 'createHTML', {set() {}, configurable: true});
const t = trustedTypes;
const w = f.contentWindow;
const a = t.createPolicy('a', {createHTML: x => x, createScript: x => x});
const fa = w.trustedTypes.createPolicy('a', {createHTML: x => x, createScript: x => x});
P('frame factory', w.trustedTypes === t);
P('frame value', [t.isHTML(fa.createHTML('x')), w.trustedTypes.isHTML(a.createHTML('x')),
	fa.createHTML('x') instanceof w.TrustedHTML, fa.createHTML('x') instanceof TrustedHTML]);
P('frame eval', eval(fa.createScript('3*3')));
P('frame name', w.Object.getOwnPropertyDescriptor(w.TrustedTypePolicy.prototype, 'name').get.call(a));
const code = a.createScript(code_text);
TrustedScript.prototype.toString = () => '"replaced"';
P('hostile eval', eval(code));
P('hostile indirect', (0, eval)(code));
P('hostile Function', Function(a.createScript('return 11'))());
P('hostile policy', t.createPolicy('h', {createHTML: x => x + '.'}).createHTML('y').constructor === TrustedHTML);
P('hostile text', TrustedHTML.prototype.toString.call(a.createHTML('kept')));
P('object eval', typeof eval({}));
setTimeout(code, 0);
let made = 0;
let message = '';
try {
	for (; made < 2000; made++) t.createPolicy('m' + made);
} catch (e) { message = e.name + ': ' + e.message; }
P('limit', made + ' ' + message);
setTimeout(() => { P('timer ran', window.ran); done(); }, 50);
</script>
HTML
cat > "$work/hostile.want" <<'WANT'
TT frame factory = false (boolean)
TT frame value = [object Array]true,true,true,false
TT frame eval = 9 (number)
TT frame name = a (string)
TT hostile eval = 4 (number)
TT hostile indirect = 4 (number)
TT hostile Function = 11 (number)
TT hostile policy = true (boolean)
TT hostile text = kept (string)
TT object eval = object (string)
TT limit = 1022 TypeError: Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': Too many policies. (string)
TT timer ran = 3 (number)
TT violations = 0
TT DONE
WANT

# 'allow-duplicates', 'none' and a report-only policy.
cat > "$work/duplicates.html" <<'HTML'
<!DOCTYPE html><script src=head.js></script><script>
const t = trustedTypes;
T('first', () => t.createPolicy('x').name);
T('second', () => t.createPolicy('x').name);
T('other', () => t.createPolicy('y').name);
done();
</script>
HTML
cp "$work/duplicates.html" "$work/none.html"
cp "$work/duplicates.html" "$work/report.html"
cat > "$work/duplicates.want" <<'WANT'
TT first = x (string)
TT second = x (string)
TT other = y (string)
TT violations = 0
TT DONE
WANT
cat > "$work/none.want" <<'WANT'
TT first = THROW TypeError: Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': Policy "x" disallowed. (string)
TT second = THROW TypeError: Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': Policy "x" disallowed. (string)
TT other = THROW TypeError: Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': Policy "y" disallowed. (string)
TT violations = 3
TT violation trusted-types|trusted-types-policy|x|enforce
TT violation trusted-types|trusted-types-policy|x|enforce
TT violation trusted-types|trusted-types-policy|y|enforce
TT DONE
WANT
cat > "$work/report.want" <<'WANT'
TT first = x (string)
TT second = x (string)
TT other = y (string)
TT violations = 3
TT violation trusted-types|trusted-types-policy|x|report
TT violation trusted-types|trusted-types-policy|x|report
TT violation trusted-types|trusted-types-policy|y|report
TT DONE
WANT

# The server: each page with its policy header.
: > "$work/port"
/usr/bin/python3 -I - "$work" 2>"$work/server.log" <<'PY' &
import http.server
import os
import sys

WORK = sys.argv[1]
HEADERS = {
    "/listed.html": ("Content-Security-Policy", "trusted-types a b default"),
    "/duplicates.html": ("Content-Security-Policy", "trusted-types x y 'allow-duplicates'"),
    "/none.html": ("Content-Security-Policy", "trusted-types 'none'"),
    "/report.html": ("Content-Security-Policy-Report-Only", "trusted-types x2"),
}


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        path = self.path.split("?")[0]
        name = os.path.basename(path)
        try:
            with open(os.path.join(WORK, name), "rb") as stream:
                body = stream.read()
        except OSError:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/javascript" if name.endswith(".js") else "text/html")
        if path in HEADERS:
            self.send_header(*HEADERS[path])
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
with open(os.path.join(WORK, "port"), "w") as stream:
    stream.write("%d\n" % server.server_port)
server.serve_forever()
PY
server=$!
port=
tries=0
while [ $tries -lt 100 ]; do
	if [ -s "$work/port" ]; then
		read -r port < "$work/port"
		break
	fi
	tries=$((tries + 1))
	sleep 0.1
done
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

for page in api listed hostile duplicates none report; do
	log=$work/$page.log
	(cd "$work" && timeout 120 "$browser" --render --settle-ms=1500 --output="$page.ppm" --width=200 --height=200 "http://127.0.0.1:$port/$page.html" >/dev/null 2>"$log")
	grep '^console: TT ' "$log" | sed 's/^console: //' > "$work/$page.got"
	if cmp -s "$work/$page.want" "$work/$page.got"; then
		echo "ok: $page ($(wc -l < "$work/$page.got") lines)"
	else
		echo "FAIL: $page"
		diff "$work/$page.want" "$work/$page.got" | head -40
		failures=$((failures + 1))
	fi
done

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($failures)"
exit 1
