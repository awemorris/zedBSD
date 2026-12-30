// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- cookieStore (CookieStore, CookieChangeEvent)
  // The cookies of the document's URL read and written through promises.  They are the jar's, so what document.cookie sees is
  // what cookieStore sees; a write is made at once and only its promise waits for a later task.  A window whose document is not in a
  // secure context loses these names (bind/window.c).
  (function () {
    var DOCUMENT = g.document, DOCUMENT_URL = g.Document ? UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Document.prototype, 'URL').get) : null;
    var OBJECT_FREEZE = Object.freeze, SAFE_DATE = Date, DATE_TO_UTC = UNCURRY(Date.prototype.toUTCString);
    var CHAR_CODE_AT = UNCURRY(String.prototype.charCodeAt), MATH_FLOOR = Math.floor, SAFE_EVENT_TARGET = EventTarget;
    var TO_WELL_FORMED = typeof String.prototype.toWellFormed === 'function' ? UNCURRY(String.prototype.toWellFormed) : null;
    // The latest time a cookie date names, 9999-12-31 23:59:59 in milliseconds.
    var LATEST = 253402300799000;
    var eventStates = new SAFE_WEAK_MAP();

    // ---- Conversions
    function usv(x) { x = `${x}`; return TO_WELL_FORMED ? TO_WELL_FORMED(x) : x; }
    function fail(operation, message) { return contextTypeError("Failed to execute '" + operation + "' on 'CookieStore': ", message); }
    function readFail(operation, member, dictionary, message) {
      return fail(operation, "Failed to read the '" + member + "' property from '" + dictionary + "': " + message);
    }
    function isDictionary(x) { return x === undefined || x === null || typeof x === 'object' || typeof x === 'function'; }
    function member(dictionary, name) { return dictionary === undefined || dictionary === null ? undefined : dictionary[name]; }
    function push(list, value) { REFLECT_DEFINE_PROPERTY(list, list.length, { __proto__: null, value: value, writable: true, enumerable: true, configurable: true }); }
    // The length of a string in UTF-8 (a surrogate pair takes four bytes).
    function utf8Length(s) {
      var i, c, n = 0;
      for (i = 0; i < s.length; i++) {
        c = CHAR_CODE_AT(s, i);
        if (c < 0x80) n += 1;
        else if (c < 0x800) n += 2;
        else if (c >= 0xd800 && c < 0xdc00) { n += 4; i++; }
        else n += 3;
      }
      return n;
    }
    // Spaces and tabs off both ends, as the cookie parser drops them.
    function trim(s) {
      var from = 0, to = s.length, c;
      while (from < to && ((c = CHAR_CODE_AT(s, from)) === 0x20 || c === 0x09)) from++;
      while (to > from && ((c = CHAR_CODE_AT(s, to - 1)) === 0x20 || c === 0x09)) to--;
      return STRING_SLICE(s, from, to);
    }
    // Whether a text has a byte no cookie may have (a control character but the tab) or the semicolon that would end its part.
    function malformed(s) {
      var i, c;
      for (i = 0; i < s.length; i++) {
        c = CHAR_CODE_AT(s, i);
        if ((c < 0x20 && c !== 0x09) || c === 0x7f || c === 0x3b) return true;
      }
      return false;
    }
    function startsWith(s, prefix) { return STRING_TO_LOWER_CASE(STRING_SLICE(s, 0, prefix.length)) === prefix; }
    // Whether a Domain covers the host: the host itself, or a name above it (an IP address has no names above it).
    function covers(domain, host) {
      var c;
      if (domain === host) return true;
      if (host === '' || domain === '') return false;
      c = CHAR_CODE_AT(host, host.length - 1);
      if (CHAR_CODE_AT(host, 0) === 0x5b || (c >= 0x30 && c <= 0x39)) return false;
      return STRING_SLICE(host, host.length - domain.length - 1) === '.' + domain;
    }

    // ---- What the jar has
    // The records of native.cookieList(): the fields of each are parted by 0x1f and the records ended by 0x1e.
    function records(text) {
      var out = [], from = 0, end, at, next, fields;
      while ((end = STRING_INDEX_OF(text, '\x1e', from)) >= 0) {
        fields = [];
        at = from;
        while ((next = STRING_INDEX_OF(text, '\x1f', at)) >= 0 && next < end) {
          push(fields, STRING_SLICE(text, at, next));
          at = next + 1;
        }
        push(fields, STRING_SLICE(text, at, end));
        push(out, fields);
        from = end + 1;
      }
      return out;
    }
    function sameSiteName(flag) { return flag === 's' ? 'strict' : flag === 'n' ? 'none' : 'lax'; }
    // The CookieListItem of a record whose fields from at are: name, value, domain, path, expiry, Secure and SameSite.
    function item(f, at) {
      return { domain: f[at + 2] === '' ? null : f[at + 2], expires: f[at + 4] === '' ? null : +f[at + 4], name: f[at], partitioned: false,
        path: f[at + 3], sameSite: sameSiteName(f[at + 6]), secure: f[at + 5] === '1', value: f[at + 1] };
    }
    // The item of a cookie that went: no value and no expiry, and no SameSite when it had named none.
    function gone(f, at) {
      var out = { domain: f[at + 2] === '' ? null : f[at + 2], name: f[at], partitioned: false, path: f[at + 3] };
      if (f[at + 6] !== '') out.sameSite = sameSiteName(f[at + 6]);
      out.secure = f[at + 5] === '1';
      return out;
    }

    // ---- CookieStore
    // What a store answers with, which is its own window's: a method of another window's interface works on it the same way.
    function ownState() {
      return { kind: 'CookieStore',
        opaque: function () { return native.isOpaque(); },
        list: function () { return native.cookieList(); },
        write: function (line) { native.cookieWrite(line); },
        url: function () { return DOCUMENT_URL(DOCUMENT); },
        host: function () { var parts = parseURL(SAFE_STRING(native.origin())); return parts ? parts[6] : ''; } };
    }
    // What the receiver keeps; a TypeError for another object.
    function receiver(self, operation) {
      var s = WEAK_MAP_GET(REGISTRY, self);
      if (s === undefined || s.kind !== 'CookieStore') throw fail(operation, 'Illegal invocation');
      return s;
    }
    function denied(operation) {
      return new SAFE_DOM_EXCEPTION("Failed to execute '" + operation + "' on 'CookieStore': Access to the CookieStore API is denied in this context.", 'SecurityError');
    }
    // A later task, after every microtask of this one.
    function later() { return new SAFE_PROMISE(function (resolve) { SET_TIMEOUT(function () { resolve(); }, 0); }); }
    // The name and URL get() and getAll() ask with: name null for any.  The URL, when given, must be the document's but for its fragment.
    function query(operation, s, args) {
      var options = args[0], name, url, base, parsed, hash;
      if (args.length > 0 && !isDictionary(options)) return { name: usv(options), empty: false };
      name = member(options, 'name');
      name = name === undefined ? null : usv(name);
      url = member(options, 'url');
      if (url !== undefined) {
        url = usv(url);
        base = s.url();
        parsed = parseURL(url, base);
        hash = parsed ? STRING_INDEX_OF(parsed[0], '#') : -1;
        if (hash >= 0) parsed[0] = STRING_SLICE(parsed[0], 0, hash);
        hash = STRING_INDEX_OF(base, '#');
        if (hash >= 0) base = STRING_SLICE(base, 0, hash);
        if (!parsed || parsed[0] !== base) throw fail(operation, 'URL must match the document URL');
      }
      return { name: name, empty: name === null && url === undefined };
    }
    // The cookies a query names, in document.cookie's order.
    function matching(operation, s, asked) {
      var text, list, out = [], i;
      if (s.opaque()) throw denied(operation);
      text = s.list();
      if (text === null) throw denied(operation);
      list = records(text);
      for (i = 0; i < list.length; i++) {
        if (asked.name === null || list[i][0] === asked.name) push(out, item(list[i], 0));
      }
      return out;
    }

    // ---- set() and delete()
    function expiry(value, operation, dictionary) {
      if (value === undefined || value === null) return null;
      value = +value;
      if (value !== value || value === 1 / 0 || value === -1 / 0) throw readFail(operation, 'expires', dictionary, 'The provided double value is non-finite.');
      return value;
    }
    // The CookieInit of set(name, value) or of set(options), its members read in the order of their names.
    function init(args) {
      var options = args[0], cookie = { domain: null, expires: null, maxAge: null, name: '', path: '/', sameSite: 'strict', value: '' }, x;
      if (args.length < 1) throw fail('set', '1 argument required, but only 0 present.');
      if (args.length >= 2) {
        cookie.name = usv(options);
        cookie.value = usv(args[1]);
        return cookie;
      }
      if (!isDictionary(options)) throw fail('set', "The provided value is not of type 'CookieInit'.");
      x = member(options, 'domain');
      if (x !== undefined && x !== null) cookie.domain = usv(x);
      cookie.expires = expiry(member(options, 'expires'), 'set', 'CookieInit');
      x = member(options, 'maxAge');
      if (x !== undefined && x !== null) {
        x = +x;
        if (x !== x || x === 1 / 0 || x === -1 / 0) x = 0;
        x = x < 0 ? -MATH_FLOOR(-x) : MATH_FLOOR(x);
        cookie.maxAge = x > 1e15 ? 1e15 : x < -1e15 ? -1e15 : x;
      }
      x = member(options, 'name');
      if (x === undefined) throw readFail('set', 'name', 'CookieInit', 'Required member is undefined.');
      cookie.name = usv(x);
      // The store has no place to keep partitions apart, so partitioned is read and left.
      !!member(options, 'partitioned');
      x = member(options, 'path');
      if (x !== undefined) cookie.path = usv(x);
      x = member(options, 'sameSite');
      if (x !== undefined) {
        x = `${x}`;
        if (x !== 'strict' && x !== 'lax' && x !== 'none') throw readFail('set', 'sameSite', 'CookieInit', "The provided value '" + x + "' is not a valid enum value of type CookieSameSite.");
        cookie.sameSite = x;
      }
      x = member(options, 'value');
      if (x === undefined) throw readFail('set', 'value', 'CookieInit', 'Required member is undefined.');
      cookie.value = usv(x);
      return cookie;
    }
    // The CookieStoreDeleteOptions of delete(name) or of delete(options).
    function removal(args) {
      var options = args[0], cookie = { domain: null, expires: null, maxAge: null, name: '', path: '/', sameSite: 'strict', value: '' }, x;
      if (args.length < 1) throw fail('delete', '1 argument required, but only 0 present.');
      if (!isDictionary(options)) {
        cookie.name = usv(options);
        return cookie;
      }
      x = member(options, 'domain');
      if (x !== undefined && x !== null) cookie.domain = usv(x);
      x = member(options, 'name');
      if (x === undefined) throw readFail('delete', 'name', 'CookieStoreDeleteOptions', 'Required member is undefined.');
      cookie.name = usv(x);
      !!member(options, 'partitioned');
      x = member(options, 'path');
      if (x !== undefined) cookie.path = usv(x);
      return cookie;
    }
    // What the jar would drop without a word is refused here, so that the page hears of it (deleting is checked the same way).
    function check(operation, s, cookie) {
      var name = cookie.name, value = cookie.value, path = cookie.path, domain = cookie.domain, prefix;
      if (cookie.expires !== null && cookie.maxAge !== null) throw fail(operation, 'Cookie expires and maxAge cannot both be specified');
      name = trim(name);
      value = trim(value);
      if (operation === 'set') {
        if (name === '' && value === '') throw fail(operation, 'Cookie name and value both cannot be empty');
        if (name === '' && STRING_INDEX_OF(value, '=') >= 0) throw fail(operation, "Cookie value cannot contain '=' if the name is empty");
      }
      if (STRING_INDEX_OF(name, '=') >= 0) throw fail(operation, "Cookie name cannot contain '='");
      if (domain !== null) {
        if (CHAR_CODE_AT(domain, 0) === 0x2e) throw fail(operation, 'Cookie domain cannot start with "."');
        if (!covers(STRING_TO_LOWER_CASE(domain), s.host())) throw fail(operation, 'Cookie domain must domain-match current host');
      }
      if (CHAR_CODE_AT(path, 0) !== 0x2f) throw fail(operation, 'Cookie path must start with "/"');
      if (startsWith(name, '__host-')) {
        if (path !== '/') throw fail(operation, 'Cookies with "__Host-" prefix cannot have a non-"/" path');
        if (domain !== null) throw fail(operation, 'Cookies with "__Host-" prefix cannot have a domain');
      }
      prefix = startsWith(name, '__http-') ? '__Http-' : startsWith(name, '__host-http-') ? '__Host-Http-' : '';
      if (prefix !== '') throw fail(operation, 'Cookies with "' + prefix + '" prefix cannot be set using the CookieStore API.');
      if (malformed(name) || malformed(value) || malformed(path) || (domain !== null && malformed(domain)) ||
          (name === '' && (startsWith(value, '__secure-') || startsWith(value, '__host-'))) ||
          utf8Length(name) + utf8Length(value) > 4096 || utf8Length(path) > 1024 || (domain !== null && utf8Length(domain) > 1024)) {
        throw fail(operation, 'Cookie was malformed and could not be stored, due to problem(s) while parsing.');
      }
      cookie.name = name;
      cookie.value = value;
    }
    // Writes a checked cookie as a Set-Cookie line, through the same door as document.cookie.
    function store(operation, s, cookie, extra) {
      var line = cookie.name === '' ? '=' + cookie.value : cookie.name + '=' + cookie.value;
      line += '; path=' + cookie.path;
      if (cookie.domain !== null) line += '; domain=' + cookie.domain;
      line += extra;
      if (s.opaque()) throw denied(operation);
      s.write(line);
    }
    function write(s, cookie) {
      var extra = '; secure; samesite=' + cookie.sameSite, when;
      if (cookie.expires !== null) {
        when = cookie.expires < 0 ? 0 : cookie.expires > LATEST ? LATEST : cookie.expires;
        extra += '; expires=' + DATE_TO_UTC(new SAFE_DATE(when));
      }
      if (cookie.maxAge !== null) extra += '; max-age=' + cookie.maxAge;
      store('set', s, cookie, extra);
    }
    function erase(s, cookie) {
      // The jar drops a cookie with neither a name nor a value, so a nameless one is deleted with a value.
      if (cookie.name === '') cookie.value = 'x';
      store('delete', s, cookie, '; secure; max-age=0');
    }

    class CookieStore extends SAFE_EVENT_TARGET {
      constructor(key = undefined) {
        if (key !== KEY) throw illegalConstructor('CookieStore', new.target);
        super();
        WEAK_MAP_SET(REGISTRY, this, ownState());
      }
      async get(options = undefined) {
        var s, asked, found;
        s = receiver(this, 'get');
        asked = query('get', s, arguments);
        if (asked.empty) throw fail('get', 'CookieStoreGetOptions must not be empty');
        found = matching('get', s, asked);
        await later();
        return found.length > 0 ? found[0] : null;
      }
      async getAll(options = undefined) {
        var s, found;
        s = receiver(this, 'getAll');
        found = matching('getAll', s, query('getAll', s, arguments));
        await later();
        return found;
      }
      async set(options) {
        var s, cookie;
        s = receiver(this, 'set');
        cookie = init(arguments);
        check('set', s, cookie);
        write(s, cookie);
        await later();
      }
      async delete(options) {
        var s, cookie;
        s = receiver(this, 'delete');
        cookie = removal(arguments);
        check('delete', s, cookie);
        erase(s, cookie);
        await later();
      }
    }
    tag(CookieStore, 'CookieStore');
    ownHandler(CookieStore.prototype, 'change');
    def(g, 'CookieStore', CookieStore);
    var own = new CookieStore(KEY);
    windowValue('cookieStore', own);

    // ---- CookieChangeEvent
    // The CookieListItem of a page's dictionary: the members it has, converted, in the order of their names.
    function listItem(source) {
      var out = {}, names = ['domain', 'expires', 'name', 'partitioned', 'path', 'sameSite', 'secure', 'value'], i, x;
      if (!isDictionary(source)) throw new SAFE_TYPE_ERROR("Failed to construct 'CookieChangeEvent': The provided value is not of type 'CookieListItem'.");
      for (i = 0; i < names.length; i++) {
        x = member(source, names[i]);
        if (x === undefined) continue;
        if (names[i] === 'partitioned' || names[i] === 'secure') x = !!x;
        else if (names[i] === 'expires') x = x === null ? null : +x;
        else if (names[i] === 'domain') x = x === null ? null : usv(x);
        else x = usv(x);
        out[names[i]] = x;
      }
      return out;
    }
    function itemList(source) {
      var out = [], x;
      if (source === undefined) return out;
      if (source === null || typeof source !== 'object' && typeof source !== 'function') throw new SAFE_TYPE_ERROR("Failed to construct 'CookieChangeEvent': The provided value cannot be converted to a sequence.");
      for (x of source) push(out, listItem(x));
      return out;
    }
    function eventState(self) {
      var s = WEAK_MAP_GET(eventStates, self);
      if (s === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return s;
    }
    class CookieChangeEvent extends SAFE_EVENT {
      constructor(type) {
        var options = arguments[1], deleted, changed;
        if (arguments.length < 1) throw new SAFE_TYPE_ERROR("Failed to construct 'CookieChangeEvent': 1 argument required, but only 0 present.");
        if (!isDictionary(options)) throw new SAFE_TYPE_ERROR("Failed to construct 'CookieChangeEvent': The provided value is not of type 'CookieChangeEventInit'.");
        super(type, options);
        changed = itemList(member(options, 'changed'));
        deleted = itemList(member(options, 'deleted'));
        WEAK_MAP_SET(eventStates, this, { changed: OBJECT_FREEZE(changed), deleted: OBJECT_FREEZE(deleted) });
      }
      get changed() { return eventState(this).changed; }
      get deleted() { return eventState(this).deleted; }
    }
    tag(CookieChangeEvent, 'CookieChangeEvent');
    def(g, 'CookieChangeEvent', CookieChangeEvent);

    // ---- The change events
    // The window watches the jar only while something listens to its store: the store's listeners come and go through the
    // two methods below (its own, so that the interface keeps its members), and onchange through the setter wrapped here.
    function watch() { native.cookieWatch(native.hasListeners(own)); }
    hidden(own, 'addEventListener', function addEventListener(type, listener) {
      REFLECT_APPLY(SAFE_EVENT_TARGET.prototype.addEventListener, this, arguments);
      watch();
    });
    hidden(own, 'removeEventListener', function removeEventListener(type, listener) {
      REFLECT_APPLY(SAFE_EVENT_TARGET.prototype.removeEventListener, this, arguments);
      watch();
    });
    var onchange = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(CookieStore.prototype, 'onchange');
    REFLECT_DEFINE_PROPERTY(CookieStore.prototype, 'onchange', { __proto__: null, get: onchange.get, set: function (v) {
      REFLECT_APPLY(onchange.set, this, [v]);
      if (this === own) watch();
    } });
    // The native hook: one event for each change of the jar since the last time, for as long as something listens.
    native.setCookieHook(function () {
      var list = records(native.cookieChanges()), i, fields, event, state, items;
      for (i = 0; i < list.length && native.hasListeners(own); i++) {
        fields = list[i];
        event = new CookieChangeEvent('change');
        state = WEAK_MAP_GET(eventStates, event);
        items = [];
        if (fields[0] === '+') { push(items, item(fields, 1)); state.changed = OBJECT_FREEZE(items); }
        else { push(items, gone(fields, 1)); state.deleted = OBJECT_FREEZE(items); }
        native.fire(own, event, 'change');
      }
      watch();
    });
  })();
