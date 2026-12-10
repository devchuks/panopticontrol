// Panopticontrol's window. Runs as the signed-in user (never as administrator), reads everything
// from the service over the named pipe, and writes nothing to disk. Closing it ends the process;
// the service and its tray icon keep running.

import 'package:flutter/material.dart';

import 'src/pipe_transport.dart';
import 'src/service.dart';
import 'src/shell.dart';
import 'src/theme.dart';

void main() {
  runApp(PanopticontrolApp(service: ServiceConnection(PipeTransport())));
}

class PanopticontrolApp extends StatelessWidget {
  const PanopticontrolApp({super.key, required this.service});
  final ServiceConnection service;

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'Panopticontrol',
      debugShowCheckedModeBanner: false,
      themeMode: ThemeMode.system, // follows Windows' light/dark setting
      theme: buildTheme(Brightness.light),
      darkTheme: buildTheme(Brightness.dark),
      home: Shell(service: service),
    );
  }
}
