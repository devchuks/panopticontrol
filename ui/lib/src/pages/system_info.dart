import 'package:flutter/material.dart';

import '../format.dart';
import '../service.dart';
import '../theme.dart';
import '../widgets.dart';

class SystemInfoPage extends StatefulWidget {
  const SystemInfoPage({super.key, required this.service});
  final ServiceConnection service;

  @override
  State<SystemInfoPage> createState() => _SystemInfoPageState();
}

class _SystemInfoPageState extends State<SystemInfoPage> {
  @override
  void initState() {
    super.initState();
    widget.service.loadSystemInfo();
  }

  @override
  void didUpdateWidget(SystemInfoPage old) {
    super.didUpdateWidget(old);
    // After a reconnect the cached info is cleared; ask again.
    if (widget.service.systemInfo == null && widget.service.state == LinkState.connected) {
      widget.service.loadSystemInfo();
    }
  }

  @override
  Widget build(BuildContext context) {
    final info = widget.service.systemInfo;
    if (info == null) {
      return PageNotBuilt(
        title: 'System info',
        batch: 1,
        what: widget.service.state == LinkState.connected ? 'Loading…' : widget.service.message,
      );
    }
    final mem = info['memory'] as Map?;
    List<String> list(String key) => List<String>.from(info[key] as List? ?? const []);
    Widget card(String label, List<String> values) => Panel(
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            Text(label, style: labelStyle(context)),
            const SizedBox(height: 4),
            if (values.isEmpty)
              Text('none reported', style: smallStyle(context, color: context.palette.textMuted))
            else
              for (final v in values) SelectableText(v, style: bodyStyle(context)),
          ]),
        );
    return ListView(
      padding: const EdgeInsets.fromLTRB(14, 12, 14, 14),
      children: [
        CardRow([
          Panel(
            child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
              Text('Processor', style: labelStyle(context)),
              SelectableText(_orUnavailable(info['cpu']), style: bigStyle(context)),
              Text('${info['logical_cpus']} logical CPUs', style: smallStyle(context)),
            ]),
          ),
          Panel(
            child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
              Text('Usable memory', style: labelStyle(context)),
              Text(mem == null ? '—' : formatBytes(mem['total'] as num), style: bigStyle(context)),
              Text('BIOS ${_orUnavailable(info['bios'])}', style: smallStyle(context)),
            ]),
          ),
        ]),
        const SizedBox(height: 8),
        CardRow([card('Graphics', list('graphics')), card('Displays', list('displays'))]),
        const SizedBox(height: 8),
        card('Audio devices', list('audio')),
      ],
    );
  }

  static String _orUnavailable(Object? v) => (v is String && v.isNotEmpty) ? v : 'unavailable';
}
