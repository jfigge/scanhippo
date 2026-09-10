// Replay must leave the grid exactly where live traffic would have left it —
// including the parts of the grid that are driven by a clock.
//
// This is the test that pins down why ReplaySink carries the event's own moment
// rather than the wall clock it is delivered at. The grid ages payload states
// out after a retention window, and seek rewinds to zero and re-pushes every
// record as fast as the loop runs. Measured against the wall, no time passes
// during that at all — so a capture seeked to five minutes would keep states a
// capture *played* to five minutes had long since dropped, and the two would
// disagree about what the bus was doing.
import 'package:flutter_test/flutter_test.dart';
import 'package:scanhippo/sniffer/capture.dart';
import 'package:scanhippo/sniffer/frame_table.dart';
import 'package:scanhippo/sniffer/replay.dart';
import 'package:scanhippo/sniffer/sniff_event.dart';

void main() {
  /// Two minutes of traffic: an identifier that stops early, and one that keeps
  /// going. Long enough to straddle the retention window, which is the point.
  CaptureFile capture() {
    final records = <CaptureRecord>[];
    for (var i = 0; i < 6; i++) {
      records.add(CaptureRecord(
        deltaMs: i * 100,
        event: SniffFrame(id: 0x300, bytes: [i]),
      ));
    }
    for (var i = 0; i < 20; i++) {
      records.add(CaptureRecord(
        deltaMs: 1000 + i * 6000,
        event: SniffFrame(id: 0x0A0, bytes: [i, 0xFF]),
      ));
    }
    return CaptureFile(records: records, startedAt: '2026-09-04T17:42:11.000Z');
  }

  /// The grid, flattened to something two runs can be compared on.
  List<String> snapshot(FrameTable t, DateTime at) => t
      .rowsAt(at)
      .map((r) => '${r.id}:${r.cells.join(",")}')
      .toList();

  test('seeking lands on the grid that playing to the same point produces', () {
    final played = FrameTable();
    addTearDown(played.dispose);
    final a = ReplayPlayer(
      capture: capture(),
      sink: (e, at) => played.handle(e, now: at),
    );
    addTearDown(a.dispose);

    // Played through in steps, the way the timer would drive it.
    for (var ms = 0; ms <= 120000; ms += 2000) {
      a.debugAdvanceTo(Duration(milliseconds: ms));
    }

    final seeked = FrameTable();
    addTearDown(seeked.dispose);
    final b = ReplayPlayer(
      capture: capture(),
      sink: (e, at) => seeked.handle(e, now: at),
    );
    addTearDown(b.dispose);

    // Jumped straight there, which rewinds and re-folds the whole file.
    b.seek(const Duration(milliseconds: 120000));

    expect(snapshot(seeked, b.streamNow), snapshot(played, a.streamNow));
    expect(seeked.idCount, played.idCount);
  });

  test('a state older than the retention window is gone by the end', () {
    final t = FrameTable();
    addTearDown(t.dispose);
    final p = ReplayPlayer(
      capture: capture(),
      sink: (e, at) => t.handle(e, now: at),
    );
    addTearDown(p.dispose);

    p.seek(const Duration(milliseconds: 120000));

    // 0x300 said everything it had to say in the first second and never
    // recurred; two minutes later the grid has moved on from it.
    expect(t.rowsAt(p.streamNow).map((r) => r.id).toSet(), {0x0A0});
    // The detail view still has it, though.
    expect(t.historyFor(0x300), hasLength(6));
  });

  test('the capture start is what delta zero means', () {
    final p = ReplayPlayer(capture: capture(), sink: (_, _) {});
    addTearDown(p.dispose);
    expect(p.epoch, DateTime.parse('2026-09-04T17:42:11.000Z'));
    expect(p.streamNow, p.epoch, reason: 'nothing has played yet');
  });
}
