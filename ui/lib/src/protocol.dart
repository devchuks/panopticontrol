// Framing for the service pipe: a 4-byte little-endian length, then UTF-8 JSON.
// Must match src/ipc/protocol.h in the service.

import 'dart:convert';
import 'dart:typed_data';

const int protocolVersion = 1;
const int maxMessageBytes = 1024 * 1024;

Uint8List encodeFrame(String json) {
  final payload = utf8.encode(json);
  final out = Uint8List(4 + payload.length);
  ByteData.view(out.buffer).setUint32(0, payload.length, Endian.little);
  out.setRange(4, out.length, payload);
  return out;
}

/// Collects bytes as they arrive, in any chunk sizes, and hands out whole messages.
class FrameReader {
  final BytesBuilder _pending = BytesBuilder(copy: true);
  bool _failed = false;

  bool get failed => _failed;

  /// Adds bytes and returns every message they complete. After a frame announces more than
  /// [maxMessageBytes] the reader fails and returns nothing more.
  List<String> add(List<int> bytes) {
    if (_failed) return const [];
    _pending.add(bytes);
    final messages = <String>[];
    var data = _pending.takeBytes();
    var offset = 0;
    while (data.length - offset >= 4) {
      final n = ByteData.sublistView(data, offset, offset + 4).getUint32(0, Endian.little);
      if (n > maxMessageBytes) {
        _failed = true;
        return messages;
      }
      if (data.length - offset - 4 < n) break;
      messages.add(utf8.decode(data.sublist(offset + 4, offset + 4 + n), allowMalformed: true));
      offset += 4 + n;
    }
    if (offset < data.length) _pending.add(data.sublist(offset));
    return messages;
  }
}

String helloMessage() => jsonEncode({'type': 'hello', 'version': protocolVersion});

String subscribeMessage(String type, Iterable<String> topics) =>
    jsonEncode({'type': type, 'topics': topics.toList()});

String requestMessage(int id, String method, [Map<String, Object?> params = const {}]) =>
    jsonEncode({'type': 'request', 'id': id, 'method': method, 'params': params});
