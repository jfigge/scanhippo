import 'dart:async';

import 'package:flutter/foundation.dart';

import 'capture.dart';
import 'sniff_event.dart';

/*
   Playback of a capture into the sniffer grid.

   Time-shifted rather than replayed against the original clock: the record at
   delta 0 fires the moment play is pressed and every later one at
   `playback start + its delta`, so a capture taken at noon on Monday and
   played at five on Tuesday reproduces the same *relative* timing, which is
   the only thing about the timing that carries information.

   NOTHING HERE TOUCHES THE BUS.  This drives the view and only the view. There
   is no path from a player back to the leader and no write mode anywhere near
   it — a capture is data about a car, not a command to one.

   SEEK REPLAYS FROM THE BEGINNING.  Jumping to 40 s rewinds to zero, clears
   the grid and pushes the first 40 s of records through as fast as the loop
   runs, then resumes. The grid is a fold over the whole stream — a row's
   current value, its update count, which byte last moved — so the honest way
   to know its state at 40 s is to have applied everything before it.

   The alternative is a snapshot index, and it is not worth building. A capture
   is a few thousand records; folding them is microseconds, and the index would
   have to carry every counter the grid keeps or seek would land on a subtly
   wrong table. This is a just-in-case feature. When something proves the
   simple version too slow, that is the moment to replace it.
*/

/// Where playback pushes what it reads. The grid's own [SniffEvent] sink, so a
/// replayed frame and a live one are indistinguishable downstream — which is
/// what makes the view behave identically under both.
/// [at] is the moment *in the capture's own timeline* that the event happened,
/// not the wall clock it is being delivered at.
///
/// The distinction is the whole reason this parameter exists. The grid ages
/// rows out and fades cells on a clock, and seek re-pushes thousands of records
/// as fast as the loop runs — so against a wall clock nothing would age during
/// a seek, and seeking to 40 s would leave a different table from playing to
/// 40 s. Feeding the stream's own time makes the fold deterministic, which is
/// exactly the property the seek-by-replay design above depends on.
typedef ReplaySink = void Function(SniffEvent event, DateTime at);

/// Plays a [CaptureFile] into a [ReplaySink], with play, pause and seek.
class ReplayPlayer extends ChangeNotifier {
  ReplayPlayer({required this.capture, required this.sink})
      : epoch = DateTime.tryParse(capture.startedAt ?? '') ??
            DateTime.fromMillisecondsSinceEpoch(0);

  /// What delta zero means in absolute terms.
  ///
  /// The capture's own start time when the file recorded one, so a detail view
  /// opened during replay reports the moment the car actually did the thing.
  /// Failing that any fixed instant will do: every clock the grid consults
  /// during replay is derived from this one, so only the differences matter.
  final DateTime epoch;

  final CaptureFile capture;
  final ReplaySink sink;

  /// How often the loop looks for records that have come due.
  ///
  /// 16 ms is finer than the feed it is replaying: the board enforces a 25 ms
  /// floor between any two sniffer lines, so no record can be delivered late
  /// enough to reorder against another.
  static const Duration tick = Duration(milliseconds: 16);

  Timer? _timer;

  /// Index of the next record to deliver. Everything below it has been
  /// applied to the grid.
  int _cursor = 0;

  Duration _position = Duration.zero;

  /// Wall clock that [_position] zero maps to while running. Recomputed on
  /// every play and seek, which is what makes playback time-shifted.
  DateTime? _origin;

  Duration get position => _position;

  /// Now, as the capture understands it. What the view should render against
  /// while a replay is on screen.
  DateTime get streamNow => epoch.add(_position);

  DateTime _atOf(CaptureRecord r) =>
      epoch.add(Duration(milliseconds: r.deltaMs));
  Duration get duration => capture.duration;
  bool get isPlaying => _timer != null;
  bool get isFinished => _cursor >= capture.records.length;

  void play() {
    if (isPlaying) return;
    // Pressing play on a finished capture starts it again rather than doing
    // nothing, which is what a transport control that has run to the end is
    // always asked to do next.
    if (isFinished) _rewindTo(Duration.zero);
    _origin = DateTime.now().subtract(_position);
    _timer = Timer.periodic(tick, (_) => _pump());
    // Delivered now rather than on the first tick. The record at delta 0 fires
    // "the moment playback starts", and waiting a tick for it would open every
    // replay with a 16 ms empty grid.
    _pump();
  }

  void pause() {
    if (!isPlaying) return;
    _timer?.cancel();
    _timer = null;
    _origin = null;
    notifyListeners();
  }

  void togglePlay() => isPlaying ? pause() : play();

  /// Moves to [target], rebuilding the grid from the start of the capture.
  ///
  /// Keeps playing if it was playing. Clamped to the capture, so dragging the
  /// scrubber to either end is well defined.
  void seek(Duration target) {
    final wasPlaying = isPlaying;
    if (wasPlaying) {
      _timer?.cancel();
      _timer = null;
    }
    _rewindTo(target);
    if (wasPlaying) {
      _origin = DateTime.now().subtract(_position);
      _timer = Timer.periodic(tick, (_) => _pump());
    }
    notifyListeners();
  }

  /// Clears the grid and re-applies every record up to [target] at once.
  void _rewindTo(Duration target) {
    final clamped = Duration(
      milliseconds: target.inMilliseconds.clamp(0, duration.inMilliseconds),
    );

    // The grid holds a fold of everything played so far, so a rewind has to
    // start it over. This is the same event the board sends at the top of a
    // session, so the table already knows what to do with it.
    sink(const SniffReset(), epoch);
    _cursor = 0;
    _position = clamped;

    final records = capture.records;
    while (_cursor < records.length &&
        records[_cursor].deltaMs <= clamped.inMilliseconds) {
      sink(records[_cursor].event, _atOf(records[_cursor]));
      _cursor++;
    }
  }

  void _pump() {
    final origin = _origin;
    if (origin == null) return;

    _position = DateTime.now().difference(origin);
    final records = capture.records;
    while (_cursor < records.length &&
        records[_cursor].deltaMs <= _position.inMilliseconds) {
      sink(records[_cursor].event, _atOf(records[_cursor]));
      _cursor++;
    }

    if (_cursor >= records.length) {
      // Park exactly on the end rather than wherever the last tick landed, so
      // the scrubber reads full and a second play restarts cleanly.
      _position = duration;
      _timer?.cancel();
      _timer = null;
      _origin = null;
    }
    notifyListeners();
  }

  /// Drives playback from an injected clock instead of a timer.
  ///
  /// The seam the tests use: everything worth asserting about this class is
  /// what has been delivered by a given moment, and a test that waited on real
  /// timers to find out would be both slow and flaky.
  @visibleForTesting
  void debugAdvanceTo(Duration at) {
    _position = Duration(
      milliseconds: at.inMilliseconds.clamp(0, duration.inMilliseconds),
    );
    final records = capture.records;
    while (_cursor < records.length &&
        records[_cursor].deltaMs <= _position.inMilliseconds) {
      sink(records[_cursor].event, _atOf(records[_cursor]));
      _cursor++;
    }
    notifyListeners();
  }

  @override
  void dispose() {
    _timer?.cancel();
    _timer = null;
    super.dispose();
  }
}
