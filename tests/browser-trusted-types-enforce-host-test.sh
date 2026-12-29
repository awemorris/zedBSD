#!/bin/sh
# Checks on the Linux host that the Content-Security-Policy directive
# require-trusted-types-for 'script' keeps a plain string out of the sinks that
# make HTML (innerHTML, outerHTML, insertAdjacentHTML, setHTMLUnsafe, a shadow
# root's, createContextualFragment, document.write, DOMParser, parseHTMLUnsafe
# and execCommand's insertHTML), of code (eval, the Function constructors, a
# timer's string and a Worker's URL) and of the attributes and properties that
# take them (event handlers, srcdoc, a script's, an embed's and an object's
# URL, a script's text and javascript: URLs, and the text a script runs): trusted values, the default policy, report-only policies, a script-src
# beside it, a frame, meta and the directive's forms.  A local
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

cat > "$work/w.js" <<'JS'
postMessage(1)
JS

cat > "$work/code.html" <<'HTML'
<!DOCTYPE html><script src=head.js></script><script>
const t = trustedTypes, a = t.createPolicy('a', {createHTML: x => x, createScript: x => x, createScriptURL: x => x});
const c = s => a.createScript(s), wrong = a.createHTML('1');
T('eval', () => eval('1+1'));
T('eval indirect', () => (0, eval)('1+1'));
T('eval value', () => eval(c('1+1')));
T('eval indirect value', () => (0, eval)(c('1+2')));
T('eval wrong', () => eval(wrong) === wrong);
T('eval number', () => eval(4));
T('eval object', () => typeof eval({}));
T('Function', () => new Function('return 1')());
T('Function none', () => typeof new Function());
T('Function params', () => new Function('a', 'b', 'return a')(1));
T('Function value', () => new Function(c('return 3'))());
T('Function values', () => new Function(c('x'), c('return x'))(8));
T('Function mixed', () => new Function('x', c('return x'))(8));
T('Function mixed body', () => new Function(c('x'), 'return x')(8));
T('Function wrong', () => new Function(wrong)());
T('Generator', () => Object.getPrototypeOf(function* () {}).constructor('yield 1')().next().value);
T('Async', () => typeof Object.getPrototypeOf(async function () {}).constructor('return 1'));
T('constructor', () => (() => 1).constructor('return 9')());
T('setTimeout', () => typeof setTimeout('window.st1 = 1', 0));
T('setTimeout value', () => typeof setTimeout(c('window.st2 = 1'), 0));
T('setTimeout function', () => typeof setTimeout(() => { window.st3 = 1; }, 0));
T('setTimeout wrong', () => typeof setTimeout(wrong, 0));
T('setTimeout object', () => typeof setTimeout({toString() { return 'window.st4 = 1'; }}, 0));
T('setTimeout null', () => typeof setTimeout(null, 0));
T('setTimeout none', () => typeof setTimeout());
T('setInterval', () => typeof setInterval('window.st5 = 1', 1e6));
T('setInterval value', () => { let n = setInterval(c('window.st6 = 1; clearInterval(window.six)'), 1); window.six = n; return typeof n; });
T('Worker', () => typeof new Worker('w.js'));
T('Worker value', () => typeof new Worker(a.createScriptURL('w.js')));
T('Worker wrong', () => typeof new Worker(c('w.js')));
T('Worker none', () => typeof new Worker());
T('eval in function', () => { let q = 5; return eval(c('q+1')); });
T('Function toString', () => { let s = c('1'); return typeof eval(s); });
setTimeout(() => { P('timers', [window.st1, window.st2, window.st3, window.st4, window.st5, window.st6]); done(); }, 100);
</script>
HTML
cat > "$work/code.want" <<'WANT'
TT eval = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT eval indirect = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT eval value = 2 (number)
TT eval indirect value = 3 (number)
TT eval wrong = true (boolean)
TT eval number = 4 (number)
TT eval object = object (string)
TT Function = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT Function none = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT Function params = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT Function value = 3 (number)
TT Function values = 8 (number)
TT Function mixed = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT Function mixed body = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT Function wrong = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT Generator = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT Async = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT constructor = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT setTimeout = THROW TypeError: Failed to execute 'setTimeout' on 'Window': This document requires 'TrustedScript' assignment. (string)
TT setTimeout value = number (string)
TT setTimeout function = number (string)
TT setTimeout wrong = THROW TypeError: Failed to execute 'setTimeout' on 'Window': This document requires 'TrustedScript' assignment. (string)
TT setTimeout object = THROW TypeError: Failed to execute 'setTimeout' on 'Window': This document requires 'TrustedScript' assignment. (string)
TT setTimeout null = THROW TypeError: Failed to execute 'setTimeout' on 'Window': This document requires 'TrustedScript' assignment. (string)
TT setTimeout none = THROW TypeError: Failed to execute 'setTimeout' on 'Window': 1 argument required, but only 0 present. (string)
TT setInterval = THROW TypeError: Failed to execute 'setInterval' on 'Window': This document requires 'TrustedScript' assignment. (string)
TT setInterval value = number (string)
TT Worker = THROW TypeError: Failed to construct 'Worker': This document requires 'TrustedScriptURL' assignment. (string)
TT Worker value = object (string)
TT Worker wrong = THROW TypeError: Failed to construct 'Worker': This document requires 'TrustedScriptURL' assignment. (string)
TT Worker none = THROW TypeError: Failed to construct 'Worker': 1 argument required, but only 0 present. (string)
TT eval in function = 6 (number)
TT Function toString = number (string)
TT timers = [object Array],1,1,,,1
TT violations = 18
TT violation require-trusted-types-for|trusted-types-sink|eval|1+1|enforce
TT violation require-trusted-types-for|trusted-types-sink|eval|1+1|enforce
TT violation require-trusted-types-for|trusted-types-sink|Function|(~) {~return 1~})|enforce
TT violation require-trusted-types-for|trusted-types-sink|Function|(~) {~~})|enforce
TT violation require-trusted-types-for|trusted-types-sink|Function|(a,b~) {~return a~})|enforce
TT violation require-trusted-types-for|trusted-types-sink|Function|(x~) {~return x~})|enforce
TT violation require-trusted-types-for|trusted-types-sink|Function|(x~) {~return x~})|enforce
TT violation require-trusted-types-for|trusted-types-sink|Function|(~) {~1~})|enforce
TT violation require-trusted-types-for|trusted-types-sink|Function|(~) {~yield 1~})|enforce
TT violation require-trusted-types-for|trusted-types-sink|Function|(~) {~return 1~})|enforce
TT violation require-trusted-types-for|trusted-types-sink|Function|(~) {~return 9~})|enforce
TT violation require-trusted-types-for|trusted-types-sink|Window setTimeout|window.st1 = 1|enforce
TT violation require-trusted-types-for|trusted-types-sink|Window setTimeout|1|enforce
TT violation require-trusted-types-for|trusted-types-sink|Window setTimeout|window.st4 = 1|enforce
TT violation require-trusted-types-for|trusted-types-sink|Window setTimeout|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|Window setInterval|window.st5 = 1|enforce
TT violation require-trusted-types-for|trusted-types-sink|Worker constructor|w.js|enforce
TT violation require-trusted-types-for|trusted-types-sink|Worker constructor|w.js|enforce
TT DONE
WANT

cp "$work/code.html" "$work/code-report.html"
cat > "$work/code-report.want" <<'WANT'
TT eval = 2 (number)
TT eval indirect = 2 (number)
TT eval value = 2 (number)
TT eval indirect value = 3 (number)
TT eval wrong = true (boolean)
TT eval number = 4 (number)
TT eval object = object (string)
TT Function = 1 (number)
TT Function none = function (string)
TT Function params = 1 (number)
TT Function value = 3 (number)
TT Function values = 8 (number)
TT Function mixed = 8 (number)
TT Function mixed body = 8 (number)
TT Function wrong = undefined (undefined)
TT Generator = 1 (number)
TT Async = function (string)
TT constructor = 9 (number)
TT setTimeout = number (string)
TT setTimeout value = number (string)
TT setTimeout function = number (string)
TT setTimeout wrong = number (string)
TT setTimeout object = number (string)
TT setTimeout null = number (string)
TT setTimeout none = THROW TypeError: Failed to execute 'setTimeout' on 'Window': 1 argument required, but only 0 present. (string)
TT setInterval = number (string)
TT setInterval value = number (string)
TT Worker = object (string)
TT Worker value = object (string)
TT Worker wrong = object (string)
TT Worker none = THROW TypeError: Failed to construct 'Worker': 1 argument required, but only 0 present. (string)
TT eval in function = 6 (number)
TT Function toString = number (string)
TT timers = [object Array]1,1,1,1,,1
TT violations = 18
TT violation require-trusted-types-for|trusted-types-sink|eval|1+1|report
TT violation require-trusted-types-for|trusted-types-sink|eval|1+1|report
TT violation require-trusted-types-for|trusted-types-sink|Function|(~) {~return 1~})|report
TT violation require-trusted-types-for|trusted-types-sink|Function|(~) {~~})|report
TT violation require-trusted-types-for|trusted-types-sink|Function|(a,b~) {~return a~})|report
TT violation require-trusted-types-for|trusted-types-sink|Function|(x~) {~return x~})|report
TT violation require-trusted-types-for|trusted-types-sink|Function|(x~) {~return x~})|report
TT violation require-trusted-types-for|trusted-types-sink|Function|(~) {~1~})|report
TT violation require-trusted-types-for|trusted-types-sink|Function|(~) {~yield 1~})|report
TT violation require-trusted-types-for|trusted-types-sink|Function|(~) {~return 1~})|report
TT violation require-trusted-types-for|trusted-types-sink|Function|(~) {~return 9~})|report
TT violation require-trusted-types-for|trusted-types-sink|Window setTimeout|window.st1 = 1|report
TT violation require-trusted-types-for|trusted-types-sink|Window setTimeout|1|report
TT violation require-trusted-types-for|trusted-types-sink|Window setTimeout|window.st4 = 1|report
TT violation require-trusted-types-for|trusted-types-sink|Window setTimeout|null|report
TT violation require-trusted-types-for|trusted-types-sink|Window setInterval|window.st5 = 1|report
TT violation require-trusted-types-for|trusted-types-sink|Worker constructor|w.js|report
TT violation require-trusted-types-for|trusted-types-sink|Worker constructor|w.js|report
TT DONE
WANT

cp "$work/code.html" "$work/code-off.html"
cat > "$work/code-off.want" <<'WANT'
TT eval = 2 (number)
TT eval indirect = 2 (number)
TT eval value = 2 (number)
TT eval indirect value = 3 (number)
TT eval wrong = true (boolean)
TT eval number = 4 (number)
TT eval object = object (string)
TT Function = 1 (number)
TT Function none = function (string)
TT Function params = 1 (number)
TT Function value = 3 (number)
TT Function values = 8 (number)
TT Function mixed = 8 (number)
TT Function mixed body = 8 (number)
TT Function wrong = undefined (undefined)
TT Generator = 1 (number)
TT Async = function (string)
TT constructor = 9 (number)
TT setTimeout = number (string)
TT setTimeout value = number (string)
TT setTimeout function = number (string)
TT setTimeout wrong = number (string)
TT setTimeout object = number (string)
TT setTimeout null = number (string)
TT setTimeout none = THROW TypeError: Failed to execute 'setTimeout' on 'Window': 1 argument required, but only 0 present. (string)
TT setInterval = number (string)
TT setInterval value = number (string)
TT Worker = object (string)
TT Worker value = object (string)
TT Worker wrong = object (string)
TT Worker none = THROW TypeError: Failed to construct 'Worker': 1 argument required, but only 0 present. (string)
TT eval in function = 6 (number)
TT Function toString = number (string)
TT timers = [object Array]1,1,1,1,,1
TT violations = 0
TT DONE
WANT

cat > "$work/code-default.html" <<'HTML'
<!DOCTYPE html><script src=head.js></script><script>
const t = trustedTypes, a = t.createPolicy('a', {createScript: x => x});
t.createPolicy('default', {createScript: (x, y, z) => {
	P('called', [x, y, z]);
	if (x === 'null') return null;
	if (x === 'throw') throw new RangeError('mine');
	if (x.includes('change')) return x.replace('change', '1');
	return x;
}, createScriptURL: (x, y, z) => { P('called url', [x, y, z]); return x === 'no' ? null : 'w.js?' + x; }});
T('eval', () => eval('1+1'));
T('eval change', () => eval('change+1'));
T('eval null', () => eval('null'));
T('eval throw', () => eval('throw'));
T('eval value', () => eval(a.createScript('5')));
T('Function', () => new Function('return 1')());
T('Function change', () => new Function('return change')());
T('Function mixed', () => new Function('x', a.createScript('return x'))(8));
T('setTimeout', () => typeof setTimeout('window.st1 = change', 0));
T('setTimeout null', () => typeof setTimeout('null', 0));
T('setTimeout throw', () => typeof setTimeout('throw', 0));
T('Worker', () => typeof new Worker('x'));
T('Worker no', () => typeof new Worker('no'));
T('Reflect', () => Reflect.construct(Function, ['return 4'])());
T('eval direct scope', () => { let q = 5; return eval('q'); });
T('setTimeout args', () => { setTimeout('window.st2 = 5', 0, 1, 2); return 1; });
setTimeout(() => { P('timers', window.st1 + ' ' + window.st2); done(); }, 100);
</script>
HTML
cat > "$work/code-default.want" <<'WANT'
TT called = [object Array]1+1,TrustedScript,eval
TT eval = 2 (number)
TT called = [object Array]change+1,TrustedScript,eval
TT eval change = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT called = [object Array]null,TrustedScript,eval
TT eval null = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT called = [object Array]throw,TrustedScript,eval
TT eval throw = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT eval value = 5 (number)
TT called = [object Array](function anonymous(~) {~return 1~}),TrustedScript,Function
TT Function = 1 (number)
TT called = [object Array](function anonymous(~) {~return change~}),TrustedScript,Function
TT Function change = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT called = [object Array](function anonymous(x~) {~return x~}),TrustedScript,Function
TT Function mixed = 8 (number)
TT called = [object Array]window.st1 = change,TrustedScript,Window setTimeout
TT setTimeout = number (string)
TT called = [object Array]null,TrustedScript,Window setTimeout
TT setTimeout null = THROW TypeError: Failed to execute 'setTimeout' on 'Window': This document requires 'TrustedScript' assignment and the 'default' policy failed to execute. (string)
TT called = [object Array]throw,TrustedScript,Window setTimeout
TT setTimeout throw = THROW RangeError: mine (string)
TT called url = [object Array]x,TrustedScriptURL,Worker constructor
TT Worker = object (string)
TT called url = [object Array]no,TrustedScriptURL,Worker constructor
TT Worker no = THROW TypeError: Failed to construct 'Worker': This document requires 'TrustedScriptURL' assignment and the 'default' policy failed to execute. (string)
TT called = [object Array](function anonymous(~) {~return 4~}),TrustedScript,Function
TT Reflect = 4 (number)
TT called = [object Array]q,TrustedScript,eval
TT eval direct scope = 5 (number)
TT called = [object Array]window.st2 = 5,TrustedScript,Window setTimeout
TT setTimeout args = 1 (number)
TT timers = 1 5 (string)
TT violations = 3
TT violation require-trusted-types-for|trusted-types-sink|eval|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|Window setTimeout|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|Worker constructor|no|enforce
TT DONE
WANT

cp "$work/code-default.html" "$work/code-default-report.html"
cat > "$work/code-default-report.want" <<'WANT'
TT called = [object Array]1+1,TrustedScript,eval
TT eval = 2 (number)
TT called = [object Array]change+1,TrustedScript,eval
TT eval change = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT called = [object Array]null,TrustedScript,eval
TT eval null = null (object)
TT called = [object Array]throw,TrustedScript,eval
TT eval throw = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT eval value = 5 (number)
TT called = [object Array](function anonymous(~) {~return 1~}),TrustedScript,Function
TT Function = 1 (number)
TT called = [object Array](function anonymous(~) {~return change~}),TrustedScript,Function
TT Function change = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT called = [object Array](function anonymous(x~) {~return x~}),TrustedScript,Function
TT Function mixed = 8 (number)
TT called = [object Array]window.st1 = change,TrustedScript,Window setTimeout
TT setTimeout = number (string)
TT called = [object Array]null,TrustedScript,Window setTimeout
TT setTimeout null = number (string)
TT called = [object Array]throw,TrustedScript,Window setTimeout
TT setTimeout throw = THROW RangeError: mine (string)
TT called url = [object Array]x,TrustedScriptURL,Worker constructor
TT Worker = object (string)
TT called url = [object Array]no,TrustedScriptURL,Worker constructor
TT Worker no = object (string)
TT called = [object Array](function anonymous(~) {~return 4~}),TrustedScript,Function
TT Reflect = 4 (number)
TT called = [object Array]q,TrustedScript,eval
TT eval direct scope = 5 (number)
TT called = [object Array]window.st2 = 5,TrustedScript,Window setTimeout
TT setTimeout args = 1 (number)
TT timers = 1 5 (string)
TT violations = 3
TT violation require-trusted-types-for|trusted-types-sink|eval|null|report
TT violation require-trusted-types-for|trusted-types-sink|Window setTimeout|null|report
TT violation require-trusted-types-for|trusted-types-sink|Worker constructor|no|report
TT DONE
WANT

cat > "$work/code-eval.html" <<'HTML'
<!DOCTYPE html><script src=head.js></script><script>
const t = trustedTypes, a = t.createPolicy('a', {createScript: x => x});
function N(n, f) { try { P(n, f()); } catch (e) { P(n, 'THROW ' + e.name); } }
N('text', () => eval('1'));
N('value', () => eval(a.createScript('1')));
N('Function', () => new Function('return 1')());
N('timer value', () => typeof setTimeout(a.createScript('window.st = 1'), 0));
setTimeout(() => { P('timer', window.st); done(); }, 50);
</script>
HTML
cat > "$work/code-eval.want" <<'WANT'
TT text = THROW EvalError (string)
TT value = THROW EvalError (string)
TT Function = THROW EvalError (string)
TT timer value = number (string)
TT timer = undefined (undefined)
TT violations = 4
TT violation require-trusted-types-for|trusted-types-sink|eval|1|enforce
TT violation script-src|eval||enforce
TT violation require-trusted-types-for|trusted-types-sink|Function|(~) {~return 1~})|enforce
TT violation script-src|eval||enforce
TT DONE
WANT

cp "$work/code-eval.html" "$work/code-evalreport.html"
cat > "$work/code-evalreport.want" <<'WANT'
TT text = THROW EvalError (string)
TT value = THROW EvalError (string)
TT Function = THROW EvalError (string)
TT timer value = number (string)
TT timer = undefined (undefined)
TT violations = 6
TT violation require-trusted-types-for|trusted-types-sink|eval|1|report
TT violation script-src|eval||enforce
TT violation script-src|eval||enforce
TT violation require-trusted-types-for|trusted-types-sink|Function|(~) {~return 1~})|report
TT violation script-src|eval||enforce
TT violation script-src|eval||enforce
TT DONE
WANT

cat > "$work/code-frame.html" <<'HTML'
<!DOCTYPE html><iframe id=f src=plain.html></iframe><iframe id=g></iframe><iframe id=h></iframe><script src=head.js></script><script>
onload = () => {
	let F = f.contentWindow, G = g.contentWindow, H = h.contentWindow;
	T('plain eval', () => F.eval('1+1'));
	T('plain Function', () => F.Function('return 2')());
	T('blank eval', () => G.eval('1+1'));
	T('plain timer', () => typeof F.setTimeout('window.st = 7', 0));
	T('blank timer', () => G.setTimeout('window.st = 7', 0));
	H.trustedTypes.createPolicy('default', {createScript: x => { h.remove(); return x; }});
	let e = H.eval, s = H.setTimeout;
	T('gone eval', () => { try { return e('3') === 3; } catch (x) { return x.name; } });
	setTimeout(() => { P('timer', F.st); done(); }, 50);
};
</script>
HTML
cat > "$work/code-frame.want" <<'WANT'
TT plain eval = 2 (number)
TT plain Function = 2 (number)
TT blank eval = THROW EvalError: Evaluating a string as JavaScript violates this document's Trusted Type assignment requirements. (string)
TT plain timer = number (string)
TT blank timer = THROW TypeError: Failed to execute 'setTimeout' on 'Window': This document requires 'TrustedScript' assignment. (string)
TT gone eval = true (boolean)
TT timer = 7 (number)
TT violations = 0
TT DONE
WANT

cat > "$work/attr.html" <<'HTML'
<!DOCTYPE html><div id=d></div><script src=head.js></script><script>
const t = trustedTypes, a = t.createPolicy('a', {createHTML: x => x, createScript: x => x, createScriptURL: x => x});
const S = 'http://www.w3.org/2000/svg', X = 'http://www.w3.org/1999/xlink', H = 'http://www.w3.org/1999/xhtml', M = 'http://www.w3.org/1998/Math/MathML';
const h = a.createHTML('h'), s = a.createScript('s'), u = a.createScriptURL('u');
const E = (n, ns) => ns === undefined ? document.createElement(n) : document.createElementNS(ns, n);
const A = (e, n) => JSON.stringify(e.getAttribute(n));
const J = f => { try { f(); return 'ok'; } catch (e) { return e.name + ': ' + e.message; } };
function pair(n, make, attr, good, bad) {
	T(n + ' text', () => { let e = make(); return J(() => e.setAttribute(attr, 'x')) + ' ' + A(e, attr); });
	T(n + ' value', () => { let e = make(); return J(() => e.setAttribute(attr, good)) + ' ' + A(e, attr); });
	T(n + ' wrong', () => { let e = make(); return J(() => e.setAttribute(attr, bad)) + ' ' + A(e, attr); });
}
pair('iframe srcdoc', () => E('iframe'), 'srcdoc', h, u);
pair('iframe SRCDOC', () => E('iframe'), 'SrcDoc', h, u);
pair('script src', () => E('script'), 'src', u, h);
pair('embed src', () => E('embed'), 'src', u, h);
pair('object data', () => E('object'), 'data', u, h);
pair('object codebase', () => E('object'), 'codebase', u, h);
pair('div onclick', () => E('div'), 'onclick', s, h);
pair('svg script href', () => E('script', S), 'href', u, h);
pair('svg onload', () => E('svg', S), 'onload', s, h);
pair('math onclick', () => E('mi', M), 'onclick', s, h);
pair('other onclick', () => E('x', 'urn:x'), 'onclick', s, h);
pair('iframe src', () => E('iframe'), 'title', u, h);
pair('img src', () => E('img'), 'src', u, h);
pair('div onfoo', () => E('div'), 'onfoo', s, h);
pair('a href', () => E('a'), 'href', u, h);
T('null', () => { let e = E('iframe'); return J(() => e.setAttribute('srcdoc', null)); });
T('bad name', () => { let e = E('iframe'); return J(() => e.setAttribute('', 'x')); });
T('same text', () => { d.innerHTML = a.createHTML('<iframe srcdoc=q></iframe>'); return J(() => d.firstChild.setAttribute('srcdoc', 'q')); });
T('ns text', () => { let e = E('script'); return J(() => e.setAttributeNS(null, 'src', 'x')) + ' ' + J(() => e.setAttributeNS('', 'src', u)) + A(e, 'src'); });
T('ns other', () => { let e = E('script'); return J(() => e.setAttributeNS('urn:x', 'src', 'x')); });
T('ns xlink', () => { let e = E('script', S); return J(() => e.setAttributeNS(X, 'xlink:href', 'x')) + ' ' + J(() => e.setAttributeNS(X, 'xlink:href', u)); });
T('ns xlink html', () => { let e = E('script'); return J(() => e.setAttributeNS(X, 'xlink:href', 'x')); });
T('ns prefix', () => { let e = E('div'); return J(() => e.setAttributeNS('urn:x', 'p:onclick', 'x')); });
T('ns none onclick', () => { let e = E('div'); return J(() => e.setAttributeNS(null, 'onclick', 'x')); });
T('toggle', () => { let e = E('iframe'); return J(() => e.toggleAttribute('srcdoc')) + A(e, 'srcdoc') + J(() => e.toggleAttribute('srcdoc')) + J(() => E('div').toggleAttribute('onclick', true)); });
T('node', () => { let e = E('iframe'), n = document.createAttribute('srcdoc'); n.value = 'x'; return J(() => e.setAttributeNode(n)) + A(e, 'srcdoc') + (n.ownerElement === null); });
T('node ns', () => { let e = E('iframe'), n = document.createAttribute('srcdoc'); n.value = 'x'; return J(() => e.setAttributeNodeNS(n)); });
T('named item', () => { let e = E('iframe'), n = document.createAttribute('srcdoc'); n.value = 'x'; return J(() => e.attributes.setNamedItem(n)); });
T('named item ns', () => { let e = E('iframe'), n = document.createAttribute('srcdoc'); n.value = 'x'; return J(() => e.attributes.setNamedItemNS(n)); });
T('node plain', () => { let e = E('iframe'), n = document.createAttribute('title'); n.value = 'x'; return J(() => e.setAttributeNode(n)); });
T('node used', () => { let e = E('div'), f = E('iframe'); f.setAttribute('srcdoc', h); return J(() => E('iframe').setAttributeNode(f.getAttributeNode('srcdoc'))).split(':')[0]; });
function attrOf() { let e = E('iframe'); e.setAttribute('srcdoc', h); return e.getAttributeNode('srcdoc'); }
T('attr value', () => { let n = attrOf(); return J(() => { n.value = 'x'; }) + n.value; });
T('attr value trusted', () => { let n = attrOf(); return J(() => { n.value = a.createHTML('y'); }) + n.value; });
T('attr nodeValue', () => { let n = attrOf(); return J(() => { n.nodeValue = 'x'; }) + n.value; });
T('attr nodeValue trusted', () => { let n = attrOf(); return J(() => { n.nodeValue = a.createHTML('y'); }) + n.value; });
T('attr textContent', () => { let n = attrOf(); return J(() => { n.textContent = 'x'; }) + n.value; });
T('attr textContent trusted', () => { let n = attrOf(); return J(() => { n.textContent = a.createHTML('y'); }) + n.value; });
T('attr nodeValue null', () => { let n = attrOf(); return J(() => { n.nodeValue = null; }) + n.value; });
T('attr loose', () => { let n = document.createAttribute('srcdoc'); return J(() => { n.value = 'x'; }); });
function prop(n, make, name, good, bad) {
	T(n + ' prop text', () => { let e = make(); return J(() => { e[name] = 'x'; }) + ' ' + A(e, name.toLowerCase()); });
	T(n + ' prop value', () => { let e = make(); return J(() => { e[name] = good; }) + ' ' + A(e, name.toLowerCase()); });
	T(n + ' prop wrong', () => { let e = make(); return J(() => { e[name] = bad; }) + ' ' + A(e, name.toLowerCase()); });
}
prop('iframe srcdoc', () => E('iframe'), 'srcdoc', h, u);
prop('script src', () => E('script'), 'src', u, h);
prop('embed src', () => E('embed'), 'src', u, h);
prop('object data', () => E('object'), 'data', u, h);
prop('object codeBase', () => E('object'), 'codeBase', u, h);
prop('img src', () => E('img'), 'src', u, h);
T('onclick function', () => { let e = E('div'); return J(() => { e.onclick = () => 1; }); });
T('onclick text', () => { let e = E('div'); return J(() => { e.onclick = 'x'; }) + e.onclick; });
T('clone', () => { let e = E('iframe'); e.setAttribute('srcdoc', h); return A(e.cloneNode(), 'srcdoc'); });
T('remove', () => { let e = E('iframe'); e.setAttribute('srcdoc', h); e.removeAttribute('srcdoc'); return A(e, 'srcdoc'); });
T('dataset', () => { let e = E('div'); e.dataset.x = 'x'; e.className = 'c'; e.id = 'i'; return e.outerHTML; });
done();
</script>
HTML
cat > "$work/attr.want" <<'WANT'
TT iframe srcdoc text = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedHTML' assignment. null (string)
TT iframe srcdoc value = ok "h" (string)
TT iframe srcdoc wrong = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedHTML' assignment. null (string)
TT iframe SRCDOC text = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedHTML' assignment. null (string)
TT iframe SRCDOC value = ok "h" (string)
TT iframe SRCDOC wrong = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedHTML' assignment. null (string)
TT script src text = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScriptURL' assignment. null (string)
TT script src value = ok "u" (string)
TT script src wrong = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScriptURL' assignment. null (string)
TT embed src text = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScriptURL' assignment. null (string)
TT embed src value = ok "u" (string)
TT embed src wrong = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScriptURL' assignment. null (string)
TT object data text = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScriptURL' assignment. null (string)
TT object data value = ok "u" (string)
TT object data wrong = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScriptURL' assignment. null (string)
TT object codebase text = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScriptURL' assignment. null (string)
TT object codebase value = ok "u" (string)
TT object codebase wrong = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScriptURL' assignment. null (string)
TT div onclick text = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScript' assignment. null (string)
TT div onclick value = ok "s" (string)
TT div onclick wrong = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScript' assignment. null (string)
TT svg script href text = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScriptURL' assignment. null (string)
TT svg script href value = ok "u" (string)
TT svg script href wrong = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScriptURL' assignment. null (string)
TT svg onload text = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScript' assignment. null (string)
TT svg onload value = ok "s" (string)
TT svg onload wrong = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScript' assignment. null (string)
TT math onclick text = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScript' assignment. null (string)
TT math onclick value = ok "s" (string)
TT math onclick wrong = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedScript' assignment. null (string)
TT other onclick text = ok "x" (string)
TT other onclick value = ok "s" (string)
TT other onclick wrong = ok "h" (string)
TT iframe src text = ok "x" (string)
TT iframe src value = ok "u" (string)
TT iframe src wrong = ok "h" (string)
TT img src text = ok "x" (string)
TT img src value = ok "u" (string)
TT img src wrong = ok "h" (string)
TT div onfoo text = ok "x" (string)
TT div onfoo value = ok "s" (string)
TT div onfoo wrong = ok "h" (string)
TT a href text = ok "x" (string)
TT a href value = ok "u" (string)
TT a href wrong = ok "h" (string)
TT null = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT bad name = InvalidCharacterError: Failed to execute 'setAttribute' on 'Element': '' is not a valid attribute name. (string)
TT same text = TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT ns text = TypeError: Failed to execute 'setAttributeNS' on 'Element': This document requires 'TrustedScriptURL' assignment. ok"u" (string)
TT ns other = ok (string)
TT ns xlink = TypeError: Failed to execute 'setAttributeNS' on 'Element': This document requires 'TrustedScriptURL' assignment. ok (string)
TT ns xlink html = ok (string)
TT ns prefix = ok (string)
TT ns none onclick = TypeError: Failed to execute 'setAttributeNS' on 'Element': This document requires 'TrustedScript' assignment. (string)
TT toggle = ok""okok (string)
TT node = TypeError: Failed to execute 'setAttributeNode' on 'Element': This document requires 'TrustedHTML' assignment.nulltrue (string)
TT node ns = TypeError: Failed to execute 'setAttributeNodeNS' on 'Element': This document requires 'TrustedHTML' assignment. (string)
TT named item = TypeError: Failed to execute 'setNamedItem' on 'NamedNodeMap': This document requires 'TrustedHTML' assignment. (string)
TT named item ns = TypeError: Failed to execute 'setNamedItemNS' on 'NamedNodeMap': This document requires 'TrustedHTML' assignment. (string)
TT node plain = ok (string)
TT node used = TypeError (string)
TT attr value = TypeError: Failed to set the 'value' property on 'Attr': This document requires 'TrustedHTML' assignment.h (string)
TT attr value trusted = TypeError: Failed to set the 'value' property on 'Attr': This document requires 'TrustedHTML' assignment.h (string)
TT attr nodeValue = TypeError: Failed to set the 'nodeValue' property on 'Node': This document requires 'TrustedHTML' assignment.h (string)
TT attr nodeValue trusted = TypeError: Failed to set the 'nodeValue' property on 'Node': This document requires 'TrustedHTML' assignment.h (string)
TT attr textContent = TypeError: Failed to set the 'textContent' property on 'Node': This document requires 'TrustedHTML' assignment.h (string)
TT attr textContent trusted = TypeError: Failed to set the 'textContent' property on 'Node': This document requires 'TrustedHTML' assignment.h (string)
TT attr nodeValue null = TypeError: Failed to set the 'nodeValue' property on 'Node': This document requires 'TrustedHTML' assignment.h (string)
TT attr loose = ok (string)
TT iframe srcdoc prop text = TypeError: Failed to set the 'srcdoc' property on 'HTMLIFrameElement': This document requires 'TrustedHTML' assignment. null (string)
TT iframe srcdoc prop value = ok "h" (string)
TT iframe srcdoc prop wrong = TypeError: Failed to set the 'srcdoc' property on 'HTMLIFrameElement': This document requires 'TrustedHTML' assignment. null (string)
TT script src prop text = TypeError: Failed to set the 'src' property on 'HTMLScriptElement': This document requires 'TrustedScriptURL' assignment. null (string)
TT script src prop value = ok "u" (string)
TT script src prop wrong = TypeError: Failed to set the 'src' property on 'HTMLScriptElement': This document requires 'TrustedScriptURL' assignment. null (string)
TT embed src prop text = TypeError: Failed to set the 'src' property on 'HTMLEmbedElement': This document requires 'TrustedScriptURL' assignment. null (string)
TT embed src prop value = ok "u" (string)
TT embed src prop wrong = TypeError: Failed to set the 'src' property on 'HTMLEmbedElement': This document requires 'TrustedScriptURL' assignment. null (string)
TT object data prop text = TypeError: Failed to set the 'data' property on 'HTMLObjectElement': This document requires 'TrustedScriptURL' assignment. null (string)
TT object data prop value = ok "u" (string)
TT object data prop wrong = TypeError: Failed to set the 'data' property on 'HTMLObjectElement': This document requires 'TrustedScriptURL' assignment. null (string)
TT object codeBase prop text = TypeError: Failed to set the 'codeBase' property on 'HTMLObjectElement': This document requires 'TrustedScriptURL' assignment. null (string)
TT object codeBase prop value = ok "u" (string)
TT object codeBase prop wrong = TypeError: Failed to set the 'codeBase' property on 'HTMLObjectElement': This document requires 'TrustedScriptURL' assignment. null (string)
TT img src prop text = ok "x" (string)
TT img src prop value = ok "u" (string)
TT img src prop wrong = ok "h" (string)
TT onclick function = ok (string)
TT onclick text = oknull (string)
TT clone = "h" (string)
TT remove = null (string)
TT dataset = <div data-x="x" class="c" id="i"></div> (string)
TT violations = 47
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|u|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|u|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement src|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement src|h|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLEmbedElement src|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLEmbedElement src|h|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement data|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement data|h|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement codebase|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement codebase|h|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element onclick|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element onclick|h|enforce
TT violation require-trusted-types-for|trusted-types-sink|SVGScriptElement href|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|SVGScriptElement href|h|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element onload|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element onload|h|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element onclick|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element onclick|h|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|q|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement src|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|SVGScriptElement href|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element onclick|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|h|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|y|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|y|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|y|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc||enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|u|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement src|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement src|h|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLEmbedElement src|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLEmbedElement src|h|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement data|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement data|h|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement codeBase|x|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement codeBase|h|enforce
TT DONE
WANT

cp "$work/attr.html" "$work/attr-off.html"
cat > "$work/attr-off.want" <<'WANT'
TT iframe srcdoc text = ok "x" (string)
TT iframe srcdoc value = ok "h" (string)
TT iframe srcdoc wrong = ok "u" (string)
TT iframe SRCDOC text = ok "x" (string)
TT iframe SRCDOC value = ok "h" (string)
TT iframe SRCDOC wrong = ok "u" (string)
TT script src text = ok "x" (string)
TT script src value = ok "u" (string)
TT script src wrong = ok "h" (string)
TT embed src text = ok "x" (string)
TT embed src value = ok "u" (string)
TT embed src wrong = ok "h" (string)
TT object data text = ok "x" (string)
TT object data value = ok "u" (string)
TT object data wrong = ok "h" (string)
TT object codebase text = ok "x" (string)
TT object codebase value = ok "u" (string)
TT object codebase wrong = ok "h" (string)
TT div onclick text = ok "x" (string)
TT div onclick value = ok "s" (string)
TT div onclick wrong = ok "h" (string)
TT svg script href text = ok "x" (string)
TT svg script href value = ok "u" (string)
TT svg script href wrong = ok "h" (string)
TT svg onload text = ok "x" (string)
TT svg onload value = ok "s" (string)
TT svg onload wrong = ok "h" (string)
TT math onclick text = ok "x" (string)
TT math onclick value = ok "s" (string)
TT math onclick wrong = ok "h" (string)
TT other onclick text = ok "x" (string)
TT other onclick value = ok "s" (string)
TT other onclick wrong = ok "h" (string)
TT iframe src text = ok "x" (string)
TT iframe src value = ok "u" (string)
TT iframe src wrong = ok "h" (string)
TT img src text = ok "x" (string)
TT img src value = ok "u" (string)
TT img src wrong = ok "h" (string)
TT div onfoo text = ok "x" (string)
TT div onfoo value = ok "s" (string)
TT div onfoo wrong = ok "h" (string)
TT a href text = ok "x" (string)
TT a href value = ok "u" (string)
TT a href wrong = ok "h" (string)
TT null = ok (string)
TT bad name = InvalidCharacterError: Failed to execute 'setAttribute' on 'Element': '' is not a valid attribute name. (string)
TT same text = ok (string)
TT ns text = ok ok"u" (string)
TT ns other = ok (string)
TT ns xlink = ok ok (string)
TT ns xlink html = ok (string)
TT ns prefix = ok (string)
TT ns none onclick = ok (string)
TT toggle = ok""okok (string)
TT node = ok"x"false (string)
TT node ns = ok (string)
TT named item = ok (string)
TT named item ns = ok (string)
TT node plain = ok (string)
TT node used = InUseAttributeError (string)
TT attr value = okx (string)
TT attr value trusted = oky (string)
TT attr nodeValue = okx (string)
TT attr nodeValue trusted = oky (string)
TT attr textContent = okx (string)
TT attr textContent trusted = oky (string)
TT attr nodeValue null = ok (string)
TT attr loose = ok (string)
TT iframe srcdoc prop text = ok "x" (string)
TT iframe srcdoc prop value = ok "h" (string)
TT iframe srcdoc prop wrong = ok "u" (string)
TT script src prop text = ok "x" (string)
TT script src prop value = ok "u" (string)
TT script src prop wrong = ok "h" (string)
TT embed src prop text = ok "x" (string)
TT embed src prop value = ok "u" (string)
TT embed src prop wrong = ok "h" (string)
TT object data prop text = ok "x" (string)
TT object data prop value = ok "u" (string)
TT object data prop wrong = ok "h" (string)
TT object codeBase prop text = ok "x" (string)
TT object codeBase prop value = ok "u" (string)
TT object codeBase prop wrong = ok "h" (string)
TT img src prop text = ok "x" (string)
TT img src prop value = ok "u" (string)
TT img src prop wrong = ok "h" (string)
TT onclick function = ok (string)
TT onclick text = oknull (string)
TT clone = "h" (string)
TT remove = null (string)
TT dataset = <div data-x="x" class="c" id="i"></div> (string)
TT violations = 0
TT DONE
WANT

cp "$work/attr.html" "$work/attr-report.html"
cat > "$work/attr-report.want" <<'WANT'
TT iframe srcdoc text = ok "x" (string)
TT iframe srcdoc value = ok "h" (string)
TT iframe srcdoc wrong = ok "u" (string)
TT iframe SRCDOC text = ok "x" (string)
TT iframe SRCDOC value = ok "h" (string)
TT iframe SRCDOC wrong = ok "u" (string)
TT script src text = ok "x" (string)
TT script src value = ok "u" (string)
TT script src wrong = ok "h" (string)
TT embed src text = ok "x" (string)
TT embed src value = ok "u" (string)
TT embed src wrong = ok "h" (string)
TT object data text = ok "x" (string)
TT object data value = ok "u" (string)
TT object data wrong = ok "h" (string)
TT object codebase text = ok "x" (string)
TT object codebase value = ok "u" (string)
TT object codebase wrong = ok "h" (string)
TT div onclick text = ok "x" (string)
TT div onclick value = ok "s" (string)
TT div onclick wrong = ok "h" (string)
TT svg script href text = ok "x" (string)
TT svg script href value = ok "u" (string)
TT svg script href wrong = ok "h" (string)
TT svg onload text = ok "x" (string)
TT svg onload value = ok "s" (string)
TT svg onload wrong = ok "h" (string)
TT math onclick text = ok "x" (string)
TT math onclick value = ok "s" (string)
TT math onclick wrong = ok "h" (string)
TT other onclick text = ok "x" (string)
TT other onclick value = ok "s" (string)
TT other onclick wrong = ok "h" (string)
TT iframe src text = ok "x" (string)
TT iframe src value = ok "u" (string)
TT iframe src wrong = ok "h" (string)
TT img src text = ok "x" (string)
TT img src value = ok "u" (string)
TT img src wrong = ok "h" (string)
TT div onfoo text = ok "x" (string)
TT div onfoo value = ok "s" (string)
TT div onfoo wrong = ok "h" (string)
TT a href text = ok "x" (string)
TT a href value = ok "u" (string)
TT a href wrong = ok "h" (string)
TT null = ok (string)
TT bad name = InvalidCharacterError: Failed to execute 'setAttribute' on 'Element': '' is not a valid attribute name. (string)
TT same text = ok (string)
TT ns text = ok ok"u" (string)
TT ns other = ok (string)
TT ns xlink = ok ok (string)
TT ns xlink html = ok (string)
TT ns prefix = ok (string)
TT ns none onclick = ok (string)
TT toggle = ok""okok (string)
TT node = ok"x"false (string)
TT node ns = ok (string)
TT named item = ok (string)
TT named item ns = ok (string)
TT node plain = ok (string)
TT node used = InUseAttributeError (string)
TT attr value = okx (string)
TT attr value trusted = oky (string)
TT attr nodeValue = okx (string)
TT attr nodeValue trusted = oky (string)
TT attr textContent = okx (string)
TT attr textContent trusted = oky (string)
TT attr nodeValue null = ok (string)
TT attr loose = ok (string)
TT iframe srcdoc prop text = ok "x" (string)
TT iframe srcdoc prop value = ok "h" (string)
TT iframe srcdoc prop wrong = ok "u" (string)
TT script src prop text = ok "x" (string)
TT script src prop value = ok "u" (string)
TT script src prop wrong = ok "h" (string)
TT embed src prop text = ok "x" (string)
TT embed src prop value = ok "u" (string)
TT embed src prop wrong = ok "h" (string)
TT object data prop text = ok "x" (string)
TT object data prop value = ok "u" (string)
TT object data prop wrong = ok "h" (string)
TT object codeBase prop text = ok "x" (string)
TT object codeBase prop value = ok "u" (string)
TT object codeBase prop wrong = ok "h" (string)
TT img src prop text = ok "x" (string)
TT img src prop value = ok "u" (string)
TT img src prop wrong = ok "h" (string)
TT onclick function = ok (string)
TT onclick text = oknull (string)
TT clone = "h" (string)
TT remove = null (string)
TT dataset = <div data-x="x" class="c" id="i"></div> (string)
TT violations = 47
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|u|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|u|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement src|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement src|h|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLEmbedElement src|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLEmbedElement src|h|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement data|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement data|h|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement codebase|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement codebase|h|report
TT violation require-trusted-types-for|trusted-types-sink|Element onclick|x|report
TT violation require-trusted-types-for|trusted-types-sink|Element onclick|h|report
TT violation require-trusted-types-for|trusted-types-sink|SVGScriptElement href|x|report
TT violation require-trusted-types-for|trusted-types-sink|SVGScriptElement href|h|report
TT violation require-trusted-types-for|trusted-types-sink|Element onload|x|report
TT violation require-trusted-types-for|trusted-types-sink|Element onload|h|report
TT violation require-trusted-types-for|trusted-types-sink|Element onclick|x|report
TT violation require-trusted-types-for|trusted-types-sink|Element onclick|h|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|null|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|q|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement src|x|report
TT violation require-trusted-types-for|trusted-types-sink|SVGScriptElement href|x|report
TT violation require-trusted-types-for|trusted-types-sink|Element onclick|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|h|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|y|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|y|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|y|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc||report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|u|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement src|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement src|h|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLEmbedElement src|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLEmbedElement src|h|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement data|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement data|h|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement codeBase|x|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLObjectElement codeBase|h|report
TT DONE
WANT

cat > "$work/attr-default.html" <<'HTML'
<!DOCTYPE html><div id=d></div><script src=head.js></script><script>
const t = trustedTypes;
let act = null;
function call(x, y, z) { P('called', [x, y, z]); if (act) { let g = act; act = null; g(); } if (x === 'null') return null; return x.toUpperCase(); }
const E = (n, ns) => ns ? document.createElementNS(ns, n) : document.createElement(n);
const S = 'http://www.w3.org/2000/svg';
t.createPolicy('default', {createHTML: call, createScript: call, createScriptURL: call});
T('set', () => { let e = E('iframe'); e.setAttribute('srcdoc', 'q'); return e.getAttribute('srcdoc'); });
T('set case', () => { let e = E('iframe'); e.setAttribute('SRCDOC', 'q'); return e.getAttribute('srcdoc'); });
T('set null', () => { let e = E('iframe'); e.setAttribute('srcdoc', 'null'); });
T('ns', () => { let e = E('script'); e.setAttributeNS(null, 'src', 'q'); return e.getAttribute('src'); });
T('ns null', () => { let e = E('script'); e.setAttributeNS(null, 'src', 'null'); });
T('xlink', () => { let e = E('script', S); e.setAttributeNS('http://www.w3.org/1999/xlink', 'xlink:href', 'q'); return e.getAttribute('xlink:href'); });
T('onclick', () => { let e = E('div'); e.setAttribute('onclick', 'q'); return e.getAttribute('onclick'); });
T('toggle', () => { let e = E('iframe'); e.toggleAttribute('srcdoc'); return e.getAttribute('srcdoc'); });
T('node', () => { let e = E('iframe'), n = document.createAttribute('srcdoc'); n.value = 'q'; e.setAttributeNode(n); return e.getAttribute('srcdoc') + n.value; });
T('named', () => { let e = E('iframe'), n = document.createAttribute('srcdoc'); n.value = 'q'; e.attributes.setNamedItem(n); return e.getAttribute('srcdoc') + n.value; });
T('node null', () => { let e = E('iframe'), n = document.createAttribute('srcdoc'); n.value = 'null'; e.setAttributeNode(n); });
function attrOf() { let e = E('iframe'); e.setAttribute('srcdoc', 'z'); return e.getAttributeNode('srcdoc'); }
T('value', () => { let n = attrOf(); n.value = 'q'; return n.value; });
T('value null', () => { let n = attrOf(); n.value = 'null'; });
T('nodeValue', () => { let n = attrOf(); n.nodeValue = 'q'; return n.value; });
T('nodeValue null', () => { let n = attrOf(); n.nodeValue = 'null'; });
T('textContent', () => { let n = attrOf(); n.textContent = 'q'; return n.value; });
T('textContent null', () => { let n = attrOf(); n.textContent = 'null'; });
T('srcdoc', () => { let e = E('iframe'); e.srcdoc = 'q'; return e.getAttribute('srcdoc'); });
T('srcdoc null', () => { let e = E('iframe'); e.srcdoc = 'null'; });
T('script src', () => { let e = E('script'); e.src = 'q'; return e.getAttribute('src'); });
T('embed src', () => { let e = E('embed'); e.src = 'q'; return e.getAttribute('src'); });
T('object data', () => { let e = E('object'); e.data = 'q'; return e.getAttribute('data'); });
T('object codeBase', () => { let e = E('object'); e.codeBase = 'q'; return e.getAttribute('codebase'); });
T('moved', () => { let r = 'ok', e = E('iframe'), n = document.createAttribute('srcdoc'); n.value = 'q'; act = () => { E('iframe').setAttributeNode(n); }; try { e.setAttributeNode(n); } catch (x) { r = x.name; } return r; });
T('gone', () => { let n = attrOf(), e = n.ownerElement; act = () => { e.removeAttribute('srcdoc'); }; n.value = 'q'; return n.value + e.getAttribute('srcdoc'); });
T('nested', () => { let e = E('iframe'); act = () => { e.setAttribute('srcdoc', 'in'); }; e.setAttribute('srcdoc', 'out'); return e.getAttribute('srcdoc'); });
T('observed', () => { let e = E('iframe'), o = new MutationObserver(() => 1); o.observe(e, {attributes: true, attributeOldValue: true}); act = () => { e.setAttribute('srcdoc', 'in'); }; e.setAttribute('srcdoc', 'out'); return o.takeRecords().map(r => r.oldValue).join(); });
done();
</script>
HTML
cat > "$work/attr-default.want" <<'WANT'
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT set = Q (string)
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT set case = Q (string)
TT called = [object Array]null,TrustedHTML,HTMLIFrameElement srcdoc
TT set null = THROW TypeError: Failed to execute 'setAttribute' on 'Element': This document requires 'TrustedHTML' assignment and the 'default' policy failed to execute. (string)
TT called = [object Array]q,TrustedScriptURL,HTMLScriptElement src
TT ns = Q (string)
TT called = [object Array]null,TrustedScriptURL,HTMLScriptElement src
TT ns null = THROW TypeError: Failed to execute 'setAttributeNS' on 'Element': This document requires 'TrustedScriptURL' assignment and the 'default' policy failed to execute. (string)
TT called = [object Array]q,TrustedScriptURL,SVGScriptElement href
TT xlink = Q (string)
TT called = [object Array]q,TrustedScript,Element onclick
TT onclick = Q (string)
TT toggle =  (string)
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT node = QQ (string)
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT named = QQ (string)
TT called = [object Array]null,TrustedHTML,HTMLIFrameElement srcdoc
TT node null = THROW TypeError: Failed to execute 'setAttributeNode' on 'Element': This document requires 'TrustedHTML' assignment and the 'default' policy failed to execute. (string)
TT called = [object Array]z,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT value = Q (string)
TT called = [object Array]z,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]null,TrustedHTML,HTMLIFrameElement srcdoc
TT value null = THROW TypeError: Failed to set the 'value' property on 'Attr': This document requires 'TrustedHTML' assignment and the 'default' policy failed to execute. (string)
TT called = [object Array]z,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT nodeValue = Q (string)
TT called = [object Array]z,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]null,TrustedHTML,HTMLIFrameElement srcdoc
TT nodeValue null = THROW TypeError: Failed to set the 'nodeValue' property on 'Node': This document requires 'TrustedHTML' assignment and the 'default' policy failed to execute. (string)
TT called = [object Array]z,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT textContent = Q (string)
TT called = [object Array]z,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]null,TrustedHTML,HTMLIFrameElement srcdoc
TT textContent null = THROW TypeError: Failed to set the 'textContent' property on 'Node': This document requires 'TrustedHTML' assignment and the 'default' policy failed to execute. (string)
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT srcdoc = Q (string)
TT called = [object Array]null,TrustedHTML,HTMLIFrameElement srcdoc
TT srcdoc null = THROW TypeError: Failed to set the 'srcdoc' property on 'HTMLIFrameElement': This document requires 'TrustedHTML' assignment and the 'default' policy failed to execute. (string)
TT called = [object Array]q,TrustedScriptURL,HTMLScriptElement src
TT script src = Q (string)
TT called = [object Array]q,TrustedScriptURL,HTMLEmbedElement src
TT embed src = Q (string)
TT called = [object Array]q,TrustedScriptURL,HTMLObjectElement data
TT object data = Q (string)
TT called = [object Array]q,TrustedScriptURL,HTMLObjectElement codeBase
TT object codeBase = Q (string)
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT moved = InUseAttributeError (string)
TT called = [object Array]z,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT gone = Qnull (string)
TT called = [object Array]out,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]in,TrustedHTML,HTMLIFrameElement srcdoc
TT nested = OUT (string)
TT called = [object Array]out,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]in,TrustedHTML,HTMLIFrameElement srcdoc
TT observed = ,IN (string)
TT violations = 7
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement src|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|null|enforce
TT DONE
WANT

cp "$work/attr-default.html" "$work/attr-default-report.html"
cat > "$work/attr-default-report.want" <<'WANT'
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT set = Q (string)
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT set case = Q (string)
TT called = [object Array]null,TrustedHTML,HTMLIFrameElement srcdoc
TT set null = undefined (undefined)
TT called = [object Array]q,TrustedScriptURL,HTMLScriptElement src
TT ns = Q (string)
TT called = [object Array]null,TrustedScriptURL,HTMLScriptElement src
TT ns null = undefined (undefined)
TT called = [object Array]q,TrustedScriptURL,SVGScriptElement href
TT xlink = Q (string)
TT called = [object Array]q,TrustedScript,Element onclick
TT onclick = Q (string)
TT toggle =  (string)
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT node = QQ (string)
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT named = QQ (string)
TT called = [object Array]null,TrustedHTML,HTMLIFrameElement srcdoc
TT node null = undefined (undefined)
TT called = [object Array]z,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT value = Q (string)
TT called = [object Array]z,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]null,TrustedHTML,HTMLIFrameElement srcdoc
TT value null = undefined (undefined)
TT called = [object Array]z,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT nodeValue = Q (string)
TT called = [object Array]z,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]null,TrustedHTML,HTMLIFrameElement srcdoc
TT nodeValue null = undefined (undefined)
TT called = [object Array]z,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT textContent = Q (string)
TT called = [object Array]z,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]null,TrustedHTML,HTMLIFrameElement srcdoc
TT textContent null = undefined (undefined)
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT srcdoc = Q (string)
TT called = [object Array]null,TrustedHTML,HTMLIFrameElement srcdoc
TT srcdoc null = undefined (undefined)
TT called = [object Array]q,TrustedScriptURL,HTMLScriptElement src
TT script src = Q (string)
TT called = [object Array]q,TrustedScriptURL,HTMLEmbedElement src
TT embed src = Q (string)
TT called = [object Array]q,TrustedScriptURL,HTMLObjectElement data
TT object data = Q (string)
TT called = [object Array]q,TrustedScriptURL,HTMLObjectElement codeBase
TT object codeBase = Q (string)
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT moved = InUseAttributeError (string)
TT called = [object Array]z,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]q,TrustedHTML,HTMLIFrameElement srcdoc
TT gone = Qnull (string)
TT called = [object Array]out,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]in,TrustedHTML,HTMLIFrameElement srcdoc
TT nested = OUT (string)
TT called = [object Array]out,TrustedHTML,HTMLIFrameElement srcdoc
TT called = [object Array]in,TrustedHTML,HTMLIFrameElement srcdoc
TT observed = ,IN (string)
TT violations = 7
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|null|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement src|null|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|null|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|null|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|null|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|null|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLIFrameElement srcdoc|null|report
TT DONE
WANT

cat > "$work/set.html" <<'HTML'
<!DOCTYPE html><div id=d></div><script src=head.js></script><script>
const t = trustedTypes, a = t.createPolicy('a', {createHTML: x => x, createScript: x => x});
const J = f => { try { f(); return 'ok'; } catch (e) { return e.name + ': ' + e.message; } };
const S = 'http://www.w3.org/2000/svg', D = (C, n) => Object.getOwnPropertyDescriptor(C.prototype, n).set;
const N = s => ' ' + s.childNodes.length + ' ' + JSON.stringify(s.text === undefined ? s.textContent : s.text);
for (const p of ['text', 'textContent', 'innerText']) {
  const go = (n, v) => T(p + ' ' + n, () => { let s = document.createElement('script'); s.append('old'); return J(() => { s[p] = v; }) + N(s); });
  go('string', 'x1');
  go('value', a.createScript('x2'));
  go('other value', a.createHTML('x3'));
  go('null', null);
  go('undefined', undefined);
  go('empty', '');
  go('empty value', a.createScript(''));
  go('object', { toString() { return 'x4'; } });
  go('throwing', { toString() { throw new RangeError('mine'); } });
}
T('inner lines', () => { let s = document.createElement('script'); return J(() => { s.innerText = a.createScript('1\n2'); }) + N(s); });
T('svg textContent', () => { let s = document.createElementNS(S, 'script'); return J(() => { s.textContent = 'y'; }) + N(s); });
T('unknown textContent', () => { let s = document.createElementNS('urn:x', 'script'); return J(() => { s.textContent = 'y'; }) + N(s); });
T('style textContent', () => { let s = document.createElement('style'); return J(() => { s.textContent = 'y'; }) + N(s); });
T('nodeValue', () => { let s = document.createElement('script'); s.append('y'); return J(() => { s.nodeValue = 'z'; s.firstChild.nodeValue = 'z'; s.firstChild.textContent = 'w'; }) + N(s); });
T('text of a div', () => J(() => D(HTMLScriptElement, 'text').call(d, 'x')));
T('another document', () => { let s = document.implementation.createHTMLDocument('').createElement('script'); return J(() => { s.text = 'y'; }) + N(s); });
T('replaceChildren', () => { let s = document.createElement('script'); return J(() => s.replaceChildren('y')) + N(s); });
done();
</script>
HTML
cat > "$work/set.want" <<'WANT'
TT text string = TypeError: Failed to set the 'text' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT text value = ok 1 "x2" (string)
TT text other value = TypeError: Failed to set the 'text' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT text null = TypeError: Failed to set the 'text' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT text undefined = TypeError: Failed to set the 'text' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT text empty = TypeError: Failed to set the 'text' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT text empty value = ok 0 "" (string)
TT text object = TypeError: Failed to set the 'text' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT text throwing = RangeError: mine 1 "old" (string)
TT textContent string = TypeError: Failed to set the 'textContent' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT textContent value = ok 1 "x2" (string)
TT textContent other value = TypeError: Failed to set the 'textContent' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT textContent null = TypeError: Failed to set the 'textContent' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT textContent undefined = TypeError: Failed to set the 'textContent' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT textContent empty = TypeError: Failed to set the 'textContent' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT textContent empty value = ok 0 "" (string)
TT textContent object = TypeError: Failed to set the 'textContent' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT textContent throwing = RangeError: mine 1 "old" (string)
TT innerText string = TypeError: Failed to set the 'innerText' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT innerText value = ok 1 "x2" (string)
TT innerText other value = TypeError: Failed to set the 'innerText' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT innerText null = TypeError: Failed to set the 'innerText' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT innerText undefined = TypeError: Failed to set the 'innerText' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT innerText empty = TypeError: Failed to set the 'innerText' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT innerText empty value = ok 0 "" (string)
TT innerText object = TypeError: Failed to set the 'innerText' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 1 "old" (string)
TT innerText throwing = RangeError: mine 1 "old" (string)
TT inner lines = ok 3 "12" (string)
TT svg textContent = ok 1 "y" (string)
TT unknown textContent = ok 1 "y" (string)
TT style textContent = ok 1 "y" (string)
TT nodeValue = ok 1 "w" (string)
TT text of a div = TypeError: Illegal invocation (string)
TT another document = TypeError: Failed to set the 'text' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 0 "" (string)
TT replaceChildren = ok 1 "y" (string)
TT violations = 19
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|x1|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|x3|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|undefined|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text||enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|x4|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent|x1|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent|x3|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent||enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent||enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent||enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent|x4|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement innerText|x1|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement innerText|x3|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement innerText||enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement innerText|undefined|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement innerText||enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement innerText|x4|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|y|enforce
TT DONE
WANT

cp "$work/set.html" "$work/set-off.html"
cat > "$work/set-off.want" <<'WANT'
TT text string = ok 1 "x1" (string)
TT text value = ok 1 "x2" (string)
TT text other value = ok 1 "x3" (string)
TT text null = ok 1 "null" (string)
TT text undefined = ok 1 "undefined" (string)
TT text empty = ok 0 "" (string)
TT text empty value = ok 0 "" (string)
TT text object = ok 1 "x4" (string)
TT text throwing = RangeError: mine 1 "old" (string)
TT textContent string = ok 1 "x1" (string)
TT textContent value = ok 1 "x2" (string)
TT textContent other value = ok 1 "x3" (string)
TT textContent null = ok 0 "" (string)
TT textContent undefined = ok 0 "" (string)
TT textContent empty = ok 0 "" (string)
TT textContent empty value = ok 0 "" (string)
TT textContent object = ok 1 "x4" (string)
TT textContent throwing = RangeError: mine 1 "old" (string)
TT innerText string = ok 1 "x1" (string)
TT innerText value = ok 1 "x2" (string)
TT innerText other value = ok 1 "x3" (string)
TT innerText null = ok 0 "" (string)
TT innerText undefined = ok 1 "undefined" (string)
TT innerText empty = ok 0 "" (string)
TT innerText empty value = ok 0 "" (string)
TT innerText object = ok 1 "x4" (string)
TT innerText throwing = RangeError: mine 1 "old" (string)
TT inner lines = ok 3 "12" (string)
TT svg textContent = ok 1 "y" (string)
TT unknown textContent = ok 1 "y" (string)
TT style textContent = ok 1 "y" (string)
TT nodeValue = ok 1 "w" (string)
TT text of a div = TypeError: Illegal invocation (string)
TT another document = ok 1 "y" (string)
TT replaceChildren = ok 1 "y" (string)
TT violations = 0
TT DONE
WANT

cp "$work/set.html" "$work/set-report.html"
cat > "$work/set-report.want" <<'WANT'
TT text string = ok 1 "x1" (string)
TT text value = ok 1 "x2" (string)
TT text other value = ok 1 "x3" (string)
TT text null = ok 1 "null" (string)
TT text undefined = ok 1 "undefined" (string)
TT text empty = ok 0 "" (string)
TT text empty value = ok 0 "" (string)
TT text object = ok 1 "x4" (string)
TT text throwing = RangeError: mine 1 "old" (string)
TT textContent string = ok 1 "x1" (string)
TT textContent value = ok 1 "x2" (string)
TT textContent other value = ok 1 "x3" (string)
TT textContent null = ok 0 "" (string)
TT textContent undefined = ok 0 "" (string)
TT textContent empty = ok 0 "" (string)
TT textContent empty value = ok 0 "" (string)
TT textContent object = ok 1 "x4" (string)
TT textContent throwing = RangeError: mine 1 "old" (string)
TT innerText string = ok 1 "x1" (string)
TT innerText value = ok 1 "x2" (string)
TT innerText other value = ok 1 "x3" (string)
TT innerText null = ok 0 "" (string)
TT innerText undefined = ok 1 "undefined" (string)
TT innerText empty = ok 0 "" (string)
TT innerText empty value = ok 0 "" (string)
TT innerText object = ok 1 "x4" (string)
TT innerText throwing = RangeError: mine 1 "old" (string)
TT inner lines = ok 3 "12" (string)
TT svg textContent = ok 1 "y" (string)
TT unknown textContent = ok 1 "y" (string)
TT style textContent = ok 1 "y" (string)
TT nodeValue = ok 1 "w" (string)
TT text of a div = TypeError: Illegal invocation (string)
TT another document = ok 1 "y" (string)
TT replaceChildren = ok 1 "y" (string)
TT violations = 19
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|x1|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|x3|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|null|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|undefined|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text||report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|x4|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent|x1|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent|x3|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent||report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent||report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent||report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent|x4|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement innerText|x1|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement innerText|x3|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement innerText||report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement innerText|undefined|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement innerText||report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement innerText|x4|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|y|report
TT DONE
WANT

cat > "$work/set-default.html" <<'HTML'
<!DOCTYPE html><div id=d></div><script src=head.js></script><script>
let act = null;
trustedTypes.createPolicy('default', {createHTML: x => x, createScript: (x, y, z) => { P('called', [x, y, z]); if (act) { let g = act; act = null; g(); } if (x.includes('null')) return null; if (x.includes('throw')) throw new RangeError('mine'); return x + '!'; }});
const J = f => { try { f(); return 'ok'; } catch (e) { return e.name + ': ' + e.message; } };
const N = s => ' ' + s.childNodes.length + ' ' + JSON.stringify(s.text);
for (const p of ['text', 'textContent', 'innerText']) {
  const go = (n, v, f) => T(p + ' ' + n, () => { let s = document.createElement('script'); s.append('old'); document.createElement('div').append(s); if (f) act = () => f(s); return J(() => { s[p] = v; }) + N(s); });
  go('string', 'x');
  go('null', null);
  go('refused', 'null');
  go('thrown', 'throw');
  go('lines', '1\n2');
  go('taken out', 'x', s => s.remove());
  go('emptied', 'x', s => s.replaceChildren());
  go('set inside', 'x', s => { s[p] = 'y'; });
}
T('frame gone', () => { let f = document.createElement('iframe'); d.append(f); let w = f.contentWindow, s = w.document.createElement('script'); w.trustedTypes.createPolicy('default', {createScript: x => { f.remove(); return x; }}); return J(() => { s.text = 'x'; }) + N(s); });
done();
</script>
HTML
cat > "$work/set-default.want" <<'WANT'
TT called = [object Array]x,TrustedScript,HTMLScriptElement text
TT text string = ok 1 "x!" (string)
TT called = [object Array]null,TrustedScript,HTMLScriptElement text
TT text null = TypeError: Failed to set the 'text' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment and the 'default' policy failed to execute. 1 "old" (string)
TT called = [object Array]null,TrustedScript,HTMLScriptElement text
TT text refused = TypeError: Failed to set the 'text' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment and the 'default' policy failed to execute. 1 "old" (string)
TT called = [object Array]throw,TrustedScript,HTMLScriptElement text
TT text thrown = RangeError: mine 1 "old" (string)
TT called = [object Array]1~2,TrustedScript,HTMLScriptElement text
TT text lines = ok 1 "1\n2!" (string)
TT called = [object Array]x,TrustedScript,HTMLScriptElement text
TT text taken out = ok 1 "x!" (string)
TT called = [object Array]x,TrustedScript,HTMLScriptElement text
TT text emptied = ok 1 "x!" (string)
TT called = [object Array]x,TrustedScript,HTMLScriptElement text
TT called = [object Array]y,TrustedScript,HTMLScriptElement text
TT text set inside = ok 1 "x!" (string)
TT called = [object Array]x,TrustedScript,HTMLScriptElement textContent
TT textContent string = ok 1 "x!" (string)
TT called = [object Array],TrustedScript,HTMLScriptElement textContent
TT textContent null = ok 1 "!" (string)
TT called = [object Array]null,TrustedScript,HTMLScriptElement textContent
TT textContent refused = TypeError: Failed to set the 'textContent' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment and the 'default' policy failed to execute. 1 "old" (string)
TT called = [object Array]throw,TrustedScript,HTMLScriptElement textContent
TT textContent thrown = RangeError: mine 1 "old" (string)
TT called = [object Array]1~2,TrustedScript,HTMLScriptElement textContent
TT textContent lines = ok 1 "1\n2!" (string)
TT called = [object Array]x,TrustedScript,HTMLScriptElement textContent
TT textContent taken out = ok 1 "x!" (string)
TT called = [object Array]x,TrustedScript,HTMLScriptElement textContent
TT textContent emptied = ok 1 "x!" (string)
TT called = [object Array]x,TrustedScript,HTMLScriptElement textContent
TT called = [object Array]y,TrustedScript,HTMLScriptElement textContent
TT textContent set inside = ok 1 "x!" (string)
TT called = [object Array]x,TrustedScript,HTMLScriptElement innerText
TT innerText string = ok 1 "x!" (string)
TT called = [object Array],TrustedScript,HTMLScriptElement innerText
TT innerText null = ok 1 "!" (string)
TT called = [object Array]null,TrustedScript,HTMLScriptElement innerText
TT innerText refused = TypeError: Failed to set the 'innerText' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment and the 'default' policy failed to execute. 1 "old" (string)
TT called = [object Array]throw,TrustedScript,HTMLScriptElement innerText
TT innerText thrown = RangeError: mine 1 "old" (string)
TT called = [object Array]1~2,TrustedScript,HTMLScriptElement innerText
TT innerText lines = ok 3 "12!" (string)
TT called = [object Array]x,TrustedScript,HTMLScriptElement innerText
TT innerText taken out = ok 1 "x!" (string)
TT called = [object Array]x,TrustedScript,HTMLScriptElement innerText
TT innerText emptied = ok 1 "x!" (string)
TT called = [object Array]x,TrustedScript,HTMLScriptElement innerText
TT called = [object Array]y,TrustedScript,HTMLScriptElement innerText
TT innerText set inside = ok 1 "x!" (string)
TT frame gone = ok 1 "x" (string)
TT violations = 4
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent|null|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement innerText|null|enforce
TT DONE
WANT

cat > "$work/url.html" <<'HTML'
<!DOCTYPE html><div id=d></div><iframe name=n id=fr></iframe><script src=head.js></script><script>
window.ran = [];
const t = trustedTypes, a = t.createPolicy('a', {createScriptURL: x => x});
const J = f => { try { f(); return 'ok'; } catch (e) { return e.name + ': ' + e.message; } };
const U = n => 'javascript:void parent.ran.push("' + n + '")';
T('location', () => J(() => { location.href = U('location'); }));
T('assign', () => J(() => { location.assign(U('assign')); }));
T('click', () => J(() => { let e = document.createElement('a'); e.href = U('click'); d.append(e); e.click(); }));
T('target', () => J(() => { let e = document.createElement('a'); e.href = U('target'); e.target = 'n'; d.append(e); e.click(); }));
T('frame src', () => J(() => { let e = document.createElement('iframe'); e.src = U('frame src'); d.append(e); }));
T('frame set', () => J(() => { fr.src = U('frame set'); }));
T('form', () => J(() => { let e = document.createElement('form'); e.action = U('form'); d.append(e); e.submit(); }));
setTimeout(() => { T('ran', () => ran.sort().join()); done(); }, 300);
</script>
HTML
cat > "$work/url.want" <<'WANT'
TT location = ok (string)
TT assign = ok (string)
TT click = ok (string)
TT target = ok (string)
TT frame src = ok (string)
TT frame set = ok (string)
TT form = ok (string)
TT ran =  (string)
TT violations = 4
TT violation require-trusted-types-for|trusted-types-sink|Location href|void parent.ran.push("location")|enforce
TT violation require-trusted-types-for|trusted-types-sink|Location href|void parent.ran.push("assign")|enforce
TT violation require-trusted-types-for|trusted-types-sink|Location href|void parent.ran.push("click")|enforce
TT violation require-trusted-types-for|trusted-types-sink|Location href|void parent.ran.push("form")|enforce
TT DONE
WANT

cp "$work/url.html" "$work/url-off.html"
cat > "$work/url-off.want" <<'WANT'
TT location = ok (string)
TT assign = ok (string)
TT click = ok (string)
TT target = ok (string)
TT frame src = ok (string)
TT frame set = ok (string)
TT form = ok (string)
TT ran = assign,click,form,frame set,frame src,location,target (string)
TT violations = 0
TT DONE
WANT

cp "$work/url.html" "$work/url-report.html"
cat > "$work/url-report.want" <<'WANT'
TT location = ok (string)
TT assign = ok (string)
TT click = ok (string)
TT target = ok (string)
TT frame src = ok (string)
TT frame set = ok (string)
TT form = ok (string)
TT ran = assign,click,form,frame set,frame src,location,target (string)
TT violations = 4
TT violation require-trusted-types-for|trusted-types-sink|Location href|void parent.ran.push("location")|report
TT violation require-trusted-types-for|trusted-types-sink|Location href|void parent.ran.push("assign")|report
TT violation require-trusted-types-for|trusted-types-sink|Location href|void parent.ran.push("click")|report
TT violation require-trusted-types-for|trusted-types-sink|Location href|void parent.ran.push("form")|report
TT DONE
WANT

cat > "$work/url-default.html" <<'HTML'
<!DOCTYPE html><div id=d></div><iframe name=n id=fr></iframe><script src=head.js></script><script>
window.ran = [];
trustedTypes.createPolicy('default', {createScript: (x, y, z) => { P('called', [x, y, z]); if (x.includes('assign')) return null; if (x.includes('click')) return x.replace('click', 'CLICK'); return x; }, createScriptURL: x => x});
const t = trustedTypes, a = t.createPolicy('a', {createScriptURL: x => x});
const J = f => { try { f(); return 'ok'; } catch (e) { return e.name + ': ' + e.message; } };
const U = n => 'javascript:void parent.ran.push("' + n + '")';
T('location', () => J(() => { location.href = U('location'); }));
T('assign', () => J(() => { location.assign(U('assign')); }));
T('click', () => J(() => { let e = document.createElement('a'); e.href = U('click'); d.append(e); e.click(); }));
T('target', () => J(() => { let e = document.createElement('a'); e.href = U('target'); e.target = 'n'; d.append(e); e.click(); }));
T('frame src', () => J(() => { let e = document.createElement('iframe'); e.src = U('frame src'); d.append(e); }));
T('frame set', () => J(() => { fr.src = U('frame set'); }));
T('form', () => J(() => { let e = document.createElement('form'); e.action = U('form'); d.append(e); e.submit(); }));
setTimeout(() => { T('ran', () => ran.sort().join()); done(); }, 300);
</script>
HTML
cat > "$work/url-default.want" <<'WANT'
TT location = ok (string)
TT assign = ok (string)
TT click = ok (string)
TT target = ok (string)
TT frame src = ok (string)
TT frame set = ok (string)
TT form = ok (string)
TT called = [object Array]void parent.ran.push("location"),TrustedScript,Location href
TT called = [object Array]void parent.ran.push("assign"),TrustedScript,Location href
TT called = [object Array]void parent.ran.push("click"),TrustedScript,Location href
TT called = [object Array]void parent.ran.push("form"),TrustedScript,Location href
TT ran = CLICK,form,location (string)
TT violations = 1
TT violation require-trusted-types-for|trusted-types-sink|Location href|void parent.ran.push("assign")|enforce
TT DONE
WANT

cat > "$work/url-both.html" <<'HTML'
<!DOCTYPE html><iframe name=n id=fr></iframe><script nonce=x src=head.js></script><script nonce=x>
window.ran = [];
T('location', () => { location.href = 'javascript:void ran.push("both")'; });
T('frame', () => { let w = open('javascript:void parent.ran.push("open")', 'n'); return w === fr.contentWindow; });
setTimeout(() => { T('ran', () => ran.join()); done(); }, 300);
</script>
HTML
cat > "$work/url-both.want" <<'WANT'
TT location = undefined (undefined)
TT frame = true (boolean)
TT ran =  (string)
TT violations = 2
TT violation script-src-elem|inline||enforce
TT violation script-src-elem|inline||enforce
TT DONE
WANT

cat > "$work/url-frame.html" <<'HTML'
<!DOCTYPE html><iframe name=n id=fr></iframe><script src=head.js></script><script>
window.ran = [];
let w = fr.contentWindow;
w.document.addEventListener('securitypolicyviolation', e => P('child', [e.sample, e.disposition]));
w.trustedTypes.createPolicy('default', {createScript: (x, y, z) => { P('child asked', [x, y, z]); return x.includes('second') ? null : x.replace('first', 'FIRST'); }});
fr.src = 'javascript:void parent.ran.push("first")';
setTimeout(() => { fr.src = 'javascript:void parent.ran.push("second")'; }, 100);
setTimeout(() => { T('ran', () => ran.join()); done(); }, 300);
</script>
HTML
cat > "$work/url-frame.want" <<'WANT'
TT child asked = [object Array]void parent.ran.push("first"),TrustedScript,Location href
TT child asked = [object Array]void parent.ran.push("second"),TrustedScript,Location href
TT child = [object Array]Location href|void parent.ran.push("second"),enforce
TT ran = FIRST (string)
TT violations = 0
TT DONE
WANT

cat > "$work/url-more.html" <<'HTML'
<!DOCTYPE html><div id=d></div><iframe name=n id=fr></iframe><script src=head.js></script><script>
window.ran = [];
addEventListener('error', e => P('error', e.message));
addEventListener('unhandledrejection', e => P('rejection', String(e.reason)));
trustedTypes.createPolicy('default', {createScript: x => { P('called', x); Promise.resolve().then(() => P('microtask', x)); if (x.includes('throw')) throw new RangeError('mine'); if (x.includes('undef')) return undefined; if (x.includes('empty')) return ''; if (x.includes('bad')) return 'syntax error here'; return x; }, createHTML: x => x});
T('u1', () => { location.href = 'javascript:void ran.push("throw")'; });
T('u2', () => { location.href = 'javascript:void ran.push("undef")'; });
T('u3', () => { location.href = 'javascript:void ran.push("empty")'; });
T('u4', () => { location.href = 'javascript:void ran.push("bad")'; });
T('u5', () => { location.href = 'javascript:void ran.push("%41%0A")'; });
T('u6', () => { location.href = 'JavaScript:void%20ran.push("case")'; });
T('load', () => { let e = document.createElement('iframe'); e.onload = () => P('frame load', e.contentDocument.body.innerHTML); e.src = 'javascript:"made"'; d.append(e); });
T('load void', () => { let e = document.createElement('iframe'); e.onload = () => P('frame load void', 1); e.src = 'javascript:void 0'; d.append(e); });
T('gone', () => { let e = document.createElement('iframe'); d.append(e); let w = e.contentWindow; w.trustedTypes.createPolicy('default', {createScript: x => { P('gone asked', x); e.remove(); return x; }}); e.src = 'javascript:void parent.ran.push("gone")'; });
T('made', () => { let e = document.createElement('iframe'); d.append(e); let w = e.contentWindow; w.trustedTypes.createPolicy('default', {createScript: x => '"<b>new</b>"'}); e.src = 'javascript:"old"'; setTimeout(() => P('made', e.contentDocument.body.innerHTML), 200); });
setTimeout(() => { T('ran', () => ran.join()); done(); }, 300);
</script>
HTML
cat > "$work/url-more.want" <<'WANT'
TT DONE
TT called = void ran.push("A~") (string)
TT called = void ran.push("bad") (string)
TT called = void ran.push("case") (string)
TT called = void ran.push("empty") (string)
TT called = void ran.push("throw") (string)
TT called = void ran.push("undef") (string)
TT error = Uncaught SyntaxError: Invalid or unexpected token (string)
TT error = Uncaught SyntaxError: Unexpected identifier 'error' (string)
TT frame load =  (string)
TT frame load void = 1 (number)
TT gone = undefined (undefined)
TT gone asked = void parent.ran.push("gone") (string)
TT load = undefined (undefined)
TT load void = undefined (undefined)
TT made = <b>new</b> (string)
TT made = undefined (undefined)
TT microtask = void ran.push("A~") (string)
TT microtask = void ran.push("bad") (string)
TT microtask = void ran.push("case") (string)
TT microtask = void ran.push("empty") (string)
TT microtask = void ran.push("throw") (string)
TT microtask = void ran.push("undef") (string)
TT ran = case (string)
TT u1 = undefined (undefined)
TT u2 = undefined (undefined)
TT u3 = undefined (undefined)
TT u4 = undefined (undefined)
TT u5 = undefined (undefined)
TT u6 = undefined (undefined)
TT violation require-trusted-types-for|trusted-types-sink|Location href|void ran.push("undef")|enforce
TT violations = 1
WANT

# The script a worker of the page text runs.
printf 'postMessage(1)' > "$work/w.js"

cat > "$work/text.html" <<'HTML'
<!DOCTYPE html><div id=d></div><script src=head.js></script><script>
const t = trustedTypes, a = t.createPolicy('a', {createHTML: x => x, createScript: x => x, createScriptURL: x => x});
window.ran = [];
const J = f => { try { f(); return 'ok'; } catch (e) { return e.name + ': ' + e.message; } };
const R = n => 'ran.push("' + n + '")';
function script(ns) { return ns ? document.createElementNS(ns, 'script') : document.createElement('script'); }
const S = 'http://www.w3.org/2000/svg';
function go(n, f) { T(n, () => { let s = script(), before = ran.length, r = J(() => f(s)); if (r === 'ok') document.head.append(s); return r + ' ' + (ran.length - before) + ' ' + JSON.stringify(s.text); }); }
go('text', s => { s.text = R('text'); });
go('text value', s => { s.text = a.createScript(R('text value')); });
go('text wrong', s => { s.text = a.createHTML('1'); });
go('textContent', s => { s.textContent = R('textContent'); });
go('textContent value', s => { s.textContent = a.createScript(R('tcv')); });
go('textContent null', s => { s.textContent = null; });
go('innerText', s => { s.innerText = R('innerText'); });
go('innerText value', s => { s.innerText = a.createScript(R('itv')); });
go('innerHTML', s => { s.innerHTML = R('innerHTML'); });
go('innerHTML value', s => { s.innerHTML = a.createHTML(R('ihv')); });
go('text node', s => { s.append(R('node')); });
go('text node api', s => { s.appendChild(document.createTextNode(R('node2'))); });
go('value then node', s => { s.text = a.createScript(R('vn')); s.append(';' + R('vn2')); });
go('value then data', s => { s.text = a.createScript(R('vd')); s.firstChild.data = R('vd2'); });
go('value then same', s => { s.text = a.createScript(R('vs')); s.firstChild.data = R('vs'); });
go('value split', s => { s.text = a.createScript(R('sp')); s.firstChild.splitText(3); });
go('value then clear', s => { s.text = a.createScript(R('vc')); s.textContent = ''; });
go('json', s => { s.type = 'application/json'; s.append('{}'); });
go('json text', s => { s.type = 'application/json'; s.text = '{}'; });
go('empty', s => {});
go('comment', s => { s.append(document.createComment('x')); });
T('clone parsed', () => { let c = document.scripts[1].cloneNode(true); return c.text.length > 0; });
T('clone value', () => { let s = script(), n = ran.length; s.text = a.createScript(R('clone')); document.head.append(s.cloneNode(true)); return ran.length - n; });
T('fragment value', () => { let n = ran.length; document.head.append(document.createRange().createContextualFragment(a.createHTML('<script>' + R('frag') + '<\/script>'))); return ran.length - n; });
T('write value', () => { let n = ran.length; document.write(a.createHTML('<script>' + R('write') + '<\/script>')); return ran.length - n; });
T('svg node', () => { let s = script(S), n = ran.length; s.append(R('svg')); document.body.append(s); return ran.length - n; });
T('svg textContent', () => { let s = script(S), n = ran.length; let r = J(() => { s.textContent = R('svgtc'); }); document.body.append(s); return r + (ran.length - n); });
T('div textContent', () => J(() => { d.textContent = 'x'; }));
T('connected', () => { let s = script(), n = ran.length; document.head.append(s); let r = J(() => s.append(R('connected'))); return r + (ran.length - n); });
T('connected text', () => { let s = script(), n = ran.length; document.head.append(s); let r = J(() => { s.text = a.createScript(R('ctext')); }); return r + (ran.length - n); });
T('src value', () => { let s = script(); s.src = a.createScriptURL('w.js'); s.append('x'); return J(() => document.head.append(s)); });
T('ran', () => ran.join());
done();
</script>
HTML
cat > "$work/text.want" <<'WANT'
TT text = TypeError: Failed to set the 'text' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 0 "" (string)
TT text value = ok 1 "ran.push(\"text value\")" (string)
TT text wrong = TypeError: Failed to set the 'text' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 0 "" (string)
TT textContent = TypeError: Failed to set the 'textContent' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 0 "" (string)
TT textContent value = ok 1 "ran.push(\"tcv\")" (string)
TT textContent null = TypeError: Failed to set the 'textContent' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 0 "" (string)
TT innerText = TypeError: Failed to set the 'innerText' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 0 "" (string)
TT innerText value = ok 1 "ran.push(\"itv\")" (string)
TT innerHTML = TypeError: Failed to set the 'innerHTML' property on 'Element': This document requires 'TrustedHTML' assignment. 0 "" (string)
TT innerHTML value = ok 0 "ran.push(\"ihv\")" (string)
TT text node = ok 0 "ran.push(\"node\")" (string)
TT text node api = ok 0 "ran.push(\"node2\")" (string)
TT value then node = ok 0 "ran.push(\"vn\");ran.push(\"vn2\")" (string)
TT value then data = ok 0 "ran.push(\"vd2\")" (string)
TT value then same = ok 1 "ran.push(\"vs\")" (string)
TT value split = ok 1 "ran.push(\"sp\")" (string)
TT value then clear = TypeError: Failed to set the 'textContent' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 0 "ran.push(\"vc\")" (string)
TT json = ok 0 "{}" (string)
TT json text = TypeError: Failed to set the 'text' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. 0 "" (string)
TT empty = ok 0 "" (string)
TT comment = ok 0 "" (string)
TT clone parsed = true (boolean)
TT clone value = 0 (number)
TT fragment value = 1 (number)
TT write value = 1 (number)
TT svg node = 0 (number)
TT svg textContent = ok0 (string)
TT div textContent = ok (string)
TT connected = ok0 (string)
TT connected text = ok1 (string)
TT src value = ok (string)
TT ran = text value,tcv,itv,vs,sp,frag,write,ctext (string)
TT violations = 19
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("text")|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|1|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent|ran.push("textContent")|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent||enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement innerText|ran.push("innerText")|enforce
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|ran.push("innerHTML")|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("ihv")|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("node")|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("node2")|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("vn");ran.push("vn2")|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("vd2")|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent||enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|{}|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|{}|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("clone")|enforce
TT violation require-trusted-types-for|trusted-types-sink|SVGScriptElement text|ran.push("svg")|enforce
TT violation require-trusted-types-for|trusted-types-sink|SVGScriptElement text|ran.push("svgtc")|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("connected")|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|x|enforce
TT DONE
WANT

cp "$work/text.html" "$work/text-off.html"
cat > "$work/text-off.want" <<'WANT'
TT text = ok 1 "ran.push(\"text\")" (string)
TT text value = ok 1 "ran.push(\"text value\")" (string)
TT text wrong = ok 0 "1" (string)
TT textContent = ok 1 "ran.push(\"textContent\")" (string)
TT textContent value = ok 1 "ran.push(\"tcv\")" (string)
TT textContent null = ok 0 "" (string)
TT innerText = ok 1 "ran.push(\"innerText\")" (string)
TT innerText value = ok 1 "ran.push(\"itv\")" (string)
TT innerHTML = ok 1 "ran.push(\"innerHTML\")" (string)
TT innerHTML value = ok 1 "ran.push(\"ihv\")" (string)
TT text node = ok 1 "ran.push(\"node\")" (string)
TT text node api = ok 1 "ran.push(\"node2\")" (string)
TT value then node = ok 2 "ran.push(\"vn\");ran.push(\"vn2\")" (string)
TT value then data = ok 1 "ran.push(\"vd2\")" (string)
TT value then same = ok 1 "ran.push(\"vs\")" (string)
TT value split = ok 1 "ran.push(\"sp\")" (string)
TT value then clear = ok 0 "" (string)
TT json = ok 0 "{}" (string)
TT json text = ok 0 "{}" (string)
TT empty = ok 0 "" (string)
TT comment = ok 0 "" (string)
TT clone parsed = true (boolean)
TT clone value = 1 (number)
TT fragment value = 1 (number)
TT write value = 1 (number)
TT svg node = 1 (number)
TT svg textContent = ok1 (string)
TT div textContent = ok (string)
TT connected = ok1 (string)
TT connected text = ok1 (string)
TT src value = ok (string)
TT ran = text,text value,textContent,tcv,innerText,itv,innerHTML,ihv,node,node2,vn,vn2,vd2,vs,sp,clone,frag,write,svg,svgtc,connected,ctext (string)
TT violations = 0
TT DONE
WANT

cp "$work/text.html" "$work/text-report.html"
cat > "$work/text-report.want" <<'WANT'
TT text = ok 1 "ran.push(\"text\")" (string)
TT text value = ok 1 "ran.push(\"text value\")" (string)
TT text wrong = ok 0 "1" (string)
TT textContent = ok 1 "ran.push(\"textContent\")" (string)
TT textContent value = ok 1 "ran.push(\"tcv\")" (string)
TT textContent null = ok 0 "" (string)
TT innerText = ok 1 "ran.push(\"innerText\")" (string)
TT innerText value = ok 1 "ran.push(\"itv\")" (string)
TT innerHTML = ok 1 "ran.push(\"innerHTML\")" (string)
TT innerHTML value = ok 1 "ran.push(\"ihv\")" (string)
TT text node = ok 1 "ran.push(\"node\")" (string)
TT text node api = ok 1 "ran.push(\"node2\")" (string)
TT value then node = ok 2 "ran.push(\"vn\");ran.push(\"vn2\")" (string)
TT value then data = ok 1 "ran.push(\"vd2\")" (string)
TT value then same = ok 1 "ran.push(\"vs\")" (string)
TT value split = ok 1 "ran.push(\"sp\")" (string)
TT value then clear = ok 0 "" (string)
TT json = ok 0 "{}" (string)
TT json text = ok 0 "{}" (string)
TT empty = ok 0 "" (string)
TT comment = ok 0 "" (string)
TT clone parsed = true (boolean)
TT clone value = 1 (number)
TT fragment value = 1 (number)
TT write value = 1 (number)
TT svg node = 1 (number)
TT svg textContent = ok1 (string)
TT div textContent = ok (string)
TT connected = ok1 (string)
TT connected text = ok1 (string)
TT src value = ok (string)
TT ran = text,text value,textContent,tcv,innerText,itv,innerHTML,ihv,node,node2,vn,vn2,vd2,vs,sp,clone,frag,write,svg,svgtc,connected,ctext (string)
TT violations = 20
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("text")|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|1|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent|ran.push("textContent")|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent||report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement innerText|ran.push("innerText")|report
TT violation require-trusted-types-for|trusted-types-sink|Element innerHTML|ran.push("innerHTML")|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("innerHTML")|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("ihv")|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("node")|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("node2")|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("vn");ran.push("vn2")|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("vd2")|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement textContent||report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|{}|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|{}|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("clone")|report
TT violation require-trusted-types-for|trusted-types-sink|SVGScriptElement text|ran.push("svg")|report
TT violation require-trusted-types-for|trusted-types-sink|SVGScriptElement text|ran.push("svgtc")|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("connected")|report
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|x|report
TT DONE
WANT

cat > "$work/text-default.html" <<'HTML'
<!DOCTYPE html><div id=d></div><script src=head.js></script><script>
const t = trustedTypes; let act = null;
window.ran = [];
const a = t.createPolicy('a', {createScript: x => x});
const J = f => { try { f(); return 'ok'; } catch (e) { return e.name + ': ' + e.message; } };
const R = n => 'ran.push("' + n + '")';
t.createPolicy('default', {createHTML: x => x, createScript: (x, y, z) => { P('called', [x, y, z]); if (act) { let g = act; act = null; g(); } if (x.includes('null')) return null; if (x.includes('throw')) throw new RangeError('mine'); return x.replace('q', 'Q'); }, createScriptURL: x => x});
function go(n, f) { T(n, () => { let s = document.createElement('script'), before = ran.length, r = J(() => f(s)); r += J(() => document.head.append(s)); return r + ' ' + (ran.length - before) + ' ' + JSON.stringify(s.text); }); }
go('text', s => { s.text = R('q1'); });
go('textContent', s => { s.textContent = R('q2'); });
go('innerText', s => { s.innerText = R('q3'); });
go('node', s => { s.append(R('q4')); });
go('node null', s => { s.append(R('null')); });
go('node throw', s => { s.append(R('throw')); });
go('node remove', s => { s.append(R('q5')); act = () => { s.textContent = ''; }; });
go('node change', s => { s.append(R('q6')); act = () => { s.firstChild.data = R('q7'); }; });
go('value then node', s => { s.text = a.createScript(R('q8')); s.append(';'); });
go('text null', s => { s.text = 'null'; });
go('text throw', s => { s.text = 'throw'; });
T('ran', () => ran.join());
done();
</script>
HTML
cat > "$work/text-default.want" <<'WANT'
TT called = [object Array]ran.push("q1"),TrustedScript,HTMLScriptElement text
TT text = okok 1 "ran.push(\"Q1\")" (string)
TT called = [object Array]ran.push("q2"),TrustedScript,HTMLScriptElement textContent
TT textContent = okok 1 "ran.push(\"Q2\")" (string)
TT called = [object Array]ran.push("q3"),TrustedScript,HTMLScriptElement innerText
TT innerText = okok 1 "ran.push(\"Q3\")" (string)
TT called = [object Array]ran.push("q4"),TrustedScript,HTMLScriptElement text
TT node = okok 1 "ran.push(\"q4\")" (string)
TT called = [object Array]ran.push("null"),TrustedScript,HTMLScriptElement text
TT node null = okok 0 "ran.push(\"null\")" (string)
TT called = [object Array]ran.push("throw"),TrustedScript,HTMLScriptElement text
TT node throw = okok 0 "ran.push(\"throw\")" (string)
TT called = [object Array]ran.push("q5"),TrustedScript,HTMLScriptElement text
TT called = [object Array],TrustedScript,HTMLScriptElement textContent
TT node remove = okok 1 "" (string)
TT called = [object Array]ran.push("q6"),TrustedScript,HTMLScriptElement text
TT node change = okok 1 "ran.push(\"q7\")" (string)
TT called = [object Array]ran.push("q8");,TrustedScript,HTMLScriptElement text
TT value then node = okok 1 "ran.push(\"q8\");" (string)
TT called = [object Array]null,TrustedScript,HTMLScriptElement text
TT text null = TypeError: Failed to set the 'text' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment and the 'default' policy failed to execute.ok 0 "" (string)
TT called = [object Array]throw,TrustedScript,HTMLScriptElement text
TT text throw = RangeError: mineok 0 "" (string)
TT ran = Q1,Q2,Q3,Q4,Q5,Q6,Q8 (string)
TT violations = 2
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push("null")|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|null|enforce
TT DONE
WANT

cat > "$work/kept.html" <<'HTML'
<!DOCTYPE html><div id=d></div><script id=j type="application/json">{"a":1}</script><script id=v type="x/y">ran.push('typed')</script><template id=tp><script>ran.push('template')</script></template><script src=head.js></script><script>
window.ran = [];
const t = trustedTypes, a = t.createPolicy('a', {createHTML: x => x, createScript: x => x});
const J = f => { let n = ran.length; try { f(); return 'ok ' + (ran.length - n); } catch (e) { return e.name + ': ' + e.message; } };
T('json moved', () => J(() => d.append(j)));
T('type changed', () => J(() => { v.type = ''; d.append(v); }));
T('template contents', () => J(() => d.append(tp.content)));
T('template clone', () => J(() => { let h = document.createElement('template'); h.innerHTML = a.createHTML("<script>ran.push('clone')<\/script>"); d.append(h.content.cloneNode(true)); }));
T('written json', () => J(() => { document.write(a.createHTML('<script id=k type="application/json">{"b":1}<\/script>')); d.append(k); }));
T('fragment type', () => J(() => { let f = document.createRange().createContextualFragment(a.createHTML("<script type=x/y>ran.push('fragment')<\/script>")), s = f.firstChild; d.append(f); s.type = ''; d.append(s); }));
T('inner newline', () => { let s = document.createElement('script'), n = ran.length; s.innerText = a.createScript("ran.push('newline');\n1"); d.append(s); return ran.length - n + ' ' + s.childNodes.length + ' ' + JSON.stringify(s.text); });
T('kept then typed', () => J(() => { let s = document.createElement('script'); s.type = 'x/y'; s.text = a.createScript("ran.push('late')"); d.append(s); s.type = ''; d.append(s); }));
T('moved text', () => J(() => { let s = document.createElement('script'), u = document.createElement('script'); s.text = a.createScript("ran.push('moved')"); u.append(s.firstChild); d.append(u); }));
T('import map', () => J(() => { let s = document.createElement('script'); s.type = 'importmap'; s.append('{}'); d.append(s); }));
T('adopted', () => J(() => { let o = document.implementation.createHTMLDocument(''), s = o.createElement('script'); s.text = "ran.push('adopted')"; d.append(s); }));
T('module', () => J(() => { let s = document.createElement('script'); s.type = 'module'; s.append("ran.push('module')"); d.append(s); }));
setTimeout(() => { T('ran', () => ran.join()); done(); }, 300);
</script>
HTML
cat > "$work/kept.want" <<'WANT'
TT json moved = ok 0 (string)
TT type changed = ok 1 (string)
TT template contents = ok 1 (string)
TT template clone = ok 0 (string)
TT written json = ok 0 (string)
TT fragment type = ok 1 (string)
TT inner newline = 0 3 "ran.push('newline');1" (string)
TT kept then typed = ok 1 (string)
TT moved text = ok 0 (string)
TT import map = ok 0 (string)
TT adopted = TypeError: Failed to set the 'text' property on 'HTMLScriptElement': This document requires 'TrustedScript' assignment. (string)
TT module = ok 0 (string)
TT ran = typed,template,fragment,late (string)
TT violations = 5
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push('newline');1|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push('moved')|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|{}|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push('adopted')|enforce
TT violation require-trusted-types-for|trusted-types-sink|HTMLScriptElement text|ran.push('module')|enforce
TT DONE
WANT

cp "$work/kept.html" "$work/kept-off.html"
cat > "$work/kept-off.want" <<'WANT'
TT json moved = ok 0 (string)
TT type changed = ok 1 (string)
TT template contents = ok 1 (string)
TT template clone = ok 0 (string)
TT written json = ok 0 (string)
TT fragment type = ok 1 (string)
TT inner newline = 1 3 "ran.push('newline');1" (string)
TT kept then typed = ok 1 (string)
TT moved text = ok 1 (string)
TT import map = ok 0 (string)
TT adopted = ok 1 (string)
TT module = ok 0 (string)
TT ran = typed,template,fragment,newline,late,moved,adopted,module (string)
TT violations = 0
TT DONE
WANT

cat > "$work/kept-default.html" <<'HTML'
<!DOCTYPE html><div id=d></div><script src=head.js></script><script>
window.ran = [];
let act = null;
trustedTypes.createPolicy('default', {createHTML: x => x, createScriptURL: x => x, createScript: x => { if (act) { let g = act; act = null; g(); } return x.replace('low', 'HIGH'); }});
const J = f => { let n = ran.length; try { f(); return 'ok ' + (ran.length - n); } catch (e) { return e.name + ': ' + e.message; } };
const S = x => { let s = document.createElement('script'); s.append('ran.push("' + x + '")'); return s; };
T('module', () => J(() => { let s = S('low module'); s.type = 'module'; d.append(s); }));
T('import map', () => J(() => { let s = document.createElement('script'); s.type = 'importmap'; s.append('{"imports":{"low":"data:text/javascript,parent.ran.push(1)","HIGH":"data:text/javascript,1"}}'); d.append(s); }));
T('taken out', () => J(() => { let s = S('out'); act = () => s.remove(); d.append(s); }));
T('typed inside', () => J(() => { let s = S('typed'); act = () => { s.type = 'x/y'; }; d.append(s); }));
T('src inside', () => J(() => { let s = S('src'); act = () => { s.src = 'data:text/javascript,ran.push("from src")'; }; d.append(s); }));
T('again inside', () => J(() => { let s = S('again'); act = () => { d.append(s); }; d.append(s); }));
T('frame gone', () => J(() => { let f = document.createElement('iframe'); d.append(f); let w = f.contentWindow, s = w.document.createElement('script'); s.append('parent.ran.push("gone")'); w.trustedTypes.createPolicy('default', {createScript: x => { f.remove(); return x; }}); w.document.body.append(s); }));
// The order of a module's task and a data: script's is not what this page tells.
setTimeout(() => { T('ran', () => ran.sort().join()); done(); }, 300);
</script>
HTML
cat > "$work/kept-default.want" <<'WANT'
TT module = ok 0 (string)
TT import map = ok 0 (string)
TT taken out = ok 0 (string)
TT typed inside = ok 0 (string)
TT src inside = ok 0 (string)
TT again inside = ok 2 (string)
TT frame gone = ok 0 (string)
TT ran = HIGH module,again,again,from src,from src (string)
TT violations = 0
TT DONE
WANT

cat > "$work/kept-more.html" <<'HTML'
<!DOCTYPE html><div id=d></div><template id=tp><script>ran.push('parsed template')</script></template><script src=head.js></script><script>
window.ran = [];
addEventListener('error', e => P('error', e.message));
const t = trustedTypes, a = t.createPolicy('a', {createHTML: x => x, createScript: x => x});
t.createPolicy('default', {createHTML: x => x, createScript: x => { P('called', x); Promise.resolve().then(() => P('microtask', x)); if (x.includes('throw')) throw new RangeError('mine'); if (x.includes('empty')) return ''; return x; }});
const J = f => { let n = ran.length; try { f(); return 'ok ' + (ran.length - n); } catch (e) { return e.name + ': ' + e.message; } };
const S = x => { let s = document.createElement('script'); s.append('ran.push("' + x + '")'); return s; };
let kept;
T('throw', () => J(() => { kept = S('throw'); d.append(kept); }));
T('retried', () => J(() => { kept.firstChild.data = 'ran.push("retried")'; }));
T('retried again', () => J(() => { d.append(kept); }));
T('empty', () => J(() => { let s = S('empty'); d.append(s); }));
T('clone of parsed template', () => J(() => { d.append(tp.content.cloneNode(true)); }));
T('import of parsed template', () => J(() => { d.append(document.importNode(tp.content, true)); }));
T('typed later', () => J(() => { let s = S('typed later'); s.type = 'x/y'; d.append(s); s.type = ''; d.append(s); }));
T('nested', () => J(() => { let b = document.createElement('div'); b.append(S('n1'), S('n2')); d.append(b); }));
T('two scripts', () => J(() => { let s = S('sib1'), u = S('sib2'); d.append(s, u); }));
setTimeout(() => { T('ran', () => ran.join()); done(); }, 300);
</script>
HTML
cat > "$work/kept-more.want" <<'WANT'
TT called = ran.push("throw") (string)
TT throw = ok 0 (string)
TT retried = ok 0 (string)
TT called = ran.push("retried") (string)
TT retried again = ok 1 (string)
TT called = ran.push("empty") (string)
TT empty = ok 0 (string)
TT called = ran.push('parsed template') (string)
TT clone of parsed template = ok 1 (string)
TT called = ran.push('parsed template') (string)
TT import of parsed template = ok 1 (string)
TT called = ran.push("typed later") (string)
TT called = ran.push("typed later") (string)
TT typed later = ok 1 (string)
TT called = ran.push("n1") (string)
TT called = ran.push("n2") (string)
TT nested = ok 2 (string)
TT called = ran.push("sib1") (string)
TT called = ran.push("sib2") (string)
TT two scripts = ok 2 (string)
TT microtask = ran.push("throw") (string)
TT microtask = ran.push("retried") (string)
TT microtask = ran.push("empty") (string)
TT microtask = ran.push('parsed template') (string)
TT microtask = ran.push('parsed template') (string)
TT microtask = ran.push("typed later") (string)
TT microtask = ran.push("typed later") (string)
TT microtask = ran.push("n1") (string)
TT microtask = ran.push("n2") (string)
TT microtask = ran.push("sib1") (string)
TT microtask = ran.push("sib2") (string)
TT ran = retried,parsed template,parsed template,typed later,n1,n2,sib1,sib2 (string)
TT violations = 0
TT DONE
WANT

cp "$work/kept-more.html" "$work/kept-more-off.html"
cat > "$work/kept-more-off.want" <<'WANT'
TT throw = ok 1 (string)
TT retried = ok 0 (string)
TT retried again = ok 0 (string)
TT empty = ok 1 (string)
TT clone of parsed template = ok 1 (string)
TT import of parsed template = ok 1 (string)
TT typed later = ok 1 (string)
TT nested = ok 2 (string)
TT two scripts = ok 2 (string)
TT ran = throw,empty,parsed template,parsed template,typed later,n1,n2,sib1,sib2 (string)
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
    "/code.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/code-report.html": [("Content-Security-Policy-Report-Only", "require-trusted-types-for 'script'")],
    "/code-eval.html": [("Content-Security-Policy", "require-trusted-types-for 'script'; script-src 'self' 'unsafe-inline'")],
    "/code-frame.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/code-evalreport.html": [("Content-Security-Policy-Report-Only", "require-trusted-types-for 'script'"), ("Content-Security-Policy", "script-src 'self' 'unsafe-inline'")],
    "/code-default.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/code-default-report.html": [("Content-Security-Policy-Report-Only", "require-trusted-types-for 'script'")],
    "/attr.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/attr-report.html": [("Content-Security-Policy-Report-Only", "require-trusted-types-for 'script'")],
    "/attr-default.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/attr-default-report.html": [("Content-Security-Policy-Report-Only", "require-trusted-types-for 'script'")],
    "/set.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/set-report.html": [("Content-Security-Policy-Report-Only", "require-trusted-types-for 'script'")],
    "/set-default.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/url.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/url-report.html": [("Content-Security-Policy-Report-Only", "require-trusted-types-for 'script'")],
    "/url-default.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/url-both.html": [("Content-Security-Policy", "require-trusted-types-for 'script'; script-src 'nonce-x'")],
    "/url-frame.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/url-more.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/text.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/text-report.html": [("Content-Security-Policy-Report-Only", "require-trusted-types-for 'script'")],
    "/text-default.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/kept.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/kept-default.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
    "/kept-more.html": [("Content-Security-Policy", "require-trusted-types-for 'script'")],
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

for page in element element-report element-off default default-report frame hostile meta words words2 words3 words4 words5 write doc doc-report doc-off doc-default doc-frame code code-report code-off code-default code-default-report code-eval code-evalreport code-frame attr attr-off attr-report attr-default attr-default-report set set-off set-report set-default url url-off url-report url-default url-both url-frame url-more text text-off text-report text-default kept kept-off kept-default kept-more kept-more-off; do
	log=$work/$page.log
	# Only a run with asynchronous loading fetches the src of a frame.
	# The pages of code make workers, whose interface a run shows only with threads and when the environment asks.
	worker=0
	threads=
	case $page in
	code*)
		worker=1
		threads=--threads
		;;
	esac
	# A run prints the console without a prefix.
	case $page in
	frame | doc-frame | code*)
		run=1
		;;
	*)
		run=0
		;;
	esac
	if [ "$run" = 1 ]; then
		(cd "$work" && BROWSER_WORKER=$worker timeout 120 "$browser" --run --async $threads --settle-ms=1500 "http://127.0.0.1:$port/$page.html" >"$log" 2>&1)
		grep '^TT ' "$log" > "$work/$page.got"
	else
		(cd "$work" && timeout 120 "$browser" --render --settle-ms=1500 --output="$page.ppm" --width=200 --height=200 "http://127.0.0.1:$port/$page.html" >/dev/null 2>"$log")
		grep '^console: TT ' "$log" | sed 's/^console: //' > "$work/$page.got"
	fi
	# The order of a frame's tasks and the window's own is not fixed, so this page's lines are compared sorted.
	if [ "$page" = url-more ]; then
		LC_ALL=C sort -o "$work/$page.got" "$work/$page.got"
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
