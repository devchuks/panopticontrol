// The real connection: the named pipe \\.\pipe\Panopticontrol, through Windows' own functions
// called directly with dart:ffi (no plugin, no native code of ours).
//
// All pipe I/O runs on a background isolate (its own thread), so the UI never waits on it.
// That isolate uses overlapped (asynchronous) I/O and sleeps in WaitForMultipleObjects on two
// events: "bytes arrived" and "the UI has something to send". It never polls; with nothing
// happening it uses no CPU.

import 'dart:async';
import 'dart:ffi';
import 'dart:isolate';
import 'dart:typed_data';

import 'package:ffi/ffi.dart';

import 'protocol.dart';
import 'transport.dart';

const defaultPipeName = r'\\.\pipe\Panopticontrol';
const serviceProgramName = 'panopticontrol-service.exe';

// --- Windows constants -----------------------------------------------------------------
const _genericRead = 0x80000000;
const _genericWrite = 0x40000000;
const _openExisting = 3;
const _fileFlagOverlapped = 0x40000000;
const _securitySqosPresent = 0x00100000;
const _securityIdentification = 0x00010000; // the service may check who we are, not act as us
const _invalidHandle = -1;
const _errorFileNotFound = 2;
const _errorPipeBusy = 231;
const _errorIoPending = 997;
const _infinite = 0xFFFFFFFF;
const _processQueryLimitedInformation = 0x1000;

final class _Overlapped extends Struct {
  @IntPtr()
  external int internal;
  @IntPtr()
  external int internalHigh;
  @Uint32()
  external int offset;
  @Uint32()
  external int offsetHigh;
  @IntPtr()
  external int hEvent;
}

/// The kernel32 functions we use. "Leaf" calls are quick and never call back into Dart; they also
/// keep Windows' last-error value intact for the GetLastError call right after them. Calls that
/// can block (the waits) must not be leaf calls, or they would hold up garbage collection.
class _Kernel32 {
  _Kernel32() {
    final k = DynamicLibrary.open('kernel32.dll');
    createFile = k.lookupFunction<
        IntPtr Function(Pointer<Utf16>, Uint32, Uint32, Pointer<Void>, Uint32, Uint32, IntPtr),
        int Function(Pointer<Utf16>, int, int, Pointer<Void>, int, int, int)>('CreateFileW', isLeaf: true);
    readFile = k.lookupFunction<
        Int32 Function(IntPtr, Pointer<Uint8>, Uint32, Pointer<Uint32>, Pointer<_Overlapped>),
        int Function(int, Pointer<Uint8>, int, Pointer<Uint32>, Pointer<_Overlapped>)>('ReadFile', isLeaf: true);
    writeFile = k.lookupFunction<
        Int32 Function(IntPtr, Pointer<Uint8>, Uint32, Pointer<Uint32>, Pointer<_Overlapped>),
        int Function(int, Pointer<Uint8>, int, Pointer<Uint32>, Pointer<_Overlapped>)>('WriteFile', isLeaf: true);
    getOverlappedResult = k.lookupFunction<
        Int32 Function(IntPtr, Pointer<_Overlapped>, Pointer<Uint32>, Int32),
        int Function(int, Pointer<_Overlapped>, Pointer<Uint32>, int)>('GetOverlappedResult');
    cancelIoEx = k.lookupFunction<Int32 Function(IntPtr, Pointer<_Overlapped>),
        int Function(int, Pointer<_Overlapped>)>('CancelIoEx', isLeaf: true);
    closeHandle = k.lookupFunction<Int32 Function(IntPtr), int Function(int)>('CloseHandle', isLeaf: true);
    createEvent = k.lookupFunction<IntPtr Function(Pointer<Void>, Int32, Int32, Pointer<Utf16>),
        int Function(Pointer<Void>, int, int, Pointer<Utf16>)>('CreateEventW', isLeaf: true);
    setEvent = k.lookupFunction<Int32 Function(IntPtr), int Function(int)>('SetEvent', isLeaf: true);
    waitForMultipleObjects = k.lookupFunction<Uint32 Function(Uint32, Pointer<IntPtr>, Int32, Uint32),
        int Function(int, Pointer<IntPtr>, int, int)>('WaitForMultipleObjects');
    waitForSingleObject =
        k.lookupFunction<Uint32 Function(IntPtr, Uint32), int Function(int, int)>('WaitForSingleObject');
    waitNamedPipe = k.lookupFunction<Int32 Function(Pointer<Utf16>, Uint32), int Function(Pointer<Utf16>, int)>(
        'WaitNamedPipeW');
    getNamedPipeServerProcessId = k.lookupFunction<Int32 Function(IntPtr, Pointer<Uint32>),
        int Function(int, Pointer<Uint32>)>('GetNamedPipeServerProcessId', isLeaf: true);
    openProcess = k.lookupFunction<IntPtr Function(Uint32, Int32, Uint32), int Function(int, int, int)>(
        'OpenProcess',
        isLeaf: true);
    queryFullProcessImageName = k.lookupFunction<Int32 Function(IntPtr, Uint32, Pointer<Utf16>, Pointer<Uint32>),
        int Function(int, int, Pointer<Utf16>, Pointer<Uint32>)>('QueryFullProcessImageNameW', isLeaf: true);
    getLastError = k.lookupFunction<Uint32 Function(), int Function()>('GetLastError', isLeaf: true);
    // Call it once now: the first call may do one-time setup that would overwrite the very value
    // we want to read (the win32 package does the same).
    getLastError();
  }

  late final int Function(Pointer<Utf16>, int, int, Pointer<Void>, int, int, int) createFile;
  late final int Function(int, Pointer<Uint8>, int, Pointer<Uint32>, Pointer<_Overlapped>) readFile;
  late final int Function(int, Pointer<Uint8>, int, Pointer<Uint32>, Pointer<_Overlapped>) writeFile;
  late final int Function(int, Pointer<_Overlapped>, Pointer<Uint32>, int) getOverlappedResult;
  late final int Function(int, Pointer<_Overlapped>) cancelIoEx;
  late final int Function(int) closeHandle;
  late final int Function(Pointer<Void>, int, int, Pointer<Utf16>) createEvent;
  late final int Function(int) setEvent;
  late final int Function(int, Pointer<IntPtr>, int, int) waitForMultipleObjects;
  late final int Function(int, int) waitForSingleObject;
  late final int Function(Pointer<Utf16>, int) waitNamedPipe;
  late final int Function(int, Pointer<Uint32>) getNamedPipeServerProcessId;
  late final int Function(int, int, int) openProcess;
  late final int Function(int, int, Pointer<Utf16>, Pointer<Uint32>) queryFullProcessImageName;
  late final int Function() getLastError;
}

class PipeTransport implements Transport {
  PipeTransport({String pipeName = defaultPipeName}) {
    _wake = _k.createEvent(nullptr, 0, 0, nullptr); // auto-reset
    _fromIsolate.listen(_onIsolateMessage);
    _exit.listen((_) {
      _k.closeHandle(_wake);
      _exit.close();
    });
    Isolate.spawn(_pipeIsolateMain, (_fromIsolate.sendPort, _wake, pipeName),
        debugName: 'pipe', onExit: _exit.sendPort);
  }

  final _k = _Kernel32();
  final _fromIsolate = ReceivePort();
  final _exit = ReceivePort();
  final _events = StreamController<TransportEvent>.broadcast();
  late final int _wake;
  SendPort? _toIsolate;

  @override
  Stream<TransportEvent> get events => _events.stream;

  @override
  void send(String json) {
    final port = _toIsolate;
    if (port == null) return;
    port.send(json);
    _k.setEvent(_wake); // the isolate may be asleep in WaitForMultipleObjects
  }

  @override
  void dispose() {
    _toIsolate?.send(null);
    _k.setEvent(_wake);
    _fromIsolate.close();
    _events.close();
  }

  void _onIsolateMessage(Object? m) {
    if (m is SendPort) {
      _toIsolate = m;
      return;
    }
    final list = m! as List<Object?>;
    switch (list[0]) {
      case 'connected':
        _events.add(Connected(list[1]! as String));
      case 'disconnected':
        _events.add(Disconnected(list[1]! as String, retryIn: Duration(milliseconds: list[2]! as int)));
      case 'message':
        _events.add(Received(list[1]! as String));
    }
  }
}

// ---------------------------------------------------------------------------------------
// Everything below runs on the pipe isolate.

const _statusPending = 0x103;

/// Did an overlapped ReadFile/WriteFile start (or finish)? Besides GetLastError == ERROR_IO_PENDING,
/// this also trusts the OVERLAPPED itself (Windows sets Internal to STATUS_PENDING while the I/O is
/// in flight) and the event (set once it finished), so a clobbered last-error value can't make a
/// healthy connection look broken.
bool _started(_Kernel32 k, int ok, int error, Pointer<_Overlapped> ov, int event) =>
    ok != 0 ||
    error == _errorIoPending ||
    ov.ref.internal == _statusPending ||
    k.waitForSingleObject(event, 0) == 0;

Future<void> _pipeIsolateMain((SendPort, int, String) args) async {
  final (toMain, wake, pipeName) = args;
  final k = _Kernel32();
  final inbox = ReceivePort();
  toMain.send(inbox.sendPort);

  final outgoing = <String>[];
  var closing = false;
  inbox.listen((m) {
    if (m == null) {
      closing = true;
    } else {
      outgoing.add(m as String);
    }
  });
  // Lets queued messages from the UI reach `outgoing` (they arrive as events on this isolate).
  Future<void> drainInbox() => Future<void>.delayed(Duration.zero);

  const bufferSize = 64 * 1024;
  final name = pipeName.toNativeUtf16();
  final buffer = calloc<Uint8>(bufferSize);
  final count = calloc<Uint32>();
  final readOv = calloc<_Overlapped>();
  final writeOv = calloc<_Overlapped>();
  final handles = calloc<IntPtr>(2);
  final readEvent = k.createEvent(nullptr, 1, 0, nullptr);
  final writeEvent = k.createEvent(nullptr, 1, 0, nullptr);

  // Sleeps up to `delay`, but wakes early if the UI sends something (e.g. "close").
  Future<void> pause(Duration delay) async {
    k.waitForSingleObject(wake, delay.inMilliseconds);
    await drainInbox();
    outgoing.clear(); // not connected: the connection re-sends its state when it reconnects
  }

  String serverProgram(int pipe) {
    final pid = calloc<Uint32>();
    final path = calloc<Uint16>(1024).cast<Utf16>();
    final size = calloc<Uint32>()..value = 1024;
    try {
      if (k.getNamedPipeServerProcessId(pipe, pid) == 0) return '';
      final process = k.openProcess(_processQueryLimitedInformation, 0, pid.value);
      if (process == 0) return '';
      final ok = k.queryFullProcessImageName(process, 0, path, size);
      k.closeHandle(process);
      return ok == 0 ? '' : path.toDartString(length: size.value);
    } finally {
      calloc.free(pid);
      calloc.free(path);
      calloc.free(size);
    }
  }

  var backoff = const Duration(milliseconds: 500);
  const maxBackoff = Duration(seconds: 10);
  void nextBackoff() {
    final doubled = backoff * 2;
    backoff = doubled > maxBackoff ? maxBackoff : doubled;
  }

  while (!closing) {
    // 1. Connect.
    final pipe = k.createFile(name, _genericRead | _genericWrite, 0, nullptr, _openExisting,
        _fileFlagOverlapped | _securitySqosPresent | _securityIdentification, 0);
    if (pipe == _invalidHandle) {
      final error = k.getLastError();
      if (error == _errorPipeBusy) {
        k.waitNamedPipe(name, 2000); // every slot taken for a moment; wait for one
        continue;
      }
      toMain.send([
        'disconnected',
        error == _errorFileNotFound
            ? 'The Panopticontrol service is not running.'
            : 'Could not connect to the service (Windows error $error).',
        backoff.inMilliseconds,
      ]);
      await pause(backoff);
      nextBackoff();
      continue;
    }

    // 2. Make sure the other end is really the service, not another program using the name.
    final program = serverProgram(pipe);
    if (!program.toLowerCase().endsWith('\\$serviceProgramName')) {
      k.closeHandle(pipe);
      toMain.send([
        'disconnected',
        'Another program is using the service\'s pipe name (${program.isEmpty ? 'unknown' : program}). '
            'Not connecting.',
        backoff.inMilliseconds,
      ]);
      await pause(backoff);
      nextBackoff();
      continue;
    }
    backoff = const Duration(milliseconds: 500);
    await drainInbox();
    outgoing.clear();
    toMain.send(['connected', program]);

    // 3. Read and write until the service goes away or the UI closes.
    final reader = FrameReader();
    var reading = false;
    String? lost;
    while (!closing && lost == null) {
      if (!reading) {
        readOv.ref
          ..internal = 0
          ..internalHigh = 0
          ..offset = 0
          ..offsetHigh = 0
          ..hEvent = readEvent;
        final ok = k.readFile(pipe, buffer, bufferSize, nullptr, readOv);
        final error = ok == 0 ? k.getLastError() : 0;
        if (!_started(k, ok, error, readOv, readEvent)) {
          lost = 'The service closed the connection (read error $error, status ${readOv.ref.internal}).';
          break;
        }
        reading = true;
      }
      handles[0] = readEvent;
      handles[1] = wake;
      final woke = k.waitForMultipleObjects(2, handles, 0, _infinite);
      if (woke == 0) {
        reading = false;
        if (k.getOverlappedResult(pipe, readOv, count, 0) == 0) {
          lost = 'The service closed the connection.';
          break;
        }
        for (final message in reader.add(Uint8List.fromList(buffer.asTypedList(count.value)))) {
          toMain.send(['message', message]);
        }
        if (reader.failed) {
          lost = 'The service sent a message that was too large.';
          break;
        }
      }
      await drainInbox();
      while (outgoing.isNotEmpty && !closing) {
        final frame = encodeFrame(outgoing.removeAt(0));
        final data = calloc<Uint8>(frame.length);
        data.asTypedList(frame.length).setAll(0, frame);
        writeOv.ref
          ..internal = 0
          ..internalHigh = 0
          ..offset = 0
          ..offsetHigh = 0
          ..hEvent = writeEvent;
        final ok = k.writeFile(pipe, data, frame.length, nullptr, writeOv);
        final started = _started(k, ok, ok == 0 ? k.getLastError() : 0, writeOv, writeEvent);
        final done = started && k.getOverlappedResult(pipe, writeOv, count, 1) != 0;
        calloc.free(data);
        if (!done) {
          lost = 'The service closed the connection.';
          break;
        }
      }
    }

    if (reading) {
      k.cancelIoEx(pipe, readOv);
      k.getOverlappedResult(pipe, readOv, count, 1); // wait for the cancel before reusing buffers
    }
    k.closeHandle(pipe);
    if (!closing) {
      toMain.send(['disconnected', lost ?? 'Disconnected.', backoff.inMilliseconds]);
      await pause(backoff);
    }
  }

  k.closeHandle(readEvent);
  k.closeHandle(writeEvent);
  calloc.free(handles);
  calloc.free(writeOv);
  calloc.free(readOv);
  calloc.free(count);
  calloc.free(buffer);
  calloc.free(name);
  inbox.close();
}
