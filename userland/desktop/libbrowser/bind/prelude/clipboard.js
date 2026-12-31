// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- The clipboard: DataTransfer and its items, ClipboardEvent, ClipboardItem, navigator.clipboard, and execCommand with its queries
  // (copy, cut, selectAll, editing, formatting and history commands); and DragEvent with a drag's data, which is a DataTransfer too.  What was pasted reaches a page through the
  // clipboardData of the paste event the person's own paste fires: the browser calls the hook below for the event, with what was pasted
  // in a read-only DataTransfer, and once the dispatch has returned the DataTransfer is emptied and stays so.  A script also reads the
  // clipboard with navigator.clipboard.read and readText, once the person has let it (the native clipboardRead asks and gives what was
  // read).
  // The system's clipboard has text/plain, text/html, image/png and image/svg+xml; every other type a page gives goes together into one
  // item of WEB_DATA (JSON: "event", what setData gave, by type; "web", the web custom formats of clipboard.write, one character for
  // each byte), so that a page cannot name a type of the system's own.
  if (g.navigator && typeof g.Document === 'function') (function () {
    // What a script may do with a DataTransfer: its own, a copy's, a paste's, one whose event is over, a drag's while it is under way (only its
    // types show).
    var OWN = 0, WRITE = 1, READ = 2, GONE = 3, PROTECTED = 4;
    var COPY = 0, CUT = 1, PASTE = 2, SELECT_ALL = 3, DELETE = 4, FORWARD_DELETE = 5, INSERT_TEXT = 6, INSERT_HTML = 7, HISTORY_UNDO = 8, HISTORY_REDO = 9;
    var BOLD = 10, ITALIC = 11, UNDERLINE = 12, STRIKE = 13, INSERT_PARAGRAPH = 14, INSERT_LINE_BREAK = 15;
    // The element of a new paragraph is kept by the prelude itself: no command of the browser's.
    var SEPARATOR = 16;
    var TOKEN = {}, TRANSFERS = new SAFE_WEAK_MAP(), LISTS = new SAFE_WEAK_MAP(), ITEMS = new SAFE_WEAK_MAP(), DATA = new SAFE_WEAK_MAP();
    var CLIPS = new SAFE_WEAK_MAP(), DRAGS = new SAFE_WEAK_MAP(), FILES = new SAFE_WEAK_MAP();
    var MOUSE_EVENT = g.MouseEvent, SAFE_EVENT_TARGET = EventTarget;
    // The operations of a drag as effectAllowed and dropEffect name them, and their bits: 1 copy, 2 move, 4 link.
    var EFFECT_BITS = { __proto__: null, none: 0, copy: 1, move: 2, link: 4, copyLink: 5, copyMove: 3, linkMove: 6, all: 7, uninitialized: 7 };
    var FREEZE = Object.freeze, SPLICE = UNCURRY(Array.prototype.splice);
    var JSON_PARSE = JSON.parse, JSON_STRINGIFY = JSON.stringify, ITERATOR = Symbol.iterator, IS_VIEW = ArrayBuffer.isView;
    // What decodes the picture of an image/png that clipboard.write is given.
    var BITMAP = g.createImageBitmap, BITMAP_CLOSE = typeof g.ImageBitmap === 'function' ? UNCURRY(g.ImageBitmap.prototype.close) : null;
    var WEB_DATA = 'application/x-keiland-web-data';
    // The most a form may have (as the clipboard's native takes it), and the most types a paste takes from web data.
    var LIMIT = 16 * 1024 * 1024, WEB_TYPES = 1000;
    var TYPED_ARRAY = Object.getPrototypeOf(Uint8Array.prototype);
    var BYTES_LENGTH = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(TYPED_ARRAY, 'length').get), BYTES_SET = UNCURRY(TYPED_ARRAY.set);
    // What a write copies a Blob's bytes into, and what a read cleans HTML with, taken before a page can replace them.
    var UINT8 = Uint8Array;
    function nodeGet(name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Node.prototype, name).get); }
    function elementGet(name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, name).get); }
    var NODE_FIRST = nodeGet('firstChild'), NODE_NEXT = nodeGet('nextSibling');
    var NODE_INSERT = UNCURRY(g.Node.prototype.insertBefore), NODE_REMOVE = UNCURRY(g.Node.prototype.removeChild);
    var LOCAL_NAME = elementGet('localName'), INNER_HTML = elementGet('innerHTML');
    var ATTRIBUTE_NAMES = UNCURRY(g.Element.prototype.getAttributeNames), GET_ATTRIBUTE = UNCURRY(g.Element.prototype.getAttribute);
    var REMOVE_ATTRIBUTE = UNCURRY(g.Element.prototype.removeAttribute);
    var TEXT_DATA = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.CharacterData.prototype, 'data').get);
    var SET_TEXT_DATA = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.CharacterData.prototype, 'data').set);
    var DOCUMENT_BODY = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Document.prototype, 'body').get);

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
    // The entry of a string type, or -1: found by an index of the types, which a change that moves entries throws away.
    function find(s, type) {
      var i, e;
      if (s.index === null) {
        s.index = { __proto__: null };
        for (i = 0; i < s.entries.length; i++) {
          e = s.entries[i];
          if (e.kind === 'string') s.index[e.type] = i;
        }
      }
      i = s.index[type];
      return i === undefined ? -1 : i;
    }
    // Puts an entry after the others, and in the index.
    function append(s, entry) {
      push(s.entries, entry);
      if (s.index !== null && entry.kind === 'string') s.index[entry.type] = s.entries.length - 1;
    }
    // An object's own property value: a property of its prototype, which a page may have put there, is not looked at.
    function own(o, key) {
      var d;
      if (typeof o !== 'object' || o === null) return undefined;
      d = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(o, key);
      return d === undefined ? undefined : d.value;
    }
    function addString(s, type, text) { if (find(s, type) < 0) append(s, { kind: 'string', type: type, text: text, file: null, item: null }); }
    // A form of a paste for its DataTransfer: a text as an entry of its type, the picture as a file, the web data's "event" member as an
    // entry for each of its types.  Web data that does not read as such is passed over.
    function addForm(s, type, form) {
      var event, keys, value, i, added;
      if (type === 'image/png') {
        append(s, { kind: 'file', type: type, text: '', file: native.shared.makeFile(form, 'image.png', type), item: null });
        return;
      }
      if (type !== WEB_DATA) { addString(s, type, form); return; }
      try { event = own(JSON_PARSE(form), 'event'); } catch (e) { return; }
      if (typeof event !== 'object' || event === null) return;
      keys = REFLECT_OWN_KEYS(event);
      for (i = 0, added = s.entries.length; i < keys.length && s.entries.length - added < WEB_TYPES; i++) {
        value = own(event, keys[i]);
        if (typeof keys[i] === 'string' && typeof value === 'string') addString(s, STRING_TO_LOWER_CASE(keys[i]), value);
      }
    }
    // What a listener of a copy or cut left: the text and the HTML as they are, every other type's text in one item of web data.  A copy
    // whose text is too long leaves nothing, so that the clipboard keeps what it has.
    function leave(s) {
      var i = find(s, 'text/plain'), e, event = null;
      if (i >= 0 && !native.clipboardLeave('text/plain', s.entries[i].text)) return;
      for (i = 0; i < s.entries.length; i++) {
        e = s.entries[i];
        if (e.kind !== 'string' || e.type === 'text/plain') continue;
        if (e.type === 'text/html') native.clipboardLeave(e.type, e.text);
        else { if (event === null) event = { __proto__: null }; event[e.type] = e.text; }
      }
      if (event !== null) native.clipboardLeave(WEB_DATA, JSON_STRINGIFY({ __proto__: null, event: event }));
    }
    function writable(s) { return s.mode === OWN || s.mode === WRITE; }
    // The entries changed: the types and files are made again, and the list's numbered items are the entries of now.  from is
    // where entries were only added after the others (undefined: any change).
    function changed(s, from) {
      var i, list = s.list;
      s.types = null;
      s.files = null;
      if (from === undefined) { s.index = null; from = 0; }
      if (!list) return;
      for (i = from < s.shown ? from : s.shown; i < s.entries.length; i++)
        REFLECT_DEFINE_PROPERTY(list, i, { __proto__: null, value: itemOf(s, s.entries[i]), writable: false, enumerable: true, configurable: true });
      for (; i < s.shown; i++) REFLECT_DELETE_PROPERTY(list, i);   // a list the page froze keeps its old items, which answer nothing
      s.shown = s.entries.length;
    }
    function put(s, type, text) {
      var i = find(s, type);
      if (i >= 0) SPLICE(s.entries, i, 1);
      append(s, { kind: 'string', type: type, text: text, file: null, item: null });
      changed(s, i < 0 ? s.entries.length - 1 : undefined);
    }
    // The state of a DataTransfer's data, which a drag also keeps alone, apart from any object a page has.
    function state(mode) {
      return { mode: mode, entries: [], index: null, types: null, list: null, shown: 0, files: null, drop: 'none', allowed: mode === OWN ? 'none' : 'uninitialized' };
    }
    function create(mode) {
      var dt = OBJECT_CREATE(DataTransfer.prototype);
      WEAK_MAP_SET(TRANSFERS, dt, state(mode));
      return dt;
    }
    // The end of the event: the data goes, for whoever kept the object, its list or an item.
    function end(dt) { var s = WEAK_MAP_GET(TRANSFERS, dt); s.mode = GONE; s.entries = []; changed(s); }

    // ---- FileList: the files a file input or a DataTransfer holds.  A list never changes once it is made; FILES has its files.
    function FileList() { throw illegalConstructor('FileList', new.target); }
    accessor(FileList, 'length', function () { return of(FILES, this).length; }, undefined);
    def(FileList.prototype, 'item', function item(index) {
      var files = of(FILES, this), file;
      need(arguments, 1, 'item', 'FileList');
      file = own(files, index >>> 0);
      return file === undefined ? null : file;
    });
    tag(FileList, 'FileList');
    OBJECT_DEFINE_PROPERTY(FileList.prototype, ITERATOR, { __proto__: null, value: Array.prototype.values, writable: true, configurable: true, enumerable: false });
    def(g, 'FileList', FileList);
    // The list of an array of Files, which the caller gives up.
    function fileList(files) {
      var list = OBJECT_CREATE(FileList.prototype), i;
      for (i = 0; i < files.length; i++)
        REFLECT_DEFINE_PROPERTY(list, i, { __proto__: null, value: files[i], writable: false, enumerable: true, configurable: false });
      WEAK_MAP_SET(FILES, list, files);
      BRAND_PLATFORM(list, 'FileList');
      return FREEZE(list);
    }
    // What the structured clone reads a list with, and makes one of its copies of the files with (null when one is no file).
    native.shared.clone.readFileList = function (x) { return WEAK_MAP_GET(FILES, x) || null; };
    native.shared.clone.makeFileList = function (files) {
      var i;
      for (i = 0; i < files.length; i++) if (native.shared.clone.readBlob(files[i]) === null) return null;
      return fileList(files);
    };
    // What a file input holds.  The type is read with the getter taken here, which refuses an object that is no input.  The input
    // itself keeps the list; the first one's name goes with it, for the value and what draws the control.
    var INPUT_TYPE = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.HTMLInputElement.prototype, 'type').get);
    var NO_LIST = "Failed to set the 'files' property on 'HTMLInputElement': Failed to convert value to 'FileList'.";
    accessor(g.HTMLInputElement, 'files', function () {
      var list;
      if (INPUT_TYPE(this) !== 'file') return null;
      list = native.inputFiles(this);
      if (list === null) {
        list = fileList([]);
        native.setInputFiles(this, list, 0, '');
      }
      return list;
    }, function (value) {
      var type = INPUT_TYPE(this), files, first;
      if (value === null || value === undefined) return;
      files = WEAK_MAP_GET(FILES, value);
      if (files === undefined) throw new SAFE_TYPE_ERROR(NO_LIST);
      if (type !== 'file') return;
      // A File the page made of the prototype alone has no contents, and no name.
      first = files.length === 0 ? null : native.shared.clone.readBlob(files[0]);
      native.setInputFiles(this, value, files.length, first === null ? '' : first.name);
    });
    // The Files a file input holds, as an array (empty for none): what a form sends of it.
    native.shared.inputFiles = function (element) {
      var list = native.inputFiles(element), files = [], file;
      if (list !== null) while ((file = own(list, files.length)) !== undefined) push(files, file);
      return files;
    };

    var DataTransfer = class DataTransfer { constructor() { WEAK_MAP_SET(TRANSFERS, this, state(OWN)); } };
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
        // A drag under way shows no file.
        for (i = 0; s.mode !== PROTECTED && i < s.entries.length; i++) {
          if (s.entries[i].kind === 'file' && s.entries[i].file !== null) push(a, s.entries[i].file);
        }
        s.files = fileList(a);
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
      format = kind(format);
      if (s.mode === PROTECTED) return '';
      i = find(s, format);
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
    // A drag under way tells an item's kind, but of a file neither its type nor its contents, and of a string not its text.
    function hidden(self) { return of(ITEMS, self).of.mode === PROTECTED; }
    accessor(DataTransferItem, 'type', function () { var e = live(this); return !e || (e.kind === 'file' && hidden(this)) ? '' : e.type; }, undefined);
    def(DataTransferItem.prototype, 'getAsFile', function getAsFile() { var e = live(this); return e && e.kind === 'file' && !hidden(this) ? e.file : null; });
    def(DataTransferItem.prototype, 'getAsString', function getAsString(callback) {
      var e = live(this), text;
      need(arguments, 1, 'getAsString', 'DataTransferItem');
      if (typeof callback !== 'function' || !e || e.kind !== 'string' || hidden(this)) return;
      text = e.text;
      SET_TIMEOUT(function () { callback(text); }, 0);
    });
    def(DataTransferItem.prototype, 'webkitGetAsEntry', function webkitGetAsEntry() { of(ITEMS, this); return null; });
    tag(DataTransferItem, 'DataTransferItem');
    def(g, 'DataTransferItem', DataTransferItem);

    function DataTransferItemList() { throw illegalConstructor('DataTransferItemList', new.target); }
    accessor(DataTransferItemList, 'length', function () { return of(LISTS, this).entries.length; }, undefined);
    def(DataTransferItemList.prototype, 'add', function add(data, type = undefined) {
      var s = of(LISTS, this);
      if (arguments.length === 1) {
        if (!isFile(data)) throw new SAFE_TYPE_ERROR("Failed to execute 'add' on 'DataTransferItemList': parameter 1 is not of type 'File'.");
        if (!writable(s)) return null;
        append(s, { kind: 'file', type: STRING_TO_LOWER_CASE(`${data.type}`), text: '', file: data, item: null });
        changed(s, s.entries.length - 1);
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
    OBJECT_DEFINE_PROPERTY(DataTransferItemList.prototype, ITERATOR, { __proto__: null, value: Array.prototype.values, writable: true, configurable: true, enumerable: false });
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

    var DragEvent = class DragEvent extends MOUSE_EVENT {
      constructor(type, init = undefined) {
        var d;
        if (arguments.length < 1) throw new SAFE_TYPE_ERROR("Failed to construct 'DragEvent': 1 argument required, but only 0 present.");
        super(type, init);
        d = init === undefined || init === null ? null : init.dataTransfer;
        if (d === undefined || d === null) d = null;
        else if (WEAK_MAP_GET(TRANSFERS, d) === undefined) throw new SAFE_TYPE_ERROR("Failed to construct 'DragEvent': Failed to read the 'dataTransfer' property from 'DragEventInit': Failed to convert value to 'DataTransfer'.");
        WEAK_MAP_SET(DRAGS, this, { data: d });
      }
    };
    accessor(DragEvent, 'dataTransfer', function () { return of(DRAGS, this).data; }, undefined);
    tag(DragEvent, 'DragEvent');
    def(g, 'DragEvent', DragEvent);
    EVENT_INTERFACES.DragEvent = DragEvent;

    function effectName(n) {
      if (n === 1) return 'copy';
      if (n === 2) return 'move';
      return n === 4 ? 'link' : 'none';
    }
    // A copy of the entries, for another state: an entry keeps the item made for it, which belongs to one state.
    function copyEntries(entries) {
      var i, e, a = [];
      for (i = 0; i < entries.length; i++) {
        e = entries[i];
        push(a, { kind: e.kind, type: e.type, text: e.text, file: e.file, item: null });
      }
      return a;
    }

    // What the browser asks for its own command, a step at a time (the browser fires the events itself, so that the jobs of each listener
    // run before the next one): where the event goes when no control has the focus, null for a cut or copy of nothing; the event's
    // DataTransfer, a paste's when null is given and a copy's otherwise, which the browser keeps; a form of a paste for it, its type and
    // what it holds (a string, or a Uint8Array for a picture); the event with it, made without looking at what a page put in the way of
    // the interfaces; the end of the event, which hands what a listener of a copy left there to clipboardLeave and empties the
    // DataTransfer; and the selection, left through clipboardLeave as its text and its HTML.
    // A drag keeps a state of its own, the store, which no page is given and which the window of another frame also reads: a new one
    // (a form is given to it as to a DataTransfer); one event of the drag, with a DataTransfer of its own that has the store's data,
    // given what its listeners may do with it, the dropEffect it starts with and whether it goes to what the pointer is over (as one
    // number); the end of that event, which keeps in the store what a listener of the start wrote, empties the DataTransfer and tells
    // the dropEffect left and the operations allowed; and the store's forms, left through clipboardLeave.
    var TARGET = 0, TRANSFER = 1, EVENT = 2, END = 3, TEXT = 4, ALL = 5, SELECTED = 6, ADD = 7;
    var DRAG_NEW = 8, DRAG_EVENT = 9, DRAG_END = 10, DRAG_FORMS = 11;
    var FILE_ADD = 12, FILE_ABOUT = 13, FILES_SET = 14, FILE_PATH = 15, DRAG_FILES = 16;
    // A selection in text right in a shadow root has no element of its own there: the event goes to the root's host.
    var SHADOW_HOST = typeof g.ShadowRoot === 'function' ? UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.ShadowRoot.prototype, 'host').get) : null;
    native.setClipboardHook(function (step, value, data, form) {
      var n, s, e, d;
      if (step === TARGET) {
        n = SELECTION.focus(g.document);
        if (n && NODE_KIND(n) !== 1) n = NODE_PARENT(n);
        if (n && SHADOW_HOST && NODE_KIND(n) === 11) n = SHADOW_HOST(n);
        return n && NODE_KIND(n) === 1 ? n : g.document.activeElement || g.document.body || g.document.documentElement;
      }
      if (step === TRANSFER) return create(value === undefined ? WRITE : READ);
      if (step === ADD) { addForm(WEAK_MAP_GET(TRANSFERS, value) || value, data, form); return null; }
      if (step === DRAG_NEW) return state(WRITE);
      if (step === DRAG_EVENT) {
        d = create(form & 15);
        s = WEAK_MAP_GET(TRANSFERS, d);
        s.entries = copyEntries(data.entries);
        s.drop = effectName((form >> 4) & 7);
        s.allowed = (form & 256) && data.allowed === 'uninitialized' ? 'all' : data.allowed;
        e = REFLECT_CONSTRUCT(MOUSE_EVENT, [value, { __proto__: null, bubbles: true, cancelable: value !== 'dragleave' && value !== 'dragend', composed: true }], DragEvent);
        WEAK_MAP_SET(DRAGS, e, { data: d });
        return e;
      }
      if (step === DRAG_END) {
        d = WEAK_MAP_GET(DRAGS, value).data;
        s = WEAK_MAP_GET(TRANSFERS, d);
        n = EFFECT_BITS[s.drop];
        if (s.mode === WRITE) {
          data.entries = copyEntries(s.entries);
          data.index = null;
          data.allowed = s.allowed;
        }
        end(d);
        return n | (EFFECT_BITS[data.allowed] << 4);
      }
      if (step === DRAG_FORMS) { leave(value); return null; }
      if (step === FILE_ADD) {
        n = value === undefined ? [] : value;
        push(n, { __proto__: null, name: data, bytes: form, type: '', modified: 0, path: '' });
        return n;
      }
      if (step === FILE_ABOUT) {
        n = value[value.length - 1];
        n.type = data;
        n.modified = form;
        return null;
      }
      if (step === FILE_PATH) { value[value.length - 1].path = data; return null; }
      if (step === FILES_SET) return chooseFiles(value, data === undefined ? [] : data);
      if (step === DRAG_FILES) { addDragFile(value, data); return null; }
      if (step === EVENT) {
        e = REFLECT_CONSTRUCT(SAFE_EVENT, [value, { __proto__: null, bubbles: true, cancelable: true, composed: true }], ClipboardEvent);
        WEAK_MAP_SET(DATA, e, { data: data });
        return e;
      }
      if (step === END) {
        s = WEAK_MAP_GET(TRANSFERS, value);
        if (s.mode === WRITE) leave(s);
        end(value);
        return null;
      }
      if (step === ALL) SELECTION.all(g.document);
      if (step === SELECTED) return !!SELECTION.focus(g.document);
      if (step === TEXT) leaveSelection(g.document);
      return null;
    });
    // Puts the Files of chosen files (their names, bytes, types, times and paths) into a file input, and tells whether they differ
    // from the ones it had: as many, with the same names, paths, sizes and times, are the same, and then the input keeps its list.
    function chooseFiles(input, chosen) {
      var held = native.shared.inputFiles(input), same = held.length === chosen.length, files = [], i, one;
      for (i = 0; same && i < chosen.length; i++) {
        one = native.shared.clone.readBlob(held[i]);
        same = one !== null && one.name === chosen[i].name && one.path === chosen[i].path &&
          BYTES_LENGTH(one.bytes) === BYTES_LENGTH(chosen[i].bytes) && one.modified === chosen[i].modified;
      }
      if (same) return false;
      for (i = 0; i < chosen.length; i++)
        push(files, native.shared.clone.makeFile(chosen[i].bytes, chosen[i].name, chosen[i].type, chosen[i].modified, chosen[i].path));
      native.setInputFiles(input, fileList(files), files.length, files.length === 0 ? '' : chosen[0].name);
      return true;
    }
    // Gives a drag's data the File of a dropped file (its name, bytes, type and time), or, for null, an entry that only shows
    // that files come with the drag: it is no File, and files and getAsFile give none for it.
    function addDragFile(s, chosen) {
      var one, file;
      if (chosen === null) { append(s, { kind: 'file', type: '', text: '', file: null, item: null }); return; }
      one = chosen[0];
      file = native.shared.clone.makeFile(one.bytes, one.name, one.type, one.modified, one.path);
      append(s, { kind: 'file', type: STRING_TO_LOWER_CASE(one.type), text: '', file: file, item: null });
    }
    // What a copy of the selection puts on the clipboard: its text and its HTML.  A selection that shows no text is copied only for a
    // picture in it, and one whose text the clipboard does not take gives no HTML either.
    function leaveSelection(doc) {
      var text = SELECTION.text(doc), html;
      if (text !== '' && !native.clipboardLeave('text/plain', text)) return;
      html = SELECTION.html(doc);
      if (html !== '' && (text !== '' || STRING_INDEX_OF(html, '<img') >= 0)) native.clipboardLeave('text/html', html);
    }

    // ---- ClipboardItem: what clipboard.write takes.  Its types are kept as they were given, in their order; which of them can be
    // written is write's to say.  A value is a promise of a Blob or of a string.
    function supported(type) {
      if (type === 'text/plain' || type === 'text/html' || type === 'image/png' || type === 'image/svg+xml') return true;
      return REGEXP_TEST(/^web [!#$%&'*+\-.^_`|~0-9A-Za-z]+\/[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/, type);
    }
    function ignore() { }
    // The bytes and the type of a Blob, of this window or of a frame's, read from its own hidden data properties (null for another
    // value): a page that puts getters there makes it no Blob here, and no getter runs.
    function blobData(v) {
      var bytes, type;
      if (typeof v !== 'object' || v === null) return null;
      bytes = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(v, '_bytes');
      type = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(v, '_type');
      if (bytes === undefined || own(bytes, 'enumerable') !== false || !IS_VIEW(own(bytes, 'value')) || type === undefined || typeof own(type, 'value') !== 'string') return null;
      return { __proto__: null, bytes: own(bytes, 'value'), type: own(type, 'value') };
    }
    // Whether bytes start as a PNG does.
    function startsAsPng(bytes) {
      return BYTES_LENGTH(bytes) >= 8 && bytes[0] === 0x89 && bytes[1] === 0x50 && bytes[2] === 0x4e && bytes[3] === 0x47 &&
        bytes[4] === 0x0d && bytes[5] === 0x0a && bytes[6] === 0x1a && bytes[7] === 0x0a;
    }
    function ClipboardItem(items, options = undefined) {
      var prefix = "Failed to construct 'ClipboardItem': ", keys, d, i, value, types = [], values = [];
      if (new.target === undefined)
        throw new SAFE_TYPE_ERROR(prefix + "Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
      if (arguments.length < 1) throw new SAFE_TYPE_ERROR(prefix + '1 argument required, but only 0 present.');
      if (items === null || (typeof items !== 'object' && typeof items !== 'function'))
        throw new SAFE_TYPE_ERROR(prefix + 'Only objects can be converted to record<K,V> types');
      keys = REFLECT_OWN_KEYS(items);
      for (i = 0; i < keys.length; i++) {
        d = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(items, keys[i]);
        if (d === undefined || !d.enumerable) continue;
        push(types, `${keys[i]}`);
        value = PROMISE_RESOLVE(items[keys[i]]);
        PROMISE_THEN(value, undefined, ignore);   // a value nobody asks for is no unhandled rejection
        push(values, value);
      }
      if (types.length === 0) throw new SAFE_TYPE_ERROR(prefix + 'Empty dictionary argument');
      WEAK_MAP_SET(CLIPS, this, { types: FREEZE(types), values: values });
    }
    accessor(ClipboardItem, 'types', function () { return of(CLIPS, this).types; }, undefined);
    def(ClipboardItem.prototype, 'getType', function getType(type) {
      var s, t, i;
      try { s = of(CLIPS, this); need(arguments, 1, 'getType', 'ClipboardItem'); t = `${type}`; } catch (e) { return PROMISE_REJECT(e); }
      for (i = 0; i < s.types.length; i++) {
        if (s.types[i] === t) return PROMISE_THEN(s.values[i], function (v) { return blobData(v) !== null ? v : native.shared.makeBlob(`${v}`, t); });
      }
      return PROMISE_REJECT(new SAFE_DOM_EXCEPTION("Failed to execute 'getType' on 'ClipboardItem': The type was not found", 'NotFoundError'));
    });
    def(ClipboardItem, 'supports', function supports(type) {
      need(arguments, 1, 'supports', 'ClipboardItem');
      return supported(`${type}`);
    });
    tag(ClipboardItem, 'ClipboardItem');
    def(g, 'ClipboardItem', ClipboardItem);

    // ---- The HTML a read gives a page, cleaned of what could run: the elements that load or run go (noscript too, whose content a
    // page's own parse would read otherwise), a form leaves what it holds in its place, and the attributes that run script go.  The text
    // is parsed into a document that runs nothing.
    var DROPPED = { __proto__: null, script: 1, noscript: 1, object: 1, embed: 1, base: 1, link: 1, meta: 1, title: 1, template: 1 };
    var URL_ATTRIBUTES = { __proto__: null, href: 1, 'xlink:href': 1, action: 1, formaction: 1, src: 1 };
    // The SVG elements that set another element's attribute over time: one that sets a link's URL goes.
    var SETTERS = { __proto__: null, animate: 1, animatemotion: 1, animatetransform: 1, set: 1 };
    // The elements whose content a parse reads as text: inside math or svg, one whose text holds "<" goes, for another parse may read
    // it as elements.  A comment inside math or svg goes too, for such an element may end inside it.
    var TEXT_ELEMENTS = { __proto__: null, style: 1, xmp: 1, noembed: 1, noframes: 1, iframe: 1 };
    // The elements whose parse drops a newline at their start.
    var NEWLINE_DROPPERS = { __proto__: null, pre: 1, listing: 1, textarea: 1 };
    // The elements whose content is math or svg.
    var FOREIGN = { __proto__: null, math: 1, svg: 1 };
    // How many more times what was cleaned is parsed and cleaned again, at most, for it to stay as it is.
    var CLEAN_PASSES = 8;
    // An attribute's value without its spaces and controls (the URL parser passes over them), in lower case.
    function packed(value) {
      var text = '', i;
      for (i = 0; i < value.length && text.length < 11; i++) if (value[i] > ' ') text += value[i];
      return STRING_TO_LOWER_CASE(text);
    }
    function scriptUrl(value) { return packed(value) === 'javascript:'; }
    // Whether an element of SETTERS sets a link's URL.
    function setsLink(element) {
      var names = ATTRIBUTE_NAMES(element), target, i;
      for (i = 0; i < names.length; i++) {
        if (STRING_TO_LOWER_CASE(names[i]) !== 'attributename') continue;
        target = packed(GET_ATTRIBUTE(element, names[i]));
        if (target === 'href' || target === 'xlink:href') return true;
      }
      return false;
    }
    // Whether a text of an element's own, not of an element inside it, holds "<".
    function holdsLess(element) {
      var node;
      for (node = NODE_FIRST(element); node !== null; node = NODE_NEXT(node))
        if (NODE_KIND(node) === 3 && STRING_INDEX_OF(TEXT_DATA(node), '<') >= 0) return true;
      return false;
    }
    // Whether an element goes with what it holds; foreign tells whether it is inside math or svg.
    function goes(element, name, foreign) {
      if (DROPPED[name] === 1) return true;
      if (SETTERS[name] === 1) return setsLink(element);
      return foreign && TEXT_ELEMENTS[name] === 1 && holdsLess(element);
    }
    function cleanAttributes(element, name) {
      var names = ATTRIBUTE_NAMES(element), attribute, i;
      for (i = 0; i < names.length; i++) {
        attribute = STRING_TO_LOWER_CASE(names[i]);
        if (STRING_SLICE(attribute, 0, 2) === 'on' || (name === 'iframe' && attribute === 'srcdoc') || (URL_ATTRIBUTES[attribute] === 1 && scriptUrl(GET_ATTRIBUTE(element, names[i]))))
          REMOVE_ATTRIBUTE(element, names[i]);
      }
    }
    // Writes one more newline at the start of an element of NEWLINE_DROPPERS whose text starts with one, which the next parse drops.
    function keepNewline(element) {
      var first = NODE_FIRST(element);
      if (first !== null && NODE_KIND(first) === 3 && STRING_SLICE(TEXT_DATA(first), 0, 1) === '\n') SET_TEXT_DATA(first, '\n' + TEXT_DATA(first));
    }
    // What the body of the text's document holds, cleaned and written again.
    function cleanOnce(text) {
      var made = native.parseDocument(text, 'text/html', false), body, node, next, child, name, comment;
      // How many math and svg elements the walk is inside, counted as it enters and leaves them.
      var foreign = 0;
      // The node after node in the body, past node's own children.
      function following(node) {
        var next;
        while (node !== body) {
          next = NODE_NEXT(node);
          if (next !== null) return next;
          node = NODE_PARENT(node);
          if (node !== body && FOREIGN[STRING_TO_LOWER_CASE(LOCAL_NAME(node))] === 1) foreign--;
        }
        return null;
      }
      body = made === null ? null : DOCUMENT_BODY(made);
      if (body === null) return '';
      for (node = NODE_FIRST(body); node !== null; node = next) {
        if (NODE_KIND(node) !== 1) {
          comment = foreign > 0 && NODE_KIND(node) === 8;
          next = following(node);
          if (comment) NODE_REMOVE(NODE_PARENT(node), node);
          continue;
        }
        name = STRING_TO_LOWER_CASE(LOCAL_NAME(node));
        if (goes(node, name, foreign > 0)) {
          next = following(node);
          NODE_REMOVE(NODE_PARENT(node), node);
        } else if (name === 'form') {
          next = NODE_FIRST(node);
          if (next === null) next = following(node);
          while ((child = NODE_FIRST(node)) !== null) NODE_INSERT(NODE_PARENT(node), child, node);
          NODE_REMOVE(NODE_PARENT(node), node);
        } else {
          cleanAttributes(node, name);
          if (NEWLINE_DROPPERS[name] === 1) keepNewline(node);
          next = NODE_FIRST(node);
          if (next === null) next = following(node);
          else if (FOREIGN[name] === 1) foreign++;
        }
      }
      return INNER_HTML(body);
    }
    // The cleaned HTML of a text: a parse may move what was written elsewhere, so it is parsed and cleaned again, as the body of a
    // page's own parse, until that writes the same text ("" when it does not come to that).
    function cleanHtml(text) {
      var out = cleanOnce(text), again, pass;
      for (pass = 0; pass < CLEAN_PASSES; pass++) {
        again = cleanOnce('<body>' + out);
        if (again === out) return out;
        out = again;
      }
      return '';
    }

    // What a paste into an editing host cleans the HTML of the clipboard with, and the elements it takes out again while it
    // readies what was cleaned (editing-paste.js).
    EDITING.clean = cleanHtml;
    EDITING.dropped = DROPPED;

    // ---- What clipboard.read and readText give.
    var READ_ORDER = ['text/plain', 'text/html', 'image/png'];
    // Asks for the clipboard's forms (all of them, or the plain text) and gives what take makes of them, by type.
    function ask(name, all, take) {
      return new SAFE_PROMISE(function (resolve, reject) {
        var why;
        function settle(failure) {
          var forms = { __proto__: null }, i;
          if (failure !== null) { reject(refusal(name, failure)); return; }
          for (i = 1; i + 1 < arguments.length; i += 2) forms[arguments[i]] = arguments[i + 1];
          try { resolve(take(forms)); } catch (e) { reject(e); }
        }
        why = native.clipboardRead(settle, all);
        if (why !== null) reject(refusal(name, why));
      });
    }
    // The web custom formats of web data (its "web" member, one character for each byte), each handed to add.  Web data that does not
    // read as such, and a member that is no web custom format or no string, are passed over.
    function addWeb(form, add) {
      var web, keys, value, i;
      if (form === undefined) return;
      try { web = own(JSON_PARSE(form), 'web'); } catch (e) { return; }
      if (typeof web !== 'object' || web === null) return;
      keys = REFLECT_OWN_KEYS(web);
      for (i = 0; i < keys.length; i++) {
        value = own(web, keys[i]);
        if (typeof keys[i] !== 'string' || typeof value !== 'string' || STRING_SLICE(keys[i], 0, 4) !== 'web ' || !supported(keys[i])) continue;
        add(keys[i], native.clipboardBytes(value));
      }
    }
    // The ClipboardItem of what a read found: the web custom formats, then the plain text, the HTML (cleaned, unless asked for
    // unsanitized) and the picture, each a Blob of its type.  An empty clipboard makes an item with no type, which the constructor
    // would refuse.
    function itemFrom(forms, unsanitized) {
      var item = OBJECT_CREATE(ClipboardItem.prototype), types = [], values = [], type, value, i;
      function add(type, part) { push(types, type); push(values, PROMISE_RESOLVE(native.shared.makeBlob(part, type))); }
      addWeb(forms[WEB_DATA], add);
      for (i = 0; i < READ_ORDER.length; i++) {
        type = READ_ORDER[i];
        value = forms[type];
        if (value === undefined) continue;
        if (type === 'text/html' && !unsanitized) value = cleanHtml(value);
        add(type, value);
      }
      WEAK_MAP_SET(CLIPS, item, { types: FREEZE(types), values: values });
      return item;
    }
    // read's options, converted as Web IDL converts ClipboardReadOptions: whether the HTML is wanted unsanitized, the one format that
    // may be.
    function unsanitizedHtml(options) {
      var prefix = "Failed to execute 'read' on 'Clipboard': ", list, type, html = false;
      if (options === undefined || options === null) return false;
      if (typeof options !== 'object' && typeof options !== 'function') throw new SAFE_TYPE_ERROR(prefix + "The provided value is not of type 'ClipboardReadOptions'.");
      list = options.unsanitized;
      if (list === undefined) return false;
      if (list === null || (typeof list !== 'object' && typeof list !== 'function') || typeof list[ITERATOR] !== 'function')
        throw new SAFE_TYPE_ERROR(prefix + 'The object must have a callable @@iterator property.');
      for (type of list) {
        type = `${type}`;
        if (type !== 'text/html') throw refusal('read', 'The unsanitized type ' + type + ' is not supported.');
        html = true;
      }
      return html;
    }

    // navigator.clipboard: in a secure context only.  Writing needs the person's activation, the focus and the frame's permission, which
    // the native checks; reading needs the focus, the frame's permission and the person's, which the browser asks for.
    var clipboard = null;
    function Clipboard() { throw illegalConstructor('Clipboard', new.target); }
    OBJECT_SET_PROTOTYPE_OF(Clipboard.prototype, EventTarget.prototype);
    OBJECT_SET_PROTOTYPE_OF(Clipboard, EventTarget);
    function checked(self) { if (clipboard === null || self !== clipboard) throw new SAFE_TYPE_ERROR('Illegal invocation'); }
    function refusal(name, why) { return new SAFE_DOM_EXCEPTION("Failed to execute '" + name + "' on 'Clipboard': " + why, 'NotAllowedError'); }
    def(Clipboard.prototype, 'read', function read(options = undefined) {
      var unsanitized;
      try { checked(this); unsanitized = unsanitizedHtml(options); } catch (e) { return PROMISE_REJECT(e); }
      return ask('read', true, function (forms) { return [itemFrom(forms, unsanitized)]; });
    });
    def(Clipboard.prototype, 'readText', function readText() {
      try { checked(this); } catch (e) { return PROMISE_REJECT(e); }
      return ask('readText', false, function (forms) { var text = forms['text/plain']; return text === undefined ? '' : text; });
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
    // The items of clipboard.write, converted as Web IDL converts a sequence of ClipboardItem: the state of each.
    function itemsOf(value) {
      var prefix = "Failed to execute 'write' on 'Clipboard': ", items = [], item, state;
      if (value === null || (typeof value !== 'object' && typeof value !== 'function'))
        throw new SAFE_TYPE_ERROR(prefix + 'The provided value cannot be converted to a sequence.');
      if (typeof value[ITERATOR] !== 'function') throw new SAFE_TYPE_ERROR(prefix + 'The object must have a callable @@iterator property.');
      for (item of value) {
        state = WEAK_MAP_GET(CLIPS, item);
        if (state === undefined) throw new SAFE_TYPE_ERROR(prefix + "Failed to convert value to 'ClipboardItem'.");
        push(items, state);
      }
      return items;
    }
    // A MIME type without its parameters and without "web ", in lower case: what an item's type and its Blob's type are compared by.
    function essence(type) {
      var i = STRING_INDEX_OF(type, ';');
      if (i >= 0) type = STRING_SLICE(type, 0, i);
      while (type.length > 0 && type[type.length - 1] === ' ') type = STRING_SLICE(type, 0, type.length - 1);
      type = STRING_TO_LOWER_CASE(type);
      return STRING_SLICE(type, 0, 4) === 'web ' ? STRING_SLICE(type, 4) : type;
    }
    // Writes the values of an item's types in one call: blobs[i] has the bytes and the type taken from a value that is a Blob (null
    // for another).  A text goes decoded (a byte order mark goes, broken bytes become U+FFFD), a picture as its bytes, and a web
    // custom format as one character for each byte.  The permission was looked at when write was called.
    function writeValues(types, values, blobs, resolve, reject) {
      var args = [null, true], web = null, why, i, type, blob, bytes, text;
      function settle(why) { if (why === null) resolve(); else reject(refusal('write', why)); }
      try {
        for (i = 0; i < types.length; i++) {
          type = types[i];
          blob = blobs[i];
          if (STRING_SLICE(type, 0, 4) === 'web ') {
            bytes = blob !== null ? blob.bytes : blobData(native.shared.makeBlob(`${values[i]}`, type)).bytes;
            text = native.clipboardLatin1(bytes);
            if (text === null) { settle('Write permission denied.'); return; }
            if (web === null) web = { __proto__: null };
            web[type] = text;
            continue;
          }
          push(args, type);
          if (blob === null) push(args, `${values[i]}`);
          else push(args, type === 'image/png' ? blob.bytes : native.shared.decodeUtf8(blob.bytes));
        }
        if (web !== null) { push(args, WEB_DATA); push(args, JSON_STRINGIFY({ __proto__: null, web: web })); }
        args[0] = settle;
        why = REFLECT_APPLY(native.clipboardWrite, native, args);
      } catch (e) { reject(e); return; }
      if (why !== null) settle(why === true ? null : why);
    }
    // The values of the one item, all of them there: each Blob has to be of its type, its bytes are taken once (what the page does
    // to it later is not written), and a picture has to be a PNG that decodes.
    function writeChecked(types, values, resolve, reject) {
      var png = -1, i, data, copy, length, blobs = [], picture;
      function fail(name, message) { reject(new SAFE_DOM_EXCEPTION("Failed to execute 'write' on 'Clipboard': " + message, name)); }
      function unreadable() { fail('DataError', 'Failed to read or decode ClipboardItemData for type image/png.'); }
      for (i = 0; i < types.length; i++) {
        if (types[i] === 'image/png') png = i;
        data = blobData(values[i]);
        if (data === null) { push(blobs, null); continue; }
        if (essence(data.type) !== essence(types[i])) {
          fail('NotAllowedError', 'Type ' + types[i] + " does not match the blob's type " + data.type);
          return;
        }
        length = BYTES_LENGTH(data.bytes);
        if (length > LIMIT) { reject(refusal('write', 'Write permission denied.')); return; }
        copy = new UINT8(length);
        BYTES_SET(copy, data.bytes);
        push(blobs, { __proto__: null, bytes: copy, type: data.type });
      }
      if (png < 0) { writeValues(types, values, blobs, resolve, reject); return; }
      picture = blobs[png];
      if (picture === null || BITMAP === undefined || !startsAsPng(picture.bytes)) { unreadable(); return; }
      PROMISE_THEN(REFLECT_APPLY(BITMAP, g, [native.shared.makeBlob(picture.bytes, picture.type)]), function (bitmap) {
        if (BITMAP_CLOSE !== null) BITMAP_CLOSE(bitmap);
        writeValues(types, values, blobs, resolve, reject);
      }, unreadable);
    }
    // The values are waited for; the first that is refused refuses the write with its reason.
    function writeItem(item, resolve, reject) {
      var values = [], left = item.types.length, i;
      function take(at) {
        PROMISE_THEN(item.values[at], function (v) {
          REFLECT_DEFINE_PROPERTY(values, at, { __proto__: null, value: v, writable: true, enumerable: true, configurable: true });
          if (--left === 0) { try { writeChecked(item.types, values, resolve, reject); } catch (e) { reject(e); } }
        }, reject);
      }
      for (i = 0; i < item.types.length; i++) take(i);
    }
    def(Clipboard.prototype, 'write', function write(data) {
      var items, item, why, i;
      try { checked(this); need(arguments, 1, 'write', 'Clipboard'); items = itemsOf(data); } catch (e) { return PROMISE_REJECT(e); }
      if (items.length === 0) return PROMISE_RESOLVE(undefined);
      if (items.length > 1) return PROMISE_REJECT(refusal('write', 'Support for multiple ClipboardItems is not implemented.'));
      why = native.clipboardRefusal();
      if (why !== null) return PROMISE_REJECT(refusal('write', why));
      item = items[0];
      for (i = 0; i < item.types.length; i++) {
        if (!supported(item.types[i])) return PROMISE_REJECT(refusal('write', 'Type ' + item.types[i] + ' not supported on write.'));
      }
      return new SAFE_PROMISE(function (resolve, reject) { writeItem(item, resolve, reject); });
    });
    tag(Clipboard, 'Clipboard');
    def(g, 'Clipboard', Clipboard);
    OBJECT_DEFINE_PROPERTY(g.Navigator.prototype, 'clipboard', {
      __proto__: null,
      get: function clipboard_() {
        navigatorState(this);
        if (!secureContext()) return undefined;
        // Made by EventTarget's constructor, so that it takes listeners.
        if (clipboard === null) clipboard = REFLECT_CONSTRUCT(SAFE_EVENT_TARGET, [], Clipboard);
        return clipboard;
      },
      configurable: true, enumerable: true
    });

    // execCommand and its queries, of the clipboard's commands, selectAll, editing, formatting and paragraph commands, undo and redo
    // (a script cannot paste).
    var COMMANDS = { __proto__: null, copy: COPY, cut: CUT, selectall: SELECT_ALL, delete: DELETE, forwarddelete: FORWARD_DELETE, inserttext: INSERT_TEXT, inserthtml: INSERT_HTML, undo: HISTORY_UNDO, redo: HISTORY_REDO,
                     bold: BOLD, italic: ITALIC, underline: UNDERLINE, strikethrough: STRIKE, insertparagraph: INSERT_PARAGRAPH, insertlinebreak: INSERT_LINE_BREAK, defaultparagraphseparator: SEPARATOR }, running = false;
    function command(name) { return COMMANDS[STRING_TO_LOWER_CASE(`${name}`)]; }
    function method(name, f) { if (!(name in g.Document.prototype)) def(g.Document.prototype, name, f); }
    method('execCommand', { execCommand(name) {
      var c, v, done = false;
      need(arguments, 1, 'execCommand', 'Document');
      c = command(name);
      if (c === undefined || this !== g.document || running) return false;
      v = arguments.length >= 3 && arguments[2] !== undefined ? `${arguments[2]}` : '';
      // The HTML to insert is judged before anything else is looked at; the default policy's script may run other commands.
      if (c === INSERT_HTML) v = native.trustedString(arguments[2], v, 'Document execCommand');
      // Another value than the two elements changes nothing.
      if (c === SEPARATOR) {
        v = STRING_TO_LOWER_CASE(v);
        if (v === 'div' || v === 'p') EDITING.separator = v;
        return true;
      }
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
      if (c === SELECT_ALL || c === SEPARATOR) return true;
      selected = native.clipboardSelected(c);
      return selected === true;
    } }.queryCommandEnabled);
    // The engine's formatting edit (15 to 18) of a command that formats; 0 for another.
    function formatOf(c) { return c >= BOLD && c <= STRIKE ? c + 5 : 0; }
    // How the selection has the format a command names, {all, some}; null where the command is no format or cannot be given.
    function asked(document, name) {
      var c = command(name), kind = formatOf(c);
      if (document !== g.document || kind === 0 || native.clipboardSelected(c) !== true || !EDITING.formatting) return null;
      return EDITING.formatting.query(kind);
    }
    method('queryCommandState', { queryCommandState(name) {
      var r;
      need(arguments, 1, 'queryCommandState', 'Document');
      r = asked(this, name);
      return r !== null && r.all;
    } }.queryCommandState);
    method('queryCommandIndeterm', { queryCommandIndeterm(name) {
      var r;
      need(arguments, 1, 'queryCommandIndeterm', 'Document');
      r = asked(this, name);
      return r !== null && r.some;
    } }.queryCommandIndeterm);
    method('queryCommandValue', { queryCommandValue(name) {
      var s, c, r;
      need(arguments, 1, 'queryCommandValue', 'Document');
      s = `${name}`;
      c = command(s);
      if (this !== g.document) return '';
      if (c === SEPARATOR) return EDITING.separator;
      if (formatOf(c) === 0) return '';
      r = asked(this, s);
      return r !== null && r.all ? 'true' : 'false';
    } }.queryCommandValue);
  })();
