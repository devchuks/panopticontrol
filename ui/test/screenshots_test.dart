// Renders each page off screen with real fonts and sample data, and saves PNGs to
// build/screenshots/, to compare the window with docs/mockup-v2.html without opening a window.
// Skipped unless SCREENSHOTS=1 is set (CI has no Segoe UI). Writes only inside ui/build/.
//   $env:SCREENSHOTS=1; flutter test test/screenshots_test.dart

import 'dart:io';
import 'dart:ui' as ui;

import 'package:flutter/material.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:panopticontrol_window/main.dart';
import 'package:panopticontrol_window/src/service.dart';
import 'package:panopticontrol_window/src/theme.dart';

import 'fake_transport.dart';
import 'hardware_samples.dart';

Future<void> _loadFont(String family, List<String> files) async {
  final loader = FontLoader(family);
  for (final f in files) {
    final file = File(f);
    if (file.existsSync()) loader.addFont(Future.value(ByteData.sublistView(file.readAsBytesSync())));
  }
  await loader.load();
}

void main() {
  final enabled = Platform.environment['SCREENSHOTS'] == '1';

  setUpAll(() async {
    if (!enabled) return;
    const fonts = r'C:\Windows\Fonts';
    await _loadFont('Segoe UI', ['$fonts\\segoeui.ttf', '$fonts\\seguisb.ttf', '$fonts\\segoeuib.ttf']);
    await _loadFont('Inter', ['assets/fonts/Inter.ttf']);
    await _loadFont('JetBrains Mono', ['assets/fonts/JetBrainsMono.ttf']);
    await _loadFont('Space Grotesk', ['assets/fonts/SpaceGrotesk.ttf']);
    final flutterRoot = Platform.environment['FLUTTER_ROOT'] ?? '';
    await _loadFont('MaterialIcons', ['$flutterRoot\\bin\\cache\\artifacts\\material_fonts\\MaterialIcons-Regular.otf']);
  });

  // Every page in Paper, plus the main pages in each other theme (file names get the theme).
  final shots = [
    for (final page in ['Overview', 'Processes', 'Hardware', 'Network', 'Space', 'Timeline', 'Ask AI', 'System info', 'Search', 'Settings'])
      (page, ThemeChoice.paper),
    for (final theme in [ThemeChoice.terminal, ThemeChoice.cockpit, ThemeChoice.mono])
      for (final page in ['Overview', 'Processes', 'Hardware', 'Settings']) (page, theme),
  ];
  for (final (page, theme) in shots) {
    testWidgets('screenshot $page (${theme.name})', (tester) async {
      tester.view.physicalSize = const Size(1280, 800);
      tester.view.devicePixelRatio = 1;
      addTearDown(tester.view.reset);
      final t = FakeTransport();
      final s = ServiceConnection(t, ownMemory: () => 118 * 1024 * 1024);
      final key = GlobalKey();
      await tester.pumpWidget(
          RepaintBoundary(key: key, child: PanopticontrolApp(service: s, themes: ThemeController(theme))));
      t.connectAndWelcome(topics: const ['readings', 'processes', 'status', 'index', 'hardware'], methods: const [
        'hardware', 'sensor_history', 'battery_history',
        'system_info', 'process_history', 'status', 'refresh', 'index_status', 'index_start', 'index_cancel',
        'search', 'folder', 'biggest', 'types']);
      for (var i = 0; i < 60; i++) {
        t.event('readings', {
          'cpu_percent': 14 + 8 * (i % 7) / 7 + (i % 3),
          'memory': {'used': 11.2 * (1 << 30) + i * 4e6, 'total': 15.2 * (1 << 30)},
          'battery_percent': 81,
          'receive_bytes_per_second': 900000.0 + 700000 * ((i * 37) % 11) / 11,
          'send_bytes_per_second': 120000.0 + 60000 * ((i * 13) % 7) / 7,
          'adapters': [{'name': 'Wi-Fi'}],
          'gpus': [
            {'name': 'Example NVIDIA GPU', 'usage_percent': 20.0 + 15 * ((i * 7) % 5) / 5, 'dedicated_used': 0, 'dedicated_total': 0},
            {'name': 'Example AMD GPU', 'usage_percent': 2.0, 'dedicated_used': 0, 'dedicated_total': 0},
          ],
        }, seq: i + 1);
      }
      t.event('status', {'private_bytes': 6.2 * (1 << 20), 'cpu_percent': 0.12, 'uptime_seconds': 4000});
      t.event('processes', {
        'processes': [
          for (final (i, n, cpu, mb, sig) in [
            (1, 'chrome.exe', 12.1, 2140, 'signed'),
            (2, 'Code.exe', 4.2, 905, 'signed'),
            (3, 'svc_helper.exe', 2.6, 64, 'unsigned'),
            (4, 'ekrn.exe', 1.1, 240, 'signed'),
            (5, 'explorer.exe', 0.6, 190, 'signed'),
            (6, 'Telegram.exe', 0.3, 310, 'pending'),
          ])
            {
              'pid': 1000 + i, 'started': 134100000000000000 + i, 'name': n, 'cpu_percent': cpu,
              'ram_bytes': mb * 1024 * 1024, 'parent': 1005, 'depth': 0, 'signature': sig,
              'path': sig == 'unsigned' ? r'C:\Users\me\Downloads\svc_helper.exe' : '',
            },
        ],
      });
      if (page != 'Overview') {
        await tester.tap(find.text(page).first);
        await tester.pump();
      }
      final req = t.ofType('request').where((m) => m['method'] == 'system_info').firstOrNull;
      if (req != null) {
        t.receive({'type': 'response', 'id': req['id'], 'ok': true, 'data': {
          'cpu': 'Example 8-Core Processor', 'logical_cpus': 16,
          'memory': {'used': 1, 'total': 15.2 * (1 << 30)}, 'bios': 'TEST01',
          'graphics': ['Example GPU A', 'Example GPU B'],
          'displays': ['Built-in display'], 'audio': ['Speakers', 'Microphone'],
        }});
      }
      // Sample answers for the Search and Space pages (made-up files).
      Map<String, Object?> f(String path, num gb, {bool dir = false, int files = 0, int age = 0}) => {
            'name': path.substring(path.lastIndexOf('\\') + 1), 'path': path, 'dir': dir,
            'size': gb * (1 << 30), 'allocated': gb * (1 << 30), 'modified': 1765000000 - age * 86400,
            if (dir) 'files': files,
          };
      final samples = <String, Map<String, Object?>>{
        'hardware': sampleHardware(),
        'sensor_history': sampleSensorHistory(),
        'battery_history': sampleBatteryHistory(),
        'index_status': {'state': 'ready', 'elevated': true, 'files': 1284311, 'finished_at': 1765370000,
          'seconds': 9.6, 'memory_bytes': 74 << 20, 'records_done': 0, 'records_total': 0},
        'search': {'total': 412, 'took_ms': 38.0, 'items': [
          f(r'C:\Users\me\Videos\holiday 2025.mp4', 3.2, age: 40),
          f(r'C:\Users\me\Pictures\Holiday', 1.4, dir: true, files: 812, age: 40),
          f(r'C:\Users\me\Documents\holiday budget.xlsx', 0.00004, age: 70),
          f(r'C:\Users\me\Downloads\holiday-photos.zip', 0.9, age: 41),
          f(r'C:\ProgramData\Apps\holiday_theme.dll', 0.0002, age: 300),
        ]},
        'folder': {'folder': f(r'C:\', 612, dir: true, files: 1284311), 'parent': null, 'items': [
          f(r'C:\Users', 288, dir: true, files: 402113), f(r'C:\Windows', 41.2, dir: true, files: 512004),
          f(r'C:\Program Files', 38.5, dir: true, files: 180221), f(r'C:\hiberfil.sys', 12.7),
          f(r'C:\ProgramData', 11.9, dir: true, files: 90233), f(r'C:\pagefile.sys', 9.0),
          f(r'C:\Program Files (x86)', 6.1, dir: true, files: 60012), f(r'C:\$Recycle.Bin', 2.3, dir: true, files: 214),
        ]},
        'biggest': {'items': [
          f(r'C:\Users\me\VMs\test.vhdx', 64.0), f(r'C:\hiberfil.sys', 12.7), f(r'C:\pagefile.sys', 9.0),
          f(r'C:\Users\me\Videos\holiday 2025.mp4', 3.2), f(r'C:\Users\me\Downloads\installer.iso', 2.8),
        ]},
        'types': {'categories': [
          for (final (k, gb) in [('Disk images', 70.0), ('Video', 64.0), ('Programs', 52.0), ('System', 38.0),
              ('Games', 31.0), ('Pictures', 18.0), ('Documents', 6.0), ('Other', 40.0)])
            {'key': k, 'size': gb * (1 << 30), 'allocated': gb * (1 << 30), 'files': 1000},
        ], 'extensions': []},
      };
      for (var round = 0; round < 4; round++) {
        for (final r in t.ofType('request')) {
          final data = samples[r['method']];
          if (data == null || r['answered'] == true) continue;
          r['answered'] = true;
          t.receive({'type': 'response', 'id': r['id'], 'ok': true, 'data': data});
        }
        await tester.pump();
        if (page == 'Search' && round == 0) {
          await tester.enterText(find.byType(TextField).first, 'holiday');
          await tester.pump();
          await tester.tap(find.widgetWithText(FilledButton, 'Search'));
          await tester.pump();
        }
      }
      await tester.pump();
      await tester.pump();
      await tester.runAsync(() async {
        final boundary = key.currentContext!.findRenderObject()! as RenderRepaintBoundary;
        final image = await boundary.toImage();
        final png = await image.toByteData(format: ui.ImageByteFormat.png);
        final dir = Directory('build/screenshots')..createSync(recursive: true);
        final suffix = theme == ThemeChoice.paper ? '' : '_${theme.name}';
        File('${dir.path}/${page.replaceAll(' ', '_').toLowerCase()}$suffix.png').writeAsBytesSync(png!.buffer.asUint8List());
      });
      await tester.pumpWidget(const SizedBox()); // stops page timers (Hardware reloads history each minute)
    }, skip: !enabled);
  }
}
