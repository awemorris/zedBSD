// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- MediaSource, SourceBuffer and SourceBufferList (Media Source Extensions).
  // The stores are the host's (the page's MediaSources), reached by the ids the natives give; an id of 0 is a MediaSource that is closed or a SourceBuffer that was removed.
  // Every event goes through mediaPost, behind the media element's own, so a page sees one order.
  var MSE_BUFFERS_MAX = 4, MSE_APPEND_FIRST_INIT = 2, MSE_APPEND_IN_SEGMENT = 8;
  var mseListToken = {};
  var mseBufferToken = {};
  var mseAttached = new WeakMap();
  function mseFire(target, type) {
    mediaPost(function () { EVENT_TARGET_DISPATCH(target, new mediaEvent(type)); });
  }
  function mseDOM(message, name) { return new DOMException(message, name); }
  // The handlers of the on<type> attributes: object -> (type -> { fn: the function, by: native.incumbent() of the script that set it }),
  // kept out of the page's reach, with the token.
  var mseHandlers = new SAFE_WEAK_MAP();
  function mseHandlerAttributes(C, types) {
    types.forEach(function (type) {
      OBJECT_DEFINE_PROPERTY(C.prototype, 'on' + type, { __proto__: null,
        get: function () {
          var all = WEAK_MAP_GET(mseHandlers, this), entry = all && all[type];
          return entry ? entry.fn : null;
        },
        set: function (fn) {
          var target = this, all = WEAK_MAP_GET(mseHandlers, this), entry;
          if (!all) { all = OBJECT_CREATE(null); WEAK_MAP_SET(mseHandlers, this, all); }
          entry = all[type];
          if (!entry) {
            entry = { fn: null, by: null };
            all[type] = entry;
            EVENT_TARGET_ADD(this, type, function (event) {
              if (typeof entry.fn === 'function') native.callAs(entry.by, entry.fn, target, event);
            });
          }
          entry.fn = typeof fn === 'function' ? fn : null;
          entry.by = entry.fn !== null ? native.incumbent() : null;
        },
        enumerable: true,
        configurable: true
      });
    });
  }
  // Puts the list's items where list[0] ... list[length - 1] read them.
  function mseListSync(list) {
    var i, old = list._n;
    for (i = 0; i < list._items.length; i++) {
      OBJECT_DEFINE_PROPERTY(list, i, { __proto__: null, value: list._items[i], writable: false, enumerable: true, configurable: true });
    }
    for (i = list._items.length; i < old; i++) delete list[i];
    list._n = list._items.length;
  }
  class SourceBufferList extends EventTarget {
    constructor(token = undefined) {
      if (token !== mseListToken) throw new TypeError('Illegal constructor');
      super();
      hidden(this, '_items', []);
      hidden(this, '_n', 0);
    }
    get length() { return this._items.length; }
    item(index) {
      var i = Number(index) >>> 0;
      return i < this._items.length ? this._items[i] : null;
    }
  }
  mseHandlerAttributes(SourceBufferList, ['addsourcebuffer', 'removesourcebuffer']);
  tag(SourceBufferList, 'SourceBufferList');
  function mseListAdd(list, sb) {
    list._items.push(sb);
    mseListSync(list);
    mseFire(list, 'addsourcebuffer');
  }
  // Takes a SourceBuffer out of a list; the event is the caller's (one event may stand for several).
  function mseListRemove(list, sb) {
    var at = list._items.indexOf(sb);
    if (at < 0) return false;
    list._items.splice(at, 1);
    mseListSync(list);
    return true;
  }
  // The end of stream steps: the MediaSource ends, and the host sets the duration or the element's error.
  function mseEndSteps(ms, code) {
    ms._state = 'ended';
    mseFire(ms, 'sourceended');
    native.mseEnd(ms._id, code);
  }
  function mseUpdating(ms) {
    var i;
    for (i = 0; i < ms._sb._items.length; i++) {
      if (ms._sb._items[i]._updating) return true;
    }
    return false;
  }
  class SourceBuffer extends EventTarget {
    constructor(token = undefined, parent, id) {
      if (token !== mseBufferToken) throw new TypeError('Illegal constructor');
      super();
      hidden(this, '_parent', parent);
      hidden(this, '_id', id);
      hidden(this, '_updating', false);
      hidden(this, '_operation', { cancelled: false });
      hidden(this, '_offset', 0);
      hidden(this, '_windowStart', 0);
      hidden(this, '_windowEnd', Infinity);
      hidden(this, '_inSegment', false);
      hidden(this, '_removing', false);
    }
    get mode() { return 'segments'; }
    set mode(value) {
      var mode = String(value);
      if (mode !== 'segments' && mode !== 'sequence') {
        throw new TypeError("Failed to set the 'mode' property on 'SourceBuffer': The provided value '" + mode + "' is not a valid enum value of type AppendMode.");
      }
      if (this._id === 0 || this._updating) throw mseDOM("Failed to set the 'mode' property on 'SourceBuffer': This SourceBuffer is still processing an 'appendBuffer' or 'remove' operation, or has been removed.", 'InvalidStateError');
      if (this._inSegment) throw mseDOM("Failed to set the 'mode' property on 'SourceBuffer': The mode may not be changed while the parser is within a media segment.", 'InvalidStateError');
      if (mode === 'sequence') throw mseDOM("Failed to set the 'mode' property on 'SourceBuffer': The 'sequence' mode is not supported.", 'NotSupportedError');
    }
    get updating() { return this._updating; }
    get buffered() {
      if (this._id === 0) throw mseDOM("Failed to read the 'buffered' property from 'SourceBuffer': This SourceBuffer has been removed from the parent media source.", 'InvalidStateError');
      return new TimeRanges(mediaRangesToken, native.mseBuffered(this._parent._id, this._id));
    }
    get timestampOffset() { return this._offset; }
    set timestampOffset(value) {
      var offset = Number(value), ms = this._parent;
      if (!isFinite(offset)) throw new TypeError("Failed to set the 'timestampOffset' property on 'SourceBuffer': The provided double value is non-finite.");
      if (this._id === 0 || this._updating) throw mseDOM("Failed to set the 'timestampOffset' property on 'SourceBuffer': This SourceBuffer is still processing an 'appendBuffer' or 'remove' operation, or has been removed.", 'InvalidStateError');
      if (ms._state === 'ended') {
        ms._state = 'open';
        mseFire(ms, 'sourceopen');
        native.mseEnd(ms._id, -1);
      }
      if (this._inSegment) throw mseDOM("Failed to set the 'timestampOffset' property on 'SourceBuffer': The timestamp offset may not be changed while the parser is within a media segment.", 'InvalidStateError');
      this._offset = offset;
    }
    get appendWindowStart() { return this._windowStart; }
    set appendWindowStart(value) {
      var start = Number(value);
      if (!isFinite(start) || start < 0 || start >= this._windowEnd) {
        throw new TypeError("Failed to set the 'appendWindowStart' property on 'SourceBuffer': The provided value is not a finite number from 0 up to the append window's end.");
      }
      if (this._id === 0 || this._updating) throw mseDOM("Failed to set the 'appendWindowStart' property on 'SourceBuffer': This SourceBuffer is still processing an 'appendBuffer' or 'remove' operation, or has been removed.", 'InvalidStateError');
      this._windowStart = start;
    }
    get appendWindowEnd() { return this._windowEnd; }
    set appendWindowEnd(value) {
      var end = Number(value);
      if (isNaN(end) || end <= this._windowStart) {
        throw new TypeError("Failed to set the 'appendWindowEnd' property on 'SourceBuffer': The provided value is not a number above the append window's start.");
      }
      if (this._id === 0 || this._updating) throw mseDOM("Failed to set the 'appendWindowEnd' property on 'SourceBuffer': This SourceBuffer is still processing an 'appendBuffer' or 'remove' operation, or has been removed.", 'InvalidStateError');
      this._windowEnd = end;
    }
    appendBuffer(data) {
      var self = this, ms = this._parent, element, flags, operation, held, i;
      if (arguments.length < 1) throw new TypeError("Failed to execute 'appendBuffer' on 'SourceBuffer': 1 argument required, but only 0 present.");
      if (this._id === 0 || ms === null) throw mseDOM("Failed to execute 'appendBuffer' on 'SourceBuffer': This SourceBuffer has been removed from the parent media source.", 'InvalidStateError');
      if (this._updating) throw mseDOM("Failed to execute 'appendBuffer' on 'SourceBuffer': This SourceBuffer is still processing an 'appendBuffer' or 'remove' operation.", 'InvalidStateError');
      element = ms._element;
      if (element !== null && element.error !== null) throw mseDOM("Failed to execute 'appendBuffer' on 'SourceBuffer': The HTMLMediaElement.error attribute is not null.", 'InvalidStateError');
      if (ms._state === 'ended') {
        ms._state = 'open';
        mseFire(ms, 'sourceopen');
      }
      mediaHeld = [];
      try {
        flags = native.mseAppend(ms._id, this._id, data, this._offset, this._windowStart, this._windowEnd);
      } catch (e) {
        held = mediaHeld;
        mediaHeld = null;
        for (i = 0; i < held.length; i++) mediaPost(held[i]);
        throw e;
      }
      held = mediaHeld;
      mediaHeld = null;
      operation = { cancelled: false };
      this._operation = operation;
      this._updating = true;
      mseFire(this, 'updatestart');
      if (flags < 0) {
        // The append error: the parser was reset, and the stream ends with a decode error.
        this._inSegment = false;
        for (i = 0; i < held.length; i++) mediaPost(held[i]);
        mediaPost(function () {
          if (operation.cancelled) return;
          self._updating = false;
          EVENT_TARGET_DISPATCH(self, new mediaEvent('error'));
        });
        mediaPost(function () {
          if (operation.cancelled) return;
          EVENT_TARGET_DISPATCH(self, new mediaEvent('updateend'));
        });
        mseEndSteps(ms, 2);
        return;
      }
      this._inSegment = (flags & MSE_APPEND_IN_SEGMENT) !== 0;
      if ((flags & MSE_APPEND_FIRST_INIT) !== 0) mseListAdd(ms._active, this);
      for (i = 0; i < held.length; i++) mediaPost(held[i]);
      mediaPost(function () {
        if (operation.cancelled) return;
        self._updating = false;
        EVENT_TARGET_DISPATCH(self, new mediaEvent('update'));
      });
      mediaPost(function () {
        if (operation.cancelled) return;
        EVENT_TARGET_DISPATCH(self, new mediaEvent('updateend'));
      });
    }
    remove(start, end) {
      var self = this, ms = this._parent, begin, finish, duration, operation, held, i;
      if (arguments.length < 2) throw new TypeError("Failed to execute 'remove' on 'SourceBuffer': 2 arguments required, but only " + arguments.length + ' present.');
      begin = Number(start);
      if (!isFinite(begin)) throw new TypeError("Failed to execute 'remove' on 'SourceBuffer': The provided double value is non-finite.");
      finish = Number(end);
      if (this._id === 0 || ms === null) throw mseDOM("Failed to execute 'remove' on 'SourceBuffer': This SourceBuffer has been removed from the parent media source.", 'InvalidStateError');
      if (this._updating) throw mseDOM("Failed to execute 'remove' on 'SourceBuffer': This SourceBuffer is still processing an 'appendBuffer' or 'remove' operation.", 'InvalidStateError');
      duration = ms.duration;
      if (isNaN(duration)) throw new TypeError("Failed to execute 'remove' on 'SourceBuffer': The duration is not known.");
      if (begin < 0 || begin > duration) throw new TypeError("Failed to execute 'remove' on 'SourceBuffer': The start (" + begin + ") is outside the duration.");
      if (isNaN(finish) || finish <= begin) throw new TypeError("Failed to execute 'remove' on 'SourceBuffer': The end (" + finish + ') is not above the start.');
      if (ms._state === 'ended') {
        ms._state = 'open';
        mseFire(ms, 'sourceopen');
      }
      mediaHeld = [];
      try {
        native.mseErase(ms._id, this._id, begin, finish);
      } catch (e) {
        held = mediaHeld;
        mediaHeld = null;
        for (i = 0; i < held.length; i++) mediaPost(held[i]);
        throw e;
      }
      held = mediaHeld;
      mediaHeld = null;
      operation = { cancelled: false };
      this._operation = operation;
      this._updating = true;
      this._removing = true;
      mseFire(this, 'updatestart');
      for (i = 0; i < held.length; i++) mediaPost(held[i]);
      mediaPost(function () {
        if (operation.cancelled) return;
        self._updating = false;
        self._removing = false;
        EVENT_TARGET_DISPATCH(self, new mediaEvent('update'));
      });
      mediaPost(function () {
        if (operation.cancelled) return;
        EVENT_TARGET_DISPATCH(self, new mediaEvent('updateend'));
      });
    }
    abort() {
      var ms = this._parent;
      if (this._id === 0 || ms === null || ms._state !== 'open') {
        throw mseDOM("Failed to execute 'abort' on 'SourceBuffer': This SourceBuffer has been removed from the parent media source, or the media source is not open.", 'InvalidStateError');
      }
      if (this._removing) throw mseDOM("Failed to execute 'abort' on 'SourceBuffer': The range removal is still running.", 'InvalidStateError');
      if (this._updating) {
        this._operation.cancelled = true;
        this._updating = false;
        mseFire(this, 'abort');
        mseFire(this, 'updateend');
      }
      native.mseReset(ms._id, this._id, 0);
      this._inSegment = false;
      this._windowStart = 0;
      this._windowEnd = Infinity;
    }
    changeType(type) {
      var ms = this._parent, text;
      if (arguments.length < 1) throw new TypeError("Failed to execute 'changeType' on 'SourceBuffer': 1 argument required, but only 0 present.");
      text = String(type);
      if (text === '') throw new TypeError("Failed to execute 'changeType' on 'SourceBuffer': The type provided is empty.");
      if (this._id === 0 || ms === null) throw mseDOM("Failed to execute 'changeType' on 'SourceBuffer': This SourceBuffer has been removed from the parent media source.", 'InvalidStateError');
      if (this._updating) throw mseDOM("Failed to execute 'changeType' on 'SourceBuffer': This SourceBuffer is still processing an 'appendBuffer' or 'remove' operation.", 'InvalidStateError');
      if (native.mediaType(text, 1) !== 2) throw mseDOM("Failed to execute 'changeType' on 'SourceBuffer': The type provided ('" + text + "') is unsupported.", 'NotSupportedError');
      if (ms._state === 'ended') {
        ms._state = 'open';
        mseFire(ms, 'sourceopen');
      }
      native.mseReset(ms._id, this._id, 1);
      this._inSegment = false;
    }
  }
  mseHandlerAttributes(SourceBuffer, ['updatestart', 'update', 'updateend', 'error', 'abort']);
  tag(SourceBuffer, 'SourceBuffer');
  class MediaSource extends EventTarget {
    constructor() {
      super();
      hidden(this, '_id', 0);
      hidden(this, '_state', 'closed');
      hidden(this, '_element', null);
      hidden(this, '_sb', new SourceBufferList(mseListToken));
      hidden(this, '_active', new SourceBufferList(mseListToken));
    }
    get sourceBuffers() { return this._sb; }
    get activeSourceBuffers() { return this._active; }
    get readyState() { return this._state; }
    get duration() {
      if (this._state === 'closed') return NaN;
      return native.mseDuration(this._id);
    }
    set duration(value) {
      var duration = Number(value);
      if (isNaN(duration) || duration < 0) throw new TypeError("Failed to set the 'duration' property on 'MediaSource': The value provided is " + (isNaN(duration) ? 'not a number' : 'negative') + '.');
      if (this._state !== 'open') throw mseDOM("Failed to set the 'duration' property on 'MediaSource': The MediaSource's readyState is not 'open'.", 'InvalidStateError');
      if (mseUpdating(this)) throw mseDOM("Failed to set the 'duration' property on 'MediaSource': One or more SourceBuffers are updating.", 'InvalidStateError');
      native.mseSetDuration(this._id, duration);
    }
    addSourceBuffer(type) {
      var text, id, sb;
      if (arguments.length < 1) throw new TypeError("Failed to execute 'addSourceBuffer' on 'MediaSource': 1 argument required, but only 0 present.");
      text = String(type);
      if (text === '') throw new TypeError("Failed to execute 'addSourceBuffer' on 'MediaSource': The type provided is empty.");
      if (native.mediaType(text, 1) !== 2) throw mseDOM("Failed to execute 'addSourceBuffer' on 'MediaSource': The type provided ('" + text + "') is unsupported.", 'NotSupportedError');
      if (this._sb._items.length >= MSE_BUFFERS_MAX) throw mseDOM("Failed to execute 'addSourceBuffer' on 'MediaSource': This MediaSource has reached the limit of SourceBuffer objects it can handle.", 'QuotaExceededError');
      if (this._state !== 'open') throw mseDOM("Failed to execute 'addSourceBuffer' on 'MediaSource': The MediaSource's readyState is not 'open'.", 'InvalidStateError');
      id = native.mseAdd(this._id, text);
      sb = new SourceBuffer(mseBufferToken, this, id);
      mseListAdd(this._sb, sb);
      return sb;
    }
    removeSourceBuffer(sb) {
      if (!(sb instanceof SourceBuffer)) throw new TypeError("Failed to execute 'removeSourceBuffer' on 'MediaSource': The parameter is not of type 'SourceBuffer'.");
      if (this._sb._items.indexOf(sb) < 0) throw mseDOM("Failed to execute 'removeSourceBuffer' on 'MediaSource': The SourceBuffer provided is not contained in this MediaSource.", 'NotFoundError');
      if (sb._updating) {
        sb._operation.cancelled = true;
        sb._updating = false;
        sb._removing = false;
        mseFire(sb, 'abort');
        mseFire(sb, 'updateend');
      }
      native.mseRemove(this._id, sb._id);
      if (mseListRemove(this._active, sb)) mseFire(this._active, 'removesourcebuffer');
      mseListRemove(this._sb, sb);
      mseFire(this._sb, 'removesourcebuffer');
      sb._id = 0;
      sb._parent = null;
    }
    endOfStream(error = undefined) {
      if (error !== undefined && error !== 'network' && error !== 'decode') {
        throw new TypeError("Failed to execute 'endOfStream' on 'MediaSource': The provided value '" + String(error) + "' is not a valid enum value of type EndOfStreamError.");
      }
      if (this._state !== 'open' || mseUpdating(this)) throw mseDOM("Failed to execute 'endOfStream' on 'MediaSource': The MediaSource's readyState is not 'open', or a SourceBuffer is updating.", 'InvalidStateError');
      mseEndSteps(this, error === 'network' ? 1 : error === 'decode' ? 2 : 0);
    }
    setLiveSeekableRange(start, end) {
      var begin, finish;
      if (arguments.length < 2) throw new TypeError("Failed to execute 'setLiveSeekableRange' on 'MediaSource': 2 arguments required, but only " + arguments.length + ' present.');
      begin = Number(start);
      finish = Number(end);
      if (!isFinite(begin) || !isFinite(finish)) throw new TypeError("Failed to execute 'setLiveSeekableRange' on 'MediaSource': The provided double value is non-finite.");
      if (this._state !== 'open') throw mseDOM("Failed to execute 'setLiveSeekableRange' on 'MediaSource': The MediaSource's readyState is not 'open'.", 'InvalidStateError');
      if (begin < 0 || begin > finish) throw new TypeError("Failed to execute 'setLiveSeekableRange' on 'MediaSource': The start must be from 0 up to the end.");
      native.mseLive(this._id, 1, begin, finish);
    }
    clearLiveSeekableRange() {
      if (this._state !== 'open') throw mseDOM("Failed to execute 'clearLiveSeekableRange' on 'MediaSource': The MediaSource's readyState is not 'open'.", 'InvalidStateError');
      native.mseLive(this._id, 0, 0, 0);
    }
    static isTypeSupported(type) {
      if (arguments.length < 1) throw new TypeError("Failed to execute 'isTypeSupported' on 'MediaSource': 1 argument required, but only 0 present.");
      return native.mediaType(String(type), 1) === 2;
    }
    static get canConstructInDedicatedWorker() { return false; }
  }
  mseHandlerAttributes(MediaSource, ['sourceopen', 'sourceended', 'sourceclose']);
  tag(MediaSource, 'MediaSource');
  def(g, 'SourceBufferList', SourceBufferList);
  def(g, 'SourceBuffer', SourceBuffer);
  def(g, 'MediaSource', MediaSource);
  // The host's choice of a resource found a MediaSource: it is attached to the element when it is closed.  Answers 1 (attached) or 2 (not taken).
  mediaObjectSelect = function (element, object) {
    var id;
    if (!(object instanceof MediaSource) || object._state !== 'closed') return 2;
    id = native.mseAttach(element);
    if (id === 0) return 2;
    object._id = id;
    object._element = element;
    object._state = 'open';
    mseAttached.set(element, object);
    mseFire(object, 'sourceopen');
    return 1;
  };
  // The element gave its MediaSource up (a load, or another source): the MediaSource closes and its SourceBuffers go.
  mediaDetach = function (element) {
    var ms = mseAttached.get(element), buffers, i;
    if (!ms) return;
    mseAttached.delete(element);
    ms._state = 'closed';
    ms._id = 0;
    ms._element = null;
    buffers = ms._sb._items.slice();
    for (i = 0; i < buffers.length; i++) {
      buffers[i]._operation.cancelled = true;
      buffers[i]._updating = false;
      buffers[i]._removing = false;
      buffers[i]._id = 0;
      buffers[i]._parent = null;
    }
    if (ms._active._items.length > 0) {
      ms._active._items.splice(0, ms._active._items.length);
      mseListSync(ms._active);
      mseFire(ms._active, 'removesourcebuffer');
    }
    if (ms._sb._items.length > 0) {
      ms._sb._items.splice(0, ms._sb._items.length);
      mseListSync(ms._sb);
      mseFire(ms._sb, 'removesourcebuffer');
    }
    mseFire(ms, 'sourceclose');
  };
