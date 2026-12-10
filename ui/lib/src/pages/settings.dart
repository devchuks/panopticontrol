// Settings. For now only the theme; privacy, data cap, alert levels, history length and start with
// Windows come in batch 10. Each theme card is drawn in that theme's own colours and font.

import 'package:flutter/material.dart';

import '../theme.dart';
import '../widgets.dart';

class SettingsPage extends StatelessWidget {
  const SettingsPage({super.key});

  @override
  Widget build(BuildContext context) {
    final themes = ThemeScope.maybeOf(context);
    final system = MediaQuery.platformBrightnessOf(context);
    return ListView(padding: const EdgeInsets.fromLTRB(14, 12, 14, 14), children: [
      Panel(
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
          const LabelText('Theme'),
          const SizedBox(height: 8),
          Wrap(spacing: 10, runSpacing: 10, children: [
            for (final choice in ThemeChoice.values)
              _ThemeCard(
                choice: choice,
                palette: Palette.of(choice, system),
                selected: themes?.value == choice,
                onTap: themes == null ? null : () => themes.choose(choice),
              ),
          ]),
          const SizedBox(height: 8),
          Text('Saved on this PC only, in the window\'s settings file.', style: smallStyle(context)),
        ]),
      ),
      const SizedBox(height: 10),
      const Panel(
        child: ComesIn(10, what: 'Privacy, data cap, alert levels, how long history is kept, and start with Windows'),
      ),
    ]);
  }
}

class _ThemeCard extends StatelessWidget {
  const _ThemeCard({required this.choice, required this.palette, required this.selected, this.onTap});
  final ThemeChoice choice;
  final Palette palette;
  final bool selected;
  final VoidCallback? onTap;

  @override
  Widget build(BuildContext context) {
    final q = palette;
    return Semantics(
      selected: selected,
      button: true,
      label: '${choice.label} theme',
      child: GestureDetector(
        onTap: onTap,
        child: MouseRegion(
          cursor: SystemMouseCursors.click,
          child: Container(
            width: 190,
            padding: const EdgeInsets.all(10),
            decoration: BoxDecoration(
              color: q.surface1,
              borderRadius: BorderRadius.circular(q.radius),
              border: Border.all(
                  color: selected ? context.palette.accent : q.border, width: selected ? 2 : hairline),
            ),
            child: DefaultTextStyle(
              style: TextStyle(fontFamily: q.font, color: q.text, fontSize: 12),
              child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
                // A tiny metric card in the theme's own look.
                Container(
                  width: double.infinity,
                  padding: const EdgeInsets.fromLTRB(8, 6, 8, 6),
                  decoration: BoxDecoration(
                    color: q.surface2,
                    borderRadius: BorderRadius.circular(q.radius),
                    border: Border.all(color: q.border, width: hairline),
                  ),
                  child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
                    Text('CPU', style: TextStyle(fontSize: 10, color: q.textSecondary, letterSpacing: q.labelSpacing)),
                    Text('23%', style: TextStyle(fontSize: q.bigSize - 4, fontWeight: q.bigWeight)),
                    const SizedBox(height: 4),
                    Row(children: [
                      for (final c in [q.accent, q.success, q.warning, q.danger])
                        Container(
                          width: 14,
                          height: 6,
                          margin: const EdgeInsets.only(right: 4),
                          decoration: BoxDecoration(color: c, borderRadius: BorderRadius.circular(q.radius / 2)),
                        ),
                    ]),
                  ]),
                ),
                const SizedBox(height: 8),
                Row(children: [
                  Expanded(
                    child: Text(choice.label, style: const TextStyle(fontSize: 13, fontWeight: FontWeight.w600)),
                  ),
                  if (selected) Icon(Icons.check, size: 16, color: q.accent),
                ]),
                const SizedBox(height: 2),
                Text(choice.description, style: TextStyle(fontSize: 11, color: q.textSecondary)),
                Text(q.font, style: TextStyle(fontSize: 11, color: q.textMuted)),
              ]),
            ),
          ),
        ),
      ),
    );
  }
}
