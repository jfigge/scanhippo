import 'package:flutter/foundation.dart';

/// One line of the board's sniffer feed, parsed.
///
/// The format is defined in `src/libraries/CanObd/Sniffer.h` and rides the
/// ordinary console pipe:
///
///     !R                              reset — drop every row, a session starts
///     !<id> <dlc> <b0> .. <b(dlc-1)>  this ID now holds these bytes
///
/// The firmware sends a row only when its payload moves, so the feed is already
/// the collapsed form the grid wants. This class does not rely on that: it
/// carries a payload and the table diffs it, which keeps the highlighting
/// correct even if a row is repeated.
@immutable
sealed class SniffEvent {
  const SniffEvent();

  /// The character that marks a sniffer line. Anything else on the pipe is
  /// console prose meant for a human.
  static const String prefix = '!';

  /// Returns null for a line that starts with [prefix] but is not something
  /// this version understands — an unparsed line is dropped rather than guessed
  /// at, because a half-read frame in a reverse-engineering tool is worse than
  /// a missing one.
  static SniffEvent? parse(String line) {
    if (!line.startsWith(prefix)) return null;
    if (line == '${prefix}R') return const SniffReset();

    final parts = line.substring(1).trim().split(RegExp(r'\s+'));
    if (parts.length < 2) return null;

    final id = int.tryParse(parts[0], radix: 16);
    final dlc = int.tryParse(parts[1]);
    if (id == null || dlc == null || dlc < 0 || dlc > 8) return null;
    if (parts.length != dlc + 2) return null;

    final bytes = <int>[];
    for (var i = 0; i < dlc; i++) {
      final b = int.tryParse(parts[2 + i], radix: 16);
      if (b == null || b < 0 || b > 0xFF) return null;
      bytes.add(b);
    }
    return SniffFrame(id: id, bytes: bytes);
  }
}

/// A new session. Everything the grid is holding belongs to a different moment
/// of a possibly different car, so it goes.
class SniffReset extends SniffEvent {
  const SniffReset();
}

/// Standard identifiers are three hex digits; an extended one simply runs
/// longer rather than being padded to eight, so the common case stays narrow in
/// a column whose whole job is being scannable.
///
/// Free-standing as well as a getter on [SniffFrame], because the grid, the tag
/// library and the capture file all need to write an identifier they are
/// holding as a bare `int`, and building a throwaway frame to ask it was always
/// a workaround.
String canIdLabel(int id) => id <= 0x7FF
    ? id.toRadixString(16).toUpperCase().padLeft(3, '0')
    : id.toRadixString(16).toUpperCase().padLeft(8, '0');

/// The current contents of one CAN ID.
class SniffFrame extends SniffEvent {
  const SniffFrame({required this.id, required this.bytes});

  final int id;
  final List<int> bytes;

  String get idLabel => canIdLabel(id);
}
