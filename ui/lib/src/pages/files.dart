// Search and Space (batch 3): both read the C: file list the service builds from the drive's
// file table. The window only asks questions; the list itself stays in the service.

import 'package:flutter/material.dart';

import '../format.dart';
import '../service.dart';
import '../theme.dart';
import '../widgets.dart';
import 'space_history.dart';

const _pagePadding = EdgeInsets.fromLTRB(14, 12, 14, 14);

String _count(num n) {
  final s = n.toInt().toString();
  final out = StringBuffer();
  for (var i = 0; i < s.length; i++) {
    if (i > 0 && (s.length - i) % 3 == 0) out.write(',');
    out.write(s[i]);
  }
  return out.toString();
}

String _date(num? unixSeconds) {
  if (unixSeconds == null || unixSeconds == 0) return '—';
  final t = DateTime.fromMillisecondsSinceEpoch(unixSeconds.toInt() * 1000);
  return formatTime(t).substring(0, 16);
}

String _folderOf(String path) {
  final cut = path.lastIndexOf('\\');
  if (cut <= 0) return path;
  return cut == 2 ? path.substring(0, 3) : path.substring(0, cut); // keep "C:\"
}

Widget _entryIcon(BuildContext context, bool folder) => Icon(
      folder ? Icons.folder_outlined : Icons.description_outlined,
      size: 16,
      color: context.palette.textSecondary,
      semanticLabel: folder ? 'Folder' : 'File',
    );

/// The file list's state, with Build / Cancel / Rebuild. Shown at the top of Search and Space.
class IndexBar extends StatelessWidget {
  const IndexBar({super.key, required this.service});
  final ServiceConnection service;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    final ix = service.fileIndex;
    final offered = service.offeredMethods.contains('index_start');
    final state = ix?['state'] as String? ?? 'empty';
    final elevated = ix?['elevated'] == true;

    Widget button(String label, String method) => ChipButton(
          label: label,
          selected: false,
          onTap: () => service.request(method).then((_) {}, onError: (_) {}),
        );

    final List<Widget> line;
    if (!offered) {
      line = [Expanded(child: Text('This service is too old to build the file list. Restart it from the new build.', style: smallStyle(context)))];
    } else if (state == 'scanning') {
      final done = (ix?['records_done'] as num?) ?? 0;
      final total = (ix?['records_total'] as num?) ?? 0;
      line = [
        Expanded(
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            Text('Reading the C: file table… ${_count(done)} of ${_count(total)} records', style: bodyStyle(context)),
            const SizedBox(height: 4),
            UsageBar(fraction: total == 0 ? 0 : done / total, color: p.accent),
          ]),
        ),
        const SizedBox(width: 12),
        button('Cancel', 'index_cancel'),
      ];
    } else if (state == 'ready') {
      final memory = ix?['memory_bytes'] as num?;
      final live = ix?['live'] as Map?;
      final liveText = live == null
          ? ''
          : live['active'] == true
              ? ' · live updates on${(live['changes'] as num? ?? 0) > 0 ? ' (${_count(live['changes'] as num)} changes)' : ''}'
              : ' · live updates off';
      line = [
        Icon(Icons.check_circle_outline, size: 16, color: p.success),
        const SizedBox(width: 6),
        Expanded(
          child: Text(
            '${_count((ix?['files'] as num?) ?? 0)} files on C: · built ${_date(ix?['finished_at'] as num?)} '
            'in ${((ix?['seconds'] as num?) ?? 0).toStringAsFixed(1)} s · ${formatBytes(memory)} of memory$liveText',
            style: bodyStyle(context),
          ),
        ),
        if (live?['error'] != null)
          Padding(
            padding: const EdgeInsets.only(right: 8),
            child: Tooltip(
              message: live!['error'] as String,
              child: Icon(Icons.info_outline, size: 16, color: p.warningText),
            ),
          ),
        button('Rebuild', 'index_start'),
      ];
    } else {
      final error = ix?['error'] as String?;
      line = [
        Expanded(
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            Text(
              switch (state) {
                'failed' => 'Building the file list failed.',
                'cancelled' => 'Building the file list was cancelled.',
                _ => "The C: file list hasn't been built yet.",
              },
              style: bodyStyle(context).copyWith(fontWeight: FontWeight.w500),
            ),
            if (error != null) Text(error, style: smallStyle(context, color: p.dangerText)),
            Text(
              elevated
                  ? 'It reads the drive\'s file table directly (read-only) and keeps the list in memory.'
                  : 'It reads the drive\'s file table directly (read-only), which Windows only allows '
                      'when the service runs as administrator.',
              style: smallStyle(context),
            ),
          ]),
        ),
        const SizedBox(width: 12),
        button(state == 'empty' ? 'Build file list' : 'Try again', 'index_start'),
      ];
    }
    return Panel(child: Row(children: line));
  }
}

// ---------------------------------------------------------------- Search

class SearchPage extends StatefulWidget {
  const SearchPage({super.key, required this.service});
  final ServiceConnection service;

  @override
  State<SearchPage> createState() => _SearchPageState();
}

class _SearchPageState extends State<SearchPage> {
  static const pageSize = 200;
  final _text = TextEditingController();
  final _inside = TextEditingController();
  final _extension = TextEditingController();
  String _kind = 'both';
  int _minSize = 0;
  int _days = 0;
  String _sort = 'name';
  bool _descending = false;

  int _asked = 0; // ignore answers to older questions
  List<Map> _items = [];
  int _total = 0;
  double? _tookMs;
  String? _error;
  bool _loading = false;
  bool _submitted = false;
  List<Map> _saved = []; // saved searches (batch 4)
  String? _savedName; // the saved search last loaded, until a filter changes

  static const _sizes = {0: 'Any size', 1 << 20: '> 1 MB', 100 << 20: '> 100 MB', 1 << 30: '> 1 GB'};
  static const _ages = {0: 'Any time', 1: 'Today', 7: '7 days', 30: '30 days', 365: 'This year'};

  @override
  void initState() {
    super.initState();
    widget.service.loadIndexStatus();
    widget.service.addListener(_onService);
    _loadSaved();
  }

  bool get _canSave => widget.service.offeredMethods.contains('search_save');

  Future<void> _loadSaved() async {
    if (!widget.service.offeredMethods.contains('saved_searches')) return;
    try {
      final r = await widget.service.request('saved_searches');
      if (mounted) setState(() => _saved = List<Map>.from(r['items'] as List));
    } catch (_) {}
  }

  Json _currentQuery() => {
        'text': _text.text.trim(),
        'inside': _inside.text.trim(),
        'extension': _extension.text.trim(),
        'kind': _kind,
        'min_size': _minSize,
        'days': _days,
      };

  void _useSaved(Map s) {
    final q = (s['query'] as Map?) ?? const {};
    setState(() {
      _text.text = (q['text'] as String?) ?? '';
      _inside.text = (q['inside'] as String?) ?? '';
      _extension.text = (q['extension'] as String?) ?? '';
      _kind = (q['kind'] as String?) ?? 'both';
      _minSize = (q['min_size'] as num?)?.toInt() ?? 0;
      _days = (q['days'] as num?)?.toInt() ?? 0;
      _clearResults();
      _savedName = s['name'] as String;
    });
    _search();
  }

  Future<void> _saveCurrent() async {
    final chosen = await showDialog<String>(
      context: context,
      builder: (context) => _NameDialog(initial: _text.text.trim()),
    );
    if (chosen == null || chosen.trim().isEmpty) return;
    try {
      await widget.service.request('search_save', params: {'name': chosen.trim(), 'query': _currentQuery()});
      _savedName = chosen.trim();
      await _loadSaved();
    } catch (_) {}
  }

  Future<void> _deleteSaved(String name) async {
    try {
      await widget.service.request('search_delete', params: {'name': name});
      _savedName = null;
      await _loadSaved();
    } catch (_) {}
  }

  @override
  void dispose() {
    widget.service.removeListener(_onService);
    _text.dispose();
    _inside.dispose();
    _extension.dispose();
    super.dispose();
  }

  void _onService() {
    if (_submitted && widget.service.fileIndex?['state'] != 'ready') setState(_clearResults);
  }

  void _clearResults() {
    ++_asked;
    _savedName = null;
    _submitted = false;
    _loading = false;
    _items = [];
    _total = 0;
    _tookMs = null;
    _error = null;
  }

  bool get _hasFilters => _text.text.trim().isNotEmpty || _inside.text.trim().isNotEmpty ||
      _extension.text.trim().isNotEmpty || _kind != 'both' || _minSize > 0 || _days > 0;

  Future<void> _search({bool more = false}) async {
    if (widget.service.fileIndex?['state'] != 'ready' || !_hasFilters || (more && _loading)) return;
    final id = ++_asked;
    setState(() {
      _submitted = true;
      _loading = true;
      _error = null;
    });
    final params = <String, Object?>{
      'text': _text.text.trim(),
      'kind': _kind,
      'sort': _sort,
      'descending': _descending,
      'limit': pageSize,
      'offset': more ? _items.length : 0,
      if (_inside.text.trim().isNotEmpty) 'inside': _inside.text.trim(),
      if (_extension.text.trim().isNotEmpty) 'extension': _extension.text.trim(),
      if (_minSize > 0) 'min_size': _minSize,
      if (_days > 0)
        'after': DateTime.now().subtract(Duration(days: _days)).millisecondsSinceEpoch ~/ 1000,
    };
    try {
      final r = await widget.service.request('search', params: params);
      if (!mounted || id != _asked) return;
      setState(() {
        final page = List<Map>.from(r['items'] as List);
        _items = more ? [..._items, ...page] : page;
        _total = (r['total'] as num).toInt();
        _tookMs = (r['took_ms'] as num?)?.toDouble();
        _error = null;
        _loading = false;
      });
    } catch (e) {
      if (!mounted || id != _asked) return;
      setState(() {
        _error = e is StateError ? e.message : 'The service did not answer.';
        _loading = false;
      });
    }
  }

  void _sortBy(String column) {
    setState(() {
      if (_sort == column) {
        _descending = !_descending;
      } else {
        _sort = column;
        _descending = column != 'name'; // biggest / newest first
      }
    });
    if (_submitted) _search();
  }

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    final ready = widget.service.fileIndex?['state'] == 'ready';
    const flex = [6, 7, 2, 3];
    bool? sorted(String c) => _sort == c ? _descending : null;
    Widget field(TextEditingController controller, String hint, {IconData? icon}) => FieldBox(
          controller: controller,
          hint: hint,
          icon: icon,
          onChanged: (_) => setState(_clearResults),
          onSubmitted: (_) => _search(),
        );

    return Padding(
      padding: _pagePadding,
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        IndexBar(service: widget.service),
        const SizedBox(height: 10),
        Row(children: [
          Expanded(
            flex: 3,
            child: field(_text, 'Search file and folder names', icon: Icons.search),
          ),
          const SizedBox(width: 8),
          Expanded(
            flex: 2,
            child: field(_inside, r'Inside folder, e.g. C:\Users', icon: Icons.folder_outlined),
          ),
          const SizedBox(width: 8),
          SizedBox(width: 110, child: field(_extension, 'Type, e.g. pdf')),
          const SizedBox(width: 8),
          SizedBox(
            height: 30,
            child: FilledButton(
              onPressed: ready && _hasFilters && !_loading ? _search : null,
              style: FilledButton.styleFrom(
                backgroundColor: p.accentBg,
                foregroundColor: p.accentText,
                side: BorderSide(color: p.accent),
                shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(p.radius)),
                textStyle: TextStyle(fontFamily: p.font, fontSize: 12, fontWeight: FontWeight.w600),
              ),
              child: const Text('Search'),
            ),
          ),
        ]),
        const SizedBox(height: 8),
        Wrap(spacing: 6, runSpacing: 6, children: [
          for (final k in const {'both': 'Files and folders', 'files': 'Files', 'folders': 'Folders'}.entries)
            ChipButton(label: k.value, selected: _kind == k.key, onTap: () => setState(() { _kind = k.key; _clearResults(); })),
          const SizedBox(width: 8),
          for (final s in _sizes.entries)
            ChipButton(label: s.value, selected: _minSize == s.key, onTap: () => setState(() { _minSize = s.key; _clearResults(); })),
          const SizedBox(width: 8),
          for (final a in _ages.entries)
            ChipButton(label: a.value, selected: _days == a.key, onTap: () => setState(() { _days = a.key; _clearResults(); })),
        ]),
        if (_canSave) ...[
          const SizedBox(height: 6),
          Wrap(spacing: 6, runSpacing: 6, crossAxisAlignment: WrapCrossAlignment.center, children: [
            Text('Saved:', style: smallStyle(context)),
            for (final s in _saved)
              ChipButton(label: s['name'] as String, selected: _savedName == s['name'], onTap: () => _useSaved(s)),
            if (_savedName != null)
              ChipButton(label: 'Delete "$_savedName"', selected: false, onTap: () => _deleteSaved(_savedName!))
            else if (_hasFilters)
              ChipButton(label: 'Save this search', selected: false, onTap: _saveCurrent),
            if (_saved.isEmpty && !_hasFilters) Text('none yet', style: smallStyle(context, color: p.textMuted)),
          ]),
        ],
        const SizedBox(height: 8),
        Text(
          !ready
              ? 'Search works once the file list is built.'
              : !_submitted ? 'Enter a name or choose a filter, then select Search.'
              : _loading && _items.isEmpty ? 'Searching…'
              : _error ?? '${_count(_total)} ${_total == 1 ? 'match' : 'matches'}'
                  '${_tookMs == null ? '' : ' · ${_tookMs!.toStringAsFixed(0)} ms'}'
                  '${_total > _items.length ? ' · showing ${_count(_items.length)}' : ''}',
          style: smallStyle(context, color: _error != null ? p.dangerText : null),
        ),
        const SizedBox(height: 4),
        TableHeader([
          TableColumn('Name', flex[0], onTap: () => _sortBy('name'), sorted: sorted('name')),
          TableColumn('Folder', flex[1]),
          TableColumn('Size', flex[2], onTap: () => _sortBy('size'), sorted: sorted('size')),
          TableColumn('Modified', flex[3], onTap: () => _sortBy('modified'), sorted: sorted('modified')),
        ]),
        Expanded(
          child: ListView.builder(
            itemCount: _items.length + (_total > _items.length ? 1 : 0),
            itemBuilder: (context, i) {
              if (i == _items.length) {
                return Padding(
                  padding: const EdgeInsets.all(8),
                  child: Center(
                    child: ChipButton(label: _loading ? 'Loading…' : 'Show more', selected: false, onTap: () => _search(more: true)),
                  ),
                );
              }
              final it = _items[i];
              final dir = it['dir'] == true;
              return TableRowView(flex: flex, cells: [
                Row(children: [
                  _entryIcon(context, dir),
                  const SizedBox(width: 6),
                  Expanded(child: cellText(context, it['name'] as String)),
                ]),
                cellText(context, _folderOf(it['path'] as String), color: p.textSecondary),
                cellText(context, formatBytes(it['size'] as num)),
                cellText(context, _date(it['modified'] as num?), color: p.textSecondary),
              ]);
            },
          ),
        ),
      ]),
    );
  }
}

// ---------------------------------------------------------------- Space

class SpacePage extends StatefulWidget {
  const SpacePage({super.key, required this.service});
  final ServiceConnection service;

  @override
  State<SpacePage> createState() => _SpacePageState();
}

class _SpaceFolder {
  _SpaceFolder(Json reply)
      : header = reply['folder'] as Json,
        children = List<Map>.from(reply['items'] as List);

  final Json header;
  final List<Map> children;
  List<Map>? biggest;
  List<Map>? types;
}

class _SpacePageState extends State<SpacePage> {
  static const _root = 'C:\\';
  static const _cacheLimit = 8;
  final _recent = <String, _SpaceFolder>{};
  final _summaryErrors = <String>{};
  String _path = _root;
  _SpaceFolder? _folder;
  String? _error;
  String? _lastState;
  Object? _lastBuilt;
  int _asked = 0;

  @override
  void initState() {
    super.initState();
    widget.service.loadIndexStatus();
    widget.service.addListener(_onService);
    _onService();
  }

  @override
  void dispose() {
    widget.service.removeListener(_onService);
    super.dispose();
  }

  void _onService() {
    final ix = widget.service.fileIndex;
    final state = ix?['state'] as String?;
    final built = ix?['finished_at'];
    if (state != _lastState || built != _lastBuilt) {
      _lastState = state;
      _lastBuilt = built;
      _recent.clear();
      if (state == 'ready') {
        _open(_path);
      } else {
        ++_asked;
        setState(() {
          _folder = null;
          _error = null;
        });
      }
    }
  }

  Future<void> _open(String path) async {
    final id = ++_asked;
    final cached = _recent.remove(path);
    setState(() {
      _path = path;
      _folder = cached;
      _error = null;
      _summaryErrors.clear();
    });

    final _SpaceFolder folder;
    try {
      folder = cached ?? _SpaceFolder(await widget.service.request('folder', params: {'path': path}));
    } catch (e) {
      if (!mounted || id != _asked) return;
      if (path != _root) {
        _open(_root); // the folder may be gone after a rebuild
        return;
      }
      setState(() => _error = e is StateError ? e.message : 'The service did not answer.');
      return;
    }
    if (!mounted || id != _asked) return;
    _recent[path] = folder;
    if (_recent.length > _cacheLimit) _recent.remove(_recent.keys.first);
    if (cached == null) setState(() => _folder = folder);

    // Only send one slow summary at a time. A new folder can skip the second
    // request instead of leaving both requests queued on the pipe.
    if (folder.biggest == null) {
      await _loadSummary(id, 'biggest', {'path': path, 'limit': 15}, 'items', (items) => folder.biggest = items);
    }
    if (!mounted || id != _asked) return;
    if (folder.types == null) {
      await _loadSummary(id, 'types', {'path': path}, 'categories', (types) => folder.types = types);
    }
  }

  Future<void> _loadSummary(int id, String method, Json params, String key, void Function(List<Map>) save) async {
    try {
      final reply = await widget.service.request(method, params: params);
      if (!mounted || id != _asked) return;
      setState(() => save(List<Map>.from(reply[key] as List)));
    } catch (_) {
      if (!mounted || id != _asked) return;
      setState(() => _summaryErrors.add(method));
    }
  }

  String _join(String folder, String name) => folder.endsWith('\\') ? '$folder$name' : '$folder\\$name';

  Widget _breadcrumbs(BuildContext context) {
    final p = context.palette;
    final parts = _path.split('\\').where((s) => s.isNotEmpty).toList();
    final crumbs = <Widget>[];
    var sofar = '';
    for (var i = 0; i < parts.length; i++) {
      sofar = i == 0 ? '${parts[0]}\\' : _join(sofar, parts[i]);
      final target = sofar;
      if (i > 0) crumbs.add(Icon(Icons.chevron_right, size: 14, color: p.textMuted));
      crumbs.add(InkWell(
        onTap: () => _open(target),
        child: Padding(
          padding: const EdgeInsets.symmetric(horizontal: 4, vertical: 2),
          child: Text(parts[i], style: bodyStyle(context).copyWith(
              fontWeight: i == parts.length - 1 ? FontWeight.w500 : FontWeight.w400,
              color: i == parts.length - 1 ? p.text : p.accentText)),
        ),
      ));
    }
    return Wrap(crossAxisAlignment: WrapCrossAlignment.center, children: crumbs);
  }

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    final ready = widget.service.fileIndex?['state'] == 'ready';
    final folder = _folder?.header;
    final items = _folder?.children ?? const [];
    final typeRows = _folder?.types;
    final biggestRows = _folder?.biggest;
    final total = ((folder?['allocated'] as num?) ?? 0).toDouble();
    const flex = [7, 5, 2, 2, 2];

    final contents = Panel(
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        Row(children: [
          Expanded(child: _breadcrumbs(context)),
          if (folder != null)
            Text('${formatBytes(folder['allocated'] as num)} on disk · ${_count((folder['files'] as num?) ?? 0)} files',
                style: smallStyle(context)),
        ]),
        const SizedBox(height: 6),
        TableHeader([
          TableColumn('Name', flex[0]),
          TableColumn('Share of this folder', flex[1]),
          TableColumn('On disk', flex[2]),
          TableColumn('Size', flex[3]),
          TableColumn('Files', flex[4]),
        ]),
        for (final it in items)
          TableRowView(
            flex: flex,
            onTap: it['dir'] == true ? () => _open(_join(_path, it['name'] as String)) : null,
            cells: [
              Row(children: [
                _entryIcon(context, it['dir'] == true),
                const SizedBox(width: 6),
                Expanded(child: cellText(context, it['name'] as String)),
              ]),
              Padding(
                padding: const EdgeInsets.only(top: 4, right: 8),
                child: UsageBar(fraction: total == 0 ? 0 : (it['allocated'] as num) / total, color: p.accent),
              ),
              cellText(context, formatBytes(it['allocated'] as num)),
              cellText(context, formatBytes(it['size'] as num), color: p.textSecondary),
              cellText(context, it['dir'] == true ? _count((it['files'] as num?) ?? 0) : '', color: p.textSecondary),
            ],
          ),
        if (folder == null && _error == null) const EmptyRow('Loading folder…'),
        if (folder != null && items.isEmpty) const EmptyRow('This folder is empty.'),
      ]),
    );

    final maxType = typeRows == null || typeRows.isEmpty
        ? 1.0 : (typeRows.first['allocated'] as num).toDouble().clamp(1, double.infinity);
    final types = Panel(
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        const CardHeader('Space by type'),
        const SizedBox(height: 4),
        if (typeRows == null)
          EmptyRow(_summaryErrors.contains('types') ? 'Could not load file types.' : 'Loading file types…'),
        for (final t in (typeRows ?? const []).take(10))
          Padding(
            padding: const EdgeInsets.symmetric(vertical: 3),
            child: Row(children: [
              SizedBox(width: 92, child: cellText(context, t['key'] as String)),
              Expanded(child: UsageBar(fraction: (t['allocated'] as num) / maxType, color: p.accent)),
              const SizedBox(width: 8),
              SizedBox(width: 64, child: Text(formatBytes(t['allocated'] as num), textAlign: TextAlign.right, style: smallStyle(context))),
            ]),
          ),
      ]),
    );

    final biggest = Panel(
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        const CardHeader('Biggest files here'),
        const SizedBox(height: 4),
        for (final f in biggestRows ?? const [])
          Tooltip(
            message: f['path'] as String,
            child: Padding(
              padding: const EdgeInsets.symmetric(vertical: 3),
              child: Row(children: [
                Expanded(child: cellText(context, f['name'] as String)),
                Text(formatBytes(f['allocated'] as num), style: smallStyle(context)),
              ]),
            ),
          ),
        if (biggestRows == null)
          EmptyRow(_summaryErrors.contains('biggest') ? 'Could not load biggest files.' : 'Loading biggest files…')
        else if (biggestRows.isEmpty) const EmptyRow('No files.'),
      ]),
    );

    return ListView(padding: _pagePadding, children: [
      IndexBar(service: widget.service),
      const SizedBox(height: 8),
      if (_error != null) Text(_error!, style: smallStyle(context, color: p.dangerText)),
      if (ready)
        Row(crossAxisAlignment: CrossAxisAlignment.start, children: [
          Expanded(flex: 3, child: contents),
          const SizedBox(width: 8),
          Expanded(flex: 2, child: folder == null ? const SizedBox.shrink()
              : Column(children: [types, const SizedBox(height: 8), biggest])),
        ]),
      const SizedBox(height: 10),
      if (ready && SpaceHistorySection.offered(widget.service))
        SpaceHistorySection(service: widget.service, path: _path, onOpen: _open)
      else if (!SpaceHistorySection.offered(widget.service))
        const ComesIn(4, what: 'Space history: growth over time, top growing folders and biggest new files'),
    ]);
  }
}

/// Asks for a saved search's name. Owns its text controller, so it is disposed only after the
/// dialog has finished closing.
class _NameDialog extends StatefulWidget {
  const _NameDialog({required this.initial});
  final String initial;

  @override
  State<_NameDialog> createState() => _NameDialogState();
}

class _NameDialogState extends State<_NameDialog> {
  late final _name = TextEditingController(text: widget.initial);

  @override
  void dispose() {
    _name.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) => AlertDialog(
        title: const Text('Save this search'),
        content: TextField(
          controller: _name,
          autofocus: true,
          maxLength: 100,
          decoration: const InputDecoration(hintText: 'Name'),
          onSubmitted: (v) => Navigator.pop(context, v),
        ),
        actions: [
          TextButton(onPressed: () => Navigator.pop(context), child: const Text('Cancel')),
          TextButton(onPressed: () => Navigator.pop(context, _name.text), child: const Text('Save')),
        ],
      );
}
