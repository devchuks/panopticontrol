import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:panopticontrol_window/main.dart';
import 'package:panopticontrol_window/src/service.dart';
import 'package:panopticontrol_window/src/shell.dart';
import 'package:panopticontrol_window/src/theme.dart';
import 'package:panopticontrol_window/src/transport.dart';

import 'fake_transport.dart';

Future<(FakeTransport, ServiceConnection)> pumpApp(WidgetTester tester) async {
  tester.view.physicalSize = const Size(1400, 900);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  final t = FakeTransport();
  final s = ServiceConnection(t, ownMemory: () => 90 * 1024 * 1024);
  await tester.pumpWidget(PanopticontrolApp(service: s));
  return (t, s);
}

Map<String, dynamic> process(int pid, String name, {int depth = 0, double cpu = 0, String sig = 'signed'}) => {
      'pid': pid,
      'started': 133000000000000000 + pid,
      'name': name,
      'cpu_percent': cpu,
      'ram_bytes': 1024 * 1024 * pid,
      'parent': 4,
      'depth': depth,
      'signature': sig,
      'path': 'C:\\Apps\\$name',
    };

void main() {
  testWidgets('shows that the service is not running', (tester) async {
    final (t, _) = await pumpApp(tester);
    t.push(const Disconnected('The Panopticontrol service is not running.', retryIn: Duration(seconds: 2)));
    await tester.pump();
    expect(find.textContaining('not running'), findsWidgets);
    expect(find.textContaining('Retrying in 2 s'), findsWidgets);
  });

  testWidgets('overview shows readings and the status bar', (tester) async {
    final (t, _) = await pumpApp(tester);
    t.connectAndWelcome();
    t.event('readings', {
      'cpu_percent': 12.4,
      'memory': {'used': 8 * 1024 * 1024 * 1024, 'total': 16 * 1024 * 1024 * 1024},
      'battery_percent': null,
      'receive_bytes_per_second': 2048,
      'send_bytes_per_second': 0,
      'adapters': [{}],
      'gpus': [
        {'name': 'Example NVIDIA chip', 'usage_percent': 41.2, 'dedicated_used': 0, 'dedicated_total': 0},
        {'name': 'Example AMD chip', 'usage_percent': 3.0, 'dedicated_used': 0, 'dedicated_total': 0},
      ],
    });
    t.event('status', {'private_bytes': 6 * 1024 * 1024, 'cpu_percent': 0.05, 'uptime_seconds': 125});
    await tester.pump();
    expect(find.text('12%'), findsOneWidget);
    expect(find.text('8.0 GB'), findsOneWidget);
    expect(find.textContaining('not reported by this PC', findRichText: true), findsOneWidget);
    expect(find.textContaining('This app: service 6.0 MB, window 90.0 MB'), findsOneWidget);
    expect(find.text('GPUs'), findsOneWidget);
    expect(find.text('41%'), findsOneWidget); // the busiest GPU
    expect(find.textContaining('NVIDIA 41% · AMD 3%'), findsOneWidget);
    expect(find.text('RAM'), findsOneWidget);
    expect(find.textContaining('Alerts'), findsWidgets);
    expect(find.text('Service running'), findsOneWidget);
  });

  testWidgets('processes page: subscribes, sorts, filters, shows details', (tester) async {
    final (t, _) = await pumpApp(tester);
    t.connectAndWelcome();
    await tester.tap(find.text('Processes'));
    await tester.pump();
    expect(t.ofType('subscribe').last['topics'], ['processes']);
    expect(t.ofType('unsubscribe').last['topics'], ['readings']);

    t.event('processes', {
      'processes': [
        process(4, 'System', cpu: 0.5),
        process(100, 'explorer.exe', depth: 1, cpu: 3.0),
        {...process(200, 'mystery.exe', depth: 1, cpu: 9.0, sig: 'unsigned'), 'path': r'C:\Users\me\Downloads\mystery.exe'},
        process(300, 'tool.exe', depth: 1, cpu: 0.1, sig: 'unsigned'), // unsigned but installed normally
      ],
    });
    await tester.pump();
    expect(find.text('4 shown · 4 total'), findsOneWidget);
    // Default sort: CPU, highest first.
    final names = tester.widgetList<Text>(find.byType(Text)).map((w) => w.data).whereType<String>()
        .where((d) => d.endsWith('.exe')).toList();
    expect(names.first, 'mystery.exe');
    expect(find.text('Unsigned'), findsNWidgets(2)); // both tagged in the table
    expect(find.textContaining('mystery.exe has no publisher signature.', findRichText: true), findsOneWidget);

    // Closing the warning hides it (until the window is closed).
    await tester.tap(find.byTooltip('Hide this until the window is closed'));
    await tester.pump();
    expect(find.textContaining('has no publisher signature', findRichText: true), findsNothing);

    await tester.enterText(find.byType(TextField), 'explo');
    await tester.pump();
    expect(find.text('1 shown · 4 total'), findsOneWidget);

    await tester.tap(find.text('explorer.exe'));
    await tester.pump();
    expect(find.text('Parent'), findsOneWidget);
    expect(find.text(r'C:\Apps\explorer.exe'), findsOneWidget);
  });

  testWidgets('processes page keeps its sort when you come back to it', (tester) async {
    final (t, _) = await pumpApp(tester);
    t.connectAndWelcome();
    await tester.tap(find.text('Processes'));
    await tester.pump();
    t.event('processes', {
      'processes': [process(100, 'b.exe', cpu: 9.0), process(200, 'a.exe', cpu: 1.0)],
    });
    await tester.pump();
    List<String> names() => tester.widgetList<Text>(find.byType(Text)).map((w) => w.data).whereType<String>()
        .where((d) => d.endsWith('.exe')).toList();
    expect(names(), ['b.exe', 'a.exe']); // CPU, highest first
    await tester.tap(find.text('Name'));
    await tester.pump();
    expect(names(), ['a.exe', 'b.exe']);

    await tester.tap(find.text('Overview'));
    await tester.pump();
    await tester.tap(find.text('Processes'));
    await tester.pump();
    expect(names(), ['a.exe', 'b.exe']); // still by name
  });

  testWidgets('refresh asks the service for readings now and reloads system info', (tester) async {
    final (t, _) = await pumpApp(tester);
    t.connectAndWelcome(methods: const ['system_info', 'process_history', 'status', 'refresh']);
    await tester.tap(find.byTooltip('Refresh now (F5)'));
    await tester.pump();
    final requests = t.ofType('request');
    expect(requests.map((r) => r['method']).toSet(), {'system_info', 'refresh'});
    for (final r in requests) {
      t.receive({'type': 'response', 'id': r['id'], 'ok': true, 'data': <String, dynamic>{}});
    }
    await tester.pump();
  });

  testWidgets('system info is requested and shown', (tester) async {
    final (t, _) = await pumpApp(tester);
    t.connectAndWelcome();
    await tester.tap(find.text('System info'));
    await tester.pump();
    final req = t.ofType('request').single;
    expect(req['method'], 'system_info');
    t.receive({
      'type': 'response',
      'id': req['id'],
      'ok': true,
      'data': {
        'cpu': 'Test CPU',
        'logical_cpus': 8,
        'memory': {'used': 1, 'total': 32 * 1024 * 1024 * 1024},
        'bios': '',
        'graphics': ['GPU A', 'GPU B'],
        'displays': [],
        'audio': ['Speakers'],
      },
    });
    await tester.pump();
    await tester.pump();
    expect(find.text('Test CPU'), findsOneWidget);
    expect(find.text('8 logical CPUs'), findsOneWidget);
    expect(find.text('GPU B'), findsOneWidget);
    expect(find.text('none reported'), findsOneWidget);
    // Only status is subscribed on this page.
    expect(t.ofType('unsubscribe').last['topics'], ['readings']);
  });

  testWidgets('later pages are placeholders and Ctrl+number switches pages', (tester) async {
    final (t, _) = await pumpApp(tester);
    t.connectAndWelcome();
    await tester.tap(find.text('Search').first);
    await tester.pump();
    expect(find.text('Search comes in batch 3.'), findsOneWidget);
    await tester.tap(find.text('Space'));
    await tester.pump();
    expect(find.text('Drive grew'), findsOneWidget); // mock-up layout, values to come

    await tester.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
    await tester.sendKeyEvent(LogicalKeyboardKey.digit2);
    await tester.sendKeyUpEvent(LogicalKeyboardKey.controlLeft);
    await tester.pump();
    expect(find.text('Waiting for the process list…'), findsOneWidget);
  });

  testWidgets('settings: picking a theme applies and saves it', (tester) async {
    tester.view.physicalSize = const Size(1400, 900);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    final saved = <ThemeChoice>[];
    final t = FakeTransport();
    final s = ServiceConnection(t, ownMemory: () => 90 * 1024 * 1024);
    final themes = ThemeController(ThemeChoice.paper, onChanged: saved.add);
    await tester.pumpWidget(PanopticontrolApp(service: s, themes: themes));
    await tester.tap(find.text('Settings'));
    await tester.pump();
    await tester.tap(find.text('Terminal'));
    await tester.pump(); // starts MaterialApp's theme animation
    await tester.pump(const Duration(milliseconds: 500)); // ... and finishes it
    expect(saved, [ThemeChoice.terminal]);
    final context = tester.element(find.byType(Shell));
    expect(context.palette.font, 'JetBrains Mono');
    expect(find.text('THEME'), findsOneWidget); // Terminal shows labels in capitals
  });

  testWidgets('processes page: one GPU column per graphics chip, sortable', (tester) async {
    final (t, _) = await pumpApp(tester);
    t.connectAndWelcome();
    await tester.tap(find.text('Processes'));
    await tester.pump();
    Json proc(int pid, String name, List<double> gpu) => {...process(pid, name, cpu: 1.0), 'gpu_percent': gpu};
    t.event('processes', {
      'gpus': ['Example NVIDIA chip', 'Example AMD chip'],
      'processes': [proc(1, 'game.exe', [62.0, 0.0]), proc(2, 'browser.exe', [3.0, 8.0])],
    });
    await tester.pump();
    expect(find.text('NVIDIA'), findsOneWidget);
    expect(find.text('AMD'), findsOneWidget);
    expect(find.text('62%'), findsOneWidget);
    List<String> names() => tester.widgetList<Text>(find.byType(Text)).map((w) => w.data).whereType<String>()
        .where((d) => d.endsWith('.exe')).toList();
    await tester.tap(find.text('AMD'));
    await tester.pump();
    expect(names(), ['browser.exe', 'game.exe']); // most AMD use first

    // A PC with only one chip gets a single "GPU" column.
    t.event('processes', {
      'gpus': ['Example integrated graphics'],
      'processes': [proc(1, 'game.exe', [5.0])],
    }, seq: 2);
    await tester.pump();
    expect(find.text('GPU'), findsOneWidget);
    expect(find.text('NVIDIA'), findsNothing);
  });

  testWidgets('hardware page shows each GPU with live usage and VRAM', (tester) async {
    final (t, _) = await pumpApp(tester);
    t.connectAndWelcome();
    await tester.tap(find.text('Hardware'));
    await tester.pump();
    expect(t.ofType('subscribe').last['topics'], contains('readings'));
    t.event('readings', {
      'gpus': [
        {'name': 'Example NVIDIA chip', 'usage_percent': 93.0, 'dedicated_used': 4 * 1024 * 1024 * 1024, 'dedicated_total': 8 * 1024 * 1024 * 1024},
        {'name': 'Example AMD chip', 'usage_percent': 1.0, 'dedicated_used': null, 'dedicated_total': 0},
      ],
    });
    await tester.pump();
    expect(find.text('GPU · Example NVIDIA chip'), findsOneWidget);
    expect(find.text('GPU · Example AMD chip'), findsOneWidget);
    expect(find.textContaining('Usage 93% · VRAM 4.0 GB / 8.0 GB'), findsOneWidget);
    expect(find.textContaining('Usage 1% · VRAM —'), findsOneWidget);
    for (final r in t.ofType('request')) {
      t.receive({'type': 'response', 'id': r['id'], 'ok': true, 'data': <String, dynamic>{}});
    }
    await tester.pump();
  });
}
