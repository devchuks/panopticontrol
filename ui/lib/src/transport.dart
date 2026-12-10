// What the window needs from a connection to the service. The real one is the named pipe
// (pipe_transport.dart); tests use a fake.

sealed class TransportEvent {
  const TransportEvent();
}

/// Connected to the real service; [serverProgram] is the full path of the program on the other end.
class Connected extends TransportEvent {
  const Connected(this.serverProgram);
  final String serverProgram;
}

/// Not connected. [reason] is shown to the user as is.
class Disconnected extends TransportEvent {
  const Disconnected(this.reason, {this.retryIn});
  final String reason;
  final Duration? retryIn;
}

/// One whole message from the service (JSON text).
class Received extends TransportEvent {
  const Received(this.json);
  final String json;
}

abstract class Transport {
  Stream<TransportEvent> get events;

  /// Sends one message. Dropped if not connected (the connection re-sends its state on reconnect).
  void send(String json);

  void dispose();
}
