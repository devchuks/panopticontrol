// Shared pieces used on every page (UI plan, section 5), drawn to match docs/mockup-v2.html.
// Deliberately plain widgets instead of Material's Card/ListTile/Chip, which bring their own look.

import 'package:flutter/material.dart';

import 'theme.dart';

/// Same-width digits, so numbers in columns and cards don't jump as they change.
const tabular = [FontFeature.tabularFigures()];

TextStyle labelStyle(BuildContext c) => TextStyle(
    fontSize: TextSizes.label,
    color: c.palette.textSecondary,
    letterSpacing: c.palette.labelSpacing,
    fontFeatures: tabular);
TextStyle bigStyle(BuildContext c, {Color? color}) => TextStyle(
    fontSize: c.palette.bigSize,
    fontWeight: c.palette.bigWeight,
    color: color ?? c.palette.text,
    fontFeatures: tabular);

/// A card or field label. Some themes show labels in capitals.
class LabelText extends StatelessWidget {
  const LabelText(this.text, {super.key, this.maxLines, this.overflow});
  final String text;
  final int? maxLines;
  final TextOverflow? overflow;

  @override
  Widget build(BuildContext context) => Text(context.palette.upperLabels ? text.toUpperCase() : text,
      maxLines: maxLines, overflow: overflow, style: labelStyle(context));
}
TextStyle smallStyle(BuildContext c, {Color? color}) =>
    TextStyle(fontSize: TextSizes.small, color: color ?? c.palette.textSecondary, fontFeatures: tabular);
TextStyle bodyStyle(BuildContext c) => TextStyle(fontSize: 13, color: c.palette.text);

/// White panel with a hairline border (the mock-up's `.cp-card`).
class Panel extends StatelessWidget {
  const Panel({super.key, required this.child, this.padding = const EdgeInsets.fromLTRB(12, 10, 12, 10)});
  final Widget child;
  final EdgeInsetsGeometry padding;

  @override
  Widget build(BuildContext context) => Container(
        padding: padding,
        decoration: BoxDecoration(
          color: context.palette.surface2,
          borderRadius: BorderRadius.circular(context.palette.radius),
          border: Border.all(color: context.palette.border, width: hairline),
        ),
        child: child,
      );
}

/// A small line chart of recent values with a light fill under it. Gaps (null) break the line.
/// Redraws in place, no animation.
class Sparkline extends StatelessWidget {
  const Sparkline(this.values, {super.key, this.maxValue, this.height = 30, this.color, this.fill});
  final List<double?> values;
  final double? maxValue; // fixed top (e.g. 100 for percentages); otherwise 1.15 × the largest value
  final double height;
  final Color? color;
  final Color? fill;

  @override
  Widget build(BuildContext context) => SizedBox(
        height: height,
        width: double.infinity,
        child: CustomPaint(
          painter: _SparklinePainter(
              List.of(values), maxValue, color ?? context.palette.accent, fill ?? context.palette.accentBg),
        ),
      );
}

class _SparklinePainter extends CustomPainter {
  _SparklinePainter(this.values, this.maxValue, this.color, this.fill);
  final List<double?> values;
  final double? maxValue;
  final Color color;
  final Color fill;

  @override
  void paint(Canvas canvas, Size size) {
    final present = values.whereType<double>();
    if (values.length < 2 || present.isEmpty) return;
    var top = maxValue ?? present.reduce((a, b) => a > b ? a : b) * 1.15;
    if (top <= 0) top = 1;
    final step = size.width / (values.length - 1);
    Offset at(int i) => Offset(i * step, size.height - (values[i]!.clamp(0, top) / top) * size.height);

    // Each unbroken run of values becomes one line plus the area under it.
    final line = Path();
    final area = Path();
    var runStart = -1;
    void closeRun(int end) {
      if (runStart < 0) return;
      area
        ..lineTo(at(end).dx, size.height)
        ..lineTo(at(runStart).dx, size.height)
        ..close();
      runStart = -1;
    }

    for (var i = 0; i < values.length; i++) {
      if (values[i] == null) {
        closeRun(i - 1);
        continue;
      }
      final p = at(i);
      if (runStart < 0) {
        runStart = i;
        line.moveTo(p.dx, p.dy);
        area.moveTo(p.dx, p.dy);
      } else {
        line.lineTo(p.dx, p.dy);
        area.lineTo(p.dx, p.dy);
      }
    }
    closeRun(values.length - 1);
    canvas.drawPath(area, Paint()..color = fill);
    canvas.drawPath(
        line,
        Paint()
          ..color = color
          ..strokeWidth = 1.5
          ..style = PaintingStyle.stroke
          ..strokeJoin = StrokeJoin.round);
  }

  @override
  bool shouldRepaint(_SparklinePainter old) => true; // cheap: ≤ 60 points, redrawn every 5 s
}

/// Label, big number, a line under it, optional sparkline (the mock-up's `metric()`).
class MetricCard extends StatelessWidget {
  const MetricCard(
      {super.key, required this.label, required this.value, this.detail, this.chart, this.valueColor, this.note, this.valueWidget});
  final String label;
  final String value;
  final Widget? note;
  final Widget? valueWidget; // instead of `value`, e.g. NotYet()
  final String? detail;
  final Widget? chart;
  final Color? valueColor;

  @override
  Widget build(BuildContext context) => Panel(
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            LabelText(label, maxLines: 1, overflow: TextOverflow.ellipsis),
            const SizedBox(height: 2),
            valueWidget ??
                Text(value, maxLines: 1, overflow: TextOverflow.ellipsis, style: bigStyle(context, color: valueColor)),
            Text(detail ?? '', maxLines: 1, overflow: TextOverflow.ellipsis, style: smallStyle(context)),
            if (chart != null) ...[const SizedBox(height: 6), chart!],
            if (note != null) ...[const SizedBox(height: 2), note!],
          ],
        ),
      );
}

/// Thin horizontal bar (disk, battery, data cap).
class UsageBar extends StatelessWidget {
  const UsageBar({super.key, required this.fraction, required this.color});
  final double fraction;
  final Color color;

  @override
  Widget build(BuildContext context) => ClipRRect(
        borderRadius: BorderRadius.circular(3),
        child: SizedBox(
          height: 6,
          width: double.infinity, // the grey track always spans the card
          child: Stack(children: [
            Positioned.fill(child: ColoredBox(color: context.palette.neutral)),
            FractionallySizedBox(
              alignment: Alignment.centerLeft,
              widthFactor: fraction.clamp(0, 1).toDouble(),
              child: Container(decoration: BoxDecoration(color: color, borderRadius: BorderRadius.circular(3))),
            ),
          ]),
        ),
      );
}

/// Small coloured label, e.g. "Signed" (the mock-up's `.cp-tag`).
class Tag extends StatelessWidget {
  const Tag(this.text, {super.key, required this.color, required this.background});
  final String text;
  final Color color;
  final Color background;

  @override
  Widget build(BuildContext context) => Container(
        padding: const EdgeInsets.symmetric(horizontal: 6, vertical: 1),
        decoration: BoxDecoration(color: background, borderRadius: BorderRadius.circular(4)),
        child: Text(text, style: TextStyle(fontSize: 11, color: color)),
      );
}

/// Outlined pill button that can be "on" (the mock-up's `.cp-chip`).
class ChipButton extends StatelessWidget {
  const ChipButton({super.key, required this.label, required this.selected, required this.onTap});
  final String label;
  final bool selected;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    return Material(
      color: selected ? p.selected : Colors.transparent,
      shape: RoundedRectangleBorder(
          borderRadius: BorderRadius.circular(context.palette.radius), side: BorderSide(color: p.borderStrong, width: hairline)),
      child: InkWell(
        borderRadius: BorderRadius.circular(context.palette.radius),
        onTap: onTap,
        child: Padding(
          padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 3),
          child: Text(label, style: TextStyle(fontSize: 12, color: p.text)),
        ),
      ),
    );
  }
}

/// Small text field with a hairline border (the mock-up's `input`).
class FieldBox extends StatelessWidget {
  const FieldBox({super.key, required this.controller, required this.hint, this.onChanged, this.onSubmitted, this.icon});
  final TextEditingController controller;
  final String hint;
  final ValueChanged<String>? onChanged;
  final ValueChanged<String>? onSubmitted;
  final IconData? icon;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    OutlineInputBorder border(Color c) => OutlineInputBorder(
        borderRadius: BorderRadius.circular(context.palette.radius), borderSide: BorderSide(color: c, width: hairline));
    return SizedBox(
      height: 30,
      child: TextField(
        controller: controller,
        onChanged: onChanged,
        onSubmitted: onSubmitted,
        textInputAction: onSubmitted == null ? null : TextInputAction.search,
        style: TextStyle(fontSize: 12, color: p.text),
        decoration: InputDecoration(
          isDense: true,
          filled: true,
          fillColor: p.surface2,
          hintText: hint,
          hintStyle: TextStyle(fontSize: 12, color: p.textMuted),
          prefixIcon: icon == null ? null : Icon(icon, size: 15, color: p.textMuted),
          prefixIconConstraints: const BoxConstraints(minWidth: 30),
          contentPadding: const EdgeInsets.symmetric(horizontal: 8, vertical: 8),
          border: border(p.borderStrong),
          enabledBorder: border(p.borderStrong),
          focusedBorder: border(p.accent),
        ),
      ),
    );
  }
}

/// Centred message for loading / empty / unavailable / "coming later" states.
class StateMessage extends StatelessWidget {
  const StateMessage({super.key, required this.icon, required this.title, this.detail});
  final IconData icon;
  final String title;
  final String? detail;

  @override
  Widget build(BuildContext context) => Center(
        child: Padding(
          padding: const EdgeInsets.all(32),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              Icon(icon, size: 28, color: context.palette.textMuted),
              const SizedBox(height: 10),
              Text(title, style: bodyStyle(context).copyWith(fontWeight: FontWeight.w500), textAlign: TextAlign.center),
              if (detail != null) ...[
                const SizedBox(height: 4),
                Text(detail!, style: smallStyle(context), textAlign: TextAlign.center),
              ],
            ],
          ),
        ),
      );
}

/// Page heading.
class PageTitle extends StatelessWidget {
  const PageTitle(this.text, {super.key, this.trailing});
  final String text;
  final Widget? trailing;

  @override
  Widget build(BuildContext context) => Padding(
        padding: const EdgeInsets.only(bottom: 10),
        child: Row(children: [
          Text(text, style: TextStyle(fontSize: TextSizes.title, fontWeight: FontWeight.w500, color: context.palette.text)),
          const Spacer(),
          if (trailing != null) trailing!,
        ]),
      );
}

// --- Pieces for sections whose data comes in a later batch -----------------------------------

/// "—" in the big-number style, for a value not measured yet.
class NotYet extends StatelessWidget {
  const NotYet({super.key, this.suffix});
  final String? suffix;

  @override
  Widget build(BuildContext context) => Text.rich(TextSpan(children: [
        TextSpan(text: '—', style: bigStyle(context, color: context.palette.textMuted)),
        if (suffix != null) TextSpan(text: ' $suffix', style: smallStyle(context)),
      ]));
}

/// Small grey line saying when a section gets its data.
class ComesIn extends StatelessWidget {
  const ComesIn(this.batch, {super.key, this.what});
  final int batch;
  final String? what;

  @override
  Widget build(BuildContext context) => Text(what == null ? 'Comes in batch $batch' : '$what come in batch $batch',
      style: smallStyle(context, color: context.palette.textMuted));
}

/// The space a chart will fill, drawn empty.
class EmptyChart extends StatelessWidget {
  const EmptyChart({super.key, this.height = 30, this.text = 'No data yet'});
  final double height;
  final String text;

  @override
  Widget build(BuildContext context) => Container(
        height: height,
        alignment: Alignment.center,
        decoration: BoxDecoration(
          color: context.palette.field,
          borderRadius: BorderRadius.circular(4),
        ),
        child: height >= 24 ? Text(text, style: TextStyle(fontSize: 11, color: context.palette.textMuted)) : null,
      );
}

/// Label on the left, small text on the right (card headers like "Disk C: … +6.3 GB in 24 h").
class CardHeader extends StatelessWidget {
  const CardHeader(this.label, {super.key, this.trailing, this.trailingColor, this.icon});
  final String label;
  final String? trailing;
  final Color? trailingColor;
  final IconData? icon;

  @override
  Widget build(BuildContext context) => Row(children: [
        if (icon != null) ...[Icon(icon, size: 13, color: context.palette.textSecondary), const SizedBox(width: 4)],
        Expanded(child: LabelText(label, overflow: TextOverflow.ellipsis)),
        if (trailing != null) Text(trailing!, style: smallStyle(context, color: trailingColor)),
      ]);
}

enum EventKind { error, update, ok, install, warning }

/// One event line (alerts, recent, timeline): icon, text, optional detail, time.
class EventRow extends StatelessWidget {
  const EventRow({super.key, required this.kind, required this.text, required this.when, this.detail});
  final EventKind kind;
  final String text;
  final String when;
  final String? detail;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    final (icon, color) = switch (kind) {
      EventKind.error => (Icons.error_outline, p.dangerText),
      EventKind.update => (Icons.download_outlined, p.accentText),
      EventKind.ok => (Icons.check, p.successText),
      EventKind.install => (Icons.inventory_2_outlined, p.accentText),
      EventKind.warning => (Icons.warning_amber_outlined, p.warningText),
    };
    return Container(
      padding: const EdgeInsets.symmetric(vertical: 7),
      decoration: BoxDecoration(border: Border(top: BorderSide(color: p.border, width: hairline))),
      child: Row(crossAxisAlignment: CrossAxisAlignment.start, children: [
        Padding(padding: const EdgeInsets.only(top: 1), child: Icon(icon, size: 16, color: color)),
        const SizedBox(width: 10),
        Expanded(
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            Text(text, style: bodyStyle(context)),
            if (detail != null) Text(detail!, style: smallStyle(context)),
          ]),
        ),
        Text(when, style: smallStyle(context)),
      ]),
    );
  }
}

/// A row in a list that has nothing in it yet.
class EmptyRow extends StatelessWidget {
  const EmptyRow(this.text, {super.key});
  final String text;

  @override
  Widget build(BuildContext context) => Container(
        width: double.infinity,
        padding: const EdgeInsets.symmetric(vertical: 7),
        decoration: BoxDecoration(border: Border(top: BorderSide(color: context.palette.border, width: hairline))),
        child: Text(text, style: smallStyle(context, color: context.palette.textMuted)),
      );
}

/// Column layout for the mock-up's tables (`.cp-tb`): fixed shares of the width, hairline rows.
class TableColumn {
  const TableColumn(this.label, this.flex, {this.onTap, this.sorted});
  final String label;
  final int flex;
  final VoidCallback? onTap;
  final bool? sorted; // null: not the sort column; true: descending; false: ascending
}

class TableHeader extends StatelessWidget {
  const TableHeader(this.columns, {super.key});
  final List<TableColumn> columns;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    return Container(
      decoration: BoxDecoration(border: Border(bottom: BorderSide(color: p.border, width: hairline))),
      child: Row(children: [
        for (final c in columns)
          Expanded(
            flex: c.flex,
            child: InkWell(
              onTap: c.onTap,
              child: Padding(
                padding: const EdgeInsets.symmetric(horizontal: 4, vertical: 6),
                child: Text(
                  c.label + (c.sorted == null ? '' : (c.sorted! ? ' ↓' : ' ↑')),
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(fontSize: TextSizes.table, fontWeight: FontWeight.w500, color: p.textSecondary),
                ),
              ),
            ),
          ),
      ]),
    );
  }
}

/// One table row: cells take the same flex as the header's columns.
class TableRowView extends StatelessWidget {
  const TableRowView({super.key, required this.flex, required this.cells, this.onTap, this.selected = false});
  final List<int> flex;
  final List<Widget> cells;
  final VoidCallback? onTap;
  final bool selected;

  @override
  Widget build(BuildContext context) {
    final p = context.palette;
    return Material(
      color: selected ? p.selected : Colors.transparent,
      child: InkWell(
        onTap: onTap,
        child: Container(
          decoration: BoxDecoration(border: Border(bottom: BorderSide(color: p.border, width: hairline))),
          child: Row(children: [
            for (var i = 0; i < cells.length; i++)
              Expanded(
                flex: flex[i],
                child: Padding(padding: const EdgeInsets.symmetric(horizontal: 4, vertical: 6), child: cells[i]),
              ),
          ]),
        ),
      ),
    );
  }
}

/// Plain table cell text.
Widget cellText(BuildContext context, String text, {Color? color}) => Text(text,
    maxLines: 1,
    overflow: TextOverflow.ellipsis,
    style: TextStyle(fontSize: TextSizes.table, color: color ?? context.palette.text, fontFeatures: tabular));

/// Grid of equal (or weighted) cards side by side, like the mock-up's CSS grids.
class CardRow extends StatelessWidget {
  const CardRow(this.children, {super.key, this.flex});
  final List<Widget> children;
  final List<int>? flex;

  @override
  Widget build(BuildContext context) => IntrinsicHeight(
        child: Row(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
          for (var i = 0; i < children.length; i++) ...[
            if (i > 0) const SizedBox(width: 8),
            Expanded(flex: flex?[i] ?? 1, child: children[i]),
          ],
        ]),
      );
}

/// Note shown on pages the mock-up doesn't draw (it shows a single small line, top left).
class PageNotBuilt extends StatelessWidget {
  const PageNotBuilt({super.key, required this.title, required this.batch, required this.what});
  final String title;
  final int batch;
  final String what;

  @override
  Widget build(BuildContext context) => Padding(
        padding: const EdgeInsets.fromLTRB(14, 12, 14, 14),
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
          Text('$title comes in batch $batch.', style: smallStyle(context)),
          const SizedBox(height: 4),
          Text(what, style: smallStyle(context, color: context.palette.textMuted)),
        ]),
      );
}
