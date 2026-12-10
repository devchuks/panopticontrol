import 'dart:async';
import 'dart:convert';

import 'package:panopticontrol_window/src/transport.dart';

/// Stands in for the pipe: tests push events in and read what the window sent.
class FakeTransport implements Transport {
  final _events = StreamController<TransportEvent>.broadcast(sync: true);
  final sent = <Map<String, dynamic>>[];
  bool disposed = false;

  @override
  Stream<TransportEvent> get events => _events.stream;

  @override
  void send(String json) => sent.add(jsonDecode(json) as Map<String, dynamic>);

  @override
  void dispose() => disposed = true;

  void push(TransportEvent e) => _events.add(e);
  void receive(Map<String, dynamic> m) => _events.add(Received(jsonEncode(m)));

  void connectAndWelcome({List<String> topics = const ['readings', 'processes', 'status'],
      List<String> methods = const ['system_info', 'process_history', 'status']}) {
    push(const Connected(r'C:\x\panopticontrol-service.exe'));
    receive({'type': 'welcome', 'version': 1, 'topics': topics, 'methods': methods});
  }

  void event(String topic, Map<String, dynamic> data, {int seq = 1}) =>
      receive({'type': 'event', 'topic': topic, 'seq': seq, 'data': data});

  List<Map<String, dynamic>> ofType(String type) => sent.where((m) => m['type'] == type).toList();
}
