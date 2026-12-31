// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- The global of a dedicated worker
  // A worker's window is made a WorkerGlobalScope: the names a worker does not have go, the few it has besides are added,
  // and its prototype chain becomes DedicatedWorkerGlobalScope, WorkerGlobalScope, EventTarget.
  var WORKER_OWN_NAMES = Object.getOwnPropertyNames, WORKER_SET_PROTOTYPE_OF = Reflect.setPrototypeOf, STRING_SPLIT = UNCURRY(String.prototype.split);
  // The names a dedicated worker's global has in other browsers.
  var WORKER_NAMES =
    'AbortController AbortSignal AggregateError Array ArrayBuffer AsyncDisposableStack Atomics AudioData AudioDecoder AudioEncoder ' +
    'BackgroundFetchManager BackgroundFetchRecord BackgroundFetchRegistration BigInt BigInt64Array BigUint64Array Blob Boolean ' +
    'BroadcastChannel ByteLengthQueuingStrategy CSSKeywordValue CSSMathClamp CSSMathInvert CSSMathMax CSSMathMin CSSMathNegate ' +
    'CSSMathProduct CSSMathSum CSSMathValue CSSNumericArray CSSNumericValue CSSSkewX CSSSkewY CSSStyleValue CSSUnitValue ' +
    'CSSUnparsedValue Cache CacheStorage CanvasGradient CanvasPattern CloseEvent CompressionStream CountQueuingStrategy CreateMonitor ' +
    'CropTarget Crypto CryptoKey CustomEvent DOMException DOMMatrix DOMMatrixReadOnly DOMPoint DOMPointReadOnly DOMQuad DOMRect ' +
    'DOMRectReadOnly DOMStringList DataView Date DecompressionStream DedicatedWorkerGlobalScope DisposableStack EncodedAudioChunk ' +
    'EncodedVideoChunk Error ErrorEvent EvalError Event EventSource EventTarget File FileList FileReader FileReaderSync ' +
    'FileSystemDirectoryHandle FileSystemFileHandle FileSystemHandle FileSystemObserver FileSystemSyncAccessHandle ' +
    'FileSystemWritableFileStream FinalizationRegistry Float16Array Float32Array Float64Array FontFace FontFaceSet FormData Function ' +
    'GPU GPUAdapter GPUAdapterInfo GPUBindGroup GPUBindGroupLayout GPUBuffer GPUBufferUsage GPUCanvasContext GPUColorWrite ' +
    'GPUCommandBuffer GPUCommandEncoder GPUCompilationInfo GPUCompilationMessage GPUComputePassEncoder GPUComputePipeline GPUDevice ' +
    'GPUDeviceLostInfo GPUError GPUExternalTexture GPUInternalError GPUMapMode GPUOutOfMemoryError GPUPipelineError GPUPipelineLayout ' +
    'GPUQuerySet GPUQueue GPURenderBundle GPURenderBundleEncoder GPURenderPassEncoder GPURenderPipeline GPUSampler GPUShaderModule ' +
    'GPUShaderStage GPUSupportedFeatures GPUSupportedLimits GPUTexture GPUTextureUsage GPUTextureView GPUUncapturedErrorEvent ' +
    'GPUValidationError HID HIDConnectionEvent HIDDevice HIDInputReportEvent Headers IDBCursor IDBCursorWithValue IDBDatabase ' +
    'IDBFactory IDBIndex IDBKeyRange IDBObjectStore IDBOpenDBRequest IDBRecord IDBRequest IDBTransaction IDBVersionChangeEvent ' +
    'IdleDetector ImageBitmap ImageBitmapRenderingContext ImageData ImageDecoder ImageTrack ImageTrackList Infinity Int16Array ' +
    'Int32Array Int8Array Intl Iterator JSON Lock LockManager Map Math MediaCapabilities MediaSource MediaSourceHandle MessageChannel ' +
    'MessageEvent MessagePort NaN NavigationPreloadManager NavigatorUAData NetworkInformation Notification Number Object Observable ' +
    'OffscreenCanvas OffscreenCanvasRenderingContext2D Origin Path2D Performance PerformanceEntry PerformanceMark PerformanceMeasure ' +
    'PerformanceObserver PerformanceObserverEntryList PerformanceResourceTiming PerformanceServerTiming PeriodicSyncManager ' +
    'PermissionStatus Permissions PressureObserver PressureRecord ProgressEvent Promise PromiseRejectionEvent Proxy PushManager ' +
    'PushSubscription PushSubscriptionOptions QuotaExceededError RTCDataChannel RTCEncodedAudioFrame RTCEncodedVideoFrame ' +
    'RTCRtpScriptTransformer RTCTransformEvent RangeError ReadableByteStreamController ReadableStream ReadableStreamBYOBReader ' +
    'ReadableStreamBYOBRequest ReadableStreamDefaultController ReadableStreamDefaultReader ReferenceError Reflect RegExp ReportBody ' +
    'ReportingObserver Request Response RestrictionTarget Scheduler SecurityPolicyViolationEvent Serial SerialPort ' +
    'ServiceWorkerRegistration Set SourceBuffer SourceBufferList StorageBucket StorageBucketManager StorageManager String Subscriber ' +
    'SubtleCrypto SuppressedError Symbol SyncManager SyntaxError TaskController TaskPriorityChangeEvent TaskSignal Temporal ' +
    'TextDecoder TextDecoderStream TextEncoder TextEncoderStream TextMetrics TransformStream TransformStreamDefaultController ' +
    'TrustedHTML TrustedScript TrustedScriptURL TrustedTypePolicy TrustedTypePolicyFactory TypeError URIError URL URLPattern ' +
    'URLSearchParams USB USBAlternateInterface USBConfiguration USBConnectionEvent USBDevice USBEndpoint USBInTransferResult ' +
    'USBInterface USBIsochronousInTransferPacket USBIsochronousInTransferResult USBIsochronousOutTransferPacket ' +
    'USBIsochronousOutTransferResult USBOutTransferResult Uint16Array Uint32Array Uint8Array Uint8ClampedArray UserActivation ' +
    'VideoColorSpace VideoDecoder VideoEncoder VideoFrame WGSLLanguageFeatures WeakMap WeakRef WeakSet WebAssembly ' +
    'WebGL2RenderingContext WebGLActiveInfo WebGLBuffer WebGLContextEvent WebGLFramebuffer WebGLObject WebGLProgram WebGLQuery ' +
    'WebGLRenderbuffer WebGLRenderingContext WebGLSampler WebGLShader WebGLShaderPrecisionFormat WebGLSync WebGLTexture ' +
    'WebGLTransformFeedback WebGLUniformLocation WebGLVertexArrayObject WebSocket WebSocketError WebSocketStream WebTransport ' +
    'WebTransportBidirectionalStream WebTransportDatagramDuplexStream WebTransportError Worker WorkerGlobalScope WorkerLocation ' +
    'WorkerNavigator WritableStream WritableStreamDefaultController WritableStreamDefaultWriter XMLHttpRequest ' +
    'XMLHttpRequestEventTarget XMLHttpRequestUpload cancelAnimationFrame close console decodeURI decodeURIComponent encodeURI ' +
    'encodeURIComponent escape eval globalThis isFinite isNaN name onmessage onmessageerror onrtctransform parseFloat parseInt ' +
    'postMessage requestAnimationFrame undefined unescape webkitRequestFileSystem webkitRequestFileSystemSync ' +
    'webkitResolveLocalFileSystemSyncURL webkitResolveLocalFileSystemURL ' +
    // Those that a worker's global also has, from WorkerGlobalScope and its members (location and navigator are getters of it).
    'self onerror onlanguagechange onrejectionhandled onunhandledrejection importScripts atob btoa setTimeout setInterval ' +
    'clearTimeout clearInterval queueMicrotask structuredClone fetch createImageBitmap reportError crypto performance fonts ' +
    'scheduler trustedTypes origin isSecureContext crossOriginIsolated';
  // The members a worker does not have: of a prototype (P) or of the interface object (S).
  var WORKER_LESS =
    'S RestrictionTarget fromElement;S Notification requestPermission;S CropTarget fromElement;P XMLHttpRequest responseXML;' +
    'P Performance eventCounts;P Performance interactionCount;P Performance memory;P Performance navigation;P Performance timing;' +
    'P DOMMatrixReadOnly toString;P DOMMatrix setMatrixValue;S CSSStyleValue parse;S CSSStyleValue parseAll;S CSSNumericValue parse;' +
    'S IdleDetector requestPermission;P ServiceWorkerRegistration cookies;P StorageManager persist;P HID requestDevice;' +
    'P Serial requestPort;P StorageBucket persist;P USB requestDevice';
  // The members of a worker's navigator, read from the window's.
  var WORKER_NAVIGATOR_NAMES =
    'appCodeName appName appVersion connection deviceMemory hardwareConcurrency language languages locks mediaCapabilities onLine ' +
    'permissions platform product storage userAgent userAgentData';
  // Takes the names not in the list (words parted by spaces) off a worker's global: a property the engine would not let a script
  // delete is stripped by the embedder.
  function workerNarrowNames(list) {
    var keep = OBJECT_CREATE(null), words = STRING_SPLIT(list, ' '), names, i;
    for (i = 0; i < words.length; i++) keep[words[i]] = true;
    names = WORKER_OWN_NAMES(g);
    for (i = 0; i < names.length; i++)
      if (keep[names[i]] !== true && !REFLECT_DELETE_PROPERTY(g, names[i])) native.workerStrip(names[i]);
  }
  // Takes the members a worker does not have off the interfaces it keeps.
  function workerNarrowMembers() {
    var rules = STRING_SPLIT(WORKER_LESS, ';'), i, rule, owner;
    for (i = 0; i < rules.length; i++) {
      rule = STRING_SPLIT(rules[i], ' ');
      owner = REFLECT_HAS(g, rule[1]) ? g[rule[1]] : undefined;
      if (rule[0] === 'P' && owner) owner = owner.prototype;
      if (owner) REFLECT_DELETE_PROPERTY(owner, rule[2]);
    }
  }
  // The objects that are a worker's navigator and location, the URL each location reads.
  var WORKER_NAVIGATORS = new SAFE_WEAK_MAP(), WORKER_LOCATIONS = new SAFE_WEAK_MAP();
  class WorkerNavigator {
    constructor() {
      if (arguments[0] !== KEY) throw illegalConstructor('WorkerNavigator', new.target);
      WEAK_MAP_SET(WORKER_NAVIGATORS, this, arguments[1]);
    }
  }
  class WorkerLocation {
    constructor() {
      if (arguments[0] !== KEY) throw illegalConstructor('WorkerLocation', new.target);
      WEAK_MAP_SET(WORKER_LOCATIONS, this, new WORKER_URL(arguments[1]));
    }
    toString() { return WORKER_URL_HREF(workerLocationURL(this)); }
  }
  function workerLocationURL(self) {
    var url = WEAK_MAP_GET(WORKER_LOCATIONS, self);
    if (url === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
    return url;
  }
  // A getter of the window's navigator's member for the worker's.
  function workerNavigatorMember(member) {
    REFLECT_DEFINE_PROPERTY(WorkerNavigator.prototype, member, { __proto__: null, enumerable: true, configurable: true,
      get: function () {
        var page = WEAK_MAP_GET(WORKER_NAVIGATORS, this);
        if (page === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
        return page[member];
      } });
  }
  // A getter of one part of the location's URL.
  function workerLocationPart(part) {
    var get = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(WORKER_URL.prototype, part).get);
    REFLECT_DEFINE_PROPERTY(WorkerLocation.prototype, part, { __proto__: null, enumerable: true, configurable: true,
      get: function () { return get(workerLocationURL(this)); } });
  }
  // Whether the worker's script is a module, which may not import classic scripts.
  var workerModuleScript = false;
  // Reads and runs each script a worker imports, in turn; every URL is read against the script's before any is fetched.  A script's
  // own error is thrown as it is, unless it is hidden from the worker, which then is told only that the script failed to load.
  function importScripts() {
    var hrefs = OBJECT_CREATE(null), texts = OBJECT_CREATE(null), count = arguments.length, i, base;
    if (workerModuleScript)
      throw new SAFE_TYPE_ERROR("Failed to execute 'importScripts' on 'WorkerGlobalScope': Module scripts don't support importScripts().");
    for (i = 0; i < count; i++) texts[i] = native.trustedString(arguments[i], '' + arguments[i], 'WorkerGlobalScope importScripts');
    base = native.scopeBase();
    for (i = 0; i < count; i++) {
      try {
        hrefs[i] = WORKER_URL_HREF(new WORKER_URL(texts[i], base));
      } catch (e) {
        throw new SAFE_DOM_EXCEPTION("Failed to execute 'importScripts' on 'WorkerGlobalScope': The URL '" + texts[i] + "' is invalid.", 'SyntaxError');
      }
    }
    for (i = 0; i < count; i++)
      if (native.workerImport(hrefs[i]) === null)
        throw new SAFE_DOM_EXCEPTION("Failed to execute 'importScripts' on 'WorkerGlobalScope': The script at '" + hrefs[i] + "' failed to load.",
          'NetworkError');
  }
  // Makes the worker's global: its interfaces, its location and navigator, and its name.
  function makeWorkerScope(name, module) {
    workerModuleScript = module;
    var pageNavigator = g.navigator, names = STRING_SPLIT(WORKER_NAVIGATOR_NAMES, ' '), i, navigatorValue, locationValue;
    class WorkerGlobalScope extends EventTarget {
      constructor() { throw illegalConstructor('WorkerGlobalScope', new.target); }
    }
    class DedicatedWorkerGlobalScope extends WorkerGlobalScope {
      constructor() { throw illegalConstructor('DedicatedWorkerGlobalScope', new.target); }
    }
    for (i = 0; i < names.length; i++)
      if (REFLECT_HAS(pageNavigator, names[i])) workerNavigatorMember(names[i]);
    names = STRING_SPLIT('href origin protocol host hostname port pathname search hash', ' ');
    for (i = 0; i < names.length; i++) workerLocationPart(names[i]);
    workerDocument = g.document;
    navigatorValue = new WorkerNavigator(KEY, pageNavigator);
    locationValue = new WorkerLocation(KEY, native.scopeBase());
    workerNarrowNames(WORKER_NAMES);
    workerNarrowMembers();
    WORKER_SET_PROTOTYPE_OF(g, DedicatedWorkerGlobalScope.prototype);
    REFLECT_DEFINE_PROPERTY(WorkerGlobalScope.prototype, 'location', { __proto__: null, get: function () { return locationValue; }, set: undefined, enumerable: true, configurable: true });
    REFLECT_DEFINE_PROPERTY(WorkerGlobalScope.prototype, 'navigator', { __proto__: null, get: function () { return navigatorValue; }, set: undefined, enumerable: true, configurable: true });
    tag(WorkerGlobalScope, 'WorkerGlobalScope');
    tag(DedicatedWorkerGlobalScope, 'DedicatedWorkerGlobalScope');
    tag(WorkerNavigator, 'WorkerNavigator');
    tag(WorkerLocation, 'WorkerLocation');
    def(g, 'WorkerGlobalScope', WorkerGlobalScope);
    def(g, 'DedicatedWorkerGlobalScope', DedicatedWorkerGlobalScope);
    def(g, 'WorkerNavigator', WorkerNavigator);
    def(g, 'WorkerLocation', WorkerLocation);
    def(g, 'importScripts', importScripts);
    OBJECT_DEFINE_PROPERTY(g, 'name', { __proto__: null, value: name, writable: true, enumerable: true, configurable: true });
    publishMembers();
  }
