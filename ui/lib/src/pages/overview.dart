// Overview, section for section as in docs/mockup-v2.html:
//   Yesterday summary · CPU / GPU / Memory / Network cards · Disk + Battery · Alerts + Recent.
// Live where batches 1–2 measure it; "—" plus the batch that fills it everywhere else.

import 'package:flutter/material.dart';

import '../format.dart';
import '../service.dart';
import '../theme.dart';
import '../widgets.dart';

class OverviewPage extends StatelessWidget {
  const OverviewPage({super.key, required this.service});
  final ServiceConnection service;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    final r = service.readings;
    final mem = r?['memory'] as Map?;
    final cpu = r?['cpu_percent'] as num?;
    final battery = r?['battery_percent'] as num?;
    final waiting = r == null
        ? (service.state == LinkState.connected ? 'Waiting for the first reading…' : service.message)
        : null;

    return ListView(
      padding: const EdgeInsets.fromLTRB(14, 12, 14, 14),
      children: [
        // Yesterday
        Panel(
          child: Text.rich(TextSpan(style: bodyStyle(context), children: [
            const TextSpan(text: 'Yesterday  ', style: TextStyle(fontWeight: FontWeight.w500)),
            TextSpan(
              text: 'A one-line summary of the day (crashes, updates, data used, hottest CPU, disk) '
                  'comes in batch 7.',
              style: TextStyle(color: p.textSecondary),
            ),
          ])),
        ),
        if (waiting != null) ...[
          const SizedBox(height: 8),
          Text(waiting, style: smallStyle(context)),
        ],
        const SizedBox(height: 10),
        // CPU · GPU · Memory · Network
        CardRow([
          MetricCard(
            label: 'CPU',
            value: formatPercent(cpu),
            valueWidget: cpu == null ? const NotYet() : null,
            valueColor: (cpu ?? 0) >= 90 ? p.warningText : null,
            detail: '— °C (temperature in batch 6)',
            chart: Sparkline(service.cpu.values),
          ),
          const MetricCard(
            label: 'GPU',
            value: '',
            valueWidget: NotYet(),
            detail: 'Usage and temperature in batch 6',
            chart: EmptyChart(),
          ),
          MetricCard(
            label: 'Memory',
            value: mem == null ? '' : formatBytes(mem['used'] as num),
            valueWidget: mem == null ? const NotYet() : null,
            detail: mem == null ? null : 'of ${formatBytes(mem['total'] as num)}',
            chart: Sparkline(service.memory.values),
          ),
          MetricCard(
            label: 'Network',
            value: formatRate(r?['receive_bytes_per_second'] as num?),
            valueWidget: r?['receive_bytes_per_second'] == null ? const NotYet() : null,
            detail: 'Down · up ${formatRate(r?['send_bytes_per_second'] as num?)}',
            chart: Sparkline(service.download.values, color: p.success, fill: p.successBg),
          ),
        ]),
        const SizedBox(height: 8),
        // Disk · Battery
        CardRow(flex: const [6, 5], [
          Panel(
            child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
              const CardHeader('Disk C:', trailing: '— in 24 h'),
              const SizedBox(height: 2),
              const NotYet(suffix: 'of —'),
              const SizedBox(height: 6),
              UsageBar(fraction: 0, color: p.accent),
              const SizedBox(height: 6),
              const ComesIn(4, what: 'Disk use, growth and the "full in about N days" forecast'),
            ]),
          ),
          Panel(
            child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
              const CardHeader('Battery'),
              const SizedBox(height: 2),
              if (battery == null)
                NotYet(suffix: r == null ? null : 'not reported by this PC')
              else
                Text.rich(TextSpan(children: [
                  TextSpan(
                      text: formatPercent(battery),
                      style: bigStyle(context, color: battery < 15 ? p.warningText : null)),
                  TextSpan(text: '  charging state and watts in batch 6', style: smallStyle(context)),
                ])),
              const SizedBox(height: 6),
              UsageBar(fraction: (battery ?? 0) / 100, color: (battery ?? 100) < 15 ? p.warning : p.success),
              const SizedBox(height: 6),
              const ComesIn(6, what: 'Battery health and wear'),
            ]),
          ),
        ]),
        const SizedBox(height: 8),
        // Alerts · Recent
        CardRow([
          Panel(
            child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
              Padding(padding: const EdgeInsets.only(bottom: 2), child: Text('Alerts', style: labelStyle(context))),
              const EmptyRow('No alerts yet. Alerts (temperature, disk filling, data cap) come in batch 7.'),
            ]),
          ),
          Panel(
            child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
              Padding(padding: const EdgeInsets.only(bottom: 2), child: Text('Recent', style: labelStyle(context))),
              const EmptyRow('Crashes, updates and installs appear here once the timeline is built (batch 7).'),
            ]),
          ),
        ]),
      ],
    );
  }
}
