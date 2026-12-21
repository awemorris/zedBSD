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
    function finite(x) { x = +x; if (x !== x || x === 1 / 0 || x === -1 / 0) throw new SAFE_TYPE_ERROR('The provided double value is non-finite.'); return x; }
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
    make('ProgressEvent', [['lengthComputable', bool, false], ['loaded', finite, 0], ['total', finite, 0]]);
    make('HashChangeEvent', [['newURL', usv, ''], ['oldURL', usv, '']]);
    make('PopStateEvent', [['hasUAVisualTransition', bool, false], ['state', any, null]]);
    make('StorageEvent', [['key', nullable, null], ['newValue', nullable, null], ['oldValue', nullable, null], ['storageArea', storage, null], ['url', usv, '']]);
  })();

  // SecurityPolicyViolationEvent: what a Content-Security-Policy violation tells the document (the fields are read-only, their defaults are empty text and 0, and the disposition "enforce").
  (function () {
    var FIELDS = ['documentURI', 'referrer', 'blockedURI', 'violatedDirective', 'effectiveDirective', 'originalPolicy', 'sourceFile', 'sample',
      'disposition', 'statusCode', 'lineNumber', 'columnNumber'];
    var NUMBERS = { statusCode: true, lineNumber: true, columnNumber: true };
    var values = new SAFE_WEAK_MAP();
    var C = class extends SAFE_EVENT {
      constructor(type, init) {
        super(type, init);
        var held = OBJECT_CREATE(null);
        for (var i = 0; i < FIELDS.length; i++) {
          var k = FIELDS[i];
          var x = init === undefined || init === null ? undefined : init[k];
          if (NUMBERS[k]) held[k] = x === undefined ? 0 : x >>> 0;
          else if (k === 'disposition') held[k] = x === undefined ? 'enforce' : String(x);
          else held[k] = x === undefined ? '' : String(x);
        }
        WEAK_MAP_SET(values, this, held);
      }
    };
    FIELDS.forEach(function (k) {
      Object.defineProperty(C.prototype, k, { get: function () { return WEAK_MAP_GET(values, this)[k]; }, enumerable: true, configurable: true });
    });
    Object.defineProperty(C, 'name', { value: 'SecurityPolicyViolationEvent' });
    tag(C, 'SecurityPolicyViolationEvent');
    def(g, 'SecurityPolicyViolationEvent', C);
    // The violation of a policy comes as a task, with the target (or null for the document) and the fields in the order above.
    native.setViolationHook(function (target, f) {
      native.fire(target || g.document, new C('securitypolicyviolation', { __proto__: null, bubbles: true, composed: true, documentURI: f[0], referrer: f[1], blockedURI: f[2],
        violatedDirective: f[3], effectiveDirective: f[4], originalPolicy: f[5], sourceFile: f[6], sample: f[7], disposition: f[8], statusCode: f[9],
        lineNumber: f[10], columnNumber: f[11] }), 'securitypolicyviolation');
    });
  })();
