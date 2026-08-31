import 'package:flutter/material.dart';

/// The palette from the project's hardware notes, carried into the app so the
/// documents and the tool read as one piece of work. Amber is the 5 V domain
/// and anything that wants attention; green is 3V3, and healthy.
class ScanPalette {
  const ScanPalette({
    required this.ground,
    required this.surface,
    required this.surfaceAlt,
    required this.ink,
    required this.inkSoft,
    required this.muted,
    required this.rule,
    required this.accent,
    required this.warn,
  });

  final Color ground;
  final Color surface;
  final Color surfaceAlt;
  final Color ink;
  final Color inkSoft;
  final Color muted;
  final Color rule;
  final Color accent;
  final Color warn;

  static const light = ScanPalette(
    ground: Color(0xFFEDF0EC),
    surface: Color(0xFFFBFCFA),
    surfaceAlt: Color(0xFFE2E8E1),
    ink: Color(0xFF191F23),
    inkSoft: Color(0xFF3C474C),
    muted: Color(0xFF5A686D),
    rule: Color(0xFFCBD3CC),
    accent: Color(0xFF14684D),
    warn: Color(0xFF9E3324),
  );

  static const dark = ScanPalette(
    ground: Color(0xFF111517),
    surface: Color(0xFF181E20),
    surfaceAlt: Color(0xFF222A2C),
    ink: Color(0xFFE6EBE7),
    inkSoft: Color(0xFFC0CAC4),
    muted: Color(0xFF8A9A93),
    rule: Color(0xFF2A3335),
    accent: Color(0xFF4FBE93),
    warn: Color(0xFFE97A64),
  );

  ThemeData toTheme(Brightness brightness) {
    final base = ThemeData(brightness: brightness, useMaterial3: true);
    return base.copyWith(
      scaffoldBackgroundColor: ground,
      colorScheme: ColorScheme.fromSeed(
        seedColor: accent,
        brightness: brightness,
      ).copyWith(surface: surface, primary: accent, error: warn),
      appBarTheme: AppBarTheme(
        backgroundColor: surface,
        foregroundColor: ink,
        elevation: 0,
        surfaceTintColor: Colors.transparent,
        shape: Border(bottom: BorderSide(color: rule)),
      ),
      dividerColor: rule,
      textTheme: base.textTheme.apply(bodyColor: ink, displayColor: ink),
    );
  }

  static ScanPalette of(BuildContext context) =>
      Theme.of(context).brightness == Brightness.dark ? dark : light;
}

/// One monospace stack for everything that is machine output. The console is
/// column-aligned by the firmware — `Engine speed  3200.00 rpm` — so a
/// proportional face would throw away information the board went to the
/// trouble of encoding.
const String kMono = 'monospace';
