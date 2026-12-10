// Connects to the service with the window's own pipe code (no UI) and prints what happens.
// Usage (from ui/): dart run tool/pipe_probe.dart [seconds]
import 'dart:async';
import 'dart:io';

import 'package:panopticontrol_window/src/pipe_transport.dart';
import 'package:panopticontrol_window/src/protocol.dart';
import 'package:panopticontrol_window/src/transport.dart';

Future<void> main(List<String> args) async {
  final seconds = args.isEmpty ? 12 : int.parse(args.first);
  final t = PipeTransport();
  t.events.listen((e) {
    switch (e) {
      case Connected(:final serverProgram):
        stdout.writeln('connected to $serverProgram');
        t.send(helloMessage());
        t.send(subscribeMessage('subscribe', ['status']));
      case Disconnected(:final reason, :final retryIn):
        stdout.writeln('disconnected: $reason (retry in $retryIn)');
      case Received(:final json):
        stdout.writeln('received: ${json.length > 160 ? '${json.substring(0, 160)}...' : json}');
    }
  });
  await Future<void>.delayed(Duration(seconds: seconds));
  t.dispose();
  await Future<void>.delayed(const Duration(milliseconds: 300));
  exit(0);
}
