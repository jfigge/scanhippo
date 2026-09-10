import 'dart:collection';

import 'package:flutter/foundation.dart';

import 'byte_class.dart';
import 'classifier.dart';
import 'sniff_event.dart';

/*
   The grid's model.

   WHAT A ROW IS, AND WHY IT CHANGED.  It used to be one row per identifier
   holding that identifier's latest payload.  It is now one row per *distinct
   payload state* an identifier has been seen in, deduplicated on the bytes that
   are still visible after the class filters have had their say.

   That sounds like more rows, and with nothing hidden it is.  The point is what
   happens as behaviours are switched off.  Blank a byte and two states that
   differed only in that byte become the same row, so they collapse into one.
   Blank enough and an identifier that never stops chattering folds down to a
   single line; blank every byte it carries and the line has nothing left to
   say, so it goes.  The old filter got the same emptiness by throwing rows
   away on a latch and needing a Restore button to undo it.  This gets there by
   description, and turning a class back on simply un-collapses what it merged.

   ROW ORDER IS ARRIVAL ORDER of a state's first sighting, interleaved across
   identifiers -- the grid reads as a deduplicated log of the session rather
   than as a table sorted by address.  A row therefore never moves once it has
   appeared: new states append.

   TIME IS AN ARGUMENT, NOT A CALL.  Every method that needs the clock takes it.
   Replay seek rewinds to zero and pushes thousands of records through as fast
   as the loop runs, and against a wall clock nothing would age out during that
   -- so seeking to 40 s would produce a different table from playing to 40 s.
   Passing the stream's own time makes the fold deterministic, which is the
   property `replay.dart` is built on.
*/

/// How long a payload state stays in the grid after it was last seen.
///
/// Long enough to cover the round-robin cycle many times over, short enough
/// that a bus which has moved on stops being described by what it used to do.
/// States that broke their own pattern are exempt -- see [PayloadState.pinned].
const Duration kStateRetention = Duration(seconds: 60);

/// How long a violation keeps its row on screen and its cell lit.
///
/// Matched to the grid's existing fade so a byte that broke its pattern lights,
/// holds and goes out on the same rhythm as one that merely changed.
const Duration kViolationWindow = Duration(seconds: 3);

/// Distinct payload states kept per identifier before the least recently seen
/// is dropped.
///
/// A bound on memory, not on the display -- [kStateRetention] governs what is
/// shown.  128 identifiers at 128 states of eight bytes plus their bookkeeping
/// is on the order of a megabyte, which is nothing on the desk this screen was
/// written for, and the identifiers actually being hunted have a handful of
/// states rather than 128.
const int kMaxStatesPerId = 128;

/// One distinct payload an identifier has been seen holding.
class PayloadState {
  PayloadState({
    required this.id,
    required List<int> bytes,
    required this.seq,
    required DateTime now,
  }) : bytes = List<int>.unmodifiable(bytes),
       firstSeen = now,
       lastSeen = now,
       byteChanged = List<DateTime?>.filled(bytes.length, null);

  final int id;

  /// Exactly as many bytes as the frame carried. Padding out to eight would
  /// invent data, and a DLC that changes is itself worth seeing.
  final List<int> bytes;

  /// First-sighting order across the whole session. This is the row order.
  final int seq;

  final DateTime firstSeen;
  DateTime lastSeen;

  /// How many frames have carried exactly this payload.
  int hits = 1;

  /// When each byte position last differed from the identifier's previous
  /// payload. Per byte, not per row, because the whole point of the grid is
  /// seeing *which* column moved when you pressed the control.
  final List<DateTime?> byteChanged;

  /// Set when a byte broke its own classification while this state was current.
  ///
  /// Exempts the state from ageing out and from eviction, permanently. The
  /// retention window exists to drain chatter, and the one row it must never
  /// drain is the one that answered the fob -- which is precisely the row the
  /// user hid everything else in order to find, and which by its nature occurs
  /// once and may not recur for minutes.
  bool pinned = false;

  DateTime? violatedAt;

  /// Byte positions that were breaking their class when this state last
  /// arrived.
  final Set<int> violating = <int>{};

  bool forcedAt(DateTime now) =>
      violatedAt != null && now.difference(violatedAt!) < kViolationWindow;

  DateTime? changedAt(int index) =>
      (index >= 0 && index < byteChanged.length) ? byteChanged[index] : null;
}

/// Everything known about one CAN identifier.
class IdChannel {
  IdChannel({required this.id, required DateTime now})
    : firstSeen = now,
      lastSeen = now;

  final int id;

  /// One per byte position, growing to the widest DLC this identifier has been
  /// seen at. Never pruned: the classification is a fold over the whole
  /// session, and the payload history that *is* pruned is a separate thing.
  final List<ByteStats> stats = <ByteStats>[];

  /// Payload hex -> state. Insertion order is least-recently-seen order,
  /// because a recurrence re-inserts; that is what makes eviction free.
  final LinkedHashMap<String, PayloadState> states =
      LinkedHashMap<String, PayloadState>();

  /// The payload this identifier holds now.
  List<int> latest = const <int>[];

  final DateTime firstSeen;
  DateTime lastSeen;

  /// Frames that reached the app. The board already collapses repeats, so this
  /// counts what crossed the link rather than what crossed the wire.
  int updates = 0;

  String get label => canIdLabel(id);

  ByteClass classAt(int index) =>
      index < stats.length ? stats[index].effective : ByteClass.unknown;

  bool isManualAt(int index) => index < stats.length && stats[index].isManual;

  /// The widest payload seen, which is how many columns this identifier owns.
  int get width => stats.length;
}

/// One line of the grid: a payload state with the filters applied to it.
class GridRow {
  GridRow({
    required this.channel,
    required this.state,
    required this.cells,
    required this.violating,
    required this.forced,
  });

  final IdChannel channel;
  final PayloadState state;

  /// One entry per byte the frame carried. `null` means the byte was blanked
  /// because its class is switched off.
  final List<int?> cells;

  final Set<int> violating;

  /// Held on screen by a violation rather than by the filters.
  final bool forced;

  /// How many payload states folded into this row once the hidden bytes were
  /// blanked. One means nothing was collapsed.
  int collapsed = 1;

  int get id => channel.id;
}

/// The sniffer grid's model.
///
/// Separate from the widget so the behaviour that is easy to get wrong -- what
/// collapses into what, what a filter does to a row, when a classification
/// changes -- can be tested without a screen.
class FrameTable extends ChangeNotifier {
  final Map<int, IdChannel> _channels = <int, IdChannel>{};

  /// First-sighting counter, and so the row order.
  int _seq = 0;

  /*
     The class filters.

     Empty by default: nothing is hidden until the user hides it.  That is the
     opposite of the old noise filter, which was something you switched on to
     drain the bus, and it is the right default for a tool whose failure mode
     was hiding the thing you were looking for.

     The intended workflow is subtractive.  Watch for a few seconds, switch off
     the behaviours that have already explained themselves -- the constants, the
     counters, the checksums -- and what is left is a short grid of things still
     doing something.  Then press the control on the car.
  */
  final Set<ByteClass> _hidden = <ByteClass>{};

  Set<ByteClass> get hiddenClasses => UnmodifiableSetView<ByteClass>(_hidden);

  bool isHidden(ByteClass c) => _hidden.contains(c);

  void toggleClass(ByteClass c, bool hide) {
    if (hide ? !_hidden.add(c) : !_hidden.remove(c)) return;
    _invalidate();
    notifyListeners();
  }

  void showAllClasses() {
    if (_hidden.isEmpty) return;
    _hidden.clear();
    _invalidate();
    notifyListeners();
  }

  /*
     Where a byte's manual class comes from when its channel is first seen.

     A function rather than a reference to the tag library, so this file stays
     free of storage, vehicles and VINs -- it is handed an answer, not a place
     to look one up.  The screen wires it to the library for the car currently
     identified.

     Seeded once per byte position, when the position first appears, and
     re-seeded only when the vehicle itself changes.  Not on every change to the
     library: overrides made in a session with no VIN cannot be persisted and
     live only here, and re-reading an empty library over the top of them would
     quietly undo the user's work.
  */
  ByteClass? Function(int id, int index)? overrideLookup;

  /// Re-seeds every byte position from [overrideLookup].
  ///
  /// For a change of vehicle. Anything the user set by hand for the previous
  /// car is discarded along with the car, which is the point.
  void reapplyOverrides({DateTime? now}) {
    final lookup = overrideLookup;
    if (lookup == null) return;
    final at = now ?? DateTime.now();
    for (final ch in _channels.values) {
      for (var i = 0; i < ch.stats.length; i++) {
        ch.stats[i].override(lookup(ch.id, i), at);
      }
    }
    _invalidate();
    notifyListeners();
  }

  Iterable<IdChannel> get channels => _channels.values;

  IdChannel? channel(int id) => _channels[id];

  int get idCount => _channels.length;

  int get stateCount => _channels.values.fold(0, (n, c) => n + c.states.length);

  /// The most recent change anywhere, so a view can stop animating when the
  /// grid has settled instead of repainting forever.
  DateTime? get lastChange {
    DateTime? latest;
    for (final c in _channels.values) {
      for (final s in c.stats) {
        final t = s.lastChanged;
        if (t != null && (latest == null || t.isAfter(latest))) latest = t;
      }
    }
    return latest;
  }

  void handle(SniffEvent event, {DateTime? now}) {
    switch (event) {
      case SniffReset():
        clear();
      case SniffFrame(:final id, :final bytes):
        _applyFrame(id, bytes, now ?? DateTime.now());
    }
  }

  void _applyFrame(int id, List<int> bytes, DateTime now) {
    final ch = _channels[id] ?? (_channels[id] = IdChannel(id: id, now: now));
    ch.updates++;
    ch.lastSeen = now;

    while (ch.stats.length < bytes.length) {
      final stat = ByteStats();
      stat.manual = overrideLookup?.call(id, ch.stats.length);
      ch.stats.add(stat);
      _invalidate();
    }

    final violating = <int>{};
    for (var i = 0; i < bytes.length; i++) {
      final before = ch.stats[i].effective;
      if (ch.stats[i].observe(bytes[i], now)) violating.add(i);
      if (ch.stats[i].effective != before) _invalidate();
    }

    final key = _payloadKey(bytes);
    // Removing and re-inserting moves the entry to the end of the map, which is
    // what keeps insertion order equal to least-recently-seen order.
    var state = ch.states.remove(key);
    if (state == null) {
      state = PayloadState(id: id, bytes: bytes, seq: _seq++, now: now);
      _invalidate();
    } else {
      state.hits++;
      state.lastSeen = now;
    }
    ch.states[key] = state;

    // Which columns moved, measured against whatever this identifier held
    // before -- not against this state's own last appearance, because the eye
    // is tracking the identifier, not the state.
    for (var i = 0; i < bytes.length; i++) {
      if (i >= ch.latest.length || ch.latest[i] != bytes[i]) {
        state.byteChanged[i] = now;
      }
    }
    ch.latest = List<int>.of(bytes);

    state.violating
      ..clear()
      ..addAll(violating);
    if (violating.isNotEmpty) {
      state.violatedAt = now;
      state.pinned = true;
      _invalidate();
    }

    _evict(ch);
    notifyListeners();
  }

  /// Drops the least recently seen states once a channel is over its cap.
  ///
  /// Pinned states are skipped rather than counted against the cap: a channel
  /// that somehow accumulated 128 violations has a much more interesting
  /// problem than memory.
  void _evict(IdChannel ch) {
    if (ch.states.length <= kMaxStatesPerId) return;
    final doomed = <String>[];
    for (final entry in ch.states.entries) {
      if (ch.states.length - doomed.length <= kMaxStatesPerId) break;
      if (entry.value.pinned) continue;
      doomed.add(entry.key);
    }
    for (final k in doomed) {
      ch.states.remove(k);
    }
    if (doomed.isNotEmpty) _invalidate();
  }

  static String _payloadKey(List<int> bytes) {
    final b = StringBuffer();
    for (final v in bytes) {
      b.write(v.toRadixString(16).padLeft(2, '0'));
    }
    return b.toString();
  }

  // ------------------------------------------------------------- derivation

  List<GridRow>? _cache;
  DateTime? _builtAt;

  void _invalidate() {
    _cache = null;
  }

  /*
     The visible grid at a given moment.

     Rebuilt rather than maintained.  The deduplication key is the *visible*
     bytes, and those depend both on which classes are hidden and on
     classifications that are still moving, so there is no key that could be
     computed once at insert and stay correct.  A rebuild is a walk over every
     retained state -- a couple of thousand at bench load -- which is cheap
     enough that memoising it for 100 ms is the only optimisation it needs.
  */
  List<GridRow> rowsAt(DateTime now) {
    final built = _builtAt;
    if (_cache != null &&
        built != null &&
        now.difference(built).inMilliseconds.abs() < 100) {
      return _cache!;
    }

    // A byte seen once and never again becomes constant by the passage of time
    // rather than by an event, so nothing would otherwise re-run the cascade
    // on it. See kStaticAfter.
    for (final ch in _channels.values) {
      for (final s in ch.stats) {
        if (s.inferred == ByteClass.unknown) s.refresh(now);
      }
    }

    final states = <PayloadState>[];
    for (final ch in _channels.values) {
      for (final s in ch.states.values) {
        if (s.pinned || now.difference(s.lastSeen) <= kStateRetention) {
          states.add(s);
        }
      }
    }
    states.sort((a, b) => a.seq.compareTo(b.seq));

    final rows = <GridRow>[];
    final seen = <String, GridRow>{};

    for (final state in states) {
      final ch = _channels[state.id]!;
      final forced = state.forcedAt(now);

      final cells = List<int?>.filled(state.bytes.length, null);
      var anyVisible = false;
      for (var i = 0; i < state.bytes.length; i++) {
        // A byte that is breaking its class is shown whatever the filters say.
        // Hiding "constant" is a statement about bytes that are behaving as
        // constants, and this one has just stopped.
        final show =
            (forced && state.violating.contains(i)) ||
            !_hidden.contains(ch.classAt(i));
        if (show) {
          cells[i] = state.bytes[i];
          anyVisible = true;
        }
      }

      if (forced) {
        // Never merged and never dropped: a violation is a moment, and merging
        // it into an older row would put it somewhere the eye is not looking.
        rows.add(
          GridRow(
            channel: ch,
            state: state,
            cells: cells,
            violating: state.violating,
            forced: true,
          ),
        );
        continue;
      }

      // The special case: a row with nothing left to show says nothing, so it
      // goes rather than sitting there as a line of blanks.
      if (!anyVisible) continue;

      final key = _rowKey(state.id, cells);
      final existing = seen[key];
      if (existing != null) {
        existing.collapsed++;
        continue;
      }

      final row = GridRow(
        channel: ch,
        state: state,
        cells: cells,
        violating: const <int>{},
        forced: false,
      );
      seen[key] = row;
      rows.add(row);
    }

    _cache = rows;
    _builtAt = now;
    return rows;
  }

  static String _rowKey(int id, List<int?> cells) {
    final b = StringBuffer()
      ..write(id.toRadixString(16))
      ..write(':');
    for (final c in cells) {
      b.write(c == null ? '--' : c.toRadixString(16).padLeft(2, '0'));
    }
    return b.toString();
  }

  /// How many byte positions across the bus currently hold each class.
  ///
  /// Drives the counts on the filter chips, which is how a user finds out that
  /// switching off one class would take most of the grid with it.
  Map<ByteClass, int> classCounts() {
    final counts = <ByteClass, int>{for (final c in ByteClass.values) c: 0};
    for (final ch in _channels.values) {
      for (final s in ch.stats) {
        counts[s.effective] = counts[s.effective]! + 1;
      }
    }
    return counts;
  }

  /// Payload states the filters are currently suppressing, whether by blanking
  /// them into an existing row or by emptying them entirely.
  int suppressedAt(DateTime now) {
    var retained = 0;
    for (final ch in _channels.values) {
      for (final s in ch.states.values) {
        if (s.pinned || now.difference(s.lastSeen) <= kStateRetention) {
          retained++;
        }
      }
    }
    return retained - rowsAt(now).length;
  }

  /// Everything this identifier has been seen holding, newest first.
  ///
  /// Not subject to the grid's retention window: the detail view is where
  /// somebody goes to study an identifier, and a table that quietly forgot what
  /// it had shown them a minute ago would be worse than useless there.
  List<PayloadState> historyFor(int id) {
    final ch = _channels[id];
    if (ch == null) return const <PayloadState>[];
    return ch.states.values.toList()
      ..sort((a, b) => b.lastSeen.compareTo(a.lastSeen));
  }

  /// Applies a manual class to one byte position, or clears it with null.
  void setOverride(int id, int index, ByteClass? c, {DateTime? now}) {
    final ch = _channels[id];
    if (ch == null || index >= ch.stats.length) return;
    ch.stats[index].override(c, now ?? DateTime.now());
    _invalidate();
    notifyListeners();
  }

  void clear() {
    if (_channels.isEmpty) return;
    _channels.clear();
    _seq = 0;
    _invalidate();
    notifyListeners();
  }
}
