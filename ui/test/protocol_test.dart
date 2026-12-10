import 'dart:convert';

import 'package:flutter_test/flutter_test.dart';
import 'package:panopticontrol_window/src/protocol.dart';

void main() {
  test('frames round-trip, including UTF-8', () {
    final r = FrameReader();
    final bytes = [...encodeFrame('{"a":1}'), ...encodeFrame(''), ...encodeFrame('"Ünï ™"')];
    expect(r.add(bytes), ['{"a":1}', '', '"Ünï ™"']);
  });

  test('a frame split across many reads comes out once, whole', () {
    final r = FrameReader();
    final bytes = encodeFrame(jsonEncode({'type': 'event', 'data': 'x' * 300}));
    final out = <String>[];
    for (final b in bytes) {
      out.addAll(r.add([b]));
    }
    expect(out, hasLength(1));
    expect(jsonDecode(out.single)['data'], 'x' * 300);
  });

  test('length prefix is little-endian, same as the service', () {
    expect(encodeFrame('x' * 258).sublist(0, 4), [2, 1, 0, 0]);
  });

  test('an oversized frame fails the reader without buffering it', () {
    final r = FrameReader();
    expect(r.add([0xFF, 0xFF, 0xFF, 0x7F, 1, 2, 3]), isEmpty);
    expect(r.failed, isTrue);
    expect(r.add(encodeFrame('later')), isEmpty);
  });

  test('client messages match the service protocol', () {
    expect(jsonDecode(helloMessage()), {'type': 'hello', 'version': 1});
    expect(jsonDecode(subscribeMessage('subscribe', ['readings'])), {
      'type': 'subscribe',
      'topics': ['readings'],
    });
    expect(jsonDecode(requestMessage(4, 'system_info'))['id'], 4);
  });
}
