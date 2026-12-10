import 'dart:io' show Platform;
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:panopticontrol_window/src/process_icons.dart';

IconPixels _red() => (width: 2, height: 2, rgba: Uint8List.fromList(List.filled(16, 255)));

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  test('loads each path once, in a batch, and tells listeners', () async {
    final asked = <List<String>>[];
    final icons = ProcessIcons((paths) async {
      asked.add(paths);
      return {for (final p in paths) p: p.contains('good') ? _red() : null};
    });
    var told = 0;
    icons.addListener(() => told++);

    expect(icons.iconFor(r'C:\good.exe'), isNull); // queued
    expect(icons.iconFor(r'C:\GOOD.exe'), isNull); // same file, different case: not queued twice
    expect(icons.iconFor(r'C:\bad.exe'), isNull);
    expect(icons.iconFor(''), isNull); // no path: nothing to load
    await pumpEventQueue();

    expect(asked, [[r'c:\good.exe', r'c:\bad.exe']]);
    expect(told, 1);
    expect(icons.iconFor(r'C:\good.exe'), isNotNull);
    expect(icons.iconFor(r'C:\bad.exe'), isNull); // remembered as "no icon", not asked again
    await pumpEventQueue();
    expect(asked.length, 1);
  });

  test('the cache is capped, oldest first', () async {
    final icons = ProcessIcons((paths) async => {for (final p in paths) p: _red()}, capacity: 2);
    for (final p in ['a', 'b', 'c']) {
      icons.iconFor(p);
    }
    await pumpEventQueue();
    expect(icons.cached, 2);
  });

  test('reads a real Windows program icon', () async {
    final pixels = await loadWindowsIcons([r'C:\Windows\explorer.exe', r'C:\no\such\file.exe']);
    final icon = pixels[r'C:\Windows\explorer.exe'];
    expect(icon, isNotNull);
    expect(icon!.width, greaterThanOrEqualTo(16));
    expect(icon.rgba.length, icon.width * icon.height * 4);
    expect(icon.rgba.where((b) => b != 0), isNotEmpty); // not a blank square
    expect(pixels[r'C:\no\such\file.exe'], isNull);
  }, skip: !Platform.isWindows);
}
