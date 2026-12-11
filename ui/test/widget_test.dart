import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:panopticontrol_window/main.dart';
import 'package:panopticontrol_window/src/service.dart';
import 'package:panopticontrol_window/src/shell.dart';
import 'package:panopticontrol_window/src/theme.dart';
import 'package:panopticontrol_window/src/transport.dart';
import 'package:panopticontrol_window/src/widgets.dart';

import 'fake_transport.dart';
import 'hardware_samples.dart';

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
    await tester.tap(find.text('Cleanup').first);
    await tester.pump();
    expect(find.text('Cleanup comes in batch 9.'), findsOneWidget);
    await tester.tap(find.text('Space'));
    await tester.pump();
    expect(find.textContaining('too old to build the file list'), findsOneWidget); // this fake service has no index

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

  testWidgets('hardware page shows sensors, history, SSD health, throttling, battery and power settings',
      (tester) async {
    final (t, s) = await pumpApp(tester);
    t.connectAndWelcome(
        topics: const ['readings', 'processes', 'status', 'hardware'],
        methods: const ['system_info', 'process_history', 'status', 'hardware', 'battery_history', 'sensor_history']);
    await tester.tap(find.text('Hardware'));
    await tester.pump();
    await tester.pump(); // the page asks for its data after the first frame
    expect(t.ofType('subscribe').last['topics'], ['hardware']); // "readings" stays from Overview
    t.event('readings', {
      'gpus': [
        {'name': 'Example NVIDIA GPU', 'usage_percent': 64.0, 'dedicated_used': 0, 'dedicated_total': 0},
        {'name': 'Example AMD GPU', 'usage_percent': 2.0, 'dedicated_used': 0, 'dedicated_total': 0},
      ],
    });
    expect(t.ofType('request').where((r) => r['method'] == 'sensor_history').map((r) => r['params']['range_seconds']),
        contains(86400));
    for (var round = 0; round < 3; round++) {
      for (final r in t.ofType('request')) {
        if (r['answered'] == true) continue;
        final data = switch (r['method']) {
          'hardware' => sampleHardware(),
          'sensor_history' => sampleSensorHistory(range: r['params']['range_seconds'] as int),
          'battery_history' => sampleBatteryHistory(),
          _ => <String, dynamic>{},
        };
        r['answered'] = true;
        t.receive({'type': 'response', 'id': r['id'], 'ok': true, 'data': data});
      }
      await tester.pump();
    }

    expect(t.ofType('request').map((r) => r['method']), containsAll(['hardware', 'sensor_history', 'battery_history']));
    expect(find.text('71 °C'), findsOneWidget); // NVIDIA core
    expect(find.text('peak 24 h 79 °C'), findsOneWidget); // the spike survives in the minute's peak
    expect(find.textContaining('GPU Hot Spot 79 °C'), findsOneWidget);
    expect(find.textContaining('Clock 1410 MHz · Power 42.5 W'), findsOneWidget);
    // The CPU's temperature and its 0 W package power are unreadable here, so both show "—".
    expect(find.text('CPU temperature needs the service started as administrator'), findsOneWidget);
    expect(find.textContaining('total 32% · Clock — · Power —'), findsOneWidget);
    expect(find.text('Disk 0 · health unreadable'), findsOneWidget);
    expect(find.textContaining('Disk 1 · 4% worn · 42 °C'), findsOneWidget);
    expect(find.text('GPU slowed'), findsOneWidget);
    expect(find.textContaining('heat limit in 3 min of the last 1 h'), findsOneWidget);
    expect(find.text('76%'), findsOneWidget);
    expect(find.textContaining('On battery · 19.2 W out'), findsOneWidget);
    expect(find.text('wear 12%'), findsOneWidget);
    expect(find.text('Balanced'), findsOneWidget);
    expect(find.text('Conservation'), findsOneWidget);
    expect(find.text('display only'), findsOneWidget);
    expect(find.textContaining('No fan readings'), findsOneWidget);

    // Live events feed the 1-minute chart; nothing else is asked for.
    final before = t.ofType('request').length;
    await tester.tap(find.text('1 min'));
    await tester.pump();
    for (var i = 0; i < 3; i++) {
      final h = sampleHardware(cpuTemperature: true, throttled: false);
      h['sensors']['sampled_at'] = sampleNow + i;
      t.event('hardware', h, seq: i + 2);
    }
    await tester.pump();
    expect(s.temperatures['/gpu-nvidia/0/temperature/0']?.values.length, 4);
    expect(find.text('63 °C'), findsOneWidget); // a CPU temperature, when the sensor provides one
    expect(find.text('None now'), findsOneWidget);
    expect(find.textContaining('CPU temperature needs'), findsNothing);
    expect(t.ofType('request').where((r) => r['method'] == 'sensor_history').length,
        t.ofType('request').take(before).where((r) => r['method'] == 'sensor_history').length + 1); // 24 h peaks only
    for (var round = 0; round < 3; round++) {
      for (final r in t.ofType('request').where((r) => r['answered'] != true).toList()) {
        r['answered'] = true;
        final data = r['method'] == 'battery_history' ? sampleBatteryHistory() : sampleSensorHistory(range: 86400);
        t.receive({'type': 'response', 'id': r['id'], 'ok': true, 'data': data});
      }
      await tester.pump();
    }
    expect(find.text('Live temperatures appear here'), findsNothing); // 4 live points are drawn
    // Without the driver the card says what to install instead.
    final noDriver = sampleHardware(cpuDriver: 'not_installed');
    noDriver['sensors']['sampled_at'] = sampleNow + 3;
    t.event('hardware', noDriver, seq: 5);
    await tester.pump();
    expect(find.textContaining('needs the PawnIO driver'), findsOneWidget);
    await tester.pumpWidget(const SizedBox()); // stops the page's 1-minute history timer
  });

  const indexMethods = ['system_info', 'process_history', 'status', 'refresh', 'index_status', 'index_start',
      'index_cancel', 'search', 'folder', 'biggest', 'types'];
  Map<String, dynamic> item(String name, String path, int size, {bool dir = false}) =>
      {'name': name, 'path': path, 'dir': dir, 'size': size, 'allocated': size, 'modified': 1700000000, if (dir) 'files': 3};

  void answer(FakeTransport t, String method, Map<String, dynamic> data) {
    for (final r in t.ofType('request').where((r) => r['method'] == method)) {
      if (r['answered'] == true) continue;
      r['answered'] = true;
      t.receive({'type': 'response', 'id': r['id'], 'ok': true, 'data': data});
    }
  }

  testWidgets('search starts on Search or Enter after the file list is built', (tester) async {
    final (t, _) = await pumpApp(tester);
    t.connectAndWelcome(topics: const ['readings', 'processes', 'status', 'index'], methods: indexMethods);
    await tester.tap(find.text('Search').first);
    await tester.pump();
    expect(t.ofType('subscribe').last['topics'], contains('index'));
    answer(t, 'index_status', {'state': 'empty', 'elevated': true, 'records_done': 0, 'records_total': 0});
    await tester.pump();
    expect(find.text("The C: file list hasn't been built yet."), findsOneWidget);

    await tester.tap(find.text('Build file list'));
    await tester.pump();
    expect(t.ofType('request').last['method'], 'index_start');
    answer(t, 'index_start', {'started': true});
    t.event('index', {'state': 'scanning', 'records_done': 500, 'records_total': 1000});
    await tester.pump();
    expect(find.textContaining('500 of 1,000 records'), findsOneWidget);

    t.event('index', {'state': 'ready', 'files': 1234567, 'finished_at': 1700000000, 'seconds': 8.4, 'memory_bytes': 80 << 20}, seq: 2);
    await tester.pump();
    expect(find.textContaining('1,234,567 files on C:'), findsOneWidget);
    List<Map<String, dynamic>> searches() => t.ofType('request').where((r) => r['method'] == 'search').toList();
    final searchButton = find.widgetWithText(FilledButton, 'Search');
    expect(searches(), isEmpty);
    expect(tester.widget<FilledButton>(searchButton).onPressed, isNull);

    await tester.enterText(find.byType(TextField).first, 'holiday');
    await tester.pump(const Duration(milliseconds: 300));
    expect(searches(), isEmpty);
    await tester.tap(searchButton);
    await tester.pump();
    expect(searches().single['params']['text'], 'holiday');
    answer(t, 'search', {
      'total': 2,
      'items': [item('holiday.mp4', r'C:\Users\me\holiday.mp4', 3 << 30), item('Holiday', r'C:\Users\Holiday', 1 << 20, dir: true)],
      'took_ms': 12.0,
    });
    await tester.pump();
    expect(find.text('holiday.mp4'), findsOneWidget);
    expect(find.text(r'C:\Users\me'), findsOneWidget);
    expect(find.text('3.0 GB'), findsOneWidget);
    expect(find.textContaining('2 matches · 12 ms'), findsOneWidget);
    expect(find.byIcon(Icons.folder_outlined), findsNWidgets(2)); // folder filter and folder row
    expect(find.byIcon(Icons.description_outlined), findsOneWidget);

    await tester.tap(find.text('> 1 GB'));
    await tester.pump();
    expect(searches(), hasLength(1));
    await tester.showKeyboard(find.byType(TextField).first);
    await tester.testTextInput.receiveAction(TextInputAction.search);
    await tester.pump();
    expect(searches(), hasLength(2));
    expect(searches().last['params']['min_size'], 1 << 30);
    await tester.tap(find.text('Size'));
    await tester.pump();
    expect(t.ofType('request').last['params']['sort'], 'size');
    expect(t.ofType('request').last['params']['descending'], true);
    answer(t, 'search', {'total': 0, 'items': [], 'took_ms': 1});
    await tester.pump();
  });

  testWidgets('space: folder sizes, drill down, biggest files and types', (tester) async {
    final (t, _) = await pumpApp(tester);
    t.connectAndWelcome(topics: const ['readings', 'processes', 'status', 'index'], methods: indexMethods);
    await tester.tap(find.text('Space'));
    await tester.pump();
    answer(t, 'index_status', {'state': 'ready', 'files': 10, 'finished_at': 1700000000, 'seconds': 1.0, 'memory_bytes': 1000});
    await tester.pump();
    final folder = t.ofType('request').firstWhere((r) => r['method'] == 'folder');
    expect(folder['params']['path'], r'C:\');
    answer(t, 'folder', {
      'folder': item('C:', r'C:\', 10 << 30, dir: true),
      'parent': null,
      'items': [item('Users', r'C:\Users', 8 << 30, dir: true), item('pagefile.sys', r'C:\pagefile.sys', 2 << 30)],
    });
    await tester.pump();
    expect(find.text('Users'), findsOneWidget);
    expect(find.text('pagefile.sys'), findsOneWidget);
    expect(find.byIcon(Icons.folder_outlined), findsOneWidget);
    expect(find.byIcon(Icons.description_outlined), findsOneWidget);
    expect(find.text('Loading biggest files…'), findsOneWidget);
    answer(t, 'biggest', {'items': [item('pagefile.sys', r'C:\pagefile.sys', 2 << 30)]});
    await tester.pump();
    answer(t, 'types', {'categories': [{'key': 'Video', 'size': 5 << 30, 'allocated': 5 << 30, 'files': 3}], 'extensions': []});
    await tester.pump();
    expect(find.text('8.0 GB'), findsNWidgets(2)); // on disk and size
    expect(find.text('Video'), findsOneWidget);
    expect(find.text('pagefile.sys'), findsNWidgets(2)); // in the folder and in Biggest files

    await tester.tap(find.text('Users'));
    await tester.pump();
    expect(t.ofType('request').where((r) => r['method'] == 'folder').last['params']['path'], r'C:\Users');
    expect(find.text('Loading folder…'), findsOneWidget);
    answer(t, 'folder', {'folder': item('Users', r'C:\Users', 8 << 30, dir: true), 'parent': r'C:\', 'items': []});
    await tester.pump();
    expect(find.text('This folder is empty.'), findsOneWidget);

    final requestCount = t.ofType('request').length;
    await tester.tap(find.text('C:'));
    await tester.pump();
    expect(t.ofType('request'), hasLength(requestCount)); // back to a remembered folder
    expect(find.text('Video'), findsOneWidget);
    answer(t, 'biggest', {'items': [item('late.txt', r'C:\Users\late.txt', 10)]});
    await tester.pump();
    expect(t.ofType('request'), hasLength(requestCount)); // the old folder skips its next request
    expect(find.text('late.txt'), findsNothing);
    expect(find.text('pagefile.sys'), findsNWidgets(2));
  });

  const historyMethods = [...indexMethods, 'space_growth', 'space_history', 'space_types_history', 'space_new_files',
      'space_alerts', 'watch_list', 'watch_add', 'watch_remove', 'saved_searches', 'search_save', 'search_delete'];

  testWidgets('space history: growth, big file changes, watching a folder', (tester) async {
    tester.view.physicalSize = const Size(1600, 2400);
    addTearDown(tester.view.resetPhysicalSize);
    final (t, _) = await pumpApp(tester);
    t.connectAndWelcome(topics: const ['readings', 'processes', 'status', 'index'], methods: historyMethods);
    await tester.tap(find.text('Space'));
    await tester.pump();
    answer(t, 'index_status', {'state': 'ready', 'files': 10, 'finished_at': 1700000000, 'seconds': 1.0,
        'memory_bytes': 1000, 'live': {'active': true, 'changes': 1234, 'last_change': 1700000100}});
    await tester.pump();
    expect(find.textContaining('live updates on (1,234 changes)'), findsOneWidget);
    answer(t, 'folder', {'folder': item('C:', r'C:\', 10 << 30, dir: true), 'parent': null,
        'items': [item('Users', r'C:\Users', 8 << 30, dir: true)]});
    await tester.pump();
    expect(t.ofType('request').firstWhere((r) => r['method'] == 'space_growth')['params']['period'], 'day');
    answer(t, 'space_growth', {
      'since': 1700000000,
      'drive': {'before': 9 << 30, 'now': 10 << 30, 'delta': 1 << 30},
      'grew': [{'path': r'C:\Users', 'before': 7 << 30, 'now': 8 << 30, 'delta': 1 << 30}],
      'freed': [],
    });
    await tester.pump();
    answer(t, 'space_new_files', {'items': [
      {'time': 1700000050, 'path': r'C:\Users\me\Downloads\game.iso', 'kind': 'new', 'size': 3 << 30, 'delta': 3 << 30},
    ]});
    await tester.pump();
    answer(t, 'watch_list', {'items': []});
    await tester.pump();
    answer(t, 'space_alerts', {'items': []});
    await tester.pump();
    answer(t, 'space_history', {'path': r'C:\', 'points': [
      {'hour': 1700000000, 'key': r'C:\', 'size': 1, 'allocated': 9 << 30, 'files': 1},
      {'hour': 1700003600, 'key': r'C:\', 'size': 1, 'allocated': 10 << 30, 'files': 1},
    ]});
    await tester.pump();

    expect(find.textContaining('C: +1.0 GB since'), findsOneWidget);
    expect(find.text(r'C:\Users'), findsOneWidget);
    expect(find.text('game.iso'), findsOneWidget);
    expect(t.ofType('request').firstWhere((r) => r['method'] == 'space_new_files')['params']['min_bytes'], 500 << 20);
    expect(find.text('Nothing shrank.'), findsOneWidget);
    expect(find.text('No watched folders.'), findsOneWidget);
    expect(find.byType(Sparkline), findsOneWidget);

    await tester.tap(find.text('7 days'));
    await tester.pump();
    expect(t.ofType('request').last['params']['period'], 'week');
    answer(t, 'space_growth', {'since': null, 'grew': [], 'freed': []});
    await tester.pump();
    expect(find.textContaining('No history this far back yet'), findsOneWidget);

    await tester.tap(find.text('1 GB+'));
    await tester.pump();
    expect(t.ofType('request').last['method'], 'space_new_files');
    expect(t.ofType('request').last['params']['min_bytes'], 1 << 30);
    answer(t, 'space_new_files', {'items': []});
    await tester.pump();
    expect(find.textContaining('change by 1 GB or more'), findsOneWidget);

    await tester.tap(find.textContaining('Watch this folder'));
    await tester.pump();
    final add = t.ofType('request').last;
    expect(add['method'], 'watch_add');
    expect(add['params']['path'], r'C:\');
    answer(t, 'watch_add', {'path': r'C:\'});
    await tester.pump();
    answer(t, 'watch_list', {'items': [{'path': r'C:\', 'alert_bytes': 1 << 30, 'added': 1700000000, 'allocated': 10 << 30}]});
    await tester.pump();
    answer(t, 'space_alerts', {'items': [{'time': 1700000000, 'path': r'C:\', 'grew': 2 << 30}]});
    await tester.pump();
    expect(find.text('Stop watching this folder'), findsOneWidget);
    expect(find.textContaining('grew 2.0 GB in an hour'), findsOneWidget);
    answer(t, 'biggest', {'items': []});
    await tester.pump();
    answer(t, 'types', {'categories': [], 'extensions': []});
    await tester.pump();
    for (final r in t.ofType('request').where((r) => r['answered'] != true && r['method'] != 'refresh')) {
      fail('unanswered request: ${r['method']}');
    }
  });

  testWidgets('search: save a search and run it again', (tester) async {
    final (t, _) = await pumpApp(tester);
    t.connectAndWelcome(topics: const ['readings', 'processes', 'status', 'index'], methods: historyMethods);
    await tester.tap(find.text('Search').first);
    await tester.pump();
    answer(t, 'index_status', {'state': 'ready', 'files': 10, 'finished_at': 1700000000, 'seconds': 1.0, 'memory_bytes': 1000});
    answer(t, 'saved_searches', {'items': [
      {'name': 'Big videos', 'query': {'text': '', 'extension': 'mp4', 'kind': 'files', 'min_size': 1 << 30, 'days': 0}, 'saved': 1},
    ]});
    await tester.pump();
    expect(find.text('Big videos'), findsOneWidget);
    await tester.tap(find.text('Big videos'));
    await tester.pump();
    final search = t.ofType('request').last;
    expect(search['method'], 'search');
    expect(search['params']['extension'], 'mp4');
    expect(search['params']['min_size'], 1 << 30);
    expect(search['params']['kind'], 'files');
    answer(t, 'search', {'total': 0, 'items': [], 'took_ms': 1});
    await tester.pump();
    expect(find.text('Delete "Big videos"'), findsOneWidget);

    await tester.enterText(find.byType(TextField).first, 'report');
    await tester.pump();
    await tester.tap(find.text('Save this search'));
    await tester.pumpAndSettle();
    await tester.enterText(find.byType(TextField).last, 'Reports');
    await tester.tap(find.text('Save'));
    await tester.pumpAndSettle();
    final save = t.ofType('request').last;
    expect(save['method'], 'search_save');
    expect(save['params']['name'], 'Reports');
    expect(save['params']['query']['text'], 'report');
    answer(t, 'search_save', {'saved': 'Reports'});
    await tester.pump();
    answer(t, 'saved_searches', {'items': []});
    await tester.pump();
  });
}

