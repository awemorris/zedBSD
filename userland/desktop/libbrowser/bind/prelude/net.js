// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

// The network objects of the web platform written in the page's own language: fetch, Headers,
// Request, Response, Blob, File, FileReader, FormData, TextEncoder, TextDecoder, XMLHttpRequest, sendBeacon.
// bind/prelude.c runs this over a few natives: send(method, url, headerLines, body, callback, credentials, mode, referrer,
// referrerPolicy, redirect, cache, progress, upload, preflight, keepalive, blob, eventSource) starts a request (the page's loader; callback(error, status, url, headerLines, bodyBuffer,
// type) is called on the page's event loop, type 0 basic, 1 cors, 2 opaque, 3 opaqueredirect; progress(0, status, url, headerLines,
// type) tells of the head of a response that is still coming and progress(1, buffer) of the next part of its body, before callback,
// which still has the whole body (the parts are its start); the body
// of a request is a string, sent as UTF-8, or an ArrayBuffer or a view, sent as its bytes; blob is the [bytes, type] record captured
// for a blob: URL when the request was constructed, or null; a response's body is an ArrayBuffer),
// cancel(id) drops it, eventSources(delta) counts the window's EventSource and WebSocket objects that are not closed,
// socketOpen(url, protocols, callback), socketSend(id, value), socketClose(id, code, reason), socketSize(value) and
// socketDrop(id) are WebSocket's connections (bind/websocket.c),
// refusedError is the callback's error of a request a policy refused, syncGet(url) is a blocking GET as [url, buffer], syncSend(method, url, headers, body, credentials, mode, blob)
// a blocking request of any method for a synchronous XMLHttpRequest as [status, url, headerLines, buffer],
// objectUrlRecord(url) returns the [bytes, type] record of the Blob an object URL names or null, and
// decode(buffer) reads bytes as UTF-8 text (a byte order mark at the start is dropped),
// headerLine(name, value) makes one line of a request's headers and throws a TypeError for a name or a value that would
// make more than one,
// decodeText(buffer, label, sniff) reads bytes in the encoding a label names (sniff 1: an HTML meta prescan, 2: an XML
// declaration, when the label names none) as [text, encodingNumber], integrityMatches(metadata, buffer) tells whether bytes
// match integrity metadata, and
// parseDocument(text, type, unsafe, url, mime, encodingNumber) makes the document of a response (null when the XML is not well formed),
// and setWasmSource(function) keeps the function(source, done, failed) that reads a response for WebAssembly's streaming forms.
// The native send drops the forbidden request-headers of Fetch from a script's lines and adds the Referer (the host adds the Origin).
// tools/gen-prelude.py makes bind/prelude-net.inc from this file.
(function (native, g) {
  'use strict';
  // Object.defineProperty as it is before the page's scripts run (the descriptors have no prototype for the page to add members to).
  var OBJECT_DEFINE_PROPERTY = native.shared.defineProperty;
  var BRAND_PLATFORM = native.shared.brandPlatform;
  // A platform object's state is one record in a slot of its interface that no script sees (head.js's PRIVATE_SLOT).
  var PRIVATE_SLOT = native.shared.slot;
  var pairIterators = native.shared.pairIterators, pairsForEach = native.shared.pairsForEach;
  var CLONE_HELPERS = native.shared.clone;
  var NET_UINT8_ARRAY = Uint8Array, NET_DATE_NOW = Date.now, NET_DATE = Date;
  var NET_TA_PROTO = Object.getPrototypeOf(Uint8Array.prototype);
  var NET_TA_BUFFER = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(NET_TA_PROTO, 'buffer').get);
  var NET_TA_BYTE_OFFSET = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(NET_TA_PROTO, 'byteOffset').get);
  var NET_TA_BYTE_LENGTH = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(NET_TA_PROTO, 'byteLength').get);
  var NET_AB_SLICE = Function.prototype.call.bind(ArrayBuffer.prototype.slice);
  // The prelude's def (a member of the web platform; an interface object put on the global object is kept for publishMembers).
  var def = native.shared.def;
  var IS_SIGNAL = native.shared.isSignal, SAFE_ABORT_CONTROLLER = g.AbortController,
      SYMBOL_ITERATOR = Symbol.iterator,
      SAFE_ABORT_SIGNAL_ANY = g.AbortSignal && typeof g.AbortSignal.any === 'function' ? g.AbortSignal.any.bind(g.AbortSignal) : null;
  function hidden(o, name, v) { OBJECT_DEFINE_PROPERTY(o, name, { __proto__: null, value: v, writable: true, configurable: true, enumerable: false }); }
  function tag(C, name) { OBJECT_DEFINE_PROPERTY(C.prototype, Symbol.toStringTag, { __proto__: null, value: name, configurable: true }); }
  // A signal of its own that aborts when signal does (SAFE_ABORT_SIGNAL_ANY of it alone, which walks no Array iterator of the page).
  function followSignal(signal) {
    var list = { __proto__: null }, given = false;
    if (signal === null || SAFE_ABORT_SIGNAL_ANY === null) return new SAFE_ABORT_CONTROLLER().signal;
    list[SYMBOL_ITERATOR] = function () {
      return { __proto__: null, next: function () {
        var done = given;
        given = true;
        return { __proto__: null, done: done, value: done ? undefined : signal };
      } };
    };
    return SAFE_ABORT_SIGNAL_ANY(list);
  }
  function lower(s) { return STRING_LOWER(SAFE_STRING(s)); }
  // The base URL a relative URL of a script's request resolves against: the document's (its <base> counted), or a worker's script's.
  function apiBase() {
    var base = native.scopeBase();
    if (base !== null) return base;
    return g.document ? g.document.baseURI : g.location.href;
  }
  // The URL class and its getters as they are before a page's scripts run (a page may replace the global and the members of its prototype):
  // the address a request goes to is made and read through them.
  var SAFE_URL = g.URL, URL_HREF = SAFE_URL ? Function.prototype.call.bind(Object.getOwnPropertyDescriptor(SAFE_URL.prototype, 'href').get) : null,
      URL_PROTOCOL = SAFE_URL ? Function.prototype.call.bind(Object.getOwnPropertyDescriptor(SAFE_URL.prototype, 'protocol').get) : null;
  function absoluteURL(url, base) { return URL_HREF(new SAFE_URL(url, base)); }
  // Whether a URL is of a web resource (http or https).
  function isWebURL(url, base) { var p = URL_PROTOCOL(new SAFE_URL(url, base)); return p === 'http:' || p === 'https:'; }
  var KEY = {};
  // The timers this file's own tasks are queued with: timers of their own, with numbers a page's clearTimeout does not reach.
  var SET_TIMEOUT = native.setOwnTimer, CLEAR_TIMEOUT = native.clearOwnTimer;
  // The microtask queue, the promises, the listeners and the events of this file's own tasks, taken as the timers are.
  var UNCURRY = Function.prototype.bind.bind(Function.prototype.call), QUEUE_MICROTASK = g.queueMicrotask, SAFE_EVENT = g.Event, REFLECT_APPLY = Reflect.apply;
  var SAFE_PROMISE = Promise, PROMISE_THEN = UNCURRY(Promise.prototype.then), PROMISE_RESOLVE = Promise.resolve.bind(Promise), PROMISE_REJECT = Promise.reject.bind(Promise);
  var EVENT_TARGET_ADD = UNCURRY(EventTarget.prototype.addEventListener), EVENT_TARGET_REMOVE = UNCURRY(EventTarget.prototype.removeEventListener),
      EVENT_TARGET_DISPATCH = UNCURRY(EventTarget.prototype.dispatchEvent);
  // Dispatches an event the browser fires (it is trusted) of a type; one a page's own constructor made instead, or a target or
  // event of another kind, goes as a script's.
  function fireOwn(target, ev, type) {
    try { return native.fire(target, ev, type); } catch (e) { }
    return EVENT_TARGET_DISPATCH(target, ev);
  }
  // The built-ins a request is checked with, taken before any script of the page runs.  String's replace and split look
  // RegExp's members up as the page has them even when taken here, so the checks go through a string by its indexes.
  var SAFE_STRING = String, SAFE_TYPE_ERROR = TypeError, SAFE_DOM_EXCEPTION = g.DOMException, REGEXP_EXEC = UNCURRY(RegExp.prototype.exec);
  var STRING_LOWER = UNCURRY(String.prototype.toLowerCase), STRING_UPPER = UNCURRY(String.prototype.toUpperCase),
      STRING_SLICE = UNCURRY(String.prototype.slice), STRING_INDEX_OF = UNCURRY(String.prototype.indexOf),
      STRING_CHAR_CODE_AT = UNCURRY(String.prototype.charCodeAt);
  function REGEXP_TEST(re, s) { return REGEXP_EXEC(re, s) !== null; }
  // Whether v is one of the strings of a list of this file's own.
  function oneOf(list, v) { var i; for (i = 0; i < list.length; i++) if (list[i] === v) return true; return false; }
  // Whether a UTF-16 unit is HTTP whitespace (tab, LF, CR or space), and a string less that whitespace at its ends.
  function isHTTPSpace(c) { return c === 9 || c === 10 || c === 13 || c === 32; }
  function trimHTTP(s) {
    var from = 0, to = s.length;
    while (from < to && isHTTPSpace(STRING_CHAR_CODE_AT(s, from))) from++;
    while (to > from && isHTTPSpace(STRING_CHAR_CODE_AT(s, to - 1))) to--;
    return STRING_SLICE(s, from, to);
  }
  // The event handlers (onload and the like) of XMLHttpRequest and FileReader, by object and type: each is { f: the function,
  // t: native.incumbent() of the script that set it, l: the listener that calls f with that script's realm as the incumbent (HTML's
  // callback context) }. The listener is added where the handler was first set, so it runs in its place among the other listeners;
  // a new value keeps the place, and null takes the listener away (the next value is added at the end).
  var OWN_HANDLERS = new WeakMap(), OBJECT_CREATE = Object.create, WEAK_MAP_GET = Function.prototype.call.bind(WeakMap.prototype.get), WEAK_MAP_SET = Function.prototype.call.bind(WeakMap.prototype.set);
  function ownHandlers(proto, types) {
    types.forEach(function (type) {
      OBJECT_DEFINE_PROPERTY(proto, 'on' + type, { __proto__: null,
        get: function () { var all = WEAK_MAP_GET(OWN_HANDLERS, this), h = all && all[type]; return h ? h.f : null; },
        set: function (v) {
          var self = this, all = WEAK_MAP_GET(OWN_HANDLERS, this), h = all && all[type];
          if (typeof v !== 'function' && (typeof v !== 'object' || v === null)) v = null;
          if (v === null) {
            if (h) { EVENT_TARGET_REMOVE(this, type, h.l); all[type] = null; }
            return;
          }
          if (h) { h.f = v; h.t = native.incumbent(); return; }
          h = { f: v, t: native.incumbent(), l: null };
          h.l = function (e) {
            if (typeof h.f !== 'function') return;
            if (native.callAs(h.t, h.f, self, e) === false) e.preventDefault();
          };
          EVENT_TARGET_ADD(this, type, h.l);
          if (!all) { all = OBJECT_CREATE(null); WEAK_MAP_SET(OWN_HANDLERS, this, all); }
          all[type] = h;
        },
        configurable: true, enumerable: true
      });
    });
  }
  var STATUS_TEXT = { 200: 'OK', 201: 'Created', 202: 'Accepted', 204: 'No Content', 205: 'Reset Content', 206: 'Partial Content', 301: 'Moved Permanently',
    302: 'Found', 303: 'See Other', 304: 'Not Modified', 307: 'Temporary Redirect', 308: 'Permanent Redirect', 400: 'Bad Request',
    401: 'Unauthorized', 403: 'Forbidden', 404: 'Not Found', 405: 'Method Not Allowed', 408: 'Request Timeout', 409: 'Conflict',
    410: 'Gone', 413: 'Payload Too Large', 429: 'Too Many Requests', 500: 'Internal Server Error', 501: 'Not Implemented',
    502: 'Bad Gateway', 503: 'Service Unavailable', 504: 'Gateway Timeout' };

  // ---- TextEncoder and TextDecoder (UTF-8)
  function utf8Encode(str) {
    var out = [], i, c, d;
    str = String(str);
    for (i = 0; i < str.length; i++) {
      c = str.charCodeAt(i);
      if (c >= 0xd800 && c < 0xdc00 && i + 1 < str.length) {
        d = str.charCodeAt(i + 1);
        if (d >= 0xdc00 && d < 0xe000) { c = 0x10000 + ((c - 0xd800) << 10) + (d - 0xdc00); i++; }
      }
      if (c >= 0xd800 && c < 0xe000) c = 0xfffd;
      if (c < 0x80) out.push(c);
      else if (c < 0x800) out.push(0xc0 | (c >> 6), 0x80 | (c & 63));
      else if (c < 0x10000) out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
      else out.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 63), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
    }
    return new Uint8Array(out);
  }
  function utf8Decode(bytes) {
    var out = '', i = 0, n = bytes.length, c, e, parts = [];
    while (i < n) {
      c = bytes[i++];
      if (c < 0x80) { out += String.fromCharCode(c); }
      else if (c >= 0xc2 && c < 0xe0 && i < n && (bytes[i] & 0xc0) === 0x80) { out += String.fromCharCode(((c & 31) << 6) | (bytes[i++] & 63)); }
      else if (c >= 0xe0 && c < 0xf0 && i + 1 < n && (bytes[i] & 0xc0) === 0x80 && (bytes[i + 1] & 0xc0) === 0x80) {
        e = ((c & 15) << 12) | ((bytes[i] & 63) << 6) | (bytes[i + 1] & 63); i += 2;
        out += (e >= 0x800 && (e < 0xd800 || e > 0xdfff)) ? String.fromCharCode(e) : '�';
      } else if (c >= 0xf0 && c < 0xf5 && i + 2 < n && (bytes[i] & 0xc0) === 0x80 && (bytes[i + 1] & 0xc0) === 0x80 && (bytes[i + 2] & 0xc0) === 0x80) {
        e = ((c & 7) << 18) | ((bytes[i] & 63) << 12) | ((bytes[i + 1] & 63) << 6) | (bytes[i + 2] & 63); i += 3;
        if (e >= 0x10000 && e < 0x110000) { e -= 0x10000; out += String.fromCharCode(0xd800 + (e >> 10), 0xdc00 + (e & 1023)); }
        else out += '�';
      } else { out += '�'; }
      if (out.length > 8192) { parts.push(out); out = ''; }
    }
    parts.push(out);
    return parts.join('');
  }
  // The body of a Request or a Response is its "source": null (none), a string, or a Uint8Array nobody writes to.
  function bodyText(src) { return src === null ? '' : typeof src === 'string' ? src : native.decode(src); }
  // The charset parameter of a media type, in lower case, or null when there is none.
  function mimeCharset(type) {
    var parts = String(type === null || type === undefined ? '' : type).split(';'), i, m;
    for (i = 1; i < parts.length; i++) {
      m = /^\s*charset\s*=\s*(.*?)\s*$/i.exec(parts[i]);
      if (m) return m[1].replace(/^"(.*)"$/, '$1').replace(/^\s+|\s+$/g, '').toLowerCase();
    }
    return null;
  }
  // The essence of a media type (type/subtype in lower case), or null when it is not a valid media type.
  function mimeEssence(type) {
    var m = /^[\t\n\r ]*([!#$%&'*+\-.^_`|~0-9A-Za-z]+)\/([!#$%&'*+\-.^_`|~0-9A-Za-z]+)[\t\n\r ]*(;|$)/.exec(String(type === null || type === undefined ? '' : type));
    return m ? (m[1] + '/' + m[2]).toLowerCase() : null;
  }
  function isXmlEssence(e) { return e === 'text/xml' || e === 'application/xml' || /\+xml$/.test(e); }
  // The MIME type of a data: URL (the part before the comma, less ";base64"), as its response's Content-Type.
  function dataUrlType(url) {
    var t = (/^data:([^,]*)/i.exec(url) || [0, ''])[1].replace(/^[\t\n\f\r ]+|[\t\n\f\r ]+$/g, '');
    t = t.replace(/;[ ]*base64$/i, '');
    if (t.charAt(0) === ';') t = 'text/plain' + t;
    return mimeEssence(t) !== null ? t : 'text/plain;charset=US-ASCII';
  }
  function bodyBytes(src) { return src === null ? new Uint8Array(0) : typeof src === 'string' ? utf8Encode(src) : copyBytes(src); }
  function concatBytes(list) {
    var total = 0, out, at = 0;
    list.forEach(function (b) { total += b.length; });
    out = new Uint8Array(total);
    list.forEach(function (b) { out.set(b, at); at += b.length; });
    return out;
  }
  if (!g.TextEncoder) {
    class TextEncoder {
      get encoding() { return 'utf-8'; }
      encode(s) { return utf8Encode(s === undefined ? '' : s); }
      encodeInto(s, dest) { var b = utf8Encode(s), n = Math.min(b.length, dest.length), i; for (i = 0; i < n; i++) dest[i] = b[i]; return { read: s.length, written: n }; }
    }
    def(g, 'TextEncoder', TextEncoder);
  }
  if (!g.TextDecoder) {
    class TextDecoder {
      constructor(label) { hidden(this, '_label', label === undefined ? 'utf-8' : lower(label)); }
      get encoding() { return this._label === 'utf8' ? 'utf-8' : this._label; }
      get fatal() { return false; }
      get ignoreBOM() { return false; }
      decode(input) {
        var b;
        if (input === undefined) return '';
        b = input instanceof ArrayBuffer ? new Uint8Array(input) : new Uint8Array(input.buffer, input.byteOffset, input.byteLength);
        if (b.length >= 3 && b[0] === 0xef && b[1] === 0xbb && b[2] === 0xbf) b = b.subarray(3);
        return utf8Decode(b);
      }
    }
    def(g, 'TextDecoder', TextDecoder);
  }

  // ---- Headers
  function normName(name) {
    name = SAFE_STRING(name);
    if (!REGEXP_TEST(/^[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/, name)) throw new SAFE_TYPE_ERROR("Failed to execute on 'Headers': Invalid name");
    return lower(name);
  }
  function normValue(value) {
    value = trimHTTP(SAFE_STRING(value));
    if (REGEXP_TEST(/[\0\r\n]/, value)) throw new SAFE_TYPE_ERROR("Failed to execute on 'Headers': Invalid value");
    return value;
  }
  // A header's value a page gives is bytes (WebIDL's ByteString): a character above U+00FF is none, and a TypeError.  What
  // comes from the network is not held to this (its text is kept as it was read), so normValue does not look.
  function byteString(value) {
    value = SAFE_STRING(value);
    if (REGEXP_TEST(/[^\x00-\xff]/, value)) throw new SAFE_TYPE_ERROR('String contains non ISO-8859-1 code point.');
    return value;
  }
  // A forbidden request-header (Fetch) is never sent for a script: the headers of a Request ignore it.
  var FORBIDDEN = ['accept-charset', 'accept-encoding', 'access-control-request-headers', 'access-control-request-method', 'connection',
    'content-length', 'cookie', 'cookie2', 'date', 'dnt', 'expect', 'host', 'keep-alive', 'origin', 'referer', 'set-cookie', 'te', 'trailer',
    'transfer-encoding', 'upgrade', 'via'];
  function forbiddenHeader(n, v) {
    var rest, at;
    if (oneOf(FORBIDDEN, n) || STRING_SLICE(n, 0, 6) === 'proxy-' || STRING_SLICE(n, 0, 4) === 'sec-') return true;
    if (n !== 'x-http-method' && n !== 'x-http-method-override' && n !== 'x-method-override') return false;
    // Each of the methods the value names, separated by commas.
    rest = SAFE_STRING(v);
    for (;;) {
      at = STRING_INDEX_OF(rest, ',');
      if (REGEXP_TEST(/^(connect|trace|track)$/i, trimHTTP(at < 0 ? rest : STRING_SLICE(rest, 0, at)))) return true;
      if (at < 0) return false;
      rest = STRING_SLICE(rest, at + 1);
    }
  }
  // The state of a Headers is { list, index, guard }: the entries in order and, by name, the first entry of each, so that a lookup
  // or a combining append does not walk the list.
  var HEADERS_SLOT = PRIVATE_SLOT('Headers');
  function headersOf(self) {
    var headers = HEADERS_SLOT.get(self);
    if (headers === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
    return headers;
  }
  function fillHeaders(self, init) {
    var headers = headersOf(self), list, i, p;
    if (init === undefined || init === null) return;
    if (init instanceof Headers) {
      // A guarded object takes the entries as append does, which drops the forbidden ones and (here) any a Headers object
      // would refuse; an unguarded one copies them as they are.
      list = headersOf(init).list;
      for (i = 0; i < list.length; i++) {
        p = list[i];
        if (headers.guard === 'none') { headersPush(headers, p[0], p[1]); continue; }
        try { headersAppend(headers, normName(p[0]), normValue(p[1])); } catch (e) { /* an entry the Headers object refuses is dropped */ }
      }
      return;
    }
    if (typeof init[Symbol.iterator] === 'function') {
      Array.from(init).forEach(function (p) {
        p = Array.from(p);
        if (p.length !== 2) throw new TypeError("Failed to construct 'Headers': Invalid value");
        self.append(p[0], p[1]);
      });
      return;
    }
    Object.keys(init).forEach(function (k) { self.append(k, init[k]); });
  }
  // The headers a no-cors request may carry (the no-CORS-safelisted request-headers of Fetch): these names, with a
  // CORS-safelisted value (at most 128 bytes, none of the unsafe bytes, a Content-Type of a form or plain text).
  var NO_CORS_NAMES = ['accept', 'accept-language', 'content-language', 'content-type'];
  var NO_CORS_TYPES = ['application/x-www-form-urlencoded', 'multipart/form-data', 'text/plain'];
  function noCorsSafelisted(n, v) {
    var at;
    if (!oneOf(NO_CORS_NAMES, n) || v.length > 128) return false;
    if (n === 'accept-language' || n === 'content-language') return REGEXP_TEST(/^[0-9A-Za-z *,\-.;=]*$/, v);
    if (REGEXP_TEST(/[\x00-\x08\x0a-\x1f"():<>?@\[\\\]{}\x7f]/, v)) return false;
    if (n === 'accept') return true;
    // A Content-Type is judged by its essence, before any parameter.
    at = STRING_INDEX_OF(v, ';');
    return oneOf(NO_CORS_TYPES, lower(trimHTTP(at < 0 ? v : STRING_SLICE(v, 0, at))));
  }
  function requestHeaders(init, guard) { var h = new Headers(); headersOf(h).guard = guard || 'request'; fillHeaders(h, init); return h; }
  function responseHeaders(init) { var h = new Headers(); headersOf(h).guard = 'response'; fillHeaders(h, init); return h; }
  // A page may neither read nor write the cookies of a response, and the headers of a response from the network are read-only.
  var FORBIDDEN_RESPONSE = ['set-cookie', 'set-cookie2'];
  function headersWrite(headers, op, n) {
    if (headers.guard === 'immutable') throw new TypeError("Failed to execute '" + op + "' on 'Headers': Headers are immutable");
    return !(headers.guard === 'response' && oneOf(FORBIDDEN_RESPONSE, n));
  }
  function headersPush(headers, n, v) {
    var p = [n, v];
    headers.list.push(p);
    if (!headers.index.has(n)) headers.index.set(n, p);
  }
  // What append does once the name and the value are converted; the headers that come from the network are taken here too.
  function headersAppend(headers, n, v) {
    var p;
    if (!headersWrite(headers, 'append', n)) return;
    if (headers.guard === 'request' && forbiddenHeader(n, v)) return;
    p = headers.index.get(n);
    if (headers.guard === 'request-no-cors' && !noCorsSafelisted(n, p !== undefined ? p[1] + ', ' + v : v)) return;
    if (p !== undefined && n !== 'set-cookie') { p[1] += ', ' + v; return; }
    headersPush(headers, n, v);
  }
  // The pairs a walk of a Headers goes over: a copy of its list, sorted by name.
  function headerPairs(self) { return headersOf(self).list.map(function (p) { return [p[0], p[1]]; }).sort(function (a, b) { return a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0; }); }
  var headerIterator = pairIterators('Headers', headerPairs);
  class Headers {
    constructor(init = undefined) {
      BRAND_PLATFORM(this, 'Headers');
      HEADERS_SLOT.put(this, { __proto__: null, list: [], index: new Map(), guard: 'none' });
      fillHeaders(this, init);
    }
    append(name, value) {
      var headers = headersOf(this), n = normName(name), v = normValue(byteString(value));
      headersAppend(headers, n, v);
    }
    delete(name) {
      var headers = headersOf(this), n = normName(name);
      if (!headersWrite(headers, 'delete', n)) return;
      if (headers.guard === 'request' && forbiddenHeader(n, '')) return;
      if (headers.guard === 'request-no-cors' && NO_CORS_NAMES.indexOf(n) < 0 && n !== 'range') return;
      headers.list = headers.list.filter(function (p) { return p[0] !== n; });
      headers.index.delete(n);
    }
    get(name) {
      var headers = headersOf(this), n = normName(name), p = headers.index.get(n);
      if (p === undefined) return null;
      // The entries of set-cookie are kept apart (getSetCookie lists them), but a get joins them like any other name.
      if (n === 'set-cookie') return headers.list.filter(function (q) { return q[0] === n; }).map(function (q) { return q[1]; }).join(', ');
      return p[1];
    }
    getSetCookie() { return headersOf(this).list.filter(function (p) { return p[0] === 'set-cookie'; }).map(function (p) { return p[1]; }); }
    has(name) { var headers = headersOf(this); return headers.index.has(normName(name)); }
    set(name, value) {
      var headers = headersOf(this), n = normName(name), v = normValue(byteString(value)), i, p = [n, v], found = false, out = [];
      if (!headersWrite(headers, 'set', n)) return;
      if (headers.guard === 'request' && forbiddenHeader(n, v)) return;
      if (headers.guard === 'request-no-cors' && !noCorsSafelisted(n, v)) return;
      if (!headers.index.has(n)) { headersPush(headers, n, v); return; }
      for (i = 0; i < headers.list.length; i++) {
        if (headers.list[i][0] === n) { if (!found) { out.push(p); found = true; } }
        else out.push(headers.list[i]);
      }
      headers.list = out;
      headers.index.set(n, p);
    }
    forEach(fn, thisArg = undefined) { pairsForEach('Headers', this, headerPairs, fn, thisArg); }
    entries() { return headerIterator(this, -1); }
    keys() { return headerIterator(this, 0); }
    values() { return headerIterator(this, 1); }
  }
  def(Headers.prototype, Symbol.iterator, Headers.prototype.entries);
  tag(Headers, 'Headers');
  function headerLines(self) {
    var list = headersOf(self).list, out = '', i, p;
    // Each line is made by the native, which refuses one that would read as two once they are joined.
    for (i = 0; i < list.length; i++) { p = list[i]; out += native.headerLine(p[0], p[1]); }
    return out;
  }
  function parseHeaderLines(text) {
    var h = new Headers(), headers = headersOf(h);
    String(text || '').split('\n').forEach(function (line) {
      var i = line.indexOf(':');
      if (i <= 0) return;
      try { headersAppend(headers, normName(line.slice(0, i)), normValue(line.slice(i + 1))); } catch (e) { /* a header the Headers object refuses is dropped */ }
    });
    return h;
  }

  // ---- Blob and File
  // A Blob holds bytes, which nothing writes to after it is made.
  function copyBytes(view) { var out = new Uint8Array(view.length); out.set(view); return out; }
  // The state of a Blob or a File is one record that no script sees, which is also its brand: { bytes, type, isFile, name,
  // modified, path } (name, modified and path are a File's; path is that in the folder it was chosen with, "" for none).  It
  // is what a copy of one is made from, and a Blob of this window or of a frame's has it.
  var BLOB_SLOT = PRIVATE_SLOT('Blob');
  function blobOf(self) {
    var record = BLOB_SLOT.get(self);
    if (record === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
    return record;
  }
  function isFileValue(v) {
    var record = BLOB_SLOT.get(v);
    return record !== undefined && record.isFile;
  }
  function fileOf(self) {
    if (!isFileValue(self)) throw new SAFE_TYPE_ERROR('Illegal invocation');
    return BLOB_SLOT.get(self);
  }
  // What text, arrayBuffer and bytes of a Blob answer: read of its bytes, or a rejection for a value that is no Blob.
  function blobRead(self, read) {
    var record = BLOB_SLOT.get(self);
    if (record === undefined) return PROMISE_REJECT(new SAFE_TYPE_ERROR('Illegal invocation'));
    return PROMISE_RESOLVE(read(record.bytes));
  }
  // The record of a Blob or a File, null for another value: createImageBitmap (image-bitmap.js), the clipboard and
  // URL.createObjectURL read a Blob through this.
  native.shared.blobRecord = function (v) {
    var record = BLOB_SLOT.get(v);
    return record === undefined ? null : record;
  };
  // UTF-8 bytes as text, a byte order mark at the start dropped: what a write of a text form reads a Blob with.
  native.shared.decodeUtf8 = function (bytes) { return native.decode(bytes); };
  function partBytes(p) {
    var record = BLOB_SLOT.get(p);
    if (record !== undefined) return record.bytes;
    if (p instanceof ArrayBuffer) return new Uint8Array(p);
    if (ArrayBuffer.isView(p)) return new Uint8Array(p.buffer, p.byteOffset, p.byteLength);
    return utf8Encode(p);
  }
  function blobType(t) {
    // A type with a character outside U+0020 to U+007E is dropped (File API, the Blob constructor).
    t = t === undefined ? '' : SAFE_STRING(t);
    return REGEXP_TEST(/^[\x20-\x7e]*$/, t) ? lower(t) : '';
  }
  class Blob {
    constructor(parts = undefined, options) {
      var list = [], total = 0, bytes, at = 0, type;
      if (parts !== undefined && parts !== null) {
        if (typeof parts !== 'object' || typeof parts[Symbol.iterator] !== 'function')
          throw new TypeError("Failed to construct 'Blob': The provided value cannot be converted to a sequence.");
        Array.from(parts).forEach(function (p) { var b = partBytes(p); list.push(b); total += b.length; });
      }
      bytes = new NET_UINT8_ARRAY(total);
      list.forEach(function (b) { bytes.set(b, at); at += b.length; });
      type = blobType(options && options.type);
      BLOB_SLOT.put(this, { __proto__: null, bytes: bytes, type: type, isFile: false, name: '', modified: 0, path: '' });
      BRAND_PLATFORM(this, 'Blob');
    }
    get size() { return blobOf(this).bytes.length; }
    get type() { return blobOf(this).type; }
    text() { return blobRead(this, utf8Decode); }
    arrayBuffer() { return blobRead(this, function (bytes) { return copyBytes(bytes).buffer; }); }
    bytes() { return blobRead(this, copyBytes); }
    // The bytes as a byte stream: one chunk (a copy) when it is first read, then the end; an empty Blob only ends.
    stream() {
      var src = blobOf(this).bytes;
      return new ReadableStreamClass({
        type: 'bytes',
        pull: function (c) {
          if (src.length > 0) native.shared.byteStream.enqueue(c, copyBytes(src));
          native.shared.byteStream.close(c);
        },
        cancel: function () { }
      });
    }
    slice(start = undefined, end, type) {
      var bytes = blobOf(this).bytes, n = bytes.length, s = start === undefined ? 0 : Math.trunc(Number(start)) || 0, e = end === undefined ? n : Math.trunc(Number(end)) || 0;
      if (s < 0) s = Math.max(n + s, 0);
      if (e < 0) e = Math.max(n + e, 0);
      s = Math.min(s, n); e = Math.min(e, n);
      return new Blob([bytes.subarray(s, Math.max(s, e))], { type: type });
    }
  }
  class File extends Blob {
    constructor(parts, name, options = undefined) {
      var nameStr, modifiedVal, record;
      super(parts, options);
      nameStr = SAFE_STRING(name);
      modifiedVal = options && options.lastModified !== undefined ? options.lastModified : NET_DATE_NOW();
      record = blobOf(this);
      record.isFile = true; record.name = nameStr; record.modified = modifiedVal;
      BRAND_PLATFORM(this, 'File');
    }
    get name() { return fileOf(this).name; }
    get lastModified() { return fileOf(this).modified; }
    get lastModifiedDate() { return new NET_DATE(fileOf(this).modified); }
    // The path of a File in the folder it was chosen with, the folder's name first; "" for another.
    get webkitRelativePath() { return fileOf(this).path; }
  }
  tag(File, 'File');
  tag(Blob, 'Blob');
  if (!g.Blob) def(g, 'Blob', Blob);
  if (!g.File) def(g, 'File', File);
  // What clipboard.js makes a Blob or a File with, its bytes put in directly: not through a sequence of parts, which a page's Array
  // could change.
  function cloneBytes(view) {
    var off = NET_TA_BYTE_OFFSET(view);
    return new NET_UINT8_ARRAY(NET_AB_SLICE(NET_TA_BUFFER(view), off, off + NET_TA_BYTE_LENGTH(view)));
  }
  function filled(blob, part, type) {
    var record = blobOf(blob);
    record.bytes = copyBytes(partBytes(part));
    record.type = blobType(type);
    return blob;
  }
  native.shared.makeBlob = function (part, type) { return filled(new Blob(), part, type); };
  native.shared.makeFile = function (part, name, type) { return filled(new File(undefined, name), part, type); };
  CLONE_HELPERS.readBlob = native.shared.blobRecord;
  CLONE_HELPERS.makeBlob = function (bytes, type) {
    var b = new Blob(), record = blobOf(b);
    record.bytes = cloneBytes(bytes); record.type = blobType(type);
    return b;
  };
  CLONE_HELPERS.makeFile = function (bytes, name, type, modified, path) {
    var f = new File(undefined, name, { __proto__: null, lastModified: modified }), record = blobOf(f);
    record.bytes = cloneBytes(bytes); record.type = blobType(type);
    // Only a file of a chosen folder has a path.
    if (path !== undefined) record.path = path;
    return f;
  };

  // ---- FormData
  var HTML_NS = 'http://www.w3.org/1999/xhtml';
  // The built-ins and the DOM members the entry list uses, taken before any script of the page runs: a page may replace the
  // globals and the members of the prototypes, and a form's entries are its controls' own state all the same.
  var UNCURRY = Function.prototype.bind.bind(Function.prototype.call);
  function getterOf(C, name) {
    var d = C ? Object.getOwnPropertyDescriptor(C.prototype, name) : undefined;
    return d && d.get ? UNCURRY(d.get) : function () { return undefined; };
  }
  function methodOf(C, name) {
    var d = C ? Object.getOwnPropertyDescriptor(C.prototype, name) : undefined;
    return d && typeof d.value === 'function' ? UNCURRY(d.value) : function () { return null; };
  }
  var SAFE_UINT8_ARRAY = Uint8Array, DATE_NOW = Date.now, OBJECT_CREATE = Object.create;
  var WEAK_SET_HAS, WEAK_SET_ADD, SAFE_WEAK_SET = WeakSet;
  WEAK_SET_HAS = UNCURRY(WeakSet.prototype.has);
  WEAK_SET_ADD = UNCURRY(WeakSet.prototype.add);
  var FORM_ELEMENTS = getterOf(g.HTMLFormElement, 'elements'), COLLECTION_LENGTH = getterOf(g.HTMLCollection, 'length');
  var NAMESPACE_URI = getterOf(g.Element, 'namespaceURI'), LOCAL_NAME = getterOf(g.Element, 'localName');
  var GET_ATTRIBUTE = methodOf(g.Element, 'getAttribute'), HAS_ATTRIBUTE = methodOf(g.Element, 'hasAttribute');
  var ELEMENT_MATCHES = methodOf(g.Element, 'matches');
  var PARENT_ELEMENT = getterOf(g.Node, 'parentElement'), COMPARE_POSITION = methodOf(g.Node, 'compareDocumentPosition');
  var NODE_TYPE = getterOf(g.Node, 'nodeType');
  var INPUT_VALUE = getterOf(g.HTMLInputElement, 'value'), INPUT_CHECKED = getterOf(g.HTMLInputElement, 'checked');
  var INPUT_FORM = getterOf(g.HTMLInputElement, 'form'), BUTTON_FORM = getterOf(g.HTMLButtonElement, 'form');
  var TEXTAREA_VALUE = getterOf(g.HTMLTextAreaElement, 'value'), BUTTON_VALUE = getterOf(g.HTMLButtonElement, 'value');
  var SELECT_OPTIONS = getterOf(g.HTMLSelectElement, 'options');
  var OPTION_SELECTED = getterOf(g.HTMLOptionElement, 'selected'), OPTION_VALUE = getterOf(g.HTMLOptionElement, 'value');
  function lowerOf(s) { return STRING_LOWER(SAFE_STRING(s)); }
  // A form's listed controls in tree order as an array (the native getter: a control named "elements" hides the form's own
  // member); null for anything that is not a form.
  function controlsOf(form) {
    var c, n, i, out = [];
    try { c = FORM_ELEMENTS(form); } catch (e) { return null; }
    if (c === null || c === undefined) return null;
    n = COLLECTION_LENGTH(c);
    for (i = 0; i < n; i++) out[i] = c[i];
    return out;
  }
  function isHTML(el, name) { return NAMESPACE_URI(el) === HTML_NS && (name === undefined || LOCAL_NAME(el) === name); }
  function typeOf(el) { var t = GET_ATTRIBUTE(el, 'type'); return t === null ? '' : lowerOf(t); }
  // Auto-directionality form-associated elements that may append a dirname entry.
  function isAutoDirControl(local, type) {
    if (local === 'textarea') return true;
    if (local !== 'input') return false;
    return type !== 'date' && type !== 'month' && type !== 'week' && type !== 'time' &&
      type !== 'datetime-local' && type !== 'number' && type !== 'range' && type !== 'color' &&
      type !== 'checkbox' && type !== 'radio' && type !== 'file' && type !== 'image';
  }
  // A submit button: a button whose type is not button or reset (a missing or unknown type submits), or an input of type submit or image.
  function isSubmitButton(el) {
    var type = typeOf(el);
    if (isHTML(el, 'button')) return type !== 'button' && type !== 'reset';
    return isHTML(el, 'input') && (type === 'submit' || type === 'image');
  }
  // An option is disabled by its own attribute or by an optgroup it is a child of.
  function optionDisabled(o) {
    var p = PARENT_ELEMENT(o);
    return HAS_ATTRIBUTE(o, 'disabled') || (p !== null && isHTML(p, 'optgroup') && HAS_ATTRIBUTE(p, 'disabled'));
  }
  // A USVString: the value's string, its lone surrogates made U+FFFD.
  var WELL_FORMED = UNCURRY(String.prototype.toWellFormed);
  function usv(x) { return WELL_FORMED(`${x}`); }
  // An entry, added at the end of a list without the methods of Array.prototype: its name and a text value are USVStrings.
  function add(list, name, value) { list[list.length] = [usv(name), typeof value === 'string' ? usv(value) : value]; }
  // Where each image button was last clicked, [x, y] from its padding edge (none: at the origin).
  var imagePlaces = new WeakMap();
  native.shared.imageClicked = function (image, x, y) { WEAK_MAP_SET(imagePlaces, image, [x, y]); };
  // The entries an image button adds when it submits: its name as a prefix, and the place of its last click.
  function imageEntries(list, image) {
    var name = GET_ATTRIBUTE(image, 'name'), prefix = name === null || name === '' ? '' : name + '.';
    var place = WEAK_MAP_GET(imagePlaces, image) || [0, 0];
    add(list, prefix + 'x', SAFE_STRING(place[0]));
    add(list, prefix + 'y', SAFE_STRING(place[1]));
  }
  // The File of a file control with no file chosen: empty, without a name, of type application/octet-stream.
  function emptyFile() {
    var f = OBJECT_CREATE(File.prototype);
    BLOB_SLOT.put(f, { __proto__: null, bytes: new SAFE_UINT8_ARRAY(0), type: 'application/octet-stream', isFile: true, name: '', modified: DATE_NOW(), path: '' });
    return f;
  }
  // The state of a FormData is { list }, its entries, which is also its brand (the page cannot give another object one).
  var FORM_SLOT = PRIVATE_SLOT('FormData');
  function formOf(self) {
    var form = FORM_SLOT.get(self);
    if (form === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
    return form;
  }
  function isFormData(v) { return FORM_SLOT.get(v) !== undefined; }
  // A FormData over a list of entries (taken as they are).
  function formDataOf(list) { var fd = new FormData(); formOf(fd).list = list; return fd; }
  // A copy of the entries a FormData holds after its formdata listeners, each [string, string or File].
  function copyEntries(entries) {
    var out = [], i, n, e, v;
    if (entries === null || typeof entries !== 'object') return out;
    n = entries.length;
    for (i = 0; i < n; i++) {
      e = entries[i];
      if (e === null || typeof e !== 'object') continue;
      v = e[1];
      add(out, SAFE_STRING(e[0]), BLOB_SLOT.get(v) !== undefined ? v : SAFE_STRING(v));
    }
    return out;
  }
  // What ElementInternals.setFormValue keeps of a File (itself) or a FormData (a copy of its entries); undefined for another value.
  native.shared.formValue = function (v) {
    if (isFileValue(v)) return v;
    if (isFormData(v)) return { __proto__: null, entries: copyEntries(formOf(v).list) };
    return undefined;
  };
  // The HTML Standard's "constructing the entry list" of a form with a submitter (null for none): the entries of its submittable
  // controls in tree order, then the formdata event, whose FormData the listeners may change.  charset is the encoding's name a hidden
  // control named _charset_ gives.  Returns null when the form's list is being constructed already (the native mark, which the
  // submission and requestSubmit() ask too); the mark is held by the native that fires the formdata event, which takes it off
  // whatever happens there (a script the browser stops runs no finally clause).
  function entryList(form, submitter, charset) {
    var list = [], controls, image, i, el, name, type, local, options, n, j, o, value, dirname, fd, files, custom;
    if (native.entryListBusy(form)) return null;
    controls = controlsOf(form) || [];
    // An image button is not among the listed controls: its entries go before the first control that follows it.
    // A disabled image button adds nothing.
    image = submitter !== null && isHTML(submitter, 'input') && typeOf(submitter) === 'image' &&
      !native.controlDisabled(submitter) ? submitter : null;
    for (i = 0; i < controls.length; i++) {
      el = controls[i];
      if (image !== null && (COMPARE_POSITION(image, el) & 4)) { imageEntries(list, image); image = null; }
      if (!isHTML(el)) continue;
      // A form-associated custom element adds what it gave itself with setFormValue (nothing when it is disabled).
      custom = typeof native.shared.formEntries === 'function' ? native.shared.formEntries(el) : undefined;
      if (custom !== undefined) {
        if (custom === null || native.controlDisabled(el)) continue;
        name = GET_ATTRIBUTE(el, 'name');
        if (typeof custom === 'object' && !isFileValue(custom)) {
          for (j = 0; j < custom.entries.length; j++) add(list, custom.entries[j][0], custom.entries[j][1]);
        } else if (name !== null && name !== '') {
          add(list, name, custom);
        }
        continue;
      }
      local = LOCAL_NAME(el);
      if (local !== 'input' && local !== 'button' && local !== 'select' && local !== 'textarea') continue;
      type = typeOf(el);
      if (native.controlDisabled(el)) continue;
      if ((local === 'button' || (local === 'input' && (type === 'submit' || type === 'reset' || type === 'button' || type === 'image'))) &&
        el !== submitter) continue;
      if (local === 'input' && (type === 'checkbox' || type === 'radio') && !INPUT_CHECKED(el)) continue;
      name = GET_ATTRIBUTE(el, 'name');
      if (name === null || name === '') continue;
      if (local === 'select') {
        options = SELECT_OPTIONS(el);
        n = COLLECTION_LENGTH(options);
        for (j = 0; j < n; j++) {
          o = options[j];
          if (OPTION_SELECTED(o) && !optionDisabled(o)) add(list, name, OPTION_VALUE(o));
        }
      } else if (local === 'input' && (type === 'checkbox' || type === 'radio')) {
        value = GET_ATTRIBUTE(el, 'value');
        add(list, name, value === null ? 'on' : value);
      } else if (local === 'input' && type === 'file') {
        // The chosen files in order, or the empty File when none was chosen.
        files = native.shared.inputFiles(el);
        if (files.length === 0) add(list, name, emptyFile());
        for (j = 0; j < files.length; j++) add(list, name, files[j]);
      } else if (local === 'input' && type === 'hidden' && lowerOf(name) === '_charset_') {
        add(list, name, charset);
      } else if (local === 'input' && type === 'submit' && !HAS_ATTRIBUTE(el, 'value')) {
        add(list, name, 'Submit');
      } else if (local === 'textarea') {
        value = lowerOf(GET_ATTRIBUTE(el, 'wrap') || '') === 'hard' ? native.textareaWrapValue(el) : TEXTAREA_VALUE(el);
        add(list, name, SAFE_STRING(value));
      } else {
        value = local === 'button' ? BUTTON_VALUE(el) : INPUT_VALUE(el);
        add(list, name, SAFE_STRING(value));
      }
      if (isAutoDirControl(local, type)) {
        dirname = GET_ATTRIBUTE(el, 'dirname');
        if (dirname !== null && dirname !== '') {
          add(list, dirname, ELEMENT_MATCHES(el, ':dir(rtl)') ? 'rtl' : 'ltr');
        }
      }
    }
    if (image !== null) imageEntries(list, image);
    fd = formDataOf(list);
    native.fireFormData(form, new FormDataEvent('formdata', { __proto__: null, bubbles: true, formData: fd }));
    return copyEntries(formOf(fd).list);
  }
  // What the submission of the page's window uses (the object only the two preludes see): the entry list of a form, and a FormData
  // over a list for the navigate event of a POST.
  native.shared.entryList = entryList;
  native.shared.formData = formDataOf;
  // The multipart body of a submission's entries as bytes (encode makes the text bytes), and its Content-Type.
  native.shared.multipartBody = function (list, encode) {
    var boundary = '----zedBSDFormBoundary' + Math.random().toString(36).slice(2, 12);
    return { body: multipart(list, boundary, encode), type: 'multipart/form-data; boundary=' + boundary };
  };
  function formPairs(self) { return formOf(self).list; }
  var formIterator = pairIterators('FormData', formPairs);
  // One entry of a FormData: a Blob is made a File, anything else a string.
  function formEntry(name, value, filename) {
    var blob = BLOB_SLOT.get(value);
    if (blob !== undefined) {
      if (!blob.isFile || filename !== undefined) value = new File([value], filename === undefined ? 'blob' : usv(filename), { type: blob.type });
      return [usv(name), value];
    }
    return [usv(name), usv(value)];
  }
  class FormData {
    constructor() {
      var form = arguments[0], submitter = arguments.length > 1 ? arguments[1] : null, list;
      BRAND_PLATFORM(this, 'FormData');
      var data = { __proto__: null, list: [] };
      FORM_SLOT.put(this, data);
      if (form === undefined) return;
      if (controlsOf(form) === null) throw new SAFE_TYPE_ERROR("Failed to construct 'FormData': parameter 1 is not of type 'HTMLFormElement'.");
      if (submitter === undefined) submitter = null;
      if (submitter !== null) {
        if (typeof submitter !== 'object' || NODE_TYPE(submitter) !== 1 || !isHTML(submitter))
          throw new SAFE_TYPE_ERROR("Failed to construct 'FormData': parameter 2 is not of type 'HTMLElement'.");
        if (!isSubmitButton(submitter))
          throw new SAFE_TYPE_ERROR("Failed to construct 'FormData': The specified element is not a submit button.");
        if ((isHTML(submitter, 'button') ? BUTTON_FORM(submitter) : INPUT_FORM(submitter)) !== form)
          throw new SAFE_DOM_EXCEPTION("Failed to construct 'FormData': The specified element is not owned by this form element.", 'NotFoundError');
      }
      list = entryList(form, submitter, 'UTF-8');
      if (list === null) throw new SAFE_DOM_EXCEPTION("Failed to construct 'FormData': The form is constructing entry list.", 'InvalidStateError');
      data.list = list;
    }
    append(name, value, filename = undefined) { var data = formOf(this); data.list.push(formEntry(name, value, filename)); }
    delete(name) { var data = formOf(this); name = usv(name); data.list = data.list.filter(function (e) { return e[0] !== name; }); }
    get(name) { var i, list = formOf(this).list; name = usv(name); for (i = 0; i < list.length; i++) if (list[i][0] === name) return list[i][1]; return null; }
    getAll(name) { var data = formOf(this); name = usv(name); return data.list.filter(function (e) { return e[0] === name; }).map(function (e) { return e[1]; }); }
    has(name) { var data = formOf(this); name = usv(name); return data.list.some(function (e) { return e[0] === name; }); }
    set(name, value, filename = undefined) {
      var data = formOf(this), made = formEntry(name, value, filename), i, out = [], done = false;
      for (i = 0; i < data.list.length; i++) {
        if (data.list[i][0] === made[0]) { if (!done) { out.push(made); done = true; } }
        else out.push(data.list[i]);
      }
      if (!done) out.push(made);
      data.list = out;
    }
    forEach(fn, thisArg = undefined) { pairsForEach('FormData', this, formPairs, fn, thisArg); }
    entries() { return formIterator(this, -1); }
    keys() { return formIterator(this, 0); }
    values() { return formIterator(this, 1); }
  }
  def(FormData.prototype, Symbol.iterator, FormData.prototype.entries);
  tag(FormData, 'FormData');
  if (!g.FormData) def(g, 'FormData', FormData);
  // The event a form's entry list is built under; its formData is the FormData the listeners may change.
  class FormDataEvent extends Event {
    constructor(type, init) {
      if (init === undefined || init === null || !isFormData(init.formData))
        throw new TypeError("Failed to construct 'FormDataEvent': required member formData is undefined.");
      super(type, init);
      hidden(this, '_formData', init.formData);
    }
    get formData() { return this._formData; }
  }
  tag(FormDataEvent, 'FormDataEvent');
  if (!g.FormDataEvent) def(g, 'FormDataEvent', FormDataEvent);
  // The multipart body of a FormData's entries as bytes: the text is made bytes by encode (UTF-8 for a fetch, the form's encoding for its
  // submission), a file's bytes go in as they are.  The line ends of a name and of a text value are CR LF; a name and a file's
  // name are quoted with CR, LF and " escaped.
  function lineEnds(s) { return s.replace(/\r\n|\r|\n/g, '\r\n'); }
  function quoted(s) { return s.replace(/\r/g, '%0D').replace(/\n/g, '%0A').replace(/"/g, '%22'); }
  // The file name a file is sent under: its path in the folder it was chosen with, or else its name.
  function sentName(file) {
    var record = BLOB_SLOT.get(file);
    return record !== undefined && record.path ? record.path : file.name;
  }
  function multipart(entries, boundary, encode) {
    var parts = [];
    entries.forEach(function (e) {
      var head = '--' + boundary + '\r\n';
      if (typeof e[1] === 'string') {
        parts.push(encode(head + 'Content-Disposition: form-data; name="' + quoted(lineEnds(e[0])) + '"\r\n\r\n' + lineEnds(e[1]) + '\r\n'));
      } else {
        parts.push(encode(head + 'Content-Disposition: form-data; name="' + quoted(lineEnds(e[0])) + '"; filename="' + quoted(sentName(e[1])) + '"\r\n' +
          'Content-Type: ' + (e[1].type || 'application/octet-stream') + '\r\n\r\n'));
        parts.push(blobOf(e[1]).bytes);
        parts.push(utf8Encode('\r\n'));
      }
    });
    parts.push(utf8Encode('--' + boundary + '--\r\n'));
    return concatBytes(parts);
  }
  function urlencoded(fd) {
    var p = new g.URLSearchParams();
    fd.forEach(function (v, k) { p.append(k, typeof v === 'string' ? v : v.name); });
    return p.toString();
  }

  // ---- The body of a Request or a Response: its source (null, a string or a Uint8Array), and its Content-Type when none was given
  function extractBody(body) {
    var boundary, blob;
    if (body === undefined || body === null) return { src: null, type: null };
    if (typeof body === 'string') return { src: body, type: 'text/plain;charset=UTF-8' };
    if (g.URLSearchParams && body instanceof g.URLSearchParams) return { src: body.toString(), type: 'application/x-www-form-urlencoded;charset=UTF-8' };
    if (body instanceof FormData) {
      boundary = '----zedBSDFormBoundary' + Math.random().toString(36).slice(2, 12);
      return { src: multipart(formOf(body).list, boundary, utf8Encode), type: 'multipart/form-data; boundary=' + boundary };
    }
    blob = BLOB_SLOT.get(body);
    if (blob !== undefined) return { src: blob.bytes, type: blob.type || null };
    if (body instanceof ArrayBuffer || ArrayBuffer.isView(body)) return { src: copyBytes(partBytes(body)), type: null };
    return { src: String(body), type: 'text/plain;charset=UTF-8' };
  }
  var ReadableStreamClass = g.ReadableStream;
  // The source of the body of a Response made of a stream (the stream itself is the response's _stream), and the stream
  // functions streams.js shares.
  var STREAM_BODY = {}, STREAMS = native.shared.streamBody || null;
  function noop() { }
  // The body of a response still coming: its parts so far (kept until the end, for a clone or a reader that comes later), their
  // total length, and who is told (each of its sinks has chunk(bytes), end(rest, whole) and fail(error)).  state: 0 coming, 1 ended, 2 failed.
  function newLive(cancel) { return { chunks: [], length: 0, state: 0, error: undefined, sinks: [], cancel: cancel }; }
  function liveChunk(l, b) {
    if (l.state !== 0) return;
    l.chunks.push(b);
    l.length += b.length;
    l.sinks.slice().forEach(function (s) { s.chunk(b); });
  }
  // The end: whole is the body the request's end gives, of which the parts so far are the start; the rest goes to the sinks.
  function liveEnd(l, whole) {
    var rest, sinks;
    if (l.state !== 0) return;
    rest = whole.length > l.length ? whole.subarray(l.length) : new Uint8Array(0);
    l.state = 1;
    sinks = l.sinks;
    l.sinks = [];
    l.chunks = [];
    sinks.forEach(function (s) { s.end(rest, whole); });
  }
  function liveFail(l, error) {
    var sinks;
    if (l.state !== 0) return;
    l.state = 2;
    l.error = error;
    sinks = l.sinks;
    l.sinks = [];
    l.chunks = [];
    sinks.forEach(function (s) { s.fail(error); });
  }
  function liveRemove(l, sink) {
    var at = l.sinks.indexOf(sink);
    if (at >= 0) l.sinks.splice(at, 1);
  }
  // Makes a response's body (of the response's record) the live one: it is empty until the end, when it becomes the whole body.
  function attachLive(resp, l) {
    resp.live = l;
    resp.body = new Uint8Array(0);
    l.sinks.push({ chunk: noop, end: function (rest, whole) { resp.body = whole; resp.owned = true; resp.live = null; }, fail: noop });
  }
  // Whether the signal of the fetch a body came from was aborted, and its reason: a response shares it with its clones.
  function newAbort() { return { __proto__: null, aborted: false, reason: undefined }; }
  // The members that read a body, put on C's prototype, for the objects whose record slot keeps; returns the function that
  // takes the body of a record of them.
  function bodyMixin(C, slot) {
    var P = C.prototype;
    function recordOf(self) {
      var record = slot.get(self);
      if (record === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return record;
    }
    // What a body reader answers: then of the body's source, or a rejection for a value without such a body.
    function read(self, then) {
      var record = slot.get(self);
      return record === undefined ? PROMISE_REJECT(new SAFE_TYPE_ERROR('Illegal invocation')) : PROMISE_THEN(consume(record), then);
    }
    // The byte stream of a body: one chunk (the whole body) when it is first read, then the end.  Nothing is pulled before a read.
    function bodyStream(record) {
      var live = record.live, sink, stream;
      // A body still coming: the parts so far, then the rest as it comes.
      if (live) {
        return new ReadableStreamClass({
          type: 'bytes',
          start: function (c) {
            // Each part is a copy: a byte stream takes its chunk's buffer, which the body keeps too.
            function give(b) { native.shared.byteStream.enqueue(c, copyBytes(b)); }
            if (live.state === 2) { native.shared.byteStream.error(c, live.error); return; }
            live.chunks.forEach(give);
            sink = {
              chunk: function (b) { try { give(b); } catch (e) { } },
              end: function (rest) { try { give(rest); native.shared.byteStream.close(c); } catch (e) { } },
              fail: function (e) { try { native.shared.byteStream.error(c, e); } catch (x) { } }
            };
            live.sinks.push(sink);
          },
          cancel: function () {
            if (sink) liveRemove(live, sink);
            if (!record.cloned && live.state === 0 && live.cancel) live.cancel();
          }
        });
      }
      stream = new ReadableStreamClass({
        type: 'bytes',
        pull: function (c) {
          var src = record.body;
          if (record.abort.aborted) { native.shared.byteStream.error(c, record.abort.reason); return; }
          // The stream takes the buffer of what it is given, so the body keeps its own bytes.
          if (typeof src === 'string') src = utf8Encode(src);
          else src = copyBytes(src);
          native.shared.byteStream.enqueue(c, src);
          native.shared.byteStream.close(c);
        },
        cancel: function () { }
      });
      return stream;
    }
    function consume(record) {
      var live;
      if (record.used) return PROMISE_REJECT(new TypeError('Body has already been consumed.'));
      if (record.stream && (record.stream.locked || record.stream._disturbed)) return PROMISE_REJECT(new TypeError('Body is unusable: Body has already been read'));
      // A body whose fetch was aborted cannot be read any more, and is not used by the try.
      if (record.abort.aborted) return PROMISE_REJECT(record.abort.reason);
      if (record.body === STREAM_BODY) { record.used = true; return STREAMS.readAll(record.stream); }
      if (record.body !== null) record.used = true;
      // A body still coming is the whole body once it has come.
      live = record.live;
      if (live) {
        if (live.state === 2) return PROMISE_REJECT(live.error);
        return new SAFE_PROMISE(function (resolve, reject) {
          live.sinks.push({ chunk: noop, end: function (rest, whole) { resolve(whole); }, fail: reject });
        });
      }
      return PROMISE_RESOLVE(record.body);
    }
    OBJECT_DEFINE_PROPERTY(P, 'bodyUsed', { __proto__: null, get: function () {
      var record = recordOf(this);
      return record.body !== null && (!!record.used || (!!record.stream && record.stream._disturbed));
    }, configurable: true });
    OBJECT_DEFINE_PROPERTY(P, 'body', { __proto__: null,
      get: function () {
        var record = recordOf(this);
        if (record.body === null) return null;
        if (!record.stream) {
          record.stream = bodyStream(record);
          if (record.used) { record.stream.getReader(); record.stream._disturbed = true; }
        }
        return record.stream;
      },
      configurable: true
    });
    def(P, 'text', function text() { return read(this, bodyText); });
    def(P, 'json', function json() { return read(this, function (src) { return JSON.parse(bodyText(src)); }); });
    def(P, 'arrayBuffer', function arrayBuffer() { return read(this, function (src) { return bodyBytes(src).buffer; }); });
    def(P, 'bytes', function bytes() { return read(this, bodyBytes); });
    def(P, 'blob', function blob() {
      var record = slot.get(this), type = record === undefined ? '' : record.headers.get('content-type') || '';
      return read(this, function (src) { return new Blob([src === null ? '' : src], { type: type }); });
    });
    def(P, 'formData', function formData() {
      var record = slot.get(this), type = record === undefined ? '' : lower(record.headers.get('content-type') || '');
      return read(this, function (src) {
        var fd = new FormData(), p;
        if (type.indexOf('application/x-www-form-urlencoded') !== 0) throw new TypeError('Failed to fetch');
        p = new g.URLSearchParams(bodyText(src));
        p.forEach(function (v, k) { fd.append(k, v); });
        return fd;
      });
    });
    return consume;
  }

  // ---- Response
  // The state of a Response is one record that no script sees, which is also its brand: the body it reads (body: null, a
  // string, a Uint8Array or STREAM_BODY; used; stream; owned; cloned; abort, shared with its clones; live, while it is still
  // coming) and status, statusText, headers, url, redirected and type.
  var RESPONSE_SLOT = PRIVATE_SLOT('Response');
  function responseOf(self) {
    var record = RESPONSE_SLOT.get(self);
    if (record === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
    return record;
  }
  class Response {
    constructor(body = undefined, init) {
      var b, stream = null, status, statusText, headers;
      BRAND_PLATFORM(this, 'Response');
      if (STREAMS && STREAMS.is(body)) {
        if (STREAMS.unusable(body)) throw new SAFE_TYPE_ERROR("Failed to construct 'Response': Response body object should not be disturbed or locked");
        stream = body;
        b = { src: STREAM_BODY, type: null };
      } else b = extractBody(body);
      if (init !== undefined && init !== null && typeof init !== 'object' && typeof init !== 'function') throw new SAFE_TYPE_ERROR("Failed to construct 'Response': The provided value is not of type 'ResponseInit'.");
      if (init === undefined || init === null) init = { __proto__: null };
      // The members are read once each in the order of their names, and status is converted as an unsigned short (modulo 65536).
      headers = init.headers;
      status = init.status;
      status = status === undefined ? 200 : status & 0xffff;
      statusText = init.statusText;
      statusText = statusText === undefined ? '' : SAFE_STRING(statusText);
      if (status < 200 || status > 599) throw new RangeError("Failed to construct 'Response': The status provided (" + status + ') is outside the range [200, 599].');
      headers = responseHeaders(headers);
      if (b.src !== null && !headers.has('content-type') && b.type) headers.set('content-type', b.type);
      RESPONSE_SLOT.put(this, {
        __proto__: null,
        body: b.src, used: false, stream: stream, owned: false, cloned: false, abort: newAbort(), live: null,
        status: status, statusText: statusText, headers: headers, url: '', redirected: false, type: 'default'
      });
    }
    get status() { return responseOf(this).status; }
    get ok() { var record = responseOf(this); return record.status >= 200 && record.status < 300; }
    get statusText() { return responseOf(this).statusText; }
    get headers() { return responseOf(this).headers; }
    get url() { return shownURL(responseOf(this).url); }
    get redirected() { return responseOf(this).redirected; }
    get type() { return responseOf(this).type; }
    clone() {
      var s = responseOf(this), r, copy, branches;
      if (s.used || (s.stream && (s.stream.locked || s.stream._disturbed))) throw new TypeError("Failed to execute 'clone' on 'Response': Response body is already used");
      // The status is put in afterwards: one from the network may be outside what the constructor takes.
      r = new Response(null, { __proto__: null, status: 200, statusText: s.statusText, headers: s.headers });
      copy = responseOf(r);
      s.cloned = copy.cloned = true;
      headersOf(copy.headers).guard = headersOf(s.headers).guard;
      copy.abort = s.abort;
      copy.body = s.body; copy.url = s.url; copy.redirected = s.redirected; copy.type = s.type; copy.status = s.status;
      // A body made of a stream is split into two streams that each give every chunk.
      if (s.body === STREAM_BODY) {
        branches = STREAMS.tee(s.stream);
        s.stream = branches[0];
        copy.stream = branches[1];
      }
      if (s.live) attachLive(copy, s.live);
      return r;
    }
    static error() {
      var r = new Response(null, { __proto__: null, status: 200 }), record = responseOf(r);
      record.status = 0; record.type = 'error'; headersOf(record.headers).guard = 'immutable';
      return r;
    }
    static json(data, init = undefined) {
      var r = new Response(JSON.stringify(data), init);
      if (!(init && init.headers && new Headers(init.headers).has('content-type'))) responseOf(r).headers.set('content-type', 'application/json');
      return r;
    }
    static redirect(url, status = undefined) {
      var r, href;
      // The status is an unsigned short too, and only a redirect's is allowed; the URL is parsed before the status is judged.
      status = status === undefined ? 302 : status & 0xffff;
      href = absoluteURL(url, apiBase());
      if (status !== 301 && status !== 302 && status !== 303 && status !== 307 && status !== 308) throw new RangeError("Failed to execute 'redirect' on 'Response': Invalid status code");
      r = new Response(null, { __proto__: null, status: status });
      responseOf(r).headers.set('location', href);
      headersOf(responseOf(r).headers).guard = 'immutable';
      return r;
    }
  }
  var consumeResponse = bodyMixin(Response, RESPONSE_SLOT);
  var HEADERS_GET = UNCURRY(Headers.prototype.get);
  tag(Response, 'Response');
  def(g, 'Response', Response);
  def(g, 'Headers', Headers);

  // The bytes of the response a script gives to WebAssembly.compileStreaming or instantiateStreaming: done(bytes, or null for no
  // body) or failed(reason) is called once.  The response is read through its own fields, whatever a page put over its members.
  native.setWasmSource(function (source, done, failed) {
    var WHERE = "Failed to execute 'compile' on 'WebAssembly': ";
    var bytes = PROMISE_THEN(PROMISE_RESOLVE(source), function (response) {
      var record = RESPONSE_SLOT.get(response), type;
      if (record === undefined)
        throw new SAFE_TYPE_ERROR(WHERE + 'An argument must be provided, which must be a Response or Promise<Response> object');
      if (record.status < 200 || record.status > 299) throw new SAFE_TYPE_ERROR(WHERE + 'HTTP status code is not ok');
      type = HEADERS_GET(record.headers, 'content-type');
      if (type === null || lower(trimHTTP(type)) !== 'application/wasm')
        throw new SAFE_TYPE_ERROR(WHERE + "Incorrect response MIME type. Expected 'application/wasm'.");
      if (record.used || (record.stream && (record.stream.locked || record.stream._disturbed)))
        throw new SAFE_TYPE_ERROR(WHERE + 'Cannot compile WebAssembly.Module from an already read Response');
      return PROMISE_THEN(consumeResponse(record), function (src) { return typeof src === 'string' ? utf8Encode(src) : src; });
    });
    PROMISE_THEN(bytes, done, failed);
  });

  // ---- Request
  var METHODS = { __proto__: null, DELETE: 1, GET: 1, HEAD: 1, OPTIONS: 1, POST: 1, PUT: 1 };
  var CREDENTIALS = ['omit', 'same-origin', 'include'];
  var MODES = ['same-origin', 'no-cors', 'cors', 'navigate'];
  var REDIRECTS = ['follow', 'error', 'manual'];
  var CACHES = ['default', 'no-store', 'reload', 'no-cache', 'force-cache', 'only-if-cached'];
  // The referrer policies a Request may name, and its referrer: "" (none), or a URL that stands for the document
  // ("about:client" for the document itself, and for a URL of another origin).
  var REFERRER_POLICIES = ['', 'no-referrer', 'no-referrer-when-downgrade', 'same-origin', 'origin', 'strict-origin',
    'origin-when-cross-origin', 'strict-origin-when-cross-origin', 'unsafe-url'];
  function requestReferrer(value) {
    var u;
    value = SAFE_STRING(value);
    if (value === '') return '';
    u = absoluteURL(value, apiBase());
    if (u === 'about:client' || !native.ownsURL(u)) return 'about:client';
    return u;
  }
  // The state of a Request is one record that no script sees, which is also its brand: url, blob (that of an object URL it
  // names), method, headers, the body it reads (as a Response's: body, used, stream, owned, cloned, abort, live),
  // credentials, mode, cache, integrity, redirect, referrer, referrerPolicy, signal and keepalive.
  var REQUEST_SLOT = PRIVATE_SLOT('Request');
  function requestOf(self) {
    var record = REQUEST_SLOT.get(self);
    if (record === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
    return record;
  }
  class Request {
    constructor(input, init = undefined) {
      var src = REQUEST_SLOT.get(input), b, stream = null, method, headers, mode, cache, credentials, redirect, referrer, referrerPolicy;
      var givenBody, givenCache, givenCredentials, givenDuplex, givenHeaders, givenIntegrity, givenKeepalive, givenMethod, givenMode, givenRedirect,
          givenReferrer, givenReferrerPolicy, givenSignal, baseSignal, url, blob, integrity, signal, keepalive;
      if (init !== undefined && init !== null && typeof init !== 'object' && typeof init !== 'function') throw new SAFE_TYPE_ERROR("Failed to construct 'Request': The provided value is not of type 'RequestInit'.");
      if (init === undefined || init === null) init = { __proto__: null };
      BRAND_PLATFORM(this, 'Request');
      url = absoluteURL(src ? src.url : SAFE_STRING(input), apiBase());
      blob = REGEXP_TEST(/^blob:/i, url) ? (src ? src.blob : native.objectUrlRecord(url)) : null;
      // The members are read once each, in the order a dictionary is converted (that of their names), and a string is made of
      // one as it is read: a page's getter or toString cannot give the checks one value and the request another.
      givenBody = init.body;
      givenCache = init.cache;
      if (givenCache !== undefined) givenCache = SAFE_STRING(givenCache);
      givenCredentials = init.credentials;
      if (givenCredentials !== undefined) givenCredentials = SAFE_STRING(givenCredentials);
      givenDuplex = init.duplex;
      if (givenDuplex !== undefined) {
        givenDuplex = SAFE_STRING(givenDuplex);
        if (givenDuplex !== 'half')
          throw new SAFE_TYPE_ERROR("Failed to construct 'Request': Failed to read the 'duplex' property from 'RequestInit': The provided value '" + givenDuplex + "' is not a valid enum value of type RequestDuplex.");
      }
      givenHeaders = init.headers;
      givenIntegrity = init.integrity;
      if (givenIntegrity !== undefined) givenIntegrity = SAFE_STRING(givenIntegrity);
      givenKeepalive = init.keepalive;
      givenMethod = init.method;
      if (givenMethod !== undefined) givenMethod = SAFE_STRING(givenMethod);
      givenMode = init.mode;
      if (givenMode !== undefined) givenMode = SAFE_STRING(givenMode);
      givenRedirect = init.redirect;
      if (givenRedirect !== undefined) givenRedirect = SAFE_STRING(givenRedirect);
      givenReferrer = init.referrer;
      if (givenReferrer !== undefined) givenReferrer = SAFE_STRING(givenReferrer);
      givenReferrerPolicy = init.referrerPolicy;
      if (givenReferrerPolicy !== undefined) givenReferrerPolicy = SAFE_STRING(givenReferrerPolicy);
      givenSignal = init.signal;
      method = givenMethod !== undefined ? givenMethod : (src ? SAFE_STRING(src.method) : 'GET');
      if (METHODS[STRING_UPPER(method)]) method = STRING_UPPER(method);
      if (!REGEXP_TEST(/^[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/, method)) throw new SAFE_TYPE_ERROR("Failed to construct 'Request': '" + method + "' is not a valid HTTP method.");
      if (REGEXP_TEST(/^(connect|trace|track)$/i, method)) throw new SAFE_TYPE_ERROR("Failed to construct 'Request': '" + method + "' HTTP method is unsupported.");
      if (givenMode !== undefined && (!oneOf(MODES, givenMode) || givenMode === 'navigate'))
        throw new SAFE_TYPE_ERROR("Failed to construct 'Request': Cannot construct a Request with a RequestInit whose mode member is set as '" + givenMode + "'.");
      if (givenMode !== undefined) {
        mode = givenMode;
      } else if (src) {
        mode = SAFE_STRING(src.mode);
        if (mode === 'navigate') mode = 'same-origin';
      } else {
        mode = 'cors';
      }
      // A no-cors request has only a safelisted method and the no-CORS-safelisted headers.
      if (mode === 'no-cors' && method !== 'GET' && method !== 'HEAD' && method !== 'POST')
        throw new SAFE_TYPE_ERROR("Failed to construct 'Request': '" + method + "' is unsupported in no-cors mode.");
      headers = requestHeaders(givenHeaders !== undefined ? givenHeaders : (src ? src.headers : undefined), mode === 'no-cors' ? 'request-no-cors' : 'request');
      if (givenBody !== undefined) {
        if (STREAMS && STREAMS.is(givenBody)) {
          if (STREAMS.unusable(givenBody)) throw new SAFE_TYPE_ERROR("Failed to construct 'Request': Request body object should not be disturbed or locked");
          stream = givenBody;
          b = { src: STREAM_BODY, type: null };
        } else {
          b = extractBody(givenBody);
        }
      } else if (src && src.body !== null) {
        if (src.used || (src.stream && (src.stream.locked || src.stream._disturbed)))
          throw new SAFE_TYPE_ERROR("Failed to construct 'Request': Cannot construct a Request with a Request object that has already been used.");
        b = { src: src.body, type: null };
      } else {
        b = { src: null, type: null };
      }
      if (b.src !== null && (method === 'GET' || method === 'HEAD')) throw new SAFE_TYPE_ERROR("Failed to construct 'Request': Request with GET/HEAD method cannot have body.");
      if (stream !== null && givenDuplex === undefined)
        throw new SAFE_TYPE_ERROR("Failed to construct 'Request': The `duplex` member must be specified for a request with a streaming body");
      if (b.src !== null && !headers.has('content-type') && b.type) headers.set('content-type', b.type);
      if (givenCredentials !== undefined && !oneOf(CREDENTIALS, givenCredentials))
        throw new SAFE_TYPE_ERROR("Failed to construct 'Request': The provided value '" + givenCredentials + "' is not a valid enum value of type RequestCredentials.");
      if (givenCache !== undefined && !oneOf(CACHES, givenCache))
        throw new SAFE_TYPE_ERROR("Failed to construct 'Request': The provided value '" + givenCache + "' is not a valid enum value of type RequestCache.");
      cache = givenCache !== undefined ? givenCache : (src ? SAFE_STRING(src.cache) : 'default');
      if (cache === 'only-if-cached' && mode !== 'same-origin')
        throw new SAFE_TYPE_ERROR("Failed to construct 'Request': 'only-if-cached' can be set only with 'same-origin' mode");
      credentials = givenCredentials !== undefined ? givenCredentials : (src ? SAFE_STRING(src.credentials) : 'same-origin');
      integrity = givenIntegrity !== undefined ? givenIntegrity : (src ? SAFE_STRING(src.integrity) : '');
      if (givenRedirect !== undefined && !oneOf(REDIRECTS, givenRedirect))
        throw new SAFE_TYPE_ERROR("Failed to construct 'Request': The provided value '" + givenRedirect + "' is not a valid enum value of type RequestRedirect.");
      redirect = givenRedirect !== undefined ? givenRedirect : (src ? SAFE_STRING(src.redirect) : 'follow');
      referrer = givenReferrer !== undefined ? requestReferrer(givenReferrer) : (src ? SAFE_STRING(src.referrer) : 'about:client');
      if (givenReferrerPolicy !== undefined && !oneOf(REFERRER_POLICIES, givenReferrerPolicy))
        throw new SAFE_TYPE_ERROR("Failed to construct 'Request': The provided value '" + givenReferrerPolicy + "' is not a valid enum value of type ReferrerPolicy.");
      referrerPolicy = givenReferrerPolicy !== undefined ? givenReferrerPolicy : (src ? SAFE_STRING(src.referrerPolicy) : '');
      if (givenSignal !== undefined && givenSignal !== null && !IS_SIGNAL(givenSignal))
        throw new SAFE_TYPE_ERROR("Failed to construct 'Request': Failed to read the 'signal' property from 'RequestInit': Failed to convert value to 'AbortSignal'.");
      baseSignal = givenSignal !== undefined ? givenSignal : (src ? src.signal : null);
      signal = followSignal(baseSignal);
      keepalive = givenKeepalive !== undefined ? !!givenKeepalive : (src ? !!src.keepalive : false);
      // A request that may outlive its page has its whole body at once.
      if (keepalive && (b.src === STREAM_BODY || (ReadableStreamClass && givenBody instanceof ReadableStreamClass)))
        throw new SAFE_TYPE_ERROR("Failed to construct 'Request': Keepalive request with a streaming body is not allowed.");
      REQUEST_SLOT.put(this, {
        __proto__: null,
        url: url, blob: blob, method: method, headers: headers, body: b.src, used: false, stream: stream, owned: false,
        cloned: src !== undefined && b.src !== null && givenBody === undefined, abort: newAbort(), live: null,
        credentials: credentials, mode: mode, cache: cache, integrity: integrity, redirect: redirect, referrer: referrer,
        referrerPolicy: referrerPolicy, signal: signal, keepalive: keepalive
      });
      // Only after every check succeeds is the source Request's body marked used/transferred.
      if (src && src.body !== null) {
        if (givenBody === undefined && src.body === STREAM_BODY) {
          requestOf(this).stream = src.stream;
          src.stream = null;
          src.body = '';
        } else if (src.stream) {
          if (!src.stream.locked) src.stream.getReader();
          src.stream._disturbed = true;
        }
        src.used = true;
      }
    }
    get url() { return requestOf(this).url; }
    get method() { return requestOf(this).method; }
    get headers() { return requestOf(this).headers; }
    get credentials() { return requestOf(this).credentials; }
    get mode() { return requestOf(this).mode; }
    get cache() { return requestOf(this).cache; }
    get redirect() { return requestOf(this).redirect; }
    get referrer() { return requestOf(this).referrer; }
    get referrerPolicy() { return requestOf(this).referrerPolicy; }
    get signal() { return requestOf(this).signal; }
    get keepalive() { return requestOf(this).keepalive; }
    get duplex() { requestOf(this); return 'half'; }
    get destination() { requestOf(this); return ''; }
    get integrity() { return requestOf(this).integrity; }
    clone() {
      var s = requestOf(this), r, copy, branches;
      if (s.used || (s.stream && (s.stream.locked || s.stream._disturbed)))
        throw new SAFE_TYPE_ERROR("Failed to execute 'clone' on 'Request': Request body is already used");
      r = OBJECT_CREATE(Request.prototype);
      copy = {
        __proto__: null,
        url: s.url, blob: s.blob, method: s.method, headers: requestHeaders(s.headers, headersOf(s.headers).guard),
        body: s.body, used: false, stream: null, owned: false, cloned: s.body !== null, abort: newAbort(), live: null,
        credentials: s.credentials, mode: s.mode, cache: s.cache, integrity: s.integrity, redirect: s.redirect,
        referrer: s.referrer, referrerPolicy: s.referrerPolicy, signal: followSignal(s.signal), keepalive: s.keepalive
      };
      REQUEST_SLOT.put(r, copy);
      if (s.body !== null) s.cloned = true;
      if (s.body === STREAM_BODY) {
        branches = STREAMS.tee(s.stream);
        s.stream = branches[0];
        copy.stream = branches[1];
      }
      return r;
    }
  }
  bodyMixin(Request, REQUEST_SLOT);
  tag(Request, 'Request');
  def(g, 'Request', Request);

  // ---- fetch
  // progress (optional) hears of a web response as it comes: progress(0, status, url, lines, type) for its head, then progress(1, buffer)
  // for each part of its body, before callback, which has the whole body (a request completed at once is told of its end alone).
  // upload (optional, with progress) hears of the request's body as it goes out: upload(sent, total), before the head.
  // preflight (optional) has a request to another origin ask the server's leave first even when its method and headers need none.
  // keepalive (optional) lets the request go on when the page goes.  eventSource (optional) marks an EventSource's request.
  function startRequest(method, url, headers, body, callback, credentials, mode, referrer, referrerPolicy, redirect, cache, progress, upload, preflight, keepalive, blob, eventSource, track) {
    // A completion inside the call that started the request (a data: URL, a refused request) comes later.
    var sync = true, queued = null, id;
    id = native.send(method, url, headers, body, function (error, status, finalUrl, lines, buffer, type) {
      if (sync) { queued = [error, status, finalUrl, lines, buffer, type]; return; }
      callback(error, status, finalUrl, lines, buffer, type);
    }, credentials, mode, referrer, referrerPolicy, redirect, cache, progress, upload, !!preflight, !!keepalive, blob, !!eventSource, false, !!track);
    sync = false;
    if (queued) QUEUE_MICROTASK(function () { callback(queued[0], queued[1], queued[2], queued[3], queued[4], queued[5]); });
    return id;
  }
  // A response's URL as a script sees it: without its fragment.
  function shownURL(url) {
    var at = STRING_INDEX_OF(url, '#');
    return at < 0 ? url : STRING_SLICE(url, 0, at);
  }
  function networkError() { return new TypeError('Failed to fetch'); }
  // A <track>'s file for the text tracks of the main prelude: a GET no connect-src is asked about (the media-src is asked of its URL
  // first, and of its redirects by the page), whose text is given; null for anything but a response that may be read and succeeded.
  native.shared.trackFetch = function (url, mode, credentials, done) {
    var blob = REGEXP_TEST(/^blob:/i, url) ? native.objectUrlRecord(url) : null;
    startRequest('GET', url, '', null, function (error, status, finalUrl, lines, buffer, type) {
      if (error !== 0 || type === 2 || type === 3 || (status !== 0 && (status < 200 || status > 299))) done(null);
      else done(native.decode(buffer));
    }, credentials, mode, 'about:client', '', 'follow', 'default', undefined, undefined, false, false, blob, false, true);
  };
  // The bytes of the bodies of the requests kept alive (fetch's and sendBeacon's) that are still on their way, and the most
  // they may hold together.
  var KEEPALIVE_LIMIT = 65536, keptGoing = 0;
  def(g, 'fetch', function fetch(input) {
    var init = arguments[1];
    return new SAFE_PROMISE(function (resolve, reject) {
      var request, asked, signal, headers, body, id, finished = false, headed = false, live = null, onabort, abortReason, response, answer, kept = 0;
      // The body of a request kept alive stops counting toward the limit once the request has ended.
      function release() { keptGoing -= kept; kept = 0; }
      try { request = new Request(input, init); } catch (e) { reject(e); return; }
      asked = requestOf(request);
      signal = asked.signal;
      abortReason = function () { return signal.reason !== undefined ? signal.reason : new DOMException('signal is aborted without reason', 'AbortError'); };
      if (signal && signal.aborted) { reject(abortReason()); return; }
      headers = new Headers(asked.headers);
      body = asked.body;
      if (REGEXP_TEST(/^(data|file):/i, asked.url)) headers = new Headers();
      // A request kept alive whose body does not fit under the limit with the others fails.
      if (asked.keepalive && isWebURL(asked.url)) {
        kept = body === null ? 0 : sentLength(body);
        if (keptGoing + kept > KEEPALIVE_LIMIT) { kept = 0; reject(networkError()); return; }
        keptGoing += kept;
      }
      // Whether the response has a body (a null body status, or the answer to HEAD, has none).
      function hasBody(status) { return !(status === 204 || status === 205 || status === 304 || asked.method === 'HEAD'); }
      // The Response of a status, final URL, header lines and type (not opaque), with no body yet.
      function makeResponse(status, finalUrl, lines, type) {
        // The status is put in below: a server may send one outside what the constructor takes, 600 and more.
        var r = new Response(null, { __proto__: null, status: 200, headers: new Headers() }), made = responseOf(r);
        made.status = status;
        made.statusText = STATUS_TEXT[status] || '';
        made.headers = parseHeaderLines(lines);
        made.url = finalUrl;
        made.redirected = finalUrl !== asked.url.split('#')[0] && finalUrl !== asked.url;
        made.type = type === 1 ? 'cors' : 'basic';
        if (made.headers.get('content-type') === null && /^data:/i.test(asked.url)) {
          made.headers.set('content-type', dataUrlType(asked.url));
        }
        headersOf(made.headers).guard = 'immutable';
        return r;
      }
      // A request that cannot start takes nothing of the limit.  One with integrity metadata is told of its end alone: its
      // response comes out once the whole body has been judged.
      try { id = startRequest(asked.method, asked.url, headerLines(headers), body, function (error, status, finalUrl, lines, buffer, type) {
        if (finished) return;
        finished = true;
        release();
        // The response was resolved at its head: its body ends (or fails) now.
        if (headed) {
          if (live) {
            if (error !== 0) liveFail(live, networkError());
            else liveEnd(live, new Uint8Array(buffer));
          } else if (signal && onabort) {
            EVENT_TARGET_REMOVE(signal, 'abort', onabort);
          }
          return;
        }
        if (error !== 0) { if (signal && onabort) EVENT_TARGET_REMOVE(signal, 'abort', onabort); reject(networkError()); return; }
        // A request with integrity metadata takes only a response that may be read and whose whole body matches it (Subresource
        // Integrity); one without a body is judged as of no bytes.
        if (asked.integrity !== '') {
          // The buffer itself is judged, and a judging that cannot be made (no memory) is no match.
          var matched = false;
          try { matched = type !== 2 && type !== 3 && native.integrityMatches(asked.integrity, buffer); } catch (e) { }
          if (!matched) {
            if (signal && onabort) EVENT_TARGET_REMOVE(signal, 'abort', onabort);
            reject(networkError());
            return;
          }
        }
        if (type === 2 || type === 3) {
          // Another origin's response to a no-cors request (opaque), or a redirect of the manual mode (opaqueredirect, its
          // URL kept): no status, headers or body.
          if (signal && onabort) EVENT_TARGET_REMOVE(signal, 'abort', onabort);
          response = new Response(null, { __proto__: null, status: 200, headers: new Headers() });
          answer = responseOf(response);
          headersOf(answer.headers).guard = 'immutable';
          answer.status = 0; answer.statusText = ''; answer.url = type === 3 ? finalUrl : ''; answer.type = type === 3 ? 'opaqueredirect' : 'opaque';
          resolve(response);
          return;
        }
        response = makeResponse(status, finalUrl, lines, type);
        answer = responseOf(response);
        if (hasBody(status)) { answer.body = new Uint8Array(buffer); answer.owned = true; }
        if (signal && onabort && answer.body === null) EVENT_TARGET_REMOVE(signal, 'abort', onabort);
        resolve(response);
      }, asked.credentials, asked.mode, asked.referrer, asked.referrerPolicy, asked.redirect, asked.cache, asked.integrity !== '' ? undefined : function (kind, a, b, c, d) {
        if (finished) return;
        // The head: the response is out, its body still coming.
        if (kind === 0) {
          if (headed || d === 2 || d === 3) return;
          headed = true;
          response = makeResponse(a, b, c, d);
          answer = responseOf(response);
          if (hasBody(a)) {
            live = newLive(function () {
              if (finished) return;
              finished = true;
              release();
              native.cancel(id);
              if (signal && onabort) EVENT_TARGET_REMOVE(signal, 'abort', onabort);
            });
            attachLive(answer, live);
          }
          resolve(response);
          return;
        }
        // The next part of the body.
        if (live) liveChunk(live, new Uint8Array(a));
      }, undefined, false, asked.keepalive, asked.blob); } catch (e) { release(); throw e; }
      if (signal) {
        onabort = function () {
          var reason;
          if (finished) {
            // The response is out; its body, if it was not read, fails with the reason.
            if (response && answer.body !== null && !answer.abort.aborted) {
              answer.abort.aborted = true;
              answer.abort.reason = abortReason();
              if (answer.stream && answer.stream._state === 'readable') answer.stream._controller.error(answer.abort.reason);
            }
            return;
          }
          finished = true;
          release();
          native.cancel(id);
          reason = abortReason();
          // The response is out, its body still coming: the body fails with the reason.
          if (headed) {
            answer.abort.aborted = true;
            answer.abort.reason = reason;
            if (live) liveFail(live, reason);
            return;
          }
          reject(reason);
        };
        EVENT_TARGET_ADD(signal, 'abort', onabort);
      }
    });
  });
  // ---- navigator.sendBeacon (Beacon): a POST with the credentials, whose response no script hears of.  The bodies still on their
  // way count toward the limit of the requests kept alive, as one of them; a beacon past it is not taken (false).
  if (g.Navigator) (function () {
    var WHERE = "Failed to execute 'sendBeacon' on 'Navigator': ";
    var NAVIGATOR_CHECK = UNCURRY(Object.getOwnPropertyDescriptor(g.Navigator.prototype, 'platform').get);
    def(g.Navigator.prototype, 'sendBeacon', { sendBeacon(url, data = null) {
      var body, address, length, headers = new Headers(), mode = 'no-cors';
      NAVIGATOR_CHECK(this);
      if (arguments.length < 1) throw new TypeError(WHERE + '1 argument required, but only 0 present.');
      url = SAFE_STRING(url);
      if (ReadableStreamClass && data instanceof ReadableStreamClass) throw new TypeError(WHERE + 'A beacon cannot have a ReadableStream body.');
      body = extractBody(data);
      try { address = absoluteURL(url, apiBase()); } catch (e) { throw new TypeError(WHERE + 'The URL argument is ill-formed or unsupported.'); }
      if (!isWebURL(address)) throw new TypeError(WHERE + 'Beacons are only supported over HTTP(S).');
      length = body.src === null ? 0 : sentLength(body.src);
      if (keptGoing + length > KEEPALIVE_LIMIT) return false;
      // A type a form could not send asks the other origin's leave first.
      if (body.type) {
        headers.set('content-type', body.type);
        if (!noCorsSafelisted('content-type', body.type)) mode = 'cors';
      }
      keptGoing += length;
      try {
        startRequest('POST', address, headerLines(headers), body.src === null ? '' : body.src, function () { keptGoing -= length; }, 'include', mode,
          undefined, undefined, undefined, undefined, undefined, undefined, false, true);
      } catch (e) { keptGoing -= length; throw e; }
      return true;
    } }.sendBeacon);
  })();

  // ---- EventSource (HTML, server-sent events): the response of a GET, read as it comes.  The lines are split on the
  // bytes (CR, LF and CRLF are single bytes of UTF-8, so no character is cut), each whole line is decoded, and each
  // event is a task of its own.  An open source keeps its page from being kept for the history.
  if (g.document) (function () {
    var WHERE = "Failed to construct 'EventSource': ";
    var CONNECTING = 0, OPEN = 1, CLOSED = 2;
    // The most bytes of one line, and of one event's data; the first delay before a reconnection, and the most the
    // delay doubles to after failures that follow one another (a longer retry of the server's is kept).
    var LIMIT = 67108864, FIRST_DELAY = 3000, MOST_DELAY = 60000, MOST_RETRY = 2147483647;
    var STATES = new WeakMap(), SAFE_MESSAGE_EVENT = g.MessageEvent, SET_PAGE_TIMER = native.setOwnPageTimer;
    var SUBARRAY = UNCURRY(NET_TA_PROTO.subarray), SET = UNCURRY(NET_TA_PROTO.set), ARRAY_JOIN = UNCURRY(Array.prototype.join),
        URL_ORIGIN = UNCURRY(Object.getOwnPropertyDescriptor(SAFE_URL.prototype, 'origin').get), REFLECT_CONSTRUCT = Reflect.construct,
        SAFE_EVENT_TARGET = EventTarget, SAFE_NUMBER = Number;
    function stateOf(self) {
      var s = WEAK_MAP_GET(STATES, self);
      if (s === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return s;
    }
    // A task of the source's own: the events it queues run in the order they were queued.
    function queue(run) { SET_TIMEOUT(run, 0); }
    function setClosed(s) {
      s.state = CLOSED;
      native.eventSources(-1);
    }
    // Ends the connection under way and the wait for the next one.
    function stop(s) {
      var id = s.id;
      s.id = 0;
      s.connection = null;
      if (id !== 0) native.cancel(id);
      if (s.timer !== 0) { CLEAR_TIMEOUT(s.timer); s.timer = 0; }
    }
    // The source fails: it closes for good and tells the page.
    function fail(s) {
      stop(s);
      queue(function () {
        if (s.state === CLOSED) return;
        setClosed(s);
        native.fire(s.source, new SAFE_EVENT('error'), 'error');
      });
    }
    // The connection is lost: the page is told, and after the delay the source connects again.
    function lost(s) {
      stop(s);
      queue(function () {
        var delay, i;
        if (s.state === CLOSED) return;
        s.state = CONNECTING;
        native.fire(s.source, new SAFE_EVENT('error'), 'error');
        if (s.state === CLOSED) return;
        delay = s.retry;
        for (i = 1; i < s.failures && delay < MOST_DELAY; i++) delay *= 2;
        if (s.failures > 1 && delay > MOST_DELAY && s.retry < MOST_DELAY) delay = MOST_DELAY;
        s.timer = SET_PAGE_TIMER(function () {
          s.timer = 0;
          if (s.state === CONNECTING) connect(s);
        }, delay);
      });
    }
    // The value of the first header of a name (lower case) in the lines of a response, or null.
    function headerValue(lines, name) {
      var at = 0, end, colon, n = lines.length;
      while (at < n) {
        end = STRING_INDEX_OF(lines, '\n', at);
        if (end < 0) end = n;
        colon = STRING_INDEX_OF(lines, ':', at);
        if (colon > at && colon < end && STRING_LOWER(STRING_SLICE(lines, at, colon)) === name)
          return trimHTTP(STRING_SLICE(lines, colon + 1, end));
        at = end + 1;
      }
      return null;
    }
    // Whether the head of a response is an event stream's: 200, and a type of text/event-stream (parameters aside).
    function isStream(status, lines) {
      var type = headerValue(lines, 'content-type'), semi;
      if (status !== 200 || type === null) return false;
      semi = STRING_INDEX_OF(type, ';');
      if (semi >= 0) type = STRING_SLICE(type, 0, semi);
      return STRING_LOWER(trimHTTP(type)) === 'text/event-stream';
    }
    // The event of the lines since the last empty one.
    function dispatch(s, c) {
      var data, type, id, origin;
      s.lastId = s.idBuffer;
      type = c.type;
      c.type = '';
      if (c.data.length === 0) return;
      data = ARRAY_JOIN(c.data, '\n');
      c.data = [];
      c.dataBytes = 0;
      if (type === '') type = 'message';
      id = s.lastId;
      origin = c.origin;
      queue(function () {
        if (s.state === CLOSED) return;
        native.fire(s.source, new SAFE_MESSAGE_EVENT(type, { __proto__: null, data: data, origin: origin, lastEventId: id }), type);
      });
    }
    // Takes one line of bytes bytes of the stream.  Returns false when the source failed on it.
    function line(s, c, text, bytes) {
      var colon, field, value;
      if (text === '') { dispatch(s, c); return true; }
      colon = STRING_INDEX_OF(text, ':');
      if (colon === 0) return true;
      field = text; value = '';
      if (colon > 0) {
        field = STRING_SLICE(text, 0, colon);
        value = STRING_SLICE(text, colon + 1);
        if (STRING_CHAR_CODE_AT(value, 0) === 32) value = STRING_SLICE(value, 1);
      }
      if (field === 'event') c.type = value;
      else if (field === 'data') {
        c.dataBytes += bytes;
        if (c.dataBytes > LIMIT) return false;
        c.data[c.data.length] = value;
      } else if (field === 'id') {
        if (STRING_INDEX_OF(value, '\0') < 0) s.idBuffer = value;
      } else if (field === 'retry') {
        if (value !== '' && REGEXP_TEST(/^[0-9]+$/, value)) {
          s.retry = SAFE_NUMBER(value);
          if (s.retry > MOST_RETRY) s.retry = MOST_RETRY;
        }
      }
      return true;
    }
    // Keeps a part of a line that has not ended.  Returns false when the line is too long.
    function keep(c, bytes) {
      c.length += bytes.length;
      if (c.length > LIMIT) return false;
      if (bytes.length !== 0) c.pieces[c.pieces.length] = bytes;
      return true;
    }
    // Ends the line that is being read: its parts put together and decoded (the first line's byte order mark goes).
    function endLine(s, c) {
      var whole, at = 0, i, length = c.length, pieces = c.pieces, text;
      if (pieces.length === 1) whole = pieces[0];
      else {
        whole = new NET_UINT8_ARRAY(length);
        for (i = 0; i < pieces.length; i++) { SET(whole, pieces[i], at); at += pieces[i].length; }
      }
      c.pieces = [];
      c.length = 0;
      if (length === 0) text = '';
      else if (!c.first && length >= 3 && whole[0] === 0xef && whole[1] === 0xbb && whole[2] === 0xbf) text = '﻿' + native.decode(SUBARRAY(whole, 3));
      else text = native.decode(whole);
      c.first = false;
      return line(s, c, text, length);
    }
    // Reads the next bytes of a connection's stream.
    function feed(s, c, bytes) {
      var i, b, start = 0, n = bytes.length;
      for (i = 0; i < n; i++) {
        b = bytes[i];
        if (c.skipLF) {
          c.skipLF = false;
          if (b === 10) { start = i + 1; continue; }
        }
        if (b !== 10 && b !== 13) continue;
        if (!keep(c, SUBARRAY(bytes, start, i)) || !endLine(s, c)) { fail(s); return; }
        start = i + 1;
        if (b === 13) c.skipLF = true;
        if (s.connection !== c) return;
      }
      if (!keep(c, SUBARRAY(bytes, start, n))) fail(s);
    }
    // One connection of the source: a GET whose response is read as it comes, to its end or the next connection.
    function connect(s) {
      var c = { pieces: [], length: 0, skipLF: false, first: true, data: [], dataBytes: 0, type: '', origin: '' },
          headed = false, fed = 0, lines, id;
      s.connection = c;
      // Whether the head is a stream's: then the source opens, else it fails.
      function head(status, finalUrl, headerText) {
        headed = true;
        if (!isStream(status, headerText)) { fail(s); return false; }
        s.failures = 0;
        try { c.origin = URL_ORIGIN(new SAFE_URL(finalUrl)); } catch (e) { c.origin = ''; }
        queue(function () {
          if (s.state === CLOSED) return;
          s.state = OPEN;
          native.fire(s.source, new SAFE_EVENT('open'), 'open');
        });
        return true;
      }
      try {
        lines = native.headerLine('Accept', 'text/event-stream');
        if (s.lastId !== '') lines += native.headerLine('Last-Event-ID', s.lastId);
      } catch (e) { lines = native.headerLine('Accept', 'text/event-stream'); }
      id = startRequest('GET', s.url, lines, null, function (error, status, finalUrl, headerText, buffer) {
        var bytes;
        if (s.connection !== c) return;
        s.id = 0;
        if (!headed) {
          if (error !== 0) {
            if (error === native.refusedError) { fail(s); return; }
            s.failures++;
            lost(s);
            return;
          }
          if (!head(status, finalUrl, headerText)) return;
        }
        if (error === 0) {
          bytes = new NET_UINT8_ARRAY(buffer);
          if (bytes.length > fed) feed(s, c, SUBARRAY(bytes, fed));
        }
        if (s.connection === c) lost(s);
      }, s.withCredentials ? 'include' : 'same-origin', 'cors', undefined, undefined, undefined, 'no-store', function (kind, a, b, d, type) {
        var bytes;
        if (s.connection !== c) return;
        if (kind === 0) {
          if (!headed && type !== 2 && type !== 3) head(a, b, d);
          return;
        }
        if (!headed) return;
        bytes = new NET_UINT8_ARRAY(a);
        fed += bytes.length;
        feed(s, c, bytes);
      }, undefined, false, false, /^blob:/i.test(s.url) ? native.objectUrlRecord(s.url) : null, true);
      // A request that ended inside the call has its callback still to come; one refused at its head is cancelled.
      if (s.connection === c) s.id = id;
      else if (id !== undefined) native.cancel(id);
    }
    function EventSource(url) {
      var self, s, init, text, address, protocol;
      if (new.target === undefined) throw new SAFE_TYPE_ERROR(WHERE + "Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
      if (arguments.length < 1) throw new SAFE_TYPE_ERROR(WHERE + '1 argument required, but only 0 present.');
      text = SAFE_STRING(url);
      init = arguments[1];
      if (init !== undefined && init !== null && typeof init !== 'object' && typeof init !== 'function') throw new SAFE_TYPE_ERROR(WHERE + "The provided value is not of type 'EventSourceInit'.");
      try { address = absoluteURL(text, apiBase()); } catch (e) {
        throw new SAFE_DOM_EXCEPTION(WHERE + "Cannot open an EventSource to '" + text + "'. The URL is invalid.", 'SyntaxError');
      }
      self = REFLECT_CONSTRUCT(SAFE_EVENT_TARGET, [], new.target);
      s = { source: self, url: address, withCredentials: !!(init && init.withCredentials), state: CONNECTING, id: 0, timer: 0,
            connection: null, retry: FIRST_DELAY, failures: 0, lastId: '', idBuffer: '' };
      WEAK_MAP_SET(STATES, self, s);
      native.eventSources(1);
      protocol = URL_PROTOCOL(new SAFE_URL(address));
      if (protocol === 'http:' || protocol === 'https:' || protocol === 'data:' || protocol === 'blob:') connect(s);
      else fail(s);
      return self;
    }
    var proto = OBJECT_CREATE(SAFE_EVENT_TARGET.prototype);
    var members = {
      url: function () { return stateOf(this).url; },
      withCredentials: function () { return stateOf(this).withCredentials; },
      readyState: function () { return stateOf(this).state; }
    };
    ['url', 'withCredentials', 'readyState'].forEach(function (name) {
      OBJECT_DEFINE_PROPERTY(proto, name, { __proto__: null, get: members[name], enumerable: true, configurable: true });
    });
    ownHandlers(proto, ['open', 'message', 'error']);
    ['CONNECTING', 'OPEN', 'CLOSED'].forEach(function (name, i) {
      OBJECT_DEFINE_PROPERTY(EventSource, name, { __proto__: null, value: i, enumerable: true });
      OBJECT_DEFINE_PROPERTY(proto, name, { __proto__: null, value: i, enumerable: true });
    });
    def(proto, 'close', { close() {
      var s = stateOf(this);
      if (s.state === CLOSED) return;
      setClosed(s);
      stop(s);
    } }.close);
    OBJECT_DEFINE_PROPERTY(proto, 'constructor', { __proto__: null, value: EventSource, writable: true, configurable: true });
    OBJECT_DEFINE_PROPERTY(EventSource, 'prototype', { __proto__: null, value: proto, writable: false });
    Object.setPrototypeOf(EventSource, SAFE_EVENT_TARGET);
    tag(EventSource, 'EventSource');
    def(g, 'EventSource', EventSource);
  })();

  // ---- WebSocket (the WebSockets standard): a connection the host carries (bind/websocket.c); native.socketOpen starts
  // it and calls back its news.  Each news is a task of the network's own, so microtasks run between two of them.  An open
  // socket keeps its page from being kept for the history (counted with the EventSource objects).
  (function () {
    var WHERE = "Failed to construct 'WebSocket': ", ON_CLOSE = "Failed to execute 'close' on 'WebSocket': ";
    var CONNECTING = 0, OPEN = 1, CLOSING = 2, CLOSED = 3;
    // The news of native.socketOpen's callback.
    var NEWS_OPEN = 0, NEWS_TEXT = 1, NEWS_BINARY = 2, NEWS_SENT = 3, NEWS_CLOSING = 4, NEWS_FAILED = 5, NEWS_CLOSED = 6;
    var STATES = new WeakMap(), SAFE_EVENT_TARGET = EventTarget, SAFE_MESSAGE_EVENT = g.MessageEvent,
        URL_ORIGIN = UNCURRY(Object.getOwnPropertyDescriptor(SAFE_URL.prototype, 'origin').get), REFLECT_CONSTRUCT = Reflect.construct, SAFE_NUMBER = Number,
        MATH_FLOOR = Math.floor, SAFE_CONSOLE = g.console,
        CONSOLE_WARN = SAFE_CONSOLE ? UNCURRY(SAFE_CONSOLE.warn) : null,
        CONSOLE_ERROR = SAFE_CONSOLE ? UNCURRY(SAFE_CONSOLE.error) : null;
    // CloseEvent is put on the global object after this code runs, so the first socket takes it.
    var closeEvent = null;
    function stateOf(self) {
      var s = WEAK_MAP_GET(STATES, self);
      if (s === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return s;
    }
    // A task of the socket's own: the events it queues run in the order they were queued.
    function queue(run) { SET_TIMEOUT(run, 0); }
    // The socket stops counting once, when it closes.
    function release(s) {
      if (!s.counted) return;
      s.counted = false;
      native.eventSources(-1);
    }
    // A subprotocol as a message writes it: what is not printable ASCII as \uXXXX.
    function printable(text) {
      var i, c, hex, out = '';
      for (i = 0; i < text.length; i++) {
        c = STRING_CHAR_CODE_AT(text, i);
        if (c >= 0x20 && c <= 0x7e) { out += STRING_SLICE(text, i, i + 1); continue; }
        hex = STRING_UPPER(REFLECT_APPLY(SAFE_NUMBER.prototype.toString, c, [16]));
        out += '\\u' + STRING_SLICE('000', 0, 4 - hex.length) + hex;
      }
      return out;
    }
    // The subprotocols a constructor's second argument gives: none, the strings of an iterable, or one string.
    function protocolList(value) {
      var list = [], method, iterator, step;
      if (value === undefined) return list;
      if (value !== null && (typeof value === 'object' || typeof value === 'function')) {
        method = value[SYMBOL_ITERATOR];
        if (typeof method === 'function') {
          iterator = REFLECT_APPLY(method, value, []);
          for (;;) {
            step = iterator.next();
            if (step.done) return list;
            list[list.length] = SAFE_STRING(step.value);
          }
        }
      }
      list[0] = SAFE_STRING(value);
      return list;
    }
    // The subprotocols as the handshake asks them ("a, b"): each a token, none twice.
    function joinProtocols(list) {
      var i, j, joined = '';
      for (i = 0; i < list.length; i++) {
        if (!REGEXP_TEST(/^[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/, list[i]))
          throw new SAFE_DOM_EXCEPTION(WHERE + "The subprotocol '" + printable(list[i]) + "' is invalid.", 'SyntaxError');
        for (j = 0; j < i; j++) {
          if (list[j] === list[i]) throw new SAFE_DOM_EXCEPTION(WHERE + "The subprotocol '" + printable(list[i]) + "' is duplicated.", 'SyntaxError');
        }
        joined += (i === 0 ? '' : ', ') + list[i];
      }
      return joined;
    }
    // The URL a socket goes to: resolved against the page's base, http as ws and https as wss, with no fragment.
    function socketURL(text) {
      var address, href, protocol, at;
      try { address = new SAFE_URL(text, apiBase()); } catch (e) {
        throw new SAFE_DOM_EXCEPTION(WHERE + "The URL '" + text + "' is invalid.", 'SyntaxError');
      }
      href = URL_HREF(address);
      protocol = URL_PROTOCOL(address);
      if (protocol === 'http:') href = 'ws:' + STRING_SLICE(href, 5);
      else if (protocol === 'https:') href = 'wss:' + STRING_SLICE(href, 6);
      else if (protocol !== 'ws:' && protocol !== 'wss:')
        throw new SAFE_DOM_EXCEPTION(WHERE + "The URL's scheme must be either 'http', 'https', 'ws', or 'wss'. '" + STRING_SLICE(protocol, 0, protocol.length - 1) + "' is not allowed.", 'SyntaxError');
      at = STRING_INDEX_OF(href, '#');
      if (at >= 0)
        throw new SAFE_DOM_EXCEPTION(WHERE + "The URL contains a fragment identifier ('" + STRING_SLICE(href, at + 1) + "'). Fragment identifiers are not allowed in WebSocket URLs.", 'SyntaxError');
      return href;
    }
    // The bytes a string is as UTF-8 (an unpaired surrogate is U+FFFD).
    function utf8Size(text) {
      var i, c, d, size = 0;
      for (i = 0; i < text.length; i++) {
        c = STRING_CHAR_CODE_AT(text, i);
        if (c < 0x80) size += 1;
        else if (c < 0x800) size += 2;
        else if (c >= 0xd800 && c < 0xdc00 && i + 1 < text.length) {
          d = STRING_CHAR_CODE_AT(text, i + 1);
          if (d >= 0xdc00 && d < 0xe000) { size += 4; i++; } else size += 3;
        } else size += 3;
      }
      return size;
    }
    // WebIDL's [Clamp] unsigned short: NaN is 0, and halves round to even.
    function clampShort(value) {
      var x = SAFE_NUMBER(value), low, rest;
      if (x !== x || x <= 0) return 0;
      if (x >= 65535) return 65535;
      low = MATH_FLOOR(x);
      rest = x - low;
      if (rest > 0.5 || (rest === 0.5 && low % 2 !== 0)) low++;
      return low;
    }
    // The socket is over: an error first when it failed, then close.
    function closed(s, code, reason, clean) {
      s.id = 0;
      if (s.state === CLOSED) return;
      s.state = CLOSED;
      release(s);
      if (s.failed) native.fire(s.socket, new SAFE_EVENT('error'), 'error');
      native.fire(s.socket, new closeEvent('close', { __proto__: null, code: code, reason: reason, wasClean: clean }), 'close');
    }
    // Hears the news of a socket's connection.
    function hear(s, kind, data, code, clean) {
      if (kind === NEWS_OPEN) {
        if (s.state !== CONNECTING) return;
        s.state = OPEN;
        s.protocol = data;
        native.fire(s.socket, new SAFE_EVENT('open'), 'open');
      } else if (kind === NEWS_TEXT || kind === NEWS_BINARY) {
        // One that came after close() is dropped.  A binary message is given as binaryType says now.
        if (s.state !== OPEN) return;
        if (kind === NEWS_BINARY && s.binaryType === 'blob') data = native.shared.makeBlob(data, '');
        native.fire(s.socket, new SAFE_MESSAGE_EVENT('message', { __proto__: null, data: data, origin: s.origin, lastEventId: '' }), 'message');
      } else if (kind === NEWS_SENT) {
        s.buffered -= data;
      } else if (kind === NEWS_CLOSING) {
        if (s.state === OPEN) s.state = CLOSING;
      } else if (kind === NEWS_FAILED) {
        s.failed = true;
      } else if (kind === NEWS_CLOSED) {
        closed(s, code, data, clean !== 0);
      }
    }
    function WebSocket(url) {
      var self, s, text, protocols, address, id;
      if (new.target === undefined) throw new SAFE_TYPE_ERROR(WHERE + "Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
      if (arguments.length < 1) throw new SAFE_TYPE_ERROR(WHERE + '1 argument required, but only 0 present.');
      text = SAFE_STRING(url);
      protocols = protocolList(arguments[1]);
      address = socketURL(text);
      protocols = protocols.length === 0 ? undefined : joinProtocols(protocols);
      if (closeEvent === null) closeEvent = g.CloseEvent;
      self = REFLECT_CONSTRUCT(SAFE_EVENT_TARGET, [], new.target);
      s = { socket: self, url: address, origin: URL_ORIGIN(new SAFE_URL(address)), state: CONNECTING, protocol: '', binaryType: 'blob', buffered: 0, id: 0, failed: false, counted: false };
      // The host calls back only from a task of its own, after s is complete.
      id = native.socketOpen(address, protocols, function (kind, data, code, clean) { hear(s, kind, data, code, clean); });
      if (id === -2)
        throw new SAFE_DOM_EXCEPTION(WHERE + 'An insecure WebSocket connection may not be initiated from a page loaded over HTTPS.', 'SecurityError');
      WEAK_MAP_SET(STATES, self, s);
      s.counted = true;
      native.eventSources(1);
      if (id > 0) s.id = id;
      else if (id < 0) {
        // Refused by a policy: an error, and no close.
        s.state = CLOSED;
        release(s);
        queue(function () { native.fire(self, new SAFE_EVENT('error'), 'error'); });
      }
      return self;
    }
    var proto = OBJECT_CREATE(SAFE_EVENT_TARGET.prototype);
    function getter(name, get) {
      OBJECT_DEFINE_PROPERTY(proto, name, { __proto__: null, get: get, enumerable: true, configurable: true });
    }
    getter('url', function () { return stateOf(this).url; });
    getter('readyState', function () { return stateOf(this).state; });
    getter('bufferedAmount', function () { return stateOf(this).buffered; });
    ownHandlers(proto, ['open', 'error', 'close']);
    getter('extensions', function () { stateOf(this); return ''; });
    getter('protocol', function () { return stateOf(this).protocol; });
    ownHandlers(proto, ['message']);
    OBJECT_DEFINE_PROPERTY(proto, 'binaryType', { __proto__: null,
      get: function () { return stateOf(this).binaryType; },
      set: function (value) {
        var s = stateOf(this), type = SAFE_STRING(value);
        if (type === 'blob' || type === 'arraybuffer') s.binaryType = type;
        else if (CONSOLE_WARN !== null) CONSOLE_WARN(SAFE_CONSOLE, "The provided value '" + type + "' is not a valid enum value of type BinaryType.");
      },
      enumerable: true, configurable: true });
    ['CONNECTING', 'OPEN', 'CLOSING', 'CLOSED'].forEach(function (name, i) {
      OBJECT_DEFINE_PROPERTY(WebSocket, name, { __proto__: null, value: i, enumerable: true });
      OBJECT_DEFINE_PROPERTY(proto, name, { __proto__: null, value: i, enumerable: true });
    });
    def(proto, 'close', { close() {
      var s = stateOf(this), code = arguments[0], reason = arguments[1];
      if (code !== undefined) code = clampShort(code);
      if (reason !== undefined) {
        reason = SAFE_STRING(reason);
        if (code === undefined) code = 0;
      }
      if (code !== undefined && code !== 1000 && (code < 3000 || code > 4999))
        throw new SAFE_DOM_EXCEPTION(ON_CLOSE + 'The close code must be either 1000, or between 3000 and 4999. ' + code + ' is neither.', 'InvalidAccessError');
      if (reason !== undefined && utf8Size(reason) > 123)
        throw new SAFE_DOM_EXCEPTION(ON_CLOSE + 'The close reason must not be greater than 123 UTF-8 bytes.', 'SyntaxError');
      if (s.state === CONNECTING) {
        // The connection is let go, and the socket fails in a task.
        if (s.id !== 0) native.socketDrop(s.id);
        s.id = 0;
        s.state = CLOSING;
        s.failed = true;
        queue(function () { closed(s, 1006, '', false); });
      } else if (s.state === OPEN) {
        s.state = CLOSING;
        native.socketClose(s.id, code === undefined ? 0 : code, reason);
      }
    } }.close);
    def(proto, 'send', { send(data) {
      var s = stateOf(this), blob, size;
      if (arguments.length < 1) throw new SAFE_TYPE_ERROR("Failed to execute 'send' on 'WebSocket': 1 argument required, but only 0 present.");
      if (s.state === CONNECTING) throw new SAFE_DOM_EXCEPTION("Failed to execute 'send' on 'WebSocket': Still in CONNECTING state.", 'InvalidStateError');
      // A Blob's bytes, or an ArrayBuffer or view as it is, go as a binary message; anything else is text.
      blob = BLOB_SLOT.get(data);
      if (blob !== undefined) data = blob.bytes;
      size = native.socketSize(data);
      if (size < 0) {
        data = SAFE_STRING(data);
        size = native.socketSize(data);
      }
      if (s.state === OPEN) {
        s.buffered += native.socketSend(s.id, data);
        return;
      }
      // Nothing more goes on a socket that is closing; its bytes are counted all the same.
      s.buffered += size;
      if (CONSOLE_ERROR !== null) CONSOLE_ERROR(SAFE_CONSOLE, 'WebSocket is already in CLOSING or CLOSED state.');
    } }.send);
    OBJECT_DEFINE_PROPERTY(proto, 'constructor', { __proto__: null, value: WebSocket, writable: true, configurable: true });
    OBJECT_DEFINE_PROPERTY(WebSocket, 'prototype', { __proto__: null, value: proto, writable: false });
    Object.setPrototypeOf(WebSocket, SAFE_EVENT_TARGET);
    tag(WebSocket, 'WebSocket');
    def(g, 'WebSocket', WebSocket);
  })();

  // ---- XMLHttpRequest (its events are of the ProgressEvent the prelude defines first)
  var XHR_EVENTS = ['loadstart', 'progress', 'abort', 'error', 'load', 'timeout', 'loadend'];
  // The bytes without the start of a UTF-8 character whose end is not in them (a body still coming may be cut inside one).
  function wholeUtf8(bytes) {
    var at = bytes.length - 1, back = 0, lead, need;
    while (at >= 0 && back < 3 && (bytes[at] & 0xC0) === 0x80) { at--; back++; }
    if (at < 0) return bytes;
    lead = bytes[at];
    need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
    return need > back + 1 ? bytes.subarray(0, at) : bytes;
  }
  // total is the length the response says it has (0 for none), when it is known; else the event says the loaded length is the total.
  function fire(target, type, loaded, total) {
    var ev = type === 'readystatechange' ? new SAFE_EVENT(type) : total === undefined ?
      new g.ProgressEvent(type, { __proto__: null, loaded: loaded || 0, total: loaded || 0, lengthComputable: !!loaded }) :
      new g.ProgressEvent(type, { __proto__: null, loaded: loaded || 0, total: total, lengthComputable: total > 0 });
    fireOwn(target, ev, type);
  }
  // An event of the upload object of an XMLHttpRequest: the events of its start and end tell the body's length even when it
  // is 0 (total), and those of a failure (no total) tell of nothing.
  function fireUpload(s, type, loaded, total) {
    fireOwn(s.upload, new g.ProgressEvent(type, { __proto__: null, loaded: loaded || 0, total: total || 0, lengthComputable: total !== undefined }), type);
  }
  // The length of a request's body as it is sent: a string goes as UTF-8 (an unpaired surrogate as U+FFFD).
  function sentLength(src) {
    var n, i, c, d;
    if (typeof src !== 'string') return src.length;
    for (n = 0, i = 0; i < src.length; i++) {
      c = src.charCodeAt(i);
      if (c < 0x80) n += 1;
      else if (c < 0x800) n += 2;
      else if (c >= 0xd800 && c < 0xdc00 && i + 1 < src.length && (d = src.charCodeAt(i + 1)) >= 0xdc00 && d < 0xe000) { n += 4; i++; }
      else n += 3;
    }
    return n;
  }
  function setState(s, state) {
    s.state = state;
    fire(s.self, 'readystatechange');
  }
  // ---- FileReader (File API): reads a Blob in a later task and reports it through progress events
  function latin1(bytes) {
    var parts = [], i;
    for (i = 0; i < bytes.length; i += 8192) parts.push(REFLECT_APPLY(String.fromCharCode, null, bytes.subarray(i, i + 8192)));
    return parts.join('');
  }
  var READER_EVENTS = ['loadstart', 'progress', 'load', 'abort', 'error', 'loadend'];
  // The state of a FileReader is { self, state, result, error, run } (run: counts the reads, so that a later task of one
  // that was aborted or begun anew does nothing).
  var READER_SLOT = PRIVATE_SLOT('FileReader');
  function readerOf(self) {
    var reader = READER_SLOT.get(self);
    if (reader === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
    return reader;
  }
  // Starts a read of blob as kind says; the later task tells of it.
  function readerStart(self, blob, kind, label) {
    var reader = readerOf(self), held = BLOB_SLOT.get(blob), run;
    if (held === undefined) throw new TypeError("Failed to execute 'read' on 'FileReader': parameter 1 is not of type 'Blob'.");
    if (reader.state === 1) throw new DOMException("Failed to execute 'read' on 'FileReader': The object is already busy reading Blobs.", 'InvalidStateError');
    reader.state = 1; reader.result = null; reader.error = null;
    run = ++reader.run;
    SET_TIMEOUT(function () {
      var bytes = held.bytes, n = bytes.length, result;
      if (reader.run !== run) return;
      fire(reader.self, 'loadstart', 0);
      if (reader.run !== run) return;
      switch (kind) {
        case 'buffer': result = copyBytes(bytes).buffer; break;
        case 'binary': result = latin1(bytes); break;
        case 'url': result = 'data:' + (held.type || 'application/octet-stream') + ';base64,' + g.btoa(latin1(bytes)); break;
        default: result = native.decodeText(bytes, label === undefined ? null : String(label), 0)[0]; break;
      }
      fire(reader.self, 'progress', n);
      if (reader.run !== run) return;
      reader.state = 2; reader.result = result;
      fire(reader.self, 'load', n);
      if (reader.state !== 1) fire(reader.self, 'loadend', n);
    }, 0);
  }
  class FileReader extends EventTarget {
    constructor() {
      super();
      READER_SLOT.put(this, { __proto__: null, self: this, state: 0, result: null, error: null, run: 0 });
    }
    get readyState() { return readerOf(this).state; }
    get result() { return readerOf(this).result; }
    get error() { return readerOf(this).error; }
    readAsArrayBuffer(blob) { readerStart(this, blob, 'buffer'); }
    readAsBinaryString(blob) { readerStart(this, blob, 'binary'); }
    readAsText(blob, label = undefined) { readerStart(this, blob, 'text', label); }
    readAsDataURL(blob) { readerStart(this, blob, 'url'); }
    abort() {
      var reader = readerOf(this);
      if (reader.state === 0 || reader.state === 2) { reader.result = null; return; }
      reader.run++; reader.state = 2; reader.result = null;
      fire(this, 'abort', 0);
      if (reader.state !== 1) fire(this, 'loadend', 0);
    }
  }
  [['EMPTY', 0], ['LOADING', 1], ['DONE', 2]].forEach(function (c) {
    OBJECT_DEFINE_PROPERTY(FileReader, c[0], { value: c[1], enumerable: true });
    OBJECT_DEFINE_PROPERTY(FileReader.prototype, c[0], { value: c[1], enumerable: true });
  });
  tag(FileReader, 'FileReader');
  ownHandlers(FileReader.prototype, READER_EVENTS);
  if (!g.FileReader) def(g, 'FileReader', FileReader);

  class XMLHttpRequestEventTarget extends EventTarget {
    constructor() {
      super();
    }
  }
  class XMLHttpRequestUpload extends XMLHttpRequestEventTarget {}
  tag(XMLHttpRequestEventTarget, 'XMLHttpRequestEventTarget');
  tag(XMLHttpRequestUpload, 'XMLHttpRequestUpload');
  ownHandlers(XMLHttpRequestEventTarget.prototype, XHR_EVENTS);
  // The state of an XMLHttpRequest is one record that no script sees: self (the object), state (readyState), what open and
  // the setters took (method, url, blob, async, headers, responseType, timeout, withCredentials, mime), the response (status,
  // statusText, responseHeaders, responseUrl, body, textCache, textEncoding, responseCache), the request under way (id, sent,
  // timer), a response still coming (headed: its head was heard; chunks: its parts, null once the whole body is; received:
  // their length; contentLength: the length it says it has, 0 for none; lastBeat and told: when the last progress event was
  // fired and how many bytes it told of) and the upload object with what it has yet to tell (uploadLength: the length of the
  // body of an asynchronous request whose end it has not told of, else -1; uploadTold, uploadBeat: how much of it was told
  // of, and when).
  var XHR_SLOT = PRIVATE_SLOT('XMLHttpRequest');
  function xhrOf(self) {
    var xhr = XHR_SLOT.get(self);
    if (xhr === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
    return xhr;
  }
  // What a request does inside is in functions of their own, which take the record: a script sees no member of XMLHttpRequest
  // for it.
  // The response as text, read from the bytes the first time it is asked for.
  function xhrTextOf(s) {
    var sniff = 0, got, bytes, label;
    if (s.textCache === null) {
      bytes = xhrBytes(s);
      if (bytes === null) { s.textCache = ''; return ''; }
      label = xhrFinalCharset(s);
      // The text of a body still coming leaves out the start of a character whose end has not come.
      if (s.chunks !== null && (label === null || /^utf-?8$/i.test(label))) bytes = wholeUtf8(bytes);
      if (s.responseType === 'document') sniff = xhrFinalEssence(s) === 'text/html' ? 1 : 2;
      else if (s.responseType === '' && isXmlEssence(xhrFinalEssence(s))) sniff = 2;
      got = native.decodeText(bytes, label, sniff);
      s.textCache = got[0]; s.textEncoding = got[1];
    }
    return s.textCache;
  }
  // The bytes of the body so far: those of a body still coming put together, or null when there are none.
  function xhrBytes(s) {
    if (s.body === null && s.chunks !== null && s.chunks.length !== 0) {
      s.body = concatBytes(s.chunks);
      s.chunks = [s.body];
    }
    return s.body;
  }
  // The charset of the override MIME type, else of Content-Type (an unknown label is kept: it means UTF-8).
  function xhrFinalCharset(s) {
    var label = s.mime !== '' ? mimeCharset(s.mime) : null;
    return label !== null ? label : mimeCharset(s.responseHeaders.get('content-type'));
  }
  // The essence of the final MIME type: the override's, else Content-Type's, else text/xml.
  function xhrFinalEssence(s) {
    var essence = mimeEssence(s.mime !== '' ? s.mime : s.responseHeaders.get('content-type'));
    return essence !== null ? essence : s.mime !== '' ? 'application/octet-stream' : 'text/xml';
  }
  // Forgets the response (a new open, an abort, a timeout, an error).
  function xhrClear(s) {
    s.body = null; s.textCache = null; s.textEncoding = 0; s.responseCache = null; s.headed = false; s.chunks = null;
  }
  // The document of the response, made once and shared by response and responseXML: HTML only for the 'document'
  // type, XML for an XML media type (the override, else Content-Type, else text/xml), and null for anything else.
  function xhrDocumentOf(s) {
    var essence, kind = null;
    if (s.responseCache === null) {
      s.responseCache = { value: null };
      if (s.body === null) return null;
      essence = xhrFinalEssence(s);
      if (essence === 'text/html') { if (s.responseType === 'document') kind = 'text/html'; }
      else if (essence === 'application/xhtml+xml' || essence === 'image/svg+xml') kind = essence;
      else if (essence === 'text/xml' || essence === 'application/xml' || /\+xml$/.test(essence)) kind = 'application/xml';
      if (kind !== null) s.responseCache.value = native.parseDocument(xhrTextOf(s), kind, false, s.responseUrl, essence, kind === 'text/html' ? s.textEncoding : undefined);
    }
    return s.responseCache.value;
  }
  // The body was sent (the head of the response came): the upload object tells of its end once (Chromium tells of no end
  // for an empty body).
  function xhrUploadEnd(s) {
    var n = s.uploadLength;
    if (n < 0) return;
    s.uploadLength = -1;
    if (n === 0) return;
    fireUpload(s, 'progress', n, n);
    fireUpload(s, 'load', n, n);
    fireUpload(s, 'loadend', n, n);
  }
  // More of the body went: the upload object tells of it at most every 50 milliseconds, and of its end once all went.
  function xhrOnSent(s, sent, total) {
    var now;
    if (s.uploadLength <= 0 || sent <= s.uploadTold) return;
    s.uploadTold = sent;
    if (sent >= total) { xhrUploadEnd(s); return; }
    now = DATE_NOW();
    if (now - s.uploadBeat < 50) return;
    s.uploadBeat = now;
    fireUpload(s, 'progress', sent, s.uploadLength);
  }
  // A request that ended before its body was known to be sent: the upload object tells of the failure (error, abort or timeout).
  function xhrUploadFail(s, type) {
    if (s.uploadLength < 0) return;
    s.uploadLength = -1;
    fireUpload(s, type);
    fireUpload(s, 'loadend');
  }
  // Ends a request under way and its timer, telling no one.
  function xhrAbortQuiet(s) {
    if (s.id) { native.cancel(s.id); s.id = 0; }
    if (s.timer) { CLEAR_TIMEOUT(s.timer); s.timer = 0; }
  }
  // Takes a response's status, final URL and header lines, and the length its body says it has (the total of its progress
  // events: 0 for none, or for a body whose coding makes the bytes that come differ from it).
  function xhrHead(s, status, finalUrl, lines) {
    var length, coding;
    s.status = status;
    s.statusText = STATUS_TEXT[status] || '';
    s.responseHeaders = parseHeaderLines(lines);
    s.responseUrl = finalUrl;
    if (/^data:/i.test(s.url) && !s.responseHeaders.has('content-type'))
      s.responseHeaders.set('content-type', dataUrlType(s.url));
    length = s.responseHeaders.get('content-length');
    coding = s.responseHeaders.get('content-encoding');
    s.contentLength = length !== null && coding === null && /^\s*\d+\s*$/.test(length) ? Number(length) : 0;
    s.told = 0;
  }
  // The head of a response that is still coming (id is the request it is of: a script may have ended it).
  function xhrOnHead(s, id, status, finalUrl, lines) {
    if (s.headed) return;
    xhrUploadEnd(s);
    if (s.id !== id) return;
    s.headed = true;
    xhrHead(s, status, finalUrl, lines);
    s.chunks = [];
    s.received = 0;
    s.lastBeat = -Infinity;
    setState(s, 2);
  }
  // The next part of the body of a response that is still coming: the first makes the state LOADING, and a progress event
  // follows each, at most every 50 milliseconds.  A readystatechange comes before each of those progress events, the state
  // staying LOADING after the first (sites read responseText in it as the body comes).
  function xhrOnChunk(s, id, bytes) {
    var now, loading = false;
    if (!s.headed || s.chunks === null) return;
    s.chunks.push(bytes);
    s.received += bytes.length;
    s.body = null; s.textCache = null; s.responseCache = null;
    if (s.state === 2) {
      loading = true;
      setState(s, 3);
      if (s.id !== id) return;
    }
    now = DATE_NOW();
    if (!loading && now - s.lastBeat < 50) return;
    s.lastBeat = now;
    if (!loading) {
      fire(s.self, 'readystatechange');
      if (s.id !== id) return;
    }
    s.told = s.received;
    fire(s.self, 'progress', s.received, s.contentLength);
  }
  // The end of a request: its whole response, or its failure (error is not 0).
  function xhrFinish(s, error, status, finalUrl, lines, buffer) {
    var length, id = s.id;
    // A response whose head did not come before its end tells of the body's being sent first (a handler may end the request).
    if (error === 0 && s.async && !s.headed) {
      xhrUploadEnd(s);
      if (s.id !== id || s.state !== 1) return;
    }
    s.id = 0;
    if (s.timer) { CLEAR_TIMEOUT(s.timer); s.timer = 0; }
    if (error !== 0) {
      s.status = 0; xhrClear(s);
      // A synchronous request that fails fires nothing: its send throws.
      if (!s.async) { s.state = 4; return; }
      setState(s, 4);
      xhrUploadFail(s, 'error');
      fire(s.self, 'error', 0, 0);
      fire(s.self, 'loadend', 0, 0);
      return;
    }
    // A response whose head was heard has its status and headers already.  A synchronous request tells of no state
    // between OPENED and DONE, and of no progress.
    if (!s.headed) {
      xhrHead(s, status, finalUrl, lines);
      if (s.async) setState(s, 2);
    }
    s.body = new Uint8Array(buffer);
    s.chunks = null; s.textCache = null; s.responseCache = null;
    length = s.body.length;
    if (s.async) {
      // The bytes no progress event has told of (those that came with the end, or a part that came too soon after the
      // last event) are told of as a part that came alone would be.  A handler may end the request.
      if (length !== s.told) {
        if (s.state === 2) setState(s, 3);
        else if (s.state === 3) fire(s.self, 'readystatechange');
        if (s.state !== 3) return;
        s.told = length;
        fire(s.self, 'progress', length, s.contentLength);
      }
      if (s.state !== 2 && s.state !== 3) return;
    }
    setState(s, 4);
    fire(s.self, 'load', length, s.contentLength);
    fire(s.self, 'loadend', length, s.contentLength);
  }
  class XMLHttpRequest extends XMLHttpRequestEventTarget {
    constructor() {
      super();
      XHR_SLOT.put(this, {
        __proto__: null,
        self: this, state: 0, method: 'GET', url: '', blob: null, async: true, headers: new Headers(),
        status: 0, statusText: '', body: null, textCache: null, textEncoding: 0, responseCache: null,
        responseHeaders: new Headers(), responseUrl: '', responseType: '', timeout: 0, withCredentials: false,
        id: 0, sent: false, timer: 0, mime: '', headed: false, chunks: null, received: 0, contentLength: 0, lastBeat: 0, told: 0,
        upload: new XMLHttpRequestUpload(), uploadLength: -1, uploadTold: 0, uploadBeat: 0
      });
    }
    get readyState() { return xhrOf(this).state; }
    get status() { return xhrOf(this).status; }
    get statusText() { return xhrOf(this).statusText; }
    get responseURL() { return shownURL(xhrOf(this).responseUrl); }
    get upload() { return xhrOf(this).upload; }
    get withCredentials() { return xhrOf(this).withCredentials; }
    set withCredentials(v) { xhrOf(this).withCredentials = !!v; }
    get timeout() { return xhrOf(this).timeout; }
    set timeout(v) { xhrOf(this).timeout = Number(v) || 0; }
    get responseType() { return xhrOf(this).responseType; }
    set responseType(v) {
      var s = xhrOf(this);
      if (s.state >= 3) throw new DOMException("Failed to set the 'responseType' property on 'XMLHttpRequest': responseType is fixed once the request is LOADING or DONE.", 'InvalidStateError');
      if (s.state !== 0 && !s.async && native.scopeBase() === null)
        throw new DOMException("Failed to set the 'responseType' property on 'XMLHttpRequest': a synchronous request made from a document has no response type of its own.", 'InvalidAccessError');
      var type = String(v);
      // A worker makes no documents, so it keeps the type it had.
      if (type === 'document' && native.scopeBase() !== null) return;
      s.responseType = type;
    }
    get responseText() {
      var s = xhrOf(this);
      if (s.responseType !== '' && s.responseType !== 'text')
        throw new DOMException("Failed to read the 'responseText' property from 'XMLHttpRequest': responseText can be read only when 'responseType' is '' or 'text', and it is '" + s.responseType + "'.", 'InvalidStateError');
      return s.state === 4 || s.state === 3 ? xhrTextOf(s) : '';
    }
    get response() {
      var s = xhrOf(this), type = s.responseType, value;
      if (s.state !== 4 && !(s.state === 3 && (type === '' || type === 'text'))) return type === '' || type === 'text' ? '' : null;
      if (type === '' || type === 'text') return xhrTextOf(s);
      if (type === 'document') return xhrDocumentOf(s);
      // The object of a binary type is made once: the same one is returned each time.
      if (s.responseCache === null) {
        switch (type) {
          case 'json': try { value = JSON.parse(bodyText(s.body)); } catch (e) { value = null; } break;
          case 'arraybuffer': value = bodyBytes(s.body).buffer; break;
          case 'blob': value = new Blob([s.body === null ? '' : s.body], { type: s.responseHeaders.get('content-type') || '' }); break;
          default: value = xhrTextOf(s); break;
        }
        s.responseCache = { value: value };
      }
      return s.responseCache.value;
    }
    get responseXML() {
      var s = xhrOf(this);
      if (s.responseType !== '' && s.responseType !== 'document')
        throw new DOMException("Failed to read the 'responseXML' property from 'XMLHttpRequest': responseXML can be read only when 'responseType' is '' or 'document', and it is '" + s.responseType + "'.", 'InvalidStateError');
      if (s.state !== 4) return null;
      return xhrDocumentOf(s);
    }
    open(method, url, async = undefined, user, password) {
      var s = xhrOf(this), m = SAFE_STRING(method);
      if (!REGEXP_TEST(/^[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/, m)) throw new SAFE_DOM_EXCEPTION("Failed to execute 'open' on 'XMLHttpRequest': '" + m + "' is not a valid HTTP method.", 'SyntaxError');
      if (REGEXP_TEST(/^(connect|trace|track)$/i, m)) throw new SAFE_DOM_EXCEPTION("Failed to execute 'open' on 'XMLHttpRequest': '" + m + "' HTTP method is unsupported.", 'SecurityError');
      if (METHODS[STRING_UPPER(m)]) m = STRING_UPPER(m);
      if (async !== undefined && !async && s.responseType !== '' && native.scopeBase() === null)
        throw new SAFE_DOM_EXCEPTION("Failed to execute 'open' on 'XMLHttpRequest': a synchronous request made from a document cannot have a response type set.", 'InvalidAccessError');
      xhrAbortQuiet(s);
      s.method = m;
      s.url = absoluteURL(SAFE_STRING(url), apiBase());
      s.blob = REGEXP_TEST(/^blob:/i, s.url) ? native.objectUrlRecord(s.url) : null;
      s.async = async === undefined ? true : !!async;
      s.headers = new Headers();
      s.status = 0; s.statusText = ''; xhrClear(s); s.responseHeaders = new Headers(); s.sent = false; s.uploadLength = -1;
      // An object that is OPENED already (a request under way or not) stays so without an event.
      if (s.state !== 1) setState(s, 1);
    }
    setRequestHeader(name, value) {
      var s = xhrOf(this);
      if (s.state !== 1 || s.sent) throw new DOMException("Failed to execute 'setRequestHeader' on 'XMLHttpRequest': The object's state must be OPENED.", 'InvalidStateError');
      var n = normName(name), v = normValue(byteString(value));
      if (forbiddenHeader(n, v)) return;
      s.headers.append(n, v);
    }
    overrideMimeType(mime) {
      var s = xhrOf(this);
      if (s.state >= 3) throw new DOMException("Failed to execute 'overrideMimeType' on 'XMLHttpRequest': The MIME type cannot be changed once the request is LOADING or DONE.", 'InvalidStateError');
      s.mime = String(mime);
    }
    getResponseHeader(name) { var s = xhrOf(this); return s.state >= 2 ? s.responseHeaders.get(name) : null; }
    getAllResponseHeaders() {
      var s = xhrOf(this), list, n, copy, keys, i, j, p, k, key, name, ch, r, out = '';
      var upper = {
        __proto__: null,
        a: 'A', b: 'B', c: 'C', d: 'D', e: 'E', f: 'F', g: 'G', h: 'H', i: 'I',
        j: 'J', k: 'K', l: 'L', m: 'M', n: 'N', o: 'O', p: 'P', q: 'Q', r: 'R',
        s: 'S', t: 'T', u: 'U', v: 'V', w: 'W', x: 'X', y: 'Y', z: 'Z'
      };
      if (s.state < 2) return '';
      list = headersOf(s.responseHeaders).list;
      n = list.length;
      copy = OBJECT_CREATE(null);
      keys = OBJECT_CREATE(null);
      // Copies the header list and computes legacy-uppercased ASCII keys without mutating it or calling prototype methods.
      for (i = 0; i < n; i++) {
        p = list[i];
        name = p[0];
        r = '';
        for (k = 0; k < name.length; k++) {
          ch = name[k];
          r += ch >= 'a' && ch <= 'z' ? upper[ch] : ch;
        }
        copy[i] = p;
        keys[i] = r;
      }
      for (i = 1; i < n; i++) {
        p = copy[i];
        key = keys[i];
        for (j = i - 1; j >= 0 && keys[j] > key; j--) {
          copy[j + 1] = copy[j];
          keys[j + 1] = keys[j];
        }
        copy[j + 1] = p;
        keys[j + 1] = key;
      }
      for (i = 0; i < n; i++) out += copy[i][0] + ': ' + copy[i][1] + '\r\n';
      return out;
    }
    send(body = undefined) {
      var s = xhrOf(this), b, headers, lines, got, id;
      if (s.state !== 1 || s.sent) throw new DOMException("Failed to execute 'send' on 'XMLHttpRequest': The object's state must be OPENED.", 'InvalidStateError');
      if (s.method === 'GET' || s.method === 'HEAD') body = null;
      b = extractBody(body);
      headers = new Headers(s.headers);
      if (b.src !== null && !headers.has('content-type') && b.type) headers.set('content-type', b.type);
      if (!headers.has('x-requested-with') && false) headers.set('x-requested-with', 'XMLHttpRequest');
      if (REGEXP_TEST(/^(data|file):/i, s.url)) headers = new Headers();
      // The lines are made before the request counts as sent: a line the native refuses is thrown out of send().
      lines = headerLines(headers);
      s.sent = true;
      // An asynchronous request with a body tells of its upload.  A handler may end the request, or open and send another.
      s.uploadLength = s.async && b.src !== null ? sentLength(b.src) : -1;
      s.uploadTold = 0; s.uploadBeat = -Infinity;
      if (s.async) {
        fire(s.self, 'loadstart', 0, 0);
        if (s.state !== 1 || !s.sent || s.id !== 0) return;
        // Only when the upload object has listeners now (those the loadstart handlers added too, as Chromium has it); then
        // a request to another origin asks the server's leave first, so that one that does not allow it learns nothing
        // of how its body went.
        if (s.uploadLength >= 0 && !native.hasListeners(s.upload)) s.uploadLength = -1;
        if (s.uploadLength >= 0) fireUpload(s, 'loadstart', 0, s.uploadLength);
        if (s.state !== 1 || !s.sent || s.id !== 0) return;
      }
      if (!s.async) {
        // A web resource, or an object URL's Blob, is requested with its method, headers and body, and its status and headers are reported.
        if (native.syncSend && (isWebURL(s.url, apiBase()) || REGEXP_TEST(/^blob:/i, s.url))) {
          got = native.syncSend(s.method, s.url, lines, b.src, s.withCredentials ? 'include' : 'same-origin', 'cors', s.blob);
          if (got === null) { xhrFinish(s, 1); throw new DOMException("Failed to execute 'send' on 'XMLHttpRequest': Failed to load '" + s.url + "'.", 'NetworkError'); }
          xhrFinish(s, 0, got[0], got[1], got[2], got[3]);
          return;
        }
        if (s.method !== 'GET') throw new DOMException("Failed to execute 'send' on 'XMLHttpRequest': Failed to load '" + s.url + "'.", 'NetworkError');
        got = native.syncGet(s.url);
        if (got === null) { xhrFinish(s, 1); throw new DOMException("Failed to execute 'send' on 'XMLHttpRequest': Failed to load '" + s.url + "'.", 'NetworkError'); }
        xhrFinish(s, 0, 200, got[0], '', got[1]);
        return;
      }
      if (s.timeout > 0) {
        s.timer = SET_TIMEOUT(function () {
          s.timer = 0;
          if (s.id) { native.cancel(s.id); s.id = 0; }
          s.status = 0; xhrClear(s);
          setState(s, 4);
          xhrUploadFail(s, 'timeout');
          fire(s.self, 'timeout');
          fire(s.self, 'loadend');
        }, s.timeout);
      }
      id = s.id = startRequest(s.method, s.url, lines, b.src, function (error, status, finalUrl, lines, buffer) {
        // One completed at once tells of its end in a microtask, before which a script may have ended it.
        if (s.id !== id) return;
        xhrFinish(s, error, status, finalUrl, lines, buffer);
      }, s.withCredentials ? 'include' : 'same-origin', 'cors', undefined, undefined, undefined, undefined, function (kind, a, b, c) {
        // A script that ended or began another request in a handler hears no more of this one.
        if (s.id !== id) return;
        if (kind === 0) xhrOnHead(s, id, a, b, c);
        else xhrOnChunk(s, id, new Uint8Array(a));
      }, s.uploadLength > 0 ? function (sent, total) {
        if (s.id === id) xhrOnSent(s, sent, total);
      } : undefined, s.uploadLength >= 0, false, s.blob);
    }
    abort() {
      var s = xhrOf(this), active = s.id !== 0 || s.timer !== 0;
      xhrAbortQuiet(s);
      if (s.state === 4 || (s.state === 1 && !s.sent) || s.state === 0) { s.state = 0; return; }
      if (active || s.state === 2 || s.state === 3 || s.sent) {
        s.status = 0; xhrClear(s); s.responseHeaders = new Headers();
        setState(s, 4);
        xhrUploadFail(s, 'abort');
        fire(s.self, 'abort');
        fire(s.self, 'loadend');
      }
      s.state = 0;
    }
  }
  ['UNSENT', 'OPENED', 'HEADERS_RECEIVED', 'LOADING', 'DONE'].forEach(function (n, i) {
    OBJECT_DEFINE_PROPERTY(XMLHttpRequest, n, { value: i, enumerable: true });
    OBJECT_DEFINE_PROPERTY(XMLHttpRequest.prototype, n, { value: i, enumerable: true });
  });
  tag(XMLHttpRequest, 'XMLHttpRequest');
  ownHandlers(XMLHttpRequest.prototype, ['readystatechange']);
  def(g, 'XMLHttpRequestEventTarget', XMLHttpRequestEventTarget);
  def(g, 'XMLHttpRequestUpload', XMLHttpRequestUpload);
  def(g, 'XMLHttpRequest', XMLHttpRequest);
  native.shared.publishMembers();
})

