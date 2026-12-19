// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Canvas: width and height reflect the attributes (300 by 150 when absent or not a number); setting one starts the 2D context again; toDataURL and toBlob give the picture as a PNG
  if (typeof g.HTMLCanvasElement === 'function') (function () {
    var P = g.HTMLCanvasElement.prototype;
    [['width', 300], ['height', 150]].forEach(function (d) {
      var name = d[0], fallback = d[1];
      Object.defineProperty(P, name, {
        get: function () {
          var v = parseInt(this.getAttribute(name), 10);
          return isFinite(v) && v >= 0 && v <= 2147483647 ? v : fallback;
        },
        set: function (v) {
          v = Math.trunc(Number(v));
          this.setAttribute(name, String(isFinite(v) && v >= 0 && v <= 2147483647 ? v : fallback));
          native.canvasReset(this);
        },
        configurable: true, enumerable: true
      });
    });
    var exports = {
      toDataURL: function toDataURL(type, quality) {
        // Only PNG is made: any other type is PNG too. A canvas with no area, or none that can have pixels, gives the empty data URL.
        var url = native.canvasEncode(this, 0);
        return url === undefined ? 'data:,' : url;
      },
      toBlob: function toBlob(callback, type, quality) {
        if (arguments.length < 1) throw new TypeError("Failed to execute 'toBlob' on 'HTMLCanvasElement': 1 argument required, but only 0 present.");
        if (typeof callback !== 'function') throw new TypeError("Failed to execute 'toBlob' on 'HTMLCanvasElement': The callback provided as parameter 1 is not a function.");
        // The picture is taken now; the callback comes in a task of its own, with a Blob (null when there was no picture).
        var buffer = native.canvasEncode(this, 1);
        g.setTimeout(function () {
          callback(buffer === undefined ? null : new g.Blob([new Uint8Array(buffer)], { type: 'image/png' }));
        }, 0);
      }
    };
    Object.keys(exports).forEach(function (name) {
      Object.defineProperty(P, name, { value: exports[name], writable: true, configurable: true, enumerable: true });
    });
  })();
  // ---- Image: crossOrigin reflects the crossorigin attribute (a picture asked for with it may be read back from a canvas when its server allows)
  if (typeof g.HTMLImageElement === 'function' && !('crossOrigin' in g.HTMLImageElement.prototype)) (function () {
    Object.defineProperty(g.HTMLImageElement.prototype, 'crossOrigin', {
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
    var imageState = new WeakMap();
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
    function imageOf(value) { return imageState.get(value); }
    class ImageData {
      constructor(first, second, ...rest) {
        var third = rest[0], fourth = rest[1];
        var data, width, height, settings, space;
        if (arguments.length < 2) throw new TypeError("Failed to construct 'ImageData': 2 arguments required, but only " + arguments.length + " present.");
        if (first instanceof Uint8ClampedArray) {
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
        imageState.set(this, { width: width, height: height, data: data, space: space });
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
      Object.defineProperty(ImageData.prototype, name, d);
    });
    tag(ImageData, 'ImageData');
    if (!g.ImageData) def(g, 'ImageData', ImageData);

    // A TextMetrics: twelve read-only numbers a context's measureText measured; a script cannot make one.
    var metricsState = new WeakMap();
    var metricsToken = {};
    var METRIC_NAMES = ['width', 'actualBoundingBoxLeft', 'actualBoundingBoxRight', 'fontBoundingBoxAscent', 'fontBoundingBoxDescent', 'actualBoundingBoxAscent', 'actualBoundingBoxDescent', 'emHeightAscent', 'emHeightDescent', 'hangingBaseline', 'alphabeticBaseline', 'ideographicBaseline'];
    class TextMetrics {
      constructor(token, numbers) {
        if (token !== metricsToken) throw new TypeError('Illegal constructor');
        metricsState.set(this, numbers);
      }
    }
    METRIC_NAMES.forEach(function (name, index) {
      Object.defineProperty(TextMetrics.prototype, name, {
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
    var methods = {
      getImageData(sx, sy, sw, sh, settings = undefined) {
        var m = 'getImageData', data;
        var bits = native.canvasAttributes(this);
        if (arguments.length < 4) throw new TypeError("Failed to execute 'getImageData' on '" + O + "': 4 arguments required, but only " + arguments.length + " present.");
        sx = toLong(sx, O, m, 1); sy = toLong(sy, O, m, 2); sw = toLong(sw, O, m, 3); sh = toLong(sh, O, m, 4);
        settingsSpace(settings, O, m);
        if (sw === 0 || sh === 0) throw canvasDOM("Failed to execute 'getImageData' on '" + O + "': The source width or height is 0.", 'IndexSizeError');
        // A canvas something of another origin was drawn on may not be read.
        if ((bits & 4) !== 0) throw canvasDOM("Failed to execute 'getImageData' on '" + O + "': The canvas has been tainted by cross-origin data.", 'SecurityError');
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
      Object.defineProperty(g.CanvasRenderingContext2D.prototype, name, { value: methods[name], writable: true, configurable: true, enumerable: true });
    });
  })();
