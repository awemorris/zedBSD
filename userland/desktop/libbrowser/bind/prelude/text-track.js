// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Text tracks: TextTrack, TextTrackList, TextTrackCue, TextTrackCueList, VTTCue, the cues shown as the media goes (time marches on),
  // a VTTCue's text read into nodes (getCueAsHTML), and HTMLTrackElement with the file its cues are read from (web-vtt.js reads it).  A cue, a track and a list are the script's objects; what they hold is kept here.
  // The host is asked only for the next time at which a cue starts or ends (MEDIA_CUE_AT), and it says when the media reaches it.
  var trackToken = {}, trackCueToken = {};
  // A TextTrack: kind, label, language, id, mode, its cues in order, the ones active now, their two list objects, the list it is in
  // and its element (weakly: a track must not keep its element alive).
  var trackStates = new SAFE_WEAK_MAP();
  // A cue: its track, id, times, pauseOnExit, the order it was added in, whether it is active, and the VTTCue's members.
  var cueStates = new SAFE_WEAK_MAP();
  // A TextTrackList or a TextTrackCueList: the array it shows and how many numbered properties it has now.
  var numberedStates = new SAFE_WEAK_MAP();
  // Where the cues of an element stand: whether playing or a seek has begun them, and the time of the last look (null after a seek).
  var cueMarches = new SAFE_WEAK_MAP();
  // The captions of a video: whether a task to pass them on waits, and the list the host was last given.
  var captionQueued = new SAFE_WEAK_MAP(), captionGiven = new SAFE_WEAK_MAP();
  var cueSequence = 0, cueLook = 0;
  // HTMLTrackElement's text track, the media elements whose <track> children are watched or wait to be looked at, and those a script
  // has shown a track of (their later subtitles are shown without a default).
  var elementTracks = new SAFE_WEAK_MAP(), trackObserved = new SAFE_WEAK_MAP(), trackSyncQueued = new SAFE_WEAK_MAP(),
      captionsForced = new SAFE_WEAK_MAP();
  var TRACK_LOADING = 1, TRACK_LOADED = 2, TRACK_ERROR = 3;
  var TRACK_LOCAL_NAME = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, 'localName').get),
      TRACK_NAMESPACE = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, 'namespaceURI').get),
      TRACK_GET = UNCURRY(g.Element.prototype.getAttribute), TRACK_HAS = UNCURRY(g.Element.prototype.hasAttribute),
      TRACK_SET = UNCURRY(g.Element.prototype.setAttribute), TRACK_UNSET = UNCURRY(g.Element.prototype.removeAttribute),
      TRACK_FIRST = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, 'firstElementChild').get),
      TRACK_NEXT = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, 'nextElementSibling').get),
      TRACK_BASE = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Node.prototype, 'baseURI').get),
      TRACK_WELL_FORMED = typeof String.prototype.toWellFormed === 'function' ? UNCURRY(String.prototype.toWellFormed)
        : function (value) { return value; };
  var SAFE_WEAK_REF = WeakRef, WEAK_REF_DEREF = UNCURRY(WeakRef.prototype.deref);
  var ARRAY_INDEX_OF = UNCURRY(Array.prototype.indexOf), ARRAY_SPLICE = UNCURRY(Array.prototype.splice), ARRAY_SORT = UNCURRY(Array.prototype.sort),
      ARRAY_JOIN = UNCURRY(Array.prototype.join);
  var TRACK_KINDS = ['subtitles', 'captions', 'descriptions', 'chapters', 'metadata'];
  function trackNotOfType(method, owner, type) {
    return new SAFE_TYPE_ERROR("Failed to execute '" + method + "' on '" + owner + "': parameter 1 is not of type '" + type + "'.");
  }
  function trackStateOf(value, map) {
    var state = WEAK_MAP_GET(map, value);
    if (state === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
    return state;
  }
  function isTextTrack(value) { return WEAK_MAP_GET(trackStates, value) !== undefined; }
  // Queues work behind what the host queued, as media events are queued (kept back while a MediaSource's native runs).
  function trackTask(fn) {
    if (mediaHeld !== null) mediaHeld[mediaHeld.length] = fn;
    else mediaPost(fn);
  }
  // Puts the list's items where list[0] ... list[length - 1] read them, from the first index that changed.
  function numberedSync(object, items, from) {
    var state = WEAK_MAP_GET(numberedStates, object), i;
    for (i = from; i < items.length; i++) {
      OBJECT_DEFINE_PROPERTY(object, i, { __proto__: null, value: items[i], writable: false, enumerable: true, configurable: true });
    }
    for (i = items.length; i < state.n; i++) delete object[i];
    state.n = items.length;
    state.items = items;
  }
  class TextTrackCueList {
    constructor(token = undefined) {
      if (token !== trackToken) throw illegalConstructor('TextTrackCueList', new.target);
      WEAK_MAP_SET(numberedStates, this, { items: nodeArray(), n: 0 });
    }
    get length() { return trackStateOf(this, numberedStates).items.length; }
    getCueById(id) {
      var items = trackStateOf(this, numberedStates).items, i, wanted;
      if (arguments.length < 1) throw new SAFE_TYPE_ERROR("Failed to execute 'getCueById' on 'TextTrackCueList': 1 argument required, but only 0 present.");
      wanted = `${id}`;
      if (wanted === '') return null;
      for (i = 0; i < items.length; i++) {
        if (WEAK_MAP_GET(cueStates, items[i]).id === wanted) return items[i];
      }
      return null;
    }
  }
  class TextTrackList extends EventTarget {
    constructor(token = undefined) {
      if (token !== trackToken) throw illegalConstructor('TextTrackList', new.target);
      super();
      WEAK_MAP_SET(numberedStates, this, { items: nodeArray(), n: 0 });
    }
    get length() { return trackStateOf(this, numberedStates).items.length; }
    getTrackById(id) {
      var items = trackStateOf(this, numberedStates).items, i, wanted;
      if (arguments.length < 1) throw new SAFE_TYPE_ERROR("Failed to execute 'getTrackById' on 'TextTrackList': 1 argument required, but only 0 present.");
      wanted = `${id}`;
      for (i = 0; i < items.length; i++) {
        if (trackId(WEAK_MAP_GET(trackStates, items[i])) === wanted) return items[i];
      }
      return null;
    }
  }
  class TextTrack extends EventTarget {
    constructor(token = undefined, element, kind, label, language) {
      if (token !== trackToken) throw illegalConstructor('TextTrack', new.target);
      super();
      WEAK_MAP_SET(trackStates, this, { kind: kind, label: label, language: language, id: '', mode: 'disabled', cues: nodeArray(), active: nodeArray(),
        cueList: new TextTrackCueList(trackToken), activeList: new TextTrackCueList(trackToken), list: null,
        element: element === null ? null : new SAFE_WEAK_REF(element),
        // A <track>'s track: its element, its readyState, the URL last read, the number of that read and whether one waits to begin.
        source: null, ready: 0, url: null, serial: 0, queued: false });
    }
    get kind() { return trackKind(trackStateOf(this, trackStates)); }
    get label() {
      var t = trackStateOf(this, trackStates);
      return t.source === null ? t.label : TRACK_GET(t.source, 'label') || '';
    }
    get language() {
      var t = trackStateOf(this, trackStates);
      return t.source === null ? t.language : TRACK_GET(t.source, 'srclang') || '';
    }
    get id() { return trackId(trackStateOf(this, trackStates)); }
    get mode() { return trackStateOf(this, trackStates).mode; }
    set mode(value) {
      var t = trackStateOf(this, trackStates), mode = `${value}`;
      if (mode !== 'disabled' && mode !== 'hidden' && mode !== 'showing') return;
      if (mode === 'showing' && t.element !== null) trackShown(t);
      if (mode !== t.mode) trackSetMode(this, mode);
    }
    get cues() {
      var t = trackStateOf(this, trackStates);
      return t.mode === 'disabled' ? null : t.cueList;
    }
    get activeCues() {
      var t = trackStateOf(this, trackStates);
      return t.mode === 'disabled' ? null : t.activeList;
    }
    addCue(cue) {
      var t = trackStateOf(this, trackStates), c;
      if (arguments.length < 1) throw new SAFE_TYPE_ERROR("Failed to execute 'addCue' on 'TextTrack': 1 argument required, but only 0 present.");
      c = WEAK_MAP_GET(cueStates, cue);
      if (c === undefined) throw trackNotOfType('addCue', 'TextTrack', 'TextTrackCue');
      if (c.track === this) return;
      if (c.track !== null) trackRemoveCue(c.track, cue);
      c.track = this;
      c.seq = ++cueSequence;
      trackInsertCue(t, cue, c);
      trackChanged(t);
    }
    removeCue(cue) {
      var t = trackStateOf(this, trackStates), c;
      if (arguments.length < 1) throw new SAFE_TYPE_ERROR("Failed to execute 'removeCue' on 'TextTrack': 1 argument required, but only 0 present.");
      c = WEAK_MAP_GET(cueStates, cue);
      if (c === undefined) throw trackNotOfType('removeCue', 'TextTrack', 'TextTrackCue');
      if (c.track !== this) {
        throw new SAFE_DOM_EXCEPTION("Failed to execute 'removeCue' on 'TextTrack': The specified cue is not listed in the TextTrack's list of cues.", 'NotFoundError');
      }
      trackRemoveCue(this, cue);
      trackChanged(t);
    }
  }
  // Where a cue goes: by the start, then the later end first, then the order added.
  function cueBefore(a, b) {
    if (a.start !== b.start) return a.start < b.start;
    if (a.end !== b.end) return a.end > b.end;
    return a.seq < b.seq;
  }
  function trackInsertCue(t, cue, c) {
    var low = 0, high = t.cues.length, middle;
    while (low < high) {
      middle = (low + high) >> 1;
      if (cueBefore(WEAK_MAP_GET(cueStates, t.cues[middle]), c)) low = middle + 1;
      else high = middle;
    }
    ARRAY_SPLICE(t.cues, low, 0, cue);
    numberedSync(t.cueList, t.cues, low);
  }
  // Takes a cue out of the active ones without events.
  function trackDeactivate(t, cue, c) {
    var at;
    if (!c.active) return;
    c.active = false;
    at = ARRAY_INDEX_OF(t.active, cue);
    if (at >= 0) {
      ARRAY_SPLICE(t.active, at, 1);
      numberedSync(t.activeList, t.active, at);
    }
  }
  function trackRemoveCue(track, cue) {
    var t = WEAK_MAP_GET(trackStates, track), c = WEAK_MAP_GET(cueStates, cue), at;
    trackDeactivate(t, cue, c);
    at = ARRAY_INDEX_OF(t.cues, cue);
    if (at >= 0) {
      ARRAY_SPLICE(t.cues, at, 1);
      numberedSync(t.cueList, t.cues, at);
    }
    c.track = null;
  }
  function trackSetMode(track, mode) {
    var t = WEAK_MAP_GET(trackStates, track), list = t.list, i;
    t.mode = mode;
    if (mode === 'disabled') {
      for (i = 0; i < t.active.length; i++) WEAK_MAP_GET(cueStates, t.active[i]).active = false;
      t.active = nodeArray();
      numberedSync(t.activeList, t.active, 0);
    }
    trackChanged(t);
    if (list !== null) trackTask(function () { EVENT_TARGET_DISPATCH(list, new mediaEvent('change')); });
    trackLoadSoon(track);
  }
  // A change of a track's cues or mode: the cues of a loaded element are looked at again at once.
  function trackChanged(t) {
    var element = t.element === null ? undefined : WEAK_REF_DEREF(t.element);
    if (element === undefined || native.mediaState(element)[2] === 0) return;
    cueMarchOf(element).started = true;
    marchCues(element, false);
  }
  function cueMarchOf(element) {
    var march = WEAK_MAP_GET(cueMarches, element);
    if (march === undefined) {
      march = { started: false, last: null };
      WEAK_MAP_SET(cueMarches, element, march);
    }
    return march;
  }
  function elementTrackItems(element) {
    var list = WEAK_MAP_GET(mediaTextTracks, element);
    return list === undefined ? null : WEAK_MAP_GET(numberedStates, list).items;
  }
  // What a media event of the host means for the cues, seen before the page's listeners get it.
  function cueMediaEvent(element, type) {
    var items, march, i, t;
    if (type === 'timeupdate' || type === 'ended') {
      marchCues(element, true);
    } else if (type === 'seeked' || type === 'play') {
      cueMarchOf(element).started = true;
      marchCues(element, false);
    } else if (type === 'loadedmetadata') {
      // A play asked before the media was read starts the cues once it is.
      marchCues(element, false);
    } else if (type === 'seeking') {
      cueMarchOf(element).last = null;
    } else if (type === 'emptied') {
      march = cueMarchOf(element);
      march.started = false;
      march.last = null;
      items = elementTrackItems(element);
      for (i = 0; items !== null && i < items.length; i++) {
        t = WEAK_MAP_GET(trackStates, items[i]);
        for (var k = 0; k < t.active.length; k++) WEAK_MAP_GET(cueStates, t.active[k]).active = false;
        t.active = nodeArray();
        numberedSync(t.activeList, t.active, 0);
      }
      captionsQueue(element);
    }
  }
  function cueEventOrder(a, b) {
    if (a.time !== b.time) return a.time < b.time ? -1 : 1;
    if (a.track !== b.track) return a.track - b.track;
    if (a.index !== b.index) return a.index - b.index;
    return a.exit - b.exit;
  }
  function cueNote(events, track, index, cue, c, exit) {
    events[events.length] = { time: exit ? c.end : c.start, track: track, index: index, cue: cue, exit: exit };
  }
  // Time marches on: which cues are active now, the events of those that came and went (in the order of their times), and the next time
  // to look.  normal is a look while playing goes on, where a short cue passed over since the last look is entered and left.
  function marchCues(element, normal) {
    var items = elementTrackItems(element), march, state, now, next = Infinity, events = nodeArray(), changed = nodeArray(), pause = false;
    var i, k, t, c, cue, inside, moved, look;
    if (items === null || items.length === 0) return;
    march = cueMarchOf(element);
    if (!march.started) return;
    state = native.mediaState(element);
    if (state[2] === 0 || state[5] !== 0) return;
    now = state[6];
    for (i = 0; i < items.length; i++) {
      t = WEAK_MAP_GET(trackStates, items[i]);
      if (t.mode === 'disabled') continue;
      look = ++cueLook;
      inside = nodeArray();
      moved = false;
      for (k = 0; k < t.cues.length; k++) {
        cue = t.cues[k];
        c = WEAK_MAP_GET(cueStates, cue);
        if (c.start > now) {
          if (c.start < next) next = c.start;
          break;
        }
        if (c.end > now) {
          if (c.end < next) next = c.end;
          c.look = look;
          inside[inside.length] = cue;
          if (!c.active) {
            cueNote(events, i, k, cue, c, 0);
            moved = true;
          }
        } else if (c.active) {
          cueNote(events, i, k, cue, c, 1);
          pause = pause || c.pause;
          c.active = false;
          moved = true;
        } else if (normal && march.last !== null && c.start > march.last) {
          cueNote(events, i, k, cue, c, 0);
          cueNote(events, i, k, cue, c, 1);
          pause = pause || c.pause;
          moved = true;
        }
      }
      // The active ones that the walk did not reach (they start after now) leave too.
      for (k = 0; k < t.active.length; k++) {
        c = WEAK_MAP_GET(cueStates, t.active[k]);
        if (c.active && c.look !== look) {
          cueNote(events, i, ARRAY_INDEX_OF(t.cues, t.active[k]), t.active[k], c, 1);
          pause = pause || c.pause;
          c.active = false;
          moved = true;
        }
      }
      if (moved) {
        for (k = 0; k < inside.length; k++) WEAK_MAP_GET(cueStates, inside[k]).active = true;
        t.active = inside;
        numberedSync(t.activeList, t.active, 0);
        changed[changed.length] = items[i];
      }
    }
    march.last = now;
    captionsQueue(element);
    if (changed.length !== 0) {
      ARRAY_SORT(events, cueEventOrder);
      trackTask(function () {
        var j;
        for (j = 0; j < events.length; j++) EVENT_TARGET_DISPATCH(events[j].cue, new mediaEvent(events[j].exit ? 'exit' : 'enter'));
        for (j = 0; j < changed.length; j++) EVENT_TARGET_DISPATCH(changed[j], new mediaEvent('cuechange'));
      });
    }
    native.mediaCall(element, MEDIA_CUE_AT, next === Infinity ? NaN : next);
    if (pause && normal) native.mediaCall(element, MEDIA_PAUSE, 0);
  }
  handlerAttributes(TextTrack, ['cuechange']);
  handlerAttributes(TextTrackList, ['change', 'addtrack', 'removetrack']);
  class TextTrackCue extends EventTarget {
    constructor(token = undefined, start, end) {
      if (token !== trackCueToken) throw illegalConstructor('TextTrackCue', new.target);
      super();
      WEAK_MAP_SET(cueStates, this, { track: null, id: '', start: start, end: end, pause: false, seq: 0, active: false, look: 0,
        text: '', vertical: '', snap: true, line: 'auto', position: 'auto', size: 100, align: 'center' });
    }
    get track() { return trackStateOf(this, cueStates).track; }
    get id() { return trackStateOf(this, cueStates).id; }
    set id(value) { trackStateOf(this, cueStates).id = `${value}`; }
    get startTime() { return trackStateOf(this, cueStates).start; }
    set startTime(value) {
      var c = trackStateOf(this, cueStates), n = +value;
      if (n !== n || n === Infinity || n === -Infinity) {
        throw new SAFE_TYPE_ERROR("Failed to set the 'startTime' property on 'TextTrackCue': The provided double value is non-finite.");
      }
      if (n !== c.start) cueRetime(this, c, n, c.end);
    }
    get endTime() { return trackStateOf(this, cueStates).end; }
    set endTime(value) {
      var c = trackStateOf(this, cueStates), n = +value;
      cueCheckEnd(n, "Failed to set the 'endTime' property on 'TextTrackCue': ");
      if (n !== c.end) cueRetime(this, c, c.start, n);
    }
    get pauseOnExit() { return trackStateOf(this, cueStates).pause; }
    set pauseOnExit(value) { trackStateOf(this, cueStates).pause = !!value; }
  }
  handlerAttributes(TextTrackCue, ['enter', 'exit']);
  function cueCheckEnd(n, context) {
    if (n !== n) throw new SAFE_TYPE_ERROR(context + 'The endTime is not a number.');
    if (n === -Infinity) throw new SAFE_TYPE_ERROR(context + 'The endTime is infinite.');
  }
  // New times: the cue leaves the active ones without events (and is entered again if the new times hold now) and takes its new place.
  function cueRetime(cue, c, start, end) {
    var t, at;
    if (c.track === null) {
      c.start = start;
      c.end = end;
      return;
    }
    t = WEAK_MAP_GET(trackStates, c.track);
    trackDeactivate(t, cue, c);
    at = ARRAY_INDEX_OF(t.cues, cue);
    ARRAY_SPLICE(t.cues, at, 1);
    numberedSync(t.cueList, t.cues, at);
    c.start = start;
    c.end = end;
    trackInsertCue(t, cue, c);
    trackChanged(t);
  }
  function VTTCue(startTime, endTime, text) {
    var start, end, words, cue, c;
    if (new.target === undefined) {
      throw new SAFE_TYPE_ERROR("Failed to construct 'VTTCue': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
    }
    if (arguments.length < 3) throw new SAFE_TYPE_ERROR("Failed to construct 'VTTCue': 3 arguments required, but only " + arguments.length + ' present.');
    start = +startTime;
    if (start !== start || start === Infinity || start === -Infinity) {
      throw new SAFE_TYPE_ERROR("Failed to construct 'VTTCue': The provided double value is non-finite.");
    }
    end = +endTime;
    cueCheckEnd(end, "Failed to construct 'VTTCue': ");
    words = `${text}`;
    cue = REFLECT_CONSTRUCT(TextTrackCue, [trackCueToken, start, end], new.target);
    c = WEAK_MAP_GET(cueStates, cue);
    c.text = words;
    return cue;
  }
  VTTCue.prototype = OBJECT_CREATE(TextTrackCue.prototype, { constructor: { __proto__: null, value: VTTCue, writable: true, enumerable: false, configurable: true } });
  OBJECT_SET_PROTOTYPE_OF(VTTCue, TextTrackCue);
  // A member of VTTCue: what is read, and what a script's value becomes (undefined: the value is ignored).
  function vttMember(name, key, convert) {
    mediaAccessor(VTTCue.prototype, name,
      function () { return trackStateOf(this, cueStates)[key]; },
      function (value) {
        var c = trackStateOf(this, cueStates), made = convert(value);
        if (made === undefined || made === c[key]) return;
        c[key] = made;
        cueShownChanged(c);
      });
  }
  function vttEnum(values) {
    return function (value) {
      var text = `${value}`;
      return ARRAY_INDEX_OF(values, text) < 0 ? undefined : text;
    };
  }
  function vttRefusal(name, message) { return new SAFE_TYPE_ERROR("Failed to set the '" + name + "' property on 'VTTCue': " + message); }
  function vttFinite(name, value) {
    var n = +value;
    if (n !== n || n === Infinity || n === -Infinity) throw vttRefusal(name, 'The provided double value is non-finite.');
    return n;
  }
  function vttPercent(name, n) {
    if (n < 0 || n > 100) {
      throw new SAFE_DOM_EXCEPTION("Failed to set the '" + name + "' property on 'VTTCue': The value provided (" + n + ') is outside the range [0, 100].', 'IndexSizeError');
    }
    return n;
  }
  // A number or 'auto' (the union's order: a number is a number, everything else is the keyword or refused).
  function vttAuto(name, value) {
    var text;
    if (typeof value === 'number') return vttFinite(name, value);
    text = `${value}`;
    if (text === 'auto') return text;
    throw vttRefusal(name, "The provided value '" + text + "' is not a valid enum value of type AutoKeyword.");
  }
  vttMember('vertical', 'vertical', vttEnum(['', 'rl', 'lr']));
  vttMember('snapToLines', 'snap', function (value) { return !!value; });
  vttMember('line', 'line', function (value) { return vttAuto('line', value); });
  vttMember('position', 'position', function (value) {
    var made = vttAuto('position', value);
    return made === 'auto' ? made : vttPercent('position', made);
  });
  vttMember('size', 'size', function (value) { return vttPercent('size', vttFinite('size', value)); });
  vttMember('align', 'align', vttEnum(['start', 'center', 'end', 'left', 'right']));
  vttMember('text', 'text', function (value) { return `${value}`; });
  mediaMethod(VTTCue.prototype, 'getCueAsHTML', function getCueAsHTML() { return cueFragment(trackStateOf(this, cueStates).text); });
  // A member that changes what an active cue shows.
  function cueShownChanged(c) {
    var element;
    if (!c.active || c.track === null) return;
    element = WEAK_MAP_GET(trackStates, c.track).element;
    element = element === null ? undefined : WEAK_REF_DEREF(element);
    if (element !== undefined) captionsQueue(element);
  }
  // Passes a video's captions to the host in a task of their own, once for all the changes before it.
  function captionsQueue(element) {
    if (WEAK_MAP_GET(captionQueued, element) === true) return;
    WEAK_MAP_SET(captionQueued, element, true);
    trackTask(function () {
      WEAK_MAP_SET(captionQueued, element, false);
      captionsGive(element);
    });
  }
  // The words of a cue's text, without its tags.
  function captionWords(source) {
    var marks = cueParse(source), words = '', i;
    for (i = 0; i < marks.length; i++) {
      if (marks[i].kind === 'text') words += marks[i].text;
    }
    return words;
  }
  // The captions are the active cues of the showing subtitles and captions tracks, in the order of the tracks and of their cues.  The list
  // is flat, six values a cue: words, line or null, snapToLines, position or null, size and the alignment (0 center, 1 left, 2 right).
  function captionsGive(element) {
    var items = elementTrackItems(element), list = nodeArray(), given, t, c, align, i, k;
    for (i = 0; items !== null && i < items.length; i++) {
      t = WEAK_MAP_GET(trackStates, items[i]);
      if (t.mode !== 'showing' || !trackIsCaption(t)) continue;
      for (k = 0; k < t.active.length; k++) {
        c = WEAK_MAP_GET(cueStates, t.active[k]);
        align = c.align === 'center' ? 0 : c.align === 'start' || c.align === 'left' ? 1 : 2;
        list[list.length] = captionWords(c.text);
        list[list.length] = c.line === 'auto' ? null : c.line;
        list[list.length] = c.snap ? 1 : 0;
        list[list.length] = c.position === 'auto' ? null : c.position;
        list[list.length] = c.size;
        list[list.length] = align;
      }
    }
    given = WEAK_MAP_GET(captionGiven, element);
    if (given === undefined ? list.length === 0 : captionSame(given, list)) return;
    WEAK_MAP_SET(captionGiven, element, list);
    native.mediaCaptions(element, list);
  }
  function captionSame(a, b) {
    var i;
    if (a.length !== b.length) return false;
    for (i = 0; i < a.length; i++) {
      if (a[i] !== b[i]) return false;
    }
    return true;
  }
  tag(TextTrack, 'TextTrack');
  tag(TextTrackList, 'TextTrackList');
  tag(TextTrackCue, 'TextTrackCue');
  tag(TextTrackCueList, 'TextTrackCueList');
  tag(VTTCue, 'VTTCue');
  OBJECT_DEFINE_PROPERTY(TextTrackList.prototype, Symbol.iterator, { __proto__: null, value: Array.prototype.values, writable: true, configurable: true, enumerable: false });
  OBJECT_DEFINE_PROPERTY(TextTrackCueList.prototype, Symbol.iterator, { __proto__: null, value: Array.prototype.values, writable: true, configurable: true, enumerable: false });
  def(g, 'TextTrack', TextTrack);
  def(g, 'TextTrackList', TextTrackList);
  def(g, 'TextTrackCue', TextTrackCue);
  def(g, 'TextTrackCueList', TextTrackCueList);
  def(g, 'VTTCue', VTTCue);
  // The list of an element's tracks, made when first asked.
  function elementTrackList(element) {
    var list = WEAK_MAP_GET(mediaTextTracks, element);
    if (list === undefined) {
      list = new TextTrackList(trackToken);
      WEAK_MAP_SET(mediaTextTracks, element, list);
    }
    return list;
  }
  function trackListInsert(list, at, track) {
    var items = WEAK_MAP_GET(numberedStates, list).items, t = WEAK_MAP_GET(trackStates, track);
    ARRAY_SPLICE(items, at, 0, track);
    numberedSync(list, items, at);
    t.list = list;
    trackTask(function () { EVENT_TARGET_DISPATCH(list, new EVENT_INTERFACES.TrackEvent('addtrack', { __proto__: null, track: track })); });
  }
  (function () {
    var P = g.HTMLMediaElement.prototype;
    mediaAccessor(P, 'textTracks', function () {
      mediaState(this);
      syncTracks(this);
      return elementTrackList(this);
    });
    mediaMethod(P, 'addTextTrack', function addTextTrack(kind, label = '', language = '') {
      var list, track, text;
      mediaState(this);
      if (arguments.length < 1) throw new SAFE_TYPE_ERROR("Failed to execute 'addTextTrack' on 'HTMLMediaElement': 1 argument required, but only 0 present.");
      text = `${kind}`;
      if (ARRAY_INDEX_OF(TRACK_KINDS, text) < 0) {
        throw new SAFE_TYPE_ERROR("Failed to execute 'addTextTrack' on 'HTMLMediaElement': The provided value '" + text + "' is not a valid enum value of type TextTrackKind.");
      }
      syncTracks(this);
      track = new TextTrack(trackToken, this, text, `${label}`, `${language}`);
      list = elementTrackList(this);
      trackListInsert(list, WEAK_MAP_GET(numberedStates, list).items.length, track);
      trackSetMode(track, 'hidden');
      return track;
    });
  })();
  // ---- <track>: its track's attributes, the list of a media element's tracks, and the file its cues are read from.
  function trackElementKind(element) {
    var value = TRACK_GET(element, 'kind');
    if (value === null) return 'subtitles';
    value = STRING_TO_LOWER_CASE(value);
    return ARRAY_INDEX_OF(TRACK_KINDS, value) < 0 ? 'metadata' : value;
  }
  function trackKind(t) { return t.source === null ? t.kind : trackElementKind(t.source); }
  function trackId(t) { return t.source === null ? t.id : TRACK_GET(t.source, 'id') || ''; }
  function trackIsCaption(t) {
    var kind = trackKind(t);
    return kind === 'subtitles' || kind === 'captions';
  }
  function isTrackElement(element) {
    return TRACK_LOCAL_NAME(element) === 'track' && TRACK_NAMESPACE(element) === 'http://www.w3.org/1999/xhtml';
  }
  // The text track of a <track>, made when first asked.
  function elementTrack(element) {
    var track = WEAK_MAP_GET(elementTracks, element);
    if (track === undefined) {
      track = new TextTrack(trackToken, null, 'subtitles', '', '');
      WEAK_MAP_GET(trackStates, track).source = element;
      WEAK_MAP_SET(elementTracks, element, track);
    }
    return track;
  }
  // The tracks of a media element's <track> children, in their order.
  function trackChildren(media) {
    var tracks = nodeArray(), child = TRACK_FIRST(media);
    while (child !== null) {
      if (isTrackElement(child)) tracks[tracks.length] = elementTrack(child);
      child = TRACK_NEXT(child);
    }
    return tracks;
  }
  // Makes a media element's list hold its <track> children's tracks first, in their order, then the added ones: those that left go
  // with removetrack, those that came with addtrack, and the came ones are shown or hidden as their default says.
  function syncTracks(media) {
    var wanted = trackChildren(media), list = elementTrackList(media), items = WEAK_MAP_GET(numberedStates, list).items,
        added = nodeArray(), i, at;
    observeTracks(media);
    for (i = items.length - 1; i >= 0; i--) {
      if (WEAK_MAP_GET(trackStates, items[i]).source !== null && ARRAY_INDEX_OF(wanted, items[i]) < 0) trackListRemove(list, i);
    }
    for (i = 0; i < wanted.length; i++) {
      if (items[i] === wanted[i]) continue;
      at = ARRAY_INDEX_OF(items, wanted[i]);
      if (at >= 0) {
        ARRAY_SPLICE(items, at, 1);
        ARRAY_SPLICE(items, i, 0, wanted[i]);
        numberedSync(list, items, i);
      } else {
        WEAK_MAP_GET(trackStates, wanted[i]).element = new SAFE_WEAK_REF(media);
        trackListInsert(list, i, wanted[i]);
        added[added.length] = wanted[i];
      }
    }
    if (added.length !== 0) selectTracks(media, added);
  }
  // syncTracks in a task of its own, for the host's news of a media element with a <track> or a list.
  function syncTracksSoon(media) {
    if (WEAK_MAP_GET(trackSyncQueued, media) === true) return;
    if (WEAK_MAP_GET(mediaTextTracks, media) === undefined && trackChildren(media).length === 0) return;
    WEAK_MAP_SET(trackSyncQueued, media, true);
    trackTask(function () {
      WEAK_MAP_SET(trackSyncQueued, media, false);
      syncTracks(media);
    });
  }
  function trackListRemove(list, at) {
    var items = WEAK_MAP_GET(numberedStates, list).items, track = items[at], t = WEAK_MAP_GET(trackStates, track), media, i;
    ARRAY_SPLICE(items, at, 1);
    numberedSync(list, items, at);
    media = t.element === null ? undefined : WEAK_REF_DEREF(t.element);
    if (t.list === list) {
      t.list = null;
      t.element = null;
    }
    for (i = 0; i < t.active.length; i++) WEAK_MAP_GET(cueStates, t.active[i]).active = false;
    t.active = nodeArray();
    numberedSync(t.activeList, t.active, 0);
    if (media !== undefined) captionsQueue(media);
    trackTask(function () { EVENT_TARGET_DISPATCH(list, new EVENT_INTERFACES.TrackEvent('removetrack', { __proto__: null, track: track })); });
  }
  // Whether a media element's list holds a showing subtitles or captions track.
  function captionShowing(media) {
    var items = elementTrackItems(media), i, t;
    for (i = 0; items !== null && i < items.length; i++) {
      t = WEAK_MAP_GET(trackStates, items[i]);
      if (t.mode === 'showing' && trackIsCaption(t)) return true;
    }
    return false;
  }
  // Whether it holds a track of a kind that is not disabled.
  function kindEnabled(media, kind) {
    var items = elementTrackItems(media), i, t;
    for (i = 0; items !== null && i < items.length; i++) {
      t = WEAK_MAP_GET(trackStates, items[i]);
      if (t.mode !== 'disabled' && trackKind(t) === kind) return true;
    }
    return false;
  }
  // The tracks that came into a list: a default one is shown (subtitles and captions, when none shows yet) or hidden (the first of
  // the chapters, every metadata one).  After a script has shown a track of the element, a later task shows its first subtitles or
  // captions track when none shows.
  function selectTracks(media, added) {
    var i, track, t, kind;
    for (i = 0; i < added.length; i++) {
      track = added[i];
      t = WEAK_MAP_GET(trackStates, track);
      kind = trackKind(t);
      if (t.mode === 'disabled' && TRACK_HAS(t.source, 'default')) {
        if (trackIsCaption(t)) {
          if (!captionShowing(media)) trackSetMode(track, 'showing');
        } else if (kind === 'chapters') {
          if (!kindEnabled(media, 'chapters')) trackSetMode(track, 'hidden');
        } else if (kind === 'metadata') {
          trackSetMode(track, 'hidden');
        }
      }
      trackLoadSoon(track);
    }
    if (WEAK_MAP_GET(captionsForced, media) === true) trackTask(function () { selectForced(media); });
  }
  function selectForced(media) {
    var items = elementTrackItems(media), i, t;
    if (items === null || captionShowing(media)) return;
    for (i = 0; i < items.length; i++) {
      t = WEAK_MAP_GET(trackStates, items[i]);
      if (t.source === null || !trackIsCaption(t)) continue;
      if (t.mode === 'disabled') trackSetMode(items[i], 'showing');
      return;
    }
  }
  // A script showed a track of a media element's list.
  function trackShown(t) {
    var media = WEAK_REF_DEREF(t.element);
    if (media !== undefined) WEAK_MAP_SET(captionsForced, media, true);
  }
  // Watches a media element's children and its tracks' src.
  function observeTracks(media) {
    var observer;
    if (WEAK_MAP_GET(trackObserved, media) === true || SAFE_MUTATION_OBSERVER === undefined) return;
    WEAK_MAP_SET(trackObserved, media, true);
    observer = new SAFE_MUTATION_OBSERVER(function (records) {
      var i, track;
      for (i = 0; i < records.length; i++) {
        track = WEAK_MAP_GET(elementTracks, MUTATION_RECORD_TARGET(records[i]));
        if (track !== undefined) trackLoadSoon(track);
      }
      syncTracks(media);
    });
    MUTATION_OBSERVER_OBSERVE(observer, media, { __proto__: null, childList: true, attributes: true, attributeFilter: ['src'], subtree: true });
  }
  // The URL a <track>'s src names ('' without one).
  function trackURL(element) {
    var value = TRACK_GET(element, 'src');
    if (value === null || value === '') return '';
    try { return new mediaURL(value, TRACK_BASE(element)).href; } catch (e) { return value; }
  }
  // Reads a track's file in a task, when the track is in a list and not disabled and its URL changed since it was last read.
  function trackLoadSoon(track) {
    var t = WEAK_MAP_GET(trackStates, track);
    if (t.source === null || t.queued || t.element === null || t.mode === 'disabled') return;
    t.queued = true;
    trackTask(function () {
      t.queued = false;
      trackLoad(track);
    });
  }
  function trackLoad(track) {
    var t = WEAK_MAP_GET(trackStates, track), media = t.element === null ? undefined : WEAK_REF_DEREF(t.element), url, serial, cors;
    if (media === undefined || t.mode === 'disabled') return;
    url = trackURL(t.source);
    if (url === t.url) return;
    t.url = url;
    serial = ++t.serial;
    t.ready = TRACK_LOADING;
    trackClearCues(t);
    if (url === '' || !native.mediaPolicy(media, url)) {
      trackLoaded(track, serial, null);
      return;
    }
    cors = TRACK_GET(media, 'crossorigin');
    native.shared.trackFetch(url, cors === null ? 'same-origin' : 'cors',
      cors !== null && STRING_TO_LOWER_CASE(cors) === 'use-credentials' ? 'include' : 'same-origin',
      function (text, reached) {
        if (text !== null && reached !== url && !native.mediaPolicy(media, reached)) text = null;
        trackLoaded(track, serial, text);
      });
  }
  function trackClearCues(t) {
    var i, c;
    for (i = 0; i < t.cues.length; i++) {
      c = WEAK_MAP_GET(cueStates, t.cues[i]);
      c.track = null;
      c.active = false;
    }
    t.cues = nodeArray();
    t.active = nodeArray();
    numberedSync(t.cueList, t.cues, 0);
    numberedSync(t.activeList, t.active, 0);
    trackChanged(t);
  }
  // The end of a read (null text: it failed): the cues are all there when the element hears load.
  function trackLoaded(track, serial, text) {
    var t = WEAK_MAP_GET(trackStates, track), read, i, cue, c, from;
    if (serial !== t.serial) return;
    read = text === null ? null : vttParse(text);
    if (read === null) {
      t.ready = TRACK_ERROR;
      EVENT_TARGET_DISPATCH(t.source, new mediaEvent('error'));
      return;
    }
    for (i = 0; i < read.length; i++) {
      from = read[i];
      cue = new VTTCue(from.start, from.end, from.text);
      c = WEAK_MAP_GET(cueStates, cue);
      c.id = from.id;
      c.vertical = from.vertical;
      c.snap = from.snap;
      c.line = from.line;
      c.position = from.position;
      c.size = from.size;
      c.align = from.align;
      c.track = track;
      c.seq = ++cueSequence;
      trackInsertCue(t, cue, c);
    }
    t.ready = TRACK_LOADED;
    trackChanged(t);
    EVENT_TARGET_DISPATCH(t.source, new mediaEvent('load'));
  }
  (function () {
    var C = g.HTMLTrackElement, P = C.prototype, names = ['NONE', 'LOADING', 'LOADED', 'ERROR'], i;
    // The element of a member's receiver (a TypeError for anything else).
    function receiver(value) {
      var track = false;
      try { track = isTrackElement(value); } catch (e) { }
      if (!track) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return value;
    }
    function reflect(name) {
      mediaAccessor(P, name,
        function () { return TRACK_GET(receiver(this), name) || ''; },
        function (value) { TRACK_SET(receiver(this), name, `${value}`); });
    }
    for (i = 0; i < names.length; i++) {
      OBJECT_DEFINE_PROPERTY(C, names[i], { __proto__: null, value: i, writable: false, enumerable: true, configurable: false });
      OBJECT_DEFINE_PROPERTY(P, names[i], { __proto__: null, value: i, writable: false, enumerable: true, configurable: false });
    }
    mediaAccessor(P, 'kind',
      function () { return trackElementKind(receiver(this)); },
      function (value) { TRACK_SET(receiver(this), 'kind', `${value}`); });
    mediaAccessor(P, 'src',
      function () {
        var element = receiver(this);
        return TRACK_GET(element, 'src') === '' ? TRACK_BASE(element) : trackURL(element);
      },
      function (value) { TRACK_SET(receiver(this), 'src', TRACK_WELL_FORMED(`${value}`)); });
    reflect('srclang');
    reflect('label');
    mediaAccessor(P, 'default',
      function () { return TRACK_HAS(receiver(this), 'default'); },
      function (value) { if (value) TRACK_SET(receiver(this), 'default', ''); else TRACK_UNSET(receiver(this), 'default'); });
    mediaAccessor(P, 'readyState', function () { return WEAK_MAP_GET(trackStates, elementTrack(receiver(this))).ready; });
    mediaAccessor(P, 'track', function () { return elementTrack(receiver(this)); });
  })();
  // ---- A VTTCue's text (WebVTT's cue text): read into marks, then into the nodes of the page's document.
  var CUE_DOCUMENT = g.document;
  var CUE_CREATE_FRAGMENT = UNCURRY(g.Document.prototype.createDocumentFragment), CUE_CREATE_TEXT = UNCURRY(g.Document.prototype.createTextNode),
      CUE_CREATE_PI = UNCURRY(g.Document.prototype.createProcessingInstruction), CUE_APPEND = UNCURRY(g.Node.prototype.appendChild),
      CUE_SET_ATTRIBUTE = UNCURRY(g.Element.prototype.setAttribute);
  var CUE_BODY = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Document.prototype, 'body').get),
      CUE_TEXT_CONTENT = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Node.prototype, 'textContent').get);
  // A character reference as HTML reads it in text (a name the table does not have stays as it is written).
  function cueReference(written) {
    var made;
    if (written === '&') return written;
    made = native.parseDocument('<body>x' + written, 'text/html', false);
    return STRING_SLICE(CUE_TEXT_CONTENT(CUE_BODY(made)), 1);
  }
  function cueSpace(ch) { return ch === ' ' || ch === '\t' || ch === '\n' || ch === '\f'; }
  // A WebVTT time (mm:ss.ttt, or h:mm:ss.ttt) as seconds, or null.
  function cueTime(text) {
    var m = REGEXP_EXEC(/^(\d+):(\d\d)(?::(\d\d))?\.(\d{3})$/, text), hours = 0, minutes, seconds;
    if (m === null) return null;
    if (m[3] === undefined) {
      if (m[1].length !== 2 || +m[1] > 59) return null;
      minutes = +m[1];
      seconds = +m[2];
    } else {
      hours = +m[1];
      minutes = +m[2];
      seconds = +m[3];
    }
    if (minutes > 59 || seconds > 59) return null;
    return hours * 3600 + minutes * 60 + seconds + +m[4] / 1000;
  }
  function cueTimeText(seconds) {
    var ms = MATH_ROUND(seconds * 1000), hours = (ms - ms % 3600000) / 3600000, rest = ms % 3600000;
    function two(n) { return n < 10 ? '0' + n : '' + n; }
    return two(hours) + ':' + two((rest - rest % 60000) / 60000) + ':' + two((rest % 60000 - rest % 1000) / 1000) + '.' + STRING_SLICE('00' + rest % 1000, -3);
  }
  // The marks of a cue's text: { kind: 'text', text }, { kind: 'open', name, classes, annotation }, { kind: 'close', name } and
  // { kind: 'time', seconds }.
  function cueParse(source) {
    var marks = nodeArray(), at = 0, text = '', length = source.length, ch, written;
    function flush() {
      if (text !== '') marks[marks.length] = { kind: 'text', text: text };
      text = '';
    }
    function reference() {
      written = REGEXP_EXEC(/^&#?[a-zA-Z0-9]*;?/, STRING_SLICE(source, at))[0];
      at += written.length;
      return cueReference(written);
    }
    while (at < length) {
      ch = source[at];
      if (ch === '&') text += reference();
      else if (ch === '<') {
        flush();
        at++;
        cueTag();
      } else {
        text += ch;
        at++;
      }
    }
    flush();
    return marks;
    // One tag, from after its '<' to after its '>' (or the end of the text).
    function cueTag() {
      var name = '', classes = nodeArray(), annotation = '', word = '', seconds;
      if (source[at] === '/') {
        at++;
        while (at < length && source[at] !== '>') name += source[at++];
        at++;
        marks[marks.length] = { kind: 'close', name: name };
        return;
      }
      if (at < length && source[at] >= '0' && source[at] <= '9') {
        while (at < length && source[at] !== '>') word += source[at++];
        at++;
        seconds = cueTime(word);
        if (seconds !== null) marks[marks.length] = { kind: 'time', seconds: seconds };
        return;
      }
      while (at < length && source[at] !== '>' && source[at] !== '.' && !cueSpace(source[at])) name += source[at++];
      while (at < length && source[at] === '.') {
        word = '';
        at++;
        while (at < length && source[at] !== '>' && source[at] !== '.' && !cueSpace(source[at])) word += source[at++];
        if (word !== '') classes[classes.length] = word;
      }
      if (at < length && cueSpace(source[at])) {
        at++;
        while (at < length && source[at] !== '>') {
          if (source[at] === '&') annotation += reference();
          else annotation += source[at++];
        }
      }
      at++;
      marks[marks.length] = { kind: 'open', name: name, classes: classes, annotation: annotation };
    }
  }
  // The nodes of a cue's text: the tags of WebVTT make elements, others are dropped with their words kept.
  function cueFragment(source) {
    var marks = cueParse(source), fragment = CUE_CREATE_FRAGMENT(CUE_DOCUMENT), open = nodeArray(), current = fragment, i, mark, name, node, top;
    for (i = 0; i < marks.length; i++) {
      mark = marks[i];
      top = open.length === 0 ? '' : open[open.length - 1].name;
      if (mark.kind === 'text') CUE_APPEND(current, CUE_CREATE_TEXT(CUE_DOCUMENT, mark.text));
      else if (mark.kind === 'time') CUE_APPEND(current, CUE_CREATE_PI(CUE_DOCUMENT, 'timestamp', cueTimeText(mark.seconds)));
      else if (mark.kind === 'open') {
        name = mark.name;
        if (name !== 'b' && name !== 'i' && name !== 'u' && name !== 'ruby' && !(name === 'rt' && top === 'ruby') && name !== 'c' && name !== 'v' && name !== 'lang') continue;
        node = NATIVE_CREATE_ELEMENT(CUE_DOCUMENT, name === 'c' || name === 'v' || name === 'lang' ? 'span' : name);
        if (name === 'v') CUE_SET_ATTRIBUTE(node, 'title', mark.annotation);
        if (name === 'lang') CUE_SET_ATTRIBUTE(node, 'lang', mark.annotation);
        if (mark.classes.length !== 0) CUE_SET_ATTRIBUTE(node, 'class', ARRAY_JOIN(mark.classes, ' '));
        CUE_APPEND(current, node);
        open[open.length] = { name: name, parent: current };
        current = node;
      } else {
        // </ruby> closes the <rt> left open inside it as well.
        if (mark.name === 'ruby' && top === 'rt') {
          current = open[open.length - 1].parent;
          open.length--;
          top = 'ruby';
        }
        if (open.length !== 0 && mark.name === top) {
          current = open[open.length - 1].parent;
          open.length--;
        }
      }
    }
    return fragment;
  }
