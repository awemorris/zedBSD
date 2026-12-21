// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // Event interfaces a page constructs for events of its own; the pointer's is native, and an interface whose events the engine never fires (touch, input) is left out, since a page that finds it waits for those events alone.
  [['ErrorEvent', 'error'], ['ProgressEvent', 'progress'], ['HashChangeEvent', 'hashchange'], ['PopStateEvent', 'popstate'],
    ['StorageEvent', 'storage']].forEach(function (p) {
    if (g[p[0]]) { EVENT_INTERFACES[p[0]] = g[p[0]]; return; }
    var C = class extends Event {
      constructor(type, init) {
        super(type, init);
        if (init) Object.keys(init).forEach(function (k) { if (!(k in this)) hidden(this, k, init[k]); }, this);
      }
    };
    Object.defineProperty(C, 'name', { value: p[0] });
    tag(C, p[0]);
    def(g, p[0], C);
    EVENT_INTERFACES[p[0]] = C;
  });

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
      native.fire(target || g.document, new C('securitypolicyviolation', { bubbles: true, composed: true, documentURI: f[0], referrer: f[1], blockedURI: f[2],
        violatedDirective: f[3], effectiveDirective: f[4], originalPolicy: f[5], sourceFile: f[6], sample: f[7], disposition: f[8], statusCode: f[9],
        lineNumber: f[10], columnNumber: f[11] }), 'securitypolicyviolation');
    });
  })();
