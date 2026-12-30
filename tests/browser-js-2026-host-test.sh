#!/bin/sh
# Checks Uint8Array's base64 and hex conversions and Error.isError on the
# Linux host using --run.
# Last line: browser-js-2026-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-2026-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-2026}
name=browser-js-2026-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# The conversions' values and refusals.
cat > "$work/values.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><script>
function P(n,v){if(v instanceof Uint8Array)v='U8['+v+']';else if(v&&typeof v=='object')v=JSON.stringify(v);console.log('JS '+n+' = '+v)}
async function T(n,f){try{P(n,await f())}catch(e){P(n,'THROW '+e.name)}}
(async()=>{
const u=new Uint8Array([0,251,255,16,7]);
await T('b64',()=>u.toBase64());
await T('b64url',()=>u.toBase64({alphabet:'base64url'}));
await T('b64omit',()=>u.toBase64({omitPadding:true}));
await T('b64bad',()=>u.toBase64({alphabet:'x'}));
await T('hex',()=>u.toHex());
await T('from',()=>Uint8Array.fromBase64('APv/ EAc='));
await T('from url',()=>Uint8Array.fromBase64('APv_EAc',{alphabet:'base64url'}));
await T('from nopad',()=>Uint8Array.fromBase64('APv/EAc'));
await T('strict',()=>Uint8Array.fromBase64('APv/EAc',{lastChunkHandling:'strict'}));
await T('strict bits',()=>Uint8Array.fromBase64('EAd=',{lastChunkHandling:'strict'}));
await T('loose bits',()=>Uint8Array.fromBase64('EAd='));
await T('stop',()=>Uint8Array.fromBase64('APv/EAc',{lastChunkHandling:'stop-before-partial'}));
await T('badchar',()=>Uint8Array.fromBase64('A*'));
await T('one',()=>Uint8Array.fromBase64('A'));
await T('nonstr',()=>Uint8Array.fromBase64(3));
await T('hexodd',()=>Uint8Array.fromHex('abc'));
await T('hexbad',()=>Uint8Array.fromHex('zz'));
await T('hexok',()=>Uint8Array.fromHex('aBfF'));const t=new Uint8Array(4);
await T('set',()=>[t.setFromBase64('APv/EAc='),[...t]]);
await T('sethex',()=>[t.setFromHex('010203040506'),[...t]]);
await T('set err',()=>{const q=new Uint8Array(4);try{q.setFromBase64('AQID*')}catch(e){return e.name+[...q]}});
await T('call',()=>Uint8Array.prototype.toHex.call([]));

await T('isError',()=>[Error.isError(new TypeError),Error.isError({__proto__:Error.prototype}),Error.isError(new DOMException),Error.isError(),Error.isError.length]);
})();
</script>
HTML
cat > "$work/values.want" <<'WANT'
JS b64 = APv/EAc=
JS b64url = APv_EAc=
JS b64omit = APv/EAc
JS b64bad = THROW TypeError
JS hex = 00fbff1007
JS from = U8[0,251,255,16,7]
JS from url = U8[0,251,255,16,7]
JS from nopad = U8[0,251,255,16,7]
JS strict = THROW SyntaxError
JS strict bits = THROW SyntaxError
JS loose bits = U8[16,7]
JS stop = U8[0,251,255]
JS badchar = THROW SyntaxError
JS one = THROW SyntaxError
JS nonstr = THROW TypeError
JS hexodd = THROW SyntaxError
JS hexbad = THROW SyntaxError
JS hexok = U8[171,255]
JS set = [{"read":4,"written":3},[0,251,255,0]]
JS sethex = [{"read":8,"written":4},[1,2,3,4]]
JS set err = SyntaxError1,2,3,0
JS call = THROW TypeError
JS isError = [true,false,true,false,1]
WANT

# Edges of the readers and writers, Error.isError of another realm.
cat > "$work/edges.html" <<'HTML'
<!doctype html><meta charset=utf-8><iframe id=f srcdoc="<p>x"></iframe><script>
function P(n,v){if(v instanceof Uint8Array)v='U8['+v+']';else if(v&&typeof v=='object')v=JSON.stringify(v);console.log('JS '+n+' = '+v)}
async function T(n,f){try{P(n,await f())}catch(e){P(n,'THROW '+(e&&e.name))}}
onload=async()=>{
await T('isError realm',()=>[Error.isError(new f.contentWindow.Error),Error.isError(new f.contentWindow.DOMException),Error.isError(new Proxy(new Error,{})),Error.isError(new AggregateError([])),Error.isError(Object.create(new Error))]);
await T('b64 names',()=>[Object.getOwnPropertyNames(Uint8Array).join(),Object.getOwnPropertyNames(Uint8Array.prototype).join(),Uint8Array.fromBase64.length,Uint8Array.fromHex.length,Uint8Array.prototype.toBase64.length,Uint8Array.prototype.toHex.length,Uint8Array.prototype.setFromBase64.length,Uint8Array.prototype.setFromHex.length]);
await T('b64 clamped',()=>Uint8Array.prototype.toHex.call(new Uint8ClampedArray(1)));
await T('b64 sub',()=>{class U extends Uint8Array{};return U.fromHex('01').constructor.name});
await T('b64 opt null',()=>new Uint8Array(1).toBase64(null));
await T('b64 opt str',()=>new Uint8Array(1).toBase64('x'));
await T('b64 opt undef',()=>new Uint8Array(1).toBase64({alphabet:undefined,omitPadding:1}));
await T('b64 alpha obj',()=>new Uint8Array(1).toBase64({alphabet:{toString(){return 'base64'}}}));
await T('b64 lch bad',()=>Uint8Array.fromBase64('',{lastChunkHandling:'x'}));
for(const [s,o] of [['',{}],[' \t\n\f\r',{}],['\v',{}],['AA==',{}],['AA=',{}],['AA = =',{}],['AA==A',{}],['AA',{}],['AAA',{}],['AAA=',{}],['AAA==',{}],['=',{}],['AB==',{}],['AA==',{lastChunkHandling:'strict'}],['AAA=',{lastChunkHandling:'strict'}],['AA=',{lastChunkHandling:'stop-before-partial'}],['AAAAAA=',{lastChunkHandling:'stop-before-partial'}],['AAAAA',{lastChunkHandling:'stop-before-partial'}],['A',{lastChunkHandling:'stop-before-partial'}],['-_',{}],['+/',{alphabet:'base64url'}]])await T('b64 '+JSON.stringify(s)+JSON.stringify(o),()=>Uint8Array.fromBase64(s,o));
for(const [n,s,o] of [[0,'AAAA',{}],[1,'AAAA',{}],[2,'AAAA',{}],[2,'AAA=',{}],[1,'AA==',{}],[1,'AAA=',{}],[3,'AAAA*',{}],[4,'AAAA*',{}],[4,'AAAAAA==',{}],[4,'AAAAAAA=',{}],[5,'AAAAAA  ',{lastChunkHandling:'stop-before-partial'}],[3,'AAAA  ',{}]])await T('set '+n+JSON.stringify(s)+JSON.stringify(o),()=>new Uint8Array(n).setFromBase64(s,o));
for(const [n,s] of [[1,'0102zz'],[4,'01zz'],[1,'010'],[0,'01']])await T('sethex '+n+s,()=>{const q=new Uint8Array(n);try{return [q.setFromHex(s),[...q]]}catch(e){return e.name+[...q]}});
await T('b64 detached',()=>{const u=new Uint8Array(1);structuredClone(u.buffer,{transfer:[u.buffer]});return u.toHex()});
}
</script>
HTML
cat > "$work/edges.want" <<'WANT'
JS isError realm = [true,true,false,true,false]
JS b64 names = ["length,name,prototype,BYTES_PER_ELEMENT,fromBase64,fromHex","constructor,BYTES_PER_ELEMENT,toBase64,setFromBase64,toHex,setFromHex",1,1,0,0,1,1]
JS b64 clamped = THROW TypeError
JS b64 sub = Uint8Array
JS b64 opt null = THROW TypeError
JS b64 opt str = THROW TypeError
JS b64 opt undef = AA
JS b64 alpha obj = THROW TypeError
JS b64 lch bad = THROW TypeError
JS b64 ""{} = U8[]
JS b64 " \t\n\f\r"{} = U8[]
JS b64 "\u000b"{} = THROW SyntaxError
JS b64 "AA=="{} = U8[0]
JS b64 "AA="{} = THROW SyntaxError
JS b64 "AA = ="{} = U8[0]
JS b64 "AA==A"{} = THROW SyntaxError
JS b64 "AA"{} = U8[0]
JS b64 "AAA"{} = U8[0,0]
JS b64 "AAA="{} = U8[0,0]
JS b64 "AAA=="{} = THROW SyntaxError
JS b64 "="{} = THROW SyntaxError
JS b64 "AB=="{} = U8[0]
JS b64 "AA=="{"lastChunkHandling":"strict"} = U8[0]
JS b64 "AAA="{"lastChunkHandling":"strict"} = U8[0,0]
JS b64 "AA="{"lastChunkHandling":"stop-before-partial"} = U8[]
JS b64 "AAAAAA="{"lastChunkHandling":"stop-before-partial"} = U8[0,0,0]
JS b64 "AAAAA"{"lastChunkHandling":"stop-before-partial"} = U8[0,0,0]
JS b64 "A"{"lastChunkHandling":"stop-before-partial"} = U8[]
JS b64 "-_"{} = THROW SyntaxError
JS b64 "+/"{"alphabet":"base64url"} = THROW SyntaxError
JS set 0"AAAA"{} = {"read":0,"written":0}
JS set 1"AAAA"{} = {"read":0,"written":0}
JS set 2"AAAA"{} = {"read":0,"written":0}
JS set 2"AAA="{} = {"read":4,"written":2}
JS set 1"AA=="{} = {"read":4,"written":1}
JS set 1"AAA="{} = {"read":0,"written":0}
JS set 3"AAAA*"{} = {"read":4,"written":3}
JS set 4"AAAA*"{} = THROW SyntaxError
JS set 4"AAAAAA=="{} = {"read":8,"written":4}
JS set 4"AAAAAAA="{} = {"read":4,"written":3}
JS set 5"AAAAAA  "{"lastChunkHandling":"stop-before-partial"} = {"read":4,"written":3}
JS set 3"AAAA  "{} = {"read":4,"written":3}
JS sethex 10102zz = [{"read":2,"written":1},[1]]
JS sethex 401zz = SyntaxError1,0,0,0
JS sethex 1010 = SyntaxError0
JS sethex 001 = [{"read":0,"written":0},[]]
JS b64 detached = THROW TypeError
WANT

# Round trips, white space, two-byte strings, setters on the prototypes, a
# getter that detaches, and the other kinds of error.
cat > "$work/more.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><script>
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + String(got) + ', want ' + String(want));
	}
}
const thrown = (f) => { try { f(); return 'no'; } catch (e) { return e.name; } };
let bad = 0;
for (let n = 0; n <= 70; n++) {
	const bytes = new Uint8Array(n);
	for (let i = 0; i < n; i++)
		bytes[i] = (i * 97 + n * 13) & 255;
	for (const options of [{}, {alphabet: 'base64url'}, {omitPadding: true}, {alphabet: 'base64url', omitPadding: true}]) {
		const text = bytes.toBase64(options);
		const back = Uint8Array.fromBase64(text, {alphabet: options.alphabet});
		if (back.join() !== bytes.join())
			bad++;
		const spaced = ' ' + text.split('').join(' \n\t\r\f') + ' ';
		if (Uint8Array.fromBase64(spaced, {alphabet: options.alphabet}).join() !== bytes.join())
			bad++;
		const room = new Uint8Array(n);
		const set = room.setFromBase64(text, {alphabet: options.alphabet});
		if (set.written !== n || set.read !== text.length || room.join() !== bytes.join())
			bad++;
	}
	if (Uint8Array.fromHex(bytes.toHex()).join() !== bytes.join())
		bad++;
}
check('round-trips', bad, 0);
check('spec-example', new Uint8Array([0, 251, 255, 16, 7]).toBase64(), 'APv/EAc=');
const wide = new Uint8Array(4);
check('wide-invalid', thrown(() => wide.setFromBase64('QUJD\u3042')), 'SyntaxError');
check('wide-written', wide.join(), '65,66,67,0');
check('nbsp-is-not-space', thrown(() => Uint8Array.fromBase64('QUJD\u00a0')), 'SyntaxError');
check('wide-hex', thrown(() => Uint8Array.fromHex('41\u3042\u3042')), 'SyntaxError');
check('number-string', thrown(() => Uint8Array.fromHex(41)), 'TypeError');
const detaching = new Uint8Array(3);
check('getter-detaches', thrown(() => detaching.setFromBase64('AAAA', {get alphabet() { structuredClone(detaching.buffer, {transfer: [detaching.buffer]}); return 'base64'; }})), 'TypeError');
const out = new Uint8Array(2);
check('offset-view', (new Uint8Array(out.buffer, 1).setFromHex('ff00'), out.join()), '0,255');
for (const key of ['read', 'written', '0', '1']) {
	Object.defineProperty(Object.prototype, key, {configurable: true, set() { throw new Error('setter'); }});
	Object.defineProperty(Array.prototype, key, {configurable: true, set() { throw new Error('setter'); }});
}
const set = new Uint8Array(3).setFromBase64('AQID');
check('setters-not-called', Object.keys(set).join() + ':' + set.read + ',' + set.written, 'read,written:4,3');
check('from-under-setters', Uint8Array.fromBase64('AQID').join(), '1,2,3');
check('subclass-error', Error.isError(new (class extends TypeError {})), true);
check('aggregate-error', Error.isError(new AggregateError([])), true);
check('suppressed-error', Error.isError(new SuppressedError(1, 2)), true);
check('quota-error', Error.isError(new QuotaExceededError('q')), true);
check('cloned-dom-exception', Error.isError(structuredClone(new DOMException('m', 'DataError'))), true);
check('cloned-error', Error.isError(structuredClone(new RangeError('r'))), true);
check('thrown-by-engine', (() => { try { null.x; } catch (e) { return Error.isError(e); } })(), true);
check('not-an-error', [Error.isError(1), Error.isError('e'), Error.isError(Error.prototype), Error.isError({name: 'Error'})].join(), 'false,false,false,false');
</script>
HTML

for page in values edges more; do
	timeout 120 "$browser" --run --settle-ms=2000 "$work/$page.html" > "$work/$page.out" 2>&1 < /dev/null
	status=$?
	if [ "$status" -ne 0 ]; then
		echo "FAIL $page (exit $status)"
		failed=1
		continue
	fi
	if [ "$page" = more ]; then
		grep -E '^(PASS|FAIL) ' "$work/$page.out" > "$work/$page.got" || true
		if grep -q '^FAIL ' "$work/$page.got" || [ "$(grep -c '^PASS ' "$work/$page.got")" -ne 19 ]; then
			cat "$work/$page.got"
			echo "FAIL $page"
			failed=1
		else
			echo "PASS $page"
		fi
	else
		grep '^JS ' "$work/$page.out" > "$work/$page.got" || true
		if diff "$work/$page.want" "$work/$page.got" > "$work/$page.diff"; then
			echo "PASS $page"
		else
			cat "$work/$page.diff"
			echo "FAIL $page"
			failed=1
		fi
	fi
done

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
