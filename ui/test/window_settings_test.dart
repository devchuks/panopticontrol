import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:panopticontrol_window/src/theme.dart';
import 'package:panopticontrol_window/src/window_settings.dart';

void main() {
  late Directory dir;
  setUp(() => dir = Directory.systemTemp.createTempSync('pc-window-settings-'));
  tearDown(() => dir.deleteSync(recursive: true));

  test('a missing or broken file means Paper', () {
    final settings = WindowSettings(File('${dir.path}/sub/window.json'));
    expect(settings.loadTheme(), ThemeChoice.paper);
    File('${dir.path}/broken.json').writeAsStringSync('{not json');
    expect(WindowSettings(File('${dir.path}/broken.json')).loadTheme(), ThemeChoice.paper);
    File('${dir.path}/unknown.json').writeAsStringSync('{"theme": "neon"}');
    expect(WindowSettings(File('${dir.path}/unknown.json')).loadTheme(), ThemeChoice.paper);
  });

  test('saves and loads the theme, creating the folder, leaving no temp file', () {
    final file = File('${dir.path}/sub/window.json');
    WindowSettings(file).saveTheme(ThemeChoice.cockpit);
    expect(WindowSettings(file).loadTheme(), ThemeChoice.cockpit);
    WindowSettings(file).saveTheme(ThemeChoice.mono); // replaces the old file
    expect(WindowSettings(file).loadTheme(), ThemeChoice.mono);
    expect(File('${file.path}.tmp').existsSync(), isFalse);
  });
}
