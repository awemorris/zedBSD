// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Worker (dedicated workers)
  // The owner and its worker talk over a hidden pair of message ports, each end with a sink of its own: a message is
  // [0, value], or [1, message, filename, lineno, colno] for an uncaught error of the worker's (toward the owner), and a note
  // of the embedder's says that the worker ended or failed.
  // A worker's script comes through the window's own requests; its owner asks the embedder to start it once it is read.
  // The workers this window made that may still run, by the number the embedder gave each (the map keeps each while it runs).
  var workers = new SAFE_MAP();
  // The URL class and its getters as they are before the page's scripts run.
  var WORKER_URL = g.URL, WORKER_URL_HREF = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(WORKER_URL.prototype, 'href').get),
      WORKER_URL_PROTOCOL = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(WORKER_URL.prototype, 'protocol').get);
  // A worker's own global, when this window is one: its end of the pair, that end's number, and the tag of the message
  // that tells its owner of an uncaught error (an audio worklet's, audio-worklet.js, is another).
  var workerScopePort = null, workerScopeId = 0, workerErrorTag = 1;
  var WORKER_PREVENTED = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(SAFE_EVENT.prototype, 'defaultPrevented').get);
  function workerErrorEvent() { return new SAFE_EVENT('error', { __proto__: null, cancelable: true }); }
  // Lets go of a worker of this window: its end of the pair, and, when it may still run, the worker itself.
  function workerEnd(state, terminate) {
    if (state.ended) return;
    state.ended = true;
    if (state.port !== null) shut(state.port);
    if (state.request !== 0) { native.cancel(state.request); state.request = 0; }
    if (terminate) native.workerTerminate(state.number);
    MAP_DELETE(workers, state.number);
  }
  // Fires a worker's error in a task of its own (when the constructor cannot say it itself).
  function workerFailed(worker) {
    SET_TIMEOUT(function () { EVENT_TARGET_DISPATCH(worker, workerErrorEvent()); }, 0);
  }
  // Sends a worker's error to its owner (nothing when it cannot go).
  function workerTellOwner(message, filename, lineno, colno) {
    try { native.portPost(workerScopeId, [workerErrorTag, message, filename, lineno, colno], undefined, null, 'DedicatedWorkerGlobalScope'); } catch (e) { /* the pair is gone */ }
  }
  // Fires an ErrorEvent of a worker's error at target: true when a listener canceled it.
  function workerErrorAt(target, data) {
    var ev = new EVENT_INTERFACES.ErrorEvent('error', { __proto__: null, cancelable: true, message: data[1], filename: data[2], lineno: data[3], colno: data[4], error: null });
    EVENT_TARGET_DISPATCH(target, ev);
    return WORKER_PREVENTED(ev);
  }
  // A worker's error reaching its owner: at the Worker, then at the owner's global, then on to the owner's own owner or
  // the console, stopping where a listener cancels it.
  function workerOwnError(self, data) {
    if (workerErrorAt(self, data) || workerErrorAt(g, data)) return;
    if (workerScopePort !== null) workerTellOwner(data[1], data[2], data[3], data[4]);
    else native.workerReport(data[2] === '' ? data[1] : data[1] + ' (at ' + data[2] + ':' + data[3] + ':' + data[4] + ')');
  }
  // What a sink makes of a message of the pair's, dispatched at target.
  function workerMessage(target, data, ports) {
    var ev;
    if (data === null || typeof data !== 'object' || data[0] !== 0) return;
    // The event takes the message's own list of ports as it is (the constructor would walk it with the page's iterator).
    ev = new MESSAGE_EVENT('message');
    native.initMessage(ev, 'message', false, false, data[1], '', '', null, ports);
    EVENT_TARGET_DISPATCH(target, ev);
  }
  function workerMessageError(target) {
    EVENT_TARGET_DISPATCH(target, new MESSAGE_EVENT('messageerror', { __proto__: null }));
  }
  // The transfer list, as MessagePort.postMessage takes it (a list, or the options' transfer).
  function workerTransfer(transfer) {
    if (transfer !== null && typeof transfer === 'object' && typeof transfer[Symbol.iterator] !== 'function') return transfer.transfer;
    return transfer;
  }
  // One member of the options of a worker that must be one of a few words (undefined: the first).
  function workerEnum(value, words, property, type) {
    var i, text;
    if (value === undefined) return words[0];
    text = SAFE_STRING(value);
    for (i = 0; i < words.length; i++)
      if (words[i] === text) return text;
    throw new SAFE_TYPE_ERROR("Failed to construct 'Worker': Failed to read the '" + property + "' property from 'WorkerOptions': The provided value '" +
                              text + "' is not a valid enum value of type " + type + ".");
  }
  // The options of the constructor, read in the order of their names.
  function workerOptions(options) {
    var read = { __proto__: null, credentials: 'same-origin', name: '', type: 'classic' }, value;
    if (options === undefined || options === null) return read;
    if (typeof options !== 'object' && typeof options !== 'function')
      throw new SAFE_TYPE_ERROR("Failed to construct 'Worker': The provided value is not of type 'WorkerOptions'.");
    read.credentials = workerEnum(options.credentials, ['same-origin', 'omit', 'include'], 'credentials', 'RequestCredentials');
    value = options.name;
    if (value !== undefined) read.name = SAFE_STRING(value);
    read.type = workerEnum(options.type, ['classic', 'module'], 'type', 'WorkerType');
    return read;
  }
  // The script's address, against the document's base or a worker's script's URL; one the window may not run is refused here.
  function workerAddress(text) {
    var href, protocol, record = null, own;
    try {
      href = WORKER_URL_HREF(new WORKER_URL(text, workerScopePort !== null ? native.scopeBase() : g.document.baseURI));
    } catch (e) {
      throw new SAFE_DOM_EXCEPTION("Failed to construct 'Worker': '" + text + "' is not a valid URL.", 'SyntaxError');
    }
    protocol = WORKER_URL_PROTOCOL(new WORKER_URL(href));
    // A blob: URL's bytes are read now, so that one revoked after the constructor still starts.
    if (protocol === 'blob:') record = native.objectUrlRecord(href);
    own = protocol === 'data:' || record !== null || native.ownsURL(protocol === 'blob:' ? STRING_SLICE(href, 5) : href);
    if (!own)
      throw new SAFE_DOM_EXCEPTION("Failed to construct 'Worker': Script at '" + href + "' cannot be accessed from origin '" + native.origin() + "'.", 'SecurityError');
    return { __proto__: null, href: href, protocol: protocol, record: record };
  }
  // Lets go of a worker that could not be started and tells it by an error event.
  function workerRefused(self, state) {
    workerEnd(state, true);
    EVENT_TARGET_DISPATCH(self, workerErrorEvent());
  }
  // Reads the script of a data:, http(s) or file: URL, then gives it to the worker (read: the constructor's options).
  function workerFetch(self, state, address, read) {
    // The script comes through the page's own requests; an answer inside the call is looked at after the constructor.
    // A module's credentials are the options'; a classic script's fetch is same-origin whatever they say.
    var sync = true, early = null, module = read.type === 'module', id;
    function done(error, status, finalUrl, lines, buffer) {
      if (sync) { early = [error, status, finalUrl, lines, buffer]; return; }
      state.request = 0;
      if (state.ended) return;
      var url = address.protocol === 'data:' || !finalUrl ? address.href : finalUrl;
      if (error !== 0 || (status !== 0 && (status < 200 || status > 299)) ||
          !native.workerStart(state.number, url, buffer, state.name, lines, module, read.credentials))
        workerRefused(self, state);
    }
    id = native.send('GET', address.href, '', null, done, module ? read.credentials : 'same-origin', 'same-origin', undefined, '', 'follow', 'default', undefined, undefined, false, false, undefined, false, true);
    sync = false;
    if (early === null) state.request = id;
    else SET_TIMEOUT(function () { done(early[0], early[1], early[2], early[3], early[4]); }, 0);
  }
  class Worker extends EventTarget {
    #state;
    constructor(url, options = undefined) {
      if (arguments.length === 0)
        throw new TypeError("Failed to construct 'Worker': 1 argument required, but only 0 present.");
      // Everything that may throw comes before the worker is reserved, so that a throw leaves nothing behind.
      var text = native.trustedString(url, SAFE_STRING(url), 'Worker constructor'), read = workerOptions(options), address = workerAddress(text);
      super();
      var self = this, made = native.workerOpen(), state;
      state = { number: 0, stay: 0, port: null, request: 0, name: '', ended: made === null };
      this.#state = state;
      if (made === null) { workerFailed(this); return; }
      // The worker may name the object URLs this window has made and makes.
      shareObjectUrls();
      state.number = made[0];
      state.stay = made[1];
      state.port = portAdopt(made[1]);
      stateOf(state.port).sink = {
        message: function (data, ports) {
          if (data !== null && typeof data === 'object' && data[0] === 1) workerOwnError(self, data);
          else workerMessage(self, data, ports);
        },
        failed: function () { workerMessageError(self); },
        note: function (what) {
          if (what === 2) EVENT_TARGET_DISPATCH(self, workerErrorEvent());
          workerEnd(state, false);
        }
      };
      portStart(state.port);
      MAP_SET(workers, state.number, this);
      // A blob: URL of the window's own origin that names nothing fails.
      state.name = read.name;
      if (address.protocol === 'blob:' && (address.record === null ||
          !native.workerStart(state.number, address.href, address.record[0], read.name, 'Content-Type: ' + address.record[1] + '\n', read.type === 'module', read.credentials))) {
        workerEnd(state, true);
        workerFailed(this);
        return;
      }
      if (address.protocol !== 'blob:') workerFetch(this, state, address, read);
    }
    postMessage(value, transfer = undefined) {
      var state = this.#state;
      if (arguments.length === 0)
        throw new TypeError("Failed to execute 'postMessage' on 'Worker': 1 argument required, but only 0 present.");
      transfer = workerTransfer(transfer);
      if (state.ended) return;
      native.portPost(state.stay, [0, value], transfer, null, 'Worker');
    }
    terminate() {
      workerEnd(this.#state, true);
    }
  }
  ownHandler(Worker.prototype, 'message');
  ownHandler(Worker.prototype, 'messageerror');
  ownHandler(Worker.prototype, 'error');
  tag(Worker, 'Worker');
  if (native.workerShown()) def(g, 'Worker', Worker);
  // When the embedder makes this window a worker's global, scope(end, name, module) takes its end of the pair, gives the global its
  // postMessage and close and makes it a worker's (worker-scope.js); worklet(end) makes it an audio worklet's (audio-worklet.js);
  // open() lets the messages be delivered, after the worker's script; error() sends the owner an exception the global did not
  // cancel.
  native.workerHooks({
    scope: function (id, name, module) {
      // The worker's owner and the owner's workers may name the object URLs made here.
      shareObjectUrls();
      workerScopeId = id;
      workerScopePort = portAdopt(id);
      // A worker's global has the font face set of its (unshown) document, which the worker's text is drawn with.
      windowValue('fonts', g.document.fonts);
      stateOf(workerScopePort).sink = {
        message: function (data, ports) { workerMessage(g, data, ports); },
        failed: function () { workerMessageError(g); },
        note: function () {}
      };
      def(g, 'postMessage', function postMessage(value, transfer = undefined) {
        if (arguments.length === 0)
          throw new TypeError("Failed to execute 'postMessage' on 'DedicatedWorkerGlobalScope': 1 argument required, but only 0 present.");
        native.portPost(id, [0, value], workerTransfer(transfer), null, 'DedicatedWorkerGlobalScope');
      });
      // What waits, and what comes later, is not delivered; the messages posted before the call still go.
      def(g, 'close', function close() { halted = true; native.workerClosing(); });
      makeWorkerScope(name, module);
    },
    worklet: function (id) { makeWorkletScope(id); },
    open: function () { if (workerScopePort !== null) portStart(workerScopePort); },
    error: workerTellOwner
  });
