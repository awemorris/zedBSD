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
  // The state of a URLSearchParams is { self, list, url } (url: the record of the URL whose query it is, or null) and of a URL
  // { self, parts, params } (parts: what parseURL gave, params: the record of its searchParams once one was made).
  var SEARCH_SLOT = PRIVATE_SLOT('URLSearchParams'), URL_SLOT = PRIVATE_SLOT('URL');
  function searchOf(self) {
    var search = SEARCH_SLOT.get(self);
    if (search === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
    return search;
  }
  function urlOf(self) {
    var url = URL_SLOT.get(self);
    if (url === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
    return url;
  }
  function searchPairs(params) { return searchOf(params).list; }
  // What a URLSearchParams and a URL do for each other is in functions of their own: a script sees no member of either for it.
  // Fills the list from a query string.
  function searchParse(search, s) {
    if (s.charAt(0) === '?') s = s.slice(1);
    search.list.length = 0;
    if (s === '') return;
    s.split('&').forEach(function (part) {
      if (part === '') return;
      var i = part.indexOf('=');
      search.list.push(i < 0 ? [formDecode(part), ''] : [formDecode(part.slice(0, i)), formDecode(part.slice(i + 1))]);
    });
  }
  // The list as a query string (URL's application/x-www-form-urlencoded serializer).
  function searchText(search) { return search.list.map(function (e) { return formEncode(e[0]) + '=' + formEncode(e[1]); }).join('&'); }
  // Writes a changed list into the query of the URL it belongs to.
  function searchChanged(search) { if (search.url) urlSetSearch(search.url, searchText(search)); }
  // Gives a URL another query.
  function urlSetSearch(url, s) {
    var h = url.parts[0], i = h.indexOf('#'), hash = i < 0 ? '' : h.slice(i), rest = i < 0 ? h : h.slice(0, i), q = rest.indexOf('?');
    if (q >= 0) rest = rest.slice(0, q);
    reparse(url, rest + (s ? '?' + s : '') + hash);
  }
  // Gives a URL another user name and password.
  function urlSetAuth(url, u, p) {
    var h = url.parts[0], m = /^([a-zA-Z][a-zA-Z0-9+.-]*:\/\/)([^\/?#]*@)?(.*)$/.exec(h);
    if (!m) return;
    reparse(url, m[1] + (u ? u + (p ? ':' + p : '') + '@' : '') + m[3]);
  }
  // Gives a URL another host, its port included.
  function urlSetHost(url, host) {
    var h = url.parts[0], m = /^([a-zA-Z][a-zA-Z0-9+.-]*:\/\/)([^\/?#@]*@)?([^\/?#]*)(.*)$/.exec(h);
    if (!m) return;
    reparse(url, m[1] + (m[2] || '') + host + m[4]);
  }
  var searchIterator = pairIterators('URLSearchParams', searchPairs);
  class URLSearchParams {
    constructor(init = undefined) {
      BRAND_PLATFORM(this, 'URLSearchParams');
      var search = { __proto__: null, self: this, list: [], url: null };
      SEARCH_SLOT.put(this, search);
      if (init === undefined || init === null) return;
      if (typeof init === 'object' || typeof init === 'function') {
        if (typeof init[Symbol.iterator] === 'function') {
          var pair, p;
          for (pair of init) {
            p = Array.from(pair);
            if (p.length !== 2) throw new TypeError("Failed to construct 'URLSearchParams': Each pair must be an iterable [name, value] tuple");
            search.list.push([SAFE_STRING(p[0]), SAFE_STRING(p[1])]);
          }
        } else {
          Object.keys(init).forEach(function (k) { search.list.push([k, SAFE_STRING(init[k])]); });
        }
      } else {
        searchParse(search, SAFE_STRING(init));
      }
    }
    get size() { return searchOf(this).list.length; }
    append(k, v) { var search = searchOf(this); search.list.push([SAFE_STRING(k), SAFE_STRING(v)]); searchChanged(search); }
    delete(k, v = undefined) {
      var search = searchOf(this);
      k = SAFE_STRING(k);
      search.list = search.list.filter(function (e) { return !(e[0] === k && (v === undefined || e[1] === SAFE_STRING(v))); });
      searchChanged(search);
    }
    get(k) { var list = searchOf(this).list; k = SAFE_STRING(k); for (var i = 0; i < list.length; i++) if (list[i][0] === k) return list[i][1]; return null; }
    getAll(k) { var search = searchOf(this); k = SAFE_STRING(k); return search.list.filter(function (e) { return e[0] === k; }).map(function (e) { return e[1]; }); }
    has(k, v = undefined) {
      var search = searchOf(this);
      k = SAFE_STRING(k);
      return search.list.some(function (e) { return e[0] === k && (v === undefined || e[1] === SAFE_STRING(v)); });
    }
    set(k, v) {
      var search = searchOf(this);
      k = SAFE_STRING(k); v = SAFE_STRING(v);
      var found = false;
      search.list = search.list.filter(function (e) {
        if (e[0] !== k) return true;
        if (found) return false;
        found = true; e[1] = v; return true;
      });
      if (!found) search.list.push([k, v]);
      searchChanged(search);
    }
    sort() {
      var search = searchOf(this);
      var l = search.list.map(function (e, i) { return [e, i]; });
      l.sort(function (a, b) { return a[0][0] < b[0][0] ? -1 : a[0][0] > b[0][0] ? 1 : a[1] - b[1]; });
      search.list = l.map(function (x) { return x[0]; });
      searchChanged(search);
    }
    forEach(f, thisArg = undefined) { pairsForEach('URLSearchParams', this, searchPairs, f, thisArg); }
    keys() { return searchIterator(this, 0); }
    values() { return searchIterator(this, 1); }
    entries() { return searchIterator(this, -1); }
    toString() { return searchText(searchOf(this)); }
  }
  def(URLSearchParams.prototype, Symbol.iterator, URLSearchParams.prototype.entries);
  tag(URLSearchParams, 'URLSearchParams');

  var PARTS = ['href', 'origin', 'protocol', 'username', 'password', 'host', 'hostname', 'port', 'pathname', 'search', 'hash'];
  function reparse(url, text) {
    var r = parseURL(text);
    if (!r) return false;
    url.parts = r;
    if (url.params) searchParse(url.params, r[9]);
    return true;
  }
  class URL {
    constructor(url, base = undefined) {
      var r = parseURL(SAFE_STRING(url), base === undefined ? undefined : SAFE_STRING(base));
      if (!r) throw new TypeError("Failed to construct 'URL': Invalid URL");
      BRAND_PLATFORM(this, 'URL');
      URL_SLOT.put(this, { __proto__: null, self: this, parts: r, params: null });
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
    get href() { return urlOf(this).parts[0]; }
    set href(v) { var url = urlOf(this); if (!reparse(url, SAFE_STRING(v))) throw new TypeError("Failed to set the 'href' property on 'URL': Invalid URL"); }
    get origin() { return urlOf(this).parts[1]; }
    get protocol() { return urlOf(this).parts[2]; }
    set protocol(v) { var url = urlOf(this); v = SAFE_STRING(v).replace(/:.*$/, ''); reparse(url, v + ':' + url.parts[0].slice(url.parts[2].length)); }
    get username() { return urlOf(this).parts[3]; }
    set username(v) { var url = urlOf(this); urlSetAuth(url, encodeURIComponent(SAFE_STRING(v)), url.parts[4]); }
    get password() { return urlOf(this).parts[4]; }
    set password(v) { var url = urlOf(this); urlSetAuth(url, url.parts[3], encodeURIComponent(SAFE_STRING(v))); }
    get host() { return urlOf(this).parts[5]; }
    set host(v) { var url = urlOf(this); v = SAFE_STRING(v); if (v) urlSetHost(url, v); }
    get hostname() { return urlOf(this).parts[6]; }
    set hostname(v) { var url = urlOf(this); v = SAFE_STRING(v); if (v) urlSetHost(url, v + (url.parts[7] ? ':' + url.parts[7] : '')); }
    get port() { return urlOf(this).parts[7]; }
    set port(v) { var url = urlOf(this); v = SAFE_STRING(v).replace(/[^0-9].*$/, ''); urlSetHost(url, url.parts[6] + (v ? ':' + v : '')); }
    get pathname() { return urlOf(this).parts[8]; }
    set pathname(v) {
      var url = urlOf(this);
      v = SAFE_STRING(v);
      var h = url.parts[0], m = /^([a-zA-Z][a-zA-Z0-9+.-]*:\/\/[^\/?#]*)([^?#]*)(.*)$/.exec(h);
      if (!m) return;
      reparse(url, m[1] + (v.charAt(0) === '/' ? '' : '/') + v.replace(/\?/g, '%3F').replace(/#/g, '%23') + m[3]);
    }
    get search() { return urlOf(this).parts[9]; }
    set search(v) { var url = urlOf(this); v = SAFE_STRING(v); if (v.charAt(0) === '?') v = v.slice(1); urlSetSearch(url, v); }
    get searchParams() {
      var url = urlOf(this);
      if (!url.params) {
        var search = searchOf(new URLSearchParams(url.parts[9]));
        search.url = url;
        url.params = search;
      }
      return url.params.self;
    }
    get hash() { return urlOf(this).parts[10]; }
    set hash(v) {
      var url = urlOf(this);
      v = SAFE_STRING(v); if (v.charAt(0) === '#') v = v.slice(1);
      var h = url.parts[0], i = h.indexOf('#');
      reparse(url, (i < 0 ? h : h.slice(0, i)) + (v ? '#' + v : ''));
    }
    toString() { return urlOf(this).parts[0]; }
    toJSON() { return urlOf(this).parts[0]; }
  }
  tag(URL, 'URL');
  def(g, 'URLSearchParams', URLSearchParams);
  def(g, 'URL', URL);

