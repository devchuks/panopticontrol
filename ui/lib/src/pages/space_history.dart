// Space over time (batch 4): what grew or shrank, big file changes, watched folders and their
// alerts, and the open folder's size over the last week. The service keeps the history in its
// own database; this section only asks for it.

import 'package:flutter/material.dart';

import '../format.dart';
import '../service.dart';
import '../theme.dart';
import '../widgets.dart';
import '../window_settings.dart';

String _signedBytes(num delta) => delta >= 0 ? '+${formatBytes(delta)}' : '−${formatBytes(-delta)}';

String _when(num? unixSeconds) {
  if (unixSeconds == null || unixSeconds == 0) return '—';
  final t = DateTime.fromMillisecondsSinceEpoch(unixSeconds.toInt() * 1000);
  return formatTime(t).substring(5, 16); // MM-DD HH:MM
}

/// Shown under the Space page's folder view once the service offers the space history methods.
class SpaceHistorySection extends StatefulWidget {
  const SpaceHistorySection({super.key, required this.service, required this.path, required this.onOpen});
  final ServiceConnection service;
  final String path; // the folder open above
  final void Function(String path) onOpen;

  static bool offered(ServiceConnection service) => service.offeredMethods.contains('space_growth');

  @override
  State<SpaceHistorySection> createState() => _SpaceHistorySectionState();
}

class _SpaceHistorySectionState extends State<SpaceHistorySection> {
  static const _periods = {'hour': 'Last hour', 'day': '24 hours', 'week': '7 days', 'month': '30 days'};
  static const _sizes = {10 << 20: '10 MB', 100 << 20: '100 MB', 500 << 20: '500 MB', 1 << 30: '1 GB'};
  static const _sizeKey = 'space_big_changes_min_bytes';
  String _period = 'day';
  int _minBytes = WindowSettings.current?.loadInt(_sizeKey) ?? (500 << 20);
  Json? _growth;
  List<Map>? _newFiles;
  List<Map>? _watches;
  List<Map>? _alerts;
  List<Map>? _series; // the open folder, last 7 days
  String? _seriesPath;
  final _failed = <String>{};
  int _asked = 0;

  @override
  void initState() {
    super.initState();
    _loadAll();
  }

  @override
  void didUpdateWidget(SpaceHistorySection old) {
    super.didUpdateWidget(old);
    if (old.path != widget.path) _loadSeries();
  }

  Future<void> _ask(String method, Json params, void Function(Json) save) async {
    final id = _asked;
    try {
      final reply = await widget.service.request(method, params: params);
      if (!mounted || id != _asked) return;
      setState(() {
        _failed.remove(method);
        save(reply);
      });
    } catch (_) {
      if (!mounted || id != _asked) return;
      setState(() => _failed.add(method));
    }
  }

  // One request at a time, so the pipe isn't flooded when the page opens.
  Future<void> _loadAll() async {
    ++_asked;
    await _loadGrowth();
    await _loadNewFiles();
    await _loadWatches();
    await _loadSeries();
  }

  Future<void> _loadNewFiles() => _ask('space_new_files', {'days': 7, 'limit': 20, 'min_bytes': _minBytes},
      (r) => _newFiles = List<Map>.from(r['items'] as List));

  Future<void> _loadGrowth() =>
      _ask('space_growth', {'period': _period, 'limit': 8}, (r) => _growth = r);

  Future<void> _loadWatches() async {
    await _ask('watch_list', {}, (r) => _watches = List<Map>.from(r['items'] as List));
    await _ask('space_alerts', {'days': 30}, (r) => _alerts = List<Map>.from(r['items'] as List));
  }

  Future<void> _loadSeries() async {
    final path = widget.path;
    await _ask('space_history', {'path': path, 'days': 7}, (r) {
      _series = List<Map>.from(r['points'] as List);
      _seriesPath = path;
    });
  }

  bool get _watched =>
      (_watches ?? const []).any((w) => (w['path'] as String).toLowerCase() == _canonical(widget.path).toLowerCase());

  // The folder view's root is "C:\"; the service names it the same way, other folders without a
  // trailing backslash.
  String _canonical(String path) => path.length > 3 && path.endsWith('\\') ? path.substring(0, path.length - 1) : path;

  Future<void> _toggleWatch() async {
    if (_watched) {
      await _ask('watch_remove', {'path': _canonical(widget.path)}, (_) {});
    } else {
      await _ask('watch_add', {'path': widget.path, 'alert_bytes': 1 << 30}, (_) {});
    }
    await _loadWatches();
  }

  Future<void> _unwatch(String path) async {
    await _ask('watch_remove', {'path': path}, (_) {});
    await _loadWatches();
  }

  Widget _status(String method, String loading, {String? failed}) =>
      EmptyRow(_failed.contains(method) ? (failed ?? 'Could not load this.') : loading);

  Widget _link(BuildContext context, String path) => InkWell(
        onTap: () => widget.onOpen(path),
        child: Text(path, overflow: TextOverflow.ellipsis, style: bodyStyle(context).copyWith(color: context.palette.accentText)),
      );

  Widget _growthPanel(BuildContext context) {
    final p = context.palette;
    final g = _growth;
    final grew = List<Map>.from((g?['grew'] as List?) ?? const []);
    final freed = List<Map>.from((g?['freed'] as List?) ?? const []);
    final drive = g?['drive'] as Map?;
    Widget row(Map r) => Padding(
          padding: const EdgeInsets.symmetric(vertical: 3),
          child: Row(children: [
            Expanded(child: _link(context, r['path'] as String)),
            const SizedBox(width: 8),
            Text(_signedBytes(r['delta'] as num),
                style: smallStyle(context, color: (r['delta'] as num) > 0 ? p.warningText : p.successText)),
          ]),
        );
    return Panel(
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        CardHeader('What changed',
            trailing: drive == null ? null : 'C: ${_signedBytes(drive['delta'] as num)} since ${_when(g?['since'] as num?)}'),
        const SizedBox(height: 6),
        Wrap(spacing: 6, children: [
          for (final e in _periods.entries)
            ChipButton(
              label: e.value,
              selected: _period == e.key,
              onTap: () {
                setState(() => _period = e.key);
                _loadGrowth();
              },
            ),
        ]),
        const SizedBox(height: 6),
        if (g == null)
          _status('space_growth', 'Loading…')
        else if (g['since'] == null)
          const EmptyRow('No history this far back yet. The service saves folder sizes every hour while it runs.')
        else ...[
          const LabelText('Grew'),
          for (final r in grew) row(r),
          if (grew.isEmpty) const EmptyRow('Nothing grew.'),
          const SizedBox(height: 6),
          const LabelText('Freed'),
          for (final r in freed) row(r),
          if (freed.isEmpty) const EmptyRow('Nothing shrank.'),
        ],
      ]),
    );
  }

  Widget _newFilesPanel(BuildContext context) {
    final p = context.palette;
    final items = _newFiles;
    return Panel(
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        const CardHeader('Big file changes, last 7 days'),
        const SizedBox(height: 6),
        Wrap(spacing: 6, children: [
          for (final e in _sizes.entries)
            ChipButton(
              label: '${e.value}+',
              selected: _minBytes == e.key,
              onTap: () {
                setState(() => _minBytes = e.key);
                WindowSettings.current?.saveInt(_sizeKey, e.key);
                _loadNewFiles();
              },
            ),
        ]),
        const SizedBox(height: 4),
        if (items == null) _status('space_new_files', 'Loading…'),
        if (items != null && items.isEmpty)
          EmptyRow('None yet. Files that change by ${_sizes[_minBytes] ?? formatBytes(_minBytes)} or more show here.'),
        for (final e in items ?? const [])
          Tooltip(
            message: e['path'] as String,
            child: Padding(
              padding: const EdgeInsets.symmetric(vertical: 3),
              child: Row(children: [
                SizedBox(width: 56, child: Text(e['kind'] as String, style: smallStyle(context))),
                Expanded(child: cellText(context, (e['path'] as String).split('\\').last)),
                const SizedBox(width: 8),
                Text(_signedBytes(e['delta'] as num),
                    style: smallStyle(context, color: (e['delta'] as num) > 0 ? p.warningText : p.successText)),
                const SizedBox(width: 8),
                SizedBox(width: 80, child: Text(_when(e['time'] as num?), textAlign: TextAlign.right, style: smallStyle(context))),
              ]),
            ),
          ),
      ]),
    );
  }

  Widget _watchPanel(BuildContext context) {
    final p = context.palette;
    final watches = _watches;
    final alerts = _alerts ?? const [];
    final series = _seriesPath == widget.path ? _series : null;
    final values = [for (final pt in series ?? const []) ((pt['allocated'] as num).toDouble())];
    final change = values.length >= 2 ? values.last - values.first : null;
    return Panel(
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        CardHeader('This folder, last 7 days',
            trailing: change == null ? null : _signedBytes(change)),
        const SizedBox(height: 4),
        if (values.length >= 2)
          Sparkline(values, height: 40)
        else
          EmptyChart(height: 40, text: series == null ? 'Loading…' : 'Not enough history for this folder yet'),
        const SizedBox(height: 6),
        Align(
          alignment: Alignment.centerLeft,
          child: ChipButton(
            label: _watched ? 'Stop watching this folder' : 'Watch this folder (alert at +1 GB in an hour)',
            selected: _watched,
            onTap: _toggleWatch,
          ),
        ),
        const SizedBox(height: 10),
        const CardHeader('Watched folders'),
        const SizedBox(height: 4),
        if (watches == null) _status('watch_list', 'Loading…'),
        if (watches != null && watches.isEmpty) const EmptyRow('No watched folders.'),
        for (final w in watches ?? const [])
          Padding(
            padding: const EdgeInsets.symmetric(vertical: 2),
            child: Row(children: [
              Expanded(child: _link(context, w['path'] as String)),
              if (w['allocated'] != null) Text(formatBytes(w['allocated'] as num), style: smallStyle(context)),
              IconButton(
                tooltip: 'Stop watching',
                visualDensity: VisualDensity.compact,
                iconSize: 14,
                icon: Icon(Icons.close, color: p.textSecondary),
                onPressed: () => _unwatch(w['path'] as String),
              ),
            ]),
          ),
        if (alerts.isNotEmpty) ...[
          const SizedBox(height: 6),
          const CardHeader('Alerts, last 30 days'),
          for (final a in alerts.take(10))
            EventRow(
              kind: EventKind.warning,
              text: '${a['path']} grew ${formatBytes(a['grew'] as num)} in an hour',
              when: _when(a['time'] as num?),
            ),
        ],
      ]),
    );
  }

  @override
  Widget build(BuildContext context) {
    return Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
      Row(children: [
        const Expanded(child: LabelText('Space over time')),
        ChipButton(label: 'Refresh', selected: false, onTap: _loadAll),
      ]),
      const SizedBox(height: 6),
      Row(crossAxisAlignment: CrossAxisAlignment.start, children: [
        Expanded(flex: 3, child: Column(children: [_growthPanel(context), const SizedBox(height: 8), _newFilesPanel(context)])),
        const SizedBox(width: 8),
        Expanded(flex: 2, child: _watchPanel(context)),
      ]),
    ]);
  }
}
