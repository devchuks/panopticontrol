// The window's own small settings file: %LOCALAPPDATA%\Panopticontrol\window.json.
// For now it holds only the theme. Written atomically (temp file, then rename) so a crash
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

  final File file;

  ThemeChoice loadTheme() {
    try {
      final json = jsonDecode(file.readAsStringSync());
      return ThemeChoice.byName(json is Map ? json['theme'] as String? : null);
    } catch (_) {
      return ThemeChoice.paper;
    }
  }

  void saveTheme(ThemeChoice theme) {
    try {
      file.parent.createSync(recursive: true);
      final temp = File('${file.path}.tmp');
      temp.writeAsStringSync(jsonEncode({'theme': theme.name}), flush: true);
      temp.renameSync(file.path);
    } catch (_) {
      // Not worth bothering the user: the theme still applies until the window closes.
    }
  }
}
