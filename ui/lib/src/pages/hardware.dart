// Hardware (batch 6): one part in depth. CPU and GPU sensor cards with a temperature history,
// fans, SSD health, throttling, then battery and power settings. Power settings are display
// only: Panopticontrol never changes them. Layout as in docs/mockup-v2.html until the revamp.
//
// Data: the "hardware" request on open, then the "hardware" topic (about once a second while
// this page is open). History: "sensor_history" (per-minute lowest, average and peak per sensor,
// plus NVIDIA heat/power limits as 0/1) and "battery_history", reloaded every minute.

import 'dart:async';

import 'package:flutter/material.dart';

import '../format.dart';
import '../service.dart';
import '../theme.dart';
import '../widgets.dart';

const _pagePadding = EdgeInsets.fromLTRB(14, 12, 14, 14);

/// Range chips above the charts. "1 min" is drawn from live readings, the rest from history.
const hardwareRanges = [
  ('1 min', 60), ('10 min', 600), ('1 h', 3600), ('24 h', 86400), ('7 days', 604800), ('30 days', 2592000),
];

String _celsius(num v) => '${v.round()} °C';

class HardwarePage extends StatefulWidget {
  const HardwarePage({super.key, required this.service});
  final ServiceConnection service;

  @override
  State<HardwarePage> createState() => _HardwarePageState();
}

class _HardwarePageState extends State<HardwarePage> {
  int _range = 3600;
  Json? _history; // sensor_history for the chosen range
  Json? _day; // sensor_history for 24 h: the peaks in the card headers
  Json? _battery; // battery_history, per minute
  bool _asked = false;
  Timer? _timer;

  ServiceConnection get _s => widget.service;

  @override
  void initState() {
    super.initState();
    _s.loadSystemInfo(); // CPU name for the card header
    _timer = Timer.periodic(const Duration(minutes: 1), (_) => _loadHistory());
  }

  @override
  void dispose() {
    _timer?.cancel();
    super.dispose();
  }

  /// Runs once the service has said hello (and again after a reconnect).
  void _askOnce() {
    final ready = _s.offeredMethods.contains('hardware');
    if (!ready) {
      _asked = false;
      return;
    }
    if (_asked) return;
    _asked = true;
    _s.loadHardware();
    _loadHistory();
  }

  Future<void> _loadHistory() async {
    final range = _range;
    if (_s.offeredMethods.contains('sensor_history')) {
      try {
        final day = await _s.request('sensor_history', params: {'range_seconds': 86400, 'max_points': 96});
        final chosen = range == 86400
            ? day
            : range == 60
                ? null
                : await _s.request('sensor_history', params: {'range_seconds': range});
        if (mounted && range == _range) {
          setState(() {
            _day = day;
            _history = chosen;
          });
        }
      } catch (_) {} // the cards keep their last history
    }
    if (_s.offeredMethods.contains('battery_history')) {
      try {
        final b = await _s.request('battery_history', params: {'resolution_seconds': 60, 'limit': 120});
        if (mounted) setState(() => _battery = b);
      } catch (_) {}
    }
  }

  void _pickRange(int seconds) {
    setState(() {
      _range = seconds;
      if (seconds == 60) _history = null;
    });
    _loadHistory();
  }

  @override
  Widget build(BuildContext context) {
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted) _askOnce();
    });
    final hw = _s.hardware;
    final sensors = hw?['sensors'] as Map?;
    final readings = [for (final r in (sensors?['readings'] as List?) ?? const []) (r as Map).cast<String, dynamic>()];
    final info = _s.systemInfo;
    final cpuName = (info?['cpu'] as String?)?.trim();
    final live = ((_s.readings?['gpus'] as List?) ?? const []).cast<Map>();
    final gpus = live.isNotEmpty
        ? [for (final g in live) g['name'] as String]
        : List<String>.from(info?['graphics'] as List? ?? const []);

    final cpu = _Device.find(readings, kind: 'Cpu');
    final throttle = [for (final e in (sensors?['nvidia_clock_events'] as List?) ?? const []) (e as Map)];

    return ListView(padding: _pagePadding, children: [
      Row(children: [
        const LabelText('Temperature history'),
        const SizedBox(width: 10),
        for (final (label, seconds) in hardwareRanges) ...[
          ChipButton(label: label, selected: _range == seconds, onTap: () => _pickRange(seconds)),
          const SizedBox(width: 6),
        ],
        const Spacer(),
        if (hw != null && sensors == null)
          Text('Sensor helper not running', style: smallStyle(context, color: context.palette.warningText)),
      ]),
      const SizedBox(height: 8),
      CardRow([
        _SensorCard(
          label: 'CPU · ${cpuName == null || cpuName.isEmpty ? 'processor' : cpuName}',
          device: cpu,
          missing: sensors == null ? null : _cpuMissing(sensors['cpu_driver']),
          chart: _chart(cpu, null),
          peak: _peak(_day, cpu?.mainId),
          extra: _CoreBars(cpu),
        ),
      ]),
      const SizedBox(height: 8),
      CardRow([
        if (gpus.isEmpty) _SensorCard(label: 'GPU · graphics', device: null, chart: _chart(null, null), peak: null),
        for (final (i, name) in gpus.indexed)
          () {
            final device = _Device.find(readings, name: name);
            final index = _throttleIndex(throttle, name);
            return _SensorCard(
              label: 'GPU · $name',
              device: device,
              chart: _chart(device, index),
              peak: _peak(_day, device?.mainId),
              extra: _gpuExtra(context, i < live.length ? live[i] : null, device),
            );
          }(),
      ]),
      const SizedBox(height: 8),
      CardRow([
        _FansCard(readings: readings, sensorsRunning: sensors != null),
        _SsdCard(drives: hw?['nvme_drives'] as List?),
        _ThrottlingCard(events: throttle, history: _range == 60 ? null : _history, rangeLabel: _rangeLabel),
      ]),
      const SizedBox(height: 8),
      CardRow(flex: const [3, 2], [
        _BatteryCard(battery: hw?['battery'] as Map?, history: _battery),
        _PowerCard(hardware: hw),
      ]),
    ]);
  }

  String get _rangeLabel => hardwareRanges.firstWhere((r) => r.$2 == _range).$1;

  int? _throttleIndex(List<Map> events, String gpuName) {
    for (final e in events) {
      if (_sameChip(e['device_name'] as String? ?? '', gpuName)) return e['device_index'] as int?;
    }
    return null;
  }

  _ChartData _chart(_Device? device, int? throttleIndex) {
    final id = device?.mainId;
    if (_range == 60) {
      return _ChartData.live(id == null ? const [] : (_s.temperatures[id]?.values ?? const []),
          throttled: throttleIndex != null &&
              ((_s.hardware?['sensors']?['nvidia_clock_events'] as List?) ?? const [])
                  .any((e) => e['device_index'] == throttleIndex && e['thermal_throttling'] == true));
    }
    final h = _history;
    if (h == null || id == null) return const _ChartData.empty();
    List<Map> points(String series) => [
          for (final s in (h['series'] as List? ?? const []))
            if ((s as Map)['id'] == series) ...(s['points'] as List).cast<Map>(),
        ];
    return _ChartData.history(
      from: h['from'] as int,
      to: h['to'] as int,
      bucket: h['bucket_seconds'] as int,
      points: points(id),
      throttled: throttleIndex == null
          ? const []
          : [
              for (final p in points('/nvidia/$throttleIndex/throttle/thermal'))
                if ((p['max'] as num) >= 1) p['start'] as int,
            ],
    );
  }

  Widget _gpuExtra(BuildContext context, Map? g, _Device? device) {
    final used = g?['dedicated_used'] as num?;
    final total = g?['dedicated_total'] as num?;
    final vram = used == null || total == null || total == 0 ? '—' : '${formatBytes(used)} / ${formatBytes(total)}';
    final clock = device?.positive('mhz', const ['GPU Core']);
    final power = device?.positive('watts', const ['GPU Package', 'GPU Core', 'GPU Power']);
    return Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
      if (g != null) ...[
        Sparkline(_s.gpus[g['name']]?.values ?? const [], maxValue: 100),
        const SizedBox(height: 4),
      ],
      Text(
          'Usage ${g?['usage_percent'] == null ? '—' : formatPercent(g!['usage_percent'] as num)} · VRAM $vram'
          ' · Clock ${clock == null ? '—' : '${clock.round()} MHz'}'
          ' · Power ${power == null ? '—' : '${power.toStringAsFixed(1)} W'}',
          style: smallStyle(context)),
    ]);
  }
}

double? _peak(Json? day, String? id) {
  if (day == null || id == null) return null;
  double? best;
  for (final s in (day['series'] as List? ?? const [])) {
    if ((s as Map)['id'] != id) continue;
    for (final p in (s['points'] as List)) {
      final v = ((p as Map)['max'] as num).toDouble();
      if (best == null || v > best) best = v;
    }
  }
  return best;
}

bool _sameChip(String a, String b) {
  final x = a.toLowerCase().trim(), y = b.toLowerCase().trim();
  return x.isNotEmpty && y.isNotEmpty && (x == y || x.contains(y) || y.contains(x));
}

/// One part's readings from the sensor helper (a CPU or a graphics chip).
class _Device {
  _Device(this.readings);
  final List<Map<String, dynamic>> readings;

  static _Device? find(List<Map<String, dynamic>> all, {String? kind, String? name}) {
    final mine = [
      for (final r in all)
        if (kind != null ? r['device_kind'] == kind : _sameChip(r['device_name'] as String? ?? '', name!)) r,
    ];
    return mine.isEmpty ? null : _Device(mine);
  }

  /// Temperatures the library could read (0 °C means "not read" and is already left out).
  List<Map<String, dynamic>> get temperatures =>
      [for (final r in readings) if (r['unit'] == 'celsius' && (r['value'] as num) > 0) r];

  Map<String, dynamic>? get main {
    final t = temperatures;
    if (t.isEmpty) return null;
    for (final name in const ['Core (Tctl/Tdie)', 'CPU Package', 'Package', 'Core (Tdie)', 'Core (Tctl)', 'GPU Core']) {
      for (final r in t) {
        if (r['name'] == name) return r;
      }
    }
    return t.first;
  }

  String? get mainId => main?['id'] as String?;

  /// The first named reading in this unit above zero. Without the driver, CPU clocks and power read 0.
  double? positive(String unit, List<String> names) {
    for (final name in names) {
      for (final r in readings) {
        if (r['unit'] == unit && r['name'] == name && (r['value'] as num) > 0) return (r['value'] as num).toDouble();
      }
    }
    return null;
  }
}

/// Why the CPU card has no temperature. The helper reports the state of the PawnIO driver,
/// which the sensor library needs for CPU temperatures, clocks and power.
String _cpuMissing(Object? driver) => switch (driver) {
      'needs_admin' => 'CPU temperature needs the service started as administrator',
      'ready' => 'CPU temperature unreadable right now',
      _ => 'CPU temperature needs the PawnIO driver, which is not installed',
    };

class _SensorCard extends StatelessWidget {
  const _SensorCard(
      {required this.label, required this.device, required this.chart, required this.peak, this.missing, this.extra});
  final String label;
  final _Device? device;
  final _ChartData chart;
  final double? peak;
  final String? missing; // why there is no temperature, when known
  final Widget? extra;

  @override
  Widget build(BuildContext context) {
    final main = device?.main;
    final others = [
      for (final r in device?.temperatures ?? const <Map<String, dynamic>>[])
        if (r != main) '${r['name']} ${_celsius(r['value'] as num)}',
    ];
    return Panel(
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        CardHeader(label, trailing: 'peak 24 h ${peak == null ? '—' : _celsius(peak!)}'),
        const SizedBox(height: 2),
        main == null
            ? const NotYet(suffix: '°C')
            : Text(_celsius(main['value'] as num), style: bigStyle(context)),
        Text(main == null ? (missing ?? '') : others.join(' · '),
            maxLines: 1, overflow: TextOverflow.ellipsis, style: smallStyle(context)),
        const SizedBox(height: 4),
        _TemperatureChart(chart, height: 44),
        if (extra != null) ...[const SizedBox(height: 8), extra!],
      ]),
    );
  }
}

/// Per-core load bars (the library's "CPU Core #n" loads), with clock and power when readable.
class _CoreBars extends StatelessWidget {
  const _CoreBars(this.cpu);
  final _Device? cpu;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    final cores = <(int, double)>[];
    for (final r in cpu?.readings ?? const <Map<String, dynamic>>[]) {
      final m = RegExp(r'^CPU Core #(\d+)$').firstMatch(r['name'] as String? ?? '');
      if (m != null && r['unit'] == 'percent') cores.add((int.parse(m[1]!), (r['value'] as num).toDouble()));
    }
    cores.sort((a, b) => a.$1.compareTo(b.$1));
    final total = cpu?.readings.where((r) => r['name'] == 'CPU Total' && r['unit'] == 'percent').firstOrNull?['value'] as num?;
    final clock = cpu?.positive('mhz', const ['Cores (Average)']);
    final power = cpu?.positive('watts', const ['Package', 'CPU Package']);
    final count = cores.isEmpty ? 8 : cores.length;
    return Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
      SizedBox(
        height: 34,
        child: Row(crossAxisAlignment: CrossAxisAlignment.end, children: [
          for (var i = 0; i < count; i++) ...[
            if (i > 0) const SizedBox(width: 3),
            Expanded(
              child: Container(
                height: 34,
                alignment: Alignment.bottomCenter,
                decoration: BoxDecoration(color: p.neutral, borderRadius: BorderRadius.circular(3)),
                child: cores.isEmpty
                    ? null
                    : FractionallySizedBox(
                        heightFactor: (cores[i].$2 / 100).clamp(0.02, 1.0),
                        widthFactor: 1,
                        child: Container(
                            decoration: BoxDecoration(color: p.accent, borderRadius: BorderRadius.circular(3))),
                      ),
              ),
            ),
          ],
        ]),
      ),
      const SizedBox(height: 4),
      Text(
          'Load per core · total ${total == null ? '—' : formatPercent(total)}'
          ' · Clock ${clock == null ? '—' : '${clock.round()} MHz'}'
          ' · Power ${power == null ? '—' : '${power.toStringAsFixed(1)} W'}',
          style: smallStyle(context)),
    ]);
  }
}

class _FansCard extends StatelessWidget {
  const _FansCard({required this.readings, required this.sensorsRunning});
  final List<Map<String, dynamic>> readings;
  final bool sensorsRunning;

  @override
  Widget build(BuildContext context) {
    final fans = [for (final r in readings) if (r['unit'] == 'rpm') r];
    return Panel(
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        const LabelText('Fans'),
        const SizedBox(height: 2),
        if (fans.isEmpty) ...[
          const NotYet(),
          Text(sensorsRunning ? 'No fan readings from the sensor library' : 'Sensor helper not running',
              style: smallStyle(context, color: context.palette.textMuted)),
        ] else
          for (final f in fans)
            Text('${f['name']} · ${(f['value'] as num).round()} rpm', style: bodyStyle(context)),
      ]),
    );
  }
}

class _SsdCard extends StatelessWidget {
  const _SsdCard({required this.drives});
  final List? drives; // null: not read yet or unavailable

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    final list = [for (final d in drives ?? const []) (d as Map)];
    final readable = [for (final d in list) if (d['health'] != null) d['health'] as Map];
    final warning = readable.any((h) => (h['critical_warning'] as num) != 0 ||
        ((h['available_spare_percent'] as num?) ?? 100) < 10 || (h['percentage_used'] as num) >= 90);
    String line(Map d) {
      final h = d['health'] as Map?;
      final name = 'Disk ${d['disk_number']}';
      if (h == null) return '$name · health unreadable';
      final written = int.tryParse(h['host_written_bytes'] as String? ?? '');
      final temp = h['temperature_c'] as num?;
      return [
        name,
        '${h['percentage_used']}% worn',
        if (temp != null) _celsius(temp),
        if (written != null) '${formatBytes(written)} written',
        if (h['critical_warning'] != 0) 'warning flag ${h['critical_warning']}',
      ].join(' · ');
    }

    return Panel(
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        const LabelText('SSD health'),
        const SizedBox(height: 2),
        if (readable.isEmpty)
          const NotYet()
        else
          Text(warning ? 'Check' : 'Good', style: bigStyle(context, color: warning ? p.warningText : null)),
        if (drives == null)
          Text('Not read yet', style: smallStyle(context, color: p.textMuted))
        else if (list.isEmpty)
          Text('No NVMe drives found', style: smallStyle(context, color: p.textMuted))
        else
          for (final d in list)
            Text(line(d), maxLines: 1, overflow: TextOverflow.ellipsis, style: smallStyle(context)),
      ]),
    );
  }
}

class _ThrottlingCard extends StatelessWidget {
  const _ThrottlingCard({required this.events, required this.history, required this.rangeLabel});
  final List<Map> events; // NVIDIA clock-event flags right now
  final Json? history; // sensor_history for the chosen range (null for the live minute)
  final String rangeLabel;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    final now = [
      for (final e in events)
        if (e['thermal_throttling'] == true || e['power_capped'] == true)
          '${e['device_name'] ?? 'GPU'}: ${[
            if (e['thermal_throttling'] == true) 'heat',
            if (e['power_capped'] == true) 'power',
          ].join(' and ')} limit',
    ];
    // Minutes with a limit in the chosen range (a bucket counts when any sample in it was limited).
    final past = <String>[];
    final bucket = history?['bucket_seconds'] as int? ?? 60;
    for (final s in (history?['series'] as List?) ?? const []) {
      final m = s as Map;
      if (m['kind'] != 'throttle') continue;
      final hit = (m['points'] as List).where((pt) => ((pt as Map)['max'] as num) >= 1).length;
      if (hit == 0) continue;
      final kind = (m['id'] as String).endsWith('/thermal') ? 'heat' : 'power';
      past.add('$kind limit in ${formatDuration(hit * bucket)} of the last $rangeLabel');
    }
    return Panel(
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        const LabelText('Throttling'),
        const SizedBox(height: 2),
        if (events.isEmpty)
          const NotYet()
        else
          Text(now.isEmpty ? 'None now' : 'GPU slowed',
              style: bigStyle(context, color: now.isEmpty ? null : p.warningText)),
        for (final n in now) Text(n, maxLines: 1, overflow: TextOverflow.ellipsis, style: smallStyle(context)),
        for (final n in past) Text('GPU $n', maxLines: 1, overflow: TextOverflow.ellipsis, style: smallStyle(context)),
        Text('CPU: no throttling source yet', style: smallStyle(context, color: p.textMuted)),
      ]),
    );
  }
}

class _BatteryCard extends StatelessWidget {
  const _BatteryCard({required this.battery, required this.history});
  final Map? battery;
  final Json? history;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    final b = battery;
    final present = b?['present'] == true;
    final charge = b?['charge_percent'] as num?;
    final rate = b?['rate_w'] as num?;
    final wear = b?['wear_percent'] as num?;
    final full = b?['full_charge_wh'] as num?;
    final design = b?['design_wh'] as num?;
    final left = b?['remaining_seconds'] as int?;
    final state = [
      if (b?['plugged_in'] == true) 'Plugged in' else if (b?['plugged_in'] == false) 'On battery',
      if (b?['charging'] == true) 'charging' else if (b?['plugged_in'] == true && b?['charging'] == false) 'not charging',
      if (rate != null) rate > 0 ? '${rate.toStringAsFixed(1)} W in' : rate < 0 ? '${(-rate).toStringAsFixed(1)} W out' : '0 W',
      if (left != null) '${formatDuration(left)} left',
    ].join(' · ');
    // Charge per minute, oldest first. Missing minutes are simply not drawn.
    final charges = [
      for (final pt in ((history?['points'] as List?) ?? const []).reversed)
        if ((pt as Map)['metric'] == 'charge_percent') (pt['average'] as num).toDouble(),
    ];
    return Panel(
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        CardHeader('Battery', trailing: wear == null ? 'wear —' : 'wear ${formatPercent(wear)}'),
        const SizedBox(height: 2),
        if (!present || charge == null)
          const NotYet(suffix: '%')
        else
          Text(formatPercent(charge), style: bigStyle(context, color: charge < 15 ? p.warningText : null)),
        Text(present ? state : 'No battery reported', maxLines: 1, overflow: TextOverflow.ellipsis, style: smallStyle(context)),
        Text(
            full == null || design == null
                ? 'Capacity —'
                : 'Holds ${full.toStringAsFixed(1)} Wh when full, of ${design.toStringAsFixed(1)} Wh new',
            style: smallStyle(context)),
        const SizedBox(height: 6),
        charges.length < 2
            ? const EmptyChart(height: 30, text: 'Charge history builds up while the service runs')
            : Sparkline(charges, maxValue: 100, color: p.success, fill: p.successBg),
        Text('Charge, last ${charges.length} min recorded', style: smallStyle(context, color: p.textMuted)),
      ]),
    );
  }
}

class _PowerCard extends StatelessWidget {
  const _PowerCard({required this.hardware});
  final Json? hardware;

  static const _modes = {
    'quiet': 'Quiet', 'balanced': 'Balanced', 'performance': 'Performance', 'custom': 'Custom',
    'normal': 'Normal', 'rapid_charge': 'Rapid charge', 'conservation': 'Conservation',
  };

  @override
  Widget build(BuildContext context) {
    final plan = hardware?['windows_power_plan'] as Map?;
    final lenovo = hardware?['lenovo'] as Map?;
    String mode(Object? v) => v == null ? '—' : _modes[v] ?? '$v';
    final limit = lenovo?['charge_limit_percent'] as num?;
    Widget row(String k, String v) => Padding(
          padding: const EdgeInsets.only(top: 3),
          child: Row(children: [
            Expanded(child: Text(k, style: smallStyle(context))),
            Text(v, style: bodyStyle(context)),
          ]),
        );
    return Panel(
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        const CardHeader('Power settings', trailing: 'display only'),
        row('Windows power plan', plan?['name'] as String? ?? (plan == null ? '—' : 'Unnamed plan')),
        row('Lenovo power mode', mode(lenovo?['power_mode'])),
        row('Lenovo charge mode', mode(lenovo?['vantage_charge_mode'])),
        row('Charge limit', limit == null ? '—' : formatPercent(limit)),
        const SizedBox(height: 4),
        Text('Panopticontrol only shows these. Lenovo power mode needs the service started as administrator.',
            style: smallStyle(context, color: context.palette.textMuted)),
      ]),
    );
  }
}

// --- Temperature chart --------------------------------------------------------------------------

/// What one card's chart draws: live points (one a second), or history buckets with the lowest,
/// average and peak in each, plus the buckets where the GPU hit its heat limit.
class _ChartData {
  const _ChartData.empty()
      : live = const [], points = const [], throttled = const [], from = 0, to = 0, bucket = 60, liveThrottled = false;
  const _ChartData.live(this.live, {bool throttled = false})
      : points = const [], throttled = const [], from = 0, to = 0, bucket = 1, liveThrottled = throttled;
  const _ChartData.history(
      {required this.from, required this.to, required this.bucket, required this.points, required this.throttled})
      : live = const [], liveThrottled = false;

  final List<double?> live;
  final bool liveThrottled;
  final List<Map> points; // {start, min, average, max, samples}
  final List<int> throttled; // bucket starts
  final int from, to, bucket;

  bool get isLive => bucket == 1;
  bool get isEmpty => isLive ? live.whereType<double>().length < 2 : points.isEmpty;
}

class _TemperatureChart extends StatelessWidget {
  const _TemperatureChart(this.data, {required this.height});
  final _ChartData data;
  final double height;

  @override
  Widget build(BuildContext context) {
    if (data.isEmpty) {
      return EmptyChart(
          height: height,
          text: data.isLive ? 'Live temperatures appear here' : 'No temperature history for this range yet');
    }
    final p = context.palette;
    return SizedBox(
      height: height,
      width: double.infinity,
      child: CustomPaint(
        painter: _TemperaturePainter(data, line: p.accent, band: p.accentBg, mark: p.danger,
            // A painter does not inherit the theme's font the way Text widgets do.
            label: DefaultTextStyle.of(context).style.copyWith(fontSize: 9, color: p.textMuted)),
      ),
    );
  }
}

class _TemperaturePainter extends CustomPainter {
  _TemperaturePainter(this.data, {required this.line, required this.band, required this.mark, required this.label});
  final _ChartData data;
  final Color line, band, mark;
  final TextStyle label;

  @override
  void paint(Canvas canvas, Size size) {
    // x by time for history (gaps where the service was off), by index for the live minute.
    final xs = <double>[], lows = <double>[], highs = <double>[];
    if (data.isLive) {
      final n = data.live.length;
      for (var i = 0; i < n; i++) {
        final v = data.live[i];
        if (v == null) continue;
        xs.add(n == 1 ? 0 : i * size.width / (n - 1));
        lows.add(v);
        highs.add(v);
      }
    } else {
      final span = (data.to - data.from).clamp(1, 1 << 40);
      for (final pt in data.points) {
        xs.add(((pt['start'] as int) - data.from).clamp(0, span) * size.width / span);
        lows.add((pt['min'] as num).toDouble());
        highs.add((pt['max'] as num).toDouble());
      }
    }
    if (xs.isEmpty) return;
    var lo = lows.reduce((a, b) => a < b ? a : b), hi = highs.reduce((a, b) => a > b ? a : b);
    lo = ((lo - 5) / 10).floorToDouble() * 10;
    hi = ((hi + 5) / 10).ceilToDouble() * 10;
    double y(double v) => size.height - (v - lo) / (hi - lo) * size.height;

    // A new run starts after a gap longer than two buckets.
    final gap = data.isLive ? double.infinity : 2 * data.bucket * size.width / (data.to - data.from).clamp(1, 1 << 40);
    final peak = Path(), area = Path();
    var runStart = 0;
    void closeRun(int end) {
      // Band from the lowest (back along the run) to the peak (forward).
      area.moveTo(xs[runStart], y(highs[runStart]));
      for (var i = runStart + 1; i <= end; i++) {
        area.lineTo(xs[i], y(highs[i]));
      }
      for (var i = end; i >= runStart; i--) {
        area.lineTo(xs[i], y(lows[i]));
      }
      area.close();
    }

    for (var i = 0; i < xs.length; i++) {
      if (i == 0 || xs[i] - xs[i - 1] > gap) {
        if (i > 0) closeRun(i - 1);
        runStart = i;
        peak.moveTo(xs[i], y(highs[i]));
      } else {
        peak.lineTo(xs[i], y(highs[i]));
      }
    }
    closeRun(xs.length - 1);
    canvas.drawPath(area, Paint()..color = band);
    canvas.drawPath(
        peak,
        Paint()
          ..color = line
          ..strokeWidth = 1.5
          ..style = PaintingStyle.stroke
          ..strokeJoin = StrokeJoin.round);

    // Heat-limit marks along the top edge.
    final marks = Paint()..color = mark;
    if (data.isLive && data.liveThrottled) {
      canvas.drawRect(Rect.fromLTWH(size.width - 6, 0, 6, 3), marks);
    }
    if (!data.isLive) {
      final span = (data.to - data.from).clamp(1, 1 << 40);
      final w = (data.bucket * size.width / span).clamp(2.0, size.width);
      for (final start in data.throttled) {
        canvas.drawRect(Rect.fromLTWH((start - data.from).clamp(0, span) * size.width / span, 0, w, 3), marks);
      }
    }

    // Scale labels, top and bottom left.
    for (final (v, top) in [(hi, true), (lo, false)]) {
      final tp = TextPainter(text: TextSpan(text: '${v.round()}°', style: label), textDirection: TextDirection.ltr)
        ..layout();
      tp.paint(canvas, Offset(2, top ? 3 : size.height - tp.height - 1));
    }
  }

  @override
  bool shouldRepaint(_TemperaturePainter old) => true; // small: at most a few hundred points
}
