#!/bin/sh
# Checks on the Linux host that the Content-Security-Policy directive
# require-trusted-types-for 'script' keeps a plain string out of the sinks that
# make HTML (innerHTML, outerHTML, insertAdjacentHTML, setHTMLUnsafe, a shadow
# root's, createContextualFragment, document.write, DOMParser, parseHTMLUnsafe
# and execCommand's insertHTML): trusted values, the default policy,
# report-only policies, a frame, meta and the directive's forms.  A local
# server on 127.0.0.1 gives the pages with their policy headers.  Each page
# prints "TT <name> = <value>" lines and "TT DONE"; the lines are compared with
# the ones written here.
# Last line: browser-trusted-types-enforce-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-trusted-types-enforce-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-trusted-types-enforce-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
	work=$(cd "$work" && pwd) || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-trusted-types-enforce.XXXXXX") || exit 1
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
function P(n, v) { console.log(('TT ' + n + ' = ' + show(v)).replace(/\n/g, '~')); }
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
		V.forEach(function (line) { console.log(('TT violation ' + line).replace(/\n/g, '~')); });
		console.log('TT DONE');
	}, 200);
}
JS

cat > "$work/element.html" <<'HTML'
<!DOCTYPE html><div id=d></div><script src=head.js></script><script>
const t = trustedTypes, a = t.createPolicy('a', {createHTML: x => x, createScript: x => x, createScriptURL: x => x});
const h = a.createHTML('<b>T</b>'), wrong = a.createScript('<b>W</b>');
function sinks(kind, v, text) {
	T(kind + ' innerHTML', () => { d.innerHTML = v; return d.innerHTML; });
	T(kind + ' outerHTML', () => { d.textContent = ''; let x = document.createElement('p'); d.append(x); x.outerHTML = v; return d.innerHTML; });
	T(kind + ' insertAdjacentHTML', () => { d.textContent = ''; d.insertAdjacentHTML('beforeend', v); return d.innerHTML; });
	T(kind + ' setHTMLUnsafe', () => { d.setHTMLUnsafe(v); return d.innerHTML; });
	T(kind + ' shadow innerHTML', () => { let r = document.createElement('div').attachShadow({mode: 'open'}); r.innerHTML = v; return r.innerHTML; });
	T(kind + ' shadow setHTMLUnsafe', () => { let r = document.createElement('div').attachShadow({mode: 'open'}); r.setHTMLUnsafe(v); return r.innerHTML; });
	T(kind + ' fragment', () => { let f = document.createRange().createContextualFragment(v); return f.childNodes.length; });
	T(kind + ' template', () => { let m = document.createElement('template'); m.innerHTML = v; return m.innerHTML; });
}
sinks('text', '<i>1</i>');
sinks('value', h);
sinks('wrong', wrong);
sinks('null', null);
sinks('number', 7);
T('object', () => { let n = 0; d.innerHTML = {toString() { n++; return '<u>' + n + '</u>'; }}; return d.innerHTML; });
T('throws', () => { d.innerHTML = {toString() { throw new RangeError('r'); }}; });
T('position first', () => d.insertAdjacentHTML('nowhere', '<i>'));
T('no parent', () => document.createElement('p').insertAdjacentHTML('afterend', '<i>'));
T('outer no parent', () => { document.createElement('p').outerHTML = '<i>'; return 1; });
T('long', () => { d.innerHTML = '0123456789012345678901234567890123456789ABC'; });
T('text content', () => { d.textContent = '<b>'; return d.innerHTML; });
T('other document', () => { let o = document.implementation.createHTMLDocument(''); o.body.innerHTML = '<i>'; return o.body.innerHTML; });
T('get', () => { d.textContent = 'x'; return d.outerHTML; });
done();
</script>
HTML
cat > "$work/element.want" <<'WANT'
TT text innerHTML = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT text outerHTML = THROW TypeError: Failed to set the 'outerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT text insertAdjacentHTML = THROW TypeError: Failed to execute 'insertAdjacentHTML' on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT text setHTMLUnsafe = THROW TypeError: Failed to execute 'setHTMLUnsafe' on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT text shadow innerHTML = THROW TypeError: Failed to set the 'innerHTML' property on 'ShadowRoot': This document requires 'TrustedHTML' assignment. (string)
TT text shadow setHTMLUnsafe = THROW TypeError: Failed to execute 'setHTMLUnsafe' on 'ShadowRoot': This document requires 'TrustedHTML' assignment. (string)
TT text fragment = THROW TypeError: Failed to execute 'createContextualFragment' on 'Range': This document requires 'TrustedHTML' assignment. (string)
TT text template = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT value innerHTML = <b>T</b> (string)
TT value outerHTML = <b>T</b> (string)
TT value insertAdjacentHTML = <b>T</b> (string)
TT value setHTMLUnsafe = <b>T</b> (string)
TT value shadow innerHTML = <b>T</b> (string)
TT value shadow setHTMLUnsafe = <b>T</b> (string)
TT value fragment = 1 (number)
TT value template = <b>T</b> (string)
TT wrong innerHTML = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT wrong outerHTML = THROW TypeError: Failed to set the 'outerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT wrong insertAdjacentHTML = THROW TypeError: Failed to execute 'insertAdjacentHTML' on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT wrong setHTMLUnsafe = THROW TypeError: Failed to execute 'setHTMLUnsafe' on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT wrong shadow innerHTML = THROW TypeError: Failed to set the 'innerHTML' property on 'ShadowRoot': This document requires 'TrustedHTML' assignment. (string)
TT wrong shadow setHTMLUnsafe = THROW TypeError: Failed to execute 'setHTMLUnsafe' on 'ShadowRoot': This document requires 'TrustedHTML' assignment. (string)
TT wrong fragment = THROW TypeError: Failed to execute 'createContextualFragment' on 'Range': This document requires 'TrustedHTML' assignment. (string)
TT wrong template = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT null innerHTML = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT null outerHTML = THROW TypeError: Failed to set the 'outerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT null insertAdjacentHTML = THROW TypeError: Failed to execute 'insertAdjacentHTML' on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT null setHTMLUnsafe = THROW TypeError: Failed to execute 'setHTMLUnsafe' on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT null shadow innerHTML = THROW TypeError: Failed to set the 'innerHTML' property on 'ShadowRoot': This document requires 'TrustedHTML' assignment. (string)
TT null shadow setHTMLUnsafe = THROW TypeError: Failed to execute 'setHTMLUnsafe' on 'ShadowRoot': This document requires 'TrustedHTML' assignment. (string)
TT null fragment = THROW TypeError: Failed to execute 'createContextualFragment' on 'Range': This document requires 'TrustedHTML' assignment. (string)
TT null template = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT number innerHTML = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT number outerHTML = THROW TypeError: Failed to set the 'outerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT number insertAdjacentHTML = THROW TypeError: Failed to execute 'insertAdjacentHTML' on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT number setHTMLUnsafe = THROW TypeError: Failed to execute 'setHTMLUnsafe' on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT number shadow innerHTML = THROW TypeError: Failed to set the 'innerHTML' property on 'ShadowRoot': This document requires 'TrustedHTML' assignment. (string)
TT number shadow setHTMLUnsafe = THROW TypeError: Failed to execute 'setHTMLUnsafe' on 'ShadowRoot': This document requires 'TrustedHTML' assignment. (string)
TT number fragment = THROW TypeError: Failed to execute 'createContextualFragment' on 'Range': This document requires 'TrustedHTML' assignment. (string)
TT number template = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT object = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT throws = THROW RangeError: r (string)
TT position first = THROW TypeError: Failed to execute 'insertAdjacentHTML' on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT no parent = THROW TypeError: Failed to execute 'insertAdjacentHTML' on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT outer no parent = THROW TypeError: Failed to set the 'outerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT long = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT text content = &lt;b&gt; (string)
TT other document = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT get = <div id="d">x</div> (string)
TT violations = 38
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<i>1</i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element outerHTML|<i>1</i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element insertAdjacentHTML|<i>1</i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element setHTMLUnsafe|<i>1</i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot innerHTML|<i>1</i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot setHTMLUnsafe|<i>1</i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Range createContextualFragment|<i>1</i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<i>1</i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<b>W</b>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element outerHTML|<b>W</b>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element insertAdjacentHTML|<b>W</b>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element setHTMLUnsafe|<b>W</b>|enforce
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot innerHTML|<b>W</b>|enforce
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot setHTMLUnsafe|<b>W</b>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Range createContextualFragment|<b>W</b>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<b>W</b>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML||enforce
TT violation require-trusted-types-for|trusted-types-sink|Element outerHTML||enforce
TT violation require-trusted-types-for|trusted-types-sink|Element insertAdjacentHTML|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element setHTMLUnsafe|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot innerHTML||enforce
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot setHTMLUnsafe|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|Range createContextualFragment|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML||enforce
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|7|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element outerHTML|7|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element insertAdjacentHTML|7|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element setHTMLUnsafe|7|enforce
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot innerHTML|7|enforce
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot setHTMLUnsafe|7|enforce
TT violation require-trusted-types-for|trusted-types-sink|Range createContextualFragment|7|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|7|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<u>1</u>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element insertAdjacentHTML|<i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element insertAdjacentHTML|<i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element outerHTML|<i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|0123456789012345678901234567890123456789|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<i>|enforce
TT DONE
WANT

cp "$work/element.html" "$work/element-report.html"
cat > "$work/element-report.want" <<'WANT'
TT text innerHTML = <i>1</i> (string)
TT text outerHTML = <i>1</i> (string)
TT text insertAdjacentHTML = <i>1</i> (string)
TT text setHTMLUnsafe = <i>1</i> (string)
TT text shadow innerHTML = <i>1</i> (string)
TT text shadow setHTMLUnsafe = <i>1</i> (string)
TT text fragment = 1 (number)
TT text template = <i>1</i> (string)
TT value innerHTML = <b>T</b> (string)
TT value outerHTML = <b>T</b> (string)
TT value insertAdjacentHTML = <b>T</b> (string)
TT value setHTMLUnsafe = <b>T</b> (string)
TT value shadow innerHTML = <b>T</b> (string)
TT value shadow setHTMLUnsafe = <b>T</b> (string)
TT value fragment = 1 (number)
TT value template = <b>T</b> (string)
TT wrong innerHTML = <b>W</b> (string)
TT wrong outerHTML = <b>W</b> (string)
TT wrong insertAdjacentHTML = <b>W</b> (string)
TT wrong setHTMLUnsafe = <b>W</b> (string)
TT wrong shadow innerHTML = <b>W</b> (string)
TT wrong shadow setHTMLUnsafe = <b>W</b> (string)
TT wrong fragment = 1 (number)
TT wrong template = <b>W</b> (string)
TT null innerHTML =  (string)
TT null outerHTML =  (string)
TT null insertAdjacentHTML = null (string)
TT null setHTMLUnsafe = null (string)
TT null shadow innerHTML =  (string)
TT null shadow setHTMLUnsafe = null (string)
TT null fragment = 1 (number)
TT null template =  (string)
TT number innerHTML = 7 (string)
TT number outerHTML = 7 (string)
TT number insertAdjacentHTML = 7 (string)
TT number setHTMLUnsafe = 7 (string)
TT number shadow innerHTML = 7 (string)
TT number shadow setHTMLUnsafe = 7 (string)
TT number fragment = 1 (number)
TT number template = 7 (string)
TT object = <u>1</u> (string)
TT throws = THROW RangeError: r (string)
TT position first = THROW SyntaxError: Failed to execute 'insertAdjacentHTML' on 'Element': The value provided ('nowhere') is not one of 'beforeBegin', 'afterBegin', 'beforeEnd', or 'afterEnd'. (string)
TT no parent = THROW NoModificationAllowedError: Failed to execute 'insertAdjacentHTML' on 'Element': The element has no parent. (string)
TT outer no parent = 1 (number)
TT long = undefined (undefined)
TT text content = &lt;b&gt; (string)
TT other document = <i></i> (string)
TT get = <div id="d">x</div> (string)
TT violations = 38
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<i>1</i>|report
TT violation require-trusted-types-for|trusted-types-sink|Element outerHTML|<i>1</i>|report
TT violation require-trusted-types-for|trusted-types-sink|Element insertAdjacentHTML|<i>1</i>|report
TT violation require-trusted-types-for|trusted-types-sink|Element setHTMLUnsafe|<i>1</i>|report
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot innerHTML|<i>1</i>|report
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot setHTMLUnsafe|<i>1</i>|report
TT violation require-trusted-types-for|trusted-types-sink|Range createContextualFragment|<i>1</i>|report
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<i>1</i>|report
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<b>W</b>|report
TT violation require-trusted-types-for|trusted-types-sink|Element outerHTML|<b>W</b>|report
TT violation require-trusted-types-for|trusted-types-sink|Element insertAdjacentHTML|<b>W</b>|report
TT violation require-trusted-types-for|trusted-types-sink|Element setHTMLUnsafe|<b>W</b>|report
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot innerHTML|<b>W</b>|report
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot setHTMLUnsafe|<b>W</b>|report
TT violation require-trusted-types-for|trusted-types-sink|Range createContextualFragment|<b>W</b>|report
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<b>W</b>|report
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML||report
TT violation require-trusted-types-for|trusted-types-sink|Element outerHTML||report
TT violation require-trusted-types-for|trusted-types-sink|Element insertAdjacentHTML|null|report
TT violation require-trusted-types-for|trusted-types-sink|Element setHTMLUnsafe|null|report
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot innerHTML||report
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot setHTMLUnsafe|null|report
TT violation require-trusted-types-for|trusted-types-sink|Range createContextualFragment|null|report
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML||report
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|7|report
TT violation require-trusted-types-for|trusted-types-sink|Element outerHTML|7|report
TT violation require-trusted-types-for|trusted-types-sink|Element insertAdjacentHTML|7|report
TT violation require-trusted-types-for|trusted-types-sink|Element setHTMLUnsafe|7|report
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot innerHTML|7|report
TT violation require-trusted-types-for|trusted-types-sink|ShadowRoot setHTMLUnsafe|7|report
TT violation require-trusted-types-for|trusted-types-sink|Range createContextualFragment|7|report
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|7|report
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<u>1</u>|report
TT violation require-trusted-types-for|trusted-types-sink|Element insertAdjacentHTML|<i>|report
TT violation require-trusted-types-for|trusted-types-sink|Element insertAdjacentHTML|<i>|report
TT violation require-trusted-types-for|trusted-types-sink|Element outerHTML|<i>|report
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|0123456789012345678901234567890123456789|report
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<i>|report
TT DONE
WANT

cp "$work/element.html" "$work/element-off.html"
cat > "$work/element-off.want" <<'WANT'
TT text innerHTML = <i>1</i> (string)
TT text outerHTML = <i>1</i> (string)
TT text insertAdjacentHTML = <i>1</i> (string)
TT text setHTMLUnsafe = <i>1</i> (string)
TT text shadow innerHTML = <i>1</i> (string)
TT text shadow setHTMLUnsafe = <i>1</i> (string)
TT text fragment = 1 (number)
TT text template = <i>1</i> (string)
TT value innerHTML = <b>T</b> (string)
TT value outerHTML = <b>T</b> (string)
TT value insertAdjacentHTML = <b>T</b> (string)
TT value setHTMLUnsafe = <b>T</b> (string)
TT value shadow innerHTML = <b>T</b> (string)
TT value shadow setHTMLUnsafe = <b>T</b> (string)
TT value fragment = 1 (number)
TT value template = <b>T</b> (string)
TT wrong innerHTML = <b>W</b> (string)
TT wrong outerHTML = <b>W</b> (string)
TT wrong insertAdjacentHTML = <b>W</b> (string)
TT wrong setHTMLUnsafe = <b>W</b> (string)
TT wrong shadow innerHTML = <b>W</b> (string)
TT wrong shadow setHTMLUnsafe = <b>W</b> (string)
TT wrong fragment = 1 (number)
TT wrong template = <b>W</b> (string)
TT null innerHTML =  (string)
TT null outerHTML =  (string)
TT null insertAdjacentHTML = null (string)
TT null setHTMLUnsafe = null (string)
TT null shadow innerHTML =  (string)
TT null shadow setHTMLUnsafe = null (string)
TT null fragment = 1 (number)
TT null template =  (string)
TT number innerHTML = 7 (string)
TT number outerHTML = 7 (string)
TT number insertAdjacentHTML = 7 (string)
TT number setHTMLUnsafe = 7 (string)
TT number shadow innerHTML = 7 (string)
TT number shadow setHTMLUnsafe = 7 (string)
TT number fragment = 1 (number)
TT number template = 7 (string)
TT object = <u>1</u> (string)
TT throws = THROW RangeError: r (string)
TT position first = THROW SyntaxError: Failed to execute 'insertAdjacentHTML' on 'Element': The value provided ('nowhere') is not one of 'beforeBegin', 'afterBegin', 'beforeEnd', or 'afterEnd'. (string)
TT no parent = THROW NoModificationAllowedError: Failed to execute 'insertAdjacentHTML' on 'Element': The element has no parent. (string)
TT outer no parent = 1 (number)
TT long = undefined (undefined)
TT text content = &lt;b&gt; (string)
TT other document = <i></i> (string)
TT get = <div id="d">x</div> (string)
TT violations = 0
TT DONE
WANT

cat > "$work/default.html" <<'HTML'
<!DOCTYPE html><div id=d></div><iframe id=f></iframe><script src=head.js></script><script>
const t = trustedTypes;
let act = null;
T('before', () => { d.innerHTML = 'x'; });
t.createPolicy('default', {createHTML: function (x, y, z) {
	P('called', [x, y, z, arguments.length, this === undefined || this === window]);
	if (act) { let g = act; act = null; g(); }
	if (x === 'null') return null;
	if (x === 'undefined') return undefined;
	if (x === 'throw') throw new RangeError('mine');
	if (x === 'number') return 5;
	return x.toUpperCase();
}});
T('innerHTML', () => { d.innerHTML = '<u>a</u>'; return d.innerHTML; });
T('innerHTML null', () => { d.innerHTML = null; return d.innerHTML; });
T('null', () => { d.innerHTML = 'null'; });
T('undefined', () => { d.innerHTML = 'undefined'; });
T('throw', () => { d.innerHTML = 'throw'; });
T('number', () => { d.innerHTML = 'number'; return d.innerHTML; });
T('outerHTML', () => { d.innerHTML = '<p>1</p>'; d.firstChild.outerHTML = '<q>2</q>'; return d.innerHTML; });
T('insertAdjacentHTML', () => { d.textContent = ''; d.insertAdjacentHTML('beforeend', '<i>i</i>'); return d.innerHTML; });
T('setHTMLUnsafe', () => { d.setHTMLUnsafe('<i>s</i>'); return d.innerHTML; });
T('shadow', () => { let r = document.createElement('div').attachShadow({mode: 'open'}); r.innerHTML = '<i>s</i>'; return r.innerHTML; });
T('shadow unsafe', () => { let r = document.createElement('div').attachShadow({mode: 'open'}); r.setHTMLUnsafe('<i>s</i>'); return r.innerHTML; });
T('fragment', () => { let c = document.createRange().createContextualFragment('<p>x</p>'); return c.firstChild.outerHTML; });
T('value', () => { d.innerHTML = t.emptyHTML; return d.innerHTML; });
T('gone', () => { d.innerHTML = '<p>1</p>'; let p = d.firstChild; act = () => { p.remove(); }; p.outerHTML = '<q>2</q>'; return d.innerHTML; });
T('gone adjacent', () => { d.innerHTML = '<p>1</p>'; let p = d.firstChild; act = () => { p.remove(); }; p.insertAdjacentHTML('afterend', '<q>2</q>'); return d.innerHTML; });
T('again', () => { act = () => { d.innerHTML = 'inner'; }; d.innerHTML = 'outer'; return d.innerHTML; });
T('moved', () => { let p = document.createElement('p'); act = () => { d.append(p); }; p.innerHTML = 'm'; return d.lastChild === p && p.innerHTML; });
T('frame removed', () => { let b = f.contentDocument.body; act = () => { f.remove(); }; b.innerHTML = 'z'; return b.innerHTML; });
done();
</script>
HTML
cat > "$work/default.want" <<'WANT'
TT before = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT called = [object Array]<u>a</u>,TrustedHTML,Element innerHTML,3,true
TT innerHTML = <u>A</u> (string)
TT called = [object Array],TrustedHTML,Element innerHTML,3,true
TT innerHTML null =  (string)
TT called = [object Array]null,TrustedHTML,Element innerHTML,3,true
TT null = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment and the 'default' policy failed to execute. (string)
TT called = [object Array]undefined,TrustedHTML,Element innerHTML,3,true
TT undefined = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment and the 'default' policy failed to execute. (string)
TT called = [object Array]throw,TrustedHTML,Element innerHTML,3,true
TT throw = THROW RangeError: mine (string)
TT called = [object Array]number,TrustedHTML,Element innerHTML,3,true
TT number = 5 (string)
TT called = [object Array]<p>1</p>,TrustedHTML,Element innerHTML,3,true
TT called = [object Array]<q>2</q>,TrustedHTML,Element outerHTML,3,true
TT outerHTML = <q>2</q> (string)
TT called = [object Array]<i>i</i>,TrustedHTML,Element insertAdjacentHTML,3,true
TT insertAdjacentHTML = <i>I</i> (string)
TT called = [object Array]<i>s</i>,TrustedHTML,Element setHTMLUnsafe,3,true
TT setHTMLUnsafe = <i>S</i> (string)
TT called = [object Array]<i>s</i>,TrustedHTML,ShadowRoot innerHTML,3,true
TT shadow = <i>S</i> (string)
TT called = [object Array]<i>s</i>,TrustedHTML,ShadowRoot setHTMLUnsafe,3,true
TT shadow unsafe = <i>S</i> (string)
TT called = [object Array]<p>x</p>,TrustedHTML,Range createContextualFragment,3,true
TT fragment = <p>X</p> (string)
TT value =  (string)
TT called = [object Array]<p>1</p>,TrustedHTML,Element innerHTML,3,true
TT called = [object Array]<q>2</q>,TrustedHTML,Element outerHTML,3,true
TT gone =  (string)
TT called = [object Array]<p>1</p>,TrustedHTML,Element innerHTML,3,true
TT called = [object Array]<q>2</q>,TrustedHTML,Element insertAdjacentHTML,3,true
TT gone adjacent = THROW NoModificationAllowedError: Failed to execute 'insertAdjacentHTML' on 'Element': The element has no parent. (string)
TT called = [object Array]outer,TrustedHTML,Element innerHTML,3,true
TT called = [object Array]inner,TrustedHTML,Element innerHTML,3,true
TT again = OUTER (string)
TT called = [object Array]m,TrustedHTML,Element innerHTML,3,true
TT moved = M (string)
TT frame removed = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT violations = 6
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|x|report
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|null|report
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|undefined|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|undefined|report
TT DONE
WANT

cp "$work/default.html" "$work/default-report.html"
cat > "$work/default-report.want" <<'WANT'
TT before = undefined (undefined)
TT called = [object Array]<u>a</u>,TrustedHTML,Element innerHTML,3,true
TT innerHTML = <u>A</u> (string)
TT called = [object Array],TrustedHTML,Element innerHTML,3,true
TT innerHTML null =  (string)
TT called = [object Array]null,TrustedHTML,Element innerHTML,3,true
TT null = undefined (undefined)
TT called = [object Array]undefined,TrustedHTML,Element innerHTML,3,true
TT undefined = undefined (undefined)
TT called = [object Array]throw,TrustedHTML,Element innerHTML,3,true
TT throw = THROW RangeError: mine (string)
TT called = [object Array]number,TrustedHTML,Element innerHTML,3,true
TT number = 5 (string)
TT called = [object Array]<p>1</p>,TrustedHTML,Element innerHTML,3,true
TT called = [object Array]<q>2</q>,TrustedHTML,Element outerHTML,3,true
TT outerHTML = <q>2</q> (string)
TT called = [object Array]<i>i</i>,TrustedHTML,Element insertAdjacentHTML,3,true
TT insertAdjacentHTML = <i>I</i> (string)
TT called = [object Array]<i>s</i>,TrustedHTML,Element setHTMLUnsafe,3,true
TT setHTMLUnsafe = <i>S</i> (string)
TT called = [object Array]<i>s</i>,TrustedHTML,ShadowRoot innerHTML,3,true
TT shadow = <i>S</i> (string)
TT called = [object Array]<i>s</i>,TrustedHTML,ShadowRoot setHTMLUnsafe,3,true
TT shadow unsafe = <i>S</i> (string)
TT called = [object Array]<p>x</p>,TrustedHTML,Range createContextualFragment,3,true
TT fragment = <p>X</p> (string)
TT value =  (string)
TT called = [object Array]<p>1</p>,TrustedHTML,Element innerHTML,3,true
TT called = [object Array]<q>2</q>,TrustedHTML,Element outerHTML,3,true
TT gone =  (string)
TT called = [object Array]<p>1</p>,TrustedHTML,Element innerHTML,3,true
TT called = [object Array]<q>2</q>,TrustedHTML,Element insertAdjacentHTML,3,true
TT gone adjacent = THROW NoModificationAllowedError: Failed to execute 'insertAdjacentHTML' on 'Element': The element has no parent. (string)
TT called = [object Array]outer,TrustedHTML,Element innerHTML,3,true
TT called = [object Array]inner,TrustedHTML,Element innerHTML,3,true
TT again = OUTER (string)
TT called = [object Array]m,TrustedHTML,Element innerHTML,3,true
TT moved = M (string)
TT frame removed = z (string)
TT violations = 3
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|x|report
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|null|report
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|undefined|report
TT DONE
WANT

cat > "$work/frame.html" <<'HTML'
<!DOCTYPE html><iframe id=f src=plain.html></iframe><iframe id=g></iframe><script src=head.js></script><script>
onload = () => {
	const fd = f.contentDocument, gd = g.contentDocument;
	T('plain frame', () => { fd.body.innerHTML = '<i>1</i>'; return fd.body.innerHTML; });
	T('blank frame', () => { gd.body.innerHTML = '<i>1</i>'; return gd.body.innerHTML; });
	T('borrowed', () => { Object.getOwnPropertyDescriptor(f.contentWindow.Element.prototype, 'innerHTML').set.call(document.body, '<i>2</i>'); return 'set'; });
	T('borrowed plain', () => { Object.getOwnPropertyDescriptor(Element.prototype, 'innerHTML').set.call(fd.body, '<i>3</i>'); return fd.body.innerHTML; });
	T('adopted', () => { let p = document.createElement('p'); fd.body.append(p); p.innerHTML = 'ok'; return p.innerHTML; });
	T('adopted in', () => { let p = fd.createElement('p'); document.body.append(p); p.innerHTML = 'no'; });
	T('frame value', () => { let v = f.contentWindow.trustedTypes.createPolicy('x', {createHTML: s => s}).createHTML('<i>v</i>'); let p = document.createElement('p'); p.innerHTML = v; return p.innerHTML; });
	done();
};
</script>
HTML
cat > "$work/plain.html" <<'HTML'
<!DOCTYPE html><body>p
HTML
cat > "$work/frame.want" <<'WANT'
TT plain frame = <i>1</i> (string)
TT blank frame = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT borrowed = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT borrowed plain = <i>3</i> (string)
TT adopted = ok (string)
TT adopted in = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT frame value = <i>v</i> (string)
TT violations = 2
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<i>2</i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|no|enforce
TT DONE
WANT

cat > "$work/hostile.html" <<'HTML'
<!DOCTYPE html><div id=d></div><iframe id=f></iframe><iframe id=g></iframe><iframe id=h></iframe><script src=head.js></script><script>
function make(frame, act) {
	let w = frame.contentWindow;
	w.act = act;
	w.eval;
	let s = w.document.createElement('script');
	w.trustedTypes.createPolicy('default', {createHTML: x => { let a = w.act; w.act = null; if (a) return a(x); return x; }});
	return w;
}
let w1 = make(f, x => { f.remove(); return x + '1'; });
let b1 = w1.document.body;
T('frame gone, given', () => { b1.innerHTML = 'z'; return b1.innerHTML; });
T('frame gone, again', () => { b1.innerHTML = 'y'; return b1.innerHTML; });
let w2 = make(g, x => { g.remove(); return null; });
let b2 = w2.document.body;
T('frame gone, null', () => { b2.innerHTML = 'z'; return b2.innerHTML; });
let w3 = make(h, x => { w3.document.open(); return x + '3'; });
let b3 = w3.document.body;
T('opened', () => { b3.innerHTML = 'z'; return b3.innerHTML; });
T('opened document', () => w3.document.body === null);
trustedTypes.createPolicy('default', {createHTML: x => { for (let i = 0; i < 20000; i++) ({}).x = 'a' + i; return x + '4'; }});
T('collected', () => { let p = document.createElement('p'); p.innerHTML = {toString() { return 'n' + 5; }}; return p.innerHTML; });
T('deep', () => { let q = document.createElement('p'), n = 0; q.innerHTML = {toString() { n++; if (n < 5) q.innerHTML = this; return 'k' + n; }}; return q.innerHTML; });
done();
</script>
HTML
cat > "$work/hostile.want" <<'WANT'
TT frame gone, given = z1 (string)
TT frame gone, again = y (string)
TT frame gone, null = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment and the 'default' policy failed to execute. (string)
TT opened = z3 (string)
TT opened document = true (boolean)
TT collected = n54 (string)
TT deep = k54 (string)
TT violations = 0
TT DONE
WANT

cat > "$work/meta.html" <<'HTML'
<!DOCTYPE html><head><meta http-equiv=Content-Security-Policy content="require-trusted-types-for 'script'"></head><div id=d></div><script src=head.js></script><script>
T('meta', () => { d.innerHTML = '<i>1</i>'; });
done();
</script>
HTML
cat > "$work/meta.want" <<'WANT'
TT meta = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT violations = 1
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<i>1</i>|enforce
TT DONE
WANT

cat > "$work/words.html" <<'HTML'
<!DOCTYPE html><div id=d></div><iframe id=f></iframe><script src=head.js></script><script>
T('words', () => { d.innerHTML = '<i>1</i>'; return d.innerHTML; });
done();
</script>
HTML
cat > "$work/words.want" <<'WANT'
TT words = <i>1</i> (string)
TT violations = 0
TT DONE
WANT

cp "$work/words.html" "$work/words2.html"
cat > "$work/words2.want" <<'WANT'
TT words = <i>1</i> (string)
TT violations = 0
TT DONE
WANT

cp "$work/words.html" "$work/words3.html"
cat > "$work/words3.want" <<'WANT'
TT words = <i>1</i> (string)
TT violations = 0
TT DONE
WANT

cp "$work/words.html" "$work/words4.html"
cat > "$work/words4.want" <<'WANT'
TT words = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT violations = 1
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<i>1</i>|enforce
TT DONE
WANT

cp "$work/words.html" "$work/words5.html"
cat > "$work/words5.want" <<'WANT'
TT words = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT violations = 1
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|<i>1</i>|enforce
TT DONE
WANT

cat > "$work/write.html" <<'HTML'
<!DOCTYPE html><script src=head.js></script><script>
const t = trustedTypes, a = t.createPolicy('a', {createHTML: x => x, createScript: x => x});
const h = a.createHTML('<b>T</b>');
T('write', () => document.write('<i>1</i>'));
T('write empty', () => document.write(''));
T('write none', () => document.write());
T('write value', () => { document.write(h); return document.querySelector('b').outerHTML; });
T('write values', () => { document.write(h, h); return document.querySelectorAll('b').length; });
T('write mixed', () => document.write(h, 'x'));
T('writeln', () => document.writeln('x', 'y'));
T('writeln value', () => { document.writeln(h); return document.querySelectorAll('b').length; });
T('writeln none', () => document.writeln());
T('write wrong', () => document.write(a.createScript('s')));
const df = t.createPolicy('default', {createHTML: (x, y, z) => { P('called', [x, y, z]); return x === 'no' ? null : '<s>' + x + '</s>'; }});
T('default write', () => { document.write('p', 'q'); return document.querySelector('s').outerHTML; });
T('default writeln', () => { document.writeln('r'); return JSON.stringify(document.querySelectorAll('s')[1].outerHTML); });
T('default write mixed', () => { document.write(h, 'z'); return document.querySelectorAll('s')[2].outerHTML; });
T('default write no', () => document.write('no'));
T('default write none', () => document.write());
done();
</script>
HTML
cat > "$work/write.want" <<'WANT'
TT write = THROW TypeError: Failed to execute 'write' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT write empty = THROW TypeError: Failed to execute 'write' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT write none = undefined (undefined)
TT write value = <b>T</b> (string)
TT write values = 3 (number)
TT write mixed = THROW TypeError: Failed to execute 'write' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT writeln = THROW TypeError: Failed to execute 'writeln' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT writeln value = 4 (number)
TT writeln none = undefined (undefined)
TT write wrong = THROW TypeError: Failed to execute 'write' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT called = [object Array]pq,TrustedHTML,Document write
TT default write = <s>pq</s> (string)
TT called = [object Array]r,TrustedHTML,Document writeln
TT default writeln = "<s>r</s>" (string)
TT called = [object Array]<b>T</b>z,TrustedHTML,Document write
TT default write mixed = <s><b>T</b>z</s> (string)
TT called = [object Array]no,TrustedHTML,Document write
TT default write no = THROW TypeError: Failed to execute 'write' on 'Document': This document requires 'TrustedHTML' assignment and the 'default' policy failed to execute. (string)
TT default write none = undefined (undefined)
TT violations = 6
TT violation require-trusted-types-for|trusted-types-sink|Document write|<i>1</i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Document write||enforce
TT violation require-trusted-types-for|trusted-types-sink|Document write|<b>T</b>x|enforce
TT violation require-trusted-types-for|trusted-types-sink|Document writeln|xy|enforce
TT violation require-trusted-types-for|trusted-types-sink|Document write|s|enforce
TT violation require-trusted-types-for|trusted-types-sink|Document write|no|enforce
TT DONE
WANT

cat > "$work/doc.html" <<'HTML'
<!DOCTYPE html><div id=d></div><script src=head.js></script><script>
const t = trustedTypes, a = t.createPolicy('a', {createHTML: x => x, createScript: x => x, createScriptURL: x => x});
const h = a.createHTML('<b>T</b>'), wrong = a.createScript('<b>W</b>');
function sinks(kind, v) {
	T(kind + ' parse', () => new DOMParser().parseFromString(v, 'text/html').body.innerHTML);
	T(kind + ' parse xml', () => new DOMParser().parseFromString(v, 'text/xml').documentElement.localName);
	T(kind + ' parseHTMLUnsafe', () => Document.parseHTMLUnsafe(v).body.innerHTML);
}
sinks('text', '<i>1</i>');
sinks('value', h);
sinks('wrong', wrong);
sinks('null', null);
sinks('number', 7);
T('type first', () => new DOMParser().parseFromString('<p>', 'text/nothing'));
T('exec unknown', () => document.execCommand('nothing', false, '<b>'));
T('exec text', () => document.execCommand('insertText', false, '<b>'));
T('exec html', () => document.execCommand('insertHTML', false, '<b>'));
T('exec html case', () => document.execCommand('INSERThtml', false, '<b>'));
T('exec html none', () => document.execCommand('insertHTML'));
T('exec value', () => document.execCommand('insertHTML', false, h));
T('order', () => { let s = []; try { new DOMParser().parseFromString({toString() { s.push('text'); return 'x'; }}, {toString() { s.push('type'); return 'text/html'; }}); } catch (e) { s.push(e.name); } return s.join(); });
T('one argument', () => new DOMParser().parseFromString('x'));
T('unsafe none', () => Document.parseHTMLUnsafe());
T('exec edit', () => { d.contentEditable = true; d.focus(); getSelection().selectAllChildren(d); return document.execCommand('insertHTML', false, h) + d.innerHTML; });
T('exec edit text', () => { document.execCommand('insertHTML', false, '<u>x</u>'); });
done();
</script>
HTML
cat > "$work/doc.want" <<'WANT'
TT text parse = THROW TypeError: Failed to execute 'parseFromString' on 'DOMParser': This document requires 'TrustedHTML' assignment. (string)
TT text parse xml = THROW TypeError: Failed to execute 'parseFromString' on 'DOMParser': This document requires 'TrustedHTML' assignment. (string)
TT text parseHTMLUnsafe = THROW TypeError: Failed to execute 'parseHTMLUnsafe' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT value parse = <b>T</b> (string)
TT value parse xml = b (string)
TT value parseHTMLUnsafe = <b>T</b> (string)
TT wrong parse = THROW TypeError: Failed to execute 'parseFromString' on 'DOMParser': This document requires 'TrustedHTML' assignment. (string)
TT wrong parse xml = THROW TypeError: Failed to execute 'parseFromString' on 'DOMParser': This document requires 'TrustedHTML' assignment. (string)
TT wrong parseHTMLUnsafe = THROW TypeError: Failed to execute 'parseHTMLUnsafe' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT null parse = THROW TypeError: Failed to execute 'parseFromString' on 'DOMParser': This document requires 'TrustedHTML' assignment. (string)
TT null parse xml = THROW TypeError: Failed to execute 'parseFromString' on 'DOMParser': This document requires 'TrustedHTML' assignment. (string)
TT null parseHTMLUnsafe = THROW TypeError: Failed to execute 'parseHTMLUnsafe' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT number parse = THROW TypeError: Failed to execute 'parseFromString' on 'DOMParser': This document requires 'TrustedHTML' assignment. (string)
TT number parse xml = THROW TypeError: Failed to execute 'parseFromString' on 'DOMParser': This document requires 'TrustedHTML' assignment. (string)
TT number parseHTMLUnsafe = THROW TypeError: Failed to execute 'parseHTMLUnsafe' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT type first = THROW TypeError: Failed to execute 'parseFromString' on 'DOMParser': The provided value 'text/nothing' is not a valid enum value of type SupportedType. (string)
TT exec unknown = false (boolean)
TT exec text = false (boolean)
TT exec html = THROW TypeError: Failed to execute 'execCommand' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT exec html case = THROW TypeError: Failed to execute 'execCommand' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT exec html none = THROW TypeError: Failed to execute 'execCommand' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT exec value = false (boolean)
TT order = text,type,TypeError (string)
TT one argument = THROW TypeError: Failed to execute 'parseFromString' on 'DOMParser': 2 arguments required, but only 1 present. (string)
TT unsafe none = THROW TypeError: Failed to execute 'parseHTMLUnsafe' on 'Document': 1 argument required, but only 0 present. (string)
TT exec edit = true<b>T</b> (string)
TT exec edit text = THROW TypeError: Failed to execute 'execCommand' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT violations = 17
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|<i>1</i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|<i>1</i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Document parseHTMLUnsafe|<i>1</i>|enforce
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|<b>W</b>|enforce
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|<b>W</b>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Document parseHTMLUnsafe|<b>W</b>|enforce
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|Document parseHTMLUnsafe|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|7|enforce
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|7|enforce
TT violation require-trusted-types-for|trusted-types-sink|Document parseHTMLUnsafe|7|enforce
TT violation require-trusted-types-for|trusted-types-sink|Document execCommand|<b>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Document execCommand|<b>|enforce
TT violation require-trusted-types-for|trusted-types-sink|Document execCommand||enforce
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|Document execCommand|<u>x</u>|enforce
TT DONE
WANT

cp "$work/doc.html" "$work/doc-report.html"
cat > "$work/doc-report.want" <<'WANT'
TT text parse = <i>1</i> (string)
TT text parse xml = i (string)
TT text parseHTMLUnsafe = <i>1</i> (string)
TT value parse = <b>T</b> (string)
TT value parse xml = b (string)
TT value parseHTMLUnsafe = <b>T</b> (string)
TT wrong parse = <b>W</b> (string)
TT wrong parse xml = b (string)
TT wrong parseHTMLUnsafe = <b>W</b> (string)
TT null parse = null (string)
TT null parse xml = html (string)
TT null parseHTMLUnsafe = null (string)
TT number parse = 7 (string)
TT number parse xml = html (string)
TT number parseHTMLUnsafe = 7 (string)
TT type first = THROW TypeError: Failed to execute 'parseFromString' on 'DOMParser': The provided value 'text/nothing' is not a valid enum value of type SupportedType. (string)
TT exec unknown = false (boolean)
TT exec text = false (boolean)
TT exec html = false (boolean)
TT exec html case = false (boolean)
TT exec html none = false (boolean)
TT exec value = false (boolean)
TT order = text,type (string)
TT one argument = THROW TypeError: Failed to execute 'parseFromString' on 'DOMParser': 2 arguments required, but only 1 present. (string)
TT unsafe none = THROW TypeError: Failed to execute 'parseHTMLUnsafe' on 'Document': 1 argument required, but only 0 present. (string)
TT exec edit = true<b>T</b> (string)
TT exec edit text = undefined (undefined)
TT violations = 17
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|<i>1</i>|report
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|<i>1</i>|report
TT violation require-trusted-types-for|trusted-types-sink|Document parseHTMLUnsafe|<i>1</i>|report
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|<b>W</b>|report
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|<b>W</b>|report
TT violation require-trusted-types-for|trusted-types-sink|Document parseHTMLUnsafe|<b>W</b>|report
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|null|report
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|null|report
TT violation require-trusted-types-for|trusted-types-sink|Document parseHTMLUnsafe|null|report
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|7|report
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|7|report
TT violation require-trusted-types-for|trusted-types-sink|Document parseHTMLUnsafe|7|report
TT violation require-trusted-types-for|trusted-types-sink|Document execCommand|<b>|report
TT violation require-trusted-types-for|trusted-types-sink|Document execCommand|<b>|report
TT violation require-trusted-types-for|trusted-types-sink|Document execCommand||report
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|x|report
TT violation require-trusted-types-for|trusted-types-sink|Document execCommand|<u>x</u>|report
TT DONE
WANT

cp "$work/doc.html" "$work/doc-off.html"
cat > "$work/doc-off.want" <<'WANT'
TT text parse = <i>1</i> (string)
TT text parse xml = i (string)
TT text parseHTMLUnsafe = <i>1</i> (string)
TT value parse = <b>T</b> (string)
TT value parse xml = b (string)
TT value parseHTMLUnsafe = <b>T</b> (string)
TT wrong parse = <b>W</b> (string)
TT wrong parse xml = b (string)
TT wrong parseHTMLUnsafe = <b>W</b> (string)
TT null parse = null (string)
TT null parse xml = html (string)
TT null parseHTMLUnsafe = null (string)
TT number parse = 7 (string)
TT number parse xml = html (string)
TT number parseHTMLUnsafe = 7 (string)
TT type first = THROW TypeError: Failed to execute 'parseFromString' on 'DOMParser': The provided value 'text/nothing' is not a valid enum value of type SupportedType. (string)
TT exec unknown = false (boolean)
TT exec text = false (boolean)
TT exec html = false (boolean)
TT exec html case = false (boolean)
TT exec html none = false (boolean)
TT exec value = false (boolean)
TT order = text,type (string)
TT one argument = THROW TypeError: Failed to execute 'parseFromString' on 'DOMParser': 2 arguments required, but only 1 present. (string)
TT unsafe none = THROW TypeError: Failed to execute 'parseHTMLUnsafe' on 'Document': 1 argument required, but only 0 present. (string)
TT exec edit = true<b>T</b> (string)
TT exec edit text = undefined (undefined)
TT violations = 0
TT DONE
WANT

cat > "$work/doc-default.html" <<'HTML'
<!DOCTYPE html><div id=d></div><iframe id=f></iframe><script src=head.js></script><script>
const t = trustedTypes;
let act = null;
T('before', () => { d.innerHTML = 'x'; });
t.createPolicy('default', {createHTML: function (x, y, z) {
	P('called', [x, y, z, arguments.length, this === undefined || this === window]);
	if (act) { let g = act; act = null; g(); }
	if (x === 'null') return null;
	if (x === 'undefined') return undefined;
	if (x === 'throw') throw new RangeError('mine');
	if (x === 'number') return 5;
	return x.toUpperCase();
}});
T('parse', () => new DOMParser().parseFromString('<p>x</p>', 'text/html').body.innerHTML);
T('parseHTMLUnsafe', () => Document.parseHTMLUnsafe('<p>x</p>').body.innerHTML);
T('exec', () => document.execCommand('insertHTML', false, '<b>'));
T('parse null', () => new DOMParser().parseFromString('null', 'text/html'));
T('exec null', () => document.execCommand('insertHTML', false, 'null'));
T('exec edit', () => { d.contentEditable = true; d.focus(); getSelection().selectAllChildren(d); return document.execCommand('insertHTML', false, 'a<b>c</b>') + d.innerHTML; });
done();
</script>
HTML
cat > "$work/doc-default.want" <<'WANT'
TT before = THROW TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT called = [object Array]<p>x</p>,TrustedHTML,DOMParser parseFromString,3,true
TT parse = <p>X</p> (string)
TT called = [object Array]<p>x</p>,TrustedHTML,Document parseHTMLUnsafe,3,true
TT parseHTMLUnsafe = <p>X</p> (string)
TT called = [object Array]<b>,TrustedHTML,Document execCommand,3,true
TT exec = false (boolean)
TT called = [object Array]null,TrustedHTML,DOMParser parseFromString,3,true
TT parse null = THROW TypeError: Failed to execute 'parseFromString' on 'DOMParser': This document requires 'TrustedHTML' assignment and the 'default' policy failed to execute. (string)
TT called = [object Array]null,TrustedHTML,Document execCommand,3,true
TT exec null = THROW TypeError: Failed to execute 'execCommand' on 'Document': This document requires 'TrustedHTML' assignment and the 'default' policy failed to execute. (string)
TT called = [object Array]a<b>c</b>,TrustedHTML,Document execCommand,3,true
TT exec edit = trueA<b>C</b> (string)
TT violations = 3
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|DOMParser parseFromString|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|Document execCommand|null|enforce
TT DONE
WANT

cat > "$work/doc-frame.html" <<'HTML'
<!DOCTYPE html><iframe id=f src=plain.html></iframe><iframe id=g></iframe><iframe id=h></iframe><script src=head.js></script><script>
onload = () => {
	T('frame parser', () => new f.contentWindow.DOMParser().parseFromString('<p>1</p>', 'text/html').body.innerHTML);
	T('frame unsafe', () => f.contentWindow.Document.parseHTMLUnsafe('<p>1</p>').body.innerHTML);
	T('frame write', () => { g.contentDocument.write('x'); });
	T('plain write', () => { f.contentDocument.write('<p>2</p>'); f.contentDocument.close(); return f.contentDocument.body.innerHTML; });
	T('borrowed write', () => { f.contentWindow.Document.prototype.write.call(g.contentDocument, 'x'); });
	T('frame exec', () => f.contentDocument.execCommand('insertHTML', false, '<b>'));
	T('frame exec blank', () => g.contentDocument.execCommand('insertHTML', false, '<b>'));
	let w = h.contentWindow, k = h.contentDocument;
	w.trustedTypes.createPolicy('default', {createHTML: x => { h.remove(); return x; }});
	T('write gone', () => { k.write('x'); });
	done();
};
</script>
HTML
cat > "$work/doc-frame.want" <<'WANT'
TT frame parser = <p>1</p> (string)
TT frame unsafe = <p>1</p> (string)
TT frame write = THROW TypeError: Failed to execute 'write' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT plain write = <p>2</p> (string)
TT borrowed write = THROW TypeError: Failed to execute 'write' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT frame exec = false (boolean)
TT frame exec blank = THROW TypeError: Failed to execute 'execCommand' on 'Document': This document requires 'TrustedHTML' assignment. (string)
TT write gone = undefined (undefined)
TT violations = 0
TT DONE
WANT

# The server: each page with its policy headers.
: > "$work/port"
/usr/bin/python3 -I - "$work" 2>"$work/server.log" <<'PY' &
import http.server
import os
import sys

WORK = sys.argv[1]
HEADERS = {
    "/element.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/element-report.html": [("Content-Security-Policy-Report-Only", "require-trusted-types-for 'script'")],
    "/default.html": [("Content-Security-Policy", "require-trusted-types-for 'script'"), ("Content-Security-Policy-Report-Only", "require-trusted-types-for 'script'")],
    "/default-report.html": [("Content-Security-Policy-Report-Only", "require-trusted-types-for 'script'")],
    "/frame.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/hostile.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/words.html": [("Content-Security-Policy", "require-trusted-types-for")],
    "/words2.html": [("Content-Security-Policy", "require-trusted-types-for 'SCRIPT'")],
    "/words3.html": [("Content-Security-Policy", "require-trusted-types-for script 'other'")],
    "/words4.html": [("Content-Security-Policy", "Require-Trusted-Types-For 'other' 'script'; trusted-types a")],
    "/words5.html": [("Content-Security-Policy", "require-trusted-types-for 'none', require-trusted-types-for 'script'")],
    "/write.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/doc.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/doc-report.html": [("Content-Security-Policy-Report-Only", "require-trusted-types-for 'script'")],
    "/doc-default.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/doc-frame.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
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
        for header in HEADERS.get(path, []):
            self.send_header(*header)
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

for page in element element-report element-off default default-report frame hostile meta words words2 words3 words4 words5 write doc doc-report doc-off doc-default doc-frame; do
	log=$work/$page.log
	# Only a run with asynchronous loading fetches the src of a frame, and it prints the console without a prefix.
	if [ "$page" = frame ] || [ "$page" = doc-frame ]; then
		(cd "$work" && timeout 120 "$browser" --run --async --settle-ms=1500 "http://127.0.0.1:$port/$page.html" >"$log" 2>&1)
		grep '^TT ' "$log" > "$work/$page.got"
	else
		(cd "$work" && timeout 120 "$browser" --render --settle-ms=1500 --output="$page.ppm" --width=200 --height=200 "http://127.0.0.1:$port/$page.html" >/dev/null 2>"$log")
		grep '^console: TT ' "$log" | sed 's/^console: //' > "$work/$page.got"
	fi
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
