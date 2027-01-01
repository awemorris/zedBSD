#!/bin/sh
# Checks the shape Web IDL gives the interfaces: an operation (a method, a
# static method or a function of the window) cannot be constructed and has no
# prototype property, an interface object's prototype is read-only, an
# interface object inherits from the interface it extends as its prototype does,
# the members of Location are the location object's own, and no interface object
# or prototype has a member whose name starts with _ (a name inside the browser).
# It also counts the own keys that Web IDL does not give the instances a script
# can make (the line "OWN n"): a key that is not in the list below is a failure.
# Last line: browser-interface-shape-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-interface-shape-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-interface-shape-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-interface-shape.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>shape</title>
<script>
var OWN = Object.prototype.hasOwnProperty, operations = 0, interfaces = 0, page = {}, constructed;
// webkitURL is another name of the URL interface.
var KNOWN = /^window\.webkitURL /;
['OWN', 'operations', 'interfaces', 'page', 'KNOWN', 'constructed', 'kept', 'weak', 'check', 'members', 'hidden', 'getter'].forEach(function (name) { page[name] = 1; });
function check(label, ok) { if (!ok && !KNOWN.test(label)) console.log('FAIL ' + label); return ok; }
// The names that start with _ are the prelude's own; Object's (__proto__, __defineGetter__ and the rest) are ECMAScript's.
function hidden(owner, object) {
	Reflect.ownKeys(object).forEach(function (key) {
		if (typeof key === 'string' && key.charAt(0) === '_') check(owner + '.' + key + ' is seen', false);
	});
}
function members(owner, object) {
	Reflect.ownKeys(object).forEach(function (key) {
		var d = Object.getOwnPropertyDescriptor(object, key), label = owner + '.' + String(key);
		if (key === 'constructor' || typeof d.value !== 'function' || /^[A-Z]/.test(String(key))) return;
		operations++;
		check(label + ' has a prototype', !OWN.call(d.value, 'prototype'));
	});
}
Object.getOwnPropertyNames(window).forEach(function (name) {
	var d = Object.getOwnPropertyDescriptor(window, name), value, p;
	if (page[name] || typeof d.value !== 'function') return;
	value = d.value;
	if (/^[A-Z]/.test(name) && value !== Object) {
		hidden(name, value);
		if (value.prototype) hidden(name + '.prototype', value.prototype);
	}
	if (!/^[A-Z]/.test(name)) {
		operations++;
		check('window.' + name + ' has a prototype', !OWN.call(value, 'prototype'));
		return;
	}
	p = Object.getOwnPropertyDescriptor(value, 'prototype');
	if (!p) return;
	interfaces++;
	check(name + '.prototype is writable', p.writable === false);
	members(name, value);
	members(name + '.prototype', p.value);
});
try { new Element.prototype.animate(); constructed = 'made'; } catch (error) { constructed = error.name; }
check('new animate(): ' + constructed, constructed === 'TypeError');
try { new fetch('about:blank'); constructed = 'made'; } catch (error) { constructed = error.name; }
check('new fetch(): ' + constructed, constructed === 'TypeError');
check('webkitURL constructs', webkitURL === URL && new webkitURL('https://host.test/').host === 'host.test');
// A function's length is the number of its required arguments.
check('StaticRange.length', StaticRange.length === 1);
check('FontFaceSet load and check length', FontFaceSet.prototype.load.length === 1 && FontFaceSet.prototype.check.length === 1);
check('DataTransferItemList add length', DataTransferItemList.prototype.add.length === 1);
// A WeakRef shows no property of its own, and only a WeakRef has a target.
var kept = {}, weak = new WeakRef(kept);
check('WeakRef keeps no property', Reflect.ownKeys(weak).length === 0 && weak.deref() === kept);
try { WeakRef.prototype.deref.call({}); constructed = 'made'; } catch (error) { constructed = error.name; }
check('deref of no WeakRef: ' + constructed, constructed === 'TypeError');
// An interface and the one it extends (null: none).
[['Clipboard', 'EventTarget'], ['StaticRange', 'AbstractRange'], ['LargestContentfulPaint', 'PerformanceEntry'],
 ['CSSStyleSheet', 'StyleSheet'], ['CSSPositionTryDescriptors', 'CSSStyleDeclaration'], ['PerformanceObserver', null],
 ['ViewTransitionTypeSet', null]].forEach(function (pair) {
	var own = window[pair[0]], parent = pair[1] === null ? null : window[pair[1]];
	check(pair[0] + ' inherits', Object.getPrototypeOf(own) === (parent === null ? Function.prototype : parent));
	check(pair[0] + '.prototype inherits', Object.getPrototypeOf(own.prototype) === (parent === null ? Object.prototype : parent.prototype));
});
// NodeFilter, a callback interface with constants, is a function that cannot be called and has no prototype.
check('NodeFilter', typeof NodeFilter === 'function' && NodeFilter.name === 'NodeFilter' && NodeFilter.length === 0 && !OWN.call(NodeFilter, 'prototype') && NodeFilter.SHOW_ELEMENT === 1 && NodeFilter.FILTER_SKIP === 3);
try { NodeFilter(); constructed = 'made'; } catch (error) { constructed = error.name; }
check('NodeFilter(): ' + constructed, constructed === 'TypeError');
// Location's members are the location object's own and cannot be redefined; its prototype has none.
var places = ['href', 'origin', 'protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'assign', 'replace', 'reload', 'toString'];
places.forEach(function (name) {
	var d = Object.getOwnPropertyDescriptor(location, name);
	check('location.' + name + ' is own', !!d && d.enumerable && !d.configurable && (d.value === undefined ? typeof d.get === 'function' : !d.writable) && !OWN.call(Location.prototype, name));
});
check('location.href has a setter', typeof Object.getOwnPropertyDescriptor(location, 'href').set === 'function' && Object.getOwnPropertyDescriptor(location, 'origin').set === undefined);
var own = Object.getOwnPropertyDescriptor(location, 'valueOf');
check('location.valueOf', !!own && own.value === Object.prototype.valueOf && !own.enumerable && !own.writable && !own.configurable);
own = Object.getOwnPropertyDescriptor(location, Symbol.toPrimitive);
check('location toPrimitive', !!own && own.value === undefined && !own.configurable);
check('location as text', String(location) === location.href && location + '' === location.href && document.location === location);
try { Object.defineProperty(location, 'href', { value: 'x' }); constructed = 'made'; } catch (error) { constructed = error.name; }
check('location.href redefined: ' + constructed, constructed === 'TypeError');
location.hash = 'probe';
check('location.hash is set', location.hash === '#probe' && location.href.slice(-6) === '#probe');
var frame = document.documentElement.appendChild(document.createElement('iframe'));
check('a frame\'s location', OWN.call(frame.contentWindow.location, 'href') && !OWN.call(frame.contentWindow.Location.prototype, 'href'));
// A member of one window's interface works on the object of another window, and on no other object.
function getter(owner, name) { return Object.getOwnPropertyDescriptor(owner.prototype, name).get; }
var other = frame.contentWindow, address = new URL('https://host.test/a?b=1'), query = new URLSearchParams('c=2'), stop = new AbortController();
check('another window reads a URL', getter(other.URL, 'href').call(address) === 'https://host.test/a?b=1' && other.URLSearchParams.prototype.get.call(query, 'c') === '2');
check('another window reads a controller', getter(other.AbortController, 'signal').call(stop) === stop.signal && getter(AbortController, 'signal').call(new other.AbortController()) instanceof other.AbortSignal);
address.searchParams.set('b', '3');
check('a URL follows its parameters', address.search === '?b=3' && address.searchParams === address.searchParams);
[['URL', function () { getter(URL, 'href').call(Object.create(URL.prototype)); }],
 ['URLSearchParams', function () { URLSearchParams.prototype.append.call({}, 'a', 'b'); }],
 ['AbortController', function () { AbortController.prototype.abort.call(Object.create(AbortController.prototype)); }]].forEach(function (entry) {
	try { entry[1](); constructed = 'made'; } catch (error) { constructed = error.name; }
	check('no ' + entry[0] + ': ' + constructed, constructed === 'TypeError');
});
var headers = new Headers({ a: '1' }), form = new FormData(), reader = new other.FileReader();
form.append('k', 'v');
check('another window reads Headers, a FormData and a FileReader', other.Headers.prototype.get.call(headers, 'a') === '1' &&
	new other.Headers(headers).get('a') === '1' && other.FormData.prototype.get.call(form, 'k') === 'v' &&
	getter(FileReader, 'readyState').call(reader) === 0);
[['Headers', function () { Headers.prototype.get.call(Object.create(Headers.prototype), 'a'); }],
 ['FormData', function () { FormData.prototype.append.call({}, 'a', 'b'); }],
 ['FileReader', function () { getter(FileReader, 'result').call(Object.create(FileReader.prototype)); }],
 ['FileReader read', function () { FileReader.prototype.readAsText.call({}, new Blob([])); }]].forEach(function (entry) {
	try { entry[1](); constructed = 'made'; } catch (error) { constructed = error.name; }
	check('no ' + entry[0] + ': ' + constructed, constructed === 'TypeError');
});
var request = new other.XMLHttpRequest(), Sub = class extends XMLHttpRequest {}, sub = new Sub();
XMLHttpRequest.prototype.open.call(request, 'GET', 'https://host.test/');
sub.open('GET', 'https://host.test/');
check('another window opens an XMLHttpRequest, and a subclass does', request.readyState === 1 && getter(XMLHttpRequest, 'readyState').call(request) === 1 &&
	sub.readyState === 1 && sub.upload instanceof XMLHttpRequestUpload);
[['XMLHttpRequest', function () { getter(XMLHttpRequest, 'status').call(Object.create(XMLHttpRequest.prototype)); }],
 ['XMLHttpRequest open', function () { XMLHttpRequest.prototype.open.call({}, 'GET', '/'); }],
 ['XMLHttpRequest send', function () { XMLHttpRequest.prototype.send.call(Object.create(XMLHttpRequest.prototype)); }],
 ['XMLHttpRequest response', function () { getter(XMLHttpRequest, 'response').call(new XMLHttpRequest().upload); }]].forEach(function (entry) {
	try { entry[1](); constructed = 'made'; } catch (error) { constructed = error.name; }
	check('no ' + entry[0] + ': ' + constructed, constructed === 'TypeError');
});
var blob = new other.Blob(['abc'], { type: 'Text/Plain' }), file = new File([blob, 'de'], 'n', { lastModified: 7 });
check('another window reads a Blob, and a Blob of it is a part', getter(Blob, 'size').call(blob) === 3 && getter(Blob, 'type').call(blob) === 'text/plain' &&
	Blob.prototype.slice.call(blob, 1).size === 2 && file.size === 5 && file.name === 'n' && file.lastModified === 7 &&
	getter(other.File, 'name').call(file) === 'n' && structuredClone(file).name === 'n' && structuredClone(file).size === 5);
[['Blob', function () { getter(Blob, 'size').call(Object.create(Blob.prototype)); }],
 ['Blob slice', function () { Blob.prototype.slice.call({}); }],
 ['File of a Blob', function () { getter(File, 'name').call(new Blob([])); }],
 ['createObjectURL of a Blob', function () { URL.createObjectURL(Object.create(Blob.prototype)); }]].forEach(function (entry) {
	try { entry[1](); constructed = 'made'; } catch (error) { constructed = error.name; }
	check('no ' + entry[0] + ': ' + constructed, constructed === 'TypeError');
});
Blob.prototype.text.call({}).then(function () { check('no Blob text', false); }, function (error) { check('no Blob text: ' + error.name, error.name === 'TypeError'); });
check('a URL of another window\'s Blob', /^blob:/.test(URL.createObjectURL(blob)));
var asked = new other.Request('https://host.test/a', { method: 'post', body: 'x' }), answer = new other.Response('y', { status: 201 });
check('another window reads a Request and a Response, and fetch takes one', getter(Request, 'method').call(asked) === 'POST' &&
	new Request(asked).method === 'POST' && asked.bodyUsed && getter(Response, 'status').call(answer) === 201 &&
	Request.prototype.clone.call(new Request('https://host.test/')).url === 'https://host.test/' && Response.prototype.clone.call(answer).ok &&
	Object.keys(answer).length === 0);
[['Request', function () { getter(Request, 'url').call(Object.create(Request.prototype)); }],
 ['Request body', function () { getter(Request, 'body').call({}); }],
 ['Response', function () { getter(Response, 'status').call(new Request('https://host.test/')); }],
 ['Response clone', function () { Response.prototype.clone.call({}); }],
 ['Response bodyUsed', function () { getter(Response, 'bodyUsed').call(Object.create(Response.prototype)); }]].forEach(function (entry) {
	try { entry[1](); constructed = 'made'; } catch (error) { constructed = error.name; }
	check('no ' + entry[0] + ': ' + constructed, constructed === 'TypeError');
});
[['Request', Request.prototype.text], ['Response', Response.prototype.json], ['Response blob', Response.prototype.blob]].forEach(function (entry) {
	entry[1].call({}).then(function () { check('no ' + entry[0] + ' body', false); }, function (error) { check('no ' + entry[0] + ' body: ' + error.name, error.name === 'TypeError'); });
});
var piece = new other.ReadableStream({ start: function (c) { c.enqueue(1); c.close(); } }), taken = ReadableStream.prototype.getReader.call(piece);
var sink = new other.WritableStream(), put = WritableStream.prototype.getWriter.call(sink);
check('another window reads and writes a stream', getter(ReadableStream, 'locked').call(piece) && getter(WritableStream, 'locked').call(sink) &&
	getter(CountQueuingStrategy, 'highWaterMark').call(new other.CountQueuingStrategy({ highWaterMark: 3 })) === 3);
[[ReadableStream, 'locked'], [ReadableStream, 'getReader'], [ReadableStream, 'tee'], [ReadableStream, 'values'], [ReadableStream, 'pipeThrough'], [ReadableStreamDefaultReader, 'releaseLock'],
 [ReadableStreamDefaultController, 'enqueue'], [WritableStream, 'locked'], [WritableStream, 'getWriter'], [WritableStreamDefaultWriter, 'desiredSize'], [WritableStreamDefaultController, 'signal'],
 [TransformStream, 'readable'], [TransformStreamDefaultController, 'terminate'], [CountQueuingStrategy, 'highWaterMark'], [ByteLengthQueuingStrategy, 'size']].forEach(function (entry) {
	var member = Object.getOwnPropertyDescriptor(entry[0].prototype, entry[1]);
	try { (member.get || member.value).call(Object.create(entry[0].prototype)); constructed = 'made'; } catch (error) { constructed = error.name; }
	check('no ' + entry[0].name + ' ' + entry[1] + ': ' + constructed, constructed === 'TypeError');
});
[[ReadableStream, 'cancel'], [ReadableStream, 'pipeTo'], [ReadableStreamDefaultReader, 'read'], [ReadableStreamDefaultReader, 'closed'], [WritableStream, 'abort'], [WritableStreamDefaultWriter, 'write'],
 [WritableStreamDefaultWriter, 'ready']].forEach(function (entry) {
	var member = Object.getOwnPropertyDescriptor(entry[0].prototype, entry[1]), label = 'no ' + entry[0].name + ' ' + entry[1];
	(member.get || member.value).call(Object.create(entry[0].prototype)).then(function () { check(label, false); }, function (error) { check(label + ': ' + error.name, error.name === 'TypeError'); });
});
var task = new TaskController();
task.abort('done');
check('a TaskController aborts its signal', task.signal.aborted && task.signal.reason === 'done' && task.signal instanceof TaskSignal);
var heard = 0;
navigator.clipboard.addEventListener('probe', function () { heard++; });
navigator.clipboard.dispatchEvent(new Event('probe'));
check('the clipboard takes listeners', heard === 1 && navigator.clipboard instanceof Clipboard);
var types = document.startViewTransition({ types: ['one'] }).types, seen = [];
check('types.add returns the set', types.add('two') === types);
types.forEach(function (value, key, set) { seen.push(value + key + (set === types)); });
check('types holds its strings: ' + seen + ' ' + Array.from(types), types.size === 2 && types.has('one') && String(Array.from(types)) === 'one,two' && String(seen) === 'oneonetrue,twotwotrue');
check('types.delete', types.delete('one') === true && types.delete('one') === false && String(Array.from(types.keys())) === 'two');
try { types.add(); constructed = 'made'; } catch (error) { constructed = error.name; }
check('types.add without a string: ' + constructed, constructed === 'TypeError');
try { PerformanceObserver.prototype.observe.call({}, { type: 'mark' }); constructed = 'made'; } catch (error) { constructed = error.name; }
check('observe of no observer: ' + constructed, constructed === 'TypeError');
try { new PerformanceObserver(1); constructed = 'made'; } catch (error) { constructed = error.name; }
check('observer of no function: ' + constructed, constructed === 'TypeError');
var delivered = [], observer = new PerformanceObserver(function (list, given) {
	delivered.push(list.getEntries().map(function (e) { return e.name; }).join() + (given === observer) + (this === observer));
});
observer.observe({ type: 'mark' });
performance.mark('first');
var quiet = new PerformanceObserver(function () { delivered.push('disconnected'); });
quiet.observe({ entryTypes: ['mark'] });
performance.mark('second');
check('takeRecords', quiet.takeRecords().map(function (e) { return e.name; }).join() === 'second');
quiet.disconnect();
check('supportedEntryTypes', PerformanceObserver.supportedEntryTypes.indexOf('mark') >= 0);
// The own keys of the instances a script can make.  Web IDL gives a platform object none, but for the unforgeable members
// (an event's isTrusted, a document's location); the rest below are the browser's own state, which a script should not see.
(function () {
	var doc = document, el = function (n) { return doc.createElement(n); };
	var sheet = function (text) { var s = new CSSStyleSheet(); s.replaceSync(text); return s.cssRules[0]; };
	var internals = function (name) { customElements.define(name, class extends HTMLElement {}); return new (customElements.get(name))().attachInternals(); };
	var make = {};
	// Interfaces made by their constructor with these arguments.
	[['XMLHttpRequest'], ['FormData'], ['Headers'], ['URL', 'https://host.test/a?b'], ['URLSearchParams', 'a=1'], ['Request', 'https://host.test/'], ['Response', 'x'],
	 ['Blob', ['x']], ['File', ['x'], 'f'], ['FileReader'], ['TextEncoder'], ['TextDecoder'], ['AbortController'], ['TaskController'], ['EventTarget'],
	 ['Event', 'a'], ['CustomEvent', 'a'], ['UIEvent', 'a'], ['MouseEvent', 'a'], ['KeyboardEvent', 'a'], ['PointerEvent', 'a'], ['FocusEvent', 'a'],
	 ['InputEvent', 'a'], ['CompositionEvent', 'a'], ['WheelEvent', 'a'], ['ProgressEvent', 'a'], ['ErrorEvent', 'a'], ['MessageEvent', 'a'], ['CloseEvent', 'a'],
	 ['HashChangeEvent', 'a'], ['PopStateEvent', 'a'], ['PageTransitionEvent', 'a'], ['StorageEvent', 'a'], ['DragEvent', 'a'], ['ClipboardEvent', 'a'],
	 ['AnimationEvent', 'a'], ['TransitionEvent', 'a'], ['PromiseRejectionEvent', 'a', { promise: Promise.resolve() }], ['SubmitEvent', 'a'],
	 ['FormDataEvent', 'formdata', { formData: new FormData() }], ['ToggleEvent', 'a'], ['Animation'], ['KeyframeEffect', el('div'), [], 1], ['DocumentTimeline'],
	 ['MutationObserver', function () {}], ['IntersectionObserver', function () {}], ['ResizeObserver', function () {}], ['PerformanceObserver', function () {}],
	 ['DOMParser'], ['XMLSerializer'], ['XPathEvaluator'], ['Range'], ['StaticRange', { startContainer: doc, startOffset: 0, endContainer: doc, endOffset: 0 }],
	 ['Document'], ['DocumentFragment'], ['Text', 'x'], ['Comment', 'x'], ['Image'], ['Audio'], ['Option'], ['OffscreenCanvas', 2, 2], ['ImageData', 1, 1], ['Path2D'],
	 ['DOMMatrix'], ['DOMMatrixReadOnly'], ['DOMPoint'], ['DOMPointReadOnly'], ['DOMRect'], ['DOMRectReadOnly'], ['DOMQuad'], ['DOMException', 'm'],
	 ['FontFace', 'f', 'url(data:,)'], ['CSSStyleSheet'], ['CSSUnitValue', 1, 'px'], ['DataTransfer'], ['MessageChannel'], ['BroadcastChannel', 'c'],
	 ['ReadableStream'], ['WritableStream'], ['TransformStream'], ['TextEncoderStream'], ['TextDecoderStream'], ['CompressionStream', 'gzip'],
	 ['DecompressionStream', 'gzip'], ['ByteLengthQueuingStrategy', { highWaterMark: 1 }], ['CountQueuingStrategy', { highWaterMark: 1 }],
	 ['URLPattern', { pathname: '/a' }], ['Highlight'], ['MediaSource'], ['VTTCue', 0, 1, 'a']].forEach(function (entry) {
		make[entry[0]] = function () { return Reflect.construct(window[entry[0]], entry.slice(1)); };
	});
	// The ones a method or an attribute gives.
	Object.assign(make, {
		XMLHttpRequestUpload: function () { return new XMLHttpRequest().upload; },
		SearchParamsOfURL: function () { return new URL('https://host.test/a?b').searchParams; },
		HeadersIterator: function () { return new Headers().entries(); },
		SearchIterator: function () { return new URLSearchParams().keys(); },
		AbortSignal: function () { return new AbortController().signal; },
		AbortSignalAbort: function () { return AbortSignal.abort(); },
		AbortSignalAny: function () { return AbortSignal.any([]); },
		TaskSignal: function () { return new TaskController().signal; },
		ElementAnimate: function () { return el('div').animate([], 1); },
		Timeline: function () { return doc.timeline; },
		Selection: function () { return getSelection(); },
		TreeWalker: function () { return doc.createTreeWalker(doc); },
		NodeIterator: function () { return doc.createNodeIterator(doc); },
		HTMLDocument: function () { return doc.implementation.createHTMLDocument(''); },
		Attr: function () { return doc.createAttribute('a'); },
		ShadowRoot: function () { return el('div').attachShadow({ mode: 'open' }); },
		ElementInternals: function () { return internals('x-own'); },
		CustomStateSet: function () { return internals('x-own-state').states; },
		CanvasRenderingContext2D: function () { return el('canvas').getContext('2d'); },
		CSSStyleDeclaration: function () { return el('div').style; },
		ComputedStyle: function () { return getComputedStyle(doc.documentElement); },
		CSSStyleRule: function () { return sheet('a{}'); },
		CSSMediaRule: function () { return sheet('@media screen{a{}}'); },
		CSSKeyframesRule: function () { return sheet('@keyframes k{from{}}'); },
		CSSKeyframeRule: function () { return sheet('@keyframes k{from{}}').cssRules[0]; },
		CSSFontFaceRule: function () { return sheet('@font-face{font-family:a}'); },
		CSSPositionTryRule: function () { return sheet('@position-try --a{top:0}'); },
		CSSPositionTryDescriptors: function () { return sheet('@position-try --a{top:0}').style; },
		CSSRuleList: function () { return new CSSStyleSheet().cssRules; },
		MediaList: function () { return new CSSStyleSheet().media; },
		CSSStyleValue: function () { return CSSStyleValue.parse('width', '1px'); },
		StylePropertyMap: function () { return el('div').attributeStyleMap; },
		DOMTokenList: function () { return el('div').classList; },
		NamedNodeMap: function () { return el('div').attributes; },
		HTMLCollection: function () { return doc.getElementsByTagName('nothing'); },
		NodeList: function () { return doc.querySelectorAll('nothing'); },
		FileList: function () { var i = el('input'); i.type = 'file'; return i.files; },
		DataTransferItemList: function () { return new DataTransfer().items; },
		DataTransferItem: function () { var d = new DataTransfer(); d.items.add('a', 'text/plain'); return d.items[0]; },
		MessagePort: function () { return new MessageChannel().port1; },
		ReadableStreamReader: function () { return new ReadableStream().getReader(); },
		WritableStreamWriter: function () { return new WritableStream().getWriter(); },
		MediaQueryList: function () { return matchMedia('screen'); },
		TextTrack: function () { return el('video').addTextTrack('subtitles'); },
		TextTrackList: function () { return el('video').textTracks; },
		TimeRanges: function () { return el('video').buffered; },
		ValidityState: function () { return el('input').validity; },
		ViewTransition: function () { return doc.startViewTransition(); },
		ImageBitmapPromise: function () { return createImageBitmap(new ImageData(1, 1)); },
		WebSocket: function () { var w = new WebSocket('ws://127.0.0.1:9/'); w.close(); return w; },
		EventSource: function () { var w = new EventSource('http://127.0.0.1:9/'); w.close(); return w; },
		TrustedTypePolicy: function () { return trustedTypes.createPolicy('own', {}); },
		History: function () { return history; },
		Navigator: function () { return navigator; },
		Performance: function () { return performance; },
		Screen: function () { return screen; },
		Storage: function () { return sessionStorage; },
		Crypto: function () { return crypto; },
		Clipboard: function () { return navigator.clipboard; },
		CookieStore: function () { return cookieStore; },
		Permissions: function () { return navigator.permissions; },
		Scheduler: function () { return scheduler; },
		VisualViewport: function () { return visualViewport; },
		FontFaceSet: function () { return doc.fonts; },
		CustomElementRegistry: function () { return customElements; }
	});
	['div', 'input', 'a', 'form', 'select', 'textarea', 'video', 'canvas', 'dialog', 'iframe', 'script', 'template'].forEach(function (name) {
		make['element ' + name] = function () { return el(name); };
	});
	// The list as it is: these are still seen, and are to be taken out of it as they are hidden.
	var animation = '_effect _timeline _state _ready _finished _told _queued _timer _start _hold _rate _pendingRate _pending _frameAsked _replace _nid _shownOn ' +
		'_auto _rangeStart _rangeEnd _rs _re _rangeSample _retimed _offsetsKey _parked _sent _sentEdge _cssKind id';
	var rule = '_kind _sheet _parent _src _prelude _commit _text _id';
	var known = {
		AnimationEvent: '_name _elapsed _pseudo', TransitionEvent: '_property _elapsed _pseudo', FormDataEvent: '_formData',
		Animation: animation, ElementAnimate: animation, KeyframeEffect: '_target _keyframes _named _timing _composite _pseudo _anim',
		DocumentTimeline: '_origin', Timeline: '_origin',
		MediaSource: '_id _state _element _sb _active', TimeRanges: '_r',
		ViewTransition: '_ready _done _finished _phase _held _types', History: '__zedHistory', CookieStore: 'addEventListener removeEventListener',
		CSSStyleRule: rule + ' _children _declText', CSSMediaRule: rule + ' _children', CSSKeyframesRule: rule + ' _children _indexed',
		CSSKeyframeRule: '_kind _sheet _parent _commit _text _prelude _declText', CSSFontFaceRule: rule + ' _rawList',
		CSSPositionTryRule: rule + ' _tryDecls', CSSPositionTryDescriptors: '_rule _st'
	};
	var count = 0;
	Object.keys(make).forEach(function (name) {
		var object, allowed = (known[name] || '').split(' ');
		try { object = make[name](); } catch (error) { check(name + ' cannot be made: ' + error, false); return; }
		for (var p = Object.getPrototypeOf(object); p && p !== Object.prototype; p = Object.getPrototypeOf(p)) hidden(name + ' prototype', p);
		Reflect.ownKeys(object).forEach(function (key) {
			if (typeof key === 'string' && /^\d+$/.test(key)) return;
			if (key === 'isTrusted' && object instanceof Event) return;
			if (key === 'location' && object instanceof Document) return;
			count++;
			check('own ' + name + '.' + String(key), allowed.indexOf(String(key)) >= 0);
		});
	});
	console.log('OWN ' + count);
})();
check('few operations: ' + operations, operations > 1200);
check('few interfaces: ' + interfaces, interfaces > 300);
setTimeout(function () {
	check('observer delivery: ' + delivered.join(';'), delivered.join(';') === 'first,secondtruetrue');
	console.log('DONE ' + operations + ' ' + interfaces);
}, 30);
</script>
HTML

timeout 60 "$browser" --run --settle-ms=100 "$work/test.html" > "$work/out.txt" 2>&1
grep '^FAIL' "$work/out.txt"
failed=$(grep -c '^FAIL' "$work/out.txt")
grep '^DONE' "$work/out.txt"
grep '^OWN' "$work/out.txt"
if [ "$failed" -eq 0 ] && grep -q '^DONE' "$work/out.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
