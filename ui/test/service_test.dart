import 'package:flutter_test/flutter_test.dart';
import 'package:panopticontrol_window/src/service.dart';
import 'package:panopticontrol_window/src/transport.dart';

import 'fake_transport.dart';

void main() {
  late FakeTransport t;
  late ServiceConnection s;

  setUp(() {
    t = FakeTransport();
    s = ServiceConnection(t, ownMemory: () => 80 * 1024 * 1024);
  });

  test('says hello on connect and subscribes only to what the page wants', () {
    s.showPageTopics({'readings'});
    t.connectAndWelcome();
    expect(t.sent.first, {'type': 'hello', 'version': 1});
    expect(s.state, LinkState.connected);
    final sub = t.ofType('subscribe').single;
    expect(Set.from(sub['topics'] as List), {'readings', 'status'});
  });

  test('switching pages unsubscribes the old topic and subscribes the new one', () {
    s.showPageTopics({'readings'});
    t.connectAndWelcome();
    t.sent.clear();
    s.showPageTopics({'processes'});
    expect(t.ofType('unsubscribe').single['topics'], ['readings']);
    expect(t.ofType('subscribe').single['topics'], ['processes']);
  });

  test('topics the service does not offer are not asked for', () {
    s.showPageTopics({'space.growth'});
    t.connectAndWelcome(topics: ['readings', 'status']);
    expect(t.ofType('subscribe').single['topics'], ['status']);
    expect(s.offers('space.growth'), isFalse);
  });

  test('readings fill the sparkline history, capped at 60 points', () {
    t.connectAndWelcome();
    for (var i = 0; i < 70; i++) {
      t.event('readings', {
        'cpu_percent': i.toDouble(),
        'memory': {'used': 50, 'total': 100},
        'receive_bytes_per_second': null,
        'send_bytes_per_second': 1.0,
        'adapters': [],
      }, seq: i + 1);
    }
    expect(s.cpu.values, hasLength(60));
    expect(s.cpu.values.last, 69);
    expect(s.memory.values.last, 50);
    expect(s.download.values.last, isNull); // unavailable stays a gap, not 0
  });

  test('status events also record the window\'s own memory', () {
    t.connectAndWelcome();
    t.event('status', {'private_bytes': 6000000, 'cpu_percent': 0.1, 'uptime_seconds': 30});
    expect(s.windowMemoryBytes, 80 * 1024 * 1024);
  });

  test('requests are matched to responses by id', () async {
    t.connectAndWelcome();
    final a = s.request('system_info');
    final b = s.request('status');
    final ids = t.ofType('request').map((m) => m['id']).toList();
    t.receive({'type': 'response', 'id': ids[1], 'ok': true, 'data': {'which': 'b'}});
    t.receive({'type': 'response', 'id': ids[0], 'ok': false, 'error': {'code': 'x', 'message': 'nope'}});
    expect((await b)['which'], 'b');
    await expectLater(a, throwsA(isA<StateError>()));
  });

  test('disconnect fails pending requests, then reconnect re-subscribes', () async {
    s.showPageTopics({'processes'});
    t.connectAndWelcome();
    final pending = s.request('system_info');
    t.push(const Disconnected('The service closed the connection.', retryIn: Duration(milliseconds: 500)));
    expect(s.state, LinkState.disconnected);
    expect(s.message, contains('Retrying in 0.5 s'));
    await expectLater(pending, throwsA(isA<StateError>()));

    t.sent.clear();
    t.connectAndWelcome();
    expect(t.sent.first['type'], 'hello');
    expect(Set.from(t.ofType('subscribe').single['topics'] as List), {'processes', 'status'});
  });

  test('requests before the hello is answered fail at once', () {
    expect(s.request('status'), throwsA(isA<StateError>()));
  });

  test('opening a page asks the service for data now instead of waiting for its next tick', () {
    t.connectAndWelcome(methods: const ['system_info', 'refresh']);
    s.showPageTopics({'processes'});
    final refreshes = t.ofType('request').where((m) => m['method'] == 'refresh');
    expect(refreshes.length, 2); // once on connect, once for the new page
  });
}
