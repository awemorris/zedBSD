// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // The quality (0 to 100) a picture asked for as a type is made as a JPEG with, or undefined for every other type, which is made as a PNG.
  // A quality that is no number from 0 to 1 counts as 0.92.
  function jpegQuality(type, quality) {
    if (STRING_TO_LOWER_CASE(type) !== 'image/jpeg') return undefined;
    return typeof quality === 'number' && quality >= 0 && quality <= 1 ? (quality * 100 + 0.5) | 0 : 92;
  }

  // ---- Canvas: width and height reflect the attributes (300 by 150 when absent or not a number); setting one starts the 2D context again; toDataURL and toBlob give the picture as a PNG or a JPEG
  if (typeof g.HTMLCanvasElement === 'function') (function () {
    var P = g.HTMLCanvasElement.prototype;
    [['width', 300], ['height', 150]].forEach(function (d) {
      var name = d[0], fallback = d[1];
      OBJECT_DEFINE_PROPERTY(P, name, {
        get: function () {
          var v = parseInt(this.getAttribute(name), 10);
          return isFinite(v) && v >= 0 && v <= 2147483647 ? v : fallback;
        },
        set: function (v) {
          // A canvas whose drawing went to an OffscreenCanvas takes its size from there only.
          if (native.canvasHeld(this)) throw new SAFE_DOM_EXCEPTION("Failed to set the '" + name + "' property on 'HTMLCanvasElement': Cannot resize a canvas that has transferred its control to an OffscreenCanvas.", 'InvalidStateError');
          v = Math.trunc(Number(v));
          this.setAttribute(name, String(isFinite(v) && v >= 0 && v <= 2147483647 ? v : fallback));
          native.canvasReset(this);
        },
        configurable: true, enumerable: true
      });
    });
    var exports = {
      toDataURL: function toDataURL(type = undefined, quality) {
        // A type that is not image/jpeg gives a PNG. A canvas with no area, or none that can have pixels, gives the empty data URL.
        var url = native.canvasEncode(this, 0, jpegQuality(type === undefined ? '' : `${type}`, quality));
        return url === undefined ? 'data:,' : url;
      },
      toBlob: function toBlob(callback, type = undefined, quality) {
        if (arguments.length < 1) throw new TypeError("Failed to execute 'toBlob' on 'HTMLCanvasElement': 1 argument required, but only 0 present.");
        if (typeof callback !== 'function') throw new TypeError("Failed to execute 'toBlob' on 'HTMLCanvasElement': The callback provided as parameter 1 is not a function.");
        // The picture is taken now; the callback comes in a task of its own, with a Blob (null when there was no picture).
        var jpeg = jpegQuality(type === undefined ? '' : `${type}`, quality);
        var buffer = native.canvasEncode(this, 1, jpeg);
        var made = jpeg === undefined ? 'image/png' : 'image/jpeg';
        SET_TIMEOUT(function () {
          callback(buffer === undefined ? null : new g.Blob([new Uint8Array(buffer)], { type: made }));
        }, 0);
      }
    };
    Object.keys(exports).forEach(function (name) {
      OBJECT_DEFINE_PROPERTY(P, name, { value: exports[name], writable: true, configurable: true, enumerable: true });
    });
  })();
  // ---- OffscreenCanvas: convertToBlob gives the picture as a PNG or JPEG Blob in a task of its own, and the handlers of the context's loss.
  if (typeof g.OffscreenCanvas === 'function') (function () {
    var P = g.OffscreenCanvas.prototype;
    // The getter of width, which throws for a value that is no OffscreenCanvas.
    var WIDTH = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(P, 'width').get);
    def(P, 'convertToBlob', { convertToBlob: function convertToBlob(options = undefined) {
      var buffer, quality, type, jpeg, made;
      // Every error rejects the promise.  A type that is not image/jpeg gives a PNG; a JPEG asked for without a quality is made at the best one.
      try {
        WIDTH(this);
        if (options !== undefined && options !== null) {
          if (typeof options !== 'object' && typeof options !== 'function') throw new TypeError("Failed to execute 'convertToBlob' on 'OffscreenCanvas': The provided value is not of type 'ImageEncodeOptions'.");
          quality = options.quality;
          if (quality !== undefined) quality = +quality;
          type = options.type;
          if (type !== undefined) type = `${type}`;
        }
        // The picture is taken now; the promise is resolved in a task of its own.
        jpeg = jpegQuality(type === undefined ? '' : type, quality === undefined ? 1 : quality);
        buffer = native.canvasEncode(this, 1, jpeg);
        made = jpeg === undefined ? 'image/png' : 'image/jpeg';
      } catch (e) { return PROMISE_REJECT(e); }
      return new SAFE_PROMISE(function (resolve) {
        SET_TIMEOUT(function () { resolve(new g.Blob([new Uint8Array(buffer)], { type: made })); }, 0);
      });
    } }.convertToBlob);
    handlerAttributes(g.OffscreenCanvas, ['contextlost', 'contextrestored']);
  })();

  // ---- Image: crossOrigin reflects the crossorigin attribute (a picture asked for with it may be read back from a canvas when its server allows)
  if (typeof g.HTMLImageElement === 'function' && !('crossOrigin' in g.HTMLImageElement.prototype)) (function () {
    OBJECT_DEFINE_PROPERTY(g.HTMLImageElement.prototype, 'crossOrigin', {
      get: function () {
        var value = this.getAttribute('crossorigin');
        if (value === null) return null;
        return value.toLowerCase() === 'use-credentials' ? 'use-credentials' : 'anonymous';
      },
      set: function (value) { if (value === null) this.removeAttribute('crossorigin'); else this.setAttribute('crossorigin', String(value)); },
      configurable: true, enumerable: true
    });
  })();
  // ---- ImageData and the 2D context's pixel operations (getImageData, putImageData, createImageData, getContextAttributes)
  if (typeof g.CanvasRenderingContext2D === 'function') (function () {
    var SAFE_CLAMPED = Uint8ClampedArray;
    var IMG_TA_PROTO = Object.getPrototypeOf(Uint8Array.prototype);
    var IMG_TA_BUFFER = UNCURRY(Object.getOwnPropertyDescriptor(IMG_TA_PROTO, 'buffer').get);
    var IMG_TA_BYTE_OFFSET = UNCURRY(Object.getOwnPropertyDescriptor(IMG_TA_PROTO, 'byteOffset').get);
    var IMG_TA_BYTE_LENGTH = UNCURRY(Object.getOwnPropertyDescriptor(IMG_TA_PROTO, 'byteLength').get);
    var IMG_AB_SLICE = UNCURRY(ArrayBuffer.prototype.slice);
    var PIXEL_BYTES_MAX = 2147483647;
    function canvasDOM(message, name) { return new DOMException(message, name); }
    // A [EnforceRange] long (or unsigned long) argument: a number that is whole after truncation and in range, else a TypeError.
    function enforce(value, low, high, owner, method, index) {
      var n = Number(value);
      if (!isFinite(n)) throw new TypeError("Failed to execute '" + method + "' on '" + owner + "': Argument " + index + " is not a finite number.");
      n = Math.trunc(n) + 0;
      if (n < low || n > high) throw new TypeError("Failed to execute '" + method + "' on '" + owner + "': Argument " + index + " is outside the range of a " + (low === 0 ? 'unsigned ' : '') + "long.");
      return n;
    }
    // A plain unsigned long (ImageData's constructor): the number modulo 2 to the 32nd, 0 when it is not finite.
    function plainULong(value) {
      var n = Number(value);
      if (!isFinite(n)) return 0;
      n = Math.trunc(n) % 4294967296;
      return n < 0 ? n + 4294967296 : n + 0;
    }
    function toLong(value, owner, method, index) { return enforce(value, -2147483648, 2147483647, owner, method, index); }
    // The color space of an ImageDataSettings or getImageData's settings: only sRGB is kept.
    function settingsSpace(settings, owner, method) {
      var space = 'srgb';
      if (settings !== undefined && settings !== null && typeof settings !== 'object' && typeof settings !== 'function') throw new TypeError("Failed to execute '" + method + "' on '" + owner + "': The settings provided are not an object.");
      if (settings !== undefined && settings !== null && settings.colorSpace !== undefined) {
        space = String(settings.colorSpace);
        if (space !== 'srgb' && space !== 'display-p3') throw new TypeError("Failed to execute '" + method + "' on '" + owner + "': The provided value '" + space + "' is not a valid enum value of type PredefinedColorSpace.");
        if (space === 'display-p3') throw canvasDOM("Failed to execute '" + method + "' on '" + owner + "': The color space 'display-p3' is not supported.", 'NotSupportedError');
      }
      if (settings !== undefined && settings !== null && settings.pixelFormat !== undefined) {
        var format = String(settings.pixelFormat);
        if (format !== 'rgba-unorm8' && format !== 'rgba-float16') throw new TypeError("Failed to execute '" + method + "' on '" + owner + "': The provided value '" + format + "' is not a valid enum value of type ImageDataPixelFormat.");
        if (format === 'rgba-float16') throw canvasDOM("Failed to execute '" + method + "' on '" + owner + "': The pixel format 'rgba-float16' is not supported.", 'NotSupportedError');
      }
      return space;
    }
    function pixelArray(width, height, owner, method) {
      var bytes = width * height * 4;
      if (bytes > PIXEL_BYTES_MAX) throw new RangeError("Failed to execute '" + method + "' on '" + owner + "': The requested image is too large.");
      return new Uint8ClampedArray(bytes);
    }
    function imageOf(value) {
      var entry = value !== null && (typeof value === 'object' || typeof value === 'function') ? WEAK_MAP_GET(REGISTRY, value) : undefined;
      return entry !== undefined ? entry.imageData : undefined;
    }
    // createImageBitmap (image-bitmap.js) reads an ImageData's pixels through this.
    native.shared.imageDataOf = imageOf;
    class ImageData {
      constructor(first, second, ...rest) {
        var third = rest[0], fourth = rest[1];
        var data, width, height, settings, space;
        if (arguments.length < 2) throw new TypeError("Failed to construct 'ImageData': 2 arguments required, but only " + arguments.length + " present.");
        if (first instanceof SAFE_CLAMPED) {
          data = first;
          width = plainULong(second);
          if (third !== undefined) height = plainULong(third);
          settings = fourth;
          space = settingsSpace(settings, 'ImageData', 'constructor');
          if (data.length === 0 || data.length % 4 !== 0) throw canvasDOM("Failed to construct 'ImageData': The input data length is not a multiple of 4.", 'InvalidStateError');
          if (width === 0) throw canvasDOM("Failed to construct 'ImageData': The source width is zero or not a number.", 'IndexSizeError');
          if ((data.length / 4) % width !== 0) throw canvasDOM("Failed to construct 'ImageData': The input data length is not a multiple of (4 * width).", 'IndexSizeError');
          if (height !== undefined && height !== data.length / 4 / width) throw canvasDOM("Failed to construct 'ImageData': The input data length is not equal to (4 * width * height).", 'IndexSizeError');
          height = data.length / 4 / width;
        } else {
          width = plainULong(first);
          height = plainULong(second);
          settings = third;
          space = settingsSpace(settings, 'ImageData', 'constructor');
          if (width === 0 || height === 0) throw canvasDOM("Failed to construct 'ImageData': The source width or height is zero or not a number.", 'IndexSizeError');
          data = pixelArray(width, height, 'ImageData', 'constructor');
        }
        BRAND_PLATFORM(this, 'ImageData');
        WEAK_MAP_SET(REGISTRY, this, { __proto__: null, imageData: { __proto__: null, width: width, height: height, data: data, space: space } });
      }
      get width() { return imageOf(this) === undefined ? illegal() : imageOf(this).width; }
      get height() { return imageOf(this) === undefined ? illegal() : imageOf(this).height; }
      get data() { return imageOf(this) === undefined ? illegal() : imageOf(this).data; }
      get colorSpace() { return imageOf(this) === undefined ? illegal() : imageOf(this).space; }
      get pixelFormat() { return imageOf(this) === undefined ? illegal() : 'rgba-unorm8'; }
    }
    function illegal() { throw new TypeError('Illegal invocation'); }
    ['width', 'height', 'data', 'colorSpace', 'pixelFormat'].forEach(function (name) {
      var d = Object.getOwnPropertyDescriptor(ImageData.prototype, name);
      d.enumerable = true;
      OBJECT_DEFINE_PROPERTY(ImageData.prototype, name, d);
    });
    tag(ImageData, 'ImageData');
    if (!g.ImageData) def(g, 'ImageData', ImageData);
    native.shared.clone.readImageData = function (x) { return imageOf(x) || null; };
    native.shared.clone.makeImageData = function (bytes, width, height, space) {
      var off = IMG_TA_BYTE_OFFSET(bytes);
      var copied = new SAFE_CLAMPED(IMG_AB_SLICE(IMG_TA_BUFFER(bytes), off, off + IMG_TA_BYTE_LENGTH(bytes)));
      return new ImageData(copied, width, height, { __proto__: null, colorSpace: space });
    };

    // A TextMetrics: twelve read-only numbers a context's measureText measured; a script cannot make one.
    var metricsState = new WeakMap();
    var metricsToken = {};
    var METRIC_NAMES = ['width', 'actualBoundingBoxLeft', 'actualBoundingBoxRight', 'fontBoundingBoxAscent', 'fontBoundingBoxDescent', 'actualBoundingBoxAscent', 'actualBoundingBoxDescent', 'emHeightAscent', 'emHeightDescent', 'hangingBaseline', 'alphabeticBaseline', 'ideographicBaseline'];
    class TextMetrics {
      constructor(token = undefined, numbers) {
        if (token !== metricsToken) throw new TypeError('Illegal constructor');
        BRAND_PLATFORM(this, 'TextMetrics');
        metricsState.set(this, numbers);
      }
    }
    METRIC_NAMES.forEach(function (name, index) {
      OBJECT_DEFINE_PROPERTY(TextMetrics.prototype, name, {
        get: function () {
          var numbers = metricsState.get(this);
          if (numbers === undefined) illegal();
          return numbers[index];
        },
        configurable: true, enumerable: true
      });
    });
    tag(TextMetrics, 'TextMetrics');
    if (!g.TextMetrics) def(g, 'TextMetrics', TextMetrics);

    var O = 'CanvasRenderingContext2D';
    // The 2D contexts of an element and of an OffscreenCanvas have every member in common: each is put on both prototypes.
    var CONTEXT_PROTOTYPES = [g.CanvasRenderingContext2D.prototype];
    if (typeof g.OffscreenCanvasRenderingContext2D === 'function') CONTEXT_PROTOTYPES.push(g.OffscreenCanvasRenderingContext2D.prototype);
    function contextMember(name, descriptor) {
      CONTEXT_PROTOTYPES.forEach(function (prototype) { OBJECT_DEFINE_PROPERTY(prototype, name, descriptor); });
    }
    var methods = {
      getImageData(sx, sy, sw, sh, settings = undefined) {
        var m = 'getImageData', data;
        native.canvasAttributes(this);
        if (arguments.length < 4) throw new TypeError("Failed to execute 'getImageData' on '" + O + "': 4 arguments required, but only " + arguments.length + " present.");
        sx = toLong(sx, O, m, 1); sy = toLong(sy, O, m, 2); sw = toLong(sw, O, m, 3); sh = toLong(sh, O, m, 4);
        settingsSpace(settings, O, m);
        if (sw === 0 || sh === 0) throw canvasDOM("Failed to execute 'getImageData' on '" + O + "': The source width or height is 0.", 'IndexSizeError');
        // A canvas something of another origin was drawn on may not be read (asked after the arguments were converted, as converting one may draw).
        if ((native.canvasAttributes(this) & 4) !== 0) throw canvasDOM("Failed to execute 'getImageData' on '" + O + "': The canvas is tainted: it holds pixels of another origin, which cannot be read back.", 'SecurityError');
        if (sw < 0) { sx += sw; sw = -sw; }
        if (sh < 0) { sy += sh; sh = -sh; }
        data = pixelArray(sw, sh, O, m);
        native.canvasRead(this, sx, sy, sw, sh, data);
        return new ImageData(data, sw, sh);
      },
      putImageData(imagedata, dx, dy, dirtyX = undefined, dirtyY = undefined, dirtyWidth = undefined, dirtyHeight = undefined) {
        var m = 'putImageData', image, n = arguments.length;
        native.canvasAttributes(this);
        if (n < 3) throw new TypeError("Failed to execute 'putImageData' on '" + O + "': 3 arguments required, but only " + n + " present.");
        image = imageOf(imagedata);
        if (image === undefined) throw new TypeError("Failed to execute 'putImageData' on '" + O + "': Argument 1 is not of type 'ImageData'.");
        if (n > 3 && n < 7) throw new TypeError("Failed to execute 'putImageData' on '" + O + "': Valid arities are: [3, 7], but " + n + " arguments provided.");
        dx = toLong(dx, O, m, 2); dy = toLong(dy, O, m, 3);
        if (n >= 7) {
          dirtyX = toLong(dirtyX, O, m, 4); dirtyY = toLong(dirtyY, O, m, 5);
          dirtyWidth = toLong(dirtyWidth, O, m, 6); dirtyHeight = toLong(dirtyHeight, O, m, 7);
          if (dirtyWidth < 0) { dirtyX += dirtyWidth; dirtyWidth = -dirtyWidth; }
          if (dirtyHeight < 0) { dirtyY += dirtyHeight; dirtyHeight = -dirtyHeight; }
        } else {
          dirtyX = 0; dirtyY = 0; dirtyWidth = image.width; dirtyHeight = image.height;
        }
        native.canvasWrite(this, image.data, image.width, image.height, dx, dy, dirtyX, dirtyY, dirtyWidth, dirtyHeight);
      },
      createImageData(first, second = undefined, third = undefined) {
        var m = 'createImageData', image, sw, sh;
        native.canvasAttributes(this);
        if (arguments.length < 1) throw new TypeError("Failed to execute 'createImageData' on '" + O + "': 1 argument required, but only 0 present.");
        image = imageOf(first);
        if (image !== undefined) {
          settingsSpace(second, O, m);
          return new ImageData(image.width, image.height);
        }
        if (arguments.length < 2) throw new TypeError("Failed to execute 'createImageData' on '" + O + "': Argument 1 is not of type 'ImageData'.");
        sw = toLong(first, O, m, 1); sh = toLong(second, O, m, 2);
        settingsSpace(third, O, m);
        if (sw === 0 || sh === 0) throw canvasDOM("Failed to execute 'createImageData' on '" + O + "': The source width or height is 0.", 'IndexSizeError');
        return new ImageData(Math.abs(sw), Math.abs(sh));
      },
      measureText(text) {
        var numbers = new Float64Array(12), out = new Array(12), i;
        if (arguments.length < 1) throw new TypeError("Failed to execute 'measureText' on '" + O + "': 1 argument required, but only 0 present.");
        native.canvasMeasure(this, text, numbers);
        for (i = 0; i < 12; i++) out[i] = numbers[i];
        return new TextMetrics(metricsToken, out);
      },
      getContextAttributes() {
        var bits = native.canvasAttributes(this);
        return { alpha: (bits & 1) !== 0, colorSpace: 'srgb', desynchronized: false, willReadFrequently: (bits & 2) !== 0 };
      }
    };
    Object.keys(methods).forEach(function (name) {
      contextMember(name, { value: methods[name], writable: true, configurable: true, enumerable: true });
    });

    // The transform, the state stack and the path: each method converts its arguments to numbers, ignores a call with one that is not finite, and hands the rest to one native by the numbers of its operations.  The path's methods are the context's and Path2D's alike.
    var OP = { save: 0, restore: 1, transform: 2, setTransform: 3, beginPath: 4, closePath: 5, moveTo: 6, lineTo: 7, quadraticCurveTo: 8, bezierCurveTo: 9, arcTo: 10, ellipse: 11, rect: 12, roundRect: 13, fill: 14, clip: 15, isPointInPath: 16, stroke: 17, isPointInStroke: 18, lineGet: 19, lineSet: 20, dashClear: 21, dashPush: 22, dashGet: 23, smoothingGet: 24, smoothingSet: 25, getTransform: 26, reset: 27, effectGet: 28, effectSet: 29 };
    function argumentsRequired(method, required, given, owner) {
      return new TypeError("Failed to execute '" + method + "' on '" + (owner || O) + "': " + required + (required === 1 ? ' argument' : ' arguments') + " required, but only " + given + " present.");
    }
    function numbers(args, count) {
      var list = [], i, finite = true;
      for (i = 0; i < count; i++) {
        list[i] = Number(args[i]);
        if (!isFinite(list[i])) finite = false;
      }
      return finite ? list : null;
    }
    // A method of numbers only: all its arguments are required, and the call is ignored when one is infinite or not a number.
    function numeric(owner, check, name, count, run) {
      var f = {
        [name]: function () {
          check(this);
          if (arguments.length < count) throw argumentsRequired(name, count, arguments.length, owner);
          var list = numbers(arguments, count);
          if (list !== null) run(this, list);
        }
      }[name];
      OBJECT_DEFINE_PROPERTY(f, 'length', { __proto__: null, value: count, configurable: true });
      return f;
    }
    function call(self, code, list) { REFLECT_APPLY(native.canvasOp, null, [self, code].concat(list)); }
    function rule(value, method) {
      if (value === undefined) return 0;
      var text = String(value);
      if (text === 'nonzero') return 0;
      if (text === 'evenodd') return 1;
      throw new TypeError("Failed to execute '" + method + "' on '" + O + "': The provided value '" + text + "' is not a valid enum value of type CanvasFillRule.");
    }
    // A DOMMatrix2DInit's six numbers (a to f, or their m11 to m42 names; the pairs have to agree), or null when one is not finite.
    function matrixInit(init, owner, keepNonFinite, method) {
      owner = owner || O;
      method = method || 'setTransform';
      var names = [['a', 'm11', 1], ['b', 'm12', 0], ['c', 'm21', 0], ['d', 'm22', 1], ['e', 'm41', 0], ['f', 'm42', 0]];
      var list = [], i, first, second;
      if (init !== undefined && init !== null && typeof init !== 'object' && typeof init !== 'function') throw new TypeError("Failed to execute '" + method + "' on '" + owner + "': The provided value is not of type 'DOMMatrix2DInit'.");
      for (i = 0; i < 6; i++) {
        first = init === undefined || init === null ? undefined : init[names[i][0]];
        second = init === undefined || init === null ? undefined : init[names[i][1]];
        if (first !== undefined) first = Number(first);
        if (second !== undefined) second = Number(second);
        if (first !== undefined && second !== undefined && !Object.is(first, second)) throw new TypeError("Failed to execute '" + method + "' on '" + owner + "': The " + names[i][0] + " and " + names[i][1] + " members are both present and not the same.");
        list[i] = first !== undefined ? first : second !== undefined ? second : names[i][2];
      }
      // All six are read and checked first: a number that is not finite ignores the call, but does not hide an error of another.
      for (i = 0; i < 6 && !keepNonFinite; i++) {
        if (!isFinite(list[i])) return null;
      }
      return list;
    }
    // fillText and strokeText: the text and the point (the call is ignored when the point is not finite), and the width the text is squeezed to when it is wider (0 for none; a width that is not above 0, or not finite, ignores the call).
    function drawText(self, name, kind, args) {
      var text, x, y, max = 0;
      native.canvasAttributes(self);
      if (args.length < 3) throw argumentsRequired(name, 3, args.length);
      text = String(args[0]);
      x = Number(args[1]);
      y = Number(args[2]);
      if (args.length > 3 && args[3] !== undefined) {
        max = Number(args[3]);
        if (!(max > 0) || !isFinite(max)) return;
      }
      if (!isFinite(x) || !isFinite(y)) return;
      native.canvasText(self, kind, text, x, y, max);
    }
    // The methods that build a path, for an owner: check refuses a receiver that is not one, build hands an operation to it.  Each call makes new functions.
    function pathMethods(owner, check, build) {
      return {
        closePath() { check(this); build(this, OP.closePath, []); },
        moveTo: numeric(owner, check, 'moveTo', 2, function (self, v) { build(self, OP.moveTo, v); }),
        lineTo: numeric(owner, check, 'lineTo', 2, function (self, v) { build(self, OP.lineTo, v); }),
        quadraticCurveTo: numeric(owner, check, 'quadraticCurveTo', 4, function (self, v) { build(self, OP.quadraticCurveTo, v); }),
        bezierCurveTo: numeric(owner, check, 'bezierCurveTo', 6, function (self, v) { build(self, OP.bezierCurveTo, v); }),
        arcTo: numeric(owner, check, 'arcTo', 5, function (self, v) {
          if (v[4] < 0) throw canvasDOM("Failed to execute 'arcTo' on '" + owner + "': The radius provided (" + v[4] + ") is negative.", 'IndexSizeError');
          build(self, OP.arcTo, v);
        }),
        rect: numeric(owner, check, 'rect', 4, function (self, v) { build(self, OP.rect, v); }),
        arc(x, y, radius, startAngle, endAngle, counterclockwise = false) {
          check(this);
          if (arguments.length < 5) throw argumentsRequired('arc', 5, arguments.length, owner);
          var v = numbers(arguments, 5);
          if (v === null) return;
          if (v[2] < 0) throw canvasDOM("Failed to execute 'arc' on '" + owner + "': The radius provided (" + v[2] + ") is negative.", 'IndexSizeError');
          build(this, OP.ellipse, [v[0], v[1], v[2], v[2], 0, v[3], v[4], counterclockwise ? 1 : 0]);
        },
        ellipse(x, y, radiusX, radiusY, rotation, startAngle, endAngle, counterclockwise = false) {
          check(this);
          if (arguments.length < 7) throw argumentsRequired('ellipse', 7, arguments.length, owner);
          var v = numbers(arguments, 7);
          if (v === null) return;
          if (v[2] < 0) throw canvasDOM("Failed to execute 'ellipse' on '" + owner + "': The major-axis radius provided (" + v[2] + ") is negative.", 'IndexSizeError');
          if (v[3] < 0) throw canvasDOM("Failed to execute 'ellipse' on '" + owner + "': The minor-axis radius provided (" + v[3] + ") is negative.", 'IndexSizeError');
          build(this, OP.ellipse, v.concat([counterclockwise ? 1 : 0]));
        },
        roundRect(x, y, w, h, radii = 0) {
          check(this);
          if (arguments.length < 4) throw argumentsRequired('roundRect', 4, arguments.length, owner);
          var v = numbers(arguments, 4), list, r = [], i, item, rx, ry;
          // One radius or a list of one to four, each a number or a {x, y} point.
          if (radii !== null && typeof radii === 'object' && typeof radii[Symbol.iterator] === 'function' && typeof radii !== 'string') list = Array.from(radii);
          else list = [radii];
          for (i = 0; i < list.length; i++) {
            item = list[i];
            if (item !== null && typeof item === 'object') { rx = item.x === undefined ? 0 : Number(item.x); ry = item.y === undefined ? 0 : Number(item.y); }
            else { rx = Number(item); ry = rx; }
            r.push([rx, ry]);
          }
          if (r.length < 1 || r.length > 4) throw new RangeError("Failed to execute 'roundRect' on '" + owner + "': " + r.length + ' radii were given, and one to four are taken.');
          if (v === null) return;
          for (i = 0; i < r.length; i++) {
            if (!isFinite(r[i][0]) || !isFinite(r[i][1])) return;
          }
          for (i = 0; i < r.length; i++) {
            if (r[i][0] < 0 || r[i][1] < 0) throw new RangeError("Failed to execute 'roundRect' on '" + owner + "': Radius value " + (r[i][0] < 0 ? r[i][0] : r[i][1]) + ' is negative.');
          }
          // The corners from the upper left clockwise: [all]; [upper left and lower right, upper right and lower left]; [upper left, upper right and lower left, lower right]; [each].
          var corners;
          if (r.length === 1) corners = [r[0], r[0], r[0], r[0]];
          else if (r.length === 2) corners = [r[0], r[1], r[0], r[1]];
          else if (r.length === 3) corners = [r[0], r[1], r[2], r[1]];
          else corners = r;
          build(this, OP.roundRect, v.concat(corners[0], corners[1], corners[2], corners[3]));
        }
      };
    }
    function contextCheck(self) { native.canvasAttributes(self); }
    var paths = pathMethods(O, contextCheck, call);
    // A Path2D given to a context's method instead of its current path.
    function usePath(self, code, path, list) { return REFLECT_APPLY(native.canvasPathUse, null, [self, code, path].concat(list)); }
    function notPath(method, owner) {
      return new TypeError("Failed to execute '" + method + "' on '" + (owner || O) + "': parameter 1 is not of type 'Path2D'.");
    }
    var drawing = {
      save() { native.canvasAttributes(this); call(this, OP.save, []); },
      restore() { native.canvasAttributes(this); call(this, OP.restore, []); },
      reset() { native.canvasAttributes(this); call(this, OP.reset, []); },
      // The pixels are memory of the page's own, so a context is never lost.
      isContextLost() { native.canvasAttributes(this); return false; },
      scale: numeric(O, contextCheck, 'scale', 2, function (self, v) { call(self, OP.transform, [v[0], 0, 0, v[1], 0, 0]); }),
      rotate: numeric(O, contextCheck, 'rotate', 1, function (self, v) { var c = Math.cos(v[0]), s = Math.sin(v[0]); call(self, OP.transform, [c, s, -s, c, 0, 0]); }),
      translate: numeric(O, contextCheck, 'translate', 2, function (self, v) { call(self, OP.transform, [1, 0, 0, 1, v[0], v[1]]); }),
      transform: numeric(O, contextCheck, 'transform', 6, function (self, v) { call(self, OP.transform, v); }),
      setTransform() {
        var n = arguments.length, list;
        native.canvasAttributes(this);
        if (n >= 2 && n < 6) throw argumentsRequired('setTransform', 6, n);
        if (n >= 6) list = numbers(arguments, 6);
        else list = matrixInit(arguments[0]);
        if (list !== null) call(this, OP.setTransform, list);
      },
      getTransform() {
        var list = [], i;
        native.canvasAttributes(this);
        for (i = 0; i < 6; i++) list[i] = native.canvasOp(this, OP.getTransform, i);
        return new g.DOMMatrix(list);
      },
      resetTransform() { native.canvasAttributes(this); call(this, OP.setTransform, [1, 0, 0, 1, 0, 0]); },
      beginPath() { native.canvasAttributes(this); call(this, OP.beginPath, []); },
      closePath: paths.closePath,
      moveTo: paths.moveTo,
      lineTo: paths.lineTo,
      quadraticCurveTo: paths.quadraticCurveTo,
      bezierCurveTo: paths.bezierCurveTo,
      arcTo: paths.arcTo,
      rect: paths.rect,
      arc: paths.arc,
      ellipse: paths.ellipse,
      roundRect: paths.roundRect,
      fill() {
        native.canvasAttributes(this);
        if (arguments.length > 0 && native.canvasIsPath(arguments[0])) {
          usePath(this, OP.fill, arguments[0], [rule(arguments[1], 'fill')]);
          return;
        }
        if (arguments.length > 1) throw notPath('fill');
        call(this, OP.fill, [rule(arguments[0], 'fill')]);
      },
      clip() {
        native.canvasAttributes(this);
        if (arguments.length > 0 && native.canvasIsPath(arguments[0])) {
          usePath(this, OP.clip, arguments[0], [rule(arguments[1], 'clip')]);
          return;
        }
        if (arguments.length > 1) throw notPath('clip');
        call(this, OP.clip, [rule(arguments[0], 'clip')]);
      },
      isPointInPath(x, y) {
        var v, kind;
        native.canvasAttributes(this);
        if (arguments.length < 2) throw argumentsRequired('isPointInPath', 2, arguments.length);
        if (arguments.length >= 3 && native.canvasIsPath(arguments[0])) {
          v = numbers([arguments[1], arguments[2]], 2);
          kind = rule(arguments[3], 'isPointInPath');
          if (v === null) return false;
          return usePath(this, OP.isPointInPath, arguments[0], [v[0], v[1], kind]);
        }
        if (arguments.length > 3) throw notPath('isPointInPath');
        v = numbers(arguments, 2);
        kind = rule(arguments[2], 'isPointInPath');
        if (v === null) return false;
        return native.canvasOp(this, OP.isPointInPath, v[0], v[1], kind);
      },
      stroke() {
        native.canvasAttributes(this);
        if (arguments.length > 0) {
          if (!native.canvasIsPath(arguments[0])) throw notPath('stroke');
          usePath(this, OP.stroke, arguments[0], []);
          return;
        }
        call(this, OP.stroke, []);
      },
      isPointInStroke(x, y) {
        var v;
        native.canvasAttributes(this);
        if (arguments.length < 2) throw argumentsRequired('isPointInStroke', 2, arguments.length);
        if (arguments.length >= 3) {
          if (!native.canvasIsPath(arguments[0])) throw notPath('isPointInStroke');
          v = numbers([arguments[1], arguments[2]], 2);
          if (v === null) return false;
          return usePath(this, OP.isPointInStroke, arguments[0], v);
        }
        v = numbers(arguments, 2);
        if (v === null) return false;
        return native.canvasOp(this, OP.isPointInStroke, v[0], v[1]);
      },
      setLineDash(segments) {
        var list, i;
        native.canvasAttributes(this);
        if (arguments.length < 1) throw new TypeError("Failed to execute 'setLineDash' on '" + O + "': 1 argument required, but only 0 present.");
        if (segments === null || (typeof segments !== 'object' && typeof segments !== 'function') || typeof segments[Symbol.iterator] !== 'function') throw new TypeError("Failed to execute 'setLineDash' on '" + O + "': The provided value cannot be converted to a sequence.");
        list = Array.from(segments, Number);
        // A value that is not finite, or is negative, leaves the dashes as they were.
        for (i = 0; i < list.length; i++) {
          if (!isFinite(list[i]) || list[i] < 0) return;
        }
        // A list of an odd length is the list twice.
        if (list.length % 2 === 1) list = list.concat(list);
        call(this, OP.dashClear, []);
        for (i = 0; i < list.length; i++) call(this, OP.dashPush, [list[i]]);
      },
      fillText(text, x, y, maxWidth = undefined) { drawText(this, 'fillText', 0, arguments); },
      strokeText(text, x, y, maxWidth = undefined) { drawText(this, 'strokeText', 1, arguments); },
      getLineDash() {
        var count, list = [], i;
        native.canvasAttributes(this);
        count = native.canvasOp(this, OP.dashGet, -1);
        for (i = 0; i < count; i++) list.push(native.canvasOp(this, OP.dashGet, i));
        return list;
      }
    };
    Object.keys(drawing).forEach(function (name) {
      contextMember(name, { value: drawing[name], writable: true, configurable: true, enumerable: true });
    });

    // Path2D: the path's methods on the object's own path, and addPath, which appends another Path2D's, mapped by a DOMMatrix2DInit (nothing when it has a number that is not finite).
    if (typeof g.Path2D === 'function') (function () {
      function pathCheck(self) { if (!native.canvasIsPath(self)) illegal(); }
      function pathBuild(self, code, list) { REFLECT_APPLY(native.canvasPathOp, null, [self, code].concat(list)); }
      var methods = pathMethods('Path2D', pathCheck, pathBuild);
      methods.addPath = { addPath: function addPath(path, transform = undefined) {
        var list;
        pathCheck(this);
        if (arguments.length < 1) throw argumentsRequired('addPath', 1, arguments.length, 'Path2D');
        if (!native.canvasIsPath(path)) throw notPath('addPath', 'Path2D');
        list = matrixInit(transform, 'Path2D', false, 'addPath');
        if (list !== null) REFLECT_APPLY(native.canvasPathAdd, null, [this, path].concat(list));
      } }.addPath;
      Object.keys(methods).forEach(function (name) {
        OBJECT_DEFINE_PROPERTY(g.Path2D.prototype, name, { value: methods[name], writable: true, configurable: true, enumerable: true });
      });
    })();

    // The line's style: the width, the shapes of the ends and of the corners, the miter limit and where the dashes start.  A value the attribute cannot take is ignored.
    var LINE = { width: 0, cap: 1, join: 2, miterLimit: 3, dashOffset: 4 };
    var CAPS = ['butt', 'round', 'square'], JOINS = ['miter', 'round', 'bevel'];
    function lineGet(self, member) { native.canvasAttributes(self); return native.canvasOp(self, OP.lineGet, member); }
    function lineSet(self, member, value) { native.canvasAttributes(self); call(self, OP.lineSet, [member, value]); }
    var lineAttributes = {
      get lineWidth() { return lineGet(this, LINE.width); },
      set lineWidth(value) { value = Number(value); if (isFinite(value) && value > 0) lineSet(this, LINE.width, value); else native.canvasAttributes(this); },
      get lineCap() { return CAPS[lineGet(this, LINE.cap)]; },
      set lineCap(value) { var i = CAPS.indexOf(String(value)); if (i >= 0) lineSet(this, LINE.cap, i); else native.canvasAttributes(this); },
      get lineJoin() { return JOINS[lineGet(this, LINE.join)]; },
      set lineJoin(value) { var i = JOINS.indexOf(String(value)); if (i >= 0) lineSet(this, LINE.join, i); else native.canvasAttributes(this); },
      get miterLimit() { return lineGet(this, LINE.miterLimit); },
      set miterLimit(value) { value = Number(value); if (isFinite(value) && value > 0) lineSet(this, LINE.miterLimit, value); else native.canvasAttributes(this); },
      get lineDashOffset() { return lineGet(this, LINE.dashOffset); },
      set lineDashOffset(value) { value = Number(value); if (isFinite(value)) lineSet(this, LINE.dashOffset, value); else native.canvasAttributes(this); }
    };
    Object.keys(lineAttributes).forEach(function (name) {
      var d = Object.getOwnPropertyDescriptor(lineAttributes, name);
      d.enumerable = true;
      d.configurable = true;
      contextMember(name, d);
    });

    // The compositing of a drawing on what the canvas holds (globalCompositeOperation): the names in the order of the numbers the canvas keeps.  normal is source-over, and another value is ignored.  The shadow's blur and offsets are numbers; one that is none, or a blur below zero, is ignored.
    var EFFECT = { composite: 0, shadowBlur: 1, shadowX: 2, shadowY: 3 };
    function effectGet(context, member) { native.canvasAttributes(context); return native.canvasOp(context, OP.effectGet, member); }
    function effectSet(context, member, value) { native.canvasAttributes(context); call(context, OP.effectSet, [member, value]); }
    var COMPOSITES = ['source-over', 'source-in', 'source-out', 'source-atop', 'destination-over', 'destination-in', 'destination-out', 'destination-atop', 'lighter', 'copy', 'xor', 'multiply', 'screen', 'overlay', 'darken', 'lighten', 'color-dodge', 'color-burn', 'hard-light', 'soft-light', 'difference', 'exclusion', 'hue', 'saturation', 'color', 'luminosity', 'clear'];
    var effectAttributes = {
      get globalCompositeOperation() { native.canvasAttributes(this); return COMPOSITES[native.canvasOp(this, OP.effectGet, EFFECT.composite)]; },
      set globalCompositeOperation(value) { value = String(value); var i = value === 'normal' ? 0 : COMPOSITES.indexOf(value); native.canvasAttributes(this); if (i >= 0) call(this, OP.effectSet, [EFFECT.composite, i]); },
      get shadowBlur() { return effectGet(this, EFFECT.shadowBlur); },
      set shadowBlur(value) { value = Number(value); if (isFinite(value) && value >= 0) effectSet(this, EFFECT.shadowBlur, value); else native.canvasAttributes(this); },
      get shadowOffsetX() { return effectGet(this, EFFECT.shadowX); },
      set shadowOffsetX(value) { value = Number(value); if (isFinite(value)) effectSet(this, EFFECT.shadowX, value); else native.canvasAttributes(this); },
      get shadowOffsetY() { return effectGet(this, EFFECT.shadowY); },
      set shadowOffsetY(value) { value = Number(value); if (isFinite(value)) effectSet(this, EFFECT.shadowY, value); else native.canvasAttributes(this); }
    };
    Object.keys(effectAttributes).forEach(function (name) {
      var d = Object.getOwnPropertyDescriptor(effectAttributes, name);
      d.enumerable = true;
      d.configurable = true;
      contextMember(name, d);
    });

    // Image smoothing: whether pictures drawn scaled are blended (on by default) and the quality asked of it (low, medium or high; low by default).  A value the attribute cannot take is ignored.
    var QUALITIES = ['low', 'medium', 'high'];
    var smoothingAttributes = {
      get imageSmoothingEnabled() { native.canvasAttributes(this); return native.canvasOp(this, OP.smoothingGet, 0) !== 0; },
      set imageSmoothingEnabled(value) { native.canvasAttributes(this); call(this, OP.smoothingSet, [0, value ? 1 : 0]); },
      get imageSmoothingQuality() { native.canvasAttributes(this); return QUALITIES[native.canvasOp(this, OP.smoothingGet, 1)]; },
      set imageSmoothingQuality(value) { var i = QUALITIES.indexOf(String(value)); native.canvasAttributes(this); if (i >= 0) call(this, OP.smoothingSet, [1, i]); }
    };
    Object.keys(smoothingAttributes).forEach(function (name) {
      var d = Object.getOwnPropertyDescriptor(smoothingAttributes, name);
      d.enumerable = true;
      d.configurable = true;
      contextMember(name, d);
    });

    // CanvasPattern's setTransform takes a DOMMatrix2DInit (the identity when none is given); a number that is not finite makes a pattern that paints nothing.
    if (typeof g.CanvasPattern === 'function') {
      OBJECT_DEFINE_PROPERTY(g.CanvasPattern.prototype, 'setTransform', {
        value: { setTransform: function setTransform() {
          var list = matrixInit(arguments[0], 'CanvasPattern', true);
          if (list !== null) REFLECT_APPLY(native.canvasPatternMatrix, null, [this].concat(list));
        } }.setTransform,
        writable: true, configurable: true, enumerable: true
      });
      OBJECT_DEFINE_PROPERTY(g.CanvasPattern.prototype.setTransform, 'length', { value: 0, configurable: true });
    }
  })();
