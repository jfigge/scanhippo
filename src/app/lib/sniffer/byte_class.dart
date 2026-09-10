/*
   How one byte position of one CAN identifier behaves.

   Per byte, and never per message.  A single frame routinely carries a constant,
   a counter and a flag in three different columns at once -- that mixed case is
   the lock-state heartbeat this whole feature exists to see through, and a
   classifier that reduced a message to one verdict would average it away.

   The order of the enum is the order the cascade tests them in, and the order
   they appear in the filter bar, so both read the same way: least information
   first, most information last.
*/
enum ByteClass {
  /// Not enough evidence yet. A real class with its own filter toggle rather
  /// than a null, because "we do not know" is a thing the user wants to see and
  /// occasionally a thing they want to hide.
  unknown,

  /// One distinct value, ever.
  constant,

  /// Exactly two distinct values. A flag.
  binary,

  /// A handful of distinct values -- a gear position, a door state, a mode.
  enumerated,

  /// Steps by one between consecutive messages and wraps at its width.
  counter,

  /// No pattern: consecutive values are effectively random.
  checksum,

  /// Many values, moving by small amounts. A sensor reading.
  continuous,
}

extension ByteClassLabel on ByteClass {
  /// What the filter bar and the column dropdowns call it.
  String get label => switch (this) {
    ByteClass.unknown => 'unclassified',
    ByteClass.constant => 'constant',
    ByteClass.binary => 'binary',
    ByteClass.enumerated => 'enumerated',
    ByteClass.counter => 'counter',
    ByteClass.checksum => 'checksum',
    ByteClass.continuous => 'continuous',
  };

  /// One letter for the grid's column header, where there is room for one
  /// letter and nothing more.
  String get initial => switch (this) {
    ByteClass.unknown => '?',
    ByteClass.constant => 'C',
    ByteClass.binary => 'B',
    ByteClass.enumerated => 'E',
    ByteClass.counter => 'N',
    ByteClass.checksum => 'K',
    ByteClass.continuous => 'V',
  };

  /// Why a byte gets this class, in the one sentence a tooltip has room for.
  String get explanation => switch (this) {
    ByteClass.unknown =>
      'Seen too few times to say. Never hidden by accident — a rare '
          'identifier keeps its place until it has earned a classification.',
    ByteClass.constant => 'One value, ever.',
    ByteClass.binary => 'Two values. A flag.',
    ByteClass.enumerated =>
      'A small set of values — a gear position, a door state, a mode.',
    ByteClass.counter => 'Steps by one on each message and wraps at its width.',
    ByteClass.checksum =>
      'No pattern: consecutive values jump across the whole range. '
          'A checksum cannot break its own pattern, so hiding this class '
          'hides a byte that will never reappear on its own.',
    ByteClass.continuous =>
      'Many values, moving in small steps — something with inertia behind '
          'it.',
  };
}

/// The name used in the tag library on disk.
///
/// Spelled out rather than stored as an index, because the file is meant to be
/// opened and edited by hand and an integer would make that guesswork. Renaming
/// an enum value is then a file-format change, which is the right amount of
/// friction.
String byteClassToJson(ByteClass c) => c.name;

/// Returns null for anything unrecognised, so a file written by a later version
/// loses one override rather than failing to load.
ByteClass? byteClassFromJson(Object? raw) {
  if (raw is! String) return null;
  for (final c in ByteClass.values) {
    if (c.name == raw) return c;
  }
  return null;
}

/// The classes a user may pick by hand.
///
/// All of them, [ByteClass.unknown] included: somebody who can see that six
/// samples were a fluke is entitled to say "this is not settled" and put the
/// byte back where it started.
const List<ByteClass> selectableClasses = ByteClass.values;
