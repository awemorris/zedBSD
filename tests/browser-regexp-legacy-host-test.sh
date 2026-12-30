#!/bin/sh
# Checks RegExp's legacy static properties (RegExp.$1, lastMatch, lastParen,
# leftContext, rightContext, input and their short names) on the Linux host
# using --run, with the JIT off and as built.
# Last line: browser-regexp-legacy-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-regexp-legacy-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-regexp-legacy}
name=browser-regexp-legacy-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# What each property reads after a match, and how the constructor shows them.
cat > "$work/values.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><script>
function P(n,v){if(v&&typeof v=='object')v=JSON.stringify(v);console.log('JS '+n+' = '+v)}
async function T(n,f){try{P(n,await f())}catch(e){P(n,'THROW '+e.name)}}
(async()=>{
await T('re',()=>{/(b)(c)?/.exec('abcd');return [RegExp.$1,RegExp.$2,RegExp.$3,RegExp.lastMatch,RegExp['$&'],RegExp.lastParen,RegExp['$+'],RegExp.leftContext,RegExp['$`'],RegExp.rightContext,RegExp["$'"],RegExp.input,RegExp.$_]});
await T('re after fail',()=>{/q/.test('z');return RegExp.$1});
await T('re replace',()=>{'xay'.replace(/a/,'');return [RegExp.leftContext,RegExp.rightContext]});
await T('re desc',()=>[Object.getOwnPropertyDescriptor(RegExp,'$1'),Object.getOwnPropertyDescriptor(RegExp,'input')].map(d=>[typeof d.get,typeof d.set,d.enumerable,d.configurable]));
await T('re sub',()=>{class R extends RegExp{};new R('(y)').exec('xyz');return RegExp.$1});
await T('re recv',()=>{class R extends RegExp{};return R.$1});
await T('re set',()=>{RegExp.input='q';RegExp.$1='z';return [RegExp.input,RegExp.$1]});
})();
</script>
HTML
cat > "$work/values.want" <<'WANT'
JS re = ["b","c","","bc","bc","c","c","a","a","d","d","abcd","abcd"]
JS re after fail = b
JS re replace = ["x","y"]
JS re desc = [["function","function",false,true],["function","function",false,true]]
JS re sub = y
JS re recv = y
JS re set = ["q","y"]
WANT

# The first match of a page, every method that matches, and another realm.
cat > "$work/methods.html" <<'HTML'
<!doctype html><meta charset=utf-8><iframe id=f srcdoc="<p>x"></iframe><script>
function P(n,v){if(v&&typeof v=='object')v=JSON.stringify(v);console.log('JS '+n+' = '+v)}
async function T(n,f){try{P(n,await f())}catch(e){P(n,'THROW '+(e&&e.name))}}
const all=()=>[RegExp.$1,RegExp.$2,RegExp.$9,RegExp.lastMatch,RegExp.lastParen,RegExp.leftContext,RegExp.rightContext,RegExp.input];
onload=async()=>{
await T('re fresh',()=>all());
await T('re cb',()=>{let r=[];'a1b2c3'.replace(/([a-z])(\d)/g,()=>{r.push(RegExp.$1+RegExp.lastMatch)});return r});
await T('re cb1',()=>{let r=[];'a1b2'.replace(/([a-z])/,()=>{r.push(RegExp.$1)});return r});
await T('re match g',()=>{'x1y2'.match(/([a-z])(\d)/g);return all()});
await T('re split',()=>{'p,q;r'.split(/([,;])/);return all()});
await T('re split limit',()=>{'p,q;r'.split(/([,;])/,1);return all()});
await T('re search',()=>{'hello'.search(/l(l)/);return all()});
await T('re test',()=>{/(o)$/.test('foo');return all()});
await T('re sticky',()=>{const r=/o/y;r.lastIndex=1;r.test('foo');return all()});
await T('re matchAll',()=>{[...'k1k2'.matchAll(/k(\d)/g)];return all()});
await T('re replaceAll',()=>{'m-n-o'.replaceAll(/-(.)/g,'');return all()});
await T('re noncapt',()=>{/a(z)?/.test('ab');return all()});
await T('re ten',()=>{/(1)(2)(3)(4)(5)(6)(7)(8)(9)(0)/.test('1234567890');return [RegExp.$9,RegExp.$10,RegExp.lastParen]});
await T('re input',()=>{RegExp.input=5;return [RegExp.input,typeof RegExp.$_,RegExp.leftContext]});
await T('re input match',()=>{/q/.test('aqb');return RegExp.input});
await T('re tostring',()=>{/z/.test({toString(){return 'zed'}});return RegExp.input});
await T('re set ro',()=>{'use strict';RegExp.$1='z';RegExp.lastMatch='z';return RegExp.$1});
await T('re names',()=>Object.getOwnPropertyNames(RegExp).join());
await T('re desc names',()=>['input','$_','lastMatch','$&','$1',"$'"].map(k=>{const d=Object.getOwnPropertyDescriptor(RegExp,k);return [d.get.name,d.set&&d.set.name,d.get.length,d.set&&d.set.length]}));
await T('re get other',()=>Object.getOwnPropertyDescriptor(RegExp,'$1').get.call({}));
await T('re get undef',()=>Object.getOwnPropertyDescriptor(RegExp,'$1').get.call(undefined));
await T('re realm',()=>{const F=f.contentWindow;/(a)/.test('a');new F.RegExp('(b)').test('b');return [RegExp.$1,F.RegExp.$1]});
await T('re realm fn',()=>{const F=f.contentWindow;/(a)/.test('a');F.RegExp.prototype.exec.call(/(c)/,'c');return [RegExp.$1,F.RegExp.$1]});
}
</script>
HTML
cat > "$work/methods.want" <<'WANT'
JS re fresh = ["","","","","","","",""]
JS re cb = ["cc3","cc3","cc3"]
JS re cb1 = ["a"]
JS re match g = ["y","2","","y2","2","x1","","x1y2"]
JS re split = [";","","",";",";","p,q","r","p,q;r"]
JS re split limit = [",","","",",",",","p","q;r","p,q;r"]
JS re search = ["l","","","ll","l","he","o","hello"]
JS re test = ["o","","","o","o","fo","","foo"]
JS re sticky = ["","","","o","","f","o","foo"]
JS re matchAll = ["2","","","k2","2","k1","","k1k2"]
JS re replaceAll = ["o","","","-o","o","m-n","","m-n-o"]
JS re noncapt = ["","","","a","","","b","ab"]
JS re ten = ["9",null,"0"]
JS re input = ["5","string",""]
JS re input match = aqb
JS re tostring = zed
JS re set ro = 
JS re names = length,name,prototype,input,$_,lastMatch,$&,lastParen,$+,leftContext,$`,rightContext,$',$1,$2,$3,$4,$5,$6,$7,$8,$9,escape
JS re desc names = [["get input","set input",0,1],["get $_","set $_",0,1],["get lastMatch","set lastMatch",0,1],["get $&","set $&",0,1],["get $1","set $1",0,1],["get $'","set $'",0,1]]
JS re get other = 
JS re get undef = 
JS re realm = ["a","b"]
JS re realm fn = ["a","c"]
WANT

# What the browser's own script matches leaves the page's values alone; a
# collection and compiled code keep them.
cat > "$work/keep.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><p id=p class="a b">text</p><button id=b onclick="/(h)/.test('h')">go</button><script>
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + String(got) + ', want ' + String(want));
	}
}
const state = () => RegExp.$1 + '|' + RegExp.lastMatch + '|' + RegExp.leftContext + '|' + RegExp.input;
/(x)y/.exec('axyb');
const before = state();
check('first-match', before, 'x|xy|a|axyb');
const uses = {
	'cssText': () => { document.body.style.cssText = 'color: red; margin: 1px'; },
	'style property': () => { document.body.style.color = 'blue'; document.body.style.setProperty('top', '2px'); },
	'URL': () => new URL('http://a.example/b?c=1#d').search,
	'URLSearchParams': () => new URLSearchParams('a=1&b=%20').get('b'),
	'querySelector': () => document.querySelector('p.a').className,
	'innerHTML': () => { document.getElementById('p').innerHTML = '<b>x</b>'; },
	'classList': () => { document.getElementById('p').classList.add('c'); },
	'Intl': () => new Intl.DateTimeFormat('en-US').format(new Date(0)),
	'number format': () => (1234567.5).toLocaleString('de-DE'),
	'localStorage': () => { try { localStorage.setItem('k', 'v'); localStorage.getItem('k'); } catch (e) {} },
	'many cssText': () => { for (let i = 0; i < 3000; i++) document.body.style.cssText = 'width: ' + i + 'px'; }
};
for (const [label, use] of Object.entries(uses)) {
	use();
	check('keep-after-' + label, state(), before);
}
document.getElementById('b').click();
check('handler-attribute', RegExp.$1, 'h');
const t = document.getElementById('p');
t.addEventListener('probe', () => { /(q)/.test('q'); });
t.dispatchEvent(new Event('probe'));
check('event-listener', RegExp.$1, 'q');
new Function("/(f)/.test('f')")();
check('function-constructor', RegExp.$1, 'f');
(0, eval)("/(e)/.test('e')");
check('indirect-eval', RegExp.$1, 'e');
let bad = 0;
for (let i = 0; i < 10000; i++) {
	const head = 'a'.repeat(i % 120);
	/x/.exec(head + 'x');
	if (i % 37 === 0 && RegExp.leftContext !== head)
		bad++;
}
check('after-collections', bad, 0);
/(k)/.exec('ak' + 'b'.repeat(200000));
let garbage;
for (let i = 0; i < 2000; i++) garbage = [new Array(100).fill('z' + i), {i: i}];
check('kept-over-garbage', RegExp.$1 + RegExp.rightContext.length, 'k200000');
function hot() {
	let wrong = 0;
	for (let i = 0; i < 100000; i++) {
		/(\d)/.test('v' + (i % 10));
		if (RegExp.$1 !== String(i % 10))
			wrong++;
	}
	return wrong;
}
check('compiled-loop', hot(), 0);
check('after-compiled-loop', RegExp.$1 + RegExp.leftContext, '9v');
</script>
HTML

for jit in 0 default; do
	for page in values methods keep; do
		if [ "$jit" = 0 ]; then
			BROWSER_JIT=0 timeout 120 "$browser" --run --settle-ms=2000 "$work/$page.html" > "$work/$page.$jit.out" 2>&1 < /dev/null
		else
			timeout 120 "$browser" --run --settle-ms=2000 "$work/$page.html" > "$work/$page.$jit.out" 2>&1 < /dev/null
		fi
		status=$?
		if [ "$status" -ne 0 ]; then
			echo "FAIL $page jit=$jit (exit $status)"
			failed=1
			continue
		fi
		if [ "$page" = keep ]; then
			grep -E '^(PASS|FAIL) ' "$work/$page.$jit.out" > "$work/$page.$jit.got" || true
			if grep -q '^FAIL ' "$work/$page.$jit.got" || [ "$(grep -c '^PASS ' "$work/$page.$jit.got")" -ne 20 ]; then
				cat "$work/$page.$jit.got"
				echo "FAIL $page jit=$jit"
				failed=1
			else
				echo "PASS $page jit=$jit"
			fi
		else
			grep -E '^JS re[ a-zA-Z0-9]* = ' "$work/$page.$jit.out" > "$work/$page.$jit.got" || true
			if diff "$work/$page.want" "$work/$page.$jit.got" > "$work/$page.$jit.diff"; then
				echo "PASS $page jit=$jit"
			else
				cat "$work/$page.$jit.diff"
				echo "FAIL $page jit=$jit"
				failed=1
			fi
		fi
	done
done

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
