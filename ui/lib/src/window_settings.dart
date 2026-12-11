// The window's own small settings file: %LOCALAPPDATA%\Panopticontrol\window.json.
// It holds the theme and a few view choices (e.g. the Space page's size filter). Written atomically (temp file, then rename) so a crash
// mid-write can't leave a broken file; a missing or unreadable file means "defaults".

import 'dart:convert';
import 'dart:io';

import 'theme.dart';

class WindowSettings {
  WindowSettings(this.file);

  /// The real location, or null if %LOCALAPPDATA% isn't set (then nothing is saved).
  static WindowSettings? standard() {
    final base = Platform.environment['LOCALAPPDATA'];
    if (base == null || base.isEmpty) return null;
    return WindowSettings(File('$base${Platform.pathSeparator}Panopticontrol${Platform.pathSeparator}window.json'));
  }

  /// The window's settings, set once in main(); null in tests (nothing is saved).
  static WindowSettings? current;

  final File file;

  Map<String, dynamic> _read() {
    try {
      final json = jsonDecode(file.readAsStringSync());
      return json is Map<String, dynamic> ? json : {};
    } catch (_) {
      return {};
    }
  }

  // Changes one key and keeps the others.
  void _write(String key, Object value) {
    try {
      final json = _read()..[key] = value;
      file.parent.createSync(recursive: true);
      final temp = File('${file.path}.tmp');
      temp.writeAsStringSync(jsonEncode(json), flush: true);
      temp.renameSync(file.path);
    } catch (_) {
      // Not worth bothering the user: the choice still applies until the window closes.
    }
  }

  ThemeChoice loadTheme() => ThemeChoice.byName(_read()['theme'] as String?);
  void saveTheme(ThemeChoice theme) => _write('theme', theme.name);

  int? loadInt(String key) => (_read()[key] as num?)?.toInt();
  void saveInt(String key, int value) => _write(key, value);
}
