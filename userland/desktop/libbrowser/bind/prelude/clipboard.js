// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- The clipboard: DataTransfer and its items, ClipboardEvent, navigator.clipboard, and the copy, cut and selectAll of execCommand.
  // What was pasted reaches a page only through the clipboardData of the paste event the person's own paste fires: the browser calls the
  // hook below for the event, with the text in a read-only DataTransfer, and once the dispatch has returned the DataTransfer is
  // emptied and stays so.  Nothing here asks for the clipboard's text: the natives have no call that gives it.
  if (g.navigator && typeof g.Document === 'function') (function () {
    var OWN = 0, WRITE = 1, READ = 2, GONE = 3;      // what a script may do with a DataTransfer: its own, a copy's, a paste's, one whose event is over
    var COPY = 0, CUT = 1, PASTE = 2, SELECT_ALL = 3, DELETE = 4, FORWARD_DELETE = 5, INSERT_TEXT = 6, INSERT_HTML = 7;
    var TOKEN = {}, TRANSFERS = new SAFE_WEAK_MAP(), LISTS = new SAFE_WEAK_MAP(), ITEMS = new SAFE_WEAK_MAP(), DATA = new SAFE_WEAK_MAP();
    var FREEZE = Object.freeze, SPLICE = UNCURRY(Array.prototype.splice);

    function of(map, self) { var s = WEAK_MAP_GET(map, self); if (s === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation'); return s; }
    // Appends without a setter a page may have put on Array.prototype.
    function push(a, v) { REFLECT_DEFINE_PROPERTY(a, a.length, { __proto__: null, value: v, writable: true, enumerable: true, configurable: true }); }
    function need(a, n, name, on) {
      if (a.length < n) throw new SAFE_TYPE_ERROR("Failed to execute '" + name + "' on '" + on + "': " + n + ' argument' + (n === 1 ? '' : 's') + ' required, but only ' + a.length + ' present.');
    }
    // The type as the list keeps it: lower case, and the two old names.
    function kind(type) {
      type = STRING_TO_LOWER_CASE(`${type}`);
      if (type === 'text') return 'text/plain';
      return type === 'url' ? 'text/uri-list' : type;
    }
    function isFile(v) { return typeof g.File === 'function' && v instanceof g.File; }
    function find(s, type) { for (var i = 0; i < s.entries.length; i++) if (s.entries[i].kind === 'string' && s.entries[i].type === type) return i; return -1; }
    function writable(s) { return s.mode === OWN || s.mode === WRITE; }
    // The entries changed: the types and files are made again, and the list's numbered items are the entries of now.
    function changed(s) {
      var i, list = s.list;
      s.types = null;
      s.files = null;
      if (!list) return;
      for (i = 0; i < s.entries.length; i++) REFLECT_DEFINE_PROPERTY(list, i, { __proto__: null, value: itemOf(s, s.entries[i]), writable: false, enumerable: true, configurable: true });
      for (; i < s.shown; i++) REFLECT_DELETE_PROPERTY(list, i);   // a list the page froze keeps its old items, which answer nothing
      s.shown = s.entries.length;
    }
    function put(s, type, text) {
      var i = find(s, type);
      if (i >= 0) SPLICE(s.entries, i, 1);
      push(s.entries, { kind: 'string', type: type, text: text, file: null, item: null });
      changed(s);
    }
    function create(mode) {
      var dt = OBJECT_CREATE(DataTransfer.prototype);
      WEAK_MAP_SET(TRANSFERS, dt, { mode: mode, entries: [], types: null, list: null, shown: 0, files: null, drop: 'none', allowed: mode === OWN ? 'none' : 'uninitialized' });
      return dt;
    }
    // The end of the event: the data goes, for whoever kept the object, its list or an item.
    function end(dt) { var s = WEAK_MAP_GET(TRANSFERS, dt); s.mode = GONE; s.entries = []; changed(s); }

    var DataTransfer = class DataTransfer { constructor() { WEAK_MAP_SET(TRANSFERS, this, { mode: OWN, entries: [], types: null, list: null, shown: 0, files: null, drop: 'none', allowed: 'none' }); } };
    function accessor(C, name, get, set) { REFLECT_DEFINE_PROPERTY(C.prototype, name, { __proto__: null, get: get, set: set, enumerable: true, configurable: true }); }
    accessor(DataTransfer, 'dropEffect', function () { return of(TRANSFERS, this).drop; }, function (v) {
      var s = of(TRANSFERS, this);
      v = `${v}`;
      if (v === 'none' || v === 'copy' || v === 'link' || v === 'move') s.drop = v;
    });
    accessor(DataTransfer, 'effectAllowed', function () { return of(TRANSFERS, this).allowed; }, function (v) {
      var s = of(TRANSFERS, this);
      v = `${v}`;
      if (writable(s) && REGEXP_TEST(/^(none|copy|copyLink|copyMove|link|linkMove|move|all|uninitialized)$/, v)) s.allowed = v;
    });
    accessor(DataTransfer, 'items', function () {
      var s = of(TRANSFERS, this);
      if (!s.list) { s.list = OBJECT_CREATE(DataTransferItemList.prototype); WEAK_MAP_SET(LISTS, s.list, s); changed(s); }
      return s.list;
    }, undefined);
    accessor(DataTransfer, 'types', function () {
      var s = of(TRANSFERS, this), i, a, hasFile = false;
      if (!s.types) {
        a = [];
        for (i = 0; i < s.entries.length; i++) {
          if (s.entries[i].kind === 'file') hasFile = true;
          else push(a, s.entries[i].type);
        }
        if (hasFile) push(a, 'Files');
        s.types = FREEZE(a);
      }
      return s.types;
    }, undefined);
    accessor(DataTransfer, 'files', function () {
      var s = of(TRANSFERS, this), i, a;
      if (!s.files) {
        a = [];
        for (i = 0; i < s.entries.length; i++) {
          if (s.entries[i].kind === 'file') push(a, s.entries[i].file);
        }
        s.files = FREEZE(a);
      }
      return s.files;
    }, undefined);
    def(DataTransfer.prototype, 'clearData', function clearData(format = undefined) {
      var s = of(TRANSFERS, this), i, kept;
      if (!writable(s)) return;
      if (format === undefined) {
        kept = [];
        for (i = 0; i < s.entries.length; i++) if (s.entries[i].kind === 'file') push(kept, s.entries[i]);
        s.entries = kept;
      } else if ((i = find(s, kind(format))) >= 0) {
        SPLICE(s.entries, i, 1);
      }
      changed(s);
    });
    def(DataTransfer.prototype, 'getData', function getData(format) {
      var s = of(TRANSFERS, this), i;
      need(arguments, 1, 'getData', 'DataTransfer');
      i = find(s, kind(format));
      return i < 0 ? '' : s.entries[i].text;
    });
    def(DataTransfer.prototype, 'setData', function setData(format, data) {
      var s = of(TRANSFERS, this);
      need(arguments, 2, 'setData', 'DataTransfer');
      format = kind(format);
      data = `${data}`;
      if (writable(s)) put(s, format, data);
    });
    def(DataTransfer.prototype, 'setDragImage', function setDragImage(image, x, y) { of(TRANSFERS, this); need(arguments, 3, 'setDragImage', 'DataTransfer'); });
    tag(DataTransfer, 'DataTransfer');
    def(g, 'DataTransfer', DataTransfer);

    function DataTransferItem() { throw illegalConstructor('DataTransferItem', new.target); }
    function itemOf(s, entry) {
      if (!entry.item) { entry.item = OBJECT_CREATE(DataTransferItem.prototype); WEAK_MAP_SET(ITEMS, entry.item, { of: s, entry: entry }); }
      return entry.item;
    }
    // An item answers while its entry is in the list of an event that lasts.
    function live(self) { var it = of(ITEMS, self), i; for (i = 0; i < it.of.entries.length; i++) if (it.of.entries[i] === it.entry) return it.entry; return null; }
    accessor(DataTransferItem, 'kind', function () { var e = live(this); return e ? e.kind : ''; }, undefined);
    accessor(DataTransferItem, 'type', function () { var e = live(this); return e ? e.type : ''; }, undefined);
    def(DataTransferItem.prototype, 'getAsFile', function getAsFile() { var e = live(this); return e && e.kind === 'file' ? e.file : null; });
    def(DataTransferItem.prototype, 'getAsString', function getAsString(callback) {
      var e = live(this), text;
      need(arguments, 1, 'getAsString', 'DataTransferItem');
      if (typeof callback !== 'function' || !e || e.kind !== 'string') return;
      text = e.text;
      SET_TIMEOUT(function () { callback(text); }, 0);
    });
    def(DataTransferItem.prototype, 'webkitGetAsEntry', function webkitGetAsEntry() { of(ITEMS, this); return null; });
    tag(DataTransferItem, 'DataTransferItem');
    def(g, 'DataTransferItem', DataTransferItem);

    function DataTransferItemList() { throw illegalConstructor('DataTransferItemList', new.target); }
    accessor(DataTransferItemList, 'length', function () { return of(LISTS, this).entries.length; }, undefined);
    def(DataTransferItemList.prototype, 'add', function add(data, type) {
      var s = of(LISTS, this);
      if (arguments.length === 1) {
        if (!isFile(data)) throw new SAFE_TYPE_ERROR("Failed to execute 'add' on 'DataTransferItemList': parameter 1 is not of type 'File'.");
        if (!writable(s)) return null;
        push(s.entries, { kind: 'file', type: STRING_TO_LOWER_CASE(`${data.type}`), text: '', file: data, item: null });
        changed(s);
        return itemOf(s, s.entries[s.entries.length - 1]);
      }
      need(arguments, 2, 'add', 'DataTransferItemList');
      data = `${data}`;
      type = STRING_TO_LOWER_CASE(`${type}`);
      if (!writable(s)) return null;
      if (find(s, type) >= 0) throw new SAFE_DOM_EXCEPTION("Failed to execute 'add' on 'DataTransferItemList': An item already exists for type '" + type + "'.", 'NotSupportedError');
      put(s, type, data);
      return itemOf(s, s.entries[s.entries.length - 1]);
    });
    def(DataTransferItemList.prototype, 'clear', function clear() { var s = of(LISTS, this); if (writable(s)) { s.entries = []; changed(s); } });
    def(DataTransferItemList.prototype, 'remove', function remove(index) {
      var s = of(LISTS, this);
      need(arguments, 1, 'remove', 'DataTransferItemList');
      if (!writable(s)) throw new SAFE_DOM_EXCEPTION("Failed to execute 'remove' on 'DataTransferItemList': The list is not writable.", 'InvalidStateError');
      SPLICE(s.entries, index >>> 0, 1);
      changed(s);
    });
    tag(DataTransferItemList, 'DataTransferItemList');
    def(g, 'DataTransferItemList', DataTransferItemList);

    var ClipboardEvent = class ClipboardEvent extends SAFE_EVENT {
      constructor(type, init = undefined) {
        var d;
        if (arguments.length < 1) throw new SAFE_TYPE_ERROR("Failed to construct 'ClipboardEvent': 1 argument required, but only 0 present.");
        super(type, init);
        d = init === undefined || init === null ? null : init.clipboardData;
        if (d === undefined || d === null) d = null;
        else if (WEAK_MAP_GET(TRANSFERS, d) === undefined) throw new SAFE_TYPE_ERROR("Failed to construct 'ClipboardEvent': Failed to read the 'clipboardData' property from 'ClipboardEventInit': Failed to convert value to 'DataTransfer'.");
        WEAK_MAP_SET(DATA, this, { data: d });
      }
    };
    accessor(ClipboardEvent, 'clipboardData', function () { return of(DATA, this).data; }, undefined);
    tag(ClipboardEvent, 'ClipboardEvent');
    def(g, 'ClipboardEvent', ClipboardEvent);
    EVENT_INTERFACES.ClipboardEvent = ClipboardEvent;

    // What the browser asks for its own command, a step at a time (the browser fires the events itself, so that the jobs of each listener
    // run before the next one): where the event goes when no control has the focus, null for a cut or copy of nothing; the event's
    // DataTransfer, a paste's when null is given and a copy's otherwise, which the browser keeps; a form of a paste for it, its type and
    // what it holds; the event with it, made without looking at what a page put in the way of the interfaces; the end of the event, which
    // hands what a listener of a copy left there to clipboardLeave and empties the DataTransfer; and the selection's text.
    var TARGET = 0, TRANSFER = 1, EVENT = 2, END = 3, TEXT = 4, ALL = 5, SELECTED = 6, ADD = 7;
    // A selection in text right in a shadow root has no element of its own there: the event goes to the root's host.
    var SHADOW_HOST = typeof g.ShadowRoot === 'function' ? UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.ShadowRoot.prototype, 'host').get) : null;
    native.setClipboardHook(function (step, value, data, form) {
      var n, s, i, e;
      if (step === TARGET) {
        n = SELECTION.focus(g.document);
        if (n && NODE_KIND(n) !== 1) n = NODE_PARENT(n);
        if (n && SHADOW_HOST && NODE_KIND(n) === 11) n = SHADOW_HOST(n);
        return n && NODE_KIND(n) === 1 ? n : g.document.activeElement || g.document.body || g.document.documentElement;
      }
      if (step === TRANSFER) return create(value === undefined ? WRITE : READ);
      if (step === ADD) {
        if (data === 'text/plain') push(WEAK_MAP_GET(TRANSFERS, value).entries, { kind: 'string', type: data, text: form, file: null, item: null });
        return null;
      }
      if (step === EVENT) {
        e = REFLECT_CONSTRUCT(SAFE_EVENT, [value, { __proto__: null, bubbles: true, cancelable: true, composed: true }], ClipboardEvent);
        WEAK_MAP_SET(DATA, e, { data: data });
        return e;
      }
      if (step === END) {
        s = WEAK_MAP_GET(TRANSFERS, value);
        i = s.mode === WRITE ? find(s, 'text/plain') : -1;
        if (i >= 0) native.clipboardLeave('text/plain', s.entries[i].text);
        end(value);
        return null;
      }
      if (step === ALL) SELECTION.all(g.document);
      if (step === SELECTED) return !!SELECTION.focus(g.document);
      return step === TEXT ? SELECTION.text(g.document) : null;
    });

    // navigator.clipboard: in a secure context only.  Writing needs the person's activation, the focus and the frame's permission, which
    // the native checks; reading is refused, since the browser has no way to ask the person.
    var clipboard = null;
    function Clipboard() { throw illegalConstructor('Clipboard', new.target); }
    OBJECT_SET_PROTOTYPE_OF(Clipboard.prototype, EventTarget.prototype);
    function checked(self) { if (clipboard === null || self !== clipboard) throw new SAFE_TYPE_ERROR('Illegal invocation'); }
    function refusal(name, why) { return new SAFE_DOM_EXCEPTION("Failed to execute '" + name + "' on 'Clipboard': " + why, 'NotAllowedError'); }
    def(Clipboard.prototype, 'readText', function readText() {
      try { checked(this); } catch (e) { return PROMISE_REJECT(e); }
      return PROMISE_REJECT(refusal('readText', 'Read permission denied.'));
    });
    def(Clipboard.prototype, 'writeText', function writeText(data) {
      var why, resolve, reject, promise;
      try { checked(this); need(arguments, 1, 'writeText', 'Clipboard'); data = `${data}`; } catch (e) { return PROMISE_REJECT(e); }
      promise = new SAFE_PROMISE(function (yes, no) { resolve = yes; reject = no; });
      function settle(why) { if (why === null) resolve(); else reject(refusal('writeText', why)); }
      why = native.clipboardWrite(settle, false, 'text/plain', data);
      if (why !== null) settle(why === true ? null : why);
      return promise;
    });
    tag(Clipboard, 'Clipboard');
    def(g, 'Clipboard', Clipboard);
    OBJECT_DEFINE_PROPERTY(g.Navigator.prototype, 'clipboard', {
      __proto__: null,
      get: function clipboard_() {
        navigatorState(this);
        if (!secureContext()) return undefined;
        if (clipboard === null) clipboard = OBJECT_CREATE(Clipboard.prototype);
        return clipboard;
      },
      configurable: true, enumerable: true
    });

    // execCommand and its queries, of the clipboard's commands, selectAll and editing commands (a script cannot paste).
    var COMMANDS = { __proto__: null, copy: COPY, cut: CUT, selectall: SELECT_ALL, delete: DELETE, forwarddelete: FORWARD_DELETE, inserttext: INSERT_TEXT, inserthtml: INSERT_HTML }, running = false;
    function command(name) { return COMMANDS[STRING_TO_LOWER_CASE(`${name}`)]; }
    function method(name, f) { if (!(name in g.Document.prototype)) def(g.Document.prototype, name, f); }
    method('execCommand', { execCommand(name) {
      var c, v, done = false;
      need(arguments, 1, 'execCommand', 'Document');
      c = command(name);
      if (c === undefined || this !== g.document || running) return false;
      v = arguments.length >= 3 && arguments[2] !== undefined ? `${arguments[2]}` : '';
      running = true;
      try { done = native.clipboardCommand(c, v); } finally { running = false; }
      return done;
    } }.execCommand);
    method('queryCommandSupported', { queryCommandSupported(name) { need(arguments, 1, 'queryCommandSupported', 'Document'); return command(name) !== undefined; } }.queryCommandSupported);
    method('queryCommandEnabled', { queryCommandEnabled(name) {
      var c, selected;
      need(arguments, 1, 'queryCommandEnabled', 'Document');
      c = command(name);
      if (c === undefined || this !== g.document) return false;
      if (c === SELECT_ALL) return true;
      selected = native.clipboardSelected(c);
      return selected === true;
    } }.queryCommandEnabled);
  })();
