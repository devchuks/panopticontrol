// Pages drawn in the mock-up whose data comes in later batches: Hardware, Network, Space,
// Timeline, Ask AI. Each keeps the mock-up's layout now, with "—" and the batch that fills it.
// Network already shows live download/upload from batch 1; Hardware shows the CPU and GPU names.

import 'package:flutter/material.dart';

import '../format.dart';
import '../service.dart';
import '../theme.dart';
import '../widgets.dart';

const _pagePadding = EdgeInsets.fromLTRB(14, 12, 14, 14);

class HardwarePage extends StatefulWidget {
  const HardwarePage({super.key, required this.service});
  final ServiceConnection service;

  @override
  State<HardwarePage> createState() => _HardwarePageState();
}

class _HardwarePageState extends State<HardwarePage> {
  @override
  void initState() {
    super.initState();
    widget.service.loadSystemInfo(); // only for the CPU and GPU names in the card headers
  }

  @override
  Widget build(BuildContext context) {
    final info = widget.service.systemInfo;
    final cpuName = (info?['cpu'] as String?)?.trim();
    // Live GPU readings (usage, VRAM) when the service sends them; otherwise just the names.
    final live = ((widget.service.readings?['gpus'] as List?) ?? const []).cast<Map>();
    final gpus = live.isNotEmpty
        ? [for (final g in live) g['name'] as String]
        : List<String>.from(info?['graphics'] as List? ?? const []);
    const cores = 8; // per-core temperature bars as in the mock-up; the real count comes with the sensors
    final p = context.palette;

    Widget sensorCard(String label, {Widget? extra}) => Panel(
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            CardHeader(label, trailing: 'max today — °C'),
            const SizedBox(height: 2),
            const NotYet(suffix: '°C'),
            const SizedBox(height: 4),
            const EmptyChart(height: 44, text: 'Temperature history comes in batch 6'),
            if (extra != null) ...[const SizedBox(height: 8), extra],
          ]),
        );

    final coreBars = Row(children: [
      for (var i = 0; i < cores; i++) ...[
        if (i > 0) const SizedBox(width: 4),
        Expanded(
          child: Column(children: [
            Container(height: 34, decoration: BoxDecoration(color: p.neutral, borderRadius: BorderRadius.circular(3))),
            Text('—', style: TextStyle(fontSize: 11, color: p.textMuted)),
          ]),
        ),
      ],
    ]);

    Widget gpuExtra(int i) {
      final g = i < live.length ? live[i] : null;
      final used = g?['dedicated_used'] as num?;
      final total = g?['dedicated_total'] as num?;
      final vram = used == null || total == null || total == 0 ? '—' : '${formatBytes(used)} / ${formatBytes(total)}';
      return Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        if (g != null) ...[
          Sparkline(widget.service.gpus[g['name']]?.values ?? const [], maxValue: 100),
          const SizedBox(height: 4),
        ],
        Text('Usage ${g?['usage_percent'] == null ? '—' : formatPercent(g!['usage_percent'] as num)} · VRAM $vram · Clock — · Driver —',
            style: smallStyle(context)),
      ]);
    }

    return ListView(padding: _pagePadding, children: [
      CardRow([
        sensorCard('CPU · ${cpuName == null || cpuName.isEmpty ? 'processor' : cpuName}', extra: coreBars),
      ]),
      const SizedBox(height: 8),
      CardRow([
        if (gpus.isEmpty) sensorCard('GPU · graphics', extra: gpuExtra(0)),
        for (final (i, name) in gpus.indexed) sensorCard('GPU · $name', extra: gpuExtra(i)),
      ]),
      const SizedBox(height: 8),
      const CardRow([
        _SmallCard('Fans', 'Fan speeds (if this laptop reports them)'),
        _SmallCard('SSD health', 'Wear, temperature and data written'),
        _SmallCard('Throttling', 'Whether heat or power slowed the CPU'),
      ]),
      const SizedBox(height: 10),
      const ComesIn(6, what: 'Temperatures, fans, SSD health and throttling (through the LibreHardwareMonitor helper)'),
    ]);
  }
}

class _SmallCard extends StatelessWidget {
  const _SmallCard(this.label, this.what);
  final String label;
  final String what;

  @override
  Widget build(BuildContext context) => Panel(
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
          LabelText(label),
          const SizedBox(height: 2),
          const NotYet(),
          Text(what, style: smallStyle(context, color: context.palette.textMuted)),
        ]),
      );
}

class NetworkPage extends StatelessWidget {
  const NetworkPage({super.key, required this.service});
  final ServiceConnection service;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    final r = service.readings;
    final down = r?['receive_bytes_per_second'] as num?;
    final up = r?['send_bytes_per_second'] as num?;
    final adapters = ((r?['adapters'] as List?) ?? const []).map((a) => (a as Map)['name'] as String).toList();
    Widget big(num? v) => v == null ? const NotYet() : Text(formatRate(v), style: bigStyle(context));
    // Download and upload share one scale (as in the mock-up), so upload doesn't look as big as download.
    final peak = [...service.download.values, ...service.upload.values].whereType<double>().fold<double>(0, (a, b) => a > b ? a : b);
    final top = peak <= 0 ? null : peak * 1.15;

    return ListView(padding: _pagePadding, children: [
      CardRow(flex: const [16, 10], [
        Panel(
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            Row(children: [
              Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
                LabelText('Download'),
                big(down),
              ]),
              const SizedBox(width: 14),
              Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
                LabelText('Upload'),
                big(up),
              ]),
            ]),
            const SizedBox(height: 6),
            SizedBox(
              height: 70,
              child: Stack(children: [
                Positioned.fill(child: Sparkline(service.download.values, height: 70, maxValue: top)),
                Positioned.fill(
                  child: Sparkline(service.upload.values, height: 70, maxValue: top, color: p.success, fill: Colors.transparent),
                ),
              ]),
            ),
            const SizedBox(height: 4),
            Text(
              'Last 5 minutes · ${adapters.isEmpty ? 'no active adapter' : adapters.join(', ')}',
              style: smallStyle(context),
              maxLines: 1,
              overflow: TextOverflow.ellipsis,
            ),
          ]),
        ),
        Panel(
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            LabelText('This month'),
            const NotYet(suffix: 'of — GB'),
            const SizedBox(height: 6),
            UsageBar(fraction: 0, color: p.warning),
            const SizedBox(height: 6),
            const ComesIn(8, what: 'Monthly totals, your data cap and ping'),
            const SizedBox(height: 8),
            LabelText('Ping'),
            Text('Router — · Internet — · — loss', style: smallStyle(context)),
          ]),
        ),
      ]),
      Padding(
        padding: const EdgeInsets.fromLTRB(0, 12, 0, 4),
        child: Text('Apps using the internet now', style: bodyStyle(context).copyWith(fontWeight: FontWeight.w500)),
      ),
      const TableHeader([
        TableColumn('App', 40),
        TableColumn('Down', 20),
        TableColumn('Up', 20),
        TableColumn('Today', 20),
      ]),
      Padding(
        padding: const EdgeInsets.symmetric(vertical: 7, horizontal: 4),
        child: Text('Per-app network use comes in batch 14.', style: smallStyle(context, color: p.textMuted)),
      ),
    ]);
  }
}

class SpacePage extends StatefulWidget {
  const SpacePage({super.key});

  @override
  State<SpacePage> createState() => _SpacePageState();
}

class _SpacePageState extends State<SpacePage> {
  String _window = 'Last 24 hours';
  static const _windows = {
    'Last hour': 'Last 60 min, 5-min steps',
    'Last 24 hours': 'Last 24 hours, hourly',
    'Last 7 days': 'Last 7 days, daily',
  };

  @override
  Widget build(BuildContext context) {
    Widget stat(String label) => Panel(
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            LabelText(label),
            const NotYet(),
          ]),
        );
    return ListView(padding: _pagePadding, children: [
      Row(children: [
        for (final w in _windows.keys) ...[
          ChipButton(label: w, selected: w == _window, onTap: () => setState(() => _window = w)),
          const SizedBox(width: 6),
        ],
      ]),
      const SizedBox(height: 10),
      CardRow([stat('Drive grew'), stat('New files'), stat('Freed')]),
      const SizedBox(height: 8),
      Panel(
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
          CardHeader('Growth', trailing: _windows[_window]),
          const SizedBox(height: 6),
          const EmptyChart(height: 70, text: 'Disk growth history comes in batch 4'),
          const SizedBox(height: 6),
          Text('—', style: smallStyle(context)),
        ]),
      ),
      const SizedBox(height: 8),
      const CardRow([
        Panel(
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            _Label('Top growing folders'),
            EmptyRow('Comes in batch 4.'),
          ]),
        ),
        Panel(
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            _Label('Biggest new files'),
            EmptyRow('Comes in batch 4 (the file index is batch 3).'),
          ]),
        ),
      ]),
    ]);
  }
}

class _Label extends StatelessWidget {
  const _Label(this.text);
  final String text;

  @override
  Widget build(BuildContext context) =>
      Padding(padding: const EdgeInsets.only(bottom: 2), child: LabelText(text));
}

class TimelinePage extends StatefulWidget {
  const TimelinePage({super.key});

  @override
  State<TimelinePage> createState() => _TimelinePageState();
}

class _TimelinePageState extends State<TimelinePage> {
  String _filter = 'All';

  @override
  Widget build(BuildContext context) {
    return ListView(padding: _pagePadding, children: [
      Row(children: [
        for (final f in const ['All', 'Errors', 'Updates', 'Installs']) ...[
          ChipButton(label: f, selected: f == _filter, onTap: () => setState(() => _filter = f)),
          const SizedBox(width: 6),
        ],
      ]),
      const SizedBox(height: 8),
      Text('Today', style: smallStyle(context).copyWith(fontWeight: FontWeight.w500)),
      const SizedBox(height: 2),
      const EmptyRow('No events yet. Crashes, Windows and driver updates, installs and power events '
          'come in batch 7.'),
      const SizedBox(height: 10),
      Panel(
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
          const CardHeader('Explanation', icon: Icons.smart_toy_outlined),
          const SizedBox(height: 4),
          Text('—', style: bodyStyle(context)),
          const SizedBox(height: 6),
          const ComesIn(12, what: 'Plain-English explanations of what happened (with the events they used)'),
        ]),
      ),
    ]);
  }
}

class AskAiPage extends StatelessWidget {
  const AskAiPage({super.key});

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    return ListView(padding: _pagePadding, children: [
      Panel(
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
          Text('Ask questions about this PC, like "Why was my laptop slow around 3 pm?"', style: bodyStyle(context)),
          const SizedBox(height: 6),
          Text('Facts used', style: smallStyle(context)),
          Text('Every answer will list the measurements it was based on.', style: smallStyle(context)),
          const SizedBox(height: 6),
          const ComesIn(12),
        ]),
      ),
      const SizedBox(height: 10),
      Row(children: [
        Expanded(
          child: Container(
            height: 32,
            alignment: Alignment.centerLeft,
            padding: const EdgeInsets.symmetric(horizontal: 8),
            decoration: BoxDecoration(
              color: p.surface2,
              borderRadius: BorderRadius.circular(context.palette.radius),
              border: Border.all(color: p.borderStrong, width: hairline),
            ),
            child: Text('Ask about your PC', style: TextStyle(fontSize: 12, color: p.textMuted)),
          ),
        ),
        const SizedBox(width: 8),
        Container(
          height: 32,
          padding: const EdgeInsets.symmetric(horizontal: 12),
          alignment: Alignment.center,
          decoration: BoxDecoration(
            borderRadius: BorderRadius.circular(context.palette.radius),
            border: Border.all(color: p.borderStrong, width: hairline),
          ),
          child: Text('Ask', style: TextStyle(fontSize: 12, color: p.textMuted)),
        ),
      ]),
      const SizedBox(height: 10),
      Text('Model: none yet. Nothing leaves this PC.', style: smallStyle(context)),
    ]);
  }
}
