// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- URLSearchParams and URL
  // The object URLs made by URL.createObjectURL: URL to the Blob or MediaSource it names (the media element's choice of a resource reads it).
  var objectUrls = new Map();
  // The bytes and type of each Blob an object URL names, kept when the URL is made (a Blob never changes): the host's reader reads only these, so it runs no code of the page (it is called while a layout is under way).
  var objectUrlBlobs = Object.create(null);
  // An object URL without its fragment, which is no part of the name of what it names (by the saved methods of strings, so that no code of the page runs).
  function objectUrlName(url) {
    var at = STRING_INDEX_OF(url, '#');
    return at < 0 ? url : STRING_SLICE(url, 0, at);
  }
  // Whether other threads (the window's workers, or a worker's owner) may name this window's object URLs: each is then given to the host too.
  var objectUrlsShared = false;
  function shareObjectUrls() {
    var url;
    if (objectUrlsShared) return;
    objectUrlsShared = true;
    for (url in objectUrlBlobs) native.objectUrlPut(url, objectUrlBlobs[url][0], objectUrlBlobs[url][1]);
  }
  // What the host asks of an object URL: the bytes of the Blob it names (its type when what is 'type', its [bytes, type] record when what is 'record'), or null (a MediaSource, a URL revoked or never made).
  native.setObjectUrlReader(function (url, what) {
    var record = objectUrlBlobs[objectUrlName(url)];
    if (record === undefined) return null;
    if (what === 'record') return record;
    return what === 'type' ? record[1] : record[0];
  });
  // A version 4 UUID in text, from the crypto's random bytes when there are some.
  function objectUuid() {
    var bytes = new Array(16), i, text = '';
    if (g.crypto && typeof g.crypto.getRandomValues === 'function') {
      bytes = Array.from(g.crypto.getRandomValues(new Uint8Array(16)));
    } else {
      for (i = 0; i < 16; i++) bytes[i] = Math.floor(Math.random() * 256);
    }
    bytes[6] = (bytes[6] & 0x0f) | 0x40;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    for (i = 0; i < 16; i++) {
      if (i === 4 || i === 6 || i === 8 || i === 10) text += '-';
      text += (bytes[i] < 16 ? '0' : '') + bytes[i].toString(16);
    }
    return text;
  }
  function formEncode(s) {
    return encodeURIComponent(s).replace(/%20/g, '+').replace(/[!'()~]/g, function (c) {
      return '%' + c.charCodeAt(0).toString(16).toUpperCase();
    });
  }
  function formDecode(s) {
    s = s.replace(/\+/g, ' ');
    try { return decodeURIComponent(s); } catch (e) {
      return s.replace(/(%[0-9a-fA-F]{2})+/g, function (m) { try { return decodeURIComponent(m); } catch (e2) { return m; } });
    }
  }
  // The pair iteration of iterable<name, value>: a function making the iterators of one interface, over the list pairs(target) gives at each step.
  // The walk is by index and live: an entry removed or added while it goes on is passed over or met.
  function pairIterators(name, pairs) {
    var proto = OBJECT_CREATE(Object.getPrototypeOf(Object.getPrototypeOf([][Symbol.iterator]()))), states = new WeakMap();
    OBJECT_DEFINE_PROPERTY(proto, 'next', { value: ({
      next() {
        'use strict';
        var state = WEAK_MAP_GET(states, this), list, pair;
        if (state === undefined) throw new SAFE_TYPE_ERROR("Failed to execute 'next' on '" + name + " Iterator': Illegal invocation");
        list = pairs(state.target);
        if (state.at >= list.length) return { value: undefined, done: true };
        pair = list[state.at++];
        return { value: state.part < 0 ? [pair[0], pair[1]] : pair[state.part], done: false };
      }
    }).next, writable: true, enumerable: true, configurable: true });
    OBJECT_DEFINE_PROPERTY(proto, Symbol.toStringTag, { value: name + ' Iterator', configurable: true });
    // part is 0 for the names, 1 for the values and -1 for the pairs.
    return function (target, part) {
      var iterator = OBJECT_CREATE(proto);
      pairs(target).length;
      WEAK_MAP_SET(states, iterator, { target: target, part: part, at: 0 });
      return iterator;
    };
  }
  // forEach of the same: the function is given the value, the name and the object.
  function pairsForEach(name, target, pairs, fn, thisArg) {
    var i, list = pairs(target);
    if (typeof fn !== 'function') throw new SAFE_TYPE_ERROR("Failed to execute 'forEach' on '" + name + "': parameter 1 is not of type 'Function'.");
    for (i = 0; i < list.length; i++, list = pairs(target)) REFLECT_APPLY(fn, thisArg, [list[i][1], list[i][0], target]);
  }
  // The network objects (net.js) are walked by the same.
  native.shared.pairIterators = pairIterators;
  native.shared.pairsForEach = pairsForEach;
  function searchPairs(params) { return params._l; }
  // What a URLSearchParams and a URL do for each other is in functions of their own: a script sees no member of either for it.
  // Fills the list from a query string.
  function searchParse(params, s) {
    if (s.charAt(0) === '?') s = s.slice(1);
    params._l.length = 0;
    if (s === '') return;
    s.split('&').forEach(function (part) {
      if (part === '') return;
      var i = part.indexOf('=');
      params._l.push(i < 0 ? [formDecode(part), ''] : [formDecode(part.slice(0, i)), formDecode(part.slice(i + 1))]);
    });
  }
  // Writes a changed list into the query of the URL it belongs to.
  function searchChanged(params) { if (params._u) urlSetSearch(params._u, params.toString()); }
  // Gives a URL another query.
  function urlSetSearch(url, s) {
    var h = url._r[0], i = h.indexOf('#'), hash = i < 0 ? '' : h.slice(i), rest = i < 0 ? h : h.slice(0, i), q = rest.indexOf('?');
    if (q >= 0) rest = rest.slice(0, q);
    reparse(url, rest + (s ? '?' + s : '') + hash);
  }
  // Gives a URL another user name and password.
  function urlSetAuth(url, u, p) {
    var h = url._r[0], m = /^([a-zA-Z][a-zA-Z0-9+.-]*:\/\/)([^\/?#]*@)?(.*)$/.exec(h);
    if (!m) return;
    reparse(url, m[1] + (u ? u + (p ? ':' + p : '') + '@' : '') + m[3]);
  }
  // Gives a URL another host, its port included.
  function urlSetHost(url, host) {
    var h = url._r[0], m = /^([a-zA-Z][a-zA-Z0-9+.-]*:\/\/)([^\/?#@]*@)?([^\/?#]*)(.*)$/.exec(h);
    if (!m) return;
    reparse(url, m[1] + (m[2] || '') + host + m[4]);
  }
  var searchIterator = pairIterators('URLSearchParams', searchPairs);
  class URLSearchParams {
    constructor(init = undefined) {
      BRAND_PLATFORM(this, 'URLSearchParams');
      hidden(this, '_l', []);
      hidden(this, '_u', null);
      if (init === undefined || init === null) return;
      if (typeof init === 'object' || typeof init === 'function') {
        if (typeof init[Symbol.iterator] === 'function') {
          var pair, p;
          for (pair of init) {
            p = Array.from(pair);
            if (p.length !== 2) throw new TypeError("Failed to construct 'URLSearchParams': Each pair must be an iterable [name, value] tuple");
            this._l.push([SAFE_STRING(p[0]), SAFE_STRING(p[1])]);
          }
        } else {
          Object.keys(init).forEach(function (k) { this._l.push([k, SAFE_STRING(init[k])]); }, this);
        }
      } else {
        searchParse(this, SAFE_STRING(init));
      }
    }
    get size() { return this._l.length; }
    append(k, v) { this._l.push([SAFE_STRING(k), SAFE_STRING(v)]); searchChanged(this); }
    delete(k, v = undefined) {
      k = SAFE_STRING(k);
      this._l = this._l.filter(function (e) { return !(e[0] === k && (v === undefined || e[1] === SAFE_STRING(v))); });
      searchChanged(this);
    }
    get(k) { k = SAFE_STRING(k); for (var i = 0; i < this._l.length; i++) if (this._l[i][0] === k) return this._l[i][1]; return null; }
    getAll(k) { k = SAFE_STRING(k); return this._l.filter(function (e) { return e[0] === k; }).map(function (e) { return e[1]; }); }
    has(k, v = undefined) {
      k = SAFE_STRING(k);
      return this._l.some(function (e) { return e[0] === k && (v === undefined || e[1] === SAFE_STRING(v)); });
    }
    set(k, v) {
      k = SAFE_STRING(k); v = SAFE_STRING(v);
      var found = false;
      this._l = this._l.filter(function (e) {
        if (e[0] !== k) return true;
        if (found) return false;
        found = true; e[1] = v; return true;
      });
      if (!found) this._l.push([k, v]);
      searchChanged(this);
    }
    sort() {
      var l = this._l.map(function (e, i) { return [e, i]; });
      l.sort(function (a, b) { return a[0][0] < b[0][0] ? -1 : a[0][0] > b[0][0] ? 1 : a[1] - b[1]; });
      this._l = l.map(function (x) { return x[0]; });
      searchChanged(this);
    }
    forEach(f, thisArg = undefined) { pairsForEach('URLSearchParams', this, searchPairs, f, thisArg); }
    keys() { return searchIterator(this, 0); }
    values() { return searchIterator(this, 1); }
    entries() { return searchIterator(this, -1); }
    toString() { return this._l.map(function (e) { return formEncode(e[0]) + '=' + formEncode(e[1]); }).join('&'); }
  }
  def(URLSearchParams.prototype, Symbol.iterator, URLSearchParams.prototype.entries);
  tag(URLSearchParams, 'URLSearchParams');

  var PARTS = ['href', 'origin', 'protocol', 'username', 'password', 'host', 'hostname', 'port', 'pathname', 'search', 'hash'];
  function reparse(url, text) {
    var r = parseURL(text);
    if (!r) return false;
    url._r = r;
    if (url._sp) searchParse(url._sp, r[9]);
    return true;
  }
  class URL {
    constructor(url, base = undefined) {
      var r = parseURL(SAFE_STRING(url), base === undefined ? undefined : SAFE_STRING(base));
      if (!r) throw new TypeError("Failed to construct 'URL': Invalid URL");
      BRAND_PLATFORM(this, 'URL');
      hidden(this, '_r', r);
      hidden(this, '_sp', null);
    }
    static canParse(url, base = undefined) { return !!parseURL(SAFE_STRING(url), base === undefined ? undefined : SAFE_STRING(base)); }
    static parse(url, base = undefined) { try { return new URL(url, base); } catch (e) { return null; } }
    static createObjectURL(object) {
      var url, bytes, record = null;
      if (arguments.length < 1) throw new TypeError("Failed to execute 'createObjectURL' on 'URL': 1 argument required, but only 0 present.");
      if (!(g.Blob && object instanceof g.Blob) && !(g.MediaSource && object instanceof g.MediaSource)) {
        throw new TypeError("Failed to execute 'createObjectURL' on 'URL': Overload resolution failed.");
      }
      url = 'blob:' + native.origin() + '/' + objectUuid();
      if (g.Blob && object instanceof g.Blob) {
        // The record is made before either table is filled, and the bytes are read once.
        bytes = object._bytes;
        record = ArrayBuffer.isView(bytes) ? [bytes, SAFE_STRING(object._type)] : null;
      }
      objectUrls.set(url, object);
      if (record !== null) {
        objectUrlBlobs[url] = record;
        if (objectUrlsShared) native.objectUrlPut(url, record[0], record[1]);
      }
      return url;
    }
    static revokeObjectURL(url) {
      if (arguments.length < 1) throw new TypeError("Failed to execute 'revokeObjectURL' on 'URL': 1 argument required, but only 0 present.");
      var key = SAFE_STRING(url);
      // What was pointed to the Blob before this is let read it (the URL was read then).
      if (objectUrlBlobs[key] !== undefined) native.objectUrlLeaves(key);
      objectUrls.delete(key);
      delete objectUrlBlobs[key];
      // A URL another thread made of the same origin is let go of as well.
      if (objectUrlsShared) native.objectUrlDrop(key);
    }
    get href() { return this._r[0]; }
    set href(v) { if (!reparse(this, SAFE_STRING(v))) throw new TypeError("Failed to set the 'href' property on 'URL': Invalid URL"); }
    get origin() { return this._r[1]; }
    get protocol() { return this._r[2]; }
    set protocol(v) { v = SAFE_STRING(v).replace(/:.*$/, ''); reparse(this, v + ':' + this._r[0].slice(this._r[2].length)); }
    get username() { return this._r[3]; }
    set username(v) { urlSetAuth(this, encodeURIComponent(SAFE_STRING(v)), this._r[4]); }
    get password() { return this._r[4]; }
    set password(v) { urlSetAuth(this, this._r[3], encodeURIComponent(SAFE_STRING(v))); }
    get host() { return this._r[5]; }
    set host(v) { v = SAFE_STRING(v); if (v) urlSetHost(this, v); }
    get hostname() { return this._r[6]; }
    set hostname(v) { v = SAFE_STRING(v); if (v) urlSetHost(this, v + (this._r[7] ? ':' + this._r[7] : '')); }
    get port() { return this._r[7]; }
    set port(v) { v = SAFE_STRING(v).replace(/[^0-9].*$/, ''); urlSetHost(this, this._r[6] + (v ? ':' + v : '')); }
    get pathname() { return this._r[8]; }
    set pathname(v) {
      v = SAFE_STRING(v);
      var h = this._r[0], m = /^([a-zA-Z][a-zA-Z0-9+.-]*:\/\/[^\/?#]*)([^?#]*)(.*)$/.exec(h);
      if (!m) return;
      reparse(this, m[1] + (v.charAt(0) === '/' ? '' : '/') + v.replace(/\?/g, '%3F').replace(/#/g, '%23') + m[3]);
    }
    get search() { return this._r[9]; }
    set search(v) { v = SAFE_STRING(v); if (v.charAt(0) === '?') v = v.slice(1); urlSetSearch(this, v); }
    get searchParams() {
      if (!this._sp) {
        var sp = new URLSearchParams(this._r[9]);
        sp._u = this;
        this._sp = sp;
      }
      return this._sp;
    }
    get hash() { return this._r[10]; }
    set hash(v) {
      v = SAFE_STRING(v); if (v.charAt(0) === '#') v = v.slice(1);
      var h = this._r[0], i = h.indexOf('#');
      reparse(this, (i < 0 ? h : h.slice(0, i)) + (v ? '#' + v : ''));
    }
    toString() { return this._r[0]; }
    toJSON() { return this._r[0]; }
  }
  tag(URL, 'URL');
  def(g, 'URLSearchParams', URLSearchParams);
  def(g, 'URL', URL);

