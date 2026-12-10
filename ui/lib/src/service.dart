// The window's view of the service: connection state, the latest data per topic, short history
// for the sparklines, and requests. Pages read from here; nothing else talks to the transport.

import 'dart:async';
import 'dart:convert';
import 'dart:io' show ProcessInfo;

import 'package:flutter/foundation.dart';

import 'protocol.dart';
import 'transport.dart';

enum LinkState { connecting, connected, disconnected }

typedef Json = Map<String, dynamic>;

/// The last [capacity] values (nulls allowed for "unavailable"), oldest first.
class History {
  History(this.capacity);
  final int capacity;
  final List<double?> values = [];

  void add(double? v) {
    values.add(v);
    if (values.length > capacity) values.removeAt(0);
  }
}

class ServiceConnection extends ChangeNotifier {
  ServiceConnection(this._transport, {int Function()? ownMemory})
      : _ownMemory = ownMemory ?? (() => ProcessInfo.currentRss) {
    _subscription = _transport.events.listen(_onEvent);
  }

  final Transport _transport;
  final int Function() _ownMemory;
  late final StreamSubscription<TransportEvent> _subscription;

  LinkState state = LinkState.connecting;
  String message = 'Connecting to the service…';
  String? serverProgram;
  Set<String> offeredTopics = {};
  Set<String> offeredMethods = {};

  Json? readings;
  Json? processes;
  Json? status;
  Json? systemInfo;
  Json? fileIndex; // the C: file list's state (batch 3): empty, scanning, ready, failed, cancelled
  Json? hardware; // batch 6: battery, SSD health, power plan and the sensor helper's readings
  int? windowMemoryBytes;

  // Sparklines: one point per readings event (every 5 s), 60 points = the last 5 minutes.
  static const historyPoints = 60;
  final cpu = History(historyPoints);
  final memory = History(historyPoints);
  final download = History(historyPoints);
  final upload = History(historyPoints);
  final gpus = <String, History>{}; // by adapter name, busiest engine %
  // Live temperatures by sensor ID: one point per hardware event (about 1 s while Hardware is
  // open), so 60 points is the "1 min" chart. Longer ranges come from sensor_history.
  final temperatures = <String, History>{};

  /// Asks the service to take readings now (the top bar's refresh button) and reloads system info.
  /// Older services without "refresh" just reload system info.
  Future<void> refresh() async {
    if (!_greeted) return;
    systemInfo = null;
    final work = <Future<void>>[loadSystemInfo()];
    if (offeredMethods.contains('refresh')) {
      work.add(request('refresh').then((_) {}, onError: (_) {}));
    }
    await Future.wait(work);
  }

  bool _greeted = false;
  Set<String> _wanted = {'status'}; // the status bar always wants "status"
  int _nextId = 1;
  final _pending = <int, Completer<Json>>{};

  /// The topics the page on screen needs. Only these (plus "status") are subscribed, so the
  /// service does no work for pages nobody is looking at.
  void showPageTopics(Set<String> topics) {
    final next = {'status', ...topics};
    if (_greeted) {
      final removed = _wanted.difference(next).intersection(offeredTopics);
      final added = next.difference(_wanted).intersection(offeredTopics);
      if (removed.isNotEmpty) _transport.send(subscribeMessage('unsubscribe', removed));
      if (added.isNotEmpty) {
        _transport.send(subscribeMessage('subscribe', added));
        _askForDataNow();
      }
    }
    _wanted = next;
  }

  /// A newly opened page would otherwise wait for the service's next 5-second tick. The service
  /// limits this to one extra reading a second. Fire and forget: the answer needs no handling.
  void _askForDataNow() {
    if (offeredMethods.contains('refresh')) _transport.send(requestMessage(_nextId++, 'refresh'));
  }

  bool offers(String topic) => !_greeted || offeredTopics.contains(topic);

  Future<Json> request(String method,
      {Map<String, Object?> params = const {}, Duration timeout = const Duration(seconds: 10)}) {
    if (!_greeted) return Future.error(StateError('Not connected to the service.'));
    final id = _nextId++;
    final completer = Completer<Json>();
    _pending[id] = completer;
    _transport.send(requestMessage(id, method, params));
    return completer.future.timeout(timeout, onTimeout: () {
      _pending.remove(id);
      throw TimeoutException('The service did not answer.');
    });
  }

  /// The file list's state, asked for when the Search or Space page opens (progress then
  /// arrives on the "index" topic).
  Future<void> loadIndexStatus() async {
    if (!offeredMethods.contains('index_status')) return;
    try {
      fileIndex = await request('index_status');
      notifyListeners();
    } catch (_) {}
  }

  /// The latest hardware snapshot, asked for when the Hardware page opens (then the "hardware"
  /// topic keeps it current).
  Future<void> loadHardware() async {
    if (!offeredMethods.contains('hardware')) return;
    try {
      _onTopic('hardware', await request('hardware'));
      notifyListeners();
    } catch (_) {}
  }

  /// Loads system info once per connection.
  Future<void> loadSystemInfo() async {
    if (systemInfo != null) return;
    try {
      systemInfo = await request('system_info');
      notifyListeners();
    } catch (_) {
      // Shown as "unavailable" by the page; retried next time it opens.
    }
  }

  void _onEvent(TransportEvent event) {
    switch (event) {
      case Connected(:final serverProgram):
        this.serverProgram = serverProgram;
        state = LinkState.connecting;
        message = 'Connected, saying hello…';
        _transport.send(helloMessage());
      case Disconnected(:final reason, :final retryIn):
        _greeted = false;
        state = LinkState.disconnected;
        message = retryIn == null ? reason : '$reason Retrying in ${_seconds(retryIn)}.';
        systemInfo = null;
        fileIndex = null;
        hardware = null;
        for (final c in _pending.values) {
          c.completeError(StateError('Disconnected from the service.'));
        }
        _pending.clear();
      case Received(:final json):
        _onMessage(json);
    }
    notifyListeners();
  }

  void _onMessage(String text) {
    final Json m;
    try {
      m = jsonDecode(text) as Json;
    } catch (_) {
      return;
    }
    switch (m['type']) {
      case 'welcome':
        offeredTopics = Set<String>.from(m['topics'] as List);
        offeredMethods = Set<String>.from(m['methods'] as List);
        _greeted = true;
        state = LinkState.connected;
        message = 'Connected';
        final topics = _wanted.intersection(offeredTopics);
        if (topics.isNotEmpty) {
          _transport.send(subscribeMessage('subscribe', topics));
          _askForDataNow();
        }
        loadIndexStatus(); // for the status bar's "Index:" text
      case 'event':
        _onTopic(m['topic'] as String, (m['data'] as Map).cast<String, dynamic>());
      case 'response':
        final c = _pending.remove(m['id']);
        if (c == null) return;
        if (m['ok'] == true) {
          c.complete((m['data'] as Map).cast<String, dynamic>());
        } else {
          c.completeError(StateError((m['error'] as Map)['message'] as String? ?? 'Request failed.'));
        }
      case 'error':
        // e.g. unknown_topic from an older service: the page shows its placeholder instead.
        break;
    }
  }

  void _onTopic(String topic, Json data) {
    switch (topic) {
      case 'readings':
        readings = data;
        cpu.add((data['cpu_percent'] as num?)?.toDouble());
        final mem = data['memory'] as Map?;
        memory.add(mem == null ? null : 100.0 * (mem['used'] as num) / (mem['total'] as num));
        download.add((data['receive_bytes_per_second'] as num?)?.toDouble());
        upload.add((data['send_bytes_per_second'] as num?)?.toDouble());
        for (final g in (data['gpus'] as List?) ?? const []) {
          final name = (g as Map)['name'] as String;
          gpus.putIfAbsent(name, () => History(historyPoints)).add((g['usage_percent'] as num?)?.toDouble());
        }
      case 'processes':
        processes = data;
      case 'index':
        fileIndex = data;
      case 'hardware':
        final sameSample = hardware?['sensors']?['sampled_at'] == data['sensors']?['sampled_at'];
        hardware = data;
        if (sameSample) break;
        for (final r in ((data['sensors'] as Map?)?['readings'] as List?) ?? const []) {
          if (r is Map && r['unit'] == 'celsius' && (r['value'] as num? ?? 0) > 0) {
            temperatures.putIfAbsent(r['id'] as String, () => History(historyPoints)).add((r['value'] as num).toDouble());
          }
        }
      case 'status':
        status = data;
        windowMemoryBytes = _ownMemory();
    }
  }

  static String _seconds(Duration d) {
    final s = d.inMilliseconds / 1000;
    return s == s.roundToDouble() ? '${s.round()} s' : '${s.toStringAsFixed(1)} s';
  }

  @override
  void dispose() {
    _subscription.cancel();
    _transport.dispose();
    super.dispose();
  }
}
