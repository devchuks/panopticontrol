// Panopticontrol's window. Runs as the signed-in user (never as administrator) and reads everything
// from the service over the named pipe. Its only write is its own settings file (the theme), in
// %LOCALAPPDATA%\Panopticontrol\window.json. Closing it ends the process; the service and its tray
// icon keep running.

import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import 'src/pipe_transport.dart';
import 'src/service.dart';
import 'src/shell.dart';
import 'src/theme.dart';
import 'src/window_settings.dart';

void main() {
  _registerFontLicences();
  final settings = WindowSettings.standard();
  WindowSettings.current = settings;
  final themes = ThemeController(settings?.loadTheme() ?? ThemeChoice.paper, onChanged: settings?.saveTheme);
  runApp(PanopticontrolApp(service: ServiceConnection(PipeTransport()), themes: themes));
}

/// The three bundled fonts are under the SIL Open Font License, which asks for its text to ship
/// with them. They show up in Flutter's licence list.
void _registerFontLicences() {
  LicenseRegistry.addLicense(() async* {
    for (final (name, file) in [
      ('Inter', 'Inter-OFL.txt'),
      ('JetBrains Mono', 'JetBrainsMono-OFL.txt'),
      ('Space Grotesk', 'SpaceGrotesk-OFL.txt'),
    ]) {
      yield LicenseEntryWithLineBreaks([name], await rootBundle.loadString('assets/fonts/$file'));
    }
  });
}

class PanopticontrolApp extends StatelessWidget {
  PanopticontrolApp({super.key, required this.service, ThemeController? themes})
      : themes = themes ?? ThemeController(ThemeChoice.paper);
  final ServiceConnection service;
  final ThemeController themes;

  @override
  Widget build(BuildContext context) {
    return ThemeScope(
      controller: themes,
      child: ValueListenableBuilder(
        valueListenable: themes,
        builder: (context, choice, _) => MaterialApp(
          title: 'Panopticontrol',
          debugShowCheckedModeBanner: false,
          themeMode: ThemeMode.system, // only Paper differs between light and dark
          theme: buildTheme(choice, Brightness.light),
          darkTheme: buildTheme(choice, Brightness.dark),
          home: Shell(service: service),
        ),
      ),
    );
  }
}
