// Processes, as in the mock-up: filter box with "N shown · M total", a table with
// Name / CPU / GPU (one column per graphics chip) / RAM / Disk / Network / Publisher, and a warning
// card for unsigned programs running from risky folders (Downloads, Temp...), which can be closed.
// Also from the UI plan: tree view and a details card. View only; actions come in batch 9.
// The table is virtualised (fixed row height): only the rows on screen are built.

import 'dart:io' show Platform;

import 'package:flutter/material.dart';

import '../format.dart';
import '../process_icons.dart';
import '../service.dart';
import '../theme.dart';
import '../widgets.dart';

enum _Sort { tree, name, cpu, gpu, memory, publisher }

class ProcessesPage extends StatefulWidget {
  const ProcessesPage({super.key, required this.service, this.icons});
  final ServiceConnection service;
  final ProcessIcons? icons; // defaults to ProcessIcons.shared

  @override
  State<ProcessesPage> createState() => _ProcessesPageState();
}

class _ProcessesPageState extends State<ProcessesPage> {
  final _filter = TextEditingController();
  _Sort _sort = _Sort.cpu;
  bool _descending = true;
  (int, int)? _selected; // (pid, started): a reused PID is a different process

  int _gpu = 0; // which GPU column, when sorting by GPU

  // Column shares: the mock-up's (34 / 12 / 15 / 13 / 13 / 13), narrowed to fit one GPU column per chip.
  static List<int> _flexFor(int gpus) => [gpus == 0 ? 34 : 30, 9, for (var i = 0; i < gpus; i++) 9, 12, 10, 10, 13];
  List<int> _flex = _flexFor(0);
  List<String> _gpuNames() => ((widget.service.processes?['gpus'] as List?) ?? const []).cast<String>();

  ProcessIcons get _icons => widget.icons ?? ProcessIcons.shared;

  void _iconsArrived() => setState(() {});

  @override
  void initState() {
    super.initState();
    _icons.addListener(_iconsArrived);
  }

  @override
  void dispose() {
    _icons.removeListener(_iconsArrived);
    _filter.dispose();
    super.dispose();
  }

  // The page is rebuilt from scratch each time it comes back on screen, so the sort is kept in the
  // route's PageStorage (Flutter's per-screen scratch space) instead of only in this State.
  static const _sortKey = 'processes.sort';

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    final saved = PageStorage.maybeOf(context)?.readState(context, identifier: _sortKey);
    if (saved is (_Sort, bool, int)) {
      _sort = saved.$1;
      _descending = saved.$2;
      _gpu = saved.$3;
    }
  }

  void _setSort(_Sort sort, bool descending, [int gpu = 0]) {
    setState(() {
      _sort = sort;
      _descending = descending;
      _gpu = gpu;
    });
    PageStorage.maybeOf(context)?.writeState(context, (sort, descending, gpu), identifier: _sortKey);
  }

  void _sortBy(_Sort s, [int gpu = 0]) => _sort == s && _gpu == gpu
      ? _setSort(s, !_descending, gpu)
      : _setSort(s, s != _Sort.name, gpu);

  static num? _gpuOf(Json p, int i) {
    final list = p['gpu_percent'] as List?;
    return list == null || i >= list.length ? null : list[i] as num?;
  }

  List<Json> _all() => ((widget.service.processes?['processes'] as List?) ?? const []).cast<Map<String, dynamic>>();

  List<Json> _rows(List<Json> all) {
    final f = _filter.text.trim().toLowerCase();
    final rows = f.isEmpty
        ? all.toList()
        : all.where((p) => (p['name'] as String).toLowerCase().contains(f) || '${p['pid']}'.contains(f)).toList();
    if (_sort == _Sort.tree) return rows; // the service sends them in tree order
    int cmp(Json a, Json b) => switch (_sort) {
          _Sort.name => (a['name'] as String).toLowerCase().compareTo((b['name'] as String).toLowerCase()),
          _Sort.cpu => ((a['cpu_percent'] as num?) ?? -1).compareTo((b['cpu_percent'] as num?) ?? -1),
          _Sort.gpu => (_gpuOf(a, _gpu) ?? -1).compareTo(_gpuOf(b, _gpu) ?? -1),
          _Sort.memory => ((a['ram_bytes'] as num?) ?? -1).compareTo((b['ram_bytes'] as num?) ?? -1),
          _Sort.publisher => (a['signature'] as String).compareTo(b['signature'] as String),
          _Sort.tree => 0,
        };
    rows.sort((a, b) => _descending ? cmp(b, a) : cmp(a, b));
    return rows;
  }

  bool? _sorted(_Sort s, [int gpu = 0]) => _sort == s && _gpu == gpu ? _descending : null;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    if (!widget.service.offers('processes')) {
      return const PageNotBuilt(title: 'The process list', batch: 2, what: 'This service version does not offer it.');
    }
    final gpuNames = _gpuNames();
    final gpuLabelsNow = gpuLabels(gpuNames);
    _flex = _flexFor(gpuNames.length);
    if (_sort == _Sort.gpu && _gpu >= gpuNames.length) _sort = _Sort.cpu; // that GPU is gone
    final all = _all();
    final rows = _rows(all);
    Json? selected;
    for (final r in all) {
      if ((r['pid'], r['started']) == _selected) selected = r;
    }
    final unsigned = all
        .where((r) => r['signature'] == 'unsigned' && riskyFolder(r['path'] as String? ?? ''))
        .where((r) => !_dismissed.contains((r['path'] as String).toLowerCase()))
        .toList();

    return Padding(
      padding: const EdgeInsets.fromLTRB(14, 12, 14, 14),
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        Row(children: [
          Expanded(
            child: FieldBox(
              controller: _filter,
              hint: 'Filter processes',
              onChanged: (_) => setState(() {}),
            ),
          ),
          const SizedBox(width: 8),
          ChipButton(
            label: 'Tree',
            selected: _sort == _Sort.tree,
            onTap: () => _sort == _Sort.tree ? _setSort(_Sort.cpu, true) : _setSort(_Sort.tree, _descending),
          ),
          const SizedBox(width: 8),
          Text('${rows.length} shown · ${all.length} total', style: smallStyle(context)),
        ]),
        const SizedBox(height: 8),
        TableHeader([
          TableColumn('Name', _flex[0], onTap: () => _sortBy(_Sort.name), sorted: _sorted(_Sort.name)),
          TableColumn('CPU', _flex[1], onTap: () => _sortBy(_Sort.cpu), sorted: _sorted(_Sort.cpu)),
          for (final (i, label) in gpuLabelsNow.indexed)
            TableColumn(label, _flex[2 + i], onTap: () => _sortBy(_Sort.gpu, i), sorted: _sorted(_Sort.gpu, i)),
          TableColumn('RAM', _flex[2 + gpuNames.length], onTap: () => _sortBy(_Sort.memory), sorted: _sorted(_Sort.memory)),
          TableColumn('Disk', _flex[3 + gpuNames.length]),
          TableColumn('Network', _flex[4 + gpuNames.length]),
          TableColumn('Publisher', _flex[5 + gpuNames.length],
              onTap: () => _sortBy(_Sort.publisher), sorted: _sorted(_Sort.publisher)),
        ]),
        Expanded(
          child: widget.service.processes == null
              ? Padding(
                  padding: const EdgeInsets.only(top: 8),
                  child: Text(
                      widget.service.state == LinkState.connected
                          ? 'Waiting for the process list…'
                          : widget.service.message,
                      style: smallStyle(context)),
                )
              : ListView.builder(
                  itemCount: rows.length,
                  itemExtent: 29,
                  itemBuilder: (context, i) => _row(context, rows[i]),
                ),
        ),
        if (selected != null) ...[const SizedBox(height: 10), _details(context, selected)],
        if (unsigned.isNotEmpty) ...[
          const SizedBox(height: 10),
          Panel(
            child: Row(crossAxisAlignment: CrossAxisAlignment.start, children: [
              Expanded(
                child: Text.rich(TextSpan(style: smallStyle(context, color: p.text), children: [
              WidgetSpan(
                  alignment: PlaceholderAlignment.middle,
                  child: Icon(Icons.warning_amber_outlined, size: 14, color: p.warningText)),
              TextSpan(
                  text: ' ${unsigned.first['name']} has no publisher signature'
                      '${unsigned.length > 1 ? ' (and ${unsigned.length - 1} more)' : ''}. '),
              TextSpan(
                  text: _unsignedDetail(all, unsigned.first),
                  style: TextStyle(color: p.textSecondary)),
                ])),
              ),
              Tooltip(
                message: 'Hide this until the window is closed',
                child: InkWell(
                  onTap: () => setState(() {
                    for (final r in unsigned) {
                      _dismissed.add((r['path'] as String).toLowerCase());
                    }
                  }),
                  child: Icon(Icons.close, size: 16, color: p.textSecondary, semanticLabel: 'Close'),
                ),
              ),
            ]),
          ),
        ],
      ]),
    );
  }

  // Closed warnings, by path; kept while the window is open (not saved).
  static final _dismissed = <String>{};

  String _unsignedDetail(List<Json> all, Json proc) {
    final started = fromFileTime(proc['started'] as num?);
    final parent = all.where((r) => r['pid'] == proc['parent']).map((r) => r['name']).firstOrNull;
    final path = proc['path'] as String? ?? '';
    return [
      if (path.isNotEmpty) 'Runs from $path.',
      if (started != null) 'Started ${formatTime(started)}${parent == null ? '' : ' by $parent'}.',
    ].join(' ');
  }

  Widget _row(BuildContext context, Json r) {
    final p = context.palette;
    final key = (r['pid'] as int, r['started'] as int);
    final cpu = r['cpu_percent'] as num?;
    final indent = _sort == _Sort.tree ? 12.0 * (r['depth'] as int) : 0.0;
    return TableRowView(
      flex: _flex,
      selected: key == _selected,
      onTap: () => setState(() => _selected = key == _selected ? null : key),
      cells: [
        Padding(
          padding: EdgeInsets.only(left: indent),
          child: Row(children: [
            _icon(context, iconPath(r['path'] as String? ?? '', r['name'] as String)),
            const SizedBox(width: 6),
            Expanded(child: cellText(context, r['name'] as String)),
          ]),
        ),
        cellText(context, cpu == null ? '—' : '${cpu.toStringAsFixed(1)}%',
            color: (cpu ?? 0) > 10 ? p.warningText : null),
        for (var i = 0; i < _flex.length - 6; i++) _gpuCell(context, _gpuOf(r, i)),
        cellText(context, formatBytes(r['ram_bytes'] as num?)),
        cellText(context, '—', color: p.textMuted),
        cellText(context, '—', color: p.textMuted),
        Align(alignment: Alignment.centerLeft, child: _publisher(context, r['signature'] as String)),
      ],
    );
  }

  Widget _gpuCell(BuildContext context, num? v) {
    final p = context.palette;
    if (v == null) return cellText(context, '—', color: p.textMuted);
    return cellText(context, '${v.toStringAsFixed(v >= 10 || v == 0 ? 0 : 1)}%',
        color: v == 0 ? p.textMuted : (v > 50 ? p.warningText : null));
  }

  // Only rows on screen are built, so only their icons are loaded.
  Widget _icon(BuildContext context, String path) {
    final image = _icons.iconFor(path);
    return SizedBox.square(
      dimension: 16,
      child: image == null
          ? Icon(Icons.memory, size: 14, color: context.palette.textMuted)
          : RawImage(image: image, width: 16, height: 16, filterQuality: FilterQuality.medium),
    );
  }

  Widget _publisher(BuildContext context, String s) {
    final p = context.palette;
    return switch (s) {
      'signed' => Tag('Signed', color: p.successText, background: p.successBg),
      'unsigned' => Tag('Unsigned', color: p.warningText, background: p.warningBg),
      // Signed as a whole package by the Store; the .exe itself carries no signature.
      'store' => Tag('Store app', color: p.successText, background: p.successBg),
      'pending' => cellText(context, 'Checking…', color: p.textMuted),
      _ => cellText(context, 'Can\'t check', color: p.textMuted),
    };
  }

  Widget _details(BuildContext context, Json r) {
    final started = fromFileTime(r['started'] as num?);
    final path = r['path'] as String? ?? '';
    Widget item(String label, String value) => Padding(
          padding: const EdgeInsets.only(right: 24, bottom: 4),
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, mainAxisSize: MainAxisSize.min, children: [
            LabelText(label),
            SelectableText(value, style: bodyStyle(context)),
          ]),
        );
    return Panel(
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        Row(children: [
          Expanded(child: Text(r['name'] as String, style: bodyStyle(context).copyWith(fontWeight: FontWeight.w500))),
          InkWell(
            onTap: () => setState(() => _selected = null),
            child: Icon(Icons.close, size: 16, color: context.palette.textSecondary),
          ),
        ]),
        const SizedBox(height: 6),
        Wrap(children: [
          item('Process ID', '${r['pid']}'),
          item('Parent', '${r['parent']}'),
          item('Started', started == null ? '—' : formatTime(started)),
          item('CPU', formatPercent(r['cpu_percent'] as num?, digits: 1)),
          for (final (i, label) in gpuLabels(_gpuNames()).indexed)
            item(label == 'GPU' ? 'GPU' : '$label GPU', formatPercent(_gpuOf(r, i), digits: 1)),
          item('RAM', formatBytes(r['ram_bytes'] as num?)),
        ]),
        item('Path', path.isEmpty ? 'not checked yet' : path),
        const ComesIn(9, what: 'Command line, open files, and ending a process'),
      ]),
    );
  }
}

/// Folders where an unsigned program is worth a warning: places downloads, email attachments and
/// installers' leftovers land, not where software is normally installed. Plenty of honest programs
/// are unsigned (open-source tools, our own app), so unsigned alone only gets the quiet tag.
bool riskyFolder(String path) {
  final p = path.toLowerCase().replaceAll('/', r'\');
  const risky = [r'\downloads\', r'\desktop\', r'\appdata\local\temp\', r'\windows\temp\',
      r'\appdata\roaming\', r'\users\public\', r'\$recycle.bin\'];
  return risky.any(p.contains);
}

/// Where to read a process's icon from. Windows won't tell a normal-user program where its own
/// processes (svchost, csrss...) live, but they are almost all in System32, so try there by name.
/// Only used for the picture: a wrong guess just shows no icon. Signatures always use the real path.
String iconPath(String path, String name) {
  if (path.isNotEmpty) return path;
  if (!name.toLowerCase().endsWith('.exe') || name.contains(r'\') || name.contains('/')) return '';
  final windows = Platform.environment['SystemRoot'] ?? r'C:\Windows';
  return '$windows\\System32\\$name';
}
