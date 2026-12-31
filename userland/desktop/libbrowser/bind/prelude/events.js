// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // Event interfaces a page constructs for events of its own; the pointer's is native, and an interface whose events the engine never fires (touch, input) is left out, since a page that finds it waits for those events alone.
  // Each attribute is a getter of the prototype that the page cannot set; the members of the init dictionary are read after Event's, in the order of their names, and converted as
  // their IDL types are (a member that is absent takes its default), with nothing a page may have replaced looked up while an event is made.
  (function () {
    var TO_WELL_FORMED = typeof String.prototype.toWellFormed === 'function' ? UNCURRY(String.prototype.toWellFormed) : null;
    var EVENT_PHASE = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(SAFE_EVENT.prototype, 'eventPhase').get), EVENT_INIT = UNCURRY(SAFE_EVENT.prototype.initEvent);
    var area = g.Storage ? REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Storage.prototype, 'length') : undefined, STORAGE_LENGTH = area && area.get ? UNCURRY(area.get) : null;
    function any(x) { return x; }
    function bool(x) { return !!x; }
    function text(x) { return `${x}`; }
    function usv(x) { x = `${x}`; return TO_WELL_FORMED ? TO_WELL_FORMED(x) : x; }
    function nullable(x) { return x === undefined || x === null ? null : `${x}`; }
    function ulong(x) { return x >>> 0; }
    function slong(x) { return x | 0; }
    function ushort(x) { return x & 0xffff; }
    // A CSSNumericValue is kept (a progress timeline's times are percentages).
    function time(x) { return x === undefined || x === null ? null : typeof g.CSSNumericValue === 'function' && x instanceof g.CSSNumericValue ? x : +x; }
    function disposition(x) {
      x = `${x}`;
      if (x !== 'enforce' && x !== 'report') throw new SAFE_TYPE_ERROR("The provided value '" + x + "' is not a valid enum value of type SecurityPolicyViolationEventDisposition.");
      return x;
    }
    function finite(x) { x = +x; if (x !== x || x === 1 / 0 || x === -1 / 0) throw new SAFE_TYPE_ERROR('The provided double value is non-finite.'); return x; }
    function track(x) {
      if (x === null) return null;
      if (!isTextTrack(x)) {
        throw new SAFE_TYPE_ERROR("Failed to construct 'TrackEvent': Failed to read the 'track' property from 'TrackEventInit': The provided value is not of type '(AudioTrack or TextTrack or VideoTrack)'.");
      }
      return x;
    }
    function storage(x) {
      if (x === undefined || x === null) return null;
      if (STORAGE_LENGTH) try { STORAGE_LENGTH(x); return x; } catch (e) { }
      throw new SAFE_TYPE_ERROR("Failed to convert value to 'Storage'.");
    }
    function make(name, fields) {
      if (g[name]) { EVENT_INTERFACES[name] = g[name]; return; }
      var values = new SAFE_WEAK_MAP(), i;
      function held(self) { var h = WEAK_MAP_GET(values, self); if (h === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation'); return h; }
      var C = class extends SAFE_EVENT {
        constructor(type) {
          var init = arguments[1], h = OBJECT_CREATE(null), x, j;
          if (arguments.length < 1) throw new SAFE_TYPE_ERROR("Failed to construct '" + name + "': 1 argument required, but only 0 present.");
          if (init !== undefined && init !== null && typeof init !== 'object' && typeof init !== 'function') throw new SAFE_TYPE_ERROR("Failed to construct '" + name + "': The provided value is not of type '" + name + "Init'.");
          super(type, init);
          for (j = 0; j < fields.length; j++) { x = init === undefined || init === null ? undefined : init[fields[j][0]]; h[fields[j][0]] = x === undefined ? fields[j][2] : fields[j][1](x); }
          WEAK_MAP_SET(values, this, h);
        }
      };
      for (i = 0; i < fields.length; i++) (function (k) {
        var get = function () { return held(this)[k]; };
        OBJECT_DEFINE_PROPERTY(get, 'name', { __proto__: null, value: 'get ' + k, configurable: true });
        OBJECT_DEFINE_PROPERTY(C.prototype, k, { __proto__: null, get: get, enumerable: true, configurable: true });
      })(fields[i][0]);
      // The legacy initializer: the arguments are converted first, and an event that is being dispatched is left as it is.
      if (name === 'StorageEvent') OBJECT_DEFINE_PROPERTY(C.prototype, 'initStorageEvent', { __proto__: null, writable: true, enumerable: true, configurable: true,
        value: function initStorageEvent(type) {
          var h = held(this), a = arguments, v;
          if (a.length < 1) throw new SAFE_TYPE_ERROR("Failed to execute 'initStorageEvent' on 'StorageEvent': 1 argument required, but only 0 present.");
          v = [text(type), !!a[1], !!a[2], nullable(a[3]), nullable(a[4]), nullable(a[5]), a[6] === undefined ? '' : usv(a[6]), storage(a[7])];
          if (EVENT_PHASE(this) !== 0) return;
          EVENT_INIT(this, v[0], v[1], v[2]);
          h.key = v[3]; h.oldValue = v[4]; h.newValue = v[5]; h.url = v[6]; h.storageArea = v[7];
        } });
      OBJECT_DEFINE_PROPERTY(C, 'name', { __proto__: null, value: name });
      tag(C, name);
      def(g, name, C);
      EVENT_INTERFACES[name] = C;
    }
    make('ErrorEvent', [['colno', ulong, 0], ['error', any, undefined], ['filename', usv, ''], ['lineno', ulong, 0], ['message', text, '']]);
    make('TrackEvent', [['track', track, null]]);
    make('ProgressEvent', [['lengthComputable', bool, false], ['loaded', finite, 0], ['total', finite, 0]]);
    make('AnimationPlaybackEvent', [['currentTime', time, null], ['timelineTime', time, null]]);
    make('HashChangeEvent', [['newURL', usv, ''], ['oldURL', usv, '']]);
    make('PopStateEvent', [['hasUAVisualTransition', bool, false], ['state', any, null]]);
    make('StorageEvent', [['key', nullable, null], ['newValue', nullable, null], ['oldValue', nullable, null], ['storageArea', storage, null], ['url', usv, '']]);
    // What a Content-Security-Policy violation tells the document; the texts, the line and the column are converted as the engines
    // that ship the interface declare them (DOMString and long).
    make('SecurityPolicyViolationEvent', [['blockedURI', text, ''], ['columnNumber', slong, 0], ['disposition', disposition, 'enforce'],
      ['documentURI', text, ''], ['effectiveDirective', text, ''], ['lineNumber', slong, 0], ['originalPolicy', text, ''], ['referrer', text, ''],
      ['sample', text, ''], ['sourceFile', text, ''], ['statusCode', ushort, 0], ['violatedDirective', text, '']]);
  })();

  // createEvent's legacy names of the interfaces above and of DragEvent (clipboard.js), which the native factory does not know. Any other call goes to the native as it
  // is (it checks the receiver and the name), the name is converted once, and an event made here is left uninitialized as the native's are.
  (function () {
    var D = g.Document && g.Document.prototype, d = D ? REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(D, 'createEvent') : undefined;
    if (!d || typeof d.value !== 'function') return;
    var CREATE = d.value, NODE_TYPE = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Node.prototype, 'nodeType').get);
    var NAMES = { __proto__: null, dragevent: 'DragEvent', hashchangeevent: 'HashChangeEvent', storageevent: 'StorageEvent' };
    function isDocument(v) { try { return NODE_TYPE(v) === 9; } catch (e) { return false; } }
    d.value = { createEvent(name) {
      var text, key, event;
      if (arguments.length < 1 || !isDocument(this)) return REFLECT_APPLY(CREATE, this, arguments);
      // The names match ASCII case-insensitively, so a name with any other character is none of them.
      text = `${name}`;
      key = REGEXP_TEST(/[^\x00-\x7f]/, text) ? undefined : NAMES[STRING_TO_LOWER_CASE(text)];
      if (key === undefined || EVENT_INTERFACES[key] === undefined) return REFLECT_APPLY(CREATE, this, [text]);
      event = new EVENT_INTERFACES[key]('');
      native.eventUninitialize(event);
      return event;
    } }.createEvent;
    OBJECT_DEFINE_PROPERTY(D, 'createEvent', d);
  })();

  // The violation of a policy comes as a task, with the target (or null for the document) and the fields in the order below.  An element that is
  // not in the document (one not inserted yet, or in another document) is not reached by the document's listeners, so the document is fired at instead.
  // A worker's global is fired at, having no document.
  (function () {
    var C = EVENT_INTERFACES.SecurityPolicyViolationEvent, ROOT = UNCURRY(g.Node.prototype.getRootNode);
    native.setViolationHook(function (target, f) {
      var worker = native.scopeBase() !== null, connected = !worker && target !== null && ROOT(target, { __proto__: null, composed: true }) === g.document;
      native.fire(worker ? g : connected ? target : g.document, new C('securitypolicyviolation', { __proto__: null, bubbles: true, composed: true, documentURI: f[0], referrer: f[1], blockedURI: f[2],
        violatedDirective: f[3], effectiveDirective: f[4], originalPolicy: f[5], sourceFile: f[6], sample: f[7], disposition: f[8], statusCode: f[9],
        lineNumber: f[10], columnNumber: f[11] }), 'securitypolicyviolation');
    });
  })();

  // The handlers of the on<type> attributes of the event targets the prelude gives them to: object -> (type -> { fn: the function, by:
  // native.incumbent() of the script that set it }), kept out of the page's reach.
  var eventHandlers = new SAFE_WEAK_MAP();
  function handlerAttributes(C, types) {
    types.forEach(function (type) {
      OBJECT_DEFINE_PROPERTY(C.prototype, 'on' + type, { __proto__: null,
        get: function () {
          var all = WEAK_MAP_GET(eventHandlers, this), entry = all && all[type];
          return entry ? entry.fn : null;
        },
        set: function (fn) {
          var target = this, all = WEAK_MAP_GET(eventHandlers, this), entry;
          if (!all) { all = OBJECT_CREATE(null); WEAK_MAP_SET(eventHandlers, this, all); }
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
