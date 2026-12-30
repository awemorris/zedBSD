#!/bin/sh
# Checks Uint8Array's base64 and hex conversions, Error.isError, JSON's source
# text and raw JSON, Array.fromAsync and the iterator's zip, join and includes
# on the Linux host using --run and --js.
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

# JSON.parse's source text for a reviver, JSON.rawJSON and JSON.isRawJSON.
cat > "$work/json.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><script>
function P(n,v){if(v instanceof Uint8Array)v='U8['+v+']';else if(v&&typeof v=='object')v=JSON.stringify(v);console.log('JS '+n+' = '+v)}
async function T(n,f){try{P(n,await f())}catch(e){P(n,'THROW '+(e&&e.name))}}
(async()=>{
await T('raw',()=>JSON.stringify({a:JSON.rawJSON('1e1000'),b:JSON.rawJSON('"x"')}));
await T('raw is',()=>[JSON.isRawJSON(JSON.rawJSON('1')),JSON.isRawJSON({}),Object.isFrozen(JSON.rawJSON('1')),Object.getPrototypeOf(JSON.rawJSON('1'))]);
await T('raw bad',()=>JSON.rawJSON('{}'));
await T('raw ws',()=>JSON.rawJSON(' 1'));
await T('raw empty',()=>JSON.rawJSON(''));
await T('parse ctx',()=>JSON.parse('{"a":1.0,"b":[2]}',function(k,v,c){return typeof v==='number'?c.source:v}));
await T('raw args',()=>[JSON.rawJSON(1).rawJSON,JSON.rawJSON(null).rawJSON,JSON.rawJSON('true').rawJSON,JSON.rawJSON.length,JSON.isRawJSON.length,Object.getOwnPropertyNames(JSON).join()]);
await T('raw sym',()=>JSON.rawJSON(Symbol()));
await T('raw undef',()=>JSON.rawJSON());
await T('raw nl',()=>JSON.rawJSON('1\n'));
await T('raw tojson',()=>JSON.stringify(JSON.stringify([JSON.rawJSON('"é\\u0041"')],null,1)));
await T('raw replacer',()=>JSON.stringify({a:JSON.rawJSON('12')},(k,v)=>k?typeof v+JSON.isRawJSON(v):v));
await T('ctx all',()=>{const r=[];JSON.parse('{"s":"\\u0041","n":-0.0e1,"t":true,"z":null,"a":[1, {"x":2}],"o":{}}',(k,v,c)=>{r.push(k+':'+JSON.stringify(c));return v});return r});
await T('ctx changed',()=>{const r=[];JSON.parse('[1,2,[3]]',function(k,v,c){if(k==='0'){this[1]=9;this[2]=[3]}r.push(k+':'+JSON.stringify(c));return v});return r});
await T('ctx same',()=>{const r=[];JSON.parse('[1,2]',function(k,v,c){if(k==='0'){this[1]=2}r.push(k+':'+JSON.stringify(c));return v});return r});
await T('ctx dup',()=>{const r=[];JSON.parse('{"a":1,"a":2}',function(k,v,c){r.push(k+':'+JSON.stringify(c));return v});return r});
await T('ctx top',()=>{const r=[];JSON.parse(' 5 ',function(k,v,c){r.push(k+':'+JSON.stringify(c)+(Object.getPrototypeOf(c)===Object.prototype));return v});return r});
P('DONE',1);
})();
</script>
HTML
cat > "$work/json.want" <<'WANT'
JS raw = {"a":1e1000,"b":"x"}
JS raw is = [true,false,true,null]
JS raw bad = THROW SyntaxError
JS raw ws = THROW SyntaxError
JS raw empty = THROW SyntaxError
JS parse ctx = {"a":"1.0","b":["2"]}
JS raw args = ["1","null","true",1,1,"parse,stringify,rawJSON,isRawJSON"]
JS raw sym = THROW TypeError
JS raw undef = THROW SyntaxError
JS raw nl = THROW SyntaxError
JS raw tojson = "[\n \"é\\u0041\"\n]"
JS raw replacer = {"a":"objecttrue"}
JS ctx all = ["s:{\"source\":\"\\\"\\\\u0041\\\"\"}","n:{\"source\":\"-0.0e1\"}","t:{\"source\":\"true\"}","z:{\"source\":\"null\"}","0:{\"source\":\"1\"}","x:{\"source\":\"2\"}","1:{}","a:{}","o:{}",":{}"]
JS ctx changed = ["0:{\"source\":\"1\"}","1:{}","0:{}","2:{}",":{}"]
JS ctx same = ["0:{\"source\":\"1\"}","1:{\"source\":\"2\"}",":{}"]
JS ctx dup = ["a:{\"source\":\"2\"}",":{}"]
JS ctx top = [":{\"source\":\"5\"}true"]
JS DONE = 1
WANT

# Array.fromAsync.
cat > "$work/fa.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><script>
function P(n,v){if(v instanceof Uint8Array)v='U8['+v+']';else if(v&&typeof v=='object')v=JSON.stringify(v);console.log('JS '+n+' = '+v)}
async function T(n,f){try{P(n,await f())}catch(e){P(n,'THROW '+(e&&e.name))}}
(async()=>{
await T('fa',()=>Array.fromAsync([1,Promise.resolve(2)]));
await T('fa async',()=>Array.fromAsync((async function*(){yield 1;yield 2})(),async x=>x*2));
await T('fa like',()=>Array.fromAsync({length:2,0:'a',1:Promise.resolve('b')}));
await T('fa bad',()=>Array.fromAsync(null));
await T('fa close',async()=>{let r=[];try{await Array.fromAsync({[Symbol.asyncIterator](){return{next(){return{value:1,done:false}},return(){r.push('ret');return{}}}}},()=>{throw 1})}catch(e){r.push(e)}return r});
await T('fa ctor',()=>Array.fromAsync.call(function(){this.x=1},[1]));
await T('fa len',()=>[Array.fromAsync.length,Array.fromAsync.name,Array.fromAsync([]) instanceof Promise]);
await T('fa mapbad',()=>Array.fromAsync([1],1));
await T('fa str',()=>Array.fromAsync('ab'));
await T('fa this',()=>Array.fromAsync([1],function(v,i){return [this.k,v,i]},{k:9}));
await T('fa rej',()=>Array.fromAsync([Promise.reject(new RangeError('r'))]));
await T('fa rejclose',async()=>{let r=[];try{await Array.fromAsync({*[Symbol.iterator](){try{yield Promise.reject(1)}finally{r.push('fin')}}})}catch(e){r.push(e)}return r});
await T('await rejclose',async()=>{let r=[];try{for await(const v of{[Symbol.iterator](){return{next(){return{value:Promise.reject(2),done:false}},return(){r.push('ret');return{}}}}})r.push(v)}catch(e){r.push(e)}return r});
await T('await getter',async()=>{let r=[];try{for await(const v of{[Symbol.iterator](){return{next(){return{get value(){throw 3},done:false}},return(){r.push('ret');return{}}}}})r.push(v)}catch(e){r.push(e)}return r});
await T('await rejgen',async()=>{let r=[];try{for await(const v of{*[Symbol.iterator](){try{yield Promise.reject(4)}finally{r.push('fin')}}})r.push(v)}catch(e){r.push(e)}return r});
await T('fa ctorlike',()=>Array.fromAsync.call(function(n){this.n=n},{length:1,0:5}));
await T('fa sync throw',()=>{let p;try{p=Array.fromAsync({get [Symbol.asyncIterator](){throw new RangeError('g')}})}catch(e){return 'sync'}return p});
P('DONE',1);
})();
</script>
HTML
cat > "$work/fa.want" <<'WANT'
JS fa = [1,2]
JS fa async = [2,4]
JS fa like = ["a","b"]
JS fa bad = THROW TypeError
JS fa close = ["ret",1]
JS fa ctor = {"0":1,"x":1,"length":1}
JS fa len = [1,"fromAsync",true]
JS fa mapbad = THROW TypeError
JS fa str = ["a","b"]
JS fa this = [[9,1,0]]
JS fa rej = THROW RangeError
JS fa rejclose = ["fin",1]
JS await rejclose = ["ret",2]
JS await getter = [3]
JS await rejgen = ["fin",4]
JS fa ctorlike = {"0":5,"n":1,"length":1}
JS fa sync throw = THROW RangeError
JS DONE = 1
WANT

# Iterator.zip and zipKeyed, and the prototype's join and includes.
cat > "$work/zip.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><script>
function P(n,v){if(v instanceof Uint8Array)v='U8['+v+']';else if(v&&typeof v=='object')v=JSON.stringify(v);console.log('JS '+n+' = '+v)}
async function T(n,f){try{P(n,await f())}catch(e){P(n,'THROW '+(e&&e.name))}}
(async()=>{
await T('it names',()=>Object.getOwnPropertyNames(Iterator)+'|'+Object.getOwnPropertyNames(Iterator.prototype));
await T('zip',()=>[...Iterator.zip([[1,2],[3]])]);
await T('zip long',()=>[...Iterator.zip([[1,2],[3]],{mode:'longest',padding:[0,9]})]);
await T('zip strict',()=>[...Iterator.zip([[1,2],[3]],{mode:'strict'})]);
await T('zipKeyed',()=>[...Iterator.zipKeyed({a:[1,2],b:[3,4]})]);
await T('it join',()=>[1,null,2].values().join('-'));
await T('it includes',()=>[1,2,NaN].values().includes(NaN));
await T('it includes skip',()=>[1,2].values().includes(1,1));
const mk=(n,r,name)=>({i:0,next(){return this.i<n?{value:this.i++,done:false}:{done:true}},return(){r.push(name);return{}}});
await T('zip desc',()=>[Iterator.zip.length,Iterator.zipKeyed.length,Iterator.prototype.join.length,Iterator.prototype.includes.length,Iterator.zip([])[Symbol.toStringTag]]);
await T('zip empty',()=>[...Iterator.zip([])]);
await T('zip bad',()=>Iterator.zip(1));
await T('zip bad2',()=>Iterator.zip([1]));
await T('zip mode',()=>Iterator.zip([],{mode:'x'}));
await T('zip str',()=>Iterator.zip(['ab']));
await T('zip opts',()=>Iterator.zip([],1));
await T('zip pad',()=>Iterator.zip([],{mode:'longest',padding:1}));
await T('zip pad short',()=>[...Iterator.zip([[1],[2,3],[4,5,6]],{mode:'longest',padding:['p']})]);
await T('zip close',()=>{const r=[];const z=Iterator.zip([mk(1,r,'a'),mk(3,r,'b'),mk(3,r,'c')]);z.next();z.next();return r});
await T('zip ret',()=>{const r=[];const z=Iterator.zip([mk(1,r,'a'),mk(3,r,'b')]);z.next();z.return();return r});
await T('zip ret0',()=>{const r=[];const z=Iterator.zip([mk(1,r,'a'),mk(3,r,'b')]);z.return();return r});
await T('zip strict2',()=>{const r=[];const z=Iterator.zip([mk(2,r,'a'),mk(1,r,'b'),mk(3,r,'c')],{mode:'strict'});z.next();try{z.next()}catch(e){r.push(e.name)}return r});
await T('zip openerr',()=>{const r=[];try{Iterator.zip([mk(1,r,'a'),1])}catch(e){r.push(e.name)}return r});
await T('zipk undef',()=>[...Iterator.zipKeyed({a:[1],b:undefined})]);
await T('zipk pad',()=>[...Iterator.zipKeyed({a:[1],b:[2,3]},{mode:'longest',padding:{a:7}})]);
await T('zipk proto',()=>Object.getPrototypeOf([...Iterator.zipKeyed({a:[1]})][0]));
await T('zipk bad',()=>Iterator.zipKeyed(1));
await T('join def',()=>[1,2].values().join());
await T('join sep undef',()=>[1,[2,3],undefined].values().join(undefined));
await T('join close',()=>{const r=[];const o=mk(2,r,'a');Object.setPrototypeOf(o,Iterator.prototype);try{o.join({toString(){throw new RangeError('s')}})}catch(e){r.push(e.name)}return r});
await T('join sym',()=>{const r=[];const o=mk(2,r,'a');o.next=()=>({value:Symbol(),done:false});try{Iterator.prototype.join.call(o)}catch(e){r.push(e.name)}return r});
await T('inc -0',()=>[0].values().includes(-0));
await T('inc close',()=>{const r=[];const o=mk(3,r,'a');return [Iterator.prototype.includes.call(o,1),r]});
await T('inc skip bad',()=>[1].values().includes(1,-1));
await T('inc skip str',()=>[1].values().includes(1,'0'));
await T('inc skip frac',()=>[1].values().includes(1,1.5));
await T('inc skip inf',()=>[1].values().includes(1,Infinity));
await T('inc skip nan',()=>[1].values().includes(1,NaN));
await T('inc skip undef',()=>[1].values().includes(1,undefined));
P('DONE',1);
})();
</script>
HTML
cat > "$work/zip.want" <<'WANT'
JS it names = length,name,prototype,from,concat,zip,zipKeyed|constructor,reduce,toArray,forEach,some,every,find,map,filter,take,drop,flatMap,join,includes
JS zip = [[1,3]]
JS zip long = [[1,3],[2,9]]
JS zip strict = THROW TypeError
JS zipKeyed = [{"a":1,"b":3},{"a":2,"b":4}]
JS it join = 1--2
JS it includes = true
JS it includes skip = false
JS zip desc = [1,1,1,1,"Iterator Helper"]
JS zip empty = []
JS zip bad = THROW TypeError
JS zip bad2 = THROW TypeError
JS zip mode = THROW TypeError
JS zip str = THROW TypeError
JS zip opts = THROW TypeError
JS zip pad = THROW TypeError
JS zip pad short = [[1,2,4],["p",3,5],["p",null,6]]
JS zip close = ["c","b"]
JS zip ret = ["b","a"]
JS zip ret0 = ["b","a"]
JS zip strict2 = ["c","a","TypeError"]
JS zip openerr = ["a","TypeError"]
JS zipk undef = [{"a":1}]
JS zipk pad = [{"a":1,"b":2},{"a":7,"b":3}]
JS zipk proto = null
JS zipk bad = THROW TypeError
JS join def = 1,2
JS join sep undef = 1,2,3,
JS join close = ["a","RangeError"]
JS join sym = ["a","TypeError"]
JS inc -0 = true
JS inc close = [true,["a"]]
JS inc skip bad = THROW RangeError
JS inc skip str = THROW TypeError
JS inc skip frac = THROW TypeError
JS inc skip inf = false
JS inc skip nan = THROW TypeError
JS inc skip undef = true
JS DONE = 1
WANT

# A large document revived while the reviver keeps the collector busy, and
# the iterator's zip with the array's and object's prototypes changed.
cat > "$work/hard.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><script>
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + String(got) + ', want ' + String(want));
	}
}
const items = [];
for (let i = 0; i < 3000; i++)
	items.push('{"k' + i + '":"v' + i + '","n":[' + i + '.50,{"d":"\u3042' + i + '"}]}');
let bad = 0, seen = 0, kept = [];
JSON.parse('[' + items.join() + ']', function (key, value, context) {
	kept.push(key.repeat(200) + seen);
	if (kept.length > 50)
		kept = [];
	if (typeof value === 'string' || typeof value === 'number') {
		seen++;
		if (JSON.parse(context.source) !== value)
			bad++;
		if (typeof value === 'number' && key === '0' && !context.source.endsWith('.50'))
			bad++;
	} else if (Object.keys(context).length !== 0) {
		bad++;
	}
	return value;
});
check('revived-sources', bad, 0);
check('revived-count', seen, 9000);
const forward = [];
JSON.parse('{"b":1,"10":2,"2":3,"a":4,"__proto__":5,"constructor":6}', (k, v, c) => { if (k) forward.push(k + '=' + c.source); return v; });
check('key-order', forward.join(), '2=3,10=2,b=1,a=4,__proto__=5,constructor=6');
const replaced = [];
JSON.parse('[[1,2],3]', function (k, v, c) {
	if (k === '0' && Array.isArray(v))
		this[1] = {x: 1};
	replaced.push(k + ':' + c.source);
	return v;
});
check('replaced-by-object', replaced.join(), '0:1,1:2,0:undefined,x:undefined,1:undefined,:undefined');
const a = {[Symbol.iterator]() { let i = 0; return {next: () => ({value: i, done: i++ >= 2})}; }};
const list = {0: a, 1: a, length: 2};
const each = {[Symbol.iterator]() { let i = 0; return {next: () => ({value: list[i], done: i++ >= 2})}; }};
const thrown = () => { throw new Error('page'); };
for (const key of ['0', '1']) {
	Object.defineProperty(Array.prototype, key, {configurable: true, set: thrown});
	Object.defineProperty(Object.prototype, key, {configurable: true, set: thrown});
}
Array.prototype.push = thrown;
Array.prototype[Symbol.iterator] = thrown;
Object.prototype.value = Object.prototype.done = 1;
let out = '';
for (const pair of Iterator.zip(each))
	out += pair.length + ':' + pair[0] + pair[1] + ';';
check('zip-under-setters', out, '2:00;2:11;');
out = '';
for (const pair of Iterator.zip(each, {mode: 'longest', padding: each}))
	out += pair[0] + '' + pair[1] + ';';
check('zip-longest-under-setters', out, '00;11;');
out = '';
for (const row of Iterator.zipKeyed({p: a, q: a}))
	out += Object.keys(row).join() + '=' + row.p + row.q + ';';
check('zip-keyed-under-setters', out, 'p,q=00;p,q=11;');
</script>
HTML

# The reviver's time for ten times the keys stays in proportion.
cat > "$work/scale.js" <<'JS'
const document = (n) => '{' + Array.from({length: n}, (_, i) => '"k' + i + '":' + i).join() + '}';
const time = (text) => {
	let best = Infinity;
	for (let i = 0; i < 3; i++) {
		const start = Date.now();
		JSON.parse(text, (k, v, c) => v);
		best = Math.min(best, Date.now() - start);
	}
	return best;
};
const small = time(document(10000)), large = time(document(100000));
if (large > 15 * Math.max(small, 4))
	throw new Error('10000 keys ' + small + ' ms, 100000 keys ' + large + ' ms');
JS
timeout 120 "$browser" --js "$work/scale.js" > "$work/scale.out" 2>&1 < /dev/null
if [ "$?" -eq 0 ] && ! grep -q 'Error' "$work/scale.out"; then
	echo "PASS scale"
else
	cat "$work/scale.out"
	echo "FAIL scale"
	failed=1
fi

for page in values edges more hard json fa zip; do
	timeout 120 "$browser" --run --settle-ms=2000 "$work/$page.html" > "$work/$page.out" 2>&1 < /dev/null
	status=$?
	if [ "$status" -ne 0 ]; then
		echo "FAIL $page (exit $status)"
		failed=1
		continue
	fi
	if [ "$page" = more ] || [ "$page" = hard ]; then
		count=19
		[ "$page" = hard ] && count=7
		grep -E '^(PASS|FAIL) ' "$work/$page.out" > "$work/$page.got" || true
		if grep -q '^FAIL ' "$work/$page.got" || [ "$(grep -c '^PASS ' "$work/$page.got")" -ne "$count" ]; then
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
