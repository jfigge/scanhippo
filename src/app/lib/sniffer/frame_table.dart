import 'package:flutter/foundation.dart';

import 'sniff_event.dart';

/// One row of the sniffer grid: a CAN ID and whatever it currently holds.
class FrameRow {
  FrameRow({required this.id, required List<int> bytes, required DateTime now})
      : bytes = List<int>.of(bytes),
        firstSeen = now,
        lastSeen = now,
        _byteChanged = List<DateTime?>.filled(8, null);

  final int id;

  /// Exactly as many bytes as the frame carried. Padding out to eight would
  /// invent data, and a DLC that changes is itself worth seeing.
  List<int> bytes;

  final DateTime firstSeen;
  DateTime lastSeen;

  /// How many frames with this ID have arrived, and how many of those moved.
  /// The board already collapses repeats, so [updates] counts what reached the
  /// app rather than what crossed the wire.
  int updates = 0;
  int changes = 0;

  /// When each byte position last took a new value. Per byte, not per row,
  /// because a row is eight columns wide and the whole point of the grid is
  /// seeing *which* column moved when you pressed the pedal.
  final List<DateTime?> _byteChanged;

  DateTime? changedAt(int index) =>
      (index >= 0 && index < _byteChanged.length) ? _byteChanged[index] : null;

  /// Hidden by the noise filter. Never deleted — see [FrameTable.hideChanging].
  bool hidden = false;

  /// Applies a payload, and reports whether anything actually moved.
  bool apply(List<int> next, DateTime now) {
    lastSeen = now;
    updates++;

    var moved = next.length != bytes.length;
    for (var i = 0; i < next.length; i++) {
      if (i < bytes.length && bytes[i] == next[i]) continue;
      moved = true;
      if (i < _byteChanged.length) _byteChanged[i] = now;
    }
    // A byte that vanished with the DLC counts as movement in its column too,
    // otherwise a frame that shortens leaves a stale value looking settled.
    if (next.length < bytes.length) {
      for (var i = next.length; i < bytes.length && i < _byteChanged.length; i++) {
        _byteChanged[i] = now;
      }
    }

    bytes = List<int>.of(next);
    if (moved) changes++;
    return moved;
  }
}

/// The grid's model: one row per CAN ID, updated in place.
///
/// Separate from the widget so the behaviour that is easy to get wrong — what
/// counts as a change, what the noise filter does to a row, what "recoverable"
/// means — can be tested without a screen.
class FrameTable extends ChangeNotifier {
  final Map<int, FrameRow> _rows = <int, FrameRow>{};

  /*
     The noise filter, and the one design decision here worth stating.

     While this is on, a row whose payload moves is hidden. That drains the
     ambient chatter — a car's bus is mostly counters, wheel speeds and
     torque values, all of which move constantly — and leaves the IDs that
     happen to be sitting still.

     Turning it back off does NOT bring those rows back. That is deliberate,
     and it is what makes the workflow work: you quieten the bus with the
     filter on, switch it off, then press the brake pedal, and the only rows
     that appear or light up are the ones that answered the pedal. If the
     rows came back on the way out, the second half of that sequence would be
     drowned by the chatter you had just finished removing.

     Nothing is discarded, though. Hidden rows keep updating in the background
     and [restoreHidden] brings every one of them back with its current value,
     so a filter run is always undoable.
  */
  bool _hideChanging = false;
  bool get hideChanging => _hideChanging;

  set hideChanging(bool value) {
    if (_hideChanging == value) return;
    _hideChanging = value;
    notifyListeners();
  }

  /// Rows in ID order. Sorting by ID rather than by arrival keeps a row in the
  /// same place on the screen for the whole session, which is what lets an eye
  /// learn where to look.
  List<FrameRow> get visible {
    final rows = _rows.values.where((r) => !r.hidden).toList()
      ..sort((a, b) => a.id.compareTo(b.id));
    return rows;
  }

  int get rowCount => _rows.length;
  int get hiddenCount => _rows.values.where((r) => r.hidden).length;

  /// The most recent change anywhere, so a view can stop animating when the
  /// grid has settled instead of repainting forever.
  DateTime? get lastChange {
    DateTime? latest;
    for (final r in _rows.values) {
      for (var i = 0; i < 8; i++) {
        final t = r.changedAt(i);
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
    final existing = _rows[id];
    if (existing == null) {
      // A new ID has not changed yet — it has only appeared. Hiding it here
      // would swallow the row the moment it arrived, which is the opposite of
      // what the filter is for.
      _rows[id] = FrameRow(id: id, bytes: bytes, now: now)..updates = 1;
      notifyListeners();
      return;
    }

    final moved = existing.apply(bytes, now);
    if (moved && _hideChanging) existing.hidden = true;
    notifyListeners();
  }

  /// Bring every hidden row back, with whatever it holds now.
  void restoreHidden() {
    var any = false;
    for (final r in _rows.values) {
      if (!r.hidden) continue;
      r.hidden = false;
      any = true;
    }
    if (any) notifyListeners();
  }

  void clear() {
    if (_rows.isEmpty) return;
    _rows.clear();
    notifyListeners();
  }
}
