// Processes, as in the mock-up: filter box with "N shown · M total", a table with
// Name / CPU / RAM / Disk / Network / Publisher, and a warning card for unsigned programs.
// Also from the UI plan: tree view and a details card. View only; actions come in batch 9.
// The table is virtualised (fixed row height): only the rows on screen are built.

import 'package:flutter/material.dart';

import '../format.dart';
import '../process_icons.dart';
import '../service.dart';
import '../theme.dart';
import '../widgets.dart';

enum _Sort { tree, name, cpu, memory, publisher }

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

  // Column shares from the mock-up: 34% / 12% / 15% / 13% / 13% / 13%.
  static const _flex = [34, 12, 15, 13, 13, 13];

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
    if (saved is (_Sort, bool)) {
      _sort = saved.$1;
      _descending = saved.$2;
    }
  }

  void _setSort(_Sort sort, bool descending) {
    setState(() {
      _sort = sort;
      _descending = descending;
    });
    PageStorage.maybeOf(context)?.writeState(context, (sort, descending), identifier: _sortKey);
  }

  void _sortBy(_Sort s) => _sort == s ? _setSort(s, !_descending) : _setSort(s, s != _Sort.name);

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
          _Sort.memory => ((a['ram_bytes'] as num?) ?? -1).compareTo((b['ram_bytes'] as num?) ?? -1),
          _Sort.publisher => (a['signature'] as String).compareTo(b['signature'] as String),
          _Sort.tree => 0,
        };
    rows.sort((a, b) => _descending ? cmp(b, a) : cmp(a, b));
    return rows;
  }

  bool? _sorted(_Sort s) => _sort == s ? _descending : null;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    if (!widget.service.offers('processes')) {
      return const PageNotBuilt(title: 'The process list', batch: 2, what: 'This service version does not offer it.');
    }
    final all = _all();
    final rows = _rows(all);
    Json? selected;
    for (final r in all) {
      if ((r['pid'], r['started']) == _selected) selected = r;
    }
    final unsigned = all.where((r) => r['signature'] == 'unsigned').toList();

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
          TableColumn('RAM', _flex[2], onTap: () => _sortBy(_Sort.memory), sorted: _sorted(_Sort.memory)),
          TableColumn('Disk', _flex[3]),
          TableColumn('Network', _flex[4]),
          TableColumn('Publisher', _flex[5], onTap: () => _sortBy(_Sort.publisher), sorted: _sorted(_Sort.publisher)),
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
        ],
      ]),
    );
  }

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
            _icon(context, r['path'] as String? ?? ''),
            const SizedBox(width: 6),
            Expanded(child: cellText(context, r['name'] as String)),
          ]),
        ),
        cellText(context, cpu == null ? '—' : '${cpu.toStringAsFixed(1)}%',
            color: (cpu ?? 0) > 10 ? p.warningText : null),
        cellText(context, formatBytes(r['ram_bytes'] as num?)),
        cellText(context, '—', color: p.textMuted),
        cellText(context, '—', color: p.textMuted),
        Align(alignment: Alignment.centerLeft, child: _publisher(context, r['signature'] as String)),
      ],
    );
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
            Text(label, style: labelStyle(context)),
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
          item('RAM', formatBytes(r['ram_bytes'] as num?)),
        ]),
        item('Path', path.isEmpty ? 'not checked yet' : path),
        const ComesIn(9, what: 'Command line, open files, and ending a process'),
      ]),
    );
  }
}
