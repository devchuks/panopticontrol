// The window's themes. Paper is the look from docs/mockup-v2.html (warm off-white page, white
// panels, 0.5 px hairlines, one blue accent) and follows Windows' light/dark setting; Terminal,
// Cockpit and Mono are the three picked from the theme mock-ups (10 Dec 2026). Each theme is one
// Palette: colours plus font, corner radius and label style, so widgets never hard-code a look.

import 'package:flutter/material.dart';

enum ThemeChoice {
  paper('Paper', 'The mock-up: light or dark, following Windows.'),
  terminal('Terminal', 'Green on black, monospace.'),
  cockpit('Cockpit', 'Navy and amber, big numbers.'),
  mono('Mono', 'Black on white, sharp corners, red for warnings.');

  const ThemeChoice(this.label, this.description);
  final String label;
  final String description;

  static ThemeChoice byName(String? name) =>
      values.firstWhere((t) => t.name == name, orElse: () => ThemeChoice.paper);
}

@immutable
class Palette extends ThemeExtension<Palette> {
  const Palette({
    required this.brightness,
    required this.font,
    required this.radius,
    required this.bigSize,
    required this.bigWeight,
    required this.upperLabels,
    required this.labelSpacing,
    required this.surface1,
    required this.surface2,
    required this.chrome,
    required this.neutral,
    required this.field,
    required this.hover,
    required this.selected,
    required this.selectedText,
    required this.text,
    required this.textSecondary,
    required this.textMuted,
    required this.border,
    required this.borderStrong,
    required this.accent,
    required this.accentBg,
    required this.accentText,
    required this.success,
    required this.successBg,
    required this.successText,
    required this.warning,
    required this.warningBg,
    required this.warningText,
    required this.danger,
    required this.dangerBg,
    required this.dangerText,
  });

  final Brightness brightness;
  final String font;
  final double radius; // card and button corners
  final double bigSize; // the big numbers on cards
  final FontWeight bigWeight;
  final bool upperLabels; // card labels in capitals (Terminal, Cockpit, Mono)
  final double labelSpacing; // letter spacing for those labels, px

  final Color surface1, surface2, chrome, neutral, field, hover, selected, selectedText;
  final Color text, textSecondary, textMuted, border, borderStrong;
  final Color accent, accentBg, accentText;
  final Color success, successBg, successText;
  final Color warning, warningBg, warningText;
  final Color danger, dangerBg, dangerText;

  static const paperLight = Palette(
    brightness: Brightness.light,
    font: 'Inter',
    radius: 8,
    bigSize: 20,
    bigWeight: FontWeight.w500,
    upperLabels: false,
    labelSpacing: 0,
    surface1: Color(0xFFFAFAF9),
    surface2: Color(0xFFFFFFFF),
    chrome: Color(0xFFFFFFFF),
    neutral: Color(0xFFF1EFE8),
    field: Color(0x0A000000), // rgba(0,0,0,.04)
    hover: Color(0x0D000000), // .05
    selected: Color(0x1A000000), // .10
    selectedText: Color(0xFF1A1A1A),
    text: Color(0xFF1A1A1A),
    textSecondary: Color(0xFF666666),
    textMuted: Color(0xFF888888),
    border: Color(0x1A000000), // .10
    borderStrong: Color(0x33000000), // .20
    accent: Color(0xFF378ADD),
    accentBg: Color(0x24378ADD), // .14
    accentText: Color(0xFF185FA5),
    success: Color(0xFF639922),
    successBg: Color(0x24639922),
    successText: Color(0xFF3B6D11),
    warning: Color(0xFFEF9F27),
    warningBg: Color(0x2EEF9F27), // .18
    warningText: Color(0xFF854F0B),
    danger: Color(0xFFE24B4A),
    dangerBg: Color(0x24E24B4A),
    dangerText: Color(0xFFA32D2D),
  );

  static const paperDark = Palette(
    brightness: Brightness.dark,
    font: 'Inter',
    radius: 8,
    bigSize: 20,
    bigWeight: FontWeight.w500,
    upperLabels: false,
    labelSpacing: 0,
    surface1: Color(0xFF1B1B1A),
    surface2: Color(0xFF242423),
    chrome: Color(0xFF242423),
    neutral: Color(0xFF34332F),
    field: Color(0x0FFFFFFF),
    hover: Color(0x14FFFFFF),
    selected: Color(0x24FFFFFF),
    selectedText: Color(0xFFEDEDEC),
    text: Color(0xFFEDEDEC),
    textSecondary: Color(0xFFA8A8A6),
    textMuted: Color(0xFF85857F),
    border: Color(0x1FFFFFFF),
    borderStrong: Color(0x38FFFFFF),
    accent: Color(0xFF5AA2E8),
    accentBg: Color(0x2E5AA2E8),
    accentText: Color(0xFF8DC0F2),
    success: Color(0xFF85B547),
    successBg: Color(0x2E85B547),
    successText: Color(0xFFA6D06E),
    warning: Color(0xFFF2AE4B),
    warningBg: Color(0x2EF2AE4B),
    warningText: Color(0xFFF5C37A),
    danger: Color(0xFFEC6A69),
    dangerBg: Color(0x2EEC6A69),
    dangerText: Color(0xFFF29A99),
  );

  static const terminal = Palette(
    brightness: Brightness.dark,
    font: 'JetBrains Mono',
    radius: 2,
    bigSize: 20,
    bigWeight: FontWeight.w500,
    upperLabels: true,
    labelSpacing: 0.7,
    surface1: Color(0xFF070A07),
    surface2: Color(0xFF0D130D),
    chrome: Color(0xFF0A0F0A),
    neutral: Color(0xFF132013),
    field: Color(0xFF132013),
    hover: Color(0xFF102A16),
    selected: Color(0xFF143D1F),
    selectedText: Color(0xFF4ADE80),
    text: Color(0xFFC8F7C5),
    textSecondary: Color(0xFF86C982),
    textMuted: Color(0xFF6FAE6A),
    border: Color(0xFF1D3A1F),
    borderStrong: Color(0xFF2C5A30),
    accent: Color(0xFF4ADE80),
    accentBg: Color(0x244ADE80),
    accentText: Color(0xFF4ADE80),
    success: Color(0xFF4ADE80),
    successBg: Color(0x244ADE80),
    successText: Color(0xFF4ADE80),
    warning: Color(0xFFFBBF24),
    warningBg: Color(0x24FBBF24),
    warningText: Color(0xFFFBBF24),
    danger: Color(0xFFF87171),
    dangerBg: Color(0x24F87171),
    dangerText: Color(0xFFF87171),
  );

  static const cockpit = Palette(
    brightness: Brightness.dark,
    font: 'Space Grotesk',
    radius: 6,
    bigSize: 26,
    bigWeight: FontWeight.w700,
    upperLabels: true,
    labelSpacing: 0.9,
    surface1: Color(0xFF0B1020),
    surface2: Color(0xFF121A2E),
    chrome: Color(0xFF0E1528),
    neutral: Color(0xFF1B2540),
    field: Color(0xFF1B2540),
    hover: Color(0xFF18213A),
    selected: Color(0x24FF9F1C),
    selectedText: Color(0xFFFF9F1C),
    text: Color(0xFFE8ECF5),
    textSecondary: Color(0xFFA6B0C8),
    textMuted: Color(0xFF8A95B0),
    border: Color(0xFF24304D),
    borderStrong: Color(0xFF34436A),
    accent: Color(0xFFFF9F1C),
    accentBg: Color(0x24FF9F1C),
    accentText: Color(0xFFFFB347),
    success: Color(0xFF2EC4B6),
    successBg: Color(0x242EC4B6),
    successText: Color(0xFF2EC4B6),
    warning: Color(0xFFFF9F1C),
    warningBg: Color(0x24FF9F1C),
    warningText: Color(0xFFFFB347),
    danger: Color(0xFFFF6B6F),
    dangerBg: Color(0x24FF6B6F),
    dangerText: Color(0xFFFF6B6F),
  );

  static const mono = Palette(
    brightness: Brightness.light,
    font: 'Space Grotesk',
    radius: 0,
    bigSize: 28,
    bigWeight: FontWeight.w700,
    upperLabels: true,
    labelSpacing: 0.9,
    surface1: Color(0xFFFFFFFF),
    surface2: Color(0xFFFFFFFF),
    chrome: Color(0xFFFFFFFF),
    neutral: Color(0xFFECECEC),
    field: Color(0xFFECECEC),
    hover: Color(0xFFF2F2F2),
    selected: Color(0xFF0A0A0A),
    selectedText: Color(0xFFFFFFFF),
    text: Color(0xFF0A0A0A),
    textSecondary: Color(0xFF3D3D3D),
    textMuted: Color(0xFF555555),
    border: Color(0xFF0A0A0A),
    borderStrong: Color(0xFF0A0A0A),
    accent: Color(0xFF0A0A0A),
    accentBg: Color(0x140A0A0A),
    accentText: Color(0xFF0A0A0A),
    success: Color(0xFF0A0A0A),
    successBg: Color(0x140A0A0A),
    successText: Color(0xFF0A0A0A),
    warning: Color(0xFFD42A24),
    warningBg: Color(0x1FD42A24),
    warningText: Color(0xFFD42A24),
    danger: Color(0xFFD42A24),
    dangerBg: Color(0x1FD42A24),
    dangerText: Color(0xFFD42A24),
  );

  /// The palette for a theme; only Paper depends on Windows' light/dark setting.
  static Palette of(ThemeChoice choice, Brightness system) => switch (choice) {
        ThemeChoice.paper => system == Brightness.dark ? paperDark : paperLight,
        ThemeChoice.terminal => terminal,
        ThemeChoice.cockpit => cockpit,
        ThemeChoice.mono => mono,
      };

  @override
  Palette copyWith() => this;

  @override
  Palette lerp(ThemeExtension<Palette>? other, double t) => t < 0.5 ? this : (other as Palette? ?? this);
}

extension PaletteOf on BuildContext {
  Palette get palette => Theme.of(this).extension<Palette>()!;
}

const hairline = 0.5;

/// Text sizes from the mock-up (the big card number comes from the palette).
class TextSizes {
  static const nav = 13.0;
  static const group = 11.0;
  static const label = 12.0;
  static const small = 12.0;
  static const table = 12.0;
  static const status = 11.0;
  static const title = 16.0;
}

ThemeData buildTheme(ThemeChoice choice, Brightness system) {
  final p = Palette.of(choice, system);
  final base = ThemeData(
    brightness: p.brightness,
    fontFamily: p.font,
    colorScheme: ColorScheme.fromSeed(
      seedColor: p.accent,
      brightness: p.brightness,
      primary: p.accent,
      surface: p.surface2,
      onSurface: p.text,
      error: p.danger,
    ),
    visualDensity: VisualDensity.compact,
    splashFactory: NoSplash.splashFactory, // no ripples: "no motion that loops; small transitions only"
    highlightColor: Colors.transparent,
    hoverColor: p.hover,
    scaffoldBackgroundColor: p.surface1,
    dividerColor: p.border,
    dividerTheme: DividerThemeData(color: p.border, thickness: hairline, space: hairline),
    extensions: [p],
  );
  return base.copyWith(
    textTheme: base.textTheme.apply(bodyColor: p.text, displayColor: p.text, fontFamily: p.font),
    tooltipTheme: TooltipThemeData(
      textStyle: TextStyle(fontSize: TextSizes.small, color: p.surface2, fontFamily: p.font),
      decoration: BoxDecoration(color: p.text, borderRadius: BorderRadius.circular(p.radius < 4 ? p.radius : 4)),
      waitDuration: const Duration(milliseconds: 500),
    ),
    textSelectionTheme: TextSelectionThemeData(cursorColor: p.accent, selectionColor: p.accentBg),
  );
}

/// The chosen theme, saved by [onChanged] (main.dart writes it to the settings file).
class ThemeController extends ValueNotifier<ThemeChoice> {
  ThemeController(super.value, {this.onChanged});
  final void Function(ThemeChoice)? onChanged;

  void choose(ThemeChoice choice) {
    if (choice == value) return;
    value = choice;
    onChanged?.call(choice);
  }
}

/// Makes the [ThemeController] reachable from any page (the Settings page uses it).
class ThemeScope extends InheritedNotifier<ThemeController> {
  const ThemeScope({super.key, required ThemeController controller, required super.child})
      : super(notifier: controller);

  static ThemeController? maybeOf(BuildContext context) =>
      context.dependOnInheritedWidgetOfExactType<ThemeScope>()?.notifier;
}
