// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // Captured HTMLDialogElement.prototype.close for dialog form submission (set by dialog.js).
  var SUBMIT_DIALOG_CLOSE = null;
  // Makes the NavigationActivation a pageswap tells of (view-transitions.js).
  var PAGE_SWAP_ACTIVATION = null;

  // ---- Session history: History, Location's navigation and the Navigation API
  // (https://html.spec.whatwg.org/multipage/nav-history-apis.html).  Every entry is of this document: a navigation to
  // another document fires its navigate event and, unless a listener intercepts it, is not carried out here.
  if (typeof document !== 'undefined' && g.location && !g.navigation) (function () {
    var LocationProto = Object.getPrototypeOf(g.location);
    var hrefGetter = Object.getOwnPropertyDescriptor(LocationProto, 'href').get;
    function docURL() { return REFLECT_APPLY(hrefGetter, g.location, []); }
    function noFrag(u) { var i = u.indexOf('#'); return i < 0 ? u : u.slice(0, i); }
    function frag(u) { var i = u.indexOf('#'); return i < 0 ? null : u.slice(i + 1); }
    // A fragment directive is what follows the first ":~:" of a URL's fragment (https://wicg.github.io/scroll-to-text-fragment/).  It
    // is no part of the URL a script or a document sees: it goes with the history entry.  Gives [the URL without it, the directive, or
    // null when there is none or it is empty].
    function takeDirective(url) {
      var hash = STRING_INDEX_OF(url, '#'), mark;
      if (hash < 0) return [url, null];
      mark = STRING_INDEX_OF(url, ':~:', hash + 1);
      if (mark < 0) return [url, null];
      return [STRING_SLICE(url, 0, mark), mark + 3 < url.length ? STRING_SLICE(url, mark + 3) : null];
    }
    // The URL with a directive put back, for the request that leaves this document.
    function withDirective(url, directive) { return url + (STRING_INDEX_OF(url, '#') < 0 ? '#' : '') + ':~:' + directive; }
    // The errors the browser makes (not a script's) are told apart for navigateerror's filename.
    var browserErrors = new WeakSet();
    function domError(name, message) { var e = new DOMException(message, name); browserErrors.add(e); return e; }
    function abortError() { return domError('AbortError', 'The navigation was aborted.'); }
    // A serialized state is { v: copy } (null is no state); each read is a fresh copy.  The copies are made by the window's
    // own cloner, whatever a page puts in structuredClone's place; who heads the refusal of what cannot be stored.
    function serialize(v, who) { return { v: native.storedCloner()(v, who) }; }
    function deserialize(s) { return s ? native.storedCloner()(s.v) : undefined; }
    function uuid() {
      if (g.crypto && typeof g.crypto.randomUUID === 'function') return g.crypto.randomUUID();
      return 'xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx'.replace(/[xy]/g, function (c) {
        var r = Math.random() * 16 | 0;
        return (c === 'x' ? r : (r & 3 | 8)).toString(16);
      });
    }
    function deferred() {
      var d = {};
      d.promise = new SAFE_PROMISE(function (resolve, reject) { d.resolve = resolve; d.reject = reject; });
      return d;
    }
    function markHandled(p) { PROMISE_THEN(p, undefined, function () {}); return p; }
    function baseURL() {
      var b = document.querySelector('base[href]'), p;
      // The initial about:blank document of a frame takes the base URL of its creator, the frame's parent.
      if (!b && docURL() === 'about:blank' && native.frameElement() && (p = WINDOW_PARENT(g)) && p !== g) {
        try { p = p.document.baseURI; } catch (e) { p = null; }
        if (p) return p;
      }
      return document.baseURI;
    }
    // URLs are parsed by the native parser (a page may replace URL's getters): its parts are href, origin, protocol,
    // username, password, host, hostname, port, pathname, search and hash.
    function resolveURL(u) { var r = parseURL(SAFE_STRING(u), SAFE_STRING(baseURL())); return r ? r[0] : null; }
    // A URL Location's setters and methods are given is read against the base of the window whose script set it, which
    // need not be this one.
    function navigatorURL(u) {
      var b = native.navigatorBase(), r;
      if (b === null) return resolveURL(u);
      r = parseURL(SAFE_STRING(u), SAFE_STRING(b));
      return r ? r[0] : null;
    }
    // Whether the document's URL can become u without loading another document: the same origin and credentials, and
    // besides http and https the same path (file) or the same path and query (any other scheme).
    function canRewrite(u) { return rewritable(u, docURL()); }
    function rewritable(u, d) {
      var a = parseURL(SAFE_STRING(u)), b = parseURL(SAFE_STRING(d));
      if (!a || !b) return false;
      if (a[2] !== b[2] || a[3] !== b[3] || a[4] !== b[4] || a[5] !== b[5]) return false;
      if (a[2] === 'http:' || a[2] === 'https:') return true;
      if (a[2] === 'file:') return a[8] === b[8];
      return a[8] === b[8] && a[9] === b[9];
    }
    function enumValue(v, values, what) {
      v = String(v);
      if (values.indexOf(v) < 0) throw new TypeError("The provided value '" + v + "' is not a valid enum value of type " + what + '.');
      return v;
    }
    function dictionary(o, what) {
      if (o === undefined || o === null) return {};
      if (typeof o !== 'object' && typeof o !== 'function') throw new TypeError("The provided value is not of type '" + what + "'.");
      return o;
    }
    // The handlers of the objects' on<type> attributes: object -> (type -> { f: the function, t: native.incumbent() of the script that
    // set it, l: the listener }). They are kept here, out of the page's reach, with the token.
    var HANDLER_TABLES = new SAFE_WEAK_MAP();
    // An event handler IDL attribute (onnavigate and the like) over one listener.
    function handlerAttribute(proto, type) {
      OBJECT_DEFINE_PROPERTY(proto, 'on' + type, { __proto__: null,
        get: function () { var all = WEAK_MAP_GET(HANDLER_TABLES, this), h = all && all[type]; return h ? h.f : null; },
        set: function (v) {
          var self = this, h, all = WEAK_MAP_GET(HANDLER_TABLES, this);
          if (!all) { all = OBJECT_CREATE(null); WEAK_MAP_SET(HANDLER_TABLES, this, all); }
          h = all[type];
          if (typeof v !== 'function' && (typeof v !== 'object' || v === null)) v = null;
          if (v === null) {
            if (h) { EVENT_TARGET_REMOVE(this, type, h.l); delete all[type]; }
            return;
          }
          if (h) { h.f = v; h.t = native.incumbent(); return; }
          h = { f: v, t: native.incumbent(), l: null };
          h.l = function (e) {
            if (typeof h.f !== 'function') return;
            if (native.callAs(h.t, h.f, self, e) === false) e.preventDefault();
          };
          all[type] = h;
          EVENT_TARGET_ADD(this, type, h.l);
          if (this === navigation) keepForReuse();
        },
        configurable: true, enumerable: true
      });
    }

    // Whether this window is a frame's (an iframe element of its own agent's, or one a frame of another agent shows it in: its
    // history comes with the frame once it is attached, adoptRemote), and whether it is one of another agent.
    var framed = native.frameElement() !== null, remoteFrame = false;
    // The session history entries of this document, oldest first, and the current one.
    var entries = [];
    var current = 0;
    var classicState = null;
    // The document an entry belongs to: the entries of the documents that came before this one in its frame are carried over to it.
    var docId = uuid();
    var session = null;
    // An entry of a frame has the handle its frame's history knows it by (0 in a top-level window, whose history is the program's).
    // rewritten: made by pushState(), replaceState() or an intercepted navigation (or from such an entry by a fragment one), so not
    // by the request that brought the document.
    function makeEntry(url, navState, classic, from) {
      return { url: url, key: uuid(), id: uuid(), navState: navState, classic: classic, scroll: null,
        scrollMode: from ? from.scrollMode : 'auto', nhe: null, docId: docId, noRef: false, origin: 'null', h: native.historyHandle(), hidden: false,
        rewritten: false, dir: null };
    }
    // The directive state of an entry is { value: string or null }, which entries share while pushState() and replaceState() change
    // no more than the fragment; a fragment navigation goes to another place of the document and has a state of its own.  A
    // value is a directive that may be marked: one a navigation was not allowed to use is kept as null.  An entry with none
    // (dir null) has the state the document came with, read when first asked for (the window is given it after this prelude
    // runs); a kept entry of the document's brings the one it was saved with.  shownDir is the state the document last took a
    // directive from (null: the one it came with).
    var arrivedDir = null, keptDirective = null, shownDir = null;
    function arrivedState() {
      var value;
      if (arrivedDir === null) {
        value = native.takeTextDirective();
        arrivedDir = { __proto__: null, value: value !== null ? value : keptDirective };
      }
      return arrivedDir;
    }
    function dirOf(e) { if (e.dir === null) e.dir = arrivedState(); return e.dir; }
    // An entry of another state than the one the document shows puts its directive to the document (null takes the marks away;
    // waiting says to leave a directive the document has still to be given).
    function applyDirective(entry, allowed, waiting) {
      var state = dirOf(entry);
      if (shownDir === null) shownDir = arrivedState();
      if (state === shownDir) return;
      shownDir = state;
      native.setTextDirective(state.value, allowed, waiting === true);
    }
    // The origin of this document ("null" for an opaque one and for a local file; it is not known yet while this runs).  An entry
    // of another document keeps the origin of that document, which wrote it in the entries it handed over.
    function ownOrigin() { return SAFE_STRING(native.origin()); }
    // What the Navigation API shows of the session history: the current entry and the entries next to it, either way, of
    // this document's origin; an entry of another origin, and those beyond it, are kept only for History and its traversals.
    function shown(e, own) { return !e.hidden && (e.docId === docId || (own !== 'null' && e.origin === own)); }
    function shownRange() {
      var lo = current, hi = current, own = ownOrigin();
      while (lo > 0 && shown(entries[lo - 1], own)) lo--;
      while (hi < entries.length - 1 && shown(entries[hi + 1], own)) hi++;
      return [lo, hi];
    }
    // The records of the entries are this document's own: a method of Array.prototype, or a setter a page puts on one of its
    // indexes, must not be handed one.  An element is added by defining it, and an entry is looked for by index.
    function listAdd(a, v) { OBJECT_DEFINE_PROPERTY(a, a.length, { __proto__: null, value: v, writable: true, enumerable: true, configurable: true }); }
    function entryIndex(e) { var i; for (i = 0; i < entries.length; i++) if (entries[i] === e) return i; return -1; }
    function apiIndex(e) { var i = entryIndex(e), r = shownRange(); return i < r[0] || i > r[1] ? -1 : i - r[0]; }
    function findShown(key) { var e = findEntry(key); return e && apiIndex(e) >= 0 ? e : null; }
    // The first entry follows the document's URL until it is left (the URL is set after this runs).
    var loadedURL = null;
    function urlOf(entry) { return entry.url === null ? docURL() : entry.url; }
    function leave(entry) {
      if (entry.url === null) { entry.url = docURL(); loadedURL = entry.url; }
      saveScroll(entry);
    }
    // The entries of a document whose policy keeps its URL from the requests it makes hide it from the documents after it.
    function censorEntries() {
      var hides = native.hidesURL(), i;
      for (i = 0; i < entries.length; i++) if (entries[i].docId === docId) entries[i].noRef = hides;
    }
    function findHandle(h) {
      for (var i = 0; i < entries.length; i++) if (entries[i].h === h) return entries[i];
      return null;
    }
    function findEntry(key) {
      for (var i = 0; i < entries.length; i++) if (entries[i].key === key) return entries[i];
      return null;
    }

    // An entry object's record is in a private field, which a page can neither read nor write.
    var entryOf;
    class NavigationHistoryEntry extends EventTarget {
      #e;
      constructor(key = undefined, entry) {
        if (key !== KEY) throw new TypeError('Illegal constructor');
        super();
        this.#e = entry;
      }
      // The url of an entry of a document that was left under a no-referrer or origin policy is hidden from the documents after it.
      get url() { var e = this.#e; return !active() ? '' : e.noRef && e.docId !== docId ? null : urlOf(e); }
      get key() { var e = this.#e; return active() ? e.key : ''; }
      get id() { var e = this.#e; return active() ? e.id : ''; }
      get index() { var e = this.#e; return active() ? apiIndex(e) : -1; }
      get sameDocument() { var e = this.#e; return active() && e.docId === docId; }
      getState() { return deserialize(this.#e.navState); }
      static { entryOf = function (h) { return h.#e; }; }
    }
    handlerAttribute(NavigationHistoryEntry.prototype, 'dispose');
    tag(NavigationHistoryEntry, 'NavigationHistoryEntry');
    function nhe(entry) {
      if (!entry.nhe) entry.nhe = new NavigationHistoryEntry(KEY, entry);
      return entry.nhe;
    }

    class NavigationDestination {
      constructor(key = undefined, d) {
        if (key !== KEY) throw new TypeError('Illegal constructor');
        BRAND_PLATFORM(this, 'NavigationDestination');
        hidden(this, '_d', d);
      }
      get url() { return this._d.url; }
      get key() { return this._d.entry && active() ? this._d.entry.key : ''; }
      get id() { return this._d.entry && active() ? this._d.entry.id : ''; }
      get index() { return active() && this._d.entry ? apiIndex(this._d.entry) : -1; }
      get sameDocument() { return this._d.sameDocument; }
      getState() { return deserialize(this._d.navState); }
    }
    tag(NavigationDestination, 'NavigationDestination');

    class NavigationTransition {
      constructor(key = undefined, type, from, to) {
        if (key !== KEY) throw new TypeError('Illegal constructor');
        BRAND_PLATFORM(this, 'NavigationTransition');
        hidden(this, '_type', type);
        hidden(this, '_from', from);
        hidden(this, '_to', to);
        hidden(this, '_c', deferred());
        hidden(this, '_f', deferred());
        markHandled(this._c.promise);
        markHandled(this._f.promise);
      }
      get navigationType() { return this._type; }
      get from() { return this._from; }
      get to() { return this._to; }
      get committed() { return this._c.promise; }
      get finished() { return this._f.promise; }
    }
    tag(NavigationTransition, 'NavigationTransition');

    class NavigationActivation {
      constructor(key = undefined, from, entry, type) {
        if (key !== KEY) throw new TypeError('Illegal constructor');
        BRAND_PLATFORM(this, 'NavigationActivation');
        hidden(this, '_from', from);
        hidden(this, '_entry', entry);
        hidden(this, '_type', type);
      }
      get from() { return this._from; }
      get entry() { return this._entry; }
      get navigationType() { return this._type; }
    }
    tag(NavigationActivation, 'NavigationActivation');

    var TYPES = ['push', 'replace', 'reload', 'traverse'];
    // A navigate event's init and, for one the browser fired, its navigation's state are in private fields.
    var navOf, setNav, changeEvent;
    class NavigateEvent extends Event {
      #i;
      #n = null;
      static {
        navOf = function (event) { return event.#n; };
        setNav = function (event, n) { event.#n = n; };
        // What a redirect changes of what the event says of its navigation; undefined leaves a member as it is.
        changeEvent = function (event, navigationType, info) {
          if (navigationType !== undefined) event.#i.navigationType = navigationType;
          if (info !== undefined) event.#i.info = info;
        };
      }
      constructor(type, init) {
        if (arguments.length < 2) throw new TypeError("Failed to construct 'NavigateEvent': 2 arguments required.");
        init = dictionary(init, 'NavigateEventInit');
        if (!(init.destination instanceof NavigationDestination)) {
          throw new TypeError("Failed to construct 'NavigateEvent': required member destination is not a NavigationDestination.");
        }
        if (!IS_SIGNAL(init.signal)) throw new TypeError("Failed to construct 'NavigateEvent': required member signal is not an AbortSignal.");
        super(type, init);
        this.#i = {
          navigationType: init.navigationType === undefined ? 'push' : enumValue(init.navigationType, TYPES, 'NavigationType'),
          destination: init.destination,
          canIntercept: !!init.canIntercept,
          userInitiated: !!init.userInitiated,
          hashChange: !!init.hashChange,
          signal: init.signal,
          formData: init.formData === undefined ? null : init.formData,
          downloadRequest: init.downloadRequest === undefined || init.downloadRequest === null ? null : String(init.downloadRequest),
          info: init.info,
          hasUAVisualTransition: !!init.hasUAVisualTransition,
          sourceElement: init.sourceElement === undefined ? null : init.sourceElement
        };
      }
      get navigationType() { return this.#i.navigationType; }
      get destination() { return this.#i.destination; }
      get canIntercept() { return this.#i.canIntercept; }
      get userInitiated() { return this.#i.userInitiated; }
      get hashChange() { return this.#i.hashChange; }
      get signal() { return this.#i.signal; }
      get formData() { return this.#i.formData; }
      get downloadRequest() { return this.#i.downloadRequest; }
      get info() { return this.#i.info; }
      get hasUAVisualTransition() { return this.#i.hasUAVisualTransition; }
      get sourceElement() { return this.#i.sourceElement; }
      intercept(options = undefined) {
        var n = this.#n, handler, precommitHandler, focusReset, scroll;
        options = dictionary(options, 'NavigationInterceptOptions');
        handler = options.handler;
        if (handler !== undefined && typeof handler !== 'function') throw new TypeError("Failed to execute 'intercept' on 'NavigateEvent': The handler is not a function.");
        precommitHandler = options.precommitHandler;
        if (precommitHandler !== undefined && typeof precommitHandler !== 'function')
          throw new TypeError("Failed to execute 'intercept' on 'NavigateEvent': The precommitHandler is not a function.");
        focusReset = options.focusReset === undefined ? undefined : enumValue(options.focusReset, ['after-transition', 'manual'], 'NavigationFocusReset');
        scroll = options.scroll === undefined ? undefined : enumValue(options.scroll, ['after-transition', 'manual'], 'NavigationScrollBehavior');
        sharedChecks(this, 'intercept');
        if (!this.#i.canIntercept) throw domError('SecurityError', "Failed to execute 'intercept' on 'NavigateEvent': The navigation cannot be intercepted.");
        if (!n.dispatching) throw domError('InvalidStateError', "Failed to execute 'intercept' on 'NavigateEvent': intercept() may only be called while the navigate event is being dispatched.");
        // A navigation that cannot be canceled cannot be held back before it commits.
        if (precommitHandler !== undefined) {
          if (!n.cancelable) throw domError('InvalidStateError', "Failed to execute 'intercept' on 'NavigateEvent': precommitHandler may only be given to a cancelable event.");
          listAdd(n.precommit, precommitHandler);
        }
        n.state = 'intercepted';
        if (handler !== undefined) listAdd(n.handlers, handler);
        if (focusReset !== undefined) n.focusReset = focusReset;
        if (scroll !== undefined) n.scroll = scroll;
      }
      scroll() {
        sharedChecks(this, 'scroll');
        if (this.#n.state !== 'committed') throw domError('InvalidStateError', "Failed to execute 'scroll' on 'NavigateEvent': scroll() may only be called after the navigation commits and before it finishes or scrolls.");
        processScroll(this);
      }
    }
    tag(NavigateEvent, 'NavigateEvent');
    function sharedChecks(event, method) {
      var n = navOf(event);
      if (!n) throw domError('SecurityError', "Failed to execute '" + method + "' on 'NavigateEvent': The event was not fired by the browser.");
      if (!active()) throw domError('InvalidStateError', "Failed to execute '" + method + "' on 'NavigateEvent': The document is not fully active.");
      if (event.defaultPrevented || n.canceled) throw domError('InvalidStateError', "Failed to execute '" + method + "' on 'NavigateEvent': The event was canceled.");
    }

    // redirect() and addHandler() work only until their navigation commits.
    function precommitChecks(event, method) {
      sharedChecks(event, method);
      if (navOf(event).state !== 'intercepted')
        throw domError('InvalidStateError', "Failed to execute '" + method + "' on 'NavigationPrecommitController': The navigation has committed.");
    }

    // What a precommitHandler is given: it changes the navigation before it commits.
    class NavigationPrecommitController {
      #event;
      constructor(key = undefined, event) {
        if (key !== KEY) throw new TypeError('Illegal constructor');
        BRAND_PLATFORM(this, 'NavigationPrecommitController');
        this.#event = event;
      }
      // Sends a push or replace navigation to another URL of the document's, with another type, state or info.
      redirect(url, options = undefined) {
        var event = this.#event, n, history, info, state, u;
        if (arguments.length < 1) throw new TypeError("Failed to execute 'redirect' on 'NavigationPrecommitController': 1 argument required.");
        precommitChecks(event, 'redirect');
        n = navOf(event);
        if (n.type !== 'push' && n.type !== 'replace')
          throw domError('InvalidStateError', "Failed to execute 'redirect' on 'NavigationPrecommitController': Only a push or replace navigation can be redirected.");
        options = dictionary(options, 'NavigationNavigateOptions');
        history = options.history === undefined ? 'auto' : enumValue(options.history, ['auto', 'push', 'replace'], 'NavigationHistoryBehavior');
        info = options.info;
        state = options.state;
        u = resolveURL(url);
        if (u === null) throw domError('SyntaxError', "Failed to execute 'redirect' on 'NavigationPrecommitController': Invalid URL '" + String(url) + "'.");
        if (!canRewrite(u)) throw domError('SecurityError', "Failed to execute 'redirect' on 'NavigationPrecommitController': The document cannot be given the URL '" + u + "'.");
        u = takeDirective(u);
        // A state that cannot be copied is refused before anything changes.
        if (state !== undefined) state = serialize(state, "Failed to execute 'redirect' on 'NavigationPrecommitController': ");
        if (history !== 'auto') n.type = history;
        changeEvent(event, history === 'auto' ? undefined : history, info);
        if (state !== undefined) {
          n.navState = state;
          n.destination.navState = state;
          if (n.tracker) n.tracker.navState = state;
        }
        n.url = u[0];
        n.directive = u[1];
        n.destination.url = u[0];
      }
      // Adds a handler to run once the navigation has committed, after those intercept() was given.
      addHandler(handler) {
        if (arguments.length < 1) throw new TypeError("Failed to execute 'addHandler' on 'NavigationPrecommitController': 1 argument required.");
        precommitChecks(this.#event, 'addHandler');
        if (typeof handler !== 'function') throw new TypeError("Failed to execute 'addHandler' on 'NavigationPrecommitController': The handler is not a function.");
        listAdd(navOf(this.#event).handlers, handler);
      }
    }
    tag(NavigationPrecommitController, 'NavigationPrecommitController');

    class NavigationCurrentEntryChangeEvent extends Event {
      constructor(type, init) {
        if (arguments.length < 2) throw new TypeError("Failed to construct 'NavigationCurrentEntryChangeEvent': 2 arguments required.");
        init = dictionary(init, 'NavigationCurrentEntryChangeEventInit');
        if (!(init.from instanceof NavigationHistoryEntry)) {
          throw new TypeError("Failed to construct 'NavigationCurrentEntryChangeEvent': required member from is not a NavigationHistoryEntry.");
        }
        super(type, init);
        hidden(this, '_type', init.navigationType === undefined || init.navigationType === null ? null : enumValue(init.navigationType, TYPES, 'NavigationType'));
        hidden(this, '_from', init.from);
      }
      get navigationType() { return this._type; }
      get from() { return this._from; }
    }
    tag(NavigationCurrentEntryChangeEvent, 'NavigationCurrentEntryChangeEvent');

    // The navigation API's state: the navigate event under way, the transition, and the method trackers whose
    // promises navigate(), reload(), traverseTo(), back() and forward() return.
    var ongoingEvent = null;
    var ongoingTracker = null;
    var upcomingTracker = null;
    var upcomingTraverse = new SAFE_MAP();
    var MAP_FOR_EACH = UNCURRY(Map.prototype.forEach), MAP_CLEAR = UNCURRY(Map.prototype.clear);
    var transition = null;
    // Runs the handlers of the intercepted navigation that is committing, once its current entry has changed.
    var pendingHandlers = null;
    var focusChanged = false;
    var suppressScroll = false;
    function makeTracker(info, navState, key) {
      var t = { committed: deferred(), finished: deferred(), info: info, navState: navState, key: key, entry: null };
      markHandled(t.finished.promise);
      return t;
    }
    function trackerResult(t) { return { committed: t.committed.promise, finished: t.finished.promise }; }
    function earlyError(e) { return { committed: PROMISE_REJECT(e), finished: PROMISE_REJECT(e) }; }
    function cleanUp(t) {
      if (ongoingTracker === t) ongoingTracker = null;
      else if (t.key !== null && MAP_GET(upcomingTraverse, t.key) === t) MAP_DELETE(upcomingTraverse, t.key);
    }
    function notifyCommitted(t, entry) {
      t.entry = entry;
      if (t.key === null && t.navState !== null) entryOf(entry).navState = t.navState;
      t.committed.resolve(entry);
    }
    function resolveFinished(t) { t.committed.resolve(t.entry); t.finished.resolve(t.entry); cleanUp(t); }
    function rejectFinished(t, e) { t.committed.reject(e); t.finished.reject(e); cleanUp(t); }
    function errorMessage(e) {
      try { if (e instanceof Error) return 'Uncaught ' + String(e); } catch (x) { /* none */ }
      return '';
    }
    // The events the browser fires are trusted.  A browser error is the document's; a script error's script is not
    // known, so the document as it was loaded stands for it, at line 1 column 1 (the engine keeps no position for an Error).
    function fire(target, event, type) { return native.fire(target, event, type); }
    // A browser error that a script's own call raised (window.stop(), the removal of a frame) has that script's place.
    function fireError(e) {
      var caller, filename = loadedURL === null ? docURL() : loadedURL;
      if (browserErrors.has(e)) {
        caller = native.callerURL();
        filename = caller !== undefined && native.ownsURL(caller) ? caller : docURL();
      }
      fire(navigation, new EVENT_INTERFACES.ErrorEvent('navigateerror', { __proto__: null, error: e, message: errorMessage(e), filename: filename, lineno: 1, colno: 1 }), 'navigateerror');
    }

    // Aborts the navigate event under way (a new navigation, window.stop(), a canceled event).
    function abortOngoing(e) {
      var event = ongoingEvent, n = navOf(event);
      focusChanged = false;
      suppressScroll = false;
      if (e === undefined) e = abortError();
      if (n.dispatching) { n.canceled = true; if (event.cancelable) event.preventDefault(); }
      n.controller.abort(e);
      ongoingEvent = null;
      fireError(e);
      if (ongoingTracker) rejectFinished(ongoingTracker, e);
      if (transition) {
        transition._c.reject(e);
        transition._f.reject(e);
        transition = null;
      }
    }

    // Aborts the navigations under way until none is left, as a new navigation does.  What is told of an abort may start
    // another one, which is aborted as well; a page that does so every time would never let this end, so past
    // ABORT_ROUNDS_MAX aborts (counted over the loops one inside another) what is started meanwhile is refused.
    var ABORT_ROUNDS_MAX = 32;
    var abortLoops = 0, abortRounds = 0, refusingNavigations = false;
    function abortAll() {
      abortLoops++;
      try {
        while (ongoingEvent) {
          if (++abortRounds > ABORT_ROUNDS_MAX) refusingNavigations = true;
          abortOngoing();
        }
      } finally {
        if (--abortLoops === 0) {
          abortRounds = 0;
          refusingNavigations = false;
        }
      }
    }

    // Scrolling: an entry keeps where the page was scrolled when it was left, and a fragment navigation scrolls to its target.
    // One left where its fragment had put it goes back to the fragment, wherever that is by then.
    function saveScroll(entry) {
      var f = frag(urlOf(entry)), target = f ? document.querySelector(':target') : null, box, name;
      entry.scroll = [SCROLL_X(g), SCROLL_Y(g)];
      entry.atTarget = false;
      if (!target) return;
      // The target may still be an earlier entry's: pushState changes the fragment alone.
      try { name = decodeURIComponent(f); } catch (e) { name = f; }
      if (target.id !== name && target.getAttribute('name') !== name) return;
      box = native.nodeRect(target);
      entry.atTarget = !!box && Math.abs(box[1]) < 1;
    }
    function restoreScroll(entry) {
      if (entry.atTarget && native.scrollToFragment(frag(entry.url))) return;
      if (entry.scroll) g.scrollTo(entry.scroll[0], entry.scroll[1]);
    }
    function scrollToFragment(url, toTop) {
      var f = frag(url), name;
      if (f === null) { if (toTop) g.scrollTo(0, 0); return; }
      if (native.scrollToFragment(f)) return;
      try { name = decodeURIComponent(f); } catch (e) { name = f; }
      if (toTop || f === '' || name.toLowerCase() === 'top') g.scrollTo(0, 0);
    }
    function processScroll(event) {
      var n = navOf(event);
      n.state = 'scrolled';
      if (n.type === 'traverse') restoreScroll(entries[current]);
      else scrollToFragment(docURL(), true);
    }

    // Focus: an intercepted navigation that finishes moves the focus to the autofocus candidate or the viewport,
    // unless something moved it while the navigation was under way.
    document.addEventListener('focusin', function () { if (ongoingEvent) focusChanged = true; }, true);
    document.addEventListener('focusout', function () { if (ongoingEvent) focusChanged = true; }, true);
    function resetFocus(n) {
      var changed = focusChanged, list, i, active;
      focusChanged = false;
      if (changed || n.focusReset === 'manual') return;
      list = document.querySelectorAll('[autofocus]');
      for (i = 0; i < list.length; i++) {
        if (list[i].disabled || typeof list[i].focus !== 'function') continue;
        list[i].focus();
        if (document.activeElement === list[i]) return;
      }
      active = document.activeElement;
      if (active && active !== document.body && typeof active.blur === 'function') active.blur();
      // The next Tab starts at the body, as a fragment navigation to it would leave it (native.focus: the fragment, without a scroll).
      active = document.activeElement;
      if (document.body && (!active || active === document.body)) native.focus(document.body, 8 | 256);
    }
    function finish(event, fulfilled) {
      var n = navOf(event);
      if (n.state === 'none') return;
      resetFocus(n);
      if (fulfilled && n.state !== 'scrolled' && n.scroll !== 'manual') processScroll(event);
      n.state = 'finished';
    }

    // Changing the current entry: a pushed entry drops those after the current one, a replacing entry keeps
    // its key; either way the entries that left are disposed of after currententrychange.
    // The joint session history of the top-level page: the pushes its frames make, so that its history.back() and length see them.
    // A frame's step goes to the top-level window's prelude through the natives (jointHook below keeps it); the top-level
    // window's own push is a step of that sequence too (with no frame), so that its steps stay in the order they were made.
    // Gives what trimFrames() takes once the pushing window's history has changed (null: nothing).
    function jointRecord(prev, key) {
      if (initialBlank()) return null;
      if (isTopLevel()) return jointPush({ frame: null, prev: prev, key: key });
      native.jointRecord(prev, key);
      return null;
    }
    function isTopLevel() { return !framed; }
    // The entries after the one at index are dropped from the session history; gives the objects to dispose of.
    function dropEntriesAfter(index) {
      var disposed = [], i;
      for (i = index + 1; i < entries.length; i++) if (entries[i].nhe) listAdd(disposed, entries[i].nhe);
      if (entries.length > index + 1) entries.length = index + 1;
      return disposed;
    }
    function disposeAll(disposed) {
      for (var i = 0; i < disposed.length; i++) fire(disposed[i], new SAFE_EVENT('dispose'), 'dispose');
    }
    function putEntry(entry, handling) {
      var disposed = [], trims;
      if (handling === 'push') {
        trims = jointRecord(entries[current].h, entry.h);
        disposed = dropEntriesAfter(current);
        listAdd(entries, entry);
        current = entries.length - 1;
        noteHistory(true);
        trimFrames(trims);
      } else {
        entry.key = entries[current].key;
        // The steps of the joint session history name the entry by its handle, which stays with its place.
        entry.h = entries[current].h;
        if (entries[current].nhe) listAdd(disposed, entries[current].nhe);
        entries[current] = entry;
      }
      return disposed;
    }
    function entriesChanged(from, type, disposed) {
      var run;
      if (ongoingTracker) notifyCommitted(ongoingTracker, nhe(entries[current]));
      if (transition) transition._c.resolve();
      // A frame still on its initial about:blank has entries and events disabled.
      if (!initialBlank()) fire(navigation, new NavigationCurrentEntryChangeEvent('currententrychange', { __proto__: null, navigationType: type, from: from }), 'currententrychange');
      disposeAll(disposed);
      // Taken before it is called: a handler may start the next navigation, which sets its own.
      run = pendingHandlers;
      pendingHandlers = null;
      if (run) run();
    }
    function queueHashChange(oldURL, newURL) {
      SET_TIMEOUT(function () { fire(g, new EVENT_INTERFACES.HashChangeEvent('hashchange', { __proto__: null, oldURL: oldURL, newURL: newURL }), 'hashchange'); }, 0);
    }
    // The URL and history update steps: pushState(), replaceState() and intercepted navigations.  navState is the state a
    // redirect gave the new entry (null or absent: none); moved says an intercepted navigation goes to a fragment.
    function updateURLAndHistory(url, classic, handling, navState, directive, moved) {
      var old = entries[current], from = nhe(old), oldURL = docURL(), entry, disposed;
      leave(old);
      entry = makeEntry(url, navState || null, classic !== null ? classic : old.classic, old);
      entry.rewritten = true;
      // A URL that differs in more than its fragment, one with a directive, or a navigation to a fragment has a state of its own.
      entry.dir = directive === null && !moved && noFrag(url) === noFrag(oldURL) ? dirOf(old) : { __proto__: null, value: null };
      disposed = putEntry(entry, handling);
      nhe(entry);
      if (classic !== null) classicState = deserialize(classic);
      native.setURL(url);
      // pushState() and replaceState() take away marks already shown, but a page that tidies its URL while it loads keeps
      // the directive it has not been given yet; a navigation to a fragment does not.
      applyDirective(entry, false, !moved);
      entriesChanged(from, handling, disposed);
    }
    // A navigation to a fragment of this document.
    // directive is the one the URL came with (null: none, and the marks of the last one go); allowed says whether it may
    // scroll: the window that started the navigation is of the document's origin.
    function navigateToFragment(url, handling, navState, directive, allowed) {
      var old = entries[current], from = nhe(old), oldURL = docURL(), entry, disposed;
      leave(old);
      entry = makeEntry(url, navState !== null ? navState : old.navState, null, old);
      entry.rewritten = old.rewritten;
      entry.dir = { __proto__: null, value: allowed ? directive : null };
      disposed = putEntry(entry, handling);
      nhe(entry);
      classicState = null;
      native.setURL(url);
      applyDirective(entry, allowed);
      entriesChanged(from, handling, disposed);
      fire(g, new EVENT_INTERFACES.PopStateEvent('popstate', { __proto__: null, state: classicState, hasUAVisualTransition: false }), 'popstate');
      scrollToFragment(url, false);
      if (frag(oldURL) !== frag(url)) queueHashChange(oldURL, url);
    }
    // A traversal to another entry of this document.
    function commitTraverse(entry) {
      var old = entries[current], from = nhe(old), oldURL = docURL();
      leave(old);
      current = entryIndex(entry);
      jointSync();
      noteHistory(false);
      native.setURL(entry.url);
      // A step of the history marks the text its entry names and leaves the place to the history.
      applyDirective(entry, false);
      classicState = entry.classic ? deserialize(entry.classic) : null;
      entriesChanged(from, 'traverse', []);
      fire(g, new EVENT_INTERFACES.PopStateEvent('popstate', { __proto__: null, state: classicState, hasUAVisualTransition: false }), 'popstate');
      // The element the entry's fragment names is the target, and none is when it has no fragment, wherever the page is scrolled.
      native.scrollToFragment(frag(entry.url) || '', true);
      if (entry.scrollMode === 'auto' && !suppressScroll) restoreScroll(entry);
      if (frag(oldURL) !== frag(entry.url)) queueHashChange(oldURL, entry.url);
    }

    function waitForAll(list, success, failure) {
      var left = list.length, rejected = false, i;
      for (i = 0; i < list.length; i++) {
        PROMISE_THEN(list[i], function () { if (--left === 0 && !rejected) success(); },
          function (r) { if (rejected) return; rejected = true; failure(r); });
      }
    }
    // A document stays active while its frame loads another one, until that one replaces it (a response that brings no
    // document, such as 204, leaves it as it was, and a later navigation replaces the one under way); one that is still
    // on its initial about:blank has no navigate events, activation or entry state of its own.
    function active() { return native.fullyActive(); }
    // The navigation API starts nothing while the document is being left (beforeunload, pagehide, visibilitychange, unload).
    function leavingError(method) {
      return domError('InvalidStateError', "Failed to execute '" + method + "' on 'Navigation': The document is being unloaded.");
    }
    // A document with an opaque origin has no navigation API: its calls return promises that never settle and fire nothing.
    function neverSettles() { return { committed: new SAFE_PROMISE(function () {}), finished: new SAFE_PROMISE(function () {}) }; }
    function initialBlank() { return native.initialBlank(); }
    // What a document hands back to its frame's history when it is left: its own document's entries as they are now, and only the handle of
    // any other (the frame keeps those).
    function writeEntry(e) {
      if (e.hidden || e.docId !== docId) return e.h;
      return [e.h, urlOf(e), e.key, e.id, e.scrollMode === 'manual', e.noRef, e.classic, e.navState, !e.rewritten, dirOf(e).value];
    }
    // The step a navigation under way adds to the top-level page's joint session history, recorded once this document is
    // left for it (a navigation replaced by another, or one whose response brings no document, adds none).
    var pendingJoint = null;
    // The referrer policy a navigation from a hyperlink asks for ('' leaves the document's): none for rel=noreferrer, else its referrerpolicy.
    function linkReferrerPolicy(el) {
      var rel;
      if (!el || el.namespaceURI !== 'http://www.w3.org/1999/xhtml' || (el.localName !== 'a' && el.localName !== 'area')) return '';
      rel = el.getAttribute('rel');
      if (rel !== null && /(^|[\t\n\f\r ])noreferrer([\t\n\f\r ]|$)/i.test(rel)) return 'no-referrer';
      return el.getAttribute('referrerpolicy') || '';
    }
    // Hands the history back to the frame with the navigation this document leaves for: the frame makes (or picks) the entry of the
    // document that loads.  Gives the handle of the entry a push makes (or 1), 0 when nothing was handed.
    function leaveFor(type, navState, target) {
      var list = [], i;
      for (i = 0; i < entries.length; i++) listAdd(list, writeEntry(entries[i]));
      return native.historyLeave(type, list, current, navState, target, initialBlank());
    }
    function saveLink(url, name) {
      if (native.sandboxFlags() & SANDBOX_SAVING) {
        console.error("a download was refused: the frame is sandboxed without 'allow-downloads'");
        return false;
      }
      return native.download(url, name) === true;
    }
    var SANDBOX_SAVING = 0x100;
    function leaveForDocument(o) {
      var old, made, started, state = null, post, formData, to;
      // The request that loads the other document has the directive back on its URL.
      to = OBJECT_HAS_OWN(o, 'directive') && o.directive !== null ? withDirective(o.url, o.directive) : o.url;
      // Read as the navigation's own members: a page's Object.prototype has no part in it.
      post = OBJECT_HAS_OWN(o, 'post') ? o.post : null;
      formData = OBJECT_HAS_OWN(o, 'formData') ? o.formData : null;
      // A refresh of the URL shown is a reload to its navigate event alone: the document is asked for as a replacement's,
      // which sends no POST again.
      if (OBJECT_HAS_OWN(o, 'refresh')) o = { __proto__: null, type: 'replace', url: o.url, navState: o.navState };
      // A submission's entries with no body to post (an address that is not posted to) load nothing: they may not go as a GET in its place.
      if (formData && !post) return false;
      // A download link loads no document: what it names is saved, unless the sandbox of this document keeps it from saving files.
      if (OBJECT_HAS_OWN(o, 'downloadRequest') && o.downloadRequest !== undefined && o.downloadRequest !== null)
        return saveLink(o.url, o.downloadRequest);
      // A refresh waiting to run does not outlive a navigation that leaves the document, even one that then brings nothing.
      native.dropRefresh(refreshAccepted);
      // A top-level window: the program loads the other document in its place (a traversal is the program's history's own).
      if (!framed) return o.type !== 'traverse' && native.navigateTop(to, o.type !== 'push', linkReferrerPolicy(o.sourceElement), o.sourceElement || null,
          post ? post.body : undefined, post ? post.type : undefined, refreshRevalidates || o.type === 'reload', o.type === 'reload');
      old = entries[current];
      leave(old);
      censorEntries();
      if (initialBlank()) o = { type: 'replace', url: o.url, navState: null };
      if (o.type === 'push') state = o.navState;
      else if (o.type === 'replace') state = o.navState !== null && o.navState !== undefined ? o.navState : old.navState;
      else if (o.type === 'reload' && o.navState !== undefined) old.navState = o.navState;
      made = leaveFor(o.type, state, o.type === 'traverse' ? o.entry.h : 0);
      // A traversal needs the frame's history; another navigation without it starts the next document's history afresh.
      if (!made && o.type === 'traverse') return false;
      // A frame of another agent's step is recorded by the document that takes the history (this one's queue to the top ends with it).
      pendingJoint = made && o.type === 'push' && !remoteFrame ? [old.h, made] : null;
      // The frame's element sets the source: the document loads from the attribute.
      if (o.attribute) return true;
      started = o.type === 'traverse' ? native.historyNavigate(o.entry.h) : native.navigateFrame(to, linkReferrerPolicy(o.sourceElement), o.sourceElement || null,
          o.type === 'reload', post ? post.body : undefined, post ? post.type : undefined);
      if (started) return true;
      native.handoverClear();
      pendingJoint = null;
      return false;
    }
    // The frame's element leaves the page: the navigation under way is aborted and the traversals still to be run are
    // rejected, with no event of their own.
    function abortForRemoval() {
      var waiting = [];
      if (ongoingEvent) abortOngoing();
      MAP_FOR_EACH(upcomingTraverse, function (t) { listAdd(waiting, t); });
      MAP_CLEAR(upcomingTraverse);
      for (var i = 0; i < waiting.length; i++) rejectFinished(waiting[i], abortError());
    }
    // The frame's element sets another source (the src or srcdoc attribute): the document that loads there gets a new entry, as for a
    // navigation of its own (the old document learns of it when it is paged out).
    // A document put in the pages kept for the history (persisted) is not left: nothing is handed over.
    g.addEventListener('pagehide', function (e) {
      var old, made;
      // Only the browser's own pagehide leaves the document: one a page made and dispatched is no step and hands nothing over.
      if (!native.eventTrusted(e)) return;
      if (native.frameRemoved()) abortForRemoval();
      // A navigation left under way for another document ends with this one, quietly.
      if (ongoingEvent && navOf(ongoingEvent).leaving) {
        ongoingEvent = null;
        ongoingTracker = null;
      }
      if (pendingJoint) { jointRecord(pendingJoint[0], pendingJoint[1]); pendingJoint = null; }
      if (e.persisted) return;
      if (!framed || native.handoverPending() || initialBlank()) return;
      old = entries[current];
      leave(old);
      censorEntries();
      // Another window's replace() of this frame's location replaces the entry (its state kept, as for the document's own).
      if (native.handoverReplace()) { leaveFor('replace', old.navState, 0); return; }
      made = leaveFor('push', null, 0);
      if (made && !remoteFrame) jointRecord(old.h, made);
    });
    // The document that was loaded in a frame: the entries its frame's history shows it (read into this window's heap before any of
    // its scripts ran); an entry of another origin is its handle alone.
    function viewEntry(r) {
      if (typeof r === 'number') {
        return { url: '', key: null, id: null, navState: null, classic: null, scroll: null, scrollMode: 'auto', nhe: null, docId: -r, noRef: false,
          origin: 'null', h: r, hidden: true, rewritten: false, dir: { __proto__: null, value: null } };
      }
      return { url: r[1], key: r[2], id: r[3], navState: r[8], classic: r[7], scroll: null, scrollMode: r[5] ? 'manual' : 'auto', nhe: null,
        docId: r[4], noRef: r[6], origin: r[9], h: r[0], hidden: false, rewritten: r[10],
        dir: { __proto__: null, value: typeof r[11] === 'string' ? r[11] : null } };
    }
    // The activation of the pageswap of the navigation of a type that goes to the document whose current entry is record
    // (viewEntry's form; another document's); null where this document has none to tell.
    PAGE_SWAP_ACTIVATION = function (record, type) {
      var from, entry, found;
      if (record === null || !active() || initialBlank() || ownOrigin() === 'null') return null;
      from = nhe(entries[current]);
      if (TYPES[type] === 'reload') return new NavigationActivation(KEY, from, from, 'reload');
      found = TYPES[type] === 'traverse' ? findEntry(record[2]) : null;
      if (found) {
        entry = found;
      } else {
        entry = viewEntry(record);
        entry.docId = uuid();
        // A frame's replacement comes with no key: it keeps that of the entry it replaces.
        if (entry.key === '') entry.key = entries[current].key;
      }
      return new NavigationActivation(KEY, from, nhe(entry), TYPES[type]);
    };
    // An entry this document's URL cannot become without a load is another document's.
    function adoptSession(h) {
      var i, e, url, own, fromEntry = null, list = h[2], type = h[0], lo, hi;
      // The entries are empty here (its callers have just made them so).
      for (i = 0; i < list.length; i++) listAdd(entries, viewEntry(list[i]));
      current = h[1];
      own = entries[current].origin;
      docId = entries[current].docId;
      // The document's URL is not set yet while this runs: its entry has it.
      url = entries[current].url;
      for (i = 0; i < entries.length; i++) {
        e = entries[i];
        if (i !== current && !e.hidden && e.docId === docId && !rewritable(e.url, url)) e.docId = uuid();
      }
      entries[current].url = null;
      // The current entry has the state the document came with (the window is given it after this runs).
      keptDirective = entries[current].dir.value;
      entries[current].dir = null;
      // A document loaded again for a step of the history, or reloaded, has the marks of its entry.
      if (keptDirective !== null) native.setTextDirective(keptDirective, false);
      classicState = entries[current].classic ? deserialize(entries[current].classic) : null;
      if (typeof h[3] === 'number') {
        for (i = 0; i < entries.length; i++) if (entries[i].h === h[3] && !entries[i].hidden) fromEntry = entries[i];
        // An entry it lists is the activation's only while no entry of another origin lies between it and the current one.
        if (fromEntry) {
          lo = entryIndex(fromEntry);
          hi = current;
          if (lo > hi) { hi = lo; lo = current; }
          for (i = lo; i <= hi; i++) if (!shown(entries[i], own)) fromEntry = null;
        }
      } else if (h[3] !== null) {
        // An entry the frame's history no longer lists (the one a replacement took the place of) is another document's.
        fromEntry = viewEntry(h[3]);
        fromEntry.docId = uuid();
      }
      if (initialBlank()) return null;
      return new NavigationActivation(KEY, fromEntry ? nhe(fromEntry) : null, nhe(entries[current]), type);
    }

    // Commits an intercepted navigation: the URL and the entries change, and the handlers run as soon as the current entry
    // has changed.  One aborted while its precommit handlers ran commits nothing.
    function commitNavigation(event, o) {
      var n = navOf(event), run;
      if (!active() || n.controller.signal.aborted) return;
      n.state = 'committed';
      pendingHandlers = function () { runHandlers(event); };
      if (n.type === 'push' || n.type === 'replace')
        updateURLAndHistory(n.url, o.classic || serialize(null), n.type, n.navState, n.directive, !o.classic && frag(n.url) !== null);
      else if (n.type === 'reload') entriesChanged(nhe(entries[current]), 'reload', []);
      else o.commit();
      // A commit that did not reach the change of the current entry has not run them.
      run = pendingHandlers;
      pendingHandlers = null;
      if (run) run();
    }
    // Runs a navigation's handlers, and settles it when what they return has.
    function runHandlers(event) {
      var n = navOf(event), promises = [], i, handler;
      if (n.controller.signal.aborted) return;
      for (i = 0; i < n.handlers.length; i++) {
        handler = n.handlers[i];
        try { listAdd(promises, PROMISE_RESOLVE(handler())); } catch (e) { listAdd(promises, PROMISE_REJECT(e)); }
      }
      if (!promises.length) listAdd(promises, PROMISE_RESOLVE());
      waitForAll(promises, function () {
        if (n.controller.signal.aborted || !active()) return;
        if (ongoingEvent === event) ongoingEvent = null;
        finish(event, true);
        fire(navigation, new SAFE_EVENT('navigatesuccess'), 'navigatesuccess');
        if (n.tracker) resolveFinished(n.tracker);
        // The navigation's own transition: a listener of navigatesuccess may have started the next one.
        if (n.transition) {
          n.transition._f.resolve();
          if (transition === n.transition) transition = null;
        }
      }, function (reason) { interceptFailed(event, reason); });
    }
    // One of an intercepted navigation's promises rejected, before it committed or after.
    function interceptFailed(event, reason) {
      var n = navOf(event);
      if (n.controller.signal.aborted || !active()) return;
      if (ongoingEvent === event) ongoingEvent = null;
      n.controller.abort(reason);
      // A navigation that has not committed moved neither the focus nor the scroll.
      if (n.state === 'intercepted') n.state = 'finished';
      else finish(event, false);
      fireError(reason);
      if (n.tracker) rejectFinished(n.tracker, reason);
      if (n.transition) {
        n.transition._c.reject(reason);
        n.transition._f.reject(reason);
        if (transition === n.transition) transition = null;
      }
    }

    // Fires the navigate event of a navigation; o has the navigation's type, url, destination entry (a traversal),
    // navigation API state, classic history state (pushState), sameDocument, hashChange, the source element and
    // commit(), which carries out a navigation of this document that no listener intercepted.
    function fireNavigate(o) {
      var t, controller, event, destination, cancelable, n, dispatched, intercepted, download, left, precommit, promises, i, handler, listed;
      // Nothing is started while the aborts are being cut short: navigate() and reload() find their tracker untaken and
      // reject with AbortError.
      if (refusingNavigations) return;
      // A document with an opaque origin has no navigate events: a navigation is only carried out.
      if (native.isOpaque()) {
        upcomingTracker = null;
        if (o.sameDocument) { if (o.commit) o.commit(); } else leaveForDocument(o);
        return;
      }
      if (initialBlank() && !o.sameDocument) {
        // The initial about:blank document is replaced by what it navigates to: no navigate event, and nothing settles.
        upcomingTracker = null;
        if (o.type !== 'reload' && o.type !== 'traverse') leaveForDocument(o);
        return;
      }
      // The tracker of this navigation is taken before the abort: a listener of the abort that calls navigate() sets the
      // upcoming one for its own.
      if (o.type !== 'traverse') {
        t = upcomingTracker;
        upcomingTracker = null;
      }
      abortAll();
      if (o.type === 'traverse') {
        t = MAP_GET(upcomingTraverse, o.entry.key) || null;
        if (t) MAP_DELETE(upcomingTraverse, o.entry.key);
      }
      ongoingTracker = t;
      // An entry that is not in the entries this document is shown (one past an entry of another origin) has no key, id or state here.
      listed = o.entry && apiIndex(o.entry) >= 0 ? o.entry : null;
      controller = new AbortController();
      // A traversal tells whether it was canceled by its signal.
      if (o.type === 'traverse') o.controller = controller;
      // The traversal of a frame is one of the whole page, which the page's own window alone may cancel.
      cancelable = o.type !== 'traverse' || (o.sameDocument && !framed);
      // What the event's destination reads: a redirect changes it.
      destination = { url: o.url, entry: listed, navState: listed || o.type !== 'traverse' ? o.navState : null, sameDocument: o.sameDocument };
      event = new NavigateEvent('navigate', {
        __proto__: null,
        cancelable: cancelable,
        navigationType: o.type,
        destination: new NavigationDestination(KEY, destination),
        canIntercept: canRewrite(o.url) && (o.type !== 'traverse' || o.sameDocument),
        userInitiated: !!o.user,
        hashChange: !!o.hashChange,
        signal: controller.signal,
        formData: o.formData || null,
        downloadRequest: o.downloadRequest === undefined ? null : o.downloadRequest,
        info: t ? t.info : undefined,
        sourceElement: o.sourceElement || null
      });
      // url, type and navState are what the navigation commits with; leaving says it was left under way for another document.
      n = { state: 'none', precommit: [], handlers: [], focusReset: null, scroll: null, controller: controller, dispatching: true, canceled: false,
        cancelable: cancelable, type: o.type, url: o.url, directive: OBJECT_HAS_OWN(o, 'directive') ? o.directive : null, navState: null,
        destination: destination, tracker: t, transition: null, leaving: false };
      setNav(event, n);
      ongoingEvent = event;
      focusChanged = false;
      suppressScroll = false;
      try { dispatched = fire(navigation, event, 'navigate'); } finally { n.dispatching = false; }
      if (!active()) {
        if (!controller.signal.aborted) abortOngoing();
        return;
      }
      if (!dispatched || n.canceled) {
        if (!controller.signal.aborted) abortOngoing();
        return;
      }
      intercepted = n.state !== 'none';
      if (!intercepted && !o.sameDocument) {
        // Another document: a frame loads it, and the document that comes carries on the entries; a top-level
        // window asks the program to load it.  The event and its tracker stay under way until this document is left, so
        // that a navigation or window.stop() before then aborts them.
        download = OBJECT_HAS_OWN(o, 'downloadRequest') && o.downloadRequest !== undefined && o.downloadRequest !== null;
        // A frame's documents hear beforeunload now, as a script's navigation asks them at once; a link's or a form's wait
        // for the load to start.  A listener may take the frame away or start another navigation.
        if (!download && !o.attribute && o.type !== 'traverse' && !o.sourceElement && !o.formData && !o.post) {
          native.askUnload(true);
          if (!active() || controller.signal.aborted) return;
        }
        n.leaving = true;
        left = leaveForDocument(o);
        if (!left) native.askUnload(false);
        // A download leaves nothing, nor does what could not start.
        if ((download || !left) && ongoingEvent === event) {
          ongoingEvent = null;
          if (t) cleanUp(t);
        }
        return;
      }
      if (!intercepted) {
        o.commit();
        runHandlers(event);
        return;
      }
      transition = new NavigationTransition(KEY, o.type, nhe(entries[current]), event.destination);
      n.transition = transition;
      if (o.type === 'traverse') suppressScroll = true;
      if (!n.precommit.length) {
        commitNavigation(event, o);
        return;
      }
      // The navigation commits once every precommit handler is done; nothing of the entries changes before.
      precommit = new NavigationPrecommitController(KEY, event);
      promises = [];
      for (i = 0; i < n.precommit.length; i++) {
        handler = n.precommit[i];
        try { listAdd(promises, PROMISE_RESOLVE(handler(precommit))); } catch (e) { listAdd(promises, PROMISE_REJECT(e)); }
      }
      waitForAll(promises, function () { commitNavigation(event, o); }, function (reason) { interceptFailed(event, reason); });
    }

    // A javascript: URL runs the rest of the URL, percent-decoded, as a script of this window in a task of its own
    // (no navigate event).  A string it yields would become the document's content; that is not done here.
    // The decoded text is always a string, made once and by the built-ins kept before the page's scripts ran, so that what the policy
    // is asked about is what runs whatever the page puts in their places.
    var DECODE_URI_COMPONENT = decodeURIComponent, PARSE_INT = parseInt, SAFE_BYTES = Uint8Array, SAFE_DECODER = g.TextDecoder,
        DECODER_DECODE = UNCURRY(g.TextDecoder.prototype.decode);
    function percentDecodeRun(m) {
      var n = m.length / 3, bytes, i;
      try { return DECODE_URI_COMPONENT(m); } catch (e) { /* bytes that are not UTF-8 are decoded with replacement characters */ }
      bytes = new SAFE_BYTES(n);
      for (i = 0; i < n; i++) bytes[i] = PARSE_INT(STRING_SLICE(m, i * 3 + 1, i * 3 + 3), 16);
      return DECODER_DECODE(new SAFE_DECODER(), bytes);
    }
    function percentDecode(s) {
      var re = /(?:%[0-9A-Fa-f]{2})+/g, out = '', from = 0, m;
      while ((m = REGEXP_EXEC(re, s)) !== null) {
        out += STRING_SLICE(s, from, m.index) + percentDecodeRun(m[0]);
        from = re.lastIndex;
      }
      return out + STRING_SLICE(s, from);
    }
    // What writes the string a javascript: URL gave in place of a top-level window's document.
    var OPEN_DOCUMENT = document.open, WRITE_DOCUMENT = document.write, CLOSE_DOCUMENT = document.close;
    function runJavascriptURL(url) {
      var source = percentDecode(STRING_SLICE(url, STRING_INDEX_OF(url, ':') + 1));
      // Inline code: a policy that does not allow it stops the URL, quietly (the policy has said so).
      if (!native.javascriptURLAllowed('javascript:' + source)) return;
      SET_TIMEOUT(function () {
        var made = native.javascriptURLRun(source);
        if (typeof made !== 'string') return;
        REFLECT_APPLY(OPEN_DOCUMENT, document, []);
        REFLECT_APPLY(WRITE_DOCUMENT, document, [made]);
        REFLECT_APPLY(CLOSE_DOCUMENT, document, []);
      }, 0);
    }
    // Whether the policy of this window lets a URL it navigates another window to run: a javascript: URL runs in the window it is navigated in,
    // but the window that started the navigation is the one whose policy says (the other window's own check stays, as well).
    function startedURLAllowed(url) {
      return !REGEXP_TEST(/^\s*javascript:/i, url) || native.javascriptURLAllowed('javascript:' + percentDecode(STRING_SLICE(url, STRING_INDEX_OF(url, ':') + 1)));
    }

    // The navigate algorithm for a URL: a fragment of this document is navigated to here; another document only
    // gets its navigate event.
    function navigateTo(url, o) {
      var handling = o.history, now = docURL(), f, given, source, formData, post, user, reload, taken, directive, allowed;
      // What a link or a form of another window sends here is kept by the native for the one navigation it makes (no page
      // reads or makes it); the caller's own members are read as its own, never through a prototype.
      given = native.takeNavigation();
      // What was sent is for the URL it was sent with: a page's own assign that goes elsewhere takes none of it.
      if (given && given.url !== url) given = null;
      source = OBJECT_HAS_OWN(o, 'sourceElement') ? o.sourceElement : given ? given.sourceElement : undefined;
      formData = OBJECT_HAS_OWN(o, 'formData') ? o.formData : given ? given.formData : undefined;
      post = OBJECT_HAS_OWN(o, 'post') ? o.post : given ? given.post : null;
      user = OBJECT_HAS_OWN(o, 'user') ? o.user : given ? given.user : undefined;
      if (REGEXP_TEST(/^javascript:/i, url)) { runJavascriptURL(url); return; }
      // A document that is being left is not navigated.
      if (native.leavingDocument()) return;
      // A page that is not a local file cannot navigate to one: the page whose script asked, as a frame's initial
      // about:blank document is not one, though its parent may be.
      if (/^file:/i.test(url) && !native.navigatorLocal()) return;
      if (handling === 'auto') handling = url === now && !post ? 'replace' : 'push';
      // Push or replace is told from the URL as it came; what follows compares and shows it without its directive.
      taken = takeDirective(url);
      url = taken[0];
      directive = taken[1];
      if (handling === 'reload') {
        reload = { type: 'reload', url: url, navState: o.navState, sameDocument: false, sourceElement: source, directive: directive };
        if (OBJECT_HAS_OWN(o, 'refresh')) reload.refresh = true;
        fireNavigate(reload);
        return;
      }
      f = frag(url);
      if (f !== null && !post && noFrag(url) === noFrag(now)) {
        allowed = directive !== null && native.sameOriginNavigator();
        fireNavigate({ type: handling, url: url, navState: o.navState, sameDocument: true, hashChange: f !== frag(now), directive: directive,
          sourceElement: source, user: user, commit: function () { navigateToFragment(url, handling, o.navState, directive, allowed); } });
        return;
      }
      fireNavigate({ type: handling, url: url, navState: o.navState, sameDocument: false, sourceElement: source, directive: directive,
        formData: formData, post: post, downloadRequest: OBJECT_HAS_OWN(o, 'downloadRequest') ? o.downloadRequest : undefined, user: user });
    }
    // Why a sandboxed window whose script set this window's location may not navigate it (bind/internal.h's BIND_NAVIGATION_REFUSED_*).
    var NAVIGATION_REFUSALS = [null,
      "the frame that asked is sandboxed with neither 'allow-top-navigation' nor 'allow-top-navigation-by-user-activation', so it may not move the top-level window.",
      "the frame that asked may move the top-level window only while the user is acting on it ('allow-top-navigation-by-user-activation'), and the user was not.",
      'a sandboxed frame may not navigate the frames it is inside.',
      null, null];
    // Location's navigation (what names the setter or the method for the error): the window whose script asked must be allowed by its
    // sandbox to navigate this one; before the load event finishes, a new entry replaces the current one.
    function locationNavigate(url, handling, what) {
      var refusal = native.navigationRefusal(undefined, url);
      if (refusal) {
        // The texts of the last two refusals (a window that is not the top-level one, of no origin of the navigator's family; the top-level window
        // of another origin, from a frame with no user activation) were told by the native.
        if (NAVIGATION_REFUSALS[refusal] !== null)
          console.error("Navigation of the frame with URL '" + docURL() + "' was refused: " + NAVIGATION_REFUSALS[refusal]);
        throw domError('SecurityError', what + ": This window is not allowed to send that frame to '" + url + "'.");
      }
      if (handling === 'auto' && !native.loadEnded()) handling = 'replace';
      navigateTo(url, { history: handling, navState: null });
    }
    function locationReload() {
      navigateTo(docURL(), { history: 'reload', navState: entries[current].navState });
    }

    // HTML's shared declarative refresh steps, for a meta element's Refresh pragma and a response's Refresh header: the
    // first content that reads well starts a timer, from the end of the document's load, after which the window is
    // navigated (the history entry is replaced).  The string is read by code of the prelude's own, not by the page's methods,
    // and the end of the load is the program's to tell, not an event a page can send or stop.
    // Set while a refresh of the location itself is navigating: the program asks the server again, not only its cache.
    var refreshAccepted = false, refreshRevalidates = false, refreshWaiting = null;
    function declarativeRefresh(content) {
      var i = 0, start, digits, target = null, c, k, quoted, url, end, delay, waiting;
      function at(n) { return STRING_SLICE(content, n, n + 1); }
      function space(x) { return x === ' ' || x === '\t' || x === '\n' || x === '\f' || x === '\r'; }
      function digit(x) { return x >= '0' && x <= '9'; }
      function skipSpace() { while (space(at(i))) i++; }
      // No content: the document's load has completed, and a refresh read before it starts its time now.
      if (content === null) {
        waiting = refreshWaiting;
        refreshWaiting = null;
        if (waiting) waiting();
        return;
      }
      if (refreshAccepted || native.refreshDropped()) return;
      // The time: digits, or a "." alone for 0; more digits and "." after it are dropped.
      skipSpace();
      start = i;
      while (digit(at(i))) i++;
      digits = STRING_SLICE(content, start, i);
      if (digits === '' && at(i) !== '.') return;
      while (digit(at(i)) || at(i) === '.') i++;
      // What separates the time from the URL.
      c = at(i);
      if (c !== '') {
        if (c !== ';' && c !== ',' && !space(c)) return;
        skipSpace();
        if (at(i) === ';' || at(i) === ',') i++;
        skipSpace();
      }
      // The URL: "url =" before it is dropped, and one pair of quotes; anything short of "url =" is part of the URL, as it is.
      if (i < content.length) {
        quoted = true;
        if (at(i) === 'u' || at(i) === 'U') {
          quoted = false;
          if (STRING_TO_LOWER_CASE(STRING_SLICE(content, i, i + 3)) === 'url') {
            k = i + 3;
            while (space(at(k))) k++;
            if (at(k) === '=') {
              i = k + 1;
              skipSpace();
              quoted = true;
            }
          }
        }
        url = STRING_SLICE(content, i);
        c = at(i);
        if (quoted && (c === "'" || c === '"')) {
          url = STRING_SLICE(content, i + 1);
          end = STRING_INDEX_OF(url, c);
          if (end >= 0) url = STRING_SLICE(url, 0, end);
        }
        target = resolveURL(url);
      } else {
        target = docURL();
      }
      if (target === null || REGEXP_TEST(/^javascript:/i, target)) return;
      refreshAccepted = true;
      delay = digits === '' ? 0 : +digits * 1000;
      // The timer is the prelude's own, which the page cannot clear.
      function startTimer() {
        SET_TIMEOUT(function () {
          if (native.refreshDropped()) return;
          refreshRevalidates = target === docURL() && STRING_INDEX_OF(target, '#') < 0;
          try {
            // A refresh of the URL shown is a reload to the navigate event, as in other browsers.
            if (refreshRevalidates && !initialBlank()) navigateTo(target, { history: 'reload', navState: entries[current].navState, refresh: true });
            else locationNavigate(target, 'replace', 'Failed to navigate for a declarative refresh');
          } finally { refreshRevalidates = false; }
        }, delay);
      }
      if (native.loadEnded()) startTimer();
      else refreshWaiting = startTimer;
    }
    native.setRefreshHook(declarativeRefresh);

    // A traversal runs as a task, like the browser's own back and forward.
    function traverse(find) {
      SET_TIMEOUT(function () {
        var entry = find();
        if (entry) traverseNow(entry);
      }, 0);
    }
    // Traverses this window to one of its entries now.  False says the traversal was canceled before it was committed.
    function traverseNow(entry) {
      var t, same, step, committed = false;
      t = MAP_GET(upcomingTraverse, entry.key) || null;
      if (entry === entries[current]) { if (t) resolveFinished(t); return true; }
      same = entry.docId === docId;
      if (!shown(entry, ownOrigin())) {
        // A document of another origin: it is loaded with no navigate event, which would tell its URL and key.
        if (t) { MAP_DELETE(upcomingTraverse, entry.key); cleanUp(t); }
        if (ongoingEvent) abortOngoing();
        leaveForDocument({ type: 'traverse', url: '', entry: entry, navState: null });
        return true;
      }
      // Another document: a frame's documents hear beforeunload before the navigate event.  A listener may take the frame
      // away, or the entry out of the history.
      if (!same) {
        native.askUnload(true);
        if (!active()) return false;
        if (entryIndex(entry) < 0) {
          native.askUnload(false);
          if (t && MAP_GET(upcomingTraverse, entry.key) === t) rejectFinished(t, domError('InvalidStateError', 'The entry to traverse to is no longer in the session history.'));
          return false;
        }
      }
      step = { __proto__: null, type: 'traverse', url: entry.url, entry: entry, navState: entry.navState, sameDocument: same,
        hashChange: same && noFrag(entry.url) === noFrag(docURL()) && frag(entry.url) !== frag(docURL()),
        commit: function () { committed = true; commitTraverse(entry); }, controller: null };
      fireNavigate(step);
      // A traversal that was not left to happen asks again next time.
      if (!same && !(ongoingEvent && navOf(ongoingEvent).leaving)) native.askUnload(false);
      return committed || step.controller === null || !step.controller.signal.aborted;
    }
    // Rejects the traversal to the entry of a key that is not made here: the frame may not make it, or the page canceled it.
    function refuseTraversal(t, key, name, message) {
      if (MAP_GET(upcomingTraverse, key) === t) rejectFinished(t, domError(name, message));
    }
    // A frame's navigation.back() and the like step the whole page: the top-level window is asked first (its own navigate
    // event goes before the frame's).  Gives the entry this window then goes to, or null when it goes nowhere.
    function askPage(t, target, key) {
      var answer;
      if (remoteFrame) return target;
      answer = native.jointTraverseTo(target.h);
      // The frame was taken away meanwhile: its traversals are rejected already.
      if (!active()) return null;
      if (answer === 1) {
        refuseTraversal(t, key, 'SecurityError', 'The traversal would navigate a window this frame may not navigate.');
        return null;
      }
      if (answer === 2) {
        refuseTraversal(t, key, 'AbortError', 'The navigation was aborted.');
        return null;
      }
      return target;
    }
    // The page's own traversal to an entry: its frames go to where they were at its step.  Gives the entry to go to alone,
    // or null when the frames go with it (or the page canceled it).
    function movePage(target) {
      var position, plan, before;
      if (target === entries[current]) return target;
      position = entryStep(null, target);
      if (position === undefined) return target;
      plan = jointPlan(position);
      if (plan.n === 0 || plan.remote) return target;
      before = jointPos;
      jointMove(plan, position, null, target, before);
      return null;
    }
    function traverseToKey(key, options) {
      var entry = entries[current], t;
      if (entry.key === key) return { committed: PROMISE_RESOLVE(nhe(entry)), finished: PROMISE_RESOLVE(nhe(entry)) };
      t = MAP_GET(upcomingTraverse, key);
      if (t) return trackerResult(t);
      t = makeTracker(options.info, null, key);
      MAP_SET(upcomingTraverse, key, t);
      traverse(function () {
        var target = findEntry(key);
        if (!target) {
          if (MAP_GET(upcomingTraverse, key) === t) rejectFinished(t, domError('InvalidStateError', 'The entry to traverse to is no longer in the session history.'));
          return null;
        }
        return framed ? askPage(t, target, key) : movePage(target);
      });
      return trackerResult(t);
    }

    // A frame's initial about:blank document is replaced by the document that loads in it, which keeps the window (the
    // Navigation's listeners and handlers stay): the ones set on the initial document wait on the frame element.
    function keepForReuse() {
      var frame = native.frameElement(), all = WEAK_MAP_GET(HANDLER_TABLES, navigation), handlers = OBJECT_CREATE(null), type;
      if (!frame || !initialBlank()) return;
      if (all) for (type in all) handlers[type] = { f: all[type].f };
      native.keepListeners({ added: navigation._added || [], handlers: handlers });
    }

    // The frame's element is about to load a source from an attribute: the navigate event fires, and false says a listener
    // cancelled the navigation; a fragment of the document shown is gone to in place, and 2 says so.
    // how, for a fragment a frame outside asks for: 1 a new entry, 2 the entry replaced; without it as for the document's own.
    function attributeNavigate(url, how) {
      var frame, full = url, taken = takeDirective(url), directive = taken[1], fragment, now = docURL(), handling, hashChange, allowed, moved = 3;
      url = taken[0];
      fragment = frag(url);
      if (native.fullyActive() && !initialBlank() && fragment !== null && noFrag(url) === noFrag(now)) {
        handling = full === now || !native.loadEnded() ? 'replace' : 'push';
        if (how === 1) handling = 'push';
        if (how === 2) handling = 'replace';
        hashChange = fragment !== frag(now);
        // The parent that set the source reaches this window (without how, or how 0); another origin's does not.
        allowed = how === undefined || how === 0;
        fireNavigate({ type: handling, url: url, navState: null, sameDocument: true, hashChange: hashChange, directive: directive,
          commit: function () { moved = 2; navigateToFragment(url, handling, null, directive, allowed); } });
        return moved;
      }
      frame = native.frameElement();
      if (!frame || !native.fullyActive()) return true;
      native.handoverClear();
      pendingJoint = null;
      fireNavigate({ type: full === now ? 'replace' : 'push', url: url, navState: null, sameDocument: false, attribute: true });
      return native.handoverPending() || initialBlank();
    }
    class Navigation extends EventTarget {
      constructor(key = undefined) {
        if (key !== KEY) throw new TypeError('Illegal constructor');
        super();
      }
      addEventListener(type, callback, options) {
        var args = arguments;
        if (initialBlank() && callback !== null && callback !== undefined) {
          if (!this._added) hidden(this, '_added', []);
          this._added.push({ type: type, callback: callback, options: options });
          keepForReuse();
        }
        return REFLECT_APPLY(EventTarget.prototype.addEventListener, this, args);
      }
      removeEventListener(type, callback, options) {
        var list = this._added, i;
        if (list) {
          for (i = 0; i < list.length; i++) {
            if (list[i].type === type && list[i].callback === callback) { list.splice(i, 1); break; }
          }
        }
        return REFLECT_APPLY(EventTarget.prototype.removeEventListener, this, arguments);
      }
      entries() {
        var out = [], r, i;
        if (!native.fullyActive() || native.isOpaque() || initialBlank()) return out;
        r = shownRange();
        for (i = r[0]; i <= r[1]; i++) listAdd(out, nhe(entries[i]));
        return out;
      }
      // A frame that is being removed still reads it while its listeners are told of the abort.
      get currentEntry() { return (native.fullyActive() || native.frameRemoved()) && !native.isOpaque() && !initialBlank() ? nhe(entries[current]) : null; }
      updateCurrentEntry(options) {
        var state;
        if (native.isOpaque()) throw domError('InvalidStateError', "Failed to execute 'updateCurrentEntry' on 'Navigation': The document has an opaque origin.");
        if (arguments.length < 1) throw new TypeError("Failed to execute 'updateCurrentEntry' on 'Navigation': 1 argument required.");
        options = dictionary(options, 'NavigationUpdateCurrentEntryOptions');
        if (!active()) throw domError('InvalidStateError', "Failed to execute 'updateCurrentEntry' on 'Navigation': The document is not fully active.");
        if (initialBlank()) throw domError('InvalidStateError', "Failed to execute 'updateCurrentEntry' on 'Navigation': The document is still on the initial about:blank.");
        if (options.state === undefined) throw new TypeError("Failed to execute 'updateCurrentEntry' on 'Navigation': required member state is undefined.");
        state = serialize(options.state, "Failed to execute 'updateCurrentEntry' on 'Navigation': ");
        entries[current].navState = state;
        fire(this, new NavigationCurrentEntryChangeEvent('currententrychange', { __proto__: null, navigationType: null, from: nhe(entries[current]) }), 'currententrychange');
      }
      get transition() { return transition; }
      get activation() { return native.isOpaque() ? null : activation; }
      get canGoBack() { return native.fullyActive() && !native.isOpaque() && shownRange()[0] < current; }
      get canGoForward() { return native.fullyActive() && !native.isOpaque() && shownRange()[1] > current; }
      navigate(url, options = undefined) {
        var handling, u, state = null, t;
        if (native.isOpaque()) return neverSettles();
        options = dictionary(options, 'NavigationNavigateOptions');
        handling = options.history === undefined ? 'auto' : enumValue(options.history, ['auto', 'push', 'replace'], 'NavigationHistoryBehavior');
        u = resolveURL(url);
        if (u === null) return earlyError(domError('SyntaxError', "Failed to execute 'navigate' on 'Navigation': Invalid URL '" + String(url) + "'."));
        if (/^javascript:/i.test(u)) return earlyError(domError('NotSupportedError', "Failed to execute 'navigate' on 'Navigation': A javascript: URL cannot be navigated to with navigate()."));
        if (options.state !== undefined) {
          try { state = serialize(options.state, "Failed to execute 'navigate' on 'Navigation': "); } catch (e) { return earlyError(e); }
        }
        if (!active()) return earlyError(domError('InvalidStateError', "Failed to execute 'navigate' on 'Navigation': The document is not fully active."));
        if (native.leavingDocument()) return earlyError(leavingError('navigate'));
        // The initial about:blank document cannot get a new entry.
        if (handling === 'push' && initialBlank()) return earlyError(domError('NotSupportedError', "Failed to execute 'navigate' on 'Navigation': A push navigation is not possible from the initial about:blank document."));
        t = makeTracker(options.info, state, null);
        upcomingTracker = t;
        if (handling === 'auto' && !native.loadEnded()) handling = 'replace';
        navigateTo(u, { history: handling, navState: state });
        if (upcomingTracker === t) { upcomingTracker = null; return earlyError(abortError()); }
        return trackerResult(t);
      }
      reload(options = undefined) {
        var state, t;
        if (native.isOpaque()) return neverSettles();
        options = dictionary(options, 'NavigationReloadOptions');
        state = entries[current].navState;
        if (options.state !== undefined) {
          try { state = serialize(options.state, "Failed to execute 'reload' on 'Navigation': "); } catch (e) { return earlyError(e); }
        }
        if (!active()) return earlyError(domError('InvalidStateError', "Failed to execute 'reload' on 'Navigation': The document is not fully active."));
        if (native.leavingDocument()) return earlyError(leavingError('reload'));
        t = makeTracker(options.info, state, null);
        upcomingTracker = t;
        navigateTo(docURL(), { history: 'reload', navState: state });
        if (upcomingTracker === t) { upcomingTracker = null; return earlyError(abortError()); }
        return trackerResult(t);
      }
      traverseTo(key, options = undefined) {
        if (native.isOpaque()) return earlyError(domError('InvalidStateError', "Failed to execute 'traverseTo' on 'Navigation': The document has an opaque origin."));
        if (arguments.length < 1) throw new TypeError("Failed to execute 'traverseTo' on 'Navigation': 1 argument required.");
        key = String(key);
        options = dictionary(options, 'NavigationOptions');
        if (!active()) return earlyError(domError('InvalidStateError', "Failed to execute 'traverseTo' on 'Navigation': The document is not fully active."));
        if (native.leavingDocument()) return earlyError(leavingError('traverseTo'));
        if (!findShown(key)) return earlyError(domError('InvalidStateError', "Failed to execute 'traverseTo' on 'Navigation': Invalid key."));
        return traverseToKey(key, options);
      }
      back(options = undefined) {
        if (native.isOpaque()) return earlyError(domError('InvalidStateError', "Failed to execute 'back' on 'Navigation': The document has an opaque origin."));
        options = dictionary(options, 'NavigationOptions');
        if (!active()) return earlyError(domError('InvalidStateError', "Failed to execute 'back' on 'Navigation': The document is not fully active."));
        if (native.leavingDocument()) return earlyError(leavingError('back'));
        if (shownRange()[0] >= current) return earlyError(domError('InvalidStateError', "Failed to execute 'back' on 'Navigation': Cannot go back."));
        return traverseToKey(entries[current - 1].key, options);
      }
      forward(options = undefined) {
        if (native.isOpaque()) return earlyError(domError('InvalidStateError', "Failed to execute 'forward' on 'Navigation': The document has an opaque origin."));
        options = dictionary(options, 'NavigationOptions');
        if (!active()) return earlyError(domError('InvalidStateError', "Failed to execute 'forward' on 'Navigation': The document is not fully active."));
        if (native.leavingDocument()) return earlyError(leavingError('forward'));
        if (shownRange()[1] <= current) return earlyError(domError('InvalidStateError', "Failed to execute 'forward' on 'Navigation': Cannot go forward."));
        return traverseToKey(entries[current + 1].key, options);
      }
    }
    ['navigate', 'navigatesuccess', 'navigateerror', 'currententrychange'].forEach(function (type) { handlerAttribute(Navigation.prototype, type); });
    tag(Navigation, 'Navigation');

    // history.go() of the top-level page when its frames pushed entries: the steps are undone (or done again) in their frames, and
    // in the page itself for the steps of its own pushes.  The steps are kept here, where no page's script reaches them: steps 0 to
    // jointLength - 1 of a null-prototype object (nothing of the page's built-ins is called on them), jointPos of them done, in
    // the order they were made.  Like a browser's session history it keeps the latest JOINT_MAX; jointBase is the number of the
    // page's own entries before the first step kept, so that the page's own steps done are always the entries it is at.
    var JOINT_MAX = 50;
    var jointSteps = OBJECT_CREATE(null), jointLength = 0, jointPos = 0, jointBase = 0;
    // Whether older steps were dropped (the first one kept is then not where the history began), and how many were pushed.
    var jointCut = false, jointPushes = 0;
    // Adds a step.  Gives the frames whose undone steps it ends, each with the handle of the entry it stays at (frame
    // and handle of a null-prototype list), for trimFrames() once this window's history has changed.
    function jointPush(step) {
      var i, j, dropped, trims = OBJECT_CREATE(null), n = 0;
      if (jointLength === 0) jointBase = current;
      // A new step ends the ones that were undone (they and any older leftovers are dropped).
      for (i = jointPos; i < jointLength; i++) {
        dropped = jointSteps[i];
        for (j = 0; j < n; j++) if (trims[j].frame === dropped.frame) break;
        if (j === n && dropped.frame !== null && dropped.frame !== step.frame && !dropped.remote) trims[n++] = dropped;
        delete jointSteps[i];
      }
      jointPushes++;
      jointSteps[jointPos++] = step;
      jointLength = jointPos;
      if (jointLength > JOINT_MAX) {
        jointCut = true;
        if (jointSteps[0].frame === null) jointBase++;
        for (i = 1; i < jointLength; i++) jointSteps[i - 1] = jointSteps[i];
        delete jointSteps[--jointLength];
        jointPos = jointLength;
      }
      trims.length = n;
      return trims;
    }
    // The frames whose forward steps a push ended drop their entries after the one they stay at, as a push does.
    function trimFrames(trims) {
      var i;
      if (trims === null) return;
      for (i = 0; i < trims.length; i++) native.jointTraverse(trims[i].frame, trims[i].prev, true);
    }
    // The position in the steps (how many are done) at which a frame shows its entry of a handle (frame null: the page
    // shows its entry, given itself, as the page's entries have no handle): the one nearest the current position of those
    // at which it does (undefined: not among the steps kept).
    function entryStep(frame, handle) {
      var i, j, low = -1, high = jointLength, count, target;
      if (jointLength === 0) return undefined;
      if (frame === null) {
        target = entryIndex(handle);
        if (target < 0) return undefined;
        if (target < jointBase) return jointCut ? undefined : 0;
        // The page is at its entry of index jointBase plus the number of its own steps done.
        for (i = 0, count = jointBase; i <= jointLength; i++) {
          if (count === target) {
            if (low < 0) low = i;
            high = i;
          }
          if (i < jointLength && jointSteps[i].frame === null) count++;
        }
        if (low < 0) return undefined;
      } else {
        // The entry a step of the frame made, else the one its first step left (where the frame was shown first).
        for (i = 0; i < jointLength; i++) if (jointSteps[i].frame === frame && jointSteps[i].key === handle) low = i + 1;
        if (low < 0) {
          for (i = 0; i < jointLength; i++) if (jointSteps[i].frame === frame) break;
          if (i === jointLength || jointSteps[i].prev !== handle || jointCut) return undefined;
          for (j = i - 1; j >= 0; j--) if (jointSteps[j].frame !== null && native.frameInside(jointSteps[j].frame, frame)) break;
          low = j + 1;
        }
        // It shows the entry until its next step.
        for (i = low; i < jointLength; i++) if (jointSteps[i].frame === frame) { high = i; break; }
      }
      return jointPos < low ? low : jointPos > high ? high : jointPos;
    }
    // What going from the current position to another takes: the frames that move, each with the handle of the entry it
    // goes to, the number of the page's own entries (negative: back), and whether a frame of another agent is among them.
    function jointPlan(position) {
      var back = position < jointPos, pos = jointPos, own = 0, n = 0, step, i, remote = false;
      var frames = OBJECT_CREATE(null), keys = OBJECT_CREATE(null);
      while (pos !== position) {
        step = back ? jointSteps[--pos] : jointSteps[pos++];
        if (step.frame === null) { own++; continue; }
        if (step.remote) remote = true;
        for (i = 0; i < n; i++) if (frames[i] === step.frame) break;
        if (i === n) frames[n++] = step.frame;
        keys[i] = back ? step.prev : step.key;
      }
      return { __proto__: null, frames: frames, keys: keys, n: n, own: back ? -own : own, remote: remote };
    }
    // Makes a move: the page's own traversal to entry first (null: the page does not move), which may be canceled, then the
    // frames' (but for the one that asked, which goes on by itself).  before is the position a cancel goes back to.  False
    // says the move was canceled.
    function jointMove(plan, position, asker, entry, before) {
      var i, pushes = jointPushes;
      jointPos = position;
      if (entry && !traverseNow(entry)) {
        // A push made meanwhile has set the position it leaves.
        if (jointPushes === pushes) jointPos = before;
        noteHistory(false);
        return false;
      }
      for (i = 0; i < plan.n; i++) if (plan.frames[i] !== asker) jointTraverseLater(plan.frames[i], plan.keys[i]);
      noteHistory(false);
      return true;
    }
    // A frame asks to go to its entry of a handle (restrictions: 1 its sandbox keeps it from navigating other windows,
    // 2 from leaving the top-level document).  Gives 1 refused, 2 canceled by the page, 3 done for the rest of the page, or
    // undefined where there is nothing to do here.
    function jointAsk(asker, handle, restrictions) {
      var position, plan, i, frame, entry = null;
      if (!native.fullyActive()) return undefined;
      position = entryStep(asker, handle);
      if (position === undefined) return undefined;
      plan = jointPlan(position);
      if (plan.remote) return undefined;
      for (i = 0; i < plan.n; i++) {
        frame = plan.frames[i];
        if (frame !== asker && !native.frameInside(asker, frame) && restrictions % 2 === 1) return 1;
      }
      if (plan.own !== 0) {
        if (restrictions >= 2) return 1;
        entry = entries[current + plan.own] || null;
        if (!entry) return undefined;
      }
      return jointMove(plan, position, asker, entry, jointPos) ? 3 : 2;
    }
    // The steps of a frame whose element left its document can be neither undone nor done again: they go, and the history is as
    // long as the steps left make it.
    function jointForget(frame) {
      var i, n = 0, pos = jointPos;
      for (i = 0; i < jointLength; i++) {
        if (jointSteps[i].frame !== frame) { jointSteps[n++] = jointSteps[i]; continue; }
        if (i < jointPos) pos--;
      }
      if (n === jointLength) return;
      for (i = n; i < jointLength; i++) delete jointSteps[i];
      jointLength = n;
      jointPos = pos;
      noteHistory(false);
    }
    // How many of the steps done are of a frame or of the page itself.
    function jointDone(ofFrame) {
      var n = 0, i;
      for (i = 0; i < jointPos; i++) if ((jointSteps[i].frame !== null) === ofFrame) n++;
      return n;
    }
    // How many entries the frames' steps add to the session history: those undone are still in it (until a new step drops them).
    function jointFrames() {
      var n = 0, i;
      for (i = 0; i < jointLength; i++) if (jointSteps[i].frame !== null) n++;
      return n;
    }
    // Tells the program how many entries of the session history are this document's (its frames' steps among them), where
    // among them it is (from 1), and whether one was pushed, which drops the other documents' steps after this document's.
    // Only the top-level page's count is told: a frame's entries are steps of its page.
    function noteHistory(pushed) {
      if (!framed) native.historyNote(entries.length + jointFrames(), pushed, current + jointDone(true) + 1);
    }
    // The length of the session history: this document's entries, its frames' steps, and the program's entries of the
    // other documents before and after, but no more than the standard's browsers report.
    var LENGTH_MAX = 50;
    function historyLength() {
      var around = framed ? undefined : native.historyAround(), n = entries.length + jointFrames();
      if (around !== undefined) n += around[0] + around[1];
      return n > LENGTH_MAX ? LENGTH_MAX : n;
    }
    // The program's new step leaves this document at its current entry, as a push would: the entries after it and the
    // steps after those done are gone.
    function dropForward() {
      var i;
      entries.length = current + 1;
      for (i = jointPos; i < jointLength; i++) delete jointSteps[i];
      jointLength = jointPos;
      noteHistory(false);
    }
    // The program shows this document again at another of its entries (number, counting its frames' steps done): it goes there.
    function landAt(number) {
      if (number >= 0 && number < entries.length + jointFrames()) goJoint(number - current - jointDone(true));
    }
    // The page's own traversal (any way it came) moves the position over the steps to the page's own entry it is at.
    function jointSync() {
      var own;
      if (jointLength === 0) return;
      own = jointBase + jointDone(false);
      while (own > current && jointPos > 0) if (jointSteps[--jointPos].frame === null) own--;
      while (own < current && jointPos < jointLength) if (jointSteps[jointPos++].frame === null) own++;
    }
    // The traversal of a frame's window to its entry of handle key, a step of the joint session history undone or done again.
    function jointTraverseLater(frame, key) {
      SET_TIMEOUT(function () { native.jointTraverse(frame, key); }, 0);
    }
    // Steps this window's joint session history by delta: |delta| steps are undone (or done again), each frame going to the entry
    // before the oldest of its steps undone (or to that of the newest of its steps done again), and the page itself by as many of
    // its own entries as its steps among them and those beyond the steps kept.  A delta past the first or the last entry of
    // this document moves nothing here: the top-level page asks the program's history to go to another document, unless
    // held says the step must stay in this one (the sandbox of the frame that asked).
    function goJoint(delta, held) {
      var back = delta < 0, left = back ? -delta : delta, position, own, extra, plan, before, i;
      if (back) position = jointPos > left ? jointPos - left : 0;
      else position = jointLength - jointPos > left ? jointPos + left : jointLength;
      // What is past the steps kept is the page's own entries.
      extra = left - (back ? jointPos - position : position - jointPos);
      plan = jointPlan(position);
      own = plan.own + (back ? -extra : extra);
      if (current + own < 0 || current + own >= entries.length) {
        if (!framed && !held) native.historyGo(back ? current + own : current + own - (entries.length - 1));
        return;
      }
      // The page moves: it goes first, as a task, and its cancel keeps the frames and the position where they are (the
      // position moves now, so that the next step goes on from there).
      if (own !== 0 && !plan.remote) {
        before = jointPos;
        jointPos = position;
        SET_TIMEOUT(function () {
          var entry = entries[current + own] || null;
          if (entry) jointMove(plan, position, null, entry, before);
        }, 0);
        return;
      }
      jointPos = position;
      for (i = 0; i < plan.n; i++) jointTraverseLater(plan.frames[i], plan.keys[i]);
      if (own !== 0) traverse(function () { return entries[current + own] || null; });
      // The frames' steps moved now, before the frames reach their entries.
      if (plan.n !== 0) noteHistory(false);
    }
    // The frame of another agent's window takes the history once the frame has attached it (the embedder calls the joint hook (3)): its
    // entries as the document sees them, the step the frame of another agent left for a push (recorded here, where it can reach the top).
    function adoptRemote() {
      var s, activated = null;
      if (framed) return;
      s = native.historyTake();
      if (!s) return;
      framed = true;
      remoteFrame = true;
      entries = [];
      current = 0;
      try { activated = adoptSession(s); } catch (e) { entries = []; current = 0; docId = uuid(); classicState = null; activated = null; }
      if (!entries.length) {
        listAdd(entries, makeEntry(null, null, null, null));
        activated = initialBlank() ? null : new NavigationActivation(KEY, null, nhe(entries[0]), 'replace');
      }
      activation = activated;
      if (s[4]) jointRecord(s[4][0], s[4][1]);
    }
    // What a document loaded in this one's place is handed: [the current entry's number among them, the entries, the
    // number of those left out before them], or null when that document would start the same without them (one entry that
    // holds no state and restores the scroll by itself).  side -1 hands the entries before the current one alone and 1
    // those after it, for a step of their own (their current one is then the one nearest the entry left, and null is none).
    // At most LENGTH_MAX entries are handed, the current one (or the one nearest it) among them; states false leaves
    // their states out.
    // An entry is [url, key, id, classic state, navigation state, manual, noRef, rewritten, scroll, atTarget, directive].
    function giveHistory(states, side) {
      var from = 0, to, list = [], i, e;
      if (framed) return null;
      // The current entry keeps where the page is, as one left for another entry does, for a step back to it from the others.
      // What the page put in the way of that (a querySelector of its own) loses no entry.
      if (!side && entries.length > 1) {
        try { saveScroll(entries[current]); } catch (x) { }
      }
      to = entries.length;
      if (side < 0) to = current;
      else if (side > 0) from = current + 1;
      e = entries[current];
      if (!side && entries.length === 1 && e.classic === null && e.navState === null && e.scrollMode === 'auto' && dirOf(e).value === null) return null;
      if (from >= to) return null;
      if (side < 0 && to - from > LENGTH_MAX) from = to - LENGTH_MAX;
      if (!side && current >= LENGTH_MAX) from = current - (LENGTH_MAX - 1);
      if (to - from > LENGTH_MAX) to = from + LENGTH_MAX;
      for (i = from; i < to; i++) {
        e = entries[i];
        listAdd(list, [urlOf(e), e.key, e.id, states ? e.classic : null, states ? e.navState : null, e.scrollMode === 'manual', e.noRef,
          e.rewritten, e.scroll, e.atTarget === true, dirOf(e).value]);
      }
      if (side) return [side < 0 ? list.length - 1 : 0, list, 0];
      return [current - from, list, from];
    }
    // Makes this document's entries those the document it is loaded in place of handed over (h is what giveHistory() gave,
    // read into this window before any of its scripts ran; null: none).  at is the entry among them this document is at
    // (negative: the one handed over as current).  All of them are of this document now, so that a
    // step among them fires popstate and loads nothing.  type is the activation's navigation type: a reload's activation
    // comes from the current entry itself, a traversal's from no entry it knows.  When whole is false, only the scroll
    // restoration mode of the current entry is taken, and the document's entries and activation stay its own.
    function takeHistory(h, type, whole, at) {
      var made = [], i, r, e, k;
      if (framed) return;
      k = h === null ? 0 : at >= 0 && at < h[1].length ? at : h[0];
      if (!whole) {
        if (h !== null && h[1][k][5]) entries[current].scrollMode = 'manual';
        return;
      }
      if (h !== null) {
        for (i = 0; i < h[1].length; i++) {
          r = h[1][i];
          e = makeEntry(r[0], r[4], r[3], null);
          e.key = r[1];
          e.id = r[2];
          e.scrollMode = r[5] ? 'manual' : 'auto';
          e.noRef = r[6];
          e.rewritten = r[7];
          e.scroll = r[8];
          e.atTarget = r[9];
          e.dir = { __proto__: null, value: typeof r[10] === 'string' ? r[10] : null };
          listAdd(made, e);
        }
        // All are made before any takes the place of the document's own, whose current one follows its URL.
        entries = made;
        current = k;
        e = entries[current];
        e.url = null;
        keptDirective = e.dir.value;
        e.dir = null;
        if (keptDirective !== null) native.setTextDirective(keptDirective, false);
        classicState = e.classic ? deserialize(e.classic) : null;
        noteHistory(false);
      }
      e = entries[current];
      activation = new NavigationActivation(KEY, type === 'reload' ? nhe(e) : null, nhe(e), type);
    }
    // The natives call this: (0, frame, prev, key, remote) in a top-level window for a step one of its frames made, (1, handle) in a
    // frame for a step its top-level window undoes or does again (the entry may be of another origin), (2) in a top-level window
    // for the length of the joint session history, (3) in the window of a frame of another agent for its history, (4, delta) in a
    // top-level window for a frame's history.go(delta) (held: within this document), (5, number) in a top-level window
    // shown again from the program's history at its entry of that number, (6) in one left for a new step of it, (7) for
    // the number of its entries up to the current one, (8) for whether its current entry restores the scroll by hand
    // (scrollRestoration 'manual'), (9, states, side) for what a document loaded in this one's place is handed (side: -1 the
    // entries before the current one, 1 those after it, 0 all), (11, frame) for a frame's element that leaves its document, (10, handed,
    // traversed, whole, at) in that document, to take it (traversed: it is a step of the history gone to, not a reload;
    // whole false: only its scroll restoration mode; at: the entry among those handed it is at, or -1), (12, frame, handle,
    // restrictions) in a top-level window for a frame's traversal to its entry (the answer is jointAsk()'s), (13, handle) in a
    // frame whose forward steps a push of another window ended, to drop its entries after that one, (14) in a window that
    // replaces another, for its current entry as the one replaced reads it, (15, axis) for where the current entry was
    // scrolled when it was left (axis: 0 for x, 1 for y; null: it was not left, or goes to its fragment).
    native.setJointHook(function (op, a, b, c, d) {
      var e, trims, disposed;
      if (op === 3) {
        adoptRemote();
        return;
      }
      if (op === 0) {
        trims = jointPush({ frame: a, prev: b, key: c, remote: d === true });
        // A frame's push ends the page's forward entries too.
        disposed = dropEntriesAfter(current);
        noteHistory(true);
        trimFrames(trims);
        disposeAll(disposed);
        return;
      }
      if (op === 12) return jointAsk(a, b, c);
      if (op === 13) {
        // The entries after the one the steps left this window at (or after the current one, when it is further on) go.
        e = findHandle(a);
        if (!e) return;
        e = entryIndex(e);
        disposeAll(dropEntriesAfter(e > current ? e : current));
        return;
      }
      if (op === 2) return historyLength();
      if (op === 4) {
        goJoint(a | 0, b === true);
        return;
      }
      if (op === 5) {
        landAt(a | 0);
        return;
      }
      if (op === 6) {
        dropForward();
        return;
      }
      if (op === 7) return current + jointDone(true) + 1;
      if (op === 8) return entries[current].scrollMode === 'manual';
      if (op === 15) {
        e = entries[current];
        return e.scroll && !e.atTarget ? e.scroll[a] : null;
      }
      // (14) The current entry as the window this one replaces reads it, for its pageswap.
      if (op === 14) {
        e = entries[current];
        if (initialBlank() || ownOrigin() === 'null') return null;
        return [0, urlOf(e), e.key, e.id, 0, e.scrollMode === 'manual', e.noRef, e.classic, e.navState, ownOrigin(), e.rewritten];
      }
      if (op === 9) return giveHistory(a === true, b);
      if (op === 11) {
        jointForget(a);
        return;
      }
      if (op === 10) {
        takeHistory(a, b === true ? 'traverse' : 'reload', c === true, d);
        return;
      }
      e = findHandle(a);
      if (e && native.fullyActive()) traverse(function () { return findHandle(a); });
    });
    // History's steps over this window's session history.  A History object keeps its window's steps, so that a method of another
    // window's realm (the same class in form) called on it works on its document, as the standard's "this's associated Document" says.
    function notActive(what) {
      return domError('SecurityError', what + ": This History belongs to a document that is not fully active");
    }
    var historySteps = {
      length: function () {
        var n;
        if (!native.fullyActive()) throw notActive("Failed to read the 'length' property from 'History'");
        // A frame is told the count by its top-level window's own record (no getter of a page is called).
        if (framed) {
          n = native.jointLength();
          if (typeof n === 'number') return n;
        }
        return historyLength();
      },
      state: function () { return classicState; },
      scrollRestoration: function () {
        if (!native.fullyActive()) throw notActive("Failed to read the 'scrollRestoration' property from 'History'");
        return entries[current].scrollMode;
      },
      setScrollRestoration: function (v) {
        if (!native.fullyActive()) throw notActive("Failed to set the 'scrollRestoration' property on 'History'");
        if (v === 'auto' || v === 'manual') entries[current].scrollMode = v;
      },
      go: function (delta, what) {
        if (!native.fullyActive()) throw notActive("Failed to execute '" + what + "' on 'History'");
        if (delta === 0) { locationReload(); return; }
        // A frame steps through the joint session history its top-level window keeps (the step may be of another frame or
        // of that window itself); alone only where there is none to ask.
        if (framed && native.jointGo(delta)) return;
        goJoint(delta);
      },
      pushOrReplace: function (data, url, handling) {
        if (!native.fullyActive()) throw notActive("Failed to execute '" + handling + "State' on 'History'");
        pushOrReplace(data, url, handling);
      }
    };
    function stepsOf(h) {
      if (h === null || typeof h !== 'object' || !OBJECT_HAS_OWN(h, '__zedHistory')) throw new TypeError('Illegal invocation');
      return h.__zedHistory;
    }
    class History {
      constructor(key = undefined) {
        if (key !== KEY) throw new TypeError('Illegal constructor');
        BRAND_PLATFORM(this, 'History');
        OBJECT_DEFINE_PROPERTY(this, '__zedHistory', { __proto__: null, value: historySteps });
      }
      get length() { return stepsOf(this).length(); }
      get state() { return stepsOf(this).state(); }
      get scrollRestoration() { return stepsOf(this).scrollRestoration(); }
      set scrollRestoration(v) { var s = stepsOf(this); s.setScrollRestoration(String(v)); }
      go(delta = undefined) { var s = stepsOf(this); s.go(delta === undefined ? 0 : Number(delta) | 0, 'go'); }
      back() { stepsOf(this).go(-1, 'back'); }
      forward() { stepsOf(this).go(1, 'forward'); }
      pushState(data, unused, url = undefined) {
        var s = stepsOf(this);
        if (arguments.length < 2) throw new TypeError("Failed to execute 'pushState' on 'History': 2 arguments required.");
        s.pushOrReplace(data, url, 'push');
      }
      replaceState(data, unused, url = undefined) {
        var s = stepsOf(this);
        if (arguments.length < 2) throw new TypeError("Failed to execute 'replaceState' on 'History': 2 arguments required.");
        s.pushOrReplace(data, url, 'replace');
      }
    }
    tag(History, 'History');
    function pushOrReplace(data, url, handling) {
      var classic = serialize(data, "Failed to execute '" + (handling === 'replace' ? 'replaceState' : 'pushState') + "' on 'History': ");
      var target = docURL(), taken, directive;
      if (url !== undefined && url !== null) {
        target = resolveURL(url);
        if (target === null) throw domError('SyntaxError', "Failed to execute '" + handling + "State' on 'History': Invalid URL '" + String(url) + "'.");
        if (!canRewrite(target)) {
          throw domError('SecurityError', "Failed to execute '" + handling + "State' on 'History': The history of a document with URL '" + docURL() +
            "' cannot be given the URL '" + target + "'.");
        }
      }
      taken = takeDirective(target);
      target = taken[0];
      directive = taken[1];
      fireNavigate({ type: handling, url: target, navState: null, classic: classic, sameDocument: true, hashChange: false, directive: directive,
        commit: function () { updateURLAndHistory(target, classic, handling, null, directive); } });
    }

    // Location's setters and methods navigate (the getters read the document's URL), as entries that know which window's script called them.
    function navigationEntry(name, f) {
      var entry = native.navigationEntry(f);
      OBJECT_DEFINE_PROPERTY(entry, 'name', { __proto__: null, value: name, configurable: true });
      return entry;
    }
    function setHref(v) {
      var u = navigatorURL(v);
      if (u === null) throw invalid(v);
      locationNavigate(u, 'auto', "Failed to set the 'href' property on 'Location'");
    }
    function locationSetter(name, apply) {
      OBJECT_DEFINE_PROPERTY(LocationProto, name, { __proto__: null,
        get: Object.getOwnPropertyDescriptor(LocationProto, name).get,
        set: navigationEntry('set ' + name, function (v) { apply(String(v)); }),
        configurable: true, enumerable: true
      });
    }
    function invalid(u) { return domError('SyntaxError', "'" + u + "' is not a valid URL."); }
    locationSetter('href', setHref);
    locationSetter('hash', function (v) {
      var u, now = docURL();
      if (v.charAt(0) === '#') v = v.slice(1);
      u = resolveURL(noFrag(now) + '#' + v);
      if (u === null || frag(u) === frag(now)) return;
      locationNavigate(u, 'auto', "Failed to set the 'hash' property on 'Location'");
    });
    ['search', 'pathname', 'host', 'hostname', 'port', 'protocol'].forEach(function (name) {
      locationSetter(name, function (v) {
        var u = new URL(docURL());
        u[name] = v;
        if (name === 'protocol' && u.protocol !== 'http:' && u.protocol !== 'https:') return;
        locationNavigate(u.href, 'auto', "Failed to set the '" + name + "' property on 'Location'");
      });
    });
    def(LocationProto, 'assign', navigationEntry('assign', function (url) {
      var u = navigatorURL(url);
      if (u === null) throw invalid(url);
      locationNavigate(u, 'auto', "Failed to execute 'assign' on 'Location'");
    }));
    def(LocationProto, 'replace', navigationEntry('replace', function (url) {
      var u = navigatorURL(url);
      if (u === null) throw invalid(url);
      locationNavigate(u, 'replace', "Failed to execute 'replace' on 'Location'");
    }));
    def(LocationProto, 'reload', function reload() { locationReload(); });
    (function () {
      var loc = g.location, d = Object.getOwnPropertyDescriptor(g, 'location');
      if (d && d.configurable) {
        OBJECT_DEFINE_PROPERTY(g, 'location', { get: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR({ get location() { return loc; } }, 'location').get,
          set: navigationEntry('set location', function (v) { setHref(String(v)); }),
          configurable: false, enumerable: true });
      }
    })();

    // Location's members are [LegacyUnforgeable]: the window's location has them as its own, none can be redefined, and the
    // prototype has none.  It has a valueOf and a Symbol.toPrimitive of its own too, so that a page cannot change what its
    // text is.
    (function () {
      var place = g.location, i, d;
      var names = ['href', 'origin', 'protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'assign', 'replace', 'reload', 'toString'];
      for (i = 0; i < names.length; i++) {
        d = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(LocationProto, names[i]);
        d.enumerable = true;
        d.configurable = false;
        if ('value' in d) d.writable = false;
        OBJECT_DEFINE_PROPERTY(place, names[i], d);
        REFLECT_DELETE_PROPERTY(LocationProto, names[i]);
      }
      OBJECT_DEFINE_PROPERTY(place, 'valueOf', { __proto__: null, value: Object.prototype.valueOf, writable: false, enumerable: false, configurable: false });
      OBJECT_DEFINE_PROPERTY(place, Symbol.toPrimitive, { __proto__: null, value: undefined, writable: false, enumerable: false, configurable: false });
    })();

    // A window that a link, a form or window.open() names: _top and _parent, or a window whose name is the name (this window, its descendants,
    // and the frames of a same-origin ancestor); a window of this origin (its initial about:blank counts) is navigated, as a navigation of its
    // own that fires its navigate event, and one of another origin through its location's href.
    function sameOriginWindow(w) {
      try {
        if (!w) return null;
        // An about: document this window reaches is of its origin, which its URL does not tell; neither does this window's own.
        if (STRING_SLICE(w.location.href, 0, 6) === 'about:' || w.location.origin === SAFE_STRING(native.origin())) return w;
      } catch (e) { /* another origin */ }
      return null;
    }
    // The window a name finds (a frame's name or a top-level window's): this window, its descendants, and the frames of its tree that it may
    // navigate (see native.frameFind); a window it may not reach that u names is pointed at u at once (out.navigated).
    function namedFrame(name, out, u, post) {
      var found = null;
      if (typeof name !== 'string' || name === '' || /^_/.test(name)) return null;
      // A window the call points at u at once takes a POST's body with it.
      if (post && u) native.postThrough(post.body, post.type, u, function () { found = native.frameFind(name, out, u); });
      else found = native.frameFind(name, out, u === undefined ? null : u);
      return found;
    }
    // An ancestor of another origin is navigated through its location's href (a frame of another agent's proxy).  A POST's body goes with
    // that through the native that holds it for the length of the call (postThrough).
    function otherOrigin(w, u, post) {
      var done = false;
      function send() { try { w.location.href = u; done = true; } catch (e) { /* refused */ } }
      if (!w || w === g) return null;
      if (post) native.postThrough(post.body, post.type, u, send); else send();
      return done ? true : null;
    }
    // A window of another origin that a name found, through its location's href (a javascript: URL navigates only a window of the same origin).
    function namedOther(w, u, post) {
      if (/^\s*javascript:/i.test(u)) return false;
      return otherOrigin(w, u, post);
    }
    // The windows of other views this document opened with window.open(), by the names it gave them.
    var openedNames = { __proto__: null };
    // The window opened under a name that is still open, or null (no window keeps a name that is empty or starts with "_").
    function openedGet(name) {
      var w;
      if (name === '' || name[0] === '_') return null;
      w = openedNames[name];
      if (!w) return null;
      if (w.closed) { delete openedNames[name]; return null; }
      return w;
    }
    // Keeps the window opened under a name, letting go of those closed since.
    function openedPut(name, w) {
      var key;
      if (name === '' || name[0] === '_') return;
      for (key in openedNames)
        if (openedNames[key].closed) delete openedNames[key];
      openedNames[name] = w;
    }
    // Points a window of another view at u; no URL, or a script URL, leaves it where it is.
    function openThere(w, u) {
      if (u === null || /^\s*javascript:/i.test(u)) return;
      otherOrigin(w, u);
    }
    // The sandboxing flags (the BIND_SANDBOX_* bits of bind/internal.h) the navigations below look at.
    var SANDBOX_POPUPS = 0x1, SANDBOX_TOP = 0x2, SANDBOX_TOP_USER = 0x4, SANDBOX_FORMS = 0x10, SANDBOX_NAVIGATION = 0x200;
    // Whether this document's sandbox lets it navigate the top-level window (a user's navigation, or a script's).
    function topAllowed(user) {
      var f = native.sandboxFlags();
      if (g.top === g) return true;
      return !(f & SANDBOX_TOP) || (user && !(f & SANDBOX_TOP_USER));
    }
    function sandboxRefused(what, u) {
      console.error("A sandboxed frame was not allowed to navigate the frame with URL '" + u + "': " + what + '.');
      return false;
    }
    // A new window that a sandboxed document may not open (the console says why).
    function popupRefused(why, u) {
      console.error("No new window was opened for '" + u + "': " + why + '.');
      return false;
    }
    // A new top-level window for a name no window this one may navigate has (and for _blank): the user's activation is what lets a page open
    // one, and the program is asked with what the request carries (the link's or form's rel and referrer policy, a POST's body); what the
    // window's own state gives (its document, origin, sandbox) is told by the engine.  Where the program opens no windows, it is the
    // top-level window that is navigated in its place, as that window's own navigation would be; that window is returned for the caller to
    // navigate.  Returns true when the program was asked, false when nothing is opened.
    var OPEN_GET_ATTRIBUTE = UNCURRY(Element.prototype.getAttribute), OPEN_STRING = String;
    function openNew(name, u, user, extra) {
      var f = native.sandboxFlags(), post = OBJECT_HAS_OWN(extra, 'post') ? extra.post : null;
      if (f & SANDBOX_POPUPS) return popupRefused("the frame that asked is sandboxed without 'allow-popups'", u);
      if (native.canOpenWindow())
        return native.openWindow(u, name, false, extra.rel, extra.policy, null,
            post ? post.body : undefined, post ? post.type : undefined,
            OBJECT_HAS_OWN(extra, 'background') && extra.background === true) === true;
      // A program that opens no windows: in place of the top-level page (a user's click), as before.
      if (!user) return false;
      if (!topAllowed(true)) return popupRefused("this browser has no new window to give it, and the sandboxed frame may not put it in place of the top-level page, having neither 'allow-top-navigation' nor 'allow-top-navigation-by-user-activation'", u);
      // The new window it stands for uses the user's activation up.
      native.takeActivation(true);
      return sameOriginWindow(g.top) || otherOrigin(g.top, u, post);
    }
    // The windows navigated check this one's sandbox, with the user's activation when a user's click or submission asked.  extra (rel, policy,
    // post) is what a new window is asked for with.
    function navigateTarget(name, u, source, formData, user, extra) {
      // A script's navigation acts on the user's activation too while it is live (in a click's listener, or a timer soon after).
      var active = user === true || native.takeActivation(false) === true;
      native.setNavigationActivation(active, linkReferrerPolicy(source));
      try { return navigateNamed(name, u, source, formData, active, extra, user === true); } finally { native.setNavigationActivation(false, ''); }
    }
    // user says the navigation acts on the user's activation, involved that the user made it (a click or a submission of the user's).
    function navigateNamed(name, u, source, formData, user, extra, involved) {
      var w, carried, f = native.sandboxFlags(), out = { navigated: false };
      // A POST's body goes with the navigation of the window that is navigated, through the native.
      var post = extra && OBJECT_HAS_OWN(extra, 'post') ? extra.post : null;
      if (/^\s*_top\s*$/i.test(name) || (/^\s*_parent\s*$/i.test(name) && WINDOW_PARENT(g) === g.top)) {
        if (!topAllowed(user)) return sandboxRefused("its sandbox has no 'allow-top-navigation'", u);
        w = sameOriginWindow(g.top) || otherOrigin(g.top, u, post);
      } else if (/^\s*_parent\s*$/i.test(name)) {
        if (f & SANDBOX_NAVIGATION) return sandboxRefused('the target is not its own descendant', u);
        w = sameOriginWindow(WINDOW_PARENT(g)) || otherOrigin(WINDOW_PARENT(g), u, post);
      } else {
        w = /^\s*_blank\s*$/i.test(name) ? null : namedFrame(name, out, /^\s*javascript:/i.test(u) ? null : u, post);
        // A window of another origin (or of an opaque one) is navigated by the native that found it, or through its location's href; a
        // window that a name found is never left for another (when it cannot be navigated, nothing is).
        if (out.navigated) return true;
        if (w && !sameOriginWindow(w)) return namedOther(w, u, post) === true;
        // No window to open it in: a new top-level window (the program's, or in place of the top-level page where it has none).
        // A script URL is not a page to open in a new window: it runs in the window it is navigated in, and there is none.
        if (!w && /^\s*javascript:/i.test(u)) return false;
        // A window this document opened under the name is used again, unless the link asks for no opener.
        if (!w && !/^\s*_blank\s*$/i.test(name)) {
          var opened = openedGet(name);
          if (opened && native.openReach(extra && extra.rel ? extra.rel : null, null)) return namedOther(opened, u, post) === true;
        }
        if (!w) w = openNew(/^\s*_blank\s*$/i.test(name) ? '' : name, u, user, extra || {});
      }
      if (w === true) return true;
      if (!w) return false;
      if (!startedURLAllowed(u)) return false;
      // The element that started it and whether the user did (for the navigate event), and a POST's entries and body go with the navigation of the window
      // that is navigated, through the native: a property of that window could be read, or made, by its page.
      carried = source || formData || post || involved ? { __proto__: null, url: u, sourceElement: source || undefined, formData: formData, post: post, user: involved } : null;
      // Entries and a body that cannot be handed over are not sent as a GET in their place.
      if (carried && !native.giveNavigation(w, carried) && (formData || post)) return false;
      // Whatever the navigation does with it, the window's next one is not this one.
      try { w.location.assign(u); } catch (e) { return false; } finally { if (carried) native.giveNavigation(w, null); }
      return true;
    }
    (function () {
      var nativeOpen = g.open;
      def(g, 'open', function open() {
        var url = arguments[0], name = arguments[1], features = arguments[2];
        var w, u, out = { navigated: false };
        // The window itself: a navigation of this one (none with no URL).
        if (typeof name === 'string' && /^\s*_self\s*$/i.test(name)) {
          u = url === undefined || url === null || String(url) === '' ? null : resolveURL(url);
          if (u !== null) navigateTo(u, { history: 'auto', navState: null });
          return g;
        }
        // The top-level window or the parent: navigated as a link a script clicks that names it is (the sandbox's checks with no user
        // activation); null when it is not navigated, and the window with no URL.
        if (typeof name === 'string' && /^\s*_(top|parent)\s*$/i.test(name)) {
          w = /^\s*_top\s*$/i.test(name) ? g.top : WINDOW_PARENT(g);
          if (url === undefined || url === null || String(url) === '') return w;
          u = resolveURL(url);
          return u !== null && navigateTarget(name, u, null, undefined, false) ? w : null;
        }
        u = typeof name === 'string' && url !== undefined && url !== null && String(url) !== '' ? resolveURL(url) : null;
        w = namedFrame(name, out, u === null || /^\s*javascript:/i.test(u) ? null : u);
        if (w) {
          if (u !== null && !out.navigated) {
            if (sameOriginWindow(w)) { if (startedURLAllowed(u)) { try { w.location.assign(u); } catch (e) { /* refused */ } } }
            else namedOther(w, u);
          }
          return w;
        }
        // A top-level page's window.open() is handed the window of another view it opens: the one opened under the name before is used
        // again, else a new one is asked for within the user's activation (no URL: about:blank).
        var list = features === undefined || features === null ? null : OPEN_STRING(features);
        if (native.openReach(null, list)) {
          u = null;
          if (url !== undefined && url !== null && OPEN_STRING(url) !== '') {
            u = resolveURL(url);
            if (u === null || /^\s*javascript:/i.test(u)) return null;
          }
          if (native.sandboxFlags() & SANDBOX_POPUPS) {
            popupRefused("the frame that asked is sandboxed without 'allow-popups'", u === null ? 'about:blank' : u);
            return null;
          }
          var key = name === undefined ? '' : OPEN_STRING(name);
          w = openedGet(key);
          if (w) { openThere(w, u); return w; }
          w = native.openWindow(u === null ? 'about:blank' : u, key, true, null, null, list, undefined, undefined, false, true);
          if (typeof w !== 'object' || w === null) return null;
          openedPut(key, w);
          return w;
        }
        // Else no window of that name: a new top-level window, which a script opens only within a user's activation and without an
        // opener.  The window is not handed to the page (it is not in this view), so the page gets null.
        u = url !== undefined && url !== null && String(url) !== '' ? resolveURL(url) : null;
        if (u !== null && !/^\s*javascript:/i.test(u)) {
          if (native.sandboxFlags() & SANDBOX_POPUPS)
            popupRefused("the frame that asked is sandboxed without 'allow-popups'", u);
          else if (native.canOpenWindow())
            native.openWindow(u, name === undefined ? '' : OPEN_STRING(name), true, null, null, list);
        }
        return typeof nativeOpen === 'function' ? REFLECT_APPLY(nativeOpen, this, arguments) : null;
      });
    })();

  // The running CSS animations and transitions whose Animation objects a script may control (pause, play, seek, finish, cancel), by element
  // and serial.  A control holds or moves the state's time (on the script's clock) and drops its timers at once; one step after it (and after
  // the object's own events) sends the events of the change of phase it made (0 idle, 1 before, 2 active, 3 after) and sets the timers again.
  var motionStates = new SAFE_WEAK_MAP(), motionAsks = 0;
  function motionClock() { return PERFORMANCE_NOW ? PERFORMANCE_NOW() : 0; }
  function motionForget(element, state) {
    var states = WEAK_MAP_GET(motionStates, element);
    if (states && MAP_GET(states, state.serial) === state) MAP_DELETE(states, state.serial);
  }
  function motionKnow(element, state, serial) {
    var states;
    motionForget(element, state);
    state.serial = serial;
    if (!serial) return;
    states = WEAK_MAP_GET(motionStates, element);
    if (!states) { states = new SAFE_MAP(); WEAK_MAP_SET(motionStates, element, states); }
    MAP_SET(states, serial, state);
  }
  // The time the step takes: the native clock's, which the object's current time follows (it can stand behind the script's clock while no
  // frame is made), taken over by the state; the state's own when the native has none.
  function motionTime(state) {
    var live = state.off ? null : native.cssAnimationControl(state.element, state.serial, 0, 0);
    // (NaN: a progress timeline without a time.)
    if (typeof live === 'number' && live === live) {
      if (state.held >= 0) state.held = live;
      else state.origin = motionClock() - live;
    }
    return state.held >= 0 ? state.held : motionClock() - state.origin;
  }
  // Queues the cancel event of one the layout stopped; after its object's, for one a script controlled (whose object is told first).
  function motionSend(state, send) {
    if (state.over === 0) SET_TIMEOUT(send, 0);
    else SET_TIMEOUT(function () { SET_TIMEOUT(send, 0); }, 0);
  }
  // Calls send for each event a change from phase p to phase n sends, in order: 'run', 'start', 'end' or 'cancel', with the elapsed time of
  // the start of the active part (a) or of its end (z).
  function motionPhases(p, n, a, z, send) {
    if (n === 0) { if (p === 1 || p === 2) send('cancel', 0); return; }
    if (p === 0) { send('run', a); if (n >= 2) send('start', a); if (n === 3) send('end', z); return; }
    if (p === 1) { if (n >= 2) send('start', a); if (n === 3) send('end', z); return; }
    if (p === 2) { if (n === 1) send('end', a); else if (n === 3) send('end', z); return; }
    if (n < 3) send('start', z);
    if (n === 1) send('end', a);
  }
  cssMotionControlled = function cssMotionControlled(element, serial, how, time) {
    var states = WEAK_MAP_GET(motionStates, element), state = states ? MAP_GET(states, serial) : undefined;
    if (!state) return;
    time = +time;
    if (time !== time) time = 0;
    state.off = how === 'idle';
    state.over = how === 'paused' ? 1 : (how === 'running' ? 2 : 0);
    if (how === 'running') { state.held = -1; state.origin = motionClock() - time; }
    else state.held = time;
    state.wait = 0;
    state.control(state);
    // Each control asks for a step of its own, queued after the object's event of it; only the last one's runs.
    var asked = state.ask = ++motionAsks;
    PROMISE_THEN(PROMISE_RESOLVE(undefined), function () {
      SET_TIMEOUT(function () { if (state.ask !== asked) return; state.ask = 0; state.decide(state); }, 0);
    });
  };

  // CSS animation events (animationstart, animationiteration, animationend, animationcancel): the page tells, after each layout, which
  // elements have an animation (a name with @keyframes) and for how long; the events come at the animation's times, on the page's timers.
  if (!g.AnimationEvent) {
    class AnimationEvent extends Event {
      constructor(type, init = undefined) {
        super(type, init);
        init = init || {};
        hidden(this, '_name', init.animationName === undefined ? '' : String(init.animationName));
        hidden(this, '_elapsed', init.elapsedTime === undefined ? 0 : +init.elapsedTime);
        hidden(this, '_pseudo', init.pseudoElement === undefined ? '' : String(init.pseudoElement));
      }
      get animationName() { return this._name; }
      get elapsedTime() { return this._elapsed; }
      get pseudoElement() { return this._pseudo; }
    }
    tag(AnimationEvent, 'AnimationEvent');
    def(g, 'AnimationEvent', AnimationEvent);
  }
  // The name of the pseudo-element a number of the page's stands for (css.h's: ::before, ::after and the view transition's of a name), ''
  // for the element itself.
  function motionPseudoName(element, pseudo) {
    if (pseudo === 1) return '::before';
    if (pseudo === 2) return '::after';
    return (pseudo & 255) >= 4 && (pseudo & 255) <= 8 ? native.viewTransitionPseudoName(element, pseudo) : '';
  }
  (function () {
    var SAFE_ANIMATION_EVENT = g.AnimationEvent;
    var MAP_DELETE = UNCURRY(Map.prototype.delete), MAP_FOR_EACH = UNCURRY(Map.prototype.forEach), FLOOR = Math.floor;
    // The animations that run: the element, to what holds the state of each of its animations (by its name; a name that comes again in the same
    // list has the number of its place after it).  The hook runs in the layout, so it calls no method the page can replace and sets no index of
    // an array (a setter the page put on Array.prototype would run); its timers are fields of the state.
    var active = new SAFE_MAP(), pass = 0, waits = 0;
    // An animation of an element's ::before or ::after has its events sent to the element, naming the pseudo-element (the state's).
    function fire(element, type, state, seconds) {
      // While the rendering waits for a view transition's new state so do the events: a frame callback runs at the first update after.
      if (renderingHeld) {
        REQUEST_ANIMATION_FRAME(function () { fire(element, type, state, seconds); });
        return;
      }
      native.animationCatchUp();
      native.fire(element, new SAFE_ANIMATION_EVENT(type, { __proto__: null, bubbles: true, animationName: state.name, elapsedTime: seconds,
        pseudoElement: state.pseudo }), type);
    }
    // The frame that sends an animation's end also shows its element without it before the next task runs, so what a later task changes
    // starts its transitions from the value under the animation; a timer sends it here, in no frame, so an element with a transition is
    // laid out in a task of its own right after the event (a change its listeners made is in that layout, and starts none).
    var COMPUTED_STYLE = g.getComputedStyle, STYLE_VALUE = UNCURRY(g.CSSStyleDeclaration.prototype.getPropertyValue);
    function settle(element) {
      var duration = STYLE_VALUE(COMPUTED_STYLE(element), 'transition-duration');
      if (duration !== '' && duration !== '0s') native.nodeRect(element);
    }
    // Stops an animation that has not ended, in its delay too: its timers go, and it is cancelled at the time it has run (the event comes
    // after the layout, as the others do).
    function stop(element, state) {
      var seconds = elapsed(state) / 1000;
      state.wait = 0;
      CLEAR_TIMEOUT(state.start);
      CLEAR_TIMEOUT(state.end);
      CLEAR_TIMEOUT(state.iteration);
      MAP_DELETE(state.own.states, state.key);
      state.own.count--;
      if (state.own.count === 0 && MAP_GET(active, element) === state.own) MAP_DELETE(active, element);
      motionForget(element, state);
      state.gone = true;
      // One a script cancelled has its cancel event from the control.
      if (state.off) {
        if (typeof cssAnimLifecycleHook === 'function') cssAnimLifecycleHook(element, 'cancel');
        return;
      }
      // (On a progress timeline one that was before or in its active time.)
      if (!state.ended && (!state.progress || state.phase === 1 || state.phase === 2)) {
        state.phase = 0;
        if (typeof cssAnimLifecycleHook === 'function') cssAnimLifecycleHook(element, 'cancel');
        motionSend(state, function () { fire(element, 'animationcancel', state, seconds); });
      } else if (typeof cssAnimLifecycleHook === 'function') {
        cssAnimLifecycleHook(element, 'gone');
      }
    }
    // The time an animation has run, in milliseconds: it stands still while the animation is paused.
    function now() { return PERFORMANCE_NOW ? PERFORMANCE_NOW() : 0; }
    // (One on a progress timeline has no time here: its events say 0.)
    function elapsed(state) { return state.progress ? 0 : (state.held >= 0 ? state.held : now() - state.origin); }
    // The time of all its iterations (none for an infinite count), and the iteration it is in at a time it has run (0 before its delay).
    function span(state) { return state.duration === 0 ? 0 : (state.iterations >= 0 ? state.duration * state.iterations : Infinity); }
    function iteration(state, at) { return at > state.delay && state.duration > 0 ? FLOOR((at - state.delay) / state.duration) : 0; }
    // Whether it stands still: a script's pause or play wins over the style's animation-play-state until that changes.
    function stands(state) { return state.over === 1 || (state.over === 0 && state.paused); }
    // Sets the timer of the next iteration a started animation begins while it runs: the one after the last told, or at once the one it is
    // in when its time went past more than one (one event for them).
    function iterate(element, state) {
      var at, next;
      CLEAR_TIMEOUT(state.iteration);
      state.iteration = 0;
      if (stands(state) || state.ask || state.off || state.progress || !state.started || state.ended || !(state.duration > 0))
        return;
      at = elapsed(state);
      next = iteration(state, at);
      if (next <= state.iter) next = state.iter + 1;
      if (state.iterations >= 0 && next >= state.iterations)
        return;
      at = state.delay + state.duration * next - at;
      state.iteration = SET_PAGE_TIMEOUT(function () {
        state.iter = next;
        fire(element, 'animationiteration', state, state.duration * next / 1000);
        iterate(element, state);
      }, at > 0 ? at : 0);
    }
    // Sets an animation's timers for the time it has run: its start until its delay is over, and its iterations and end while it runs (a
    // paused one has none of them, and has its start only when its delay is already over, as its time does not move on to it).  A
    // negative delay starts it at once, that far into its iterations.
    function arm(element, state) {
      var at = elapsed(state), wait;
      // A control's step sets them; a cancelled one has none.
      if (state.ask || state.off) return;
      CLEAR_TIMEOUT(state.start);
      CLEAR_TIMEOUT(state.end);
      state.start = 0;
      state.end = 0;
      // A progress timeline's events come with its samples (op 7), not from timers.
      if (state.progress) {
        CLEAR_TIMEOUT(state.iteration);
        state.iteration = 0;
        return;
      }
      if (!state.started) {
        wait = state.delay - at;
        if (!stands(state) || wait <= 0)
          state.start = SET_PAGE_TIMEOUT(function () {
            var seconds = state.delay < 0 ? (-state.delay < span(state) ? -state.delay : span(state)) / 1000 : 0;
            if (state.again) seconds = span(state) / 1000;
            state.started = true;
            state.again = false;
            state.phase = 2;
            state.iter = iteration(state, elapsed(state));
            fire(element, 'animationstart', state, seconds);
            iterate(element, state);
          }, wait > 0 ? wait : 0);
      }
      if (!stands(state) && !state.ended && span(state) < Infinity) {
        wait = state.delay + span(state) - at;
        state.end = SET_PAGE_TIMEOUT(function () {
          state.ended = true;
          state.phase = 3;
          CLEAR_TIMEOUT(state.iteration);
          // Asked for before the event, so that it comes before any task its listeners ask for.
          SET_TIMEOUT(function () { settle(element); }, 0);
          if (!state.pseudo && typeof cssAnimLifecycleHook === 'function') cssAnimLifecycleHook(element, 'end', 0, state.name);
          fire(element, 'animationend', state, span(state) / 1000);
        }, wait > 0 ? wait : 0);
      }
      iterate(element, state);
    }
    // An animation named anew in a layout waits in a list of its own (the element with it) until the layout and its transitions end, so
    // that what the layout stops is cancelled before it starts, and its transitions start before it.  Then its timers are set: named in a
    // frame's rendering update, from that frame's time, which its style starts at; named in another layout, at once (a start with no delay
    // comes before the next frame, as the frame that starts it sends it) and again from the next frame's time, which its style starts at
    // (its time is pending until then), unless it is held.
    var fresh = null, freshLast = null;
    // Drops the timers of one a script controls, until its step.
    function halt(state) {
      CLEAR_TIMEOUT(state.start);
      CLEAR_TIMEOUT(state.iteration);
      CLEAR_TIMEOUT(state.end);
      state.start = state.iteration = state.end = 0;
    }
    // The step after a script's controls: the events of the change of phase (and of the iteration), then the timers again.
    function decide(state) {
      var element = state.element, phase = state.phase, total = span(state), at, next, a, turn = -1;
      if (state.gone && !state.off) return;
      if (state.progress) {
        // The phase and iteration are the last sample's; its events have no time.
        at = 0;
        total = 0;
        next = state.off ? 0 : state.nextPhase;
        if (state.off) state.nextPhase = 0;
        else if (phase === 2 && next === 2 && state.nextIter !== state.iter) turn = state.nextIter;
      } else {
        at = motionTime(state);
        next = state.off ? 0 : (at < state.delay ? 1 : (at >= state.delay + total ? 3 : 2));
        if (!state.off && phase === 2 && next === 2 && iteration(state, at) !== state.iter) turn = iteration(state, at);
      }
      a = state.delay < 0 ? -state.delay : 0;
      if (a > total) a = total;
      state.phase = next;
      if (!state.off) {
        state.started = next >= 2;
        state.ended = next === 3;
        state.again = false;
        if (next >= 2) state.iter = state.progress ? state.nextIter : iteration(state, at);
      }
      if (turn >= 0) fire(element, 'animationiteration', state, state.progress ? 0 : state.duration * turn / 1000);
      motionPhases(phase, next, a, total, function (kind, ms) {
        if (kind === 'start') fire(element, 'animationstart', state, ms / 1000);
        else if (kind === 'end') {
          SET_TIMEOUT(function () { settle(element); }, 0);
          if (!state.pseudo && typeof cssAnimLifecycleHook === 'function') cssAnimLifecycleHook(element, 'end', 0, state.name);
          fire(element, 'animationend', state, ms / 1000);
        } else if (kind === 'cancel') {
          var active = at - state.delay;
          fire(element, 'animationcancel', state, (active < 0 ? 0 : (active > total ? total : active)) / 1000);
        }
      });
      if (state.gone || state.off || state.ask || MAP_GET(state.own.states, state.key) !== state) return;
      arm(element, state);
      if (!state.pseudo && typeof cssAnimLifecycleHook === 'function') cssAnimLifecycleHook(element, 'rearm', 0, state.name);
    }
    // The step of a progress timeline's sample, once however many samples come before it.
    function stepLater(state) {
      state.stepping = true;
      SET_TIMEOUT(function () { state.stepping = false; decide(state); }, 0);
    }
    function begin(element, holder, key, name, delay, duration, iterations, paused, serial, pseudo) {
      var state = { name: name, pseudo: pseudo, key: key, own: holder, pass: pass, start: 0, end: 0, iteration: 0, iter: 0, started: false, ended: false, again: false,
        delay: delay, duration: duration, iterations: iterations, paused: paused, origin: now(), held: paused ? 0 : -1, wait: 0,
        element: element, serial: 0, phase: 0, over: 0, off: false, gone: false, ask: 0, control: halt, decide: decide,
        progress: duration < 0, nextPhase: 0, nextIter: 0, stepping: false };
      var item = { element: element, state: state, next: null };
      motionKnow(element, state, serial);
      MAP_SET(holder.states, key, state);
      holder.count++;
      if (freshLast === null) fresh = item; else freshLast.next = item;
      freshLast = item;
    }
    function run(element, state) {
      var frame = native.frameTime(), token;
      if (state.progress) return;
      if (frame >= 0) {
        if (state.held < 0) state.origin = frame;
        if (state.phase === 0 && elapsed(state) < state.delay) state.phase = 1;
        arm(element, state);
        return;
      }
      token = state.wait = ++waits;
      arm(element, state);
      REQUEST_ANIMATION_FRAME(function (time) {
        if (state.wait !== token) return;
        state.wait = 0;
        if (state.held >= 0) return;
        state.origin = time;
        if (state.phase === 0 && elapsed(state) < state.delay) state.phase = 1;
        arm(element, state);
      });
    }
    // Sets the timers of the animations named anew, in the order they were named (one stopped since is gone from its element).
    function release() {
      var item = fresh;
      fresh = null;
      freshLast = null;
      for (; item !== null; item = item.next)
        if (MAP_GET(item.state.own.states, item.state.key) === item.state) run(item.element, item.state);
    }
    // The animations to stop are taken first, in a list of their own (with their element), then stopped: all of an element (op 4), or the
    // ones the layout did not name (op 2).  The functions are made once, as they run in each layout.
    var taken = null, takenLast = null, takenElement = null;
    function take(s) {
      var item = { element: takenElement, state: s, next: null };
      if (takenLast === null) taken = item; else takenLast.next = item;
      takenLast = item;
    }
    function takeUnnamed(s) { if (s.pass !== pass) take(s); }
    function takeHolder(h, element) { takenElement = element; MAP_FOR_EACH(h.states, takeUnnamed); }
    function stopTaken() {
      var item = taken;
      taken = null;
      takenLast = null;
      takenElement = null;
      for (; item !== null; item = item.next) stop(item.element, item.state);
    }
    // A transition of the page's transforms runs: a frame callback notes the elements' changes (so that the frame computes their styles again) until none runs.
    // When only animations that turn run, the next frame is asked for at their next step (a timer), not at once.
    var pumping = false, resting = 0;
    function wake() { resting = 0; REQUEST_ANIMATION_FRAME(pump); }
    function pump() {
      var rest = native.animationTick();
      if (rest === true) REQUEST_ANIMATION_FRAME(pump);
      else if (rest) resting = SET_TIMEOUT(wake, rest);
      else pumping = false;
    }
    native.setAnimationHook(function (op, element, name, delay, duration, iterations, serial) {
      var state, holder, key, prefix, n, flag, pseudo, paused;
      // The pseudo-element the animation is of stands above the op.
      pseudo = element ? motionPseudoName(element, op >> 4) : '';
      op &= 15;
      paused = op >= 8;
      if (paused) op -= 8;
      // The times come from single floats: they are taken to the microsecond, as the page wrote them.
      delay = FLOOR(delay * 1000 + 0.5) / 1000;
      duration = FLOOR(duration * 1000 + 0.5) / 1000;
      if (op === 3 || op === 5) {
        // A transition that runs does not wait for the step of the ones that turn.
        if (op === 3 && resting) { CLEAR_TIMEOUT(resting); wake(); }
        else if (!pumping) { pumping = true; REQUEST_ANIMATION_FRAME(pump); }
        return;
      }
      // A sample of a progress timeline gave one (its serial is in delay) another phase (in duration) or iteration.
      if (op === 7) {
        holder = WEAK_MAP_GET(motionStates, element);
        state = holder ? MAP_GET(holder, delay) : undefined;
        if (!state || !state.progress) return;
        state.nextPhase = duration;
        state.nextIter = iterations;
        if (!state.stepping) stepLater(state);
        return;
      }
      // A layout begins (animations named in one that did not end start now, not to be lost).
      if (op === 0) { release(); pass++; return; }
      // An element named with op 4 went out of the document since the last layout: what it ran is cancelled, and its animations start anew.
      if (op === 1 || op === 4) {
        holder = MAP_GET(active, element);
        if (op === 4 && holder) {
          takenElement = element;
          MAP_FOR_EACH(holder.states, take);
          stopTaken();
          holder = undefined;
        }
        if (!holder) {
          holder = { states: new SAFE_MAP(), count: 0 };
          MAP_SET(active, element, holder);
        }
        // The animation of the name: the first not yet named in this layout (a name twice in a list has the number of its place after it).
        // A pseudo-element's are apart from the element's of the same name.
        n = 0;
        prefix = pseudo ? pseudo + '\u0001' : '';
        key = prefix + name;
        state = MAP_GET(holder.states, key);
        while (state && state.pass === pass) {
          n++;
          key = prefix + name + '\u0000' + n;
          state = MAP_GET(holder.states, key);
        }
        if (state) {
          state.pass = pass;
          // A new clock of the same name is one no script has controlled.
          if (serial && serial !== state.serial) {
            if (state.serial) { state.off = false; state.over = 0; }
            motionKnow(element, state, serial);
          }
          // Paused, its time is held; running again, it goes on from there.  A new delay, duration or count is taken from the time it has
          // run (one that had ended and now has time left starts again).  Its timers are set again for the time it has run.
          if (state.paused !== paused || state.delay !== delay || state.duration !== duration || state.iterations !== iterations) {
            flag = undefined;
            if (state.paused !== paused) {
              flag = paused;
              state.over = 0;
              if (paused) { if (state.held < 0) state.held = now() - state.origin; }
              else if (state.held >= 0) { state.origin = now() - state.held; state.held = -1; }
              state.paused = paused;
            }
            state.delay = delay;
            state.duration = duration;
            state.progress = duration < 0;
            state.iterations = iterations;
            if (!state.progress && state.ended && elapsed(state) < delay + span(state)) { state.ended = false; state.started = false; state.again = true; }
            arm(element, state);
            if (!state.pseudo && typeof cssAnimLifecycleHook === 'function') cssAnimLifecycleHook(element, 'sync', flag, state.name);
          }
          return;
        }
        begin(element, holder, key, name, delay, duration, iterations, paused, serial, pseudo);
        return;
      }
      // The transitions of the layout have started, whose events come before an animation's of the same time: the animations it named anew start.
      if (op === 6) { release(); return; }
      // The end of a layout: the animations it did not report are gone.
      MAP_FOR_EACH(active, takeHolder);
      stopTaken();
    });
  })();
  // CSS transition events (transitionrun, transitionstart, transitionend, transitioncancel): after each layout the page compares, natively, the value of
  // each property of the elements that have a transition with the one the layout before gave; only a property that changed calls this (op 1), and a layout
  // ends with a call (op 2) only while transitions run, to drop the ones whose property the layout no longer gives (no value is moved between: the events
  // are the transition).  The built-ins are the ones taken before any script of the page ran.
  if (!g.TransitionEvent) {
    class TransitionEvent extends Event {
      constructor(type, init = undefined) {
        super(type, init);
        init = init || {};
        hidden(this, '_property', init.propertyName === undefined ? '' : String(init.propertyName));
        hidden(this, '_elapsed', init.elapsedTime === undefined ? 0 : +init.elapsedTime);
        hidden(this, '_pseudo', init.pseudoElement === undefined ? '' : String(init.pseudoElement));
      }
      get propertyName() { return this._property; }
      get elapsedTime() { return this._elapsed; }
      get pseudoElement() { return this._pseudo; }
    }
    tag(TransitionEvent, 'TransitionEvent');
    def(g, 'TransitionEvent', TransitionEvent);
  }
  (function () {
    var SAFE_TRANSITION_EVENT = g.TransitionEvent;
    var MAP_DELETE = UNCURRY(Map.prototype.delete), MAP_FOR_EACH = UNCURRY(Map.prototype.forEach);
    var MAP_SIZE = UNCURRY(Object.getOwnPropertyDescriptor(Map.prototype, 'size').get);
    // The transitions that run: the element, to the properties (by number) of it, to the state of the transition.
    var running = new SAFE_MAP(), runningCount = 0, waits = 0;
    function fire(element, type, state, seconds) {
      native.animationCatchUp();
      native.fire(element, new SAFE_TRANSITION_EVENT(type, { __proto__: null, bubbles: true, propertyName: state.name, elapsedTime: seconds,
        pseudoElement: state.pseudo }), type);
    }
    function setLive() { native.setTransitionLive(runningCount > 0); }
    // Takes a transition out of the ones that run.
    function remove(element, number) {
      var properties = MAP_GET(running, element);
      if (!properties) return;
      MAP_DELETE(properties, number);
      runningCount--;
      if (MAP_SIZE(properties) === 0) MAP_DELETE(running, element);
      if (runningCount === 0) setLive();
    }
    // The elapsedTime of transitionrun and transitionstart: min(max(-delay, 0), duration), in seconds.
    function initialElapsed(delay, duration) {
      var active = delay < 0 ? -delay : 0;
      if (active > duration) active = duration;
      return active / 1000;
    }
    // The elapsedTime of transitioncancel: active time elapsed since the end of delay, clamped to [0, duration], in seconds.
    function cancelElapsed(state) {
      var active = (state.held >= 0 ? state.held : motionClock() - state.origin) - state.delay;
      if (active < 0) active = 0;
      if (active > state.duration) active = state.duration;
      return active / 1000;
    }
    // Stops a transition that runs: its timers go, and it is cancelled.
    function stop(element, number, state) {
      var seconds = cancelElapsed(state);
      CLEAR_TIMEOUT(state.run);
      CLEAR_TIMEOUT(state.start);
      CLEAR_TIMEOUT(state.end);
      state.run = state.start = state.end = state.wait = 0;
      remove(element, number);
      motionForget(element, state);
      state.gone = true;
      if (typeof cssAnimLifecycleHook === 'function') cssAnimLifecycleHook(element, 'cancel');
      // One a script cancelled has its cancel event from the control.
      if (state.off) return;
      state.phase = 0;
      motionSend(state, function () { fire(element, 'transitioncancel', state, seconds); });
    }
    // Drops the timers of one a script controls, until its step; the run, and a start with no delay, still come.
    function halt(state) {
      CLEAR_TIMEOUT(state.end);
      state.end = 0;
      if (state.delay > 0 && state.start !== -1) { CLEAR_TIMEOUT(state.start); state.start = 0; }
      state.due = state.held >= 0 ? Infinity : state.origin + state.delay + state.duration;
    }
    // Puts a transition among the ones that run (unless a newer one of the property does).
    function keep(element, number, state) {
      var properties = MAP_GET(running, element);
      if (!properties) { properties = new SAFE_MAP(); MAP_SET(running, element, properties); }
      if (MAP_GET(properties, number)) return;
      MAP_SET(properties, number, state);
      runningCount++;
      if (runningCount === 1) setLive();
    }
    // The step after a script's controls: the events of the change of phase, then the timers again.
    function decide(state) {
      var element = state.element, number = state.number, phase = state.phase, at, next, properties;
      if (state.gone && !state.off) return;
      at = motionTime(state);
      next = state.off ? 0 : (at < state.delay ? 1 : (at >= state.delay + state.duration ? 3 : 2));
      state.phase = next;
      if (!state.gone) {
        properties = MAP_GET(running, element);
        if (state.off || next === 3) {
          if (properties && MAP_GET(properties, number) === state) remove(element, number);
        } else keep(element, number, state);
        if (next === 3) {
          motionForget(element, state);
          CLEAR_TIMEOUT(state.start);
          state.start = state.end = -1;
        } else if (!state.off) {
          state.start = next >= 2 ? -1 : 0;
          state.end = 0;
        }
      }
      motionPhases(phase, next, initialElapsed(state.delay, state.duration) * 1000, state.duration, function (kind, ms) {
        if (kind === 'run') {
          CLEAR_TIMEOUT(state.run);
          state.run = 0;
          fire(element, 'transitionrun', state, ms / 1000);
        } else if (kind === 'start') fire(element, 'transitionstart', state, ms / 1000);
        else if (kind === 'end') {
          if (!state.pseudo && typeof cssAnimLifecycleHook === 'function') cssAnimLifecycleHook(element, 'end', 1, state.name);
          fire(element, 'transitionend', state, ms / 1000);
        } else {
          var active = at - state.delay;
          fire(element, 'transitioncancel', state, (active < 0 ? 0 : (active > state.duration ? state.duration : active)) / 1000);
        }
      });
      properties = MAP_GET(running, element);
      if (state.gone || state.off || state.ask || next === 3 || state.held >= 0 || !properties || MAP_GET(properties, number) !== state)
        return;
      arm(element, number, state, state.delay, state.duration, at);
      if (!state.pseudo && typeof cssAnimLifecycleHook === 'function') cssAnimLifecycleHook(element, 'rearm', 1, state.name);
    }
    // It runs at once.  Begun in a frame's rendering update, its start and end are timed from that frame's time, which its style starts
    // at; begun in another layout, at once (a start with no delay comes before the next frame, as the frame that starts it sends it) and
    // again from the next frame's time, which its style starts at (its time is pending until then).
    function begin(element, name, number, delay, duration, serial) {
      var properties = MAP_GET(running, element), state = { name: name, pseudo: motionPseudoName(element, number >> 16), delay: delay, duration: duration, origin: 0, run: 0, start: 0, end: 0, wait: 0, due: 0,
        held: -1, element: element, number: number, serial: 0, phase: 0, over: 0, off: false, gone: false, ask: 0, control: halt, decide: decide },
        token, frame, initial = initialElapsed(delay, duration), states = WEAK_MAP_GET(motionStates, element);
      // A cancelled transition of the property is not brought back any more.
      if (states) MAP_FOR_EACH(states, function (other) { if (other.number === number && other.off) MAP_DELETE(states, other.serial); });
      motionKnow(element, state, serial);
      if (!properties) { properties = new SAFE_MAP(); MAP_SET(running, element, properties); }
      MAP_SET(properties, number, state);
      runningCount++;
      if (runningCount === 1) setLive();
      state.run = SET_TIMEOUT(function () { if (state.phase === 0) state.phase = 1; fire(element, 'transitionrun', state, initial); }, 0);
      frame = native.frameTime();
      if (frame >= 0) {
        arm(element, number, state, delay, duration, PERFORMANCE_NOW ? PERFORMANCE_NOW() - frame : 0);
        return;
      }
      arm(element, number, state, delay, duration, 0);
      token = state.wait = ++waits;
      REQUEST_ANIMATION_FRAME(function (frame) {
        if (state.wait !== token) return;
        state.wait = 0;
        arm(element, number, state, delay, duration, PERFORMANCE_NOW ? PERFORMANCE_NOW() - frame : 0);
      });
    }
    // Sets the timers of a transition's start and end for the time it has run (past), the ones that have not come (-1 is one that has):
    // a start with no delay is kept where it was set first.
    function arm(element, number, state, delay, duration, past) {
      var now = PERFORMANCE_NOW ? PERFORMANCE_NOW() : 0, initial = initialElapsed(delay, duration);
      if (state.ask || state.off || state.held >= 0) return;
      state.origin = now - past;
      if (state.start === 0 || (state.start !== -1 && delay > 0)) {
        CLEAR_TIMEOUT(state.start);
        state.start = SET_PAGE_TIMEOUT(function () { state.start = -1; state.phase = 2; fire(element, 'transitionstart', state, initial); }, delay - past > 0 ? delay - past : 0);
      }
      if (state.end === -1)
        return;
      CLEAR_TIMEOUT(state.end);
      // When it ends, by the script's clock.
      state.due = now + delay + duration - past;
      state.end = SET_PAGE_TIMEOUT(function () {
        state.end = -1;
        state.phase = 3;
        remove(element, number);
        motionForget(element, state);
        if (!state.pseudo && typeof cssAnimLifecycleHook === 'function') cssAnimLifecycleHook(element, 'end', 1, state.name);
        fire(element, 'transitionend', state, duration / 1000);
      }, delay + duration - past > 0 ? delay + duration - past : 0);
    }
    native.setTransitionHook(function (op, element, name, number, delay, duration, serial) {
      var properties, state, first, last, item;
      if (op === 1) {
        properties = MAP_GET(running, element);
        state = properties ? MAP_GET(properties, number) : undefined;
        if (state) stop(element, number, state);
        begin(element, name, number, delay, duration, serial);
        return;
      }
      // The end of a layout: the transitions whose property the layout did not give are gone (taken first, in a list of their own, then stopped).
      first = null;
      last = null;
      MAP_FOR_EACH(running, function (properties, element) {
        MAP_FOR_EACH(properties, function (state, number) {
          if (native.transitionSeen(element, number)) return;
          // One whose end has come (within a millisecond: its timer is of the script's clock, the layout's of the frames') ends by
          // its timer: a display that went to none at the end of its transition is no cancellation.
          if (state.held < 0 && state.end !== -1 && state.wait === 0 && PERFORMANCE_NOW && PERFORMANCE_NOW() + 1 >= state.due) return;
          item = { element: element, number: number, state: state, next: null };
          if (last === null) first = item; else last.next = item;
          last = item;
        });
      });
      for (item = first; item !== null; item = item.next) stop(item.element, item.number, item.state);
    });
  })();
    // What a window shows another that may not reach it (an opaque origin, another origin): postMessage, closed and the window's own names, and nothing else.
    // Nothing here reads or calls the other window's own objects, and the built-ins used are the ones taken before any script of the page ran (head.js): the window
    // acts on the other only through the natives, which give back primitives and objects of this window.
    // Whether k is the index of one of the frames of the window w.
    function viewIndex(w, k) { return typeof k === 'string' && String(+k >>> 0) === k && +k < native.windowFrame(w); }
    function viewNamed(k) {
      return k === 'postMessage' || k === 'closed' || k === 'window' || k === 'self' || k === 'frames' || k === 'parent' || k === 'top' || k === 'opener' || k === 'length' ||
        k === 'focus' || k === 'blur' || k === 'close' || k === 'location';
    }
    function viewShown(w, k) { return viewIndex(w, k) || viewNamed(k); }
    function viewBlocked() { return new SAFE_DOM_EXCEPTION('A frame may not reach into a cross-origin frame.', 'SecurityError'); }
    function viewNoop() {}
    // Location's navigation of the window w, as the window whose script asked (what names the setter or the method for the error).
    function viewNavigate(w, url, replacing, what) {
      var place = `${url}`, refusal = native.windowNavigate(w, place, replacing);
      if (refusal < 0) throw new SAFE_DOM_EXCEPTION(what + ": '" + place + "' is not a valid URL.", 'SyntaxError');
      if (refusal > 0) {
        if (NAVIGATION_REFUSALS[refusal] !== null)
          console.error('Navigation of a frame of another origin was refused: ' + NAVIGATION_REFUSALS[refusal]);
        throw new SAFE_DOM_EXCEPTION(what + ": This window is not allowed to send that frame to '" + place + "'.", 'SecurityError');
      }
    }
    // The Location of the window w as a window that may not reach it sees it (HTML's cross-origin properties): its href can only be set
    // and its replace() called; anything else is refused.
    function viewLocation(w) {
      var replace = { replace(url) { viewNavigate(w, url, true, "Failed to execute 'replace' on 'Location'"); } }.replace, loc;
      loc = new SAFE_PROXY(OBJECT_CREATE(null), {
        __proto__: null,
        get: function (t, k) {
          if (k === 'replace') return replace;
          if (k === 'then') return undefined;
          if (k === SYMBOL_TO_STRING_TAG) return 'Location';
          throw viewBlocked();
        },
        set: function (t, k, v) {
          if (k !== 'href') throw viewBlocked();
          viewNavigate(w, v, false, "Failed to set the 'href' property on 'Location'");
          return true;
        },
        has: function () { throw viewBlocked(); },
        ownKeys: function () { return []; },
        getOwnPropertyDescriptor: function () { throw viewBlocked(); },
        defineProperty: function () { throw viewBlocked(); },
        deleteProperty: function () { throw viewBlocked(); },
        getPrototypeOf: function () { return null; },
        setPrototypeOf: function () { return false; },
        preventExtensions: function () { return false; },
        isExtensible: function () { return true; }
      });
      return loc;
    }
    // The window's location set: its href set.
    function viewSet(w, k, v) {
      if (k !== 'location') throw viewBlocked();
      viewNavigate(w, v, false, "Failed to set the 'location' property on 'Window'");
      return true;
    }
    // The value of a shown name of the window w; self is the view or proxy of w, post its postMessage, and loc(w) its location.
    function viewGet(w, k, self, post, loc) {
      if (k === 'postMessage') return post;
      if (k === 'location') return loc(w);
      if (k === 'closed') return native.windowClosed(w);
      if (k === 'window' || k === 'self' || k === 'frames') return self;
      if (k === 'parent' || k === 'top') return native.windowRelative(w, k === 'top' ? 1 : 0);
      if (k === 'opener') return null;
      if (k === 'length') return native.windowFrame(w);
      if (viewIndex(w, k)) return native.windowFrame(w, +k);
      if (k === 'focus' || k === 'blur' || k === 'close') return viewNoop;
      if (k === SYMBOL_TO_STRING_TAG) return 'Window';
      if (k === 'then') return undefined;
      throw viewBlocked();
    }
    // The window an <iframe> element gives when its document is of another origin, or of an opaque one (contentWindow, and the source of the
    // messages its document posts), is one proxy that follows the element's current document and shows postMessage and little else.
    // The element keeps its proxy (bind/frame.c), and the proxy keeps the methods it binds to its current window.  Once the element has
    // given the proxy as the frame's window, it goes on following the frame when the frame is of another agent too.
    (function () {
      // shown is the window that already stands for the frame in scripts (none: the proxy made here).
      native.setFrameProxyMaker(function (element, shown) {
        var proxy, me, far = null, boundWindow = null, bound = null, post, locWindow = null, locView = null;
        // The window of this heap the frame shows now, or null; far is then its proxy of another agent's window, or null.
        function current() {
          var r, w = null;
          far = null;
          // False once the element left its document, was put back, or the parent's document ended.
          if (native.frameHolds(element, me)) {
            r = native.frameRemote(element);
            if (r !== undefined) far = r;
            else w = native.frameGlobal(element);
          }
          // What was kept for a window the frame no longer shows here is let go.
          if (w === null) {
            boundWindow = bound = null;
            if (locWindow !== null) locWindow = locView = null;
          }
          return w;
        }
        // Whether the element's window now (w) is out of this window's reach: a frame that is gone shows the same as one of another origin.
        function outside(w) { return w === null || native.windowOutOfReach(w); }
        // A method of the window, bound to it (the same function each time while the window stays the frame's).
        // The name test reads the function's own name; the window is one this window reaches, whose scripts it already trusts as its own.
        function method(w, v) {
          var b;
          if (typeof v !== 'function' || /^[A-Z]/.test(v.name || '')) return v;
          if (boundWindow !== w) { boundWindow = w; bound = new SAFE_MAP(); }
          b = MAP_GET(bound, v);
          if (!b) { b = function () { return REFLECT_APPLY(v, w, arguments); }; MAP_SET(bound, v, b); }
          return b;
        }
        // The location of a window it may not reach, or of none (w is null): the same while the window stays the frame's.
        function location(w) { if (locView === null || locWindow !== w) { locWindow = w; locView = viewLocation(w); } return locView; }
        // The postMessage this window gives for a window it may not reach: it posts to whichever window the element shows when it is called.
        post = function postMessage(message, options) {
          var w = current(), r = far;
          if (r !== null) REFLECT_APPLY(REFLECT_GET(r, 'postMessage'), r, arguments);
          else if (w !== null) native.windowPost(w, message, options, arguments.length > 2 ? arguments[2] : undefined);
        };
        // What a frame that shows no window here gives: what a closed window does, and postMessage that does nothing.
        function absent(k) {
          if (k === 'closed') return !native.frameHolds(element, me);
          if (k === 'postMessage') return post;
          if (k === 'window' || k === 'self' || k === 'frames') return me;
          if (k === 'length') return 0;
          if (k === 'parent' || k === 'top' || k === 'opener') return null;
          if (k === 'location') return location(null);
          if (k === 'focus' || k === 'blur' || k === 'close') return viewNoop;
          if (k === 'then') return undefined;
          if (k === SYMBOL_TO_STRING_TAG) return 'Window';
          throw viewBlocked();
        }
        // Each trap asks for the window first; a proxy of another agent's window is copied at once, as later reads may run script.
        proxy = new SAFE_PROXY(OBJECT_CREATE(null), {
          __proto__: null,
          get: function (t, k) {
            var w = current(), r = far;
            if (r !== null) return (k === 'window' || k === 'self' || k === 'frames') ? me : REFLECT_GET(r, k);
            if (w === null) return absent(k);
            if (native.windowOutOfReach(w)) return viewGet(w, k, me, post, location);
            if (k === 'window' || k === 'self' || k === 'frames') return me;
            return method(w, REFLECT_GET(w, k));
          },
          set: function (t, k, v) {
            var w = current(), r = far;
            if (r !== null) return REFLECT_SET(r, k, v);
            // With no window, only a location is taken, and only read as text.
            if (w === null) { if (k !== 'location') throw viewBlocked(); `${v}`; return true; }
            if (native.windowOutOfReach(w)) return viewSet(w, k, v);
            return REFLECT_SET(w, k, v);
          },
          has: function (t, k) {
            var w = current(), r = far;
            if (r !== null) return REFLECT_HAS(r, k);
            if (w === null) return viewNamed(k);
            return native.windowOutOfReach(w) ? viewShown(w, k) : REFLECT_HAS(w, k);
          },
          ownKeys: function () { var w = current(); return outside(w) ? [] : REFLECT_OWN_KEYS(w); },
          getOwnPropertyDescriptor: function (t, k) {
            var w = current(), d;
            if (far !== null) throw viewBlocked();
            if (outside(w)) return undefined;
            d = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(w, k);
            if (d) d.configurable = true;
            return d;
          },
          defineProperty: function (t, k, d) { var w = current(); if (outside(w)) throw viewBlocked(); return REFLECT_DEFINE_PROPERTY(w, k, d); },
          deleteProperty: function (t, k) { var w = current(); if (outside(w)) throw viewBlocked(); return REFLECT_DELETE_PROPERTY(w, k); },
          getPrototypeOf: function () { var w = current(); return outside(w) ? null : REFLECT_GET_PROTOTYPE_OF(w); },
          setPrototypeOf: function () { return false; },
          preventExtensions: function () { return false; },
          isExtensible: function () { return true; }
        });
        me = shown || proxy;
        return proxy;
      });
    })();
    // A window with an opaque origin (a sandboxed frame without allow-same-origin) and the windows around it see each other only through
    // a restricted view: postMessage, closed and the window's own names.  The same view is the event source of the messages one sends the other.
    (function () {
      var views = new SAFE_WEAK_MAP();
      // w itself is only given to the natives; none of its properties is read here.
      function wrap(w) {
        var view = WEAK_MAP_GET(views, w), post, loc = null;
        if (view) return view;
        post = function postMessage(message, options) { native.windowPost(w, message, options, arguments.length > 2 ? arguments[2] : undefined); };
        view = new SAFE_PROXY(OBJECT_CREATE(null), {
          __proto__: null,
          get: function (t, k) { return viewGet(w, k, view, post, function () { return loc || (loc = viewLocation(w)); }); },
          set: function (t, k, v) { return viewSet(w, k, v); },
          has: function (t, k) { return viewShown(w, k); },
          ownKeys: function () { return []; },
          getPrototypeOf: function () { return null; },
          setPrototypeOf: function () { return false; },
          defineProperty: function () { throw viewBlocked(); },
          deleteProperty: function () { throw viewBlocked(); },
          getOwnPropertyDescriptor: function () { return undefined; },
          preventExtensions: function () { return false; },
          isExtensible: function () { return true; }
        });
        WEAK_MAP_SET(views, w, view);
        return view;
      }
      native.setWindowWrapper(wrap);
      if (!('origin' in g)) OBJECT_DEFINE_PROPERTY(g, 'origin', { get: function () { return String(native.origin()); }, configurable: true, enumerable: true });
    })();
    // Whether a link with the download attribute to u is saved: only where the browser saves files, and only a blob: or data: URL
    // or one of the document's own origin (a link to another origin is followed as any link).
    var LINK_HAS_ATTRIBUTE = UNCURRY(Element.prototype.hasAttribute), LINK_GET_ATTRIBUTE = UNCURRY(Element.prototype.getAttribute);
    function savable(u) {
      var parts, own;
      if (!native.downloads()) return false;
      parts = parseURL(u);
      if (!parts) return false;
      if (parts[2] === 'blob:' || parts[2] === 'data:') return true;
      own = SAFE_STRING(native.origin());
      return own !== 'null' && parts[1] === own;
    }
    // A link a script or a user clicks (an a or area element, or SVG's a) navigates; a download link fires its navigate event and,
    // unless that was cancelled, saves what it names.
    native.setHyperlinkFollower(function (link, user, apart) {
      var svg = link.namespaceURI === 'http://www.w3.org/2000/svg', href, target, u, download;
      href = link.getAttribute('href');
      if (href === null && svg) href = link.getAttributeNS('http://www.w3.org/1999/xlink', 'href');
      if (href === null) return;
      if (link.ownerDocument !== g.document) return;
      if (!link.isConnected && !svg && link.localName === 'area') return;
      target = native.elementTarget(link, null);
      u = resolveURL(href);
      if (u === null) return;
      // The person asked for the link in a window behind the page: whatever its target and download say, and only where the program opens
      // windows (nothing is put in place of this page).
      if (apart === true) {
        if (/^javascript:/i.test(u) || !native.canOpenWindow()) return;
        openNew('', u, true,
            { rel: OPEN_GET_ATTRIBUTE(link, 'rel'), policy: svg ? null : OPEN_GET_ATTRIBUTE(link, 'referrerpolicy'), background: true });
        return;
      }
      download = !svg && LINK_HAS_ATTRIBUTE(link, 'download') && !/^javascript:/i.test(u) ? LINK_GET_ATTRIBUTE(link, 'download') : null;
      if (download !== null && !savable(u)) download = null;
      if (download !== null) {
        fireNavigate({ type: 'push', url: takeDirective(u)[0], navState: null, sameDocument: false, sourceElement: link, downloadRequest: download });
        return;
      }
      if (target !== null && !/^\s*(_self)?\s*$/i.test(target) && !(/^\s*_(top|parent)\s*$/i.test(target) && g.top === g)) {
        navigateTarget(target, u, link, undefined, user === true,
            { rel: OPEN_GET_ATTRIBUTE(link, 'rel'), policy: svg ? null : OPEN_GET_ATTRIBUTE(link, 'referrerpolicy') });
        return;
      }
      navigateTo(u, { history: 'auto', navState: null, sourceElement: link, user: user === true });
    });

    // A form's submission navigates to its action: GET with the entries as the query, POST with them as the
    // navigate event's formData (before the load event finishes, in place of the current entry), as a task.  requestSubmit() fires the submit event first, which a listener may cancel.
    // The built-ins and the DOM members a submission reads, taken before any script of the page runs (a page may replace the globals
    // and the members of the prototypes; a form is submitted as its own state says all the same).
    var SUBMIT_UNCURRY = Function.prototype.bind.bind(Function.prototype.call);
    var SUBMIT_GET_ATTRIBUTE = SUBMIT_UNCURRY(Element.prototype.getAttribute), SUBMIT_HAS_ATTRIBUTE = SUBMIT_UNCURRY(Element.prototype.hasAttribute);
    var SUBMIT_IS_CONNECTED = SUBMIT_UNCURRY(Object.getOwnPropertyDescriptor(Node.prototype, 'isConnected').get);
    var SUBMIT_PARENT_NODE = SUBMIT_UNCURRY(Object.getOwnPropertyDescriptor(Node.prototype, 'parentNode').get);
    var SUBMIT_NODE_TYPE = SUBMIT_UNCURRY(Object.getOwnPropertyDescriptor(Node.prototype, 'nodeType').get);
    var SUBMIT_LOCAL_NAME = SUBMIT_UNCURRY(Object.getOwnPropertyDescriptor(Element.prototype, 'localName').get);
    var SUBMIT_NAMESPACE_URI = SUBMIT_UNCURRY(Object.getOwnPropertyDescriptor(Element.prototype, 'namespaceURI').get);
    var SUBMIT_LOWER = SUBMIT_UNCURRY(String.prototype.toLowerCase), SUBMIT_STRING = String;
    var SUBMIT_REPLACE = SUBMIT_UNCURRY(String.prototype.replace);
    var SUBMIT_INDEX_OF = SUBMIT_UNCURRY(String.prototype.indexOf), SUBMIT_SLICE = SUBMIT_UNCURRY(String.prototype.slice);
    var SUBMIT_SET_TIMEOUT = SET_TIMEOUT;
    var shared = native.shared;
    // The entries of a form submitted with a submitter (an array of [name, string or File]); null when the form's entry list is
    // being built already, which ends the submission.
    function formEntries(form, submitter) {
      if (typeof shared.entryList !== 'function') return [];
      return shared.entryList(form, submitter, native.formCharset(form));
    }
    // The action URL with its query replaced (its fragment is kept), made of the built-ins above: the URL checked and sent is the
    // action's own, whatever the page made of String's prototype.
    function withQuery(url, query) {
      var i = SUBMIT_INDEX_OF(url, '#'), hash = i < 0 ? '' : SUBMIT_SLICE(url, i), base = i < 0 ? url : SUBMIT_SLICE(url, 0, i);
      i = SUBMIT_INDEX_OF(base, '?');
      return (i < 0 ? base : SUBMIT_SLICE(base, 0, i)) + '?' + query + hash;
    }
    // The entries as the query of a GET.
    function entriesQuery(form, list) {
      var pairs = [], i, e;
      for (i = 0; i < list.length; i++) { e = list[i]; pairs[i] = [e[0], typeof e[1] === 'string' ? e[1] : e[1].name]; }
      return native.formQuery(form, pairs);
    }
    // A submission through the form's submit event (a button, the keyboard, requestSubmit()) replaces what the form had
    // planned, even for another window, as browsers do when a click's listener calls submit() before the button's own
    // submission; submit() replaces only what was planned for the same window, so one form may send to several frames
    // (https://html.spec.whatwg.org/multipage/form-control-infrastructure.html#form-submission-algorithm, the form's planned
    // navigation).
    var FORM_TURNS = new SAFE_WEAK_MAP();
    function submitForm(form, submitter, user, evented = false) {
      function attr(name, own) {
        return submitter && SUBMIT_HAS_ATTRIBUTE(submitter, name) ? SUBMIT_GET_ATTRIBUTE(submitter, name) : SUBMIT_GET_ATTRIBUTE(form, own);
      }
      // The body a POST carries, in the enctype asked; its text is in the encoding the form is submitted in.
      function postBody() {
        var enctype = SUBMIT_LOWER(SUBMIT_STRING(attr('formenctype', 'enctype') || '')), text, i, e;
        function encode(s) { return native.formBytes(form, s); }
        // text/plain's names, values and file names have CR LF line ends.
        function lines(s) { return SUBMIT_REPLACE(s, /\r\n|\r|\n/g, '\r\n'); }
        if (enctype === 'multipart/form-data') return shared.multipartBody(list, encode);
        if (enctype === 'text/plain') {
          text = '';
          for (i = 0; i < list.length; i++) { e = list[i]; text += lines(e[0]) + '=' + lines(typeof e[1] === 'string' ? e[1] : e[1].name) + '\r\n'; }
          return { body: encode(text), type: 'text/plain' };
        }
        return { body: entriesQuery(form, list), type: 'application/x-www-form-urlencoded' };
      }
      // The window of this origin the submission navigates, which it is planned for (null: a new one, or another origin's).
      function plannedWindow() {
        if (target === null || /^\s*(_self)?\s*$/i.test(target)) return g;
        if (/^\s*_top\s*$/i.test(target)) return sameOriginWindow(g.top);
        if (/^\s*_parent\s*$/i.test(target)) return sameOriginWindow(WINDOW_PARENT(g));
        if (/^\s*_blank\s*$/i.test(target)) return null;
        return sameOriginWindow(namedFrame(target, { navigated: false }, null, null));
      }
      var action, method, target, u, data, list, source, handling, post = null, rules, planWindow, plan = 0, turn;
      if (native.entryListBusy(form)) return;
      action = attr('formaction', 'action');
      method = SUBMIT_LOWER(SUBMIT_STRING(attr('formmethod', 'method') || 'get'));
      target = native.elementTarget(form, submitter);
      if (!SUBMIT_IS_CONNECTED(form)) return;
      if (method === 'dialog') {
        var dialog = SUBMIT_PARENT_NODE(form);
        while (dialog) {
          if (SUBMIT_NODE_TYPE(dialog) === 1 && SUBMIT_LOCAL_NAME(dialog) === 'dialog' && SUBMIT_NAMESPACE_URI(dialog) === 'http://www.w3.org/1999/xhtml') break;
          dialog = SUBMIT_PARENT_NODE(dialog);
        }
        if (!dialog || !SUBMIT_HAS_ATTRIBUTE(dialog, 'open') || !SUBMIT_DIALOG_CLOSE) return;
        if (submitter && SUBMIT_HAS_ATTRIBUTE(submitter, 'value'))
          SUBMIT_DIALOG_CLOSE(dialog, SUBMIT_GET_ATTRIBUTE(submitter, 'value'));
        else
          SUBMIT_DIALOG_CLOSE(dialog);
        return;
      }
      u = resolveURL(action === null || action === '' ? docURL() : action);
      if (u === null) return;
      if (native.sandboxFlags() & SANDBOX_FORMS) {
        console.error("The form was not sent to '" + u + "': its frame is sandboxed without 'allow-forms'.");
        return;
      }
      list = formEntries(form, submitter);
      // A formdata listener may have taken the form out of its document: it is not sent then.
      if (list === null || !SUBMIT_IS_CONNECTED(form)) return;
      data = null;
      // A POST's entries go in its body, which only an http or https address is sent.  A GET's are the query of the action, but a
      // javascript: action runs as it is: the entries are not a query on a script.
      if (method === 'post') {
        if (/^https?:/i.test(u)) {
          data = shared.formData(list);
          post = postBody();
        }
      } else if (!/^javascript:/i.test(u)) u = withQuery(u, entriesQuery(form, list));
      // The form's document says where its forms may be sent (form-action), asked of the URL as it is sent.  A string is
      // what the redirects of the send are asked of; the native keeps it for the navigation of the task that sends.
      rules = native.formActionAllowed(form, u);
      if (!rules) return;
      // Until its task runs it is the window's planned navigation: a later one drops it, and the window's load waits for it.
      // A javascript: URL leaves no document, so it is planned for none.
      planWindow = /^\s*javascript:/i.test(u) ? null : plannedWindow();
      if (planWindow) plan = native.planForm(planWindow);
      if (evented) WEAK_MAP_SET(FORM_TURNS, form, {});
      turn = WEAK_MAP_GET(FORM_TURNS, form);
      if (target !== null && !/^\s*(_self)?\s*$/i.test(target) && !(/^\s*_(top|parent)\s*$/i.test(target) && g.top === g)) {
        // Another window's navigation: a GET goes there with the entries as the query, and a POST with its body in the enctype asked.
        SUBMIT_SET_TIMEOUT(function () {
          // The window's plan is taken first, so that it does not stay planned when the form has since sent elsewhere.
          if (plan && !native.planTake(planWindow, plan)) return;
          if (WEAK_MAP_GET(FORM_TURNS, form) !== turn) return;
          native.sendForm(form, rules, u, function () {
            navigateTarget(target, u, submitter || form, data, user === true,
                { rel: SUBMIT_GET_ATTRIBUTE(form, 'rel'), policy: null, post: post });
          });
        }, 0);
        return;
      }
      source = submitter || form;
      handling = native.loadEnded() ? 'auto' : 'replace';
      SUBMIT_SET_TIMEOUT(function () {
        if (plan && !native.planTake(planWindow, plan)) return;
        if (WEAK_MAP_GET(FORM_TURNS, form) !== turn) return;
        native.sendForm(form, rules, u, function () {
          navigateTo(u, { history: handling, navState: null, sourceElement: source, formData: data, post: post, user: user === true });
        });
      }, 0);
    }
    // A submission the user started (its submit event fired and not canceled) is carried out here, by the form's window.
    // Without a form it is a clicked button's: the place an image button was clicked at (user and y), or else its popover is
    // shown or hidden; or it is a popover whose attribute changed (user is false).
    native.setFormSubmitter(function (form, submitter, user, y) {
      if (form !== null) submitForm(form, submitter, user, true);
      else if (user === null) activateInvoker(submitter);
      else if (user === false) popoverChanged(submitter);
      else if (typeof shared.imageClicked === 'function') shared.imageClicked(submitter, user, y);
    });
    if (g.HTMLFormElement && !g.HTMLFormElement.prototype.submit) {
      def(g.HTMLFormElement.prototype, 'submit', function submit() { submitForm(this, null); });
      def(g.HTMLFormElement.prototype, 'requestSubmit', function requestSubmit(submitter = undefined) {
        if (submitter !== undefined && submitter !== null) {
          if (!/^(submit|image)$/.test(submitter.type) || !/^(button|input)$/.test(submitter.localName))
            throw new TypeError("Failed to execute 'requestSubmit' on 'HTMLFormElement': The specified element is not a submit button.");
          if (submitter.form !== this)
            throw new DOMException("Failed to execute 'requestSubmit' on 'HTMLFormElement': The specified element is not owned by this form element.", 'NotFoundError');
        } else {
          submitter = null;
        }
        native.requestSubmit(this, submitter);
      });
    }
    // reset() fires reset and, unless a listener cancels it, puts the form's controls back to their defaults.
    if (g.HTMLFormElement && !g.HTMLFormElement.prototype.reset)
      def(g.HTMLFormElement.prototype, 'reset', function reset() { native.resetForm(this); });

    // window.stop() aborts the navigation under way, then the loading of the document (its parser).
    def(g, 'stop', function stop() { if (ongoingEvent) abortOngoing(); native.dropRefresh(refreshAccepted); native.stopLoading(); });

    // A frame's earlier document leaves its entries on the frame element for the one that replaces it.
    (function () {
      var frame = native.frameElement();
      if (!frame) return;
      session = native.historyTake();
    })();
    var navigation = new Navigation(KEY);
    // A frame whose document was loaded from a resource says so, so that its element can ask it before another source is set.
    (function () {
      var frame = native.frameElement();
      if (frame && !initialBlank()) OBJECT_DEFINE_PROPERTY(frame, '__zedLoaded', { value: true, writable: true, configurable: true, enumerable: false });
    })();
    (function () {
      var frame = native.frameElement(), kept, type;
      if (!frame) return;
      kept = native.takeListeners();
      if (!kept) return;
      kept.added.forEach(function (a) { navigation.addEventListener(a.type, a.callback, a.options); });
      for (type in kept.handlers) {
        if (Object.prototype.hasOwnProperty.call(kept.handlers, type) && kept.handlers[type] && typeof kept.handlers[type].f === 'function')
          navigation['on' + type] = kept.handlers[type].f;
      }
    })();
    var activation = null;
    if (session) {
      try { activation = adoptSession(session); } catch (e) { entries = []; current = 0; docId = uuid(); classicState = null; activation = null; }
      // The step a frame of another agent left for a push is this document's to record (the frame's own queue to the top ended with it).
      if (session[4]) jointRecord(session[4][0], session[4][1]);
    }
    if (!entries.length) {
      listAdd(entries, makeEntry(null, null, null, null));
      // A frame's first document takes the place of its initial about:blank.
      activation = initialBlank() ? null : new NavigationActivation(KEY, null, nhe(entries[0]), framed ? 'replace' : 'push');
    }
    noteHistory(false);
    native.setAttributeNavigator(attributeNavigate);
    windowValue('navigation', navigation);
    windowValue('history', new History(KEY));
    [['Navigation', Navigation], ['NavigationHistoryEntry', NavigationHistoryEntry], ['NavigationDestination', NavigationDestination],
      ['NavigationTransition', NavigationTransition], ['NavigationActivation', NavigationActivation], ['NavigateEvent', NavigateEvent],
      ['NavigationPrecommitController', NavigationPrecommitController],
      ['NavigationCurrentEntryChangeEvent', NavigationCurrentEntryChangeEvent], ['History', History]].forEach(function (p) {
      def(g, p[0], p[1]);
    });
  })();
