// The window's frame: sidebar, the page on screen, status bar. Pages from later batches show
// a "coming later" placeholder.

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import 'format.dart';
import 'pages/files.dart';
import 'pages/hardware.dart';
import 'pages/later_pages.dart';
import 'pages/overview.dart';
import 'pages/processes.dart';
import 'pages/settings.dart';
import 'pages/system_info.dart';
import 'service.dart';
import 'theme.dart';
import 'widgets.dart';

class PageInfo {
  const PageInfo(this.group, this.title, this.icon, {this.topics = const {}, this.batch, this.what, this.builder});
  final String group;
  final String title;
  final IconData icon;
  final Set<String> topics; // what this page subscribes to while on screen
  final int? batch; // for pages not built yet: the batch that builds them
  final String? what; // ... and what they will show
  final Widget Function(ServiceConnection)? builder;
}

// Same groups and order as the mock-up's sidebar; System info, Cleanup and Settings are from the
// UI plan (not drawn in the mock-up) and sit at the end of their groups.
final pages = <PageInfo>[
  PageInfo('Monitor', 'Overview', Icons.space_dashboard_outlined,
      topics: {'readings'}, builder: (s) => OverviewPage(service: s)),
  PageInfo('Monitor', 'Processes', Icons.list_alt_outlined,
      topics: {'processes'}, builder: (s) => ProcessesPage(service: s)),
  PageInfo('Monitor', 'Hardware', Icons.thermostat_outlined,
      topics: {'readings', 'hardware'}, builder: (s) => HardwarePage(service: s)),
  PageInfo('Monitor', 'Network', Icons.wifi, topics: {'readings'}, builder: (s) => NetworkPage(service: s)),
  PageInfo('Storage', 'Space', Icons.storage_outlined, topics: {'index'}, builder: (s) => SpacePage(service: s)),
  PageInfo('Storage', 'Search', Icons.search, topics: {'index'}, builder: (s) => SearchPage(service: s)),
  const PageInfo('Storage', 'Cleanup', Icons.cleaning_services_outlined, batch: 9,
      what: 'Safe-to-free space: temp files, old installers, duplicates. Everything goes to the Recycle Bin.'),
  PageInfo('System', 'Timeline', Icons.timeline, builder: (_) => const TimelinePage()),
  const PageInfo('System', 'Updates', Icons.refresh, batch: 7,
      what: 'Windows Update history and pending updates, app updates (winget) and driver versions.'),
  const PageInfo('System', 'Security', Icons.shield_outlined, batch: 7,
      what: 'Antivirus and firewall status, Secure Boot, TPM, device encryption, unsigned processes.'),
  const PageInfo('System', 'Diagnostics', Icons.monitor_heart_outlined, batch: 14,
      what: 'Windows\' own reports (battery, energy, Wi-Fi, SFC, memory test) explained in plain English.'),
  const PageInfo('System', 'Startup', Icons.rocket_launch_outlined, batch: 9,
      what: 'Startup apps, services and scheduled tasks, and what is new since last week.'),
  PageInfo('System', 'System info', Icons.info_outline, builder: (s) => SystemInfoPage(service: s)),
  const PageInfo('Tools', 'Developer', Icons.code, batch: 8,
      what: 'Ports, WSL distros, Docker containers, tool versions, PATH problems, Git repos with uncommitted work.'),
  PageInfo('Tools', 'Ask AI', Icons.smart_toy_outlined, builder: (_) => const AskAiPage()),
  PageInfo('Tools', 'Settings', Icons.settings_outlined, builder: (_) => const SettingsPage()),
];

class Shell extends StatefulWidget {
  const Shell({super.key, required this.service});
  final ServiceConnection service;

  @override
  State<Shell> createState() => _ShellState();
}

class _ShellState extends State<Shell> {
  int _page = 0;

  @override
  void initState() {
    super.initState();
    widget.service.showPageTopics(pages[_page].topics);
  }

  void _go(int i) {
    if (i < 0 || i >= pages.length || i == _page) return;
    setState(() => _page = i);
    widget.service.showPageTopics(pages[i].topics);
  }

  @override
  Widget build(BuildContext context) {
    final shortcuts = <ShortcutActivator, VoidCallback>{
      // Ctrl+1 … Ctrl+9 jump to the first nine pages (UI plan, section 8).
      for (var i = 0; i < 9; i++)
        SingleActivator(LogicalKeyboardKey(LogicalKeyboardKey.digit1.keyId + i), control: true): () => _go(i),
      const SingleActivator(LogicalKeyboardKey.f5): widget.service.refresh,
    };
    return CallbackShortcuts(
      bindings: shortcuts,
      child: Focus(
        autofocus: true,
        child: Scaffold(
          body: Column(
            children: [
              _TopBar(service: widget.service),
              Expanded(
                child: Row(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: [
                    _Sidebar(selected: _page, wide: MediaQuery.sizeOf(context).width >= 1100, onSelect: _go),
                    Expanded(
                      child: ListenableBuilder(
                        listenable: widget.service,
                        builder: (context, _) {
                          final page = pages[_page];
                          return KeyedSubtree(
                            key: ValueKey(page.title),
                            child: page.builder?.call(widget.service) ??
                                PageNotBuilt(title: page.title, batch: page.batch!, what: page.what ?? ''),
                          );
                        },
                      ),
                    ),
                  ],
                ),
              ),
              ListenableBuilder(listenable: widget.service, builder: (context, _) => StatusBar(service: widget.service)),
            ],
          ),
        ),
      ),
    );
  }
}

/// App name, the search/command box (works from batch 3), alerts bell.
class _TopBar extends StatelessWidget {
  const _TopBar({required this.service});
  final ServiceConnection service;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 8),
      decoration: BoxDecoration(
        color: p.chrome,
        border: Border(bottom: BorderSide(color: p.border, width: hairline)),
      ),
      child: Row(children: [
        Icon(Icons.tune, size: 18, color: p.text),
        const SizedBox(width: 10),
        Text('Panopticontrol', style: TextStyle(fontSize: 13, fontWeight: FontWeight.w500, color: p.text)),
        const SizedBox(width: 18),
        Expanded(
          child: Tooltip(
            message: 'Search and commands come in batch 3',
            child: Container(
              padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 5),
              decoration: BoxDecoration(color: p.field, borderRadius: BorderRadius.circular(context.palette.radius)),
              child: Row(children: [
                Icon(Icons.search, size: 14, color: p.textMuted),
                const SizedBox(width: 6),
                Expanded(
                  child: Text('Search files or type a command: port 3000, kill chrome, flush dns',
                      overflow: TextOverflow.ellipsis, style: TextStyle(fontSize: 12, color: p.textMuted)),
                ),
                Container(
                  padding: const EdgeInsets.symmetric(horizontal: 5),
                  decoration: BoxDecoration(
                    border: Border.all(color: p.border, width: hairline),
                    borderRadius: BorderRadius.circular(4),
                  ),
                  child: Text('Ctrl Space', style: TextStyle(fontSize: 11, color: p.textMuted)),
                ),
              ]),
            ),
          ),
        ),
        const SizedBox(width: 10),
        Tooltip(
          message: 'Refresh now (F5)',
          child: InkWell(
            borderRadius: BorderRadius.circular(context.palette.radius),
            onTap: service.refresh,
            child: Padding(
              padding: const EdgeInsets.all(3),
              child: Icon(Icons.refresh, size: 18, color: p.textSecondary, semanticLabel: 'Refresh'),
            ),
          ),
        ),
        const SizedBox(width: 8),
        Tooltip(
          message: 'No alerts (alerts come in batch 7)',
          child: Icon(Icons.notifications_none, size: 18, color: p.textSecondary),
        ),
        const SizedBox(width: 4),
      ]),
    );
  }
}

class _Sidebar extends StatelessWidget {
  const _Sidebar({required this.selected, required this.wide, required this.onSelect});
  final int selected;
  final bool wide;
  final ValueChanged<int> onSelect;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    final children = <Widget>[];
    String? group;
    for (var i = 0; i < pages.length; i++) {
      final page = pages[i];
      if (page.group != group) {
        group = page.group;
        children.add(wide
            ? Padding(
                padding: const EdgeInsets.fromLTRB(8, 10, 8, 4),
                child: Text(p.upperLabels ? group.toUpperCase() : group,
                    style: TextStyle(fontSize: TextSizes.group, color: p.textMuted, letterSpacing: p.labelSpacing)),
              )
            : Padding(padding: const EdgeInsets.symmetric(vertical: 6), child: Divider(color: p.border)));
      }
      final on = i == selected;
      final item = Material(
        color: on ? p.selected : Colors.transparent,
        borderRadius: BorderRadius.circular(context.palette.radius),
        child: InkWell(
          borderRadius: BorderRadius.circular(context.palette.radius),
          onTap: () => onSelect(i),
          child: Padding(
            padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 5),
            child: Row(
              mainAxisAlignment: wide ? MainAxisAlignment.start : MainAxisAlignment.center,
              children: [
                Icon(page.icon, size: 16, color: on ? p.selectedText : p.textSecondary),
                if (wide) ...[
                  const SizedBox(width: 8),
                  Expanded(
                    child: Text(page.title,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(fontSize: TextSizes.nav, color: on ? p.selectedText : p.textSecondary)),
                  ),
                ],
              ],
            ),
          ),
        ),
      );
      children.add(Padding(
        padding: const EdgeInsets.only(bottom: 1),
        child: wide ? item : Tooltip(message: page.title, child: item),
      ));
    }
    return Container(
      width: wide ? 160 : 52,
      decoration: BoxDecoration(
        color: p.chrome,
        border: Border(right: BorderSide(color: p.border, width: hairline)),
      ),
      child: ListView(padding: const EdgeInsets.fromLTRB(6, 4, 6, 8), children: children),
    );
  }
}

class StatusBar extends StatelessWidget {
  const StatusBar({super.key, required this.service});
  final ServiceConnection service;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    final style = TextStyle(fontSize: TextSizes.status, color: p.textSecondary, fontFeatures: tabular);
    final s = service.status;
    final (icon, color, text) = switch (service.state) {
      LinkState.connected => (Icons.check_circle_outline, p.successText, 'Service running'),
      LinkState.connecting => (Icons.sync, p.textMuted, service.message),
      LinkState.disconnected => (Icons.error_outline, p.dangerText, service.message),
    };
    final window = service.windowMemoryBytes;
    final parts = <String>[
      if (service.state == LinkState.connected && s != null)
        'This app: service ${formatBytes(s['private_bytes'] as num?)}'
            '${window == null ? '' : ', window ${formatBytes(window)}'}'
            ' · ${formatPercent(s['cpu_percent'] as num?, digits: 1)} CPU',
      _indexText(service.fileIndex),
    ];
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 5),
      decoration: BoxDecoration(
        color: p.chrome,
        border: Border(top: BorderSide(color: p.border, width: hairline)),
      ),
      child: Row(
        children: [
          Expanded(
            child: Row(children: [
              Icon(icon, size: 13, color: color),
              const SizedBox(width: 5),
              Flexible(child: Text(text, style: style, overflow: TextOverflow.ellipsis)),
              for (final part in parts) ...[
                const SizedBox(width: 14),
                Flexible(child: Text(part, style: style, overflow: TextOverflow.ellipsis)),
              ],
            ]),
          ),
          const SizedBox(width: 14),
          Text('Local only', style: style),
        ],
      ),
    );
  }
}

/// "Index: 1,284,311 files" style text for the status bar.
String _indexText(Map<String, dynamic>? ix) {
  final state = ix?['state'] as String?;
  if (state == 'scanning') {
    final total = (ix?['records_total'] as num?) ?? 0;
    final done = (ix?['records_done'] as num?) ?? 0;
    return 'Index: building${total == 0 ? '' : ' ${(100 * done / total).toStringAsFixed(0)}%'}';
  }
  if (state == 'ready') {
    final files = ((ix?['files'] as num?) ?? 0).toInt();
    final text = files >= 1000000 ? '${(files / 1e6).toStringAsFixed(2)} million' : '$files';
    return 'Index: $text files, ${formatBytes(ix?['memory_bytes'] as num?)}';
  }
  if (state == 'failed') return 'Index: failed';
  return 'Index: not built';
}
