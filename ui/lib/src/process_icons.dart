// Program icons for the process list. The window reads each .exe's small icon itself (it runs as
// the signed-in user and the service already sends the path), on a background isolate so the
// list never stalls. Icons are cached by path; the cache is capped.

import 'dart:async';
import 'dart:collection';
import 'dart:ffi';
import 'dart:io' show Platform;
import 'dart:isolate';
import 'dart:typed_data';
import 'dart:ui' as ui;

import 'package:ffi/ffi.dart';
import 'package:flutter/foundation.dart';

/// One icon as straight-alpha RGBA pixels.
typedef IconPixels = ({int width, int height, Uint8List rgba});

/// Loads icons for a batch of .exe paths; a path maps to null if it has no icon or can't be read.
typedef IconLoader = Future<Map<String, IconPixels?>> Function(List<String> paths);

class ProcessIcons extends ChangeNotifier {
  ProcessIcons(this._loader, {this.capacity = 512});

  /// The one the app uses. Under `flutter test` it loads nothing (tests use their own loader).
  static ProcessIcons shared = ProcessIcons(
      Platform.isWindows && !Platform.environment.containsKey('FLUTTER_TEST') ? loadWindowsIcons : _none);

  static Future<Map<String, IconPixels?>> _none(List<String> paths) async => {for (final p in paths) p: null};

  final IconLoader _loader;
  final int capacity;
  // Insertion order doubles as age: a hit moves the entry to the end, the oldest is dropped first.
  final _cache = LinkedHashMap<String, ui.Image?>();
  final _queued = <String>{};
  bool _loading = false;

  int get cached => _cache.length;

  /// The icon if it's ready. Otherwise queues it and returns null; listeners hear when it arrives.
  ui.Image? iconFor(String path) {
    if (path.isEmpty) return null;
    final key = path.toLowerCase();
    if (_cache.containsKey(key)) {
      final image = _cache.remove(key);
      _cache[key] = image;
      return image;
    }
    if (_queued.add(key) && !_loading) scheduleMicrotask(_loadQueued);
    return null;
  }

  Future<void> _loadQueued() async {
    if (_loading || _queued.isEmpty) return;
    _loading = true;
    final batch = _queued.toList();
    _queued.clear();
    try {
      final loaded = await _loader(batch);
      for (final path in batch) {
        final pixels = loaded[path];
        _put(path, pixels == null ? null : await _decode(pixels));
      }
    } catch (_) {
      for (final path in batch) {
        _put(path, null); // don't keep retrying a path that failed
      }
    } finally {
      _loading = false;
    }
    notifyListeners();
    if (_queued.isNotEmpty) scheduleMicrotask(_loadQueued);
  }

  void _put(String key, ui.Image? image) {
    _cache[key] = image;
    while (_cache.length > capacity) {
      final oldest = _cache.keys.first;
      _cache.remove(oldest)?.dispose();
    }
  }

  static Future<ui.Image> _decode(IconPixels p) {
    final done = Completer<ui.Image>();
    ui.decodeImageFromPixels(p.rgba, p.width, p.height, ui.PixelFormat.rgba8888, done.complete);
    return done.future;
  }

  @override
  void dispose() {
    for (final image in _cache.values) {
      image?.dispose();
    }
    _cache.clear();
    super.dispose();
  }
}

// --- Windows ---------------------------------------------------------------------------------

/// Reads each path's small icon on a background isolate.
Future<Map<String, IconPixels?>> loadWindowsIcons(List<String> paths) =>
    Isolate.run(() => {for (final p in paths) p: _readIcon(p)});

typedef _ExtractIconExNative = Uint32 Function(Pointer<Utf16>, Int32, Pointer<IntPtr>, Pointer<IntPtr>, Uint32);
typedef _ExtractIconEx = int Function(Pointer<Utf16>, int, Pointer<IntPtr>, Pointer<IntPtr>, int);
typedef _StockIconNative = Int32 Function(Int32, Uint32, Pointer<Uint8>);
typedef _StockIcon = int Function(int, int, Pointer<Uint8>);
typedef _HandleBoolNative = Int32 Function(IntPtr);
typedef _HandleBool = int Function(int);
typedef _GetIconInfoNative = Int32 Function(IntPtr, Pointer<Uint8>);
typedef _GetIconInfo = int Function(int, Pointer<Uint8>);
typedef _GetObjectNative = Int32 Function(IntPtr, Int32, Pointer<Uint8>);
typedef _GetObject = int Function(int, int, Pointer<Uint8>);
typedef _GetDCNative = IntPtr Function(IntPtr);
typedef _GetDC = int Function(int);
typedef _ReleaseDCNative = Int32 Function(IntPtr, IntPtr);
typedef _ReleaseDC = int Function(int, int);
typedef _GetDIBitsNative = Int32 Function(IntPtr, IntPtr, Uint32, Uint32, Pointer<Uint8>, Pointer<Uint8>, Uint32);
typedef _GetDIBits = int Function(int, int, int, int, Pointer<Uint8>, Pointer<Uint8>, int);

class _Win {
  _Win() {
    final shell32 = DynamicLibrary.open('shell32.dll');
    final user32 = DynamicLibrary.open('user32.dll');
    final gdi32 = DynamicLibrary.open('gdi32.dll');
    extractIconEx = shell32.lookupFunction<_ExtractIconExNative, _ExtractIconEx>('ExtractIconExW');
    stockIcon = shell32.lookupFunction<_StockIconNative, _StockIcon>('SHGetStockIconInfo');
    destroyIcon = user32.lookupFunction<_HandleBoolNative, _HandleBool>('DestroyIcon');
    getIconInfo = user32.lookupFunction<_GetIconInfoNative, _GetIconInfo>('GetIconInfo');
    getDC = user32.lookupFunction<_GetDCNative, _GetDC>('GetDC');
    releaseDC = user32.lookupFunction<_ReleaseDCNative, _ReleaseDC>('ReleaseDC');
    getObject = gdi32.lookupFunction<_GetObjectNative, _GetObject>('GetObjectW');
    getDIBits = gdi32.lookupFunction<_GetDIBitsNative, _GetDIBits>('GetDIBits');
    deleteObject = gdi32.lookupFunction<_HandleBoolNative, _HandleBool>('DeleteObject');
  }
  late final _ExtractIconEx extractIconEx;
  late final _StockIcon stockIcon;
  late final _HandleBool destroyIcon;
  late final _GetIconInfo getIconInfo;
  late final _GetDC getDC;
  late final _ReleaseDC releaseDC;
  late final _GetObject getObject;
  late final _GetDIBits getDIBits;
  late final _HandleBool deleteObject;
}

_Win? _win;

IconPixels? _readIcon(String path) {
  final w = _win ??= _Win();
  return using((arena) {
    final small = arena<IntPtr>();
    var icon = 0;
    if (w.extractIconEx(path.toNativeUtf16(allocator: arena), 0, nullptr, small, 1) != 0) icon = small.value;
    if (icon == 0) {
      // No icon of its own (svchost, dwm...) or a file we can't read: Windows' standard program
      // icon, as Task Manager shows. SHSTOCKICONINFO (x64): cbSize, padding, hIcon @8, ... 544 bytes.
      const siidApplication = 2, shgsiIcon = 0x100, shgsiSmallIcon = 0x1;
      final info = arena<Uint8>(544);
      info.cast<Uint32>().value = 544;
      if (w.stockIcon(siidApplication, shgsiIcon | shgsiSmallIcon, info) != 0) return null;
      icon = info.cast<IntPtr>()[1];
      if (icon == 0) return null;
    }
    // ICONINFO (x64): fIcon, xHotspot, yHotspot, padding, hbmMask @16, hbmColor @24.
    final info = arena<Uint8>(32);
    if (w.getIconInfo(icon, info) == 0) {
      w.destroyIcon(icon);
      return null;
    }
    final mask = info.cast<IntPtr>()[2];
    final color = info.cast<IntPtr>()[3];
    try {
      if (color == 0) return null; // old black-and-white icon; not worth drawing
      // BITMAP (x64): bmType, bmWidth @4, bmHeight @8, ...
      final bitmap = arena<Uint8>(32);
      if (w.getObject(color, 32, bitmap) == 0) return null;
      final width = bitmap.cast<Int32>()[1];
      final height = bitmap.cast<Int32>()[2];
      if (width <= 0 || height <= 0 || width > 256 || height > 256) return null;
      final pixels = _bits(w, color, width, height, arena);
      final maskBits = _bits(w, mask, width, height, arena);
      if (pixels == null) return null;
      // BGRA -> RGBA. Icons without an alpha channel take their transparency from the mask.
      var anyAlpha = false;
      for (var i = 3; i < pixels.length; i += 4) {
        if (pixels[i] != 0) {
          anyAlpha = true;
          break;
        }
      }
      for (var i = 0; i < pixels.length; i += 4) {
        final b = pixels[i];
        pixels[i] = pixels[i + 2];
        pixels[i + 2] = b;
        if (!anyAlpha) pixels[i + 3] = (maskBits != null && maskBits[i] != 0) ? 0 : 255;
      }
      return (width: width, height: height, rgba: pixels);
    } finally {
      if (mask != 0) w.deleteObject(mask);
      if (color != 0) w.deleteObject(color);
      w.destroyIcon(icon);
    }
  });
}

/// A bitmap's pixels as 32-bit top-down BGRA, or null.
Uint8List? _bits(_Win w, int bitmap, int width, int height, Arena arena) {
  if (bitmap == 0) return null;
  // BITMAPINFOHEADER (40 bytes) + room for a colour table.
  final header = arena<Uint8>(40 + 256 * 4);
  final h = ByteData.sublistView(header.asTypedList(40));
  h.setUint32(0, 40, Endian.little); // biSize
  h.setInt32(4, width, Endian.little);
  h.setInt32(8, -height, Endian.little); // negative = top-down rows
  h.setUint16(12, 1, Endian.little); // planes
  h.setUint16(14, 32, Endian.little); // bits per pixel
  final out = arena<Uint8>(width * height * 4);
  final dc = w.getDC(0);
  try {
    if (w.getDIBits(dc, bitmap, 0, height, out, header, 0 /* DIB_RGB_COLORS */) == 0) return null;
  } finally {
    w.releaseDC(0, dc);
  }
  return Uint8List.fromList(out.asTypedList(width * height * 4));
}
