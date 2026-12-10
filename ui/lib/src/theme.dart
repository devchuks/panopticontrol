// The look from docs/mockup-v2.html: warm off-white page, white panels, 0.5 px hairline borders,
// 8 px corners, Segoe UI at 11–13 px, grey labels, one blue accent, colour only for meaning.
// Light values are the mock-up's CSS variables; dark values are the same roles for Windows'
// dark mode (the mock-up only shows light).

import 'package:flutter/material.dart';

@immutable
class Palette extends ThemeExtension<Palette> {
  const Palette({
    required this.surface1,
    required this.surface2,
    required this.neutral,
    required this.field,
    required this.hover,
    required this.selected,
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

  final Color surface1, surface2, neutral, field, hover, selected;
  final Color text, textSecondary, textMuted, border, borderStrong;
  final Color accent, accentBg, accentText;
  final Color success, successBg, successText;
  final Color warning, warningBg, warningText;
  final Color danger, dangerBg, dangerText;

  static const light = Palette(
    surface1: Color(0xFFFAFAF9),
    surface2: Color(0xFFFFFFFF),
    neutral: Color(0xFFF1EFE8),
    field: Color(0x0A000000), // rgba(0,0,0,.04)
    hover: Color(0x0D000000), // .05
    selected: Color(0x1A000000), // .10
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

  static const dark = Palette(
    surface1: Color(0xFF1B1B1A),
    surface2: Color(0xFF242423),
    neutral: Color(0xFF34332F),
    field: Color(0x0FFFFFFF),
    hover: Color(0x14FFFFFF),
    selected: Color(0x24FFFFFF),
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

  @override
  Palette copyWith() => this;

  @override
  Palette lerp(ThemeExtension<Palette>? other, double t) => t < 0.5 ? this : (other as Palette? ?? this);
}

extension PaletteOf on BuildContext {
  Palette get palette => Theme.of(this).extension<Palette>()!;
}

const radius = 8.0;
const hairline = 0.5;
const fontFamily = 'Segoe UI';

/// Text sizes from the mock-up.
class TextSizes {
  static const nav = 13.0;
  static const group = 11.0;
  static const label = 12.0;
  static const big = 20.0;
  static const small = 12.0;
  static const table = 12.0;
  static const status = 11.0;
  static const title = 16.0;
}

ThemeData buildTheme(Brightness brightness) {
  final p = brightness == Brightness.dark ? Palette.dark : Palette.light;
  final base = ThemeData(
    brightness: brightness,
    fontFamily: fontFamily,
    colorScheme: ColorScheme.fromSeed(
      seedColor: p.accent,
      brightness: brightness,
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
    textTheme: base.textTheme.apply(bodyColor: p.text, displayColor: p.text, fontFamily: fontFamily),
    tooltipTheme: TooltipThemeData(
      textStyle: TextStyle(fontSize: TextSizes.small, color: p.surface2, fontFamily: fontFamily),
      decoration: BoxDecoration(color: p.text, borderRadius: BorderRadius.circular(4)),
      waitDuration: const Duration(milliseconds: 500),
    ),
    textSelectionTheme: TextSelectionThemeData(cursorColor: p.accent, selectionColor: p.accentBg),
  );
}
